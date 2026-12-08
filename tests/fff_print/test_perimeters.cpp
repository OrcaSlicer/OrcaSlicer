#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <admesh/stl.h>
#include <algorithm>
#include <cmath>
#include "libslic3r/PrintConfig.hpp"
#include <cstddef>
#include <functional>
#include "libslic3r/libslic3r.h"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategy.hpp"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategyFactory.hpp"
#include "libslic3r/Arachne/WallToolPaths.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/WallBand.hpp"
#include <initializer_list>
#include <limits>
#include <math.h>
#include <string>
#include <string_view>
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

} // namespace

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

// A layer inside the 2mm tall part, away from its top and bottom shells.
const double taper_layer_z = 1.0;

// A 20x20x2 part, and a 10x30 modifier over its +X side whose outline crosses the part along x = 15, so the modifier
// covers the strip x = 15..20 of the part and the rest of it sticks out of the part.
Print &part_with_wall_modifier(Print &print, Model &model, const DynamicPrintConfig &config, const DynamicPrintConfig &modifier_config,
                               const DynamicPrintConfig &object_config = DynamicPrintConfig())
{
    Test::init_print({ make_cube(20., 20., 2.) }, print, model, config, nullptr, false);
    model.objects.front()->config.apply(object_config);
    TriangleMesh modifier = make_cube(10., 30., 4.);
    modifier.translate(15.f, -5.f, -1.f);
    model.objects.front()->add_volume(std::move(modifier), ModelVolumeType::PARAMETER_MODIFIER, false)->config.apply(modifier_config);
    print.apply(model, config);
    print.process();
    return print;
}

// Every setting the wall positions below depend on, so none of them rests on a default.
DynamicPrintConfig wall_taper_config(const char *wall_generator, int part_wall_loops = 2)
{
    DynamicPrintConfig config = base_config(wall_generator);
    config.set_deserialize_strict({
        { "wall_loops",            part_wall_loops },
        { "nozzle_diameter",       "0.4" },
        { "line_width",            0.45 },
        { "outer_wall_line_width", 0.45 },
        { "inner_wall_line_width", 0.45 },
        { "outer_wall_speed",      "60" },
        { "sparse_infill_density", "15%" },
        { "wall_transition_taper_ratio", 10. },
    });
    return config;
}

DynamicPrintConfig wall_modifier_config(std::initializer_list<ConfigBase::SetDeserializeItem> items)
{
    DynamicPrintConfig config;
    config.set_deserialize_strict({ { "wall_loops", 4 } });
    config.set_deserialize_strict(items);
    return config;
}

// Wall length the layer extrudes within 1.5mm of the modifier's outline at x = outline_x, away from the outline of the
// object. Only walls closing the modifier's region, or the part's region around it, run there.
double buried_wall_length(const Layer &layer, double outline_x = 15.)
{
    const BoundingBox part = get_extents(layer.lslices);
    const BoundingBox strip(Point(part.min.x() + scaled<coord_t>(outline_x - 1.5), part.min.y() + scaled<coord_t>(3.)),
                            Point(part.min.x() + scaled<coord_t>(outline_x + 1.5), part.max.y() - scaled<coord_t>(3.)));
    Polylines walls;
    for (const LayerRegion *region : layer.regions())
        append(walls, region->perimeters.as_polylines());
    return unscaled<double>(total_length(intersection_pl(walls, strip.polygon())));
}

size_t regions_with_walls(const Layer &layer)
{
    return (size_t)std::count_if(layer.regions().begin(), layer.regions().end(), [](const LayerRegion *region) { return ! region->perimeters.empty(); });
}

// The part configs of slice_parts_with_modifiers() for parts with the given wall counts, -1 keeping the process value.
std::vector<DynamicPrintConfig> wall_parts(std::initializer_list<int> wall_loops)
{
    std::vector<DynamicPrintConfig> out;
    for (const int loops : wall_loops) {
        DynamicPrintConfig &config = out.emplace_back();
        if (loops >= 0)
            config.set_deserialize_strict({ { "wall_loops", loops } });
    }
    return out;
}

std::string perimeter_warnings(const Print &print) { return step_warnings(print, posPerimeters); }

} // namespace

// Default gives the modifier closed walls of its own, so walls run inside the part along the modifier's outline. The Taper
// transition merges the modifier's region with the part's, which walls the outline of the part only, without a warning,
// whether the modifier thickens the walls, thins them, or takes them away.
TEST_CASE("A modifier with the Taper transition shares the part's walls instead of walling its outline inside the part", "[Perimeters][WallTaper]")
{
    struct Variant { const char *name; int part_wall_loops; int modifier_wall_loops; };
    const Variant variant = GENERATE(Variant{ "more walls", 2, 4 }, Variant{ "fewer walls", 4, 2 }, Variant{ "no walls", 2, 0 });
    CAPTURE(variant.name);

    Print hard_print, taper_print;
    Model hard_model, taper_model;
    const DynamicPrintConfig config = wall_taper_config("arachne", variant.part_wall_loops);
    part_with_wall_modifier(hard_print, hard_model, config, wall_modifier_config({ { "wall_loops", variant.modifier_wall_loops } }));
    part_with_wall_modifier(taper_print, taper_model, config,
                            wall_modifier_config({ { "wall_loops", variant.modifier_wall_loops }, { "wall_thickness_transition", "taper" } }));
    const Layer *hard = layer_at(hard_print, taper_layer_z);
    const Layer *taper = layer_at(taper_print, taper_layer_z);
    REQUIRE(hard != nullptr);
    REQUIRE(taper != nullptr);

    // On Default, at least one wall of each region with walls along the 14mm of the strip.
    const size_t hard_regions = variant.modifier_wall_loops > 0 ? 2 : 1;
    CHECK(buried_wall_length(*hard) > double(hard_regions) * 14.);
    CHECK(regions_with_walls(*hard) == hard_regions);
    CHECK_THAT(buried_wall_length(*taper), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK(regions_with_walls(*taper) == 1);
    CHECK(perimeter_warnings(taper_print).empty());
}

// The taper ratio only acts with the Taper transition, so a modifier on Default slices as one that sets neither key.
TEST_CASE("A modifier on the Default transition slices as one without the wall thickness transition settings", "[Perimeters][WallTaper]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    Print unset_print, hard_print;
    Model unset_model, hard_model;
    part_with_wall_modifier(unset_print, unset_model, wall_taper_config(wall_generator), wall_modifier_config({}));
    part_with_wall_modifier(hard_print, hard_model, wall_taper_config(wall_generator),
                            wall_modifier_config({ { "wall_thickness_transition", "default" }, { "wall_transition_taper_ratio", 5. } }));
    const SliceLengths unset = slice_lengths(unset_print);
    const SliceLengths hard  = slice_lengths(hard_print);
    REQUIRE(unset.perimeters.size() == hard.perimeters.size());
    CHECK_THAT(max_difference(unset.perimeters, hard.perimeters), Catch::Matchers::WithinAbs(0., 1.));
    CHECK_THAT(max_difference(unset.fills,      hard.fills),      Catch::Matchers::WithinAbs(0., 1.));
    CHECK(perimeter_warnings(hard_print).empty());
}

// Over two parts with different wall counts, a modifier with the Taper transition gets a region per base wall count, and
// each one shares the walls of its own part.
TEST_CASE("A modifier with the Taper transition over parts with different wall counts shares the walls of each part", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ 2, 3 }),
                               { modifier_box(15., 25., wall_modifier_config({ { "wall_thickness_transition", "taper" } })) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);

    CHECK(taper_bases(print) == std::vector<int>{ 2, 3 });
    CHECK_THAT(buried_wall_length(*layer, 15.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK_THAT(buried_wall_length(*layer, 25.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK(perimeter_warnings(print).empty());
}

// The base wall count only splits the modifier's regions where the parts differ.
TEST_CASE("A modifier with the Taper transition over parts with the same wall count keeps one region", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ 2, 2 }),
                               { modifier_box(15., 25., wall_modifier_config({ { "wall_thickness_transition", "taper" } })) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);

    CHECK(taper_bases(print) == std::vector<int>{ 2 });
    CHECK_THAT(buried_wall_length(*layer, 15.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK_THAT(buried_wall_length(*layer, 25.), Catch::Matchers::WithinAbs(0., 0.5));
}

// The key of the modifier's region follows the part's wall count, the object's wall generator and spiral vase mode,
// so changing one re-keys the region and the modifier's walls keep merging with the part's, or stop where the Taper
// is not active.
TEST_CASE("Changing the part's wall count, the wall generator or spiral vase mode re-keys the region of a modifier on the Taper transition", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    DynamicPrintConfig config = wall_taper_config("arachne");
    part_with_wall_modifier(print, model, config, wall_modifier_config({ { "wall_thickness_transition", "taper" } }));
    REQUIRE(taper_bases(print) == std::vector<int>{ 2 });
    REQUIRE(layer_at(print, taper_layer_z) != nullptr);
    REQUIRE(regions_with_walls(*layer_at(print, taper_layer_z)) == 1);

    SECTION("the part's wall count") {
        ModelVolume *part = model.objects.front()->volumes.front();
        REQUIRE(part->is_model_part());
        part->config.set("wall_loops", 3);
        print.apply(model, config);
        CHECK(taper_bases(print) == std::vector<int>{ 3 });
        CHECK(print.objects().front()->is_step_done(posSlice));
        CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));

        print.process();
        REQUIRE(layer_at(print, taper_layer_z) != nullptr);
        CHECK_THAT(buried_wall_length(*layer_at(print, taper_layer_z)), Catch::Matchers::WithinAbs(0., 0.5));
        CHECK(regions_with_walls(*layer_at(print, taper_layer_z)) == 1);
    }

    SECTION("the wall generator") {
        config.set_deserialize_strict({ { "wall_generator", "classic" } });
        print.apply(model, config);
        CHECK(taper_bases(print).empty());
        print.process();
        REQUIRE(layer_at(print, taper_layer_z) != nullptr);
        CHECK(buried_wall_length(*layer_at(print, taper_layer_z)) > 2. * 14.);
        CHECK(regions_with_walls(*layer_at(print, taper_layer_z)) == 2);

        config.set_deserialize_strict({ { "wall_generator", "arachne" } });
        print.apply(model, config);
        CHECK(taper_bases(print) == std::vector<int>{ 2 });
        print.process();
        REQUIRE(layer_at(print, taper_layer_z) != nullptr);
        CHECK_THAT(buried_wall_length(*layer_at(print, taper_layer_z)), Catch::Matchers::WithinAbs(0., 0.5));
        CHECK(regions_with_walls(*layer_at(print, taper_layer_z)) == 1);
    }

    // Spiral vase mode builds no taper band, so the modifier is not keyed into the part's walls.
    SECTION("spiral vase mode") {
        config.set_deserialize_strict({ { "spiral_mode", 1 } });
        print.apply(model, config);
        CHECK(taper_bases(print).empty());

        config.set_deserialize_strict({ { "spiral_mode", 0 } });
        print.apply(model, config);
        CHECK(taper_bases(print) == std::vector<int>{ 2 });
    }
}

// Only Arachne walls follow the taper, so with Classic validation warns once per object, however many Taper modifiers it
// has. Locally reinforced walls contradict spiral vase mode, which prints a single continuous wall, so there validation
// rejects a Taper modifier instead of falling back.
TEST_CASE("Print validation reports a Taper transition that the wall generator or spiral vase mode rules out", "[Perimeters][WallTaper]")
{
    struct Variant { const char *wall_generator; const char *transition; bool spiral_mode; bool error; size_t classic_warnings; };
    const Variant variant = GENERATE(
        Variant{ "classic", "taper", false, false, 1 },
        Variant{ "arachne", "taper", false, false, 0 },
        Variant{ "classic", "default", false, false, 0 },
        Variant{ "arachne", "taper", true,  true,  0 },
        Variant{ "classic", "taper", true,  true,  0 },
        Variant{ "arachne", "default", true,  false, 0 });
    CAPTURE(variant.wall_generator, variant.transition, variant.spiral_mode);

    // Resetting the extruder at each layer keeps relative extrusion from failing validation before the messages are raised.
    DynamicPrintConfig config = wall_taper_config(variant.wall_generator);
    config.set_deserialize_strict({ { "spiral_mode", variant.spiral_mode ? 1 : 0 }, { "layer_change_gcode", "G92 E0" } });
    const DynamicPrintConfig modifier = wall_modifier_config({ { "wall_thickness_transition", variant.transition } });
    Print print;
    Model model;
    apply_parts_with_modifiers(print, model, config, wall_parts({ -1 }), { modifier_box(15., 25., modifier), modifier_box(-5., 5., modifier) });

    std::vector<StringObjectException> warnings;
    const StringObjectException result = print.validate(&warnings);
    if (variant.error) {
        CHECK_THAT(result.string, Catch::Matchers::ContainsSubstring("has a modifier with a tapered wall"));
        CHECK_THAT(result.string, Catch::Matchers::ContainsSubstring("can't be used with Spiral vase mode"));
        CHECK(result.opt_key == "wall_thickness_transition");
        // The error replaces the fallback warning.
        CHECK(std::none_of(warnings.begin(), warnings.end(), [](const StringObjectException &w) { return w.opt_key == "wall_generator"; }));
    } else {
        CHECK(result.string.empty());
    }
    CHECK((size_t)std::count_if(warnings.begin(), warnings.end(), [](const StringObjectException &warning) {
        return warning.opt_key == "wall_generator" && warning.string.find("tapered walls of object") != std::string::npos; }) == variant.classic_warnings);
}

// With Classic a modifier on the Taper transition keeps its region apart from the part's and walls its own outline, as on Default.
TEST_CASE("With the Classic wall generator a modifier on the Taper transition slices as one on the Default transition", "[Perimeters][WallTaper]")
{
    const int modifier_wall_loops = GENERATE(4, 1, 0);
    CAPTURE(modifier_wall_loops);

    Print hard_print, taper_print;
    Model hard_model, taper_model;
    part_with_wall_modifier(hard_print, hard_model, wall_taper_config("classic"), wall_modifier_config({ { "wall_loops", modifier_wall_loops } }));
    part_with_wall_modifier(taper_print, taper_model, wall_taper_config("classic"),
                            wall_modifier_config({ { "wall_loops", modifier_wall_loops }, { "wall_thickness_transition", "taper" } }));
    CHECK(taper_bases(taper_print).empty());
    const SliceLengths hard = slice_lengths(hard_print);
    const SliceLengths taper = slice_lengths(taper_print);
    REQUIRE(hard.perimeters.size() == taper.perimeters.size());
    CHECK_THAT(max_difference(hard.perimeters, taper.perimeters), Catch::Matchers::WithinAbs(0., 1.));
    CHECK_THAT(max_difference(hard.fills,      taper.fills),      Catch::Matchers::WithinAbs(0., 1.));
    const Layer *layer = layer_at(taper_print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK(buried_wall_length(*layer) > 14.);
    CHECK(perimeter_warnings(taper_print).empty());
}

// The wall thickness transition and its taper ratio are applied when the walls are generated, so switching a modifier to
// the Taper transition, back to Default, or to a taper ratio of 0, which keeps the hard step and warns, regenerates the
// walls from the existing slices.
TEST_CASE("Switching a modifier's wall thickness transition or taper ratio regenerates its walls without reslicing", "[Perimeters][WallTaper]")
{
    struct Variant { const char *name; const char *before; const char *after; double after_taper_ratio; };
    const Variant variant = GENERATE(Variant{ "default to taper", "default", "taper", 10. }, Variant{ "taper to default", "taper", "default", 10. },
                                     Variant{ "taper ratio to 0", "taper", "taper", 0. });
    CAPTURE(variant.name);
    // The modifier's outline is walled where its region keeps its own walls, and not where it shares the part's.
    auto check_walls = [](const Print &print, bool shared) {
        const Layer *layer = layer_at(print, taper_layer_z);
        REQUIRE(layer != nullptr);
        if (shared)
            CHECK_THAT(buried_wall_length(*layer), Catch::Matchers::WithinAbs(0., 0.5));
        else
            CHECK(buried_wall_length(*layer) > 2. * 14.);
    };

    Print print;
    Model model;
    const DynamicPrintConfig config = wall_taper_config("arachne");
    part_with_wall_modifier(print, model, config, wall_modifier_config({ { "wall_thickness_transition", variant.before }, { "wall_transition_taper_ratio", 10. } }));
    check_walls(print, std::string(variant.before) == "taper");

    ModelVolume *modifier = model.objects.front()->volumes.back();
    REQUIRE(modifier->is_modifier());
    modifier->config.apply(wall_modifier_config({ { "wall_thickness_transition", variant.after }, { "wall_transition_taper_ratio", variant.after_taper_ratio } }));
    print.apply(model, config);
    const bool shared = std::string(variant.after) == "taper" && variant.after_taper_ratio > 0.;
    CHECK(taper_bases(print).empty() == ! shared);
    CHECK(print.objects().front()->is_step_done(posSlice));
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));

    print.process();
    check_walls(print, shared);
    CHECK(perimeter_warnings(print).empty() == (shared || std::string(variant.after) == "default"));
}

// The piece of the modifier over the part with 3 walls has as many walls as the part with 2, which it must not join.
TEST_CASE("A modifier with the Taper transition shares walls only with the part it is keyed to, not with a part of its own wall count", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ 2, 3 }),
                               { modifier_box(15., 25., wall_modifier_config({ { "wall_loops", 2 }, { "wall_thickness_transition", "taper" } })) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK(taper_bases(print) == std::vector<int>{ 2, 3 });
    CHECK_THAT(buried_wall_length(*layer, 25.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK_THAT(buried_wall_length(*layer, 15.), Catch::Matchers::WithinAbs(0., 0.5));
}

// The part with 4 walls comes first, and the modifier over the other part has 4 walls too.
TEST_CASE("A modifier with the Taper transition is not taken by an earlier part of its own wall count", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ 4, 2 }),
                               { modifier_box(25., 35., wall_modifier_config({ { "wall_thickness_transition", "taper" } })) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK_THAT(buried_wall_length(*layer, 25.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK_THAT(buried_wall_length(*layer, 35.), Catch::Matchers::WithinAbs(0., 0.5));
}

// A modifier with 6 walls inside one with 4, both with the Taper transition, on a part with 2: all three share walls.
TEST_CASE("Nested modifiers with Taper transitions share the part's walls", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { modifier_box(10., 30., wall_modifier_config({ { "wall_thickness_transition", "taper" } })),
                                 modifier_box(14., 30., wall_modifier_config({ { "wall_loops", 6 }, { "wall_thickness_transition", "taper" } })) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK_THAT(buried_wall_length(*layer, 10.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK_THAT(buried_wall_length(*layer, 14.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK(regions_with_walls(*layer) == 1);
    CHECK(perimeter_warnings(print).empty());
}

// The transition is the modifier's own setting: one nested inside a modifier with the Taper transition, which does not
// set it, keeps the hard step.
TEST_CASE("A modifier nested inside one with the Taper transition does not inherit it", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { modifier_box(10., 30., wall_modifier_config({ { "wall_thickness_transition", "taper" } })),
                                 modifier_box(14., 30., wall_modifier_config({ { "wall_loops", 6 } })) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    // Only the outer modifier is keyed.
    CHECK(taper_bases(print) == std::vector<int>{ 2 });
    CHECK_THAT(buried_wall_length(*layer, 10.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK(buried_wall_length(*layer, 14.) > 2. * 14.);
}

// The part supplies the walls of the merged group even where the modifier's denser infill would otherwise pick the
// modifier's settings, so the walls are those of a modifier with the part's infill.
TEST_CASE("The part supplies the walls a modifier with the Taper transition and denser infill shares", "[Perimeters][WallTaper]")
{
    Print sparse_print, dense_print;
    Model sparse_model, dense_model;
    slice_parts_with_modifiers(sparse_print, sparse_model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { modifier_box(15., 25., wall_modifier_config({ { "wall_thickness_transition", "taper" }, { "sparse_infill_density", "15%" } })) });
    slice_parts_with_modifiers(dense_print, dense_model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { modifier_box(15., 25., wall_modifier_config({ { "wall_thickness_transition", "taper" }, { "sparse_infill_density", "50%" } })) });
    const SliceLengths sparse = slice_lengths(sparse_print);
    const SliceLengths dense  = slice_lengths(dense_print);
    REQUIRE(sparse.perimeters.size() == dense.perimeters.size());
    CHECK_THAT(max_difference(sparse.perimeters, dense.perimeters), Catch::Matchers::WithinAbs(0., 1.));
}

// Where the modifier covers the whole cross-section of its part, it is walled on its own, and the part beside it with
// as many walls as the modifier does not take it in: the boundary between the two keeps its walls.
TEST_CASE("A modifier with the Taper transition covering its part's whole cross-section is walled on its own", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    // Covers the part at x = 0..20 from z = 1 up.
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ 2, 4 }),
                               { ModifierBox{ -5., 20., 1., 3., wall_modifier_config({ { "wall_thickness_transition", "taper" } }) } });
    const Layer *covered = layer_at(print, 1.6);
    REQUIRE(covered != nullptr);
    CHECK(regions_with_walls(*covered) == 2);
    CHECK(buried_wall_length(*covered, 20.) > 2. * 14.);
}

// The transition is a modifier's own setting: set in the process or on a part it keys no region.
TEST_CASE("The Taper transition set in the process or on a part keys no region", "[Perimeters][WallTaper]")
{
    const std::string where = GENERATE("process", "part");
    CAPTURE(where);

    DynamicPrintConfig config = wall_taper_config("arachne");
    DynamicPrintConfig taper;
    taper.set_deserialize_strict({ { "wall_thickness_transition", "taper" } });
    if (where == "process")
        config.apply(taper);
    Print print;
    Model model;
    apply_parts_with_modifiers(print, model, config, { where == "part" ? taper : DynamicPrintConfig() }, { modifier_box(15., 25., wall_modifier_config({})) });
    CHECK(taper_bases(print).empty());
}

// Fuzzy skin painting copies the modifier's region, key included, so the copy shares the walls like the original.
TEST_CASE("A fuzzy skin painted copy of a modifier region with the Taper transition keeps its key", "[Perimeters][WallTaper]")
{
    DynamicPrintConfig config = wall_taper_config("arachne");
    config.set_deserialize_strict({ { "fuzzy_skin", "external" } });
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, config, wall_parts({ -1 }),
                               { modifier_box(15., 25., wall_modifier_config({ { "wall_thickness_transition", "taper" } })) },
                               [](ModelObject &object) {
                                   ModelVolume     &part = *object.volumes.front();
                                   TriangleSelector selector(part.mesh());
                                   selector.set_facet(0, EnforcerBlockerType::FUZZY_SKIN);
                                   part.fuzzy_skin_facets.set(selector);
                               });
    // The modifier's region and its fuzzy skin copy.
    CHECK(taper_bases(print) == std::vector<int>{ 2, 2 });
}

// Default is the transition of a modifier that sets neither key, the Taper transition only acts set on a modifier, and the
// key of a Taper modifier changing no wall count leaves it as a modifier on Default, so none of these changes a single
// command of the G-code.
TEST_CASE("Without a modifier changing the wall count on the Taper transition the G-code is that of a slice without the Taper settings", "[Perimeters][WallTaper]")
{
    const char       *wall_generator = GENERATE("classic", "arachne");
    const std::string case_name      = GENERATE("modifiers on Default", "Taper set in the process and on the part", "Taper modifier changing no wall count");
    CAPTURE(wall_generator, case_name);

    // Distinct wall speeds, so a change of a wall's role shows in the feed rates as well as in the role markers.
    DynamicPrintConfig plain_config = wall_taper_config(wall_generator);
    plain_config.set_deserialize_strict({ { "outer_wall_speed", "40" }, { "inner_wall_speed", "70" } });
    DynamicPrintConfig       keyed_config = plain_config;
    DynamicPrintConfig       keyed_part;
    std::vector<ModifierBox> plain_modifiers, keyed_modifiers;
    if (case_name == "modifiers on Default") {
        // One modifier adding walls and one removing them.
        plain_modifiers = { modifier_box(15., 25., wall_modifier_config({})), modifier_box(-5., 5., wall_modifier_config({ { "wall_loops", 1 } })) };
        keyed_modifiers = { modifier_box(15., 25., wall_modifier_config({ { "wall_thickness_transition", "default" }, { "wall_transition_taper_ratio", 5. } })),
                            modifier_box(-5., 5., wall_modifier_config({ { "wall_loops", 1 }, { "wall_thickness_transition", "default" },
                                                                         { "wall_transition_taper_ratio", 5. } })) };
    } else if (case_name == "Taper set in the process and on the part") {
        keyed_config.set_deserialize_strict({ { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 5. } });
        keyed_part.set_deserialize_strict({ { "wall_thickness_transition", "taper" } });
    } else {
        // A modifier region of its own, which by itself splits the part's walls and fills, so that only the key differs.
        DynamicPrintConfig plain_modifier, keyed_modifier;
        plain_modifier.set_deserialize_strict({ { "wall_transition_taper_ratio", 5. } });
        keyed_modifier = plain_modifier;
        keyed_modifier.set_deserialize_strict({ { "wall_thickness_transition", "taper" } });
        plain_modifiers = { modifier_box(15., 25., plain_modifier) };
        keyed_modifiers = { modifier_box(15., 25., keyed_modifier) };
    }

    Print plain_print, keyed_print;
    Model plain_model, keyed_model;
    slice_parts_with_modifiers(plain_print, plain_model, plain_config, { DynamicPrintConfig() }, plain_modifiers);
    slice_parts_with_modifiers(keyed_print, keyed_model, keyed_config, { keyed_part }, keyed_modifiers);
    const std::vector<std::string> plain = gcode_commands(gcode(plain_print));
    const std::vector<std::string> keyed = gcode_commands(gcode(keyed_print));
    REQUIRE(plain.size() > 1000);
    const std::string difference = first_difference(plain, keyed);
    CAPTURE(difference);
    CHECK(difference.empty());
}

namespace {

// A wall crossing the layer's y = 0 side: how far in from the side, its place in the extrusion order, its inset and
// whether it is an outer wall.
struct SideCrossing
{
    double           depth;
    size_t           order;
    int              inset;
    bool             external;
    // The insets of all pieces of the wall there.
    std::vector<int> insets;
    // Whether the extrusion starts or ends within the strip, as the pieces of a wall do at a split.
    bool             ends_here = false;
};

// The pieces of the layer's walls within a 0.02mm wide strip across its y = 0 side at x mm from the part's -X side,
// running from 1mm outside the side to 3mm inside it, from the outside in.
std::vector<SideCrossing> raw_side_crossings(const Layer &layer, double x)
{
    const BoundingBox part = get_extents(layer.lslices);
    const BoundingBox strip(Point(part.min.x() + scaled<coord_t>(x - 0.01), part.min.y() - scaled<coord_t>(1.)),
                            Point(part.min.x() + scaled<coord_t>(x + 0.01), part.min.y() + scaled<coord_t>(3.)));
    std::vector<SideCrossing> crossings;
    size_t                    order = 0;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
            const Polylines whole     = entity->as_polylines();
            bool            ends_here = false;
            for (const Polyline &polyline : whole)
                ends_here = ends_here || strip.contains(polyline.first_point()) || strip.contains(polyline.last_point());
            for (const Polyline &piece : intersection_pl(whole, strip.polygon()))
                crossings.push_back({ unscaled<double>(piece.first_point().y() + piece.last_point().y()) / 2. - unscaled<double>(part.min.y()),
                                      order, entity->inset_idx, entity->role() == erExternalPerimeter, { entity->inset_idx }, ends_here });
            ++ order;
        }
    std::sort(crossings.begin(), crossings.end(), [](const SideCrossing &a, const SideCrossing &b) { return a.depth < b.depth; });
    return crossings;
}

// The walls the layer lays across its y = 0 side at x mm from the part's -X side, from the outside in. Pieces less than
// 0.1mm apart are one wall, split where its inset changes; it takes the order and inset of the piece extruded first.
std::vector<SideCrossing> side_crossings(const Layer &layer, double x)
{
    std::vector<SideCrossing> walls;
    for (const SideCrossing &crossing : raw_side_crossings(layer, x))
        if (walls.empty() || crossing.depth - walls.back().depth > 0.1)
            walls.push_back(crossing);
        else {
            std::vector<int> insets = std::move(walls.back().insets);
            insets.push_back(crossing.inset);
            if (crossing.order < walls.back().order)
                walls.back() = crossing;
            walls.back().insets = std::move(insets);
        }
    return walls;
}

// Where the layer lays two walls on top of each other across its y = 0 side at x mm from the part's -X side: pieces of
// two walls less than a quarter of a spacing apart, where the walls of a bead count transition squeeze closer than
// half a spacing without lying on each other. A wall that starts or ends there is a split point of the wall or the tip of
// a bead count transition, where walls meet, and one wall doubling back is not two walls.
bool walls_overlap_across_side(const Layer &layer, double x, double spacing)
{
    const std::vector<SideCrossing> crossings = raw_side_crossings(layer, x);
    for (size_t i = 1; i < crossings.size(); ++ i)
        if (crossings[i].depth - crossings[i - 1].depth < 0.25 * spacing && crossings[i].order != crossings[i - 1].order &&
            ! crossings[i].ends_here && ! crossings[i - 1].ends_here)
            return true;
    return false;
}

// Number of walls the layer lays across its y = 0 side at x mm from the part's -X side, see side_crossings().
size_t walls_across_side(const Layer &layer, double x)
{
    return side_crossings(layer, x).size();
}

// The spacing of the 0.45mm wide walls 0.2mm high of wall_taper_config().
const double taper_wall_spacing = 0.45 - 0.2 * (1. - 0.25 * M_PI);

// Where, from x = 17.5 outward to x = 8 mm in 0.1mm steps, the layer lays two walls on top of each other across its side.
std::string overlapping_walls(const Layer &layer)
{
    std::string overlapped;
    for (double x = 17.5; x >= 8.; x -= 0.1)
        if (walls_overlap_across_side(layer, x, taper_wall_spacing))
            overlapped += "x=" + std::to_string(x) + "; ";
    return overlapped;
}

} // namespace

// Alternate extra wall adds a wall only with sparse infill to alternate it with, as in process_arachne().
TEST_CASE("The taper walls apply without a warning where alternate extra wall has no sparse infill to act on", "[Perimeters][WallTaper]")
{
    DynamicPrintConfig config = wall_taper_config("arachne");
    config.set_deserialize_strict({ { "alternate_extra_wall", 1 }, { "sparse_infill_density", "0%" } });
    Print print;
    Model model;
    part_with_wall_modifier(print, model, config, wall_modifier_config({ { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 5. } }));
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK(walls_across_side(*layer, 17.5) == 4);
    CHECK(perimeter_warnings(print).empty());
}

TEST_CASE("A steep taper raises the transition angle no further than the option allows", "[Perimeters][WallTaper]")
{
    const double max_angle = print_config_def.get("wall_transition_angle")->max;
    CHECK_THAT(wall_band_transition_angle(10.f, 0.5), Catch::Matchers::WithinAbs(max_angle, 1e-3));
    // A gentle taper raises it only by what it needs.
    CHECK_THAT(wall_band_transition_angle(10.f, 10.), Catch::Matchers::WithinAbs(std::atan(0.1) * 180. / M_PI + 5., 1e-3));

    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_taper_config("arachne"),
                            wall_modifier_config({ { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 0.5 } }));
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK(walls_across_side(*layer, 17.5) == 4);
}

namespace {

// The taper fixture of the tests below: the part's 2 walls rising to 4 in the modifier, over a taper 5 bead widths
// long per wall.
DynamicPrintConfig wall_taper_modifier_config()
{
    return wall_modifier_config({ { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 5. } });
}

// Length of the G-code's extrusions of one feature type, such as "Outer wall".
double feature_length(const std::string &gcode, const std::string &feature)
{
    double      length = 0.;
    std::string current;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string &raw = line.raw();
        for (const std::string_view tag : { std::string_view("; FEATURE: "), std::string_view(";TYPE:") })
            if (raw.rfind(tag, 0) == 0)
                current = raw.substr(tag.size());
        if (current == feature && line.extruding(self))
            length += line.dist_XY(self);
    });
    return length;
}

// How far in from the part's y = 0 side `area` starts at x mm from the part's -X side.
double depth_from_side(const Layer &layer, const ExPolygons &area, double x)
{
    const BoundingBox part = get_extents(layer.lslices);
    const coord_t     px   = part.min.x() + scaled<coord_t>(x);
    const Polyline    probe(Point(px, part.min.y() - scaled<coord_t>(1.)), Point(px, part.center().y()));
    coord_t           first = part.center().y();
    for (const Polyline &piece : intersection_pl(Polylines{ probe }, area))
        first = std::min({ first, piece.first_point().y(), piece.last_point().y() });
    return unscaled<double>(first - part.min.y());
}

// How far the infill runs into the walls at x mm from the part's -X side: the region the walls leave unfilled
// minus the infill region, measured in from the y = 0 side.
double infill_wall_overlap_at(const Layer &layer, double x)
{
    ExPolygons infill, unfilled;
    for (const LayerRegion *region : layer.regions()) {
        append(infill, region->fill_expolygons);
        append(unfilled, region->fill_no_overlap_expolygons);
    }
    return depth_from_side(layer, union_ex(unfilled), x) - depth_from_side(layer, union_ex(infill), x);
}

} // namespace

// Arachne walls the band from both of its edges, but only its edge on the slice contour is an outer wall.
TEST_CASE("A layer with a taper band has one closed outer wall per contour", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_taper_config("arachne"), wall_taper_modifier_config());
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);

    size_t contours = 0;
    for (const ExPolygon &island : layer->lslices)
        contours += 1 + island.holes.size();
    size_t outer_loops = 0, outer_open = 0;
    for (const LayerRegion *region : layer->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (entity->role() == erExternalPerimeter)
                ++ (entity->is_loop() ? outer_loops : outer_open);
    CHECK(contours == 1);
    CHECK(outer_loops == contours);
    CHECK(outer_open == 0);

    // The G-code lays one outer wall loop, 0.45mm wide, around the 20x20 contour, give or take the seam gap.
    const double outer_wall = feature_length(layer_gcode(gcode(print), print_z), "Outer wall");
    CHECK_THAT(outer_wall, Catch::Matchers::WithinAbs(4. * (20. - 0.45), 1.));
}

// Inset 0 is the outer wall and each wall further in takes the next inset, through the zone, the taper and beyond.
TEST_CASE("A layer with a taper band numbers its walls inward from the outer wall", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_taper_config("arachne"), wall_taper_modifier_config());
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);

    REQUIRE(walls_across_side(*layer, 17.5) == 4);
    // Where the walls across the side, from the outside in, are not insets 0, 1, 2...
    std::string misnumbered;
    for (double x = 17.5; x >= 8.; x -= 0.1) {
        std::string insets;
        bool        in_order = true;
        int         next     = 0;
        // Where a wall is split, either piece may take its place.
        for (const SideCrossing &wall : side_crossings(*layer, x)) {
            in_order = in_order && std::find(wall.insets.begin(), wall.insets.end(), next ++) != wall.insets.end();
            insets += " " + std::to_string(wall.inset);
        }
        if (! in_order)
            misnumbered += "x=" + std::to_string(x) + ":" + insets + "; ";
    }
    CAPTURE(misnumbered);
    CHECK(misnumbered.empty());
    const std::string overlapped = overlapping_walls(*layer);
    CAPTURE(overlapped);
    CHECK(overlapped.empty());
}

// The infill overlaps the walls by a share of the inner wall spacing wherever there is more than one wall. A band
// numbered from both edges would count half its walls, and use the outer wall spacing at 2 walls.
TEST_CASE("The infill overlaps the walls of a taper band as it does stock walls of the same count", "[Perimeters][WallTaper]")
{
    // Outer walls narrower than the inner ones, so an overlap taken from the outer wall spacing shows.
    DynamicPrintConfig config = wall_taper_config("arachne", 1);
    config.set_deserialize_strict({ { "outer_wall_line_width", 0.42 }, { "inner_wall_line_width", 0.5 }, { "line_width", 0.5 },
                                    { "infill_wall_overlap", "50%" } });

    Print stock_print, taper_print;
    Model stock_model, taper_model;
    slice_parts_with_modifiers(stock_print, stock_model, config, wall_parts({ 2 }), {});
    part_with_wall_modifier(taper_print, taper_model, config,
                            wall_modifier_config({ { "wall_loops", 2 }, { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 5. } }));
    const Layer *stock = layer_at(stock_print, taper_layer_z);
    const Layer *taper  = layer_at(taper_print, taper_layer_z);
    REQUIRE(stock != nullptr);
    REQUIRE(taper != nullptr);

    // In the zone the band has the stock layer's 2 walls.
    REQUIRE(walls_across_side(*stock, 17.5) == 2);
    REQUIRE(walls_across_side(*taper, 17.5) == 2);
    const double stock_overlap = infill_wall_overlap_at(*stock, 17.5);
    // Half the inner wall spacing: 0.5mm wide, 0.2mm high.
    CHECK_THAT(stock_overlap, Catch::Matchers::WithinAbs(0.5 * (0.5 - 0.2 * (1. - 0.25 * M_PI)), 0.01));
    CHECK_THAT(infill_wall_overlap_at(*taper, 17.5), Catch::Matchers::WithinAbs(stock_overlap, 0.01));
}

// Each wall sequence orders the band's walls as it orders stock walls, by their depth from the outer wall.
TEST_CASE("A layer with a taper band prints its walls in the wall sequence order", "[Perimeters][WallTaper]")
{
    const std::string wall_sequence = GENERATE("inner wall/outer wall", "outer wall/inner wall", "inner-outer-inner wall");
    CAPTURE(wall_sequence);

    DynamicPrintConfig config = wall_taper_config("arachne");
    config.set_deserialize_strict({ { "wall_sequence", wall_sequence } });
    Print print;
    Model model;
    part_with_wall_modifier(print, model, config, wall_taper_modifier_config());
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);

    // In the zone, the 4 walls by depth, then in extrusion order.
    std::vector<SideCrossing> walls = side_crossings(*layer, 17.5);
    REQUIRE(walls.size() == 4);
    std::vector<std::pair<size_t, int>> order_and_depth;
    for (size_t depth = 0; depth < walls.size(); ++ depth)
        order_and_depth.emplace_back(walls[depth].order, int(depth));
    std::sort(order_and_depth.begin(), order_and_depth.end());
    std::vector<int> printed;
    for (const auto &[order, depth] : order_and_depth)
        printed.push_back(depth);
    CHECK(printed == wall_sequence_insets(wall_sequence, false, 3));
}

// A piece of a wall shorter than a bead cannot be printed as one, so the wall's neighbouring piece takes it over.
TEST_CASE("A layer with a taper band has no wall piece shorter than the wall spacing", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_taper_config("arachne"), wall_taper_modifier_config());
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);

    // Only the pieces of a wall split where its depth changes are merged when short; an open Arachne wall that is
    // short to begin with is left alone. A split piece ends at a point it shares with the neighbouring piece of the
    // same wall, which has another inset, so the check is on open walls that meet another open wall of a different
    // inset at one of their ends.
    // flatten() returns a collection that owns its entities, so keep each one alive while `open` points into it.
    std::vector<ExtrusionEntityCollection> walls;
    for (const LayerRegion *region : layer->regions())
        walls.emplace_back(region->perimeters.flatten());
    std::vector<const ExtrusionEntity *> open;
    for (const ExtrusionEntityCollection &collection : walls)
        for (const ExtrusionEntity *entity : collection.entities)
            if (! entity->is_loop())
                open.push_back(entity);
    size_t pieces = 0;
    double shortest = std::numeric_limits<double>::max();
    for (const ExtrusionEntity *entity : open) {
        const bool split = std::any_of(open.begin(), open.end(), [entity](const ExtrusionEntity *other) {
            return other != entity && other->inset_idx != entity->inset_idx &&
                   (other->first_point() == entity->first_point() || other->first_point() == entity->last_point() ||
                    other->last_point() == entity->first_point() || other->last_point() == entity->last_point());
        });
        if (split) {
            ++ pieces;
            shortest = std::min(shortest, unscaled<double>(total_length(entity->as_polylines())));
        }
    }
    REQUIRE(pieces > 0);
    CHECK(shortest >= taper_wall_spacing);
}

namespace {

// The taper band fixture of the tests below: wall_taper_config() with every setting Arachne's bead count transitions,
// the bead widths and the flow depend on.
DynamicPrintConfig wall_band_config(int part_wall_loops = 2)
{
    DynamicPrintConfig config = wall_taper_config("arachne", part_wall_loops);
    config.set_deserialize_strict({
        { "min_bead_width",                   "85%" },
        { "min_feature_size",                 "25%" },
        { "wall_transition_length",           "100%" },
        { "wall_transition_angle",            10 },
        { "wall_transition_filter_deviation", "25%" },
        { "wall_distribution_count",          1 },
        { "precise_outer_wall",               0 },
        { "inner_wall_speed",                 "60" },
        { "filament_max_volumetric_speed",    "12" },
    });
    return config;
}

// The taper ratio of wall_taper_modifier_config().
const double modifier_taper_ratio = 5.;
// The modifier of part_with_wall_modifier() crosses the part along x = 15, and its zone lies beyond.
const double zone_x = 15.;
// The width of the walls of wall_taper_config(), the bead width the tolerances below are given in.
const double taper_wall_width = 0.45;

// The brick bond shift of a layer, in taper ratios times the bead width: towards the zone on even layers, away from it
// on odd ones.
double brick_bond_shift(const Layer &layer) { return layer.id() % 2 == 0 ? 0.25 : -0.25; }

// How far out from the zone the taper of a zone with `zone_loops` walls has the thickness `t` on `layer`. The thickness
// changes by one bead width w every taper ratio of bead widths, see wall_taper_thickness(), and the brick bond shifts
// the whole taper.
double taper_distance(double t, int zone_loops, const Layer &layer)
{
    const double w = taper_wall_spacing;
    return std::abs(zone_loops * w - t) * modifier_taper_ratio - brick_bond_shift(layer) * modifier_taper_ratio * w;
}

// The Arachne parameters of `config` on layer `layer_id`, as the perimeter generator takes them.
Arachne::WallToolPathsParams arachne_params(const DynamicPrintConfig &config, size_t layer_id)
{
    PrintObjectConfig object_config;
    object_config.apply(config, true);
    PrintConfig print_config;
    print_config.apply(config, true);
    return Arachne::make_paths_params(int(layer_id), object_config, print_config);
}

// Arachne's beading strategy for the band of a zone with `zone_loops` walls, made as Arachne::WallToolPaths makes it
// from what wall_band_paths() passes it: beads one wall spacing wide, the transition angle raised above the taper's.
Arachne::BeadingStrategyPtr band_beading_strategy(const DynamicPrintConfig &config, size_t layer_id, int zone_loops)
{
    const Arachne::WallToolPathsParams params = arachne_params(config, layer_id);
    const float  width = Flow::rounded_rectangle_extrusion_width_from_spacing(float(taper_wall_spacing), float(config.opt_float("layer_height")));
    const double split = std::clamp(2. * params.min_bead_width / width - 1., 0.01, 0.99);
    const double add   = std::clamp(double(params.min_bead_width / width), 0.01, 0.99);
    return Arachne::BeadingStrategyFactory::makeStrategy(
        scaled<coord_t>(taper_wall_spacing), scaled<coord_t>(taper_wall_spacing), scaled<coord_t>(params.wall_transition_length),
        float(Geometry::deg2rad(wall_band_transition_angle(params.wall_transition_angle, modifier_taper_ratio))), Arachne::fill_outline_gaps,
        scaled<coord_t>(params.min_bead_width), scaled<coord_t>(params.min_feature_size), split, add, coord_t(2 * (zone_loops + 1)), 0,
        params.wall_distribution_count);
}

// The first x from the zone outward, in 0.05mm steps from x = 17.5 to x = 8, where the layer lays fewer than `walls`
// walls across its y = 0 side; x = 7 if there is none.
double first_x_below(const Layer &layer, size_t walls)
{
    for (double x = 17.5; x >= 8.; x -= 0.05)
        if (walls_across_side(layer, x) < walls)
            return x;
    return 7.;
}

// One extrusion of a wall of the layer.
struct WallPath
{
    Polyline polyline;
    // The extrusion width, and the spacing it lays the bead at.
    double   width;
    double   spacing;
    double   mm3_per_mm;
    bool     external;
    // Index of the wall it belongs to.
    size_t   wall;
};

std::vector<WallPath> wall_paths(const Layer &layer)
{
    std::vector<WallPath> out;
    size_t                wall = 0;
    for (const LayerRegion *region : layer.regions()) {
        const ExtrusionEntityCollection walls = region->perimeters.flatten();
        for (const ExtrusionEntity *entity : walls.entities) {
            ExtrusionPaths paths;
            if (const auto *loop = dynamic_cast<const ExtrusionLoop*>(entity))
                paths = loop->paths;
            else if (const auto *multi = dynamic_cast<const ExtrusionMultiPath*>(entity))
                paths = multi->paths;
            else if (const auto *path = dynamic_cast<const ExtrusionPath*>(entity))
                paths.push_back(*path);
            for (const ExtrusionPath &path : paths)
                out.push_back({ path.polyline.to_polyline(), path.width, path.width - path.height * (1. - 0.25 * M_PI), path.mm3_per_mm,
                                path.role() == erExternalPerimeter, wall });
            ++ wall;
        }
    }
    return out;
}

// The extrusion widths of the walls across the layer's y = 0 side at x mm from the part's -X side, from the outside
// in. Pieces less than 0.1mm apart are one wall, which takes the widest.
std::vector<double> side_widths(const Layer &layer, const std::vector<WallPath> &paths, double x)
{
    const BoundingBox part = get_extents(layer.lslices);
    const BoundingBox strip(Point(part.min.x() + scaled<coord_t>(x - 0.01), part.min.y() - scaled<coord_t>(1.)),
                            Point(part.min.x() + scaled<coord_t>(x + 0.01), part.min.y() + scaled<coord_t>(3.)));
    std::vector<std::pair<double, double>> crossings;
    for (const WallPath &path : paths)
        for (const Polyline &piece : intersection_pl(Polylines{ path.polyline }, strip.polygon()))
            crossings.emplace_back(unscaled<double>(piece.first_point().y() + piece.last_point().y()) / 2., path.width);
    std::sort(crossings.begin(), crossings.end());
    std::vector<double> widths;
    double              last_depth = 0.;
    for (const auto &[depth, width] : crossings) {
        if (widths.empty() || depth - last_depth > 0.1)
            widths.push_back(width);
        else
            widths.back() = std::max(widths.back(), width);
        last_depth = depth;
    }
    return widths;
}

// The footprint of a segment of a bead: a quad as wide as the bead's spacing, so that beads laid side by side at their
// spacing tile the area they fill.
void add_segment_footprint(Polygons &out, const Point &a, const Point &b, double width)
{
    const Vec2d  d   = (b - a).cast<double>();
    const double len = d.norm();
    if (len < SCALED_EPSILON)
        return;
    const Vec2d n = Vec2d(- d.y(), d.x()) / len;
    Polygon quad;
    quad.points = { Point((a.cast<double>() + n * 0.5 * width).cast<coord_t>()), Point((b.cast<double>() + n * 0.5 * width).cast<coord_t>()),
                    Point((b.cast<double>() - n * 0.5 * width).cast<coord_t>()), Point((a.cast<double>() - n * 0.5 * width).cast<coord_t>()) };
    if (quad.is_clockwise())
        quad.reverse();
    out.push_back(std::move(quad));
}

// The footprints of the walls, one set of polygons per wall.
std::vector<Polygons> footprints(const std::vector<WallPath> &paths)
{
    std::vector<Polygons> out;
    for (const WallPath &path : paths) {
        if (out.size() <= path.wall)
            out.resize(path.wall + 1);
        const double width = scaled<double>(path.spacing);
        for (size_t i = 1; i < path.polyline.size(); ++ i)
            add_segment_footprint(out[path.wall], path.polyline.points[i - 1], path.polyline.points[i], width);
    }
    return out;
}

// The area in mm^2 the walls cover more than once: the sum of their footprints minus the footprint of all of them.
double overlap_area(const std::vector<Polygons> &walls)
{
    double   sum = 0.;
    Polygons all;
    for (const Polygons &wall : walls) {
        sum += area(union_(wall));
        append(all, wall);
    }
    return (sum - area(union_(all))) * SCALING_FACTOR * SCALING_FACTOR;
}

// The area the layer's walls leave to the infill.
ExPolygons unfilled_area(const Layer &layer)
{
    ExPolygons unfilled;
    for (const LayerRegion *region : layer.regions())
        append(unfilled, region->fill_no_overlap_expolygons);
    return union_ex(unfilled);
}

// The wall length in mm the layer extrudes within x = x0..x1 from the part's -X side.
double wall_length_between(const Layer &layer, double x0, double x1)
{
    const BoundingBox part = get_extents(layer.lslices);
    const BoundingBox box(Point(part.min.x() + scaled<coord_t>(x0), part.min.y() - scaled<coord_t>(1.)),
                          Point(part.min.x() + scaled<coord_t>(x1), part.max.y() + scaled<coord_t>(1.)));
    Polylines walls;
    for (const LayerRegion *region : layer.regions())
        append(walls, region->perimeters.as_polylines());
    return unscaled<double>(total_length(intersection_pl(walls, box.polygon())));
}

// An end of an open wall that no other open wall starts or ends at: where a wall stops rather than going on as
// another piece of itself.
struct FreeEnd
{
    Point point;
    int   inset;
};

std::vector<FreeEnd> free_wall_ends(const Layer &layer)
{
    // flatten() returns a collection that owns its entities, so keep each one alive while `open` points into it.
    std::vector<ExtrusionEntityCollection> walls;
    for (const LayerRegion *region : layer.regions())
        walls.emplace_back(region->perimeters.flatten());
    std::vector<const ExtrusionEntity *> open;
    for (const ExtrusionEntityCollection &collection : walls)
        for (const ExtrusionEntity *entity : collection.entities)
            if (! entity->is_loop())
                open.push_back(entity);
    std::vector<FreeEnd> out;
    for (const ExtrusionEntity *entity : open)
        for (const Point &end : { entity->first_point(), entity->last_point() })
            if (std::none_of(open.begin(), open.end(), [entity, &end](const ExtrusionEntity *other) {
                    return other != entity && (other->first_point() == end || other->last_point() == end); }))
                out.push_back({ end, entity->inset_idx });
    return out;
}

// Distance in mm from `point` to the nearest edge of `area`.
double distance_to_edge(const Point &point, const ExPolygons &area)
{
    double best = std::numeric_limits<double>::max();
    for (const Line &line : to_lines(area))
        best = std::min(best, line.distance_to(point));
    return unscaled<double>(best);
}

} // namespace

// The modifier over x = 15..25 has 4 walls over the part's 2, or 2 over the part's 4. With a taper ratio of 5 the taper
// runs 2 * 5 bead widths, about 4.1mm at the 0.41mm spacing of 0.45mm walls 0.2mm high, out from the modifier's outline
// at x = 15, shifted by a quarter of a drop spacing either way on alternate layers. The walls drop or come back one at
// a time along it.
TEST_CASE("A modifier with the Taper transition tapers the walls from its count to the part's", "[Perimeters][WallTaper]")
{
    struct Variant { const char *name; int part_wall_loops; int modifier_wall_loops; };
    const Variant variant = GENERATE(Variant{ "more walls", 2, 4 }, Variant{ "fewer walls", 4, 2 });
    const double  print_z = GENERATE(1.0, 1.2);
    CAPTURE(variant.name, print_z);

    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_band_config(variant.part_wall_loops),
                            wall_modifier_config({ { "wall_loops", variant.modifier_wall_loops }, { "wall_thickness_transition", "taper" },
                                                   { "wall_transition_taper_ratio", modifier_taper_ratio } }));
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);

    // In the zone, and beyond the taper.
    CHECK(walls_across_side(*layer, 17.5) == size_t(variant.modifier_wall_loops));
    CHECK(walls_across_side(*layer, 8.) == size_t(variant.part_wall_loops));
    // From the zone outward the count only moves towards the part's, and passes through 3.
    std::vector<size_t> counts;
    for (double x = 17.5; x >= 8.; x -= 0.1)
        counts.emplace_back(walls_across_side(*layer, x));
    CAPTURE(counts);
    if (variant.modifier_wall_loops > variant.part_wall_loops)
        CHECK(std::is_sorted(counts.rbegin(), counts.rend()));
    else
        CHECK(std::is_sorted(counts.begin(), counts.end()));
    CHECK(std::find(counts.begin(), counts.end(), 3) != counts.end());
    // The walls the count merges, 0.1mm apart, are not walls laid on top of each other.
    const std::string overlapped = overlapping_walls(*layer);
    CAPTURE(overlapped);
    CHECK(overlapped.empty());
    CHECK(perimeter_warnings(print).empty());
}

// The part has 2 walls and the modifier none. The band thins along the taper and ends where it gets thinner than the
// thinnest bead Arachne lays, short of the zone: the walls end there, and the infill reaches the contour beyond. Past
// the far end of the taper the walls are those of the part without the modifier.
TEST_CASE("A modifier without walls and with the Taper transition ends the walls on its taper and leaves them unchanged beyond", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    const DynamicPrintConfig config = wall_band_config();
    Print print, stock_print;
    Model model, stock_model;
    part_with_wall_modifier(print, model, config,
                            wall_modifier_config({ { "wall_loops", 0 }, { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", modifier_taper_ratio } }));
    slice_parts_with_modifiers(stock_print, stock_model, config, wall_parts({ -1 }), {});
    const Layer *layer = layer_at(print, print_z);
    const Layer *stock = layer_at(stock_print, print_z);
    REQUIRE(layer != nullptr);
    REQUIRE(stock != nullptr);
    CHECK(perimeter_warnings(print).empty());

    // No walls in the zone, past the stretch of it the brick bond may move the taper into.
    const double w = taper_wall_spacing;
    CHECK_THAT(wall_length_between(*layer, zone_x + 0.25 * modifier_taper_ratio * w + taper_wall_width, 21.), Catch::Matchers::WithinAbs(0., 0.01));

    // The outer wall ends where the taper is as thick as the thinnest band, see wall_band_paths(), on each side the zone
    // crosses. The only other walls that end are the inner walls, where the 2 beads merge into 1.
    const Arachne::WallToolPathsParams params   = arachne_params(config, layer->id());
    const Arachne::BeadingStrategyPtr  strategy = band_beading_strategy(config, layer->id(), 2);
    const double end_x   = zone_x - taper_distance(std::max(params.min_bead_width, params.min_feature_size), 0, *layer);
    const double merge_x = zone_x - taper_distance(unscaled<double>(strategy->getTransitionThickness(1)), 0, *layer);
    const BoundingBox part = get_extents(layer->lslices);
    size_t      outer_ends = 0;
    std::string misplaced;
    for (const FreeEnd &end : free_wall_ends(*layer)) {
        const double x = unscaled<double>(end.point.x() - part.min.x());
        if (std::abs(x - end_x) <= taper_wall_width)
            ++ outer_ends;
        else if (std::abs(x - merge_x) > taper_wall_width)
            misplaced += "x=" + std::to_string(x) + "; ";
    }
    CAPTURE(end_x, merge_x, misplaced);
    CHECK(outer_ends == 2);
    CHECK(misplaced.empty());

    // No sliver: no bead laid thinner than the thinnest bead Arachne lays.
    double thinnest = std::numeric_limits<double>::max();
    for (const WallPath &path : wall_paths(*layer))
        thinnest = std::min(thinnest, path.spacing);
    CHECK(thinnest >= params.min_bead_width - 0.01);

    // Beyond the taper the walls are the part's.
    const double taper_end = zone_x - taper_distance(2. * w, 0, *layer) - taper_wall_width;
    CHECK_THAT(wall_length_between(*layer, -1., taper_end), Catch::Matchers::WithinAbs(wall_length_between(*stock, -1., taper_end), 0.5));
}

// A modifier with 4 walls over x = 15..25 and, after it, one with 1 wall over x = 5..16.5, both with the Taper
// transition, on a part with 2. On Default the later modifier would take the overlap.
TEST_CASE("Where a reinforcing zone overlaps a thinning one the thicker walls win", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_band_config(), wall_parts({ -1 }),
                               { modifier_box(15., 25., wall_modifier_config({ { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", modifier_taper_ratio } })),
                                 modifier_box(5., 16.5, wall_modifier_config({ { "wall_loops", 1 }, { "wall_thickness_transition", "taper" },
                                                                              { "wall_transition_taper_ratio", modifier_taper_ratio } })) });
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);

    // Where both zones lie, and where only the reinforcing one does. Further out to x = 20 the walls turn the corner.
    CHECK(walls_across_side(*layer, 16.) == 4);
    CHECK(walls_across_side(*layer, 17.5) == 4);
    // Where only the thinning one does, beyond the 4.1mm taper of the reinforcing one.
    CHECK(walls_across_side(*layer, 7.) == 1);
    CHECK(perimeter_warnings(print).empty());
}

// Arachne splits n beads into n + 1 where the band gets thicker than its transition thickness for n, which the taper
// reaches a taper ratio of bead widths further out per bead width it thins. At a minimum bead width of 85% of the
// nozzle the transition thicknesses are about 3.5 and 2.75 bead widths, so the stations are about 0.75 taper ratios
// of bead widths apart.
TEST_CASE("The walls of a taper drop where the band narrows past Arachne's transition thicknesses", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    const DynamicPrintConfig config = wall_band_config();
    Print print;
    Model model;
    part_with_wall_modifier(print, model, config, wall_taper_modifier_config());
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);

    // The modifier's 4 walls and the part's 2.
    const int zone_loops = 4, base_loops = 2;
    const Arachne::BeadingStrategyPtr strategy = band_beading_strategy(config, layer->id(), zone_loops);
    std::vector<double> expected, measured;
    for (int walls = zone_loops; walls > base_loops; -- walls) {
        const double transition = unscaled<double>(strategy->getTransitionThickness(walls - 1));
        expected.push_back(zone_x - taper_distance(transition, zone_loops, *layer));
        measured.push_back(first_x_below(*layer, size_t(walls)));
        CAPTURE(walls, transition);
        CHECK_THAT(measured.back(), Catch::Matchers::WithinAbs(expected.back(), taper_wall_width));
    }
    CAPTURE(expected, measured);
    CHECK_THAT(measured[0] - measured[1], Catch::Matchers::WithinAbs(expected[0] - expected[1], taper_wall_width));
}

// The brick bond moves the taper by a quarter of the taper ratio times the bead width towards the zone on even layers
// and away from it on odd ones, so each layer's drops lie that far either side of the middle of the two.
TEST_CASE("Alternate layers move the drops of a taper a quarter of the taper ratio times the bead width either way", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_band_config(), wall_taper_modifier_config());
    const Layer *even = layer_at(print, 1.0);
    const Layer *odd  = layer_at(print, 1.2);
    REQUIRE(even != nullptr);
    REQUIRE(odd != nullptr);
    REQUIRE(even->id() % 2 == 0);
    REQUIRE(odd->id() % 2 == 1);

    const double delta = 0.25 * modifier_taper_ratio * taper_wall_spacing;
    for (const size_t walls : { 4, 3 }) {
        const double even_x = first_x_below(*even, walls);
        const double odd_x  = first_x_below(*odd, walls);
        CAPTURE(walls, even_x, odd_x);
        CHECK_THAT(0.5 * (even_x - odd_x), Catch::Matchers::WithinAbs(delta, 0.25));
    }
}

namespace {

// The band Arachne walls on a layer of the taper fixture: the slice inset as the perimeter generator insets it for the
// outer wall, so that the outer wall's spacing reaches its edge, minus what the walls leave to the infill.
ExPolygons taper_band(const Layer &layer)
{
    return diff_ex(offset_ex(layer.lslices, - float(scale_(0.5 * (taper_wall_width - taper_wall_spacing)))), unfilled_area(layer));
}

} // namespace

// The beads of the band fill it, but for the corners of the contour and the tips of the beads that drop. A footprint
// is as wide as the bead's spacing, the width it fills next to its neighbours.
TEST_CASE("The beads of a taper band cover at least 98% of it", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_band_config(), wall_taper_modifier_config());
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);
    REQUIRE(walls_across_side(*layer, 17.5) == 4);
    // The band, not the hard step, which walls the modifier's outline.
    REQUIRE_THAT(buried_wall_length(*layer), Catch::Matchers::WithinAbs(0., 0.5));

    const ExPolygons band = taper_band(*layer);
    Polygons beads;
    for (const Polygons &wall : footprints(wall_paths(*layer)))
        append(beads, wall);
    const double band_area = area(band) * SCALING_FACTOR * SCALING_FACTOR;
    const double covered   = area(intersection_ex(band, union_ex(beads))) * SCALING_FACTOR * SCALING_FACTOR;
    CAPTURE(band_area, covered);
    CHECK(covered >= 0.98 * band_area);
}

// The band's beads lay some of it twice, more than stock Arachne run with the region's own parameters on the same band,
// a known defect tracked in rblumen/OrcaSlicer#29: Arachne with the band's raised transition angle and distribution
// count of 1 accounts for part of it, and number_wall_band_insets() splitting the lines by depth for the rest; the
// overlap gathers at the drops and along the inner wall of the 2 wall stretch. Until it is fixed, the overlap is pinned
// to its measured 0.60mm^2 at z 1.0 and 0.56mm^2 at z 1.2, so that it does not grow. A footprint is as wide as the bead's
// spacing.
TEST_CASE("The beads of a taper band overlap no more than the known excess over stock Arachne", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_band_config(), wall_taper_modifier_config());
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);
    REQUIRE(walls_across_side(*layer, 17.5) == 4);
    // The band, not the hard step, which walls the modifier's outline.
    REQUIRE_THAT(buried_wall_length(*layer), Catch::Matchers::WithinAbs(0., 0.5));

    const double taper_overlap = overlap_area(footprints(wall_paths(*layer)));
    CAPTURE(taper_overlap);
    CHECK(taper_overlap <= 0.65);
}

// The band's beads lie between the thinnest bead Arachne lays and the widest, just short of where it splits n beads
// into n + 1. After the last drop the two remaining beads widen towards that, to about 0.56mm here, until the taper
// ends: that is expected, not a defect, as long as they stay within it. Only the middle bead flexes while there is one,
// so the outermost beads keep their nominal width.
TEST_CASE("The beads of a taper band stay within Arachne's bead widths and under the flow limit", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(1.0, 1.2);
    CAPTURE(print_z);

    const DynamicPrintConfig config = wall_band_config();
    Print print;
    Model model;
    part_with_wall_modifier(print, model, config, wall_taper_modifier_config());
    const Layer *layer = layer_at(print, print_z);
    REQUIRE(layer != nullptr);
    REQUIRE(walls_across_side(*layer, 17.5) == 4);
    // The band, not the hard step, which walls the modifier's outline.
    REQUIRE_THAT(buried_wall_length(*layer), Catch::Matchers::WithinAbs(0., 0.5));

    const int zone_loops = 4, base_loops = 2;
    const Arachne::WallToolPathsParams params   = arachne_params(config, layer->id());
    const Arachne::BeadingStrategyPtr  strategy = band_beading_strategy(config, layer->id(), zone_loops);
    double widest_allowed = 0.;
    for (int beads = base_loops; beads < zone_loops; ++ beads)
        for (const coord_t width : strategy->compute(strategy->getTransitionThickness(beads), beads).bead_widths)
            widest_allowed = std::max(widest_allowed, unscaled<double>(width));

    const std::vector<WallPath> paths = wall_paths(*layer);
    const double max_volumetric_speed = config.opt_float("filament_max_volumetric_speed", 0);
    double thinnest = std::numeric_limits<double>::max(), widest = 0., max_flow = 0.;
    for (const WallPath &path : paths) {
        thinnest = std::min(thinnest, path.spacing);
        widest   = std::max(widest, path.spacing);
        max_flow = std::max(max_flow, path.mm3_per_mm * config.opt_float(path.external ? "outer_wall_speed" : "inner_wall_speed", 0));
    }
    CAPTURE(thinnest, widest, widest_allowed, max_flow);
    CHECK(thinnest >= params.min_bead_width - 0.01);
    CHECK(widest <= widest_allowed + 0.01);
    CHECK(max_flow <= max_volumetric_speed);

    std::string off_nominal;
    for (double x = 17.5; x >= 8.; x -= 0.1)
        if (const std::vector<double> widths = side_widths(*layer, paths, x); widths.size() >= 3)
            for (const double width : { widths.front(), widths.back() })
                if (std::abs(width - taper_wall_width) > 0.03)
                    off_nominal += "x=" + std::to_string(x) + ": " + std::to_string(width) + "; ";
    CAPTURE(off_nominal);
    CHECK(off_nominal.empty());
}

// A wall that drops ends between its neighbours. The outer wall and the innermost wall, along the infill, run on
// without a break, the latter in pieces by depth that meet end to end, so neither has a free end. Every layer counts,
// first and top layers included.
TEST_CASE("Every wall of a taper band that stops does so between the outer wall and the innermost one", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    part_with_wall_modifier(print, model, wall_band_config(), wall_taper_modifier_config());

    size_t      free_ends = 0;
    std::string misplaced, open_outer;
    for (const Layer *layer : print.objects().front()->layers()) {
        size_t contours = 0, outer_loops = 0;
        for (const ExPolygon &island : layer->lslices)
            contours += 1 + island.holes.size();
        for (const LayerRegion *region : layer->regions())
            for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
                if (entity->role() == erExternalPerimeter && entity->is_loop())
                    ++ outer_loops;
        if (outer_loops != contours)
            open_outer += "z=" + std::to_string(layer->print_z) + "; ";

        const ExPolygons unfilled = unfilled_area(*layer);
        for (const FreeEnd &end : free_wall_ends(*layer)) {
            ++ free_ends;
            const double to_contour = distance_to_edge(end.point, layer->lslices);
            const double to_infill  = distance_to_edge(end.point, unfilled);
            if (end.inset <= 0 || to_contour < 0.75 * taper_wall_spacing || to_infill < 0.75 * taper_wall_spacing)
                misplaced += "z=" + std::to_string(layer->print_z) + " inset " + std::to_string(end.inset) + " " + std::to_string(to_contour) +
                             "mm from the contour, " + std::to_string(to_infill) + "mm from the infill; ";
        }
    }
    // The walls that drop along the taper end on every layer.
    REQUIRE(free_ends > 0);
    CAPTURE(open_outer, misplaced);
    CHECK(open_outer.empty());
    CHECK(misplaced.empty());
}

namespace {

TriangleMesh box_mesh(const Vec3d &min, const Vec3d &max)
{
    TriangleMesh mesh = make_cube(max.x() - min.x(), max.y() - min.y(), max.z() - min.z());
    mesh.translate(min.cast<float>());
    return mesh;
}

DynamicPrintConfig taper_to(int loops, std::initializer_list<ConfigBase::SetDeserializeItem> items = {})
{
    DynamicPrintConfig config = wall_modifier_config({ { "wall_loops", loops }, { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 10. } });
    config.set_deserialize_strict(items);
    return config;
}

DynamicPrintConfig walls_of(int loops) { return wall_modifier_config({ { "wall_loops", loops } }); }

// Sets the options from z = 1 up.
std::function<void(ModelObject&)> upper_range(std::initializer_list<ConfigBase::SetDeserializeItem> items)
{
    DynamicPrintConfig range;
    // Every layer range must carry a layer_height (see layer_height_profile_from_ranges).
    range.set_deserialize_strict({ { "layer_height", 0.2 } });
    range.set_deserialize_strict(items);
    return [range](ModelObject &object) { object.layer_config_ranges[{ 1., 2. }].assign_config(range); };
}

// Paints the side of the part at y = 0, the lowest y of its mesh.
void paint_front_side(FacetsAnnotation &annotation, const ModelVolume &part, EnforcerBlockerType paint)
{
    const indexed_triangle_set &its = part.mesh().its;
    const float                 front = bounding_box(its).min.y() + 0.01f;
    TriangleSelector            selector(part.mesh());
    for (size_t i = 0; i < its.indices.size(); ++ i)
        if (its.vertices[its.indices[i][0]].y() < front && its.vertices[its.indices[i][1]].y() < front && its.vertices[its.indices[i][2]].y() < front)
            selector.set_facet(int(i), paint);
    annotation.set(selector);
}

// Like wall_taper_config("arachne"), with more filaments.
DynamicPrintConfig multifilament_wall_config(unsigned int filaments)
{
    DynamicPrintConfig config = multifilament_config(filaments);
    config.set_deserialize_strict({ { "wall_generator", "arachne" }, { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 }, { "wall_loops", 2 },
                                    { "line_width", 0.45 }, { "outer_wall_line_width", 0.45 }, { "inner_wall_line_width", 0.45 },
                                    { "sparse_infill_density", "15%" }, { "enable_prime_tower", 0 }, { "wall_transition_taper_ratio", 10. } });
    return config;
}

// Sets up the third filament of three as a mixed one with a gradient per part.
void set_per_part_gradient(DynamicPrintConfig &config)
{
    config.set_deserialize_strict({ { "filament_is_mixed", "0,0,1" }, { "filament_mixed_components", ";;1,2" }, { "filament_mixed_sublayer_ratios", ";;0.5,0.5" },
                                    { "filament_mixed_gradient", "0,0,1" }, { "filament_mixed_gradient_range", ";;" }, { "filament_mixed_gradient_curve", ";;" },
                                    { "filament_mixed_gradient_per_part", "0,0,1" } });
    for (const char *key : { "outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id", "internal_solid_filament_id",
                             "top_surface_filament_id", "bottom_surface_filament_id" })
        config.set_deserialize_strict({ { key, 3 } });
}

// Checks that the tapered modifiers slice command for command as on the Default transition, with a warning that says why.
void check_falls_back(const DynamicPrintConfig &config, const std::vector<DynamicPrintConfig> &parts, std::vector<ModifierBox> modifiers,
                      const std::string &reason, const std::function<void(ModelObject&)> &edit = {})
{
    Print taper_print, default_print;
    Model taper_model, default_model;
    slice_parts_with_modifiers(taper_print, taper_model, config, parts, modifiers, edit);
    const std::vector<std::string> taper = gcode_commands(gcode(taper_print));
    for (ModifierBox &modifier : modifiers)
        modifier.config.set_deserialize_strict({ { "wall_thickness_transition", "default" } });
    slice_parts_with_modifiers(default_print, default_model, config, parts, modifiers, edit);
    const std::vector<std::string> hard = gcode_commands(gcode(default_print));

    const PrintObject &object = *taper_print.objects().front();
    for (size_t i = 0; i < object.num_printing_regions(); ++ i)
        CHECK(object.printing_region(i).taper_key() == TaperKey());
    REQUIRE(hard.size() > 1000);
    const std::string difference = first_difference(taper, hard);
    CAPTURE(difference);
    CHECK(difference.empty());
    CHECK_THAT(perimeter_warnings(taper_print), Catch::Matchers::ContainsSubstring("falls back to Default"));
    CHECK_THAT(perimeter_warnings(taper_print), Catch::Matchers::ContainsSubstring(reason));
    CHECK(perimeter_warnings(default_print).empty());
}

} // namespace

TEST_CASE("A modifier with the Taper transition that cannot share the part's walls slices as on Default and warns", "[Perimeters][WallTaper]")
{
    struct Variant {
        const char                        *name;
        DynamicPrintConfig                 modifier;
        std::string                        reason;
        std::function<void(ModelObject&)>  edit = {};
        std::vector<ConfigBase::SetDeserializeItem> process = {};
        std::vector<ConfigBase::SetDeserializeItem> part = {};
    };
    const std::string same_walls = "the same wall settings as the part", ranges = "the same wall settings in every height range",
                      alternate = "together with Alternate extra wall", overhangs = "together with Extra perimeters on overhangs";
    const std::vector<Variant> variants {
        { "zero taper ratio", taper_to(4, { { "wall_transition_taper_ratio", 0. } }), "a taper ratio above 0" },
        { "other wall speed", taper_to(4, { { "outer_wall_speed", "30" } }), same_walls },
        { "fewer walls and other wall speed", taper_to(1, { { "outer_wall_speed", "30" } }), same_walls },
        { "alternate extra wall in the process", taper_to(4), alternate, {}, { { "alternate_extra_wall", 1 } } },
        { "alternate extra wall on the modifier", taper_to(4, { { "alternate_extra_wall", 1 } }), alternate },
        { "alternate extra wall on the part", taper_to(4, { { "alternate_extra_wall", 0 } }), alternate, {}, {}, { { "alternate_extra_wall", 1 } } },
        { "alternate extra wall with infill on the modifier only", taper_to(4, { { "sparse_infill_density", "15%" } }), alternate, {},
          { { "alternate_extra_wall", 1 }, { "sparse_infill_density", "0%" } } },
        { "alternate extra wall in a height range", taper_to(4), alternate, upper_range({ { "alternate_extra_wall", 1 } }) },
        { "extra perimeters on overhangs in the process", taper_to(4), overhangs, {}, { { "detect_overhang_wall", 1 }, { "extra_perimeters_on_overhangs", 1 } } },
        { "extra perimeters on overhangs on the modifier", taper_to(4, { { "extra_perimeters_on_overhangs", 1 } }), overhangs, {}, { { "detect_overhang_wall", 1 } } },
        { "other wall count of the part in a height range", taper_to(4), ranges, upper_range({ { "wall_loops", 3 } }) },
        { "the modifier's wall count for the part in a height range", taper_to(4, { { "sparse_infill_density", "40%" } }), ranges, upper_range({ { "wall_loops", 4 } }) },
        { "other taper ratio in a height range",
          wall_modifier_config({ { "wall_thickness_transition", "taper" } }), ranges, upper_range({ { "wall_transition_taper_ratio", 5. } }) },
        { "other wall speed than the part in a height range", taper_to(4, { { "outer_wall_speed", "60" } }), ranges, upper_range({ { "outer_wall_speed", "30" } }) },
        { "other wall speed with only one wall on top surfaces", taper_to(4, { { "outer_wall_speed", "30" } }), same_walls, {}, { { "only_one_wall_top", 1 } } },
        { "alternate extra wall with only one wall on top surfaces on the modifier", taper_to(4, { { "only_one_wall_top", 1 }, { "min_width_top_surface", "100%" } }),
          alternate, {}, { { "alternate_extra_wall", 1 } } },
    };
    const size_t   idx     = GENERATE(range(0, 16));
    REQUIRE(variants.size() == 16);
    const Variant &variant = variants[idx];
    CAPTURE(variant.name);

    DynamicPrintConfig config = wall_taper_config("arachne"), part;
    config.set_deserialize_strict({ { "detect_overhang_wall", 0 } });
    for (const ConfigBase::SetDeserializeItem &item : variant.process)
        config.set_deserialize_strict({ item });
    for (const ConfigBase::SetDeserializeItem &item : variant.part)
        part.set_deserialize_strict({ item });
    check_falls_back(config, { part }, { modifier_box(15., 25., variant.modifier) }, variant.reason, variant.edit);
}

// A height range may turn spiral vase mode on for its layers. The zone of a Taper modifier spans the object's whole height,
// so validation rejects it there as with global spiral vase mode, before the height range's checks of its regions.
TEST_CASE("Print validation rejects a Taper modifier on an object with a spiral vase height range", "[Perimeters][WallTaper]")
{
    const bool taper = GENERATE(true, false);
    CAPTURE(taper);
    DynamicPrintConfig config = wall_taper_config("arachne");
    config.set_deserialize_strict({ { "layer_change_gcode", "G92 E0" } });
    const DynamicPrintConfig modifier = taper ? taper_to(4) : walls_of(4);
    Print print;
    Model model;
    apply_parts_with_modifiers(print, model, config, wall_parts({ -1 }), { modifier_box(15., 25., modifier) }, upper_range({ { "range_spiral_mode", 1 } }));
    REQUIRE(print.has_spiral_mode());

    const StringObjectException result = print.validate();
    if (taper) {
        CHECK_THAT(result.string, Catch::Matchers::ContainsSubstring("can't be used with Spiral vase mode"));
        CHECK(result.opt_key == "wall_thickness_transition");
    } else {
        CHECK(result.string.find("tapered wall") == std::string::npos);
    }
}

// The walls of a part whose mixed filament has a gradient per part are kept apart from all others.
TEST_CASE("A modifier with the Taper transition on a part with a per-part gradient slices as on Default and warns", "[Perimeters][WallTaper]")
{
    DynamicPrintConfig config = multifilament_wall_config(3);
    set_per_part_gradient(config);
    check_falls_back(config, wall_parts({ -1, -1 }), { modifier_box(15., 18., taper_to(4)) }, "together with a per-part gradient",
                     [](ModelObject &object) { object.config.set("extruder", 3); });
}

// Alternate extra wall and Extra perimeters on overhangs act, and rule out the taper, only together with the infill or the
// overhangs they add walls to. Toggling any of these re-keys the modifier.
TEST_CASE("Toggling extra walls switches a tapered modifier to the Default transition and back without reslicing", "[Perimeters][WallTaper]")
{
    struct Variant { const char *name; const char *other_key; const char *other; const char *key; const char *off; const char *on; };
    const Variant variant = GENERATE(Variant{ "alternate extra wall", "sparse_infill_density", "15%", "alternate_extra_wall", "0", "1" },
                                     Variant{ "its infill", "alternate_extra_wall", "1", "sparse_infill_density", "0%", "15%" },
                                     Variant{ "extra perimeters on overhangs", "detect_overhang_wall", "1", "extra_perimeters_on_overhangs", "0", "1" });
    CAPTURE(variant.name);

    DynamicPrintConfig config = wall_taper_config("arachne");
    config.set_deserialize_strict({ { "extra_perimeters_on_overhangs", "0" } });
    config.set_deserialize_strict({ { variant.other_key, variant.other } });
    config.set_deserialize_strict({ { variant.key, variant.off } });
    Print print;
    Model model;
    part_with_wall_modifier(print, model, config, taper_to(4));
    auto check_tapered = [&print](bool tapered) {
        const Layer *layer = layer_at(print, taper_layer_z);
        REQUIRE(layer != nullptr);
        CHECK(taper_bases(print) == (tapered ? std::vector<int>{ 2 } : std::vector<int>{}));
        CHECK(regions_with_walls(*layer) == (tapered ? 1 : 2));
        CHECK(walls_across_side(*layer, 17.5) >= 4);
        CHECK(perimeter_warnings(print).empty() == tapered);
    };
    check_tapered(true);
    for (const char *value : { variant.on, variant.off }) {
        config.set_deserialize_strict({ { variant.key, value } });
        print.apply(model, config);
        CHECK(print.objects().front()->is_step_done(posSlice));
        CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
        print.process();
        check_tapered(std::string(value) == variant.off);
    }
}

// With the Taper transition in the process, where it does nothing, the modifier's region has it already, so that setting it on
// the modifier changes the region's key only.
TEST_CASE("Setting on a modifier the Taper transition its region has from the process regenerates the walls", "[Perimeters][WallTaper]")
{
    DynamicPrintConfig config = wall_taper_config("arachne");
    config.set_deserialize_strict({ { "wall_thickness_transition", "taper" } });
    Print print;
    Model model;
    part_with_wall_modifier(print, model, config, wall_modifier_config({}));
    REQUIRE(taper_bases(print).empty());
    ModelVolume *modifier = model.objects.front()->volumes.back();
    modifier->config.set_key_value("wall_thickness_transition", new ConfigOptionEnum<WallThicknessTransition>(WallThicknessTransition::Taper));
    print.apply(model, config);
    CHECK(taper_bases(print) == std::vector<int>{ 2 });
    CHECK(print.objects().front()->is_step_done(posSlice));
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
    print.process();
    REQUIRE(layer_at(print, taper_layer_z) != nullptr);
    CHECK_THAT(buried_wall_length(*layer_at(print, taper_layer_z)), Catch::Matchers::WithinAbs(0., 0.5));
}

TEST_CASE("Only one wall on first layer keeps its one wall in a taper zone without a warning", "[Perimeters][WallTaper]")
{
    DynamicPrintConfig config = wall_taper_config("arachne");
    config.set_deserialize_strict({ { "only_one_wall_first_layer", 1 }, { "bottom_shell_layers", 3 } });
    Print print;
    Model model;
    part_with_wall_modifier(print, model, config, taper_to(4));
    const Layer *first = layer_at(print, 0.2), *second = layer_at(print, 0.4);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(walls_across_side(*first, 17.5) == 1);
    CHECK(walls_across_side(*second, 17.5) == 4);
    CHECK(perimeter_warnings(print).empty());
}

// A taper of 2 * 10 * 0.41 = 8.2 mm along the sides of the part starts at x = 15.
TEST_CASE("A modifier with walls of its own on the taper of another modifier keeps its wall count", "[Perimeters][WallTaper]")
{
    struct Variant { const char *name; DynamicPrintConfig modifier; size_t walls; };
    const Variant variant = GENERATE(Variant{ "Default with 3 walls", walls_of(3), 3 }, Variant{ "Default with 5 walls", walls_of(5), 5 },
                                     Variant{ "fallen back for its other wall settings", taper_to(5, { { "outer_wall_speed", "30" } }), 5 });
    CAPTURE(variant.name);
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { modifier_box(15., 25., taper_to(4)), modifier_box(7., 13., variant.modifier) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    for (double x : { 9.6, 10., 10.4 })
        CHECK(walls_across_side(*layer, x) == variant.walls);
    CHECK(walls_across_side(*layer, 17.5) == 4);
}

// The part's walls, shared by the outer modifier, have as many loops as the inner one asks for.
TEST_CASE("A modifier with the part's wall count nested in a tapered one keeps its wall count and walls its outline", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { modifier_box(6., 25., taper_to(4)), modifier_box(11., 25., walls_of(2)) });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK(walls_across_side(*layer, 8.) == 4);
    CHECK(walls_across_side(*layer, 16.) == 2);
    CHECK(buried_wall_length(*layer, 11.) > 2. * 14.);
}

// The second part stands on the first one, its sides flush with those the walls are tapered on.
TEST_CASE("A part next to a taper with other walls than the tapered part keeps its wall count", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }), { ModifierBox{ 15., 25., -1., 2., taper_to(4) } }, [](ModelObject &object) {
        object.add_volume(box_mesh(Vec3d(0., 0., 2.), Vec3d(20., 20., 4.)), ModelVolumeType::MODEL_PART, false)->config.apply(walls_of(3));
    });
    const Layer *below = layer_at(print, 1.8), *above = layer_at(print, 2.2);
    REQUIRE(below != nullptr);
    REQUIRE(above != nullptr);
    CHECK(walls_across_side(*below, 17.5) == 4);
    CHECK(walls_across_side(*above, 17.5) == 3);
}

// The modifier ends at z = 0.8, below the range, with a taper of 8.2 mm on the side above it.
TEST_CASE("A taper stops at a height range with another wall count of the part", "[Perimeters][WallTaper]")
{
    const int upper_loops = GENERATE(2, 3);
    CAPTURE(upper_loops);
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }), { ModifierBox{ 8., 25., -1., 0.8, taper_to(6) } },
                               upper_range({ { "wall_loops", upper_loops }, { "layer_height", 0.1 } }));
    const Layer *below = layer_at(print, 1.), *above = layer_at(print, 1.5);
    REQUIRE(below != nullptr);
    REQUIRE(above != nullptr);
    CHECK(walls_across_side(*below, 14.) > 4);
    if (upper_loops == 3)
        CHECK(walls_across_side(*above, 14.) == 3);
    else
        CHECK(walls_across_side(*above, 14.) > 4);
}

// The painted copy of a region belongs with its parent: that of the part tapers, that of a modifier with walls of its own does
// not.
TEST_CASE("Painted regions on a taper have the walls of the regions they were painted over", "[Perimeters][WallTaper]")
{
    const std::string paint = GENERATE("multi-material", "fuzzy skin");
    CAPTURE(paint);
    DynamicPrintConfig config = multifilament_wall_config(2);
    if (paint == "fuzzy skin")
        // Painted all over with a thickness that leaves the walls where they are.
        config.set_deserialize_strict({ { "fuzzy_skin", "none" }, { "fuzzy_skin_thickness", 0.01 } });
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, config, wall_parts({ -1 }), { modifier_box(12., 25., taper_to(4)), modifier_box(4., 9., walls_of(5)) },
                               [&paint](ModelObject &object) {
                                   ModelVolume &part = *object.volumes.front();
                                   if (paint == "fuzzy skin")
                                       paint_front_side(part.fuzzy_skin_facets, part, EnforcerBlockerType::FUZZY_SKIN);
                                   else
                                       paint_front_side(part.mmu_segmentation_facets, part, EnforcerBlockerType::Extruder2);
                               });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    size_t painted = 0;
    for (const LayerRegion *region : layer->regions())
        painted += ! region->slices.empty() && (paint == "fuzzy skin" ? region->region().config().fuzzy_skin.value == FuzzySkinType::All :
                                                                        region->region().config().outer_wall_filament_id.value == 2);
    REQUIRE(painted > 0);
    CHECK(walls_across_side(*layer, 14.) == 4);
    CHECK(walls_across_side(*layer, 6.5) == 5);
}

// Both modifiers cover the part from z = 0.5 up, so that only the inner one's region is left there. A hole through it, away
// from the zones on the part's outside, has the walls the part has, not those of the outer modifier.
TEST_CASE("Away from its zones the walls of nested tapered modifiers covering the part have the part's wall count", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { ModifierBox{ -5., 25., 0.5, 3., taper_to(4) }, ModifierBox{ -5., 25., 0.5, 3., taper_to(6) } }, [](ModelObject &object) {
                                   object.add_volume(box_mesh(Vec3d(9., 9., -1.), Vec3d(11., 11., 3.)), ModelVolumeType::NEGATIVE_VOLUME, false);
                               });
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK(walls_across_side(*layer, 5.) == 6);
    // From the hole at x = 11 to x = 14, at the height of its middle.
    const BoundingBox   part = get_extents(layer->lslices);
    const BoundingBox   strip(part.min + Point::new_scale(11., 9.99), part.min + Point::new_scale(14., 10.01));
    std::vector<double> at;
    for (const LayerRegion *region : layer->regions())
        for (const Polyline &piece : intersection_pl(region->perimeters.as_polylines(), strip.polygon()))
            at.emplace_back(unscaled<double>(piece.first_point().x()));
    CHECK(at.size() == 2);
}

// The taper is measured on the part's own mesh, so the walls around what is cut from it are not tapered.
TEST_CASE("Volumes cut from the walls within reach of a taper are reported", "[Perimeters][WallTaper]")
{
    const std::string negative = "around negative volumes", modifiers = "around other modifiers with their own walls";
    struct Variant { const char *name; ModelVolumeType type; DynamicPrintConfig config; Vec3d min; Vec3d max; std::string warning; };
    const ModelVolumeType NEGATIVE = ModelVolumeType::NEGATIVE_VOLUME, MODIFIER = ModelVolumeType::PARAMETER_MODIFIER;
    const std::vector<Variant> variants {
        { "negative volume in the zone", NEGATIVE, {}, Vec3d(16., 9., -1.), Vec3d(17., 11., 3.), negative },
        { "negative volume on the taper", NEGATIVE, {}, Vec3d(10., 9., -1.), Vec3d(11., 11., 3.), negative },
        { "negative volume out of reach", NEGATIVE, {}, Vec3d(1., 9., -1.), Vec3d(3., 11., 3.), {} },
        { "negative volume touching the part", NEGATIVE, {}, Vec3d(16., -3., -1.), Vec3d(17., 0., 3.), {} },
        { "Default modifier on the taper", MODIFIER, walls_of(3), Vec3d(10., 9., -1.), Vec3d(11., 11., 3.), modifiers },
        { "Default modifier out of reach", MODIFIER, walls_of(3), Vec3d(1., 9., -1.), Vec3d(3., 11., 3.), {} },
        { "Default modifier outside the part", MODIFIER, walls_of(3), Vec3d(16., -3., -1.), Vec3d(17., -1., 3.), {} },
        { "modifier with the part's walls on the taper", MODIFIER, walls_of(2), Vec3d(10., 9., -1.), Vec3d(11., 11., 3.), {} },
    };
    const size_t   idx     = GENERATE(range(0, 8));
    REQUIRE(variants.size() == 8);
    const Variant &variant = variants[idx];
    CAPTURE(variant.name);

    Print print;
    Model model;
    // The taper reaches x = 15 - 8.2 = 6.8.
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }), { modifier_box(15., 25., taper_to(4)) }, [&variant](ModelObject &object) {
        object.volumes.back()->name = "taper";
        object.name                 = "plate";
        object.add_volume(box_mesh(variant.min, variant.max), variant.type, false)->config.apply(variant.config);
    });
    const std::string warnings = perimeter_warnings(print);
    if (variant.warning.empty())
        CHECK(warnings.empty());
    else {
        CHECK_THAT(warnings, Catch::Matchers::ContainsSubstring("modifier taper of object plate"));
        CHECK_THAT(warnings, Catch::Matchers::ContainsSubstring(variant.warning));
    }
}

// A modifier merged into the part's walls with an option that adds walls, which neither the part nor the tapered modifier has.
TEST_CASE("The walls of a taper do not take extra walls from another modifier of denser infill", "[Perimeters][WallTaper]")
{
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, wall_taper_config("arachne"), wall_parts({ -1 }),
                               { modifier_box(15., 25., taper_to(4)),
                                 modifier_box(-5., 3., wall_modifier_config({ { "wall_loops", 2 }, { "alternate_extra_wall", 1 }, { "sparse_infill_density", "40%" } })) });
    for (const double z : { 0.8, 1.0 }) {
        const Layer *layer = layer_at(print, z);
        REQUIRE(layer != nullptr);
        CAPTURE(z);
        CHECK(walls_across_side(*layer, 17.5) == 4);
        CHECK(walls_across_side(*layer, 4.5) == 2);
    }
}

namespace {

// wall_band_config() with every setting only one wall on top surfaces depends on.
DynamicPrintConfig one_wall_top_taper_config(bool only_one_wall_top, int part_wall_loops = 2)
{
    DynamicPrintConfig config = wall_band_config(part_wall_loops);
    config.set_deserialize_strict({
        { "only_one_wall_top",               only_one_wall_top },
        { "min_width_top_surface",           "100%" },
        { "top_shell_layers",                3 },
        { "top_surface_density",             "100%" },
        { "top_surface_expansion",           0. },
        { "infill_wall_overlap",             "15%" },
        { "top_bottom_infill_wall_overlap",  "15%" },
        { "ensure_vertical_shell_thickness", "ensure_all" },
        { "interface_shells",                0 },
        { "wall_sequence",                   "inner wall/outer wall" },
    });
    return config;
}

// The layer of part_with_ledge() its top surface is on, and the topmost layer.
const double taper_ledge_z = 2.0;
const double taper_topmost_z = 3.0;

// The 20x20x2 part with a modifier over x = 15..25 and a 1mm tall slab over its y = 10..20 half. The part's last layer
// has a top surface over y = 0..10, which crosses the zone and the taper. `edit` may change the object at last.
Print &part_with_ledge(Print &print, Model &model, const DynamicPrintConfig &config, const DynamicPrintConfig &modifier_config,
                       const std::function<void(ModelObject&)> &edit = {})
{
    ModifierBox modifier = modifier_box(15., 25., modifier_config);
    modifier.z1 = 4.;
    // A modifier modifies the parts before it, so it comes after the slab.
    return slice_parts_with_modifiers(print, model, config, wall_parts({ -1 }), {}, [&modifier, &edit](ModelObject &object) {
        TriangleMesh slab = make_cube(20., 10., 1.);
        slab.translate(0.f, 10.f, 2.f);
        object.add_volume(std::move(slab), ModelVolumeType::MODEL_PART, false);
        add_modifiers(object, { modifier });
        if (edit)
            edit(object);
    });
}

// The insets of the walls across the layer's x = 20 side at y mm from its -Y side, from the outside in.
std::vector<int> insets_across_x_side(const Layer &layer, double y)
{
    const BoundingBox part = get_extents(layer.lslices);
    const coord_t     py   = part.min.y() + scaled<coord_t>(y);
    const BoundingBox strip(Point(part.max.x() - scaled<coord_t>(3.), py - scaled<coord_t>(0.01)), Point(part.max.x() + scaled<coord_t>(1.), py + scaled<coord_t>(0.01)));
    std::vector<std::pair<coord_t, int>> crossings;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            for (const Polyline &piece : intersection_pl(entity->as_polylines(), strip.polygon()))
                crossings.emplace_back(piece.first_point().x(), entity->inset_idx);
    std::sort(crossings.begin(), crossings.end());
    std::vector<int> insets;
    for (auto it = crossings.rbegin(); it != crossings.rend(); ++ it)
        insets.push_back(it->second);
    return insets;
}

Polylines wall_polylines(const Layer &layer)
{
    Polylines out;
    for (const LayerRegion *region : layer.regions())
        append(out, region->perimeters.as_polylines());
    return out;
}

// The layers, by print_z, whose walls are not the same in both prints.
std::string layers_with_different_walls(const Print &a, const Print &b)
{
    const auto layers_a = a.objects().front()->layers();
    const auto layers_b = b.objects().front()->layers();
    if (layers_a.size() != layers_b.size())
        return "layer count";
    std::string out;
    for (size_t i = 0; i < layers_a.size(); ++ i) {
        const Polylines walls_a = wall_polylines(*layers_a[i]), walls_b = wall_polylines(*layers_b[i]);
        bool same = walls_a.size() == walls_b.size();
        for (size_t k = 0; same && k < walls_a.size(); ++ k)
            same = walls_a[k].points == walls_b[k].points;
        if (! same)
            out += std::to_string(layers_a[i]->print_z) + " ";
    }
    return out;
}

// The area in mm^2 of the layer's slices that neither the walls nor the infill cover.
double unfilled_area_mm2(const Layer &layer)
{
    Polygons covered;
    for (const Polygons &wall : footprints(wall_paths(layer)))
        append(covered, wall);
    for (const LayerRegion *region : layer.regions())
        append(covered, to_polygons(region->fill_expolygons));
    // The seams between beads and fill, closed over by rounding and the bead ends, do not count.
    return area(opening_ex(diff_ex(layer.lslices, union_ex(covered)), scaled<float>(0.05))) * SCALING_FACTOR * SCALING_FACTOR;
}

// The area in mm^2 the walls and the infill, without its overlap with the walls, both cover.
double walls_under_infill_mm2(const Layer &layer)
{
    Polygons walls;
    for (const Polygons &wall : footprints(wall_paths(layer)))
        append(walls, wall);
    return area(opening_ex(intersection_ex(union_ex(walls), unfilled_area(layer)), scaled<float>(0.02))) * SCALING_FACTOR * SCALING_FACTOR;
}

// The shortest open wall of the layer in mm.
double shortest_open_wall(const Layer &layer)
{
    double shortest = std::numeric_limits<double>::max();
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (! entity->is_loop())
                shortest = std::min(shortest, unscaled<double>(total_length(entity->as_polylines())));
    return shortest;
}

// Outer walls of the layer that are loops, and that are not.
std::pair<size_t, size_t> outer_walls(const Layer &layer)
{
    std::pair<size_t, size_t> out { 0, 0 };
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (entity->role() == erExternalPerimeter)
                ++ (entity->is_loop() ? out.first : out.second);
    return out;
}

} // namespace

// The top surface takes one wall in the zone, on the taper and on the part. The walls of the zone's x = 20 side are under
// the slab from y = 10 on, so there the band keeps all of them, as it does on the layers below.
TEST_CASE("Only one wall on top surfaces leaves a tapered wall one wall on a top surface and all its walls elsewhere", "[Perimeters][WallTaper]")
{
    const double      top_surface_expansion = GENERATE(0., 2.);
    const std::string wall_sequence = GENERATE("inner wall/outer wall", "outer wall/inner wall", "inner-outer-inner wall");
    const bool        precise_outer_wall = GENERATE(false, true);
    CAPTURE(top_surface_expansion, wall_sequence, precise_outer_wall);

    Print print, off_print;
    Model model, off_model;
    for (const bool one_wall : { true, false }) {
        DynamicPrintConfig config = one_wall_top_taper_config(one_wall);
        config.set_deserialize_strict({ { "top_surface_expansion", top_surface_expansion }, { "wall_sequence", wall_sequence },
                                        { "precise_outer_wall", precise_outer_wall } });
        part_with_ledge(one_wall ? print : off_print, one_wall ? model : off_model, config, wall_taper_modifier_config());
    }
    CHECK(perimeter_warnings(print).empty());

    const Layer *layer = layer_at(print, taper_ledge_z);
    const Layer *off   = layer_at(off_print, taper_ledge_z);
    REQUIRE(layer != nullptr);
    REQUIRE(off != nullptr);
    // The zone, the taper, which is about 4.1mm long, and the part.
    REQUIRE(walls_across_side(*off, 17.5) == 4);
    REQUIRE(walls_across_side(*off, 13.3) >= 3);
    REQUIRE(walls_across_side(*off, 5.) == 2);
    CHECK(walls_across_side(*layer, 17.5) == 1);
    CHECK(walls_across_side(*layer, 13.3) == 1);
    CHECK(walls_across_side(*layer, 5.) == 1);
    // The zone's side is cut where the top surface ends.
    const std::vector<int> band { 0, 1, 2, 3 };
    CHECK(insets_across_x_side(*layer, 8.) == std::vector<int>{ 0 });
    CHECK(insets_across_x_side(*layer, 11.) == band);
    CHECK(insets_across_x_side(*layer, 15.) == band);

    CHECK(outer_walls(*layer) == std::make_pair(size_t(1), size_t(0)));
    CHECK(shortest_open_wall(*layer) >= std::min(taper_wall_spacing, shortest_open_wall(*off)));

    // No other layer has a top surface under the slab. The topmost one has the slab's.
    CHECK(layers_with_different_walls(print, off_print) == std::to_string(taper_ledge_z) + " " + std::to_string(taper_topmost_z) + " ");
}

// The infill takes the area the cut walls leave, up to the walls kept.
TEST_CASE("Over a top surface with one wall the infill takes the place of a tapered wall's other walls", "[Perimeters][WallTaper]")
{
    const double      top_surface_expansion = GENERATE(0., 2.);
    const int         zone_loops = GENERATE(0, 1, 4, 6);
    CAPTURE(top_surface_expansion, zone_loops);

    Print print, off_print;
    Model model, off_model;
    for (const bool one_wall : { true, false }) {
        DynamicPrintConfig config = one_wall_top_taper_config(one_wall, zone_loops == 0 ? 3 : 2);
        config.set_deserialize_strict({ { "top_surface_expansion", top_surface_expansion } });
        part_with_ledge(one_wall ? print : off_print, one_wall ? model : off_model, config,
                        wall_modifier_config({ { "wall_loops", zone_loops }, { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 5. } }));
    }
    const Layer *layer = layer_at(print, taper_ledge_z);
    const Layer *off   = layer_at(off_print, taper_ledge_z);
    REQUIRE(layer != nullptr);
    REQUIRE(off != nullptr);
    const double gap = unfilled_area_mm2(*layer), off_gap = unfilled_area_mm2(*off);
    const double overlap = walls_under_infill_mm2(*layer), off_overlap = walls_under_infill_mm2(*off);
    CAPTURE(gap, off_gap, overlap, off_overlap);
    // Within a few beads' area of what the band leaves with the option off.
    CHECK(gap < off_gap + 4. * taper_wall_width * taper_wall_width);
    CHECK(overlap < off_overlap + 4. * taper_wall_width * taper_wall_width);

    // The infill starts inside the one wall.
    if (zone_loops > 0) {
        CHECK_THAT(depth_from_side(*layer, unfilled_area(*layer), 17.5), Catch::Matchers::WithinAbs(taper_wall_width, 0.1));
        CHECK_THAT(depth_from_side(*layer, unfilled_area(*layer), 13.3), Catch::Matchers::WithinAbs(taper_wall_width, 0.1));
    }
}

// The topmost layer is all top surface, so wherever there are walls there is one.
TEST_CASE("Only one wall on top surfaces leaves the topmost layer of a tapered wall one wall", "[Perimeters][WallTaper]")
{
    const int part_wall_loops = GENERATE(0, 1, 2);
    CAPTURE(part_wall_loops);

    Print print, stock_print;
    Model model, stock_model;
    const DynamicPrintConfig config = one_wall_top_taper_config(true, part_wall_loops);
    part_with_wall_modifier(print, model, config, wall_taper_modifier_config());
    slice_parts_with_modifiers(stock_print, stock_model, config, wall_parts({ -1 }), {});
    const Layer *layer = layer_at(print, 2.0);
    const Layer *below = layer_at(print, 1.8);
    REQUIRE(layer != nullptr);
    REQUIRE(below != nullptr);
    CHECK(walls_across_side(*below, 17.5) == 4);
    CHECK(walls_across_side(*layer, 17.5) == 1);
    CHECK(walls_across_side(*layer, 5.) == size_t(std::min(part_wall_loops, 1)));
    if (part_wall_loops > 0) {
        // The taper changes nothing there, so the walls are those of the part without it.
        CHECK_THAT(wall_length_between(*layer, -1., 21.), Catch::Matchers::WithinAbs(wall_length_between(*layer_at(stock_print, 2.0), -1., 21.), 0.01));
        CHECK(outer_walls(*layer) == std::make_pair(size_t(1), size_t(0)));
    }
}

// One wall is a maximum: a zone without walls gets none. The wall ends where it ends with the option off, and the infill
// reaches the outline.
TEST_CASE("Only one wall on top surfaces adds no wall to a tapered zone without walls", "[Perimeters][WallTaper]")
{
    const double print_z = GENERATE(taper_ledge_z, taper_topmost_z);
    CAPTURE(print_z);

    Print print, off_print;
    Model model, off_model;
    const DynamicPrintConfig no_walls =
        wall_modifier_config({ { "wall_loops", 0 }, { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", modifier_taper_ratio } });
    part_with_ledge(print, model, one_wall_top_taper_config(true, 3), no_walls);
    part_with_ledge(off_print, off_model, one_wall_top_taper_config(false, 3), no_walls);
    CHECK(perimeter_warnings(print).empty());
    const Layer *layer = layer_at(print, print_z);
    const Layer *off   = layer_at(off_print, print_z);
    REQUIRE(layer != nullptr);
    REQUIRE(off != nullptr);

    REQUIRE(walls_across_side(*off, 5.) == 3);
    CHECK(walls_across_side(*layer, 5.) == 1);
    CHECK(walls_across_side(*layer, 17.5) == 0);
    // The infill area is measured in the outline less the outer wall's half width past its spacing, 0.0215mm.
    CHECK(depth_from_side(*layer, unfilled_area(*layer), 17.5) < 0.03);
    CHECK_THAT(first_x_below(*layer, 1), Catch::Matchers::WithinAbs(17.5, 0.01));
    // From the part inward, where the last wall across the side ends.
    auto end_x = [](const Layer &l) {
        double x = 5.;
        while (x < 17.5 && walls_across_side(l, x) > 0)
            x += 0.05;
        return x;
    };
    CHECK_THAT(end_x(*layer), Catch::Matchers::WithinAbs(end_x(*off), taper_wall_width));
}

// As with stock walls, the option acts on top surfaces at least min_width_top_surface wide, and only with a top shell.
TEST_CASE("Only one wall on top surfaces leaves a tapered wall alone where it has no top surface to act on", "[Perimeters][WallTaper]")
{
    const int variant = GENERATE(0, 1);
    CAPTURE(variant);

    Print print, off_print;
    Model model, off_model;
    for (const bool one_wall : { true, false }) {
        DynamicPrintConfig config = one_wall_top_taper_config(one_wall);
        if (variant == 0)
            config.set_deserialize_strict({ { "top_shell_layers", 0 } });
        else
            // The top surface is 10mm wide.
            config.set_deserialize_strict({ { "min_width_top_surface", 30. } });
        part_with_ledge(one_wall ? print : off_print, one_wall ? model : off_model, config, wall_taper_modifier_config());
    }
    REQUIRE(walls_across_side(*layer_at(print, taper_ledge_z), 17.5) == 4);
    CHECK(layers_with_different_walls(print, off_print) == (variant == 0 ? std::string() : std::to_string(taper_topmost_z) + " "));
}

// Interface shells count a layer's surfaces under another region as top. The regions of a tapered wall share their
// walls, so those are top surfaces only where nothing is above them.
TEST_CASE("Only one wall on top surfaces keeps a tapered wall under its own regions with interface shells", "[Perimeters][WallTaper]")
{
    Print print, off_print;
    Model model, off_model;
    for (const bool one_wall : { true, false }) {
        DynamicPrintConfig config = one_wall_top_taper_config(one_wall);
        config.set_deserialize_strict({ { "interface_shells", 1 } });
        part_with_ledge(one_wall ? print : off_print, one_wall ? model : off_model, config, wall_taper_modifier_config());
    }
    CHECK(walls_across_side(*layer_at(print, taper_ledge_z), 17.5) == 1);
    CHECK(layers_with_different_walls(print, off_print) == std::to_string(taper_ledge_z) + " " + std::to_string(taper_topmost_z) + " ");
}

// Where the modifier's region takes only one wall on top surfaces from does not matter.
TEST_CASE("A tapered wall with only one wall on top surfaces validates and slices without an error or warning", "[Perimeters][WallTaper]")
{
    const bool explicit_on_modifier = GENERATE(false, true);
    const int  modifier_wall_loops  = GENERATE(0, 1, 4);
    CAPTURE(explicit_on_modifier, modifier_wall_loops);

    DynamicPrintConfig config = one_wall_top_taper_config(true);
    // Resetting the extruder at each layer keeps relative extrusion from failing validation for its own reason.
    config.set_deserialize_strict({ { "layer_change_gcode", "G92 E0" } });
    DynamicPrintConfig modifier = wall_taper_modifier_config();
    modifier.set_deserialize_strict({ { "wall_loops", modifier_wall_loops } });
    if (explicit_on_modifier)
        modifier.set_deserialize_strict({ { "only_one_wall_top", 1 } });
    Print print;
    Model model;
    part_with_ledge(print, model, config, modifier);
    std::vector<StringObjectException> warnings;
    CHECK(print.validate(&warnings).string.empty());
    std::string text;
    for (const StringObjectException &warning : warnings)
        text += warning.string + "\n";
    CAPTURE(text);
    CHECK_THAT(text, ! Catch::Matchers::ContainsSubstring("wall"));
    CHECK(perimeter_warnings(print).empty());
    CHECK(walls_across_side(*layer_at(print, taper_ledge_z), 17.5) == size_t(std::min(modifier_wall_loops, 1)));
}

// The option acts on the top surface of each region that sets it: the modifier's, up to its outline, or the part's, which
// the taper belongs to.
TEST_CASE("Only one wall on top surfaces acts on a tapered wall within the regions that set it", "[Perimeters][WallTaper]")
{
    const bool   on_modifier = GENERATE(true, false);
    const double print_z     = GENERATE(taper_ledge_z, taper_topmost_z);
    CAPTURE(on_modifier, print_z);

    DynamicPrintConfig config = one_wall_top_taper_config(! on_modifier);
    config.set_deserialize_strict({ { "layer_change_gcode", "G92 E0" } });
    DynamicPrintConfig modifier = wall_taper_modifier_config();
    modifier.set_deserialize_strict({ { "only_one_wall_top", on_modifier } });
    Print print, off_print;
    Model model, off_model;
    part_with_ledge(print, model, config, modifier);
    part_with_ledge(off_print, off_model, one_wall_top_taper_config(false), wall_taper_modifier_config());
    CHECK(print.validate().string.empty());
    CHECK(perimeter_warnings(print).empty());

    const Layer *layer = layer_at(print, print_z);
    const Layer *off   = layer_at(off_print, print_z);
    REQUIRE(layer != nullptr);
    REQUIRE(off != nullptr);
    CHECK(walls_across_side(*layer, 17.5) == (on_modifier ? 1 : 4));
    CHECK(walls_across_side(*layer, 13.3) == (on_modifier ? walls_across_side(*off, 13.3) : 1));
    CHECK(walls_across_side(*layer, 5.) == (on_modifier ? 2 : 1));
    CHECK(outer_walls(*layer) == std::make_pair(size_t(1), size_t(0)));
    CHECK(shortest_open_wall(*layer) >= std::min(taper_wall_spacing, shortest_open_wall(*off)));
    const double gap = unfilled_area_mm2(*layer), off_gap = unfilled_area_mm2(*off);
    const double overlap = walls_under_infill_mm2(*layer), off_overlap = walls_under_infill_mm2(*off);
    CAPTURE(gap, off_gap, overlap, off_overlap);
    CHECK(gap < off_gap + 4. * taper_wall_width * taper_wall_width);
    CHECK(overlap < off_overlap + 4. * taper_wall_width * taper_wall_width);
    CHECK(layers_with_different_walls(print, off_print) == std::to_string(taper_ledge_z) + " " + std::to_string(taper_topmost_z) + " ");
}

// The threshold counts per region too: the zone's top surface is narrower than the modifier's, so it keeps its walls.
TEST_CASE("Only one wall on top surfaces takes a tapered zone's threshold from its modifier", "[Perimeters][WallTaper]")
{
    DynamicPrintConfig modifier = wall_taper_modifier_config();
    modifier.set_deserialize_strict({ { "min_width_top_surface", 30. } });
    Print print;
    Model model;
    part_with_ledge(print, model, one_wall_top_taper_config(true), modifier);
    CHECK(perimeter_warnings(print).empty());
    const Layer *layer = layer_at(print, taper_ledge_z);
    REQUIRE(layer != nullptr);
    CHECK(walls_across_side(*layer, 17.5) == 4);
    CHECK(walls_across_side(*layer, 5.) == 1);
}

// Sharing walls in spite of the option is for a taper that changes the wall count only: without one, the modifier keeps
// walls of its own.
TEST_CASE("A modifier without a tapered wall and its part do not share walls when only one of them has only one wall on top surfaces", "[Perimeters][WallTaper]")
{
    const char *transition = GENERATE("default", "taper");
    CAPTURE(transition);
    DynamicPrintConfig modifier;
    modifier.set_deserialize_strict({ { "wall_loops", 2 }, { "wall_thickness_transition", transition }, { "only_one_wall_top", 1 } });
    Print print;
    Model model;
    part_with_wall_modifier(print, model, one_wall_top_taper_config(false), modifier);
    const Layer *layer = layer_at(print, taper_layer_z);
    REQUIRE(layer != nullptr);
    CHECK(regions_with_walls(*layer) == 2);
    CHECK(buried_wall_length(*layer) > 10.);
}

// The option acts in each height range as it is set there, and the taper spans the ranges.
TEST_CASE("A tapered wall spans height ranges that differ in only one wall on top surfaces or its threshold", "[Perimeters][WallTaper]")
{
    struct Variant { const char *name; bool process_on; ConfigBase::SetDeserializeItem range; bool ledge_on; bool topmost_on; };
    // The top surface of the ledge, in the range, is 10mm wide.
    const std::vector<Variant> variants { { "on in the range", false, { "only_one_wall_top", 1 }, true, false },
                                          { "off in the range", true, { "only_one_wall_top", 0 }, false, true },
                                          { "wider threshold in the range", true, { "min_width_top_surface", 30. }, false, true } };
    const size_t   idx     = GENERATE(range(0, 3));
    const Variant &variant = variants[idx];
    CAPTURE(variant.name);

    Print print, off_print, on_print;
    Model model, off_model, on_model;
    part_with_ledge(print, model, one_wall_top_taper_config(variant.process_on), wall_taper_modifier_config(), upper_range({ variant.range }));
    part_with_ledge(off_print, off_model, one_wall_top_taper_config(false), wall_taper_modifier_config());
    part_with_ledge(on_print, on_model, one_wall_top_taper_config(true), wall_taper_modifier_config());
    CHECK(perimeter_warnings(print).empty());
    CHECK_FALSE(taper_bases(print).empty());
    const std::string ledge = std::to_string(taper_ledge_z) + " ", topmost = std::to_string(taper_topmost_z) + " ";
    CHECK(layers_with_different_walls(print, off_print) == (variant.ledge_on ? ledge : "") + (variant.topmost_on ? topmost : ""));
    CHECK(layers_with_different_walls(print, on_print) == (variant.ledge_on ? "" : ledge) + (variant.topmost_on ? "" : topmost));
}

// The part's walls, shared by the outer modifier, have as many loops as the inner one asks for.
TEST_CASE("A Default modifier nested in a tapered one keeps its walls apart whichever of them has only one wall on top surfaces", "[Perimeters][WallTaper]")
{
    const bool outer_on = GENERATE(false, true), inner_on = GENERATE(false, true);
    CAPTURE(outer_on, inner_on);
    DynamicPrintConfig inner = walls_of(2);
    inner.set_deserialize_strict({ { "only_one_wall_top", inner_on } });
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, one_wall_top_taper_config(outer_on), wall_parts({ -1 }),
                               { modifier_box(6., 25., taper_to(4)), modifier_box(11., 25., inner) });
    for (const double z : { taper_layer_z, 2.0 }) {
        CAPTURE(z);
        const Layer *layer = layer_at(print, z);
        REQUIRE(layer != nullptr);
        const bool topmost = z == 2.0;
        CHECK(walls_across_side(*layer, 8.) == (topmost && outer_on ? 1 : 4));
        CHECK(walls_across_side(*layer, 16.) == (topmost && inner_on ? 1 : 2));
        CHECK(buried_wall_length(*layer, 11.) > 2. * 14.);
    }
}

// The inner modifier has the wall count of the outer one, which it modifies, but not of the walls it shares.
TEST_CASE("A tapered modifier nested in one of the same wall count may differ from the part in only one wall on top surfaces", "[Perimeters][WallTaper]")
{
    const DynamicPrintConfig outer = taper_to(4, { { "wall_transition_taper_ratio", 5. }, { "only_one_wall_top", 1 } });
    DynamicPrintConfig inner;
    inner.set_deserialize_strict({ { "wall_thickness_transition", "taper" }, { "wall_transition_taper_ratio", 5. }, { "sparse_infill_density", "40%" } });
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, one_wall_top_taper_config(false), wall_parts({ -1 }), { modifier_box(10., 25., outer), modifier_box(15., 25., inner) });
    CHECK(perimeter_warnings(print).empty());
    const Layer *layer = layer_at(print, 2.0);
    REQUIRE(layer != nullptr);
    CHECK(regions_with_walls(*layer) == 1);
    CHECK(walls_across_side(*layer, 12.5) == 1);
    CHECK(walls_across_side(*layer, 17.5) == 1);
    CHECK(walls_across_side(*layer, 2.) == 2);
}

TEST_CASE("Changing only one wall on top surfaces on a sliced tapered wall gives the G-code of a fresh slice", "[Perimeters][WallTaper]")
{
    struct Variant { const char *name; const char *where; const char *key; const char *from; const char *to; bool process_on; };
    const Variant variant = GENERATE(
        Variant{ "on in the process",              "process",  "only_one_wall_top",     "0",    "1",    false },
        Variant{ "off in the process",             "process",  "only_one_wall_top",     "1",    "0",    false },
        Variant{ "on on the modifier only",        "modifier", "only_one_wall_top",     "0",    "1",    false },
        Variant{ "off on the modifier only",       "modifier", "only_one_wall_top",     "1",    "0",    true },
        Variant{ "on on the part only",            "part",     "only_one_wall_top",     "0",    "1",    false },
        Variant{ "off on the part only",           "part",     "only_one_wall_top",     "1",    "0",    true },
        Variant{ "threshold on the modifier only", "modifier", "min_width_top_surface", "100%", "30",   true },
        Variant{ "threshold on the part only",     "part",     "min_width_top_surface", "30",   "100%", true });
    CAPTURE(variant.name);
    const bool in_process = std::string(variant.where) == "process", on_part = std::string(variant.where) == "part";

    auto process_config = [&](const char *value) {
        DynamicPrintConfig config = one_wall_top_taper_config(variant.process_on);
        if (in_process)
            config.set_deserialize_strict({ { variant.key, value } });
        return config;
    };
    DynamicPrintConfig modifier = wall_taper_modifier_config();
    if (on_part)
        // The modifier keeps the process's values.
        modifier.apply_only(one_wall_top_taper_config(variant.process_on), { "only_one_wall_top", "min_width_top_surface" });
    auto set_volumes = [&](ModelObject &object, const char *value) {
        DynamicPrintConfig config;
        config.set_deserialize_strict({ { variant.key, value } });
        for (ModelVolume *volume : object.volumes)
            if (! in_process && volume->is_model_part() == on_part)
                volume->config.apply(config);
    };

    Print print, fresh_print;
    Model model, fresh_model;
    part_with_ledge(print, model, process_config(variant.from), modifier, [&](ModelObject &object) { set_volumes(object, variant.from); });
    const std::vector<std::string> before = gcode_commands(gcode(print));
    set_volumes(*model.objects.front(), variant.to);
    print.apply(model, process_config(variant.to));
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
    const std::vector<std::string> changed = gcode_commands(gcode(print));
    part_with_ledge(fresh_print, fresh_model, process_config(variant.to), modifier, [&](ModelObject &object) { set_volumes(object, variant.to); });
    const std::vector<std::string> fresh = gcode_commands(gcode(fresh_print));
    REQUIRE(fresh.size() > 1000);
    REQUIRE(before != fresh);
    const std::string difference = first_difference(changed, fresh);
    CAPTURE(difference);
    CHECK(difference.empty());
}

// The regions of a modifier that stops overriding its part are merged, which takes a new slice, except with a per-part
// gradient, which keeps the part's region apart.
TEST_CASE("A Default modifier whose settings become its part's invalidates only the steps it does without tapered walls", "[Perimeters][WallTaper]")
{
    const bool gradient = GENERATE(false, true);
    CAPTURE(gradient);
    DynamicPrintConfig config = multifilament_wall_config(3);
    if (gradient)
        set_per_part_gradient(config);
    Print print;
    Model model;
    slice_parts_with_modifiers(print, model, config, wall_parts({ -1, -1 }), { modifier_box(15., 18., walls_of(4)) }, [gradient](ModelObject &object) {
        if (gradient)
            object.config.set("extruder", 3);
    });
    REQUIRE(print.objects().front()->is_step_done(posPerimeters));
    model.objects.front()->volumes.back()->config.apply(walls_of(2));
    print.apply(model, config);
    CHECK(print.objects().front()->is_step_done(posSlice) == gradient);
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
}

// Sliced afresh it shares the region of the tapered modifier, where its own region would be kept apart.
TEST_CASE("A Default modifier that stops overriding the tapered one it is nested in slices as a fresh one", "[Perimeters][WallTaper]")
{
    const DynamicPrintConfig config = wall_taper_config("arachne");
    Print print, fresh_print;
    Model model, fresh_model;
    slice_parts_with_modifiers(print, model, config, wall_parts({ -1 }), { modifier_box(6., 25., taper_to(4)), modifier_box(11., 25., walls_of(6)) });
    model.objects.front()->volumes.back()->config.apply(walls_of(4));
    print.apply(model, config);
    const std::vector<std::string> changed = gcode_commands(gcode(print));
    slice_parts_with_modifiers(fresh_print, fresh_model, config, wall_parts({ -1 }), { modifier_box(6., 25., taper_to(4)), modifier_box(11., 25., walls_of(4)) });
    const std::vector<std::string> fresh = gcode_commands(gcode(fresh_print));
    REQUIRE(fresh.size() > 1000);
    const std::string difference = first_difference(changed, fresh);
    CAPTURE(difference);
    CHECK(difference.empty());
}

namespace {

// The area of the layer's slices that neither the walls nor the surfaces the infill is laid in cover.
ExPolygons void_area(const Layer &layer)
{
    Polygons covered;
    for (const Polygons &wall : footprints(wall_paths(layer)))
        append(covered, wall);
    for (const LayerRegion *region : layer.regions())
        for (const Surface &surface : region->fill_surfaces.surfaces)
            append(covered, to_polygons(surface.expolygon));
    return opening_ex(diff_ex(layer.lslices, union_ex(covered)), scaled<float>(0.05));
}

double void_area_mm2(const Layer &layer) { return area(void_area(layer)) * SCALING_FACTOR * SCALING_FACTOR; }

// The area in mm^2 of the layer's sparse infill.
double sparse_area_mm2(const Layer &layer)
{
    double out = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const Surface &surface : region->fill_surfaces.surfaces)
            if (surface.surface_type == stInternal)
                out += area(surface.expolygon);
    return out * SCALING_FACTOR * SCALING_FACTOR;
}

// `part` with a slab on top of it, and the modifier over both.
Print &part_with_slab(Print &print, Model &model, const DynamicPrintConfig &config, TriangleMesh part, TriangleMesh slab, ModifierBox modifier)
{
    Test::init_print({ std::move(part) }, print, model, config, nullptr, false);
    ModelObject &object = *model.objects.front();
    object.add_volume(std::move(slab), ModelVolumeType::MODEL_PART, false);
    modifier.z1 = 4.;
    add_modifiers(object, { modifier });
    print.apply(model, config);
    print.process();
    return print;
}

} // namespace

// The strips the cut walls leave next to the top surface and under the slab are filled, and solid where the walls were.
TEST_CASE("The infill leaves no void where walls of a taper are cut for only one wall on top surfaces", "[Perimeters][WallTaper]")
{
    const std::string shell     = GENERATE("ensure_moderate", "ensure_critical_only", "ensure_all");
    const double      expansion = GENERATE(0., 2.);
    const int         zone      = GENERATE(0, 1, 4, 6);
    CAPTURE(shell, expansion, zone);
    Print print, off_print;
    Model model, off_model;
    for (const bool one_wall : { true, false }) {
        DynamicPrintConfig config = one_wall_top_taper_config(one_wall, zone == 0 ? 3 : 2);
        config.set_deserialize_strict({ { "top_surface_expansion", expansion }, { "ensure_vertical_shell_thickness", shell } });
        part_with_ledge(one_wall ? print : off_print, one_wall ? model : off_model, config, taper_to(zone, { { "wall_transition_taper_ratio", 5. } }));
    }
    const Layer *layer = layer_at(print, taper_ledge_z), *off = layer_at(off_print, taper_ledge_z);
    REQUIRE(layer != nullptr);
    REQUIRE(off != nullptr);
    // Within a few beads' area of what there is with the option off.
    const double tolerance = 4. * taper_wall_width * taper_wall_width;
    CHECK(void_area_mm2(*layer) < void_area_mm2(*off) + tolerance);
    CHECK(sparse_area_mm2(*layer) < sparse_area_mm2(*off) + tolerance);
}

TEST_CASE("Only one wall on top surfaces leaves a tapered wall around a hole one wall on a top surface", "[Perimeters][WallTaper]")
{
    Print print, off_print;
    Model model, off_model;
    for (const bool one_wall : { true, false }) {
        // A square hole over 5..15.
        TriangleMesh plate = Test::mesh(Test::TestMesh::cube_with_hole);
        plate.scale(Vec3f(1.f, 1.f, 0.2f));
        part_with_slab(one_wall ? print : off_print, one_wall ? model : off_model, one_wall_top_taper_config(one_wall), std::move(plate),
                       box_mesh(Vec3d(0., 15., 2.), Vec3d(20., 20., 3.)), modifier_box(12., 25., wall_taper_modifier_config()));
    }
    CHECK(perimeter_warnings(print).empty());
    // Walls from the hole's x = 15 side to the part's outline, in the middle.
    auto walls_beside_hole = [](const Layer &layer) {
        const BoundingBox part = get_extents(layer.lslices);
        const BoundingBox strip(part.min + Point::new_scale(14.9, 9.99), part.min + Point::new_scale(20.1, 10.01));
        size_t            walls = 0;
        for (const LayerRegion *region : layer.regions())
            walls += intersection_pl(region->perimeters.as_polylines(), strip.polygon()).size();
        return walls;
    };
    const Layer *layer = layer_at(print, taper_ledge_z), *off = layer_at(off_print, taper_ledge_z);
    REQUIRE(layer != nullptr);
    REQUIRE(off != nullptr);
    REQUIRE(walls_beside_hole(*off) == 8);
    CHECK(walls_beside_hole(*layer) == 2);
    CHECK(outer_walls(*layer) == std::make_pair(size_t(2), size_t(0)));
    const double tolerance = 4. * taper_wall_width * taper_wall_width;
    CHECK(void_area_mm2(*layer) < void_area_mm2(*off) + tolerance);
    CHECK(walls_under_infill_mm2(*layer) < walls_under_infill_mm2(*off) + tolerance);
    CHECK(layers_with_different_walls(print, off_print) == std::to_string(taper_ledge_z) + " " + std::to_string(taper_topmost_z) + " ");
}

// In a rib narrower than twice the zone's walls, which fill it. The slab covers x = 0..6.
TEST_CASE("Only one wall on top surfaces leaves a narrow tapered rib one wall on a top surface without a void", "[Perimeters][WallTaper]")
{
    const double width = GENERATE(0.8, 1.2, 1.6, 2., 3.);
    const int    zone  = GENERATE(0, 4);
    CAPTURE(width, zone);
    Print print, off_print;
    Model model, off_model;
    for (const bool one_wall : { true, false })
        part_with_slab(one_wall ? print : off_print, one_wall ? model : off_model, one_wall_top_taper_config(one_wall), make_cube(20., width, 2.),
                       box_mesh(Vec3d(0., 0., 2.), Vec3d(6., width, 3.)), modifier_box(15., 25., taper_to(zone, { { "wall_transition_taper_ratio", 5. } })));
    const Layer *layer = layer_at(print, taper_ledge_z), *off = layer_at(off_print, taper_ledge_z);
    REQUIRE(layer != nullptr);
    REQUIRE(off != nullptr);
    // Across the whole rib, so one on each side.
    CHECK(walls_across_side(*layer, 17.5) == (zone == 0 ? 0 : 2));
    if (zone > 0)
        CHECK(walls_across_side(*layer, 13.) == 2);
    CHECK(walls_across_side(*layer, 3.) == walls_across_side(*off, 3.));
    CHECK(outer_walls(*layer) == outer_walls(*off));
    const double tolerance = taper_wall_width * taper_wall_width;
    CHECK(void_area_mm2(*layer) < void_area_mm2(*off) + tolerance);
    CHECK(walls_under_infill_mm2(*layer) < walls_under_infill_mm2(*off) + tolerance);
    CHECK(overlap_area(footprints(wall_paths(*layer))) < overlap_area(footprints(wall_paths(*off))) + tolerance);
}

namespace {

// A rib along x whose width goes from `width0` at x = 0 to `width1` at x = `length`, 2mm tall.
TriangleMesh rib_mesh(double length, double width0, double width1)
{
    indexed_triangle_set its = its_make_cube(length, 1., 2.);
    for (stl_vertex &v : its.vertices)
        v.y() *= v.x() > 0.5 * length ? float(width1) : float(width0);
    return TriangleMesh(std::move(its));
}

// The rib with `part_loops` walls, and `zone_loops` from x = `zone_x0` on if not negative.
Print &slice_rib(Print &print, Model &model, TriangleMesh rib, int part_loops, double zone_x0 = 0., int zone_loops = -1)
{
    Test::init_print({ std::move(rib) }, print, model, wall_band_config(part_loops), nullptr, false);
    if (zone_loops >= 0)
        add_modifiers(*model.objects.front(), { modifier_box(zone_x0, zone_x0 + 100., taper_to(zone_loops, { { "wall_transition_taper_ratio", 5. } })) });
    print.apply(model, wall_band_config(part_loops));
    print.process();
    return print;
}

// void_area() over x0..x1 from the part's -X side, in mm^2.
double void_between_mm2(const Layer &layer, double x0, double x1)
{
    const BoundingBox part = get_extents(layer.lslices);
    const BoundingBox box(Point(part.min.x() + scaled<coord_t>(x0), part.min.y()), Point(part.min.x() + scaled<coord_t>(x1), part.max.y()));
    return area(intersection_ex(void_area(layer), Polygons{ box.polygon() })) * SCALING_FACTOR * SCALING_FACTOR;
}

} // namespace

// A rib in which the walls of both sides leave a slit too narrow for infill is all walls, as in a stock part of that wall
// count: up to a rib of about 2.07mm for 2 walls, and 3.7mm for 4.
TEST_CASE("A tapered wall leaves no more of a narrow rib unfilled than stock walls", "[Perimeters][WallTaper]")
{
    // The second range for the slit between the zone's 4 walls.
    const double width      = 0.05 * GENERATE(range(20, 24), range(32, 53), range(66, 74));
    const int    zone_loops = GENERATE(0, 1, 4);
    CAPTURE(width, zone_loops);

    Print taper, part, zone;
    Model taper_model, part_model, zone_model;
    slice_rib(taper, taper_model, rib_mesh(40., width, width), 2, 30., zone_loops);
    slice_rib(part, part_model, rib_mesh(40., width, width), 2);
    slice_rib(zone, zone_model, rib_mesh(40., width, width), zone_loops);
    for (const double print_z : { 1.0, 1.2 }) {
        CAPTURE(print_z);
        const Layer *layer = layer_at(taper, print_z), *part_layer = layer_at(part, print_z), *zone_layer = layer_at(zone, print_z);
        REQUIRE(layer != nullptr);
        REQUIRE(part_layer != nullptr);
        REQUIRE(zone_layer != nullptr);
        // A bead's end or two more than stock, beyond the taper on both sides of it.
        const double tolerance = 1.5 * taper_wall_width * taper_wall_width;
        CHECK(void_between_mm2(*layer, 0., 24.) <= void_between_mm2(*part_layer, 0., 24.) + tolerance);
        CHECK(void_between_mm2(*layer, 31.5, 40.) <= void_between_mm2(*zone_layer, 31.5, 40.) + tolerance);
        const std::vector<double> widths = side_widths(*layer, wall_paths(*layer), 10.), stock_widths = side_widths(*part_layer, wall_paths(*part_layer), 10.);
        CHECK(*std::max_element(widths.begin(), widths.end()) <= *std::max_element(stock_widths.begin(), stock_widths.end()) + 0.01);
        if (zone_loops == 0)
            CHECK(walls_across_side(*layer, 35.) == 0);
    }
}

// From a rib the walls fill to one with infill between them, once.
TEST_CASE("A rib of varying width with a tapered wall has infill only where it fits", "[Perimeters][WallTaper]")
{
    const double wide       = GENERATE(2.1, 2.3, 3.);
    const bool   narrow_end = GENERATE(false, true);
    CAPTURE(wide, narrow_end);
    const TriangleMesh rib = narrow_end ? rib_mesh(60., wide, 1.5) : rib_mesh(60., 1.5, wide);
    Print taper, stock;
    Model taper_model, stock_model;
    slice_rib(taper, taper_model, rib, 2, 50., 4);
    slice_rib(stock, stock_model, rib, 2);
    for (const double print_z : { 1.0, 1.2 }) {
        CAPTURE(print_z);
        const Layer *layer = layer_at(taper, print_z), *stock_layer = layer_at(stock, print_z);
        REQUIRE(layer != nullptr);
        REQUIRE(stock_layer != nullptr);
        CHECK(void_between_mm2(*layer, 0., 44.) <= void_between_mm2(*stock_layer, 0., 44.) + 1.5 * taper_wall_width * taper_wall_width);
        CHECK(unfilled_area(*layer).size() <= 1);
    }
}

TEST_CASE("Only one wall on top surfaces leaves a narrow rib with a taper to no walls one wall per side on the topmost layer", "[Perimeters][WallTaper]")
{
    const double width = GENERATE(0.95, 1.1, 1.2, 1.24);
    CAPTURE(width);
    Print print;
    Model model;
    Test::init_print({ rib_mesh(40., width, width) }, print, model, one_wall_top_taper_config(true), nullptr, false);
    add_modifiers(*model.objects.front(), { modifier_box(30., 50., taper_to(0, { { "wall_transition_taper_ratio", 5. } })) });
    print.apply(model, one_wall_top_taper_config(true));
    print.process();
    const Layer *layer = print.objects().front()->layers().back();
    CHECK(walls_across_side(*layer, 15.) == 2);
    CHECK(walls_across_side(*layer, 35.) == 0);
}
