#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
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
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/SurfaceCollection.hpp"
#include <limits>
#include <string>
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

// The Tango limits the tests are measured against, unless they set their own.
void set_tango_limits(DynamicPrintConfig &config)
{
    config.set_deserialize_strict({
        { "tango_min_line_width",        "75%" },
        { "tango_max_line_width",        "160%" },
        { "tango_fill_narrow_spaces",           "with_walls" },
        { "tango_max_gap_fill_width",    "160%" },
        { "tango_max_surface_gap_fill_width", "0%" },
        { "tango_small_areas",           "solid_infill" },
        { "tango_wall_count_preference", "fewest" },
        { "tango_min_inner_wall_length", "2000%" },
        { "tango_short_inner_walls",     "combine" },
        { "tango_corner_type",           "sharp" },
        { "tango_corner_walls",          "inner_walls" },
        { "tango_corner_infill_depth",   "600%" },
        { "tango_min_feature_size",      "33%" },
        { "tango_outer_wall_width",      "steady" },
        { "initial_layer_min_bead_width", "85%" },
    });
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
    set_tango_limits(config);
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
                                        "allow_overhang_speedup", "overhang_0_4_speed", "overhang_2_4_speed",
                                        "slowdown_for_curled_perimeters");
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
    else if (option == "allow_overhang_speedup")
        for (unsigned char &value : changed.allow_overhang_speedup.values)
            value = ! value;
    else if (option == "overhang_0_4_speed")
        for (FloatOrPercent &value : changed.overhang_0_4_speed.values)
            value.value += 10.;
    else if (option == "overhang_2_4_speed")
        for (FloatOrPercent &value : changed.overhang_2_4_speed.values)
            value.value += 10.;
    else
        for (unsigned char &value : changed.slowdown_for_curled_perimeters.values)
            value = ! value;
    CHECK(Layer::is_perimeter_compatible(print, PrintRegion(config), PrintRegion(config)));
    CHECK_FALSE(Layer::is_perimeter_compatible(print, PrintRegion(config), PrintRegion(changed)));
}

// Regression: with overhang speed off, the overhang speed-up settings change nothing, yet regions that differed only in
// them got walls of their own, and a spiral vase height range with such parts could not be sliced.
TEST_CASE("Regions with overhang speed off share walls whatever their overhang speed-up settings", "[Perimeters]")
{
    const std::string option = GENERATE(as<std::string>{}, "allow_overhang_speedup", "overhang_0_4_speed");
    CAPTURE(option);
    Print print;
    Model model;
    init_print({ cube(20) }, print, model);
    PrintRegionConfig config = print.objects().front()->printing_region(0).config();
    for (unsigned char &value : config.enable_overhang_speed.values)
        value = false;
    PrintRegionConfig changed = config;
    if (option == "allow_overhang_speedup")
        for (unsigned char &value : changed.allow_overhang_speedup.values)
            value = ! value;
    else
        for (FloatOrPercent &value : changed.overhang_0_4_speed.values)
            value.value += 10.;
    CHECK(Layer::is_perimeter_compatible(print, PrintRegion(config), PrintRegion(changed)));
}

// Regression: on a printer with more than one nozzle, whether overhang speed is on was read at the nozzle of the next
// filament, or at the first nozzle for the last filament, since get_extruder_id() takes a zero-based filament id, and
// only for one of the two regions. Regions that differ in their overhang speed-up settings then shared walls although
// the nozzle that prints them has overhang speed on, or kept walls of their own although it has it off.
TEST_CASE("Regions with other overhang speed-up settings share walls only where neither has overhang speed on at the "
          "wall nozzle", "[Perimeters]")
{
    // The one-based nozzle of each filament: each on a nozzle of its own, in order and swapped.
    const std::vector<int> filament_map  = GENERATE(values<std::vector<int>>({ { 1, 2 }, { 2, 1 } }));
    const int              wall_filament = GENERATE(1, 2);
    // Whether each region has overhang speed on at the nozzle that prints the walls.
    const bool             first_on      = GENERATE(false, true);
    const bool             second_on     = GENERATE(false, true);
    const std::string      option        = GENERATE(as<std::string>{}, "allow_overhang_speedup", "overhang_0_4_speed");
    CAPTURE(filament_map, wall_filament, first_on, second_on, option);
    DynamicPrintConfig two_nozzles = multifilament_config(2, {
        { "nozzle_diameter",                "0.4,0.4" },
        { "printer_extruder_id",            "1,2" },
        { "printer_extruder_variant",       "Direct Drive Standard;Direct Drive Standard" },
        { "extruder_printable_height",      "0,0" },
        { "single_extruder_multi_material", 0 },
        { "filament_map_mode",              "Manual" },
        { "enable_prime_tower",             0 },
    });
    two_nozzles.set_key_value("filament_map", new ConfigOptionInts(filament_map));
    size_flush_to_nozzles(two_nozzles);
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, two_nozzles);
    REQUIRE(print.get_filament_maps() == filament_map);

    PrintRegionConfig config = print.objects().front()->printing_region(0).config();
    config.outer_wall_filament_id.value = wall_filament;
    config.inner_wall_filament_id.value = wall_filament;
    // Zero-based, as the per-nozzle values are indexed. At the other nozzle both regions have overhang speed the other
    // way round from the first region at the wall nozzle.
    const size_t wall_nozzle = size_t(filament_map[wall_filament - 1] - 1);
    config.enable_overhang_speed.values              = { !first_on, !first_on };
    config.enable_overhang_speed.values[wall_nozzle] = first_on;
    PrintRegionConfig changed = config;
    changed.enable_overhang_speed.values[wall_nozzle] = second_on;
    if (option == "allow_overhang_speedup")
        for (unsigned char &value : changed.allow_overhang_speedup.values)
            value = ! value;
    else
        for (FloatOrPercent &value : changed.overhang_0_4_speed.values)
            value.value += 10.;
    const bool shared = Layer::is_perimeter_compatible(print, PrintRegion(config), PrintRegion(changed));
    CHECK(shared == (!first_on && !second_on));
}

// Regression: whether overhang speed is on was read only at the nozzle of the outer wall. Where the inner walls print
// with a filament on another nozzle that has it on, regions that differ in their overhang speed-up settings there
// shared walls, and the inner walls of one region printed with the other's settings. With one wall loop it was not read
// there at all, though an extra wall on alternate layers adds an inner one.
TEST_CASE("Regions with other overhang speed-up settings keep walls of their own where overhang speed is on at the "
          "inner wall's nozzle", "[Perimeters]")
{
    // The outer wall's filament; the inner walls print with the other one, on the other nozzle.
    const int         outer_filament = GENERATE(1, 2);
    // With a single wall loop the inner wall's filament prints nothing, so its nozzle does not count, unless an extra
    // wall on alternate layers adds an inner one, which takes sparse infill. Shared walls are generated with the
    // settings of the region with the densest infill, so either region asking for it with some infill counts. With no
    // wall loop the extra wall is the outer one.
    const int         wall_loops       = GENERATE(0, 1, 2);
    const bool        first_alternate  = GENERATE(false, true);
    const bool        second_alternate = GENERATE(false, true);
    // The first region's infill; the second one has some.
    const int         first_infill     = GENERATE(0, 15);
    const std::string option = GENERATE(as<std::string>{}, "allow_overhang_speedup", "overhang_0_4_speed");
    CAPTURE(outer_filament, wall_loops, first_alternate, second_alternate, first_infill, option);
    DynamicPrintConfig two_nozzles = multifilament_config(2, {
        { "nozzle_diameter",                "0.4,0.4" },
        { "printer_extruder_id",            "1,2" },
        { "printer_extruder_variant",       "Direct Drive Standard;Direct Drive Standard" },
        { "extruder_printable_height",      "0,0" },
        { "single_extruder_multi_material", 0 },
        { "filament_map_mode",              "Manual" },
        { "enable_prime_tower",             0 },
    });
    const std::vector<int> filament_map = { 1, 2 };
    two_nozzles.set_key_value("filament_map", new ConfigOptionInts(filament_map));
    size_flush_to_nozzles(two_nozzles);
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, two_nozzles);
    REQUIRE(print.get_filament_maps() == filament_map);

    PrintRegionConfig config = print.objects().front()->printing_region(0).config();
    config.outer_wall_filament_id.value = outer_filament;
    config.inner_wall_filament_id.value = 3 - outer_filament;
    config.wall_loops.value             = wall_loops;
    config.alternate_extra_wall.value   = first_alternate;
    config.sparse_infill_density.value  = first_infill;
    // Zero-based, as the per-nozzle values are indexed; each filament is on its own nozzle. Overhang speed is on only
    // where the inner walls print.
    const size_t outer_nozzle = size_t(outer_filament - 1);
    config.enable_overhang_speed.values               = { true, true };
    config.enable_overhang_speed.values[outer_nozzle] = false;
    PrintRegionConfig changed = config;
    changed.alternate_extra_wall.value  = second_alternate;
    changed.sparse_infill_density.value = 15;
    if (option == "allow_overhang_speedup")
        for (unsigned char &value : changed.allow_overhang_speedup.values)
            value = ! value;
    else
        for (FloatOrPercent &value : changed.overhang_0_4_speed.values)
            value.value += 10.;
    const bool shared = Layer::is_perimeter_compatible(print, PrintRegion(config), PrintRegion(changed));
    const bool first_extra_wall = first_alternate && first_infill > 0;
    const bool inner_walls      = wall_loops > 1 || (wall_loops == 1 && (first_extra_wall || second_alternate));
    CHECK(shared == ! inner_walls);
}

// Slices a 30 x 30 x 4 mm box on two nozzles, a filament on each, with one wall loop, the outer wall on the first
// nozzle and the inner wall on the second, where alone overhang speed is on. Its part and the modifiers over x from 10
// to 20 and from 20 past its side at 30 get the settings in `regions` in turn.
static void slice_three_regions(Print &print, Model &model, const std::vector<DynamicPrintConfig> &regions)
{
    DynamicPrintConfig config = multifilament_config(2, {
        { "nozzle_diameter",                "0.4,0.4" },
        { "printer_extruder_id",            "1,2" },
        { "printer_extruder_variant",       "Direct Drive Standard;Direct Drive Standard" },
        { "extruder_printable_height",      "0,0" },
        { "single_extruder_multi_material", 0 },
        { "filament_map_mode",              "Manual" },
        { "enable_prime_tower",             0 },
        // A process column per nozzle, or every nozzle reads the first overhang speed switch.
        { "print_extruder_id",              "1,2" },
        { "print_extruder_variant",         "Direct Drive Standard;Direct Drive Standard" },
        { "outer_wall_filament_id",         1 },
        { "inner_wall_filament_id",         2 },
        { "wall_loops",                     1 },
        { "enable_overhang_speed",          "0,1" },
        // 20 layers, with every wall loop on the top one too, so that the odd ones have the extra wall.
        { "layer_height",                   0.2 },
        { "initial_layer_print_height",     0.2 },
        { "only_one_wall_top",              0 },
    });
    config.set_key_value("filament_map", new ConfigOptionInts({ 1, 2 }));
    size_flush_to_nozzles(config);
    config.apply(regions[0]);
    init_print({ make_cube(30, 30, 4) }, print, model, config, nullptr, false);
    for (size_t i = 1; i < regions.size(); ++ i) {
        TriangleMesh modifier = make_cube(i == 1 ? 10 : 15, 40, 10);
        modifier.translate(float(10 * i), -5, -2);
        model.objects.front()->add_volume(std::move(modifier), ModelVolumeType::PARAMETER_MODIFIER, false)
            ->config.apply(regions[i]);
    }
    print.apply(model, config);
    print.process();
}

// Length of the walls one region holds inside the area of another, shrunk a little, so that the walls of a neighbour
// along their shared side stay out.
static double wall_length_inside(const LayerRegion &walls, const LayerRegion &area)
{
    const ExPolygons inside = offset_ex(to_expolygons(area.slices.surfaces), -scaled<float>(0.05));
    REQUIRE(! inside.empty());
    return total_length(intersection_pl(walls.perimeters.as_polylines(), inside));
}

// How many regions of the layer hold walls: one in each group of regions that share them.
static int wall_groups(const Layer &layer)
{
    int groups = 0;
    for (const LayerRegion *region : layer.regions())
        groups += ! region->perimeters.empty();
    return groups;
}

// Sets the given overhang speed-up setting to the default or, if `other`, to another value at the inner wall's nozzle.
static void set_speedup_setting(DynamicPrintConfig &config, const std::string &option, bool other)
{
    if (option == "allow_overhang_speedup")
        config.set_deserialize_strict({ { "allow_overhang_speedup", other ? "0,1" : "0,0" } });
    else
        config.set_deserialize_strict({ { "overhang_0_4_speed", other ? "0,50" : "0,0" } });
}

// Every order of the three regions over the part and its two modifiers.
static const std::vector<std::vector<int>> region_orders = {
    { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };

// Regression: walls are shared by groups of regions, each region compared with the first of its group. The overhang
// speed-up settings count only where they change how a wall prints, so a region could share walls with two that do not
// share them with each other. It then joined the groups of both and got its walls twice, or lost them.
TEST_CASE("A region that can share walls with two regions that cannot share them with each other is walled once",
          "[Perimeters][Regression]")
{
    // Region 0 has an extra wall on alternate layers, which prints at the inner wall's nozzle, and region 1 has another
    // overhang speed-up setting there. Region 2 shares walls with both: it has region 0's overhang speed-up settings,
    // and with region 1 there is no inner wall, while overhang speed is off at the outer wall's nozzle.
    const std::vector<int> regions = GENERATE(from_range(region_orders));
    const std::string      option  = GENERATE(as<std::string>{}, "allow_overhang_speedup", "overhang_0_4_speed");
    // Region 2's infill. The walls of a group are generated in its region with the densest infill, the first on a tie,
    // so with the densest one region 2 holds the walls of its group, which a second group cleared.
    const int shared_infill = GENERATE(15, 20);
    CAPTURE(regions, option, shared_infill);
    const auto region_config = [&option, shared_infill](int region) {
        DynamicPrintConfig config;
        const std::string infill = std::to_string(region == 2 ? shared_infill : 15);
        config.set_deserialize_strict({ { "alternate_extra_wall",  region == 0 },
                                        { "sparse_infill_density", infill } });
        set_speedup_setting(config, option, region == 1);
        return config;
    };
    Print print;
    Model model;
    std::vector<DynamicPrintConfig> configs;
    for (int region : regions)
        configs.push_back(region_config(region));
    slice_three_regions(print, model, configs);

    // Each group keeps its walls in one of its regions, so the area of each region has the walls of exactly one.
    // Region 2 shares them with one of the others.
    for (const Layer *layer : print.objects().front()->layers()) {
        REQUIRE(layer->regions().size() == 3);
        CAPTURE(layer->print_z);
        CHECK(wall_groups(*layer) == 2);
        for (size_t i = 0; i < layer->regions().size(); ++ i) {
            int walled_by = 0;
            for (const LayerRegion *other : layer->regions())
                walled_by += wall_length_inside(*other, *layer->regions()[i]) > scaled<double>(1.);
            CAPTURE(layer->print_z, i);
            CHECK(walled_by == 1);
        }
    }
}

// Regression: a region joined a wall group if it could share walls with the first region of the group, though maybe
// not with another one. Shared walls are generated with the settings of the region with the densest infill, so a region
// lost its extra wall on alternate layers to a denser one with another overhang speed-up setting at the inner wall's
// nozzle.
TEST_CASE("A region joins a wall group only if it can share walls with each region of the group",
          "[Perimeters][Regression]")
{
    // Region 0 has an extra wall on alternate layers but no infill, which the extra wall needs, so it shares walls with
    // both others. Region 1 has the densest infill, no extra wall and another overhang speed-up setting at the inner
    // wall's nozzle. Region 2 has an extra wall and infill, so it cannot share walls with region 1.
    const std::vector<int> regions = GENERATE(from_range(region_orders));
    const std::string      option  = GENERATE(as<std::string>{}, "allow_overhang_speedup", "overhang_0_4_speed");
    CAPTURE(regions, option);
    const auto region_config = [&option](int region) {
        DynamicPrintConfig config;
        config.set_deserialize_strict({ { "alternate_extra_wall",  region != 1 },
                                        { "sparse_infill_density", region == 0 ? "0" : region == 1 ? "20" : "15" } });
        set_speedup_setting(config, option, region == 1);
        return config;
    };
    Print print;
    Model model;
    std::vector<DynamicPrintConfig> configs;
    for (int region : regions)
        configs.push_back(region_config(region));
    slice_three_regions(print, model, configs);

    // Region 2's area has the extra wall on each odd layer: about twice the walls of the even layer below.
    const auto walls_of_region_2 = [&print](size_t layer_id) {
        const Layer &layer  = *print.objects().front()->layers()[layer_id];
        double       length = 0.;
        for (const LayerRegion *area : layer.regions())
            if (area->region().config().sparse_infill_density.value == 15.)
                for (const LayerRegion *walls : layer.regions())
                    length += wall_length_inside(*walls, *area);
        return length;
    };
    const size_t layers = print.objects().front()->layers().size();
    REQUIRE(layers > 2);
    for (size_t layer_id = 1; layer_id < layers; layer_id += 2) {
        CAPTURE(layer_id);
        CHECK(walls_of_region_2(layer_id) > 1.5 * walls_of_region_2(layer_id - 1));
    }
    // Region 0 shares walls with one of the others.
    for (const Layer *layer : print.objects().front()->layers()) {
        CAPTURE(layer->print_z);
        CHECK(wall_groups(*layer) == 2);
    }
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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

// Classic gives the bands of the walls it drops to the fill. On a rotated part, rounding leaves neighbouring bands a hair
// apart, and the fill would print the area on each side of that slit on its own.
TEST_CASE("The fill that takes the place of dropped classic walls is not split by slits", "[Perimeters][Regression]")
{
    const bool top = GENERATE(false, true);
    CAPTURE(top);

    DynamicPrintConfig config = base_config("classic");
    config.set_deserialize_strict({
        { top ? "only_one_wall_top" : "only_one_wall_bottom", true },
        { "top_surface_expansion", 0.4 },
        { "inner_wall_line_width", 0.45 },
    });
    // A block half as wide as the plate, under it or on top of it.
    TriangleMesh block = make_cube(40., 20., 3.);
    TriangleMesh plate = make_cube(40., 40., 3.);
    (top ? block : plate).translate(0.f, 0.f, 3.f);
    block.rotate_z(0.7f);
    plate.rotate_z(0.7f);
    Print print;
    Model model;
    object_of_parts(print, model, config, { std::move(block), std::move(plate) });

    auto outline_length = [](const ExPolygons &area) { return unscale<double>(total_length(to_polygons(area))); };
    size_t fills = 0;
    for (const Layer *layer : print.objects().front()->layers())
        for (const LayerRegion *region : layer->regions()) {
            CAPTURE(layer->print_z);
            const ExPolygons &area = region->fill_expolygons;
            CHECK_THAT(outline_length(area), Catch::Matchers::WithinAbs(outline_length(closing_ex(area, scaled<float>(0.005))), 0.1));
            fills += area.size();
        }
    CHECK(fills > 0);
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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

// A 40x20x5 base carrying 1mm tall blocks of the given outlines.
Print &base_with_blocks(Print &print, Model &model, const DynamicPrintConfig &config, const std::vector<BoundingBoxf> &blocks)
{
    std::vector<TriangleMesh> parts{ make_cube(40., 20., 5.) };
    for (const BoundingBoxf &block : blocks) {
        // Sunk 1mm into the base.
        parts.emplace_back(make_cube(block.size().x(), block.size().y(), 2.));
        parts.back().translate(float(block.min.x()), float(block.min.y()), 4.f);
    }
    return object_of_parts(print, model, config, std::move(parts));
}

// Inner walls rerouted round the features on the top surface, the fill on both sides of one 0.25mm apart.
DynamicPrintConfig rerouted_walls_config(const char *wall_generator)
{
    DynamicPrintConfig config = base_config(wall_generator);
    config.set_deserialize_strict({
        { "only_one_wall_top",                true },
        { "min_width_top_surface",            "300%" },
        { "wall_loops",                       2 },
        { "outer_wall_line_width",            0.42 },
        { "inner_wall_line_width",            0.45 },
        { "top_surface_line_width",           0.42 },
        { "internal_solid_infill_line_width", 0.42 },
        { "infill_wall_overlap",              "25%" },
        { "top_bottom_infill_wall_overlap",   "25%" },
    });
    return config;
}

} // namespace

// The threshold takes the gap between two strokes of a letter, narrower than twice 1.35mm, for a part of the letter.
// The strokes are too narrow for inner walls, so the top fill runs on under the letter.
TEST_CASE("Only one wall on top surfaces leaves no inner walls round lettering", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
    CAPTURE(wall_generator);

    Print print;
    Model model;
    base_with_blocks(print, model, rerouted_walls_config(wall_generator),
                     { { { 15., 5. }, { 15.8, 15. } }, { { 17.3, 5. }, { 18.1, 15. } }, { { 15., 5. }, { 18.1, 5.8 } } });

    const Layer *top = layer_at(print, ledge_z);
    REQUIRE(top != nullptr);
    REQUIRE(top_fill_length(*top) > 0.);
    REQUIRE(inner_wall_length(*top->lower_layer) > 0.);
    CHECK(inner_wall_length(*top) < 1.0);
}

// Blocks wide enough for inner walls share the ones rerouted round them, which cross the gap between the blocks with
// the top fill on both sides.
TEST_CASE("Only one wall on top surfaces keeps the top fill off an inner wall with fill on both sides", "[Perimeters]")
{
    Print print;
    Model model;
    base_with_blocks(print, model, rerouted_walls_config("classic"),
                     { { { 10., 5. }, { 18., 15. } }, { { 20., 5. }, { 28., 15. } } });

    const Layer *top = layer_at(print, ledge_z);
    REQUIRE(top != nullptr);
    REQUIRE(top_fill_length(*top) > 0.);
    REQUIRE(inner_wall_length(*top) > 0.);
    CHECK(inner_wall_over_top_fill(*top) < 1.0);
}

TEST_CASE("A sparse infill modifier keeps top fill off rerouted inner walls", "[Perimeters][Regression]")
{
    const DynamicPrintConfig config = rerouted_walls_config("classic");
    Print print;
    Model model;
    base_with_blocks(print, model, config,
                     { { { 10., 5. }, { 18., 15. } }, { { 20., 5. }, { 28., 15. } } });
    TriangleMesh modifier = make_cube(20., 20., 6.);
    model.objects.front()->add_volume(std::move(modifier), ModelVolumeType::PARAMETER_MODIFIER, false)
        ->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(60.));
    print.apply(model, config);
    print.process();

    const Layer *top = layer_at(print, ledge_z);
    REQUIRE(top != nullptr);
    REQUIRE(std::count_if(top->regions().begin(), top->regions().end(), [](const LayerRegion *region) {
        return !region->fill_expolygons.empty();
    }) > 1);
    REQUIRE(top_fill_length(*top) > 0.);
    REQUIRE(inner_wall_length(*top) > 0.);
    Polygons fill;
    for (const LayerRegion *region : top->regions())
        for (const ExtrusionEntity *entity : region->fills.flatten().entities)
            if (is_top_surface(entity->role()))
                append(fill, entity->polygons_covered_by_width());
    double overlap = 0.;
    for (const LayerRegion *region : top->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (is_internal_perimeter(entity->role()))
                overlap += total_length(intersection_pl(entity->as_polylines(), fill));
    CHECK(unscale<double>(overlap) < 1.0);
}

// The numbers of the Orca Tolerance Test leave slivers of sparse infill under them that the top surface's gap closing
// covers but its expansion never reaches. They were printed as solid infill inside the top surface, and the concentric
// top fill circled them.
TEST_CASE("Only one wall on top surfaces leaves no other fill inside the top surface", "[Perimeters]")
{
    const double top_surface_expansion = GENERATE(0., 0.2);
    CAPTURE(top_surface_expansion);

    DynamicPrintConfig config = rerouted_walls_config("classic");
    config.set_deserialize_strict({
        { "top_surface_expansion",           top_surface_expansion },
        { "top_shell_layers",                5 },
        { "ensure_vertical_shell_thickness", "ensure_all" },
        { "minimum_sparse_infill_area",      15 },
        { "sparse_infill_line_width",        0.45 },
        { "infill_wall_overlap",             "15%" },
    });
    Model handy_model = Model::read_from_file(std::string(PROFILES_DIR) + "/../handy_models/OrcaToleranceTest.drc");
    REQUIRE(! handy_model.objects.empty());
    Print print;
    Model model;
    object_of_parts(print, model, config, { handy_model.objects.front()->volumes.front()->mesh() });

    for (const Layer *layer : print.objects().front()->layers())
        for (const LayerRegion *region : layer->regions()) {
            ExPolygons top, other;
            for (const Surface &surface : region->fill_surfaces.surfaces)
                (surface.surface_type == stTop ? top : other).emplace_back(surface.expolygon);
            CAPTURE(layer->print_z);
            CHECK(area(intersection_ex(top, other)) * sqr(SCALING_FACTOR) < 0.0001);
        }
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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

TEST_CASE("Infill first reaches the first layer only when enabled for it", "[Perimeters]")
{
    const bool first_layer_infill_first = GENERATE(false, true);
    CAPTURE(first_layer_infill_first);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "is_infill_first",            true },
        { "first_layer_infill_first",   first_layer_infill_first },
        { "gcode_comments",             true },
    });
    Print print;
    Model model;
    init_print({ cube(20.) }, print, model, config);
    const std::string gc = gcode(print);

    const std::vector<std::string> infill_first = { "infill", "perimeter" };
    const std::vector<std::string> walls_first  = { "perimeter", "infill" };
    CHECK(role_sequence(layer_gcode(gc, 0.2), { "perimeter", "infill" }) == (first_layer_infill_first ? infill_first : walls_first));
    CHECK(role_sequence(layer_gcode(gc, 0.4), { "perimeter", "infill" }) == infill_first);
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
    const char *wall_generator   = GENERATE("classic", "arachne", "tango");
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

TEST_CASE("A rib holds up a wall if it is over the minimum feature size of Tango", "[Perimeters]")
{
    // The rib is 0.11mm wide. Of a 0.4mm nozzle, 33% is 0.132mm and 20% is 0.08mm.
    const auto [min_size, printed] = GENERATE(table<const char*, bool>({ { "33%", false }, { "20%", true } }));
    CAPTURE(min_size);
    DynamicPrintConfig config = printable_rib_config("tango", false);
    config.set_deserialize_strict({ { "tango_min_feature_size", min_size } });
    const auto overhang_for = [&config](double rib_width) {
        Print print;
        Model model;
        slab_over_rib(print, model, rib_width, config);
        print.process();
        return overhang_length_at(print, slab_first_layer_z);
    };
    CHECK((overhang_for(0.11) < overhang_for(0.) - scale_(15.)) == printed);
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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
    set_tango_limits(config);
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
// sides; Classic fills that middle with gap fill instead, so it has one wall less a side there. Tango walls come in
// pairs, narrow enough to fill it.
TEST_CASE("Each side of a tube wall prints its walls in the wall sequence order", "[Perimeters]")
{
    struct TubeWall {
        double wall;
        int    wall_loops;
        // Walls a side, a shared inner wall included.
        int    arachne_walls;
        int    classic_walls;
        int    tango_walls;
    };
    const TubeWall tube = GENERATE(values<TubeWall>({
        { 1.5, 3, 2, 1, 2 }, { 2.0, 2, 2, 2, 2 }, { 2.5, 3, 3, 2, 3 }, { 3.0, 3, 3, 3, 3 }, { 4.0, 4, 4, 4, 4 } }));
    const char       *wall_generator = GENERATE("classic", "arachne", "tango");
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

    const int walls = std::string(wall_generator) == "arachne" ? tube.arachne_walls :
                      std::string(wall_generator) == "tango"     ? tube.tango_walls : tube.classic_walls;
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

// Widened walls are further apart than nominal ones, and still count as neighbours when the walls are ordered.
TEST_CASE("Tango walls of any width print in the wall sequence order", "[Perimeters]")
{
    const double wall = GENERATE(range(2.8, 3.55, 0.05));
    CAPTURE(wall);
    DynamicPrintConfig config = tube_config("tango", 3);
    config.set_deserialize_strict("wall_sequence", "inner-outer-inner wall");
    Print print;
    Model model;
    round_tube(print, model, config, wall);
    const std::vector<std::vector<TubeLoop>> layers = tube_loops(print, wall);
    REQUIRE(layers.size() == 10);
    for (const TubeSide side : { TubeSide::Contour, TubeSide::Hole }) {
        const std::vector<int> insets = side_insets(layers[5], side);
        REQUIRE(insets.size() == 3);
        CHECK(insets == wall_sequence_insets("inner-outer-inner wall", false, 2));
    }
}

// The outer wall of a thin wall hole touches the contour's with nothing between them. The hole is printed first, so
// the contour leans on it, unless the wall sequence puts the outer walls first.
TEST_CASE("A thin wall hole is printed before the contour unless the outer walls go first", "[Perimeters]")
{
    const char       *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char       *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char  *wall_generator        = GENERATE("classic", "arachne", "tango");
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
    const char       *wall_generator = GENERATE("classic", "arachne", "tango");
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
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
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

// A spike tapering from a 2.0 x 2.1 mm foot to a 0.6 x 0.63 mm tip over 12 mm. Its layers are near-square
// rectangles, which Arachne prints as a single centre bead once they are narrower than about 1.7 line widths.
TriangleMesh near_square_spike()
{
    const float height = 12.f, foot = 2.f, tip = 0.6f, stretch = 1.05f;
    const float inset  = (foot - tip) / 2.f;
    indexed_triangle_set its;
    its.vertices = {
        { 0.f, 0.f, 0.f }, { foot * stretch, 0.f, 0.f }, { foot * stretch, foot, 0.f }, { 0.f, foot, 0.f },
        { inset * stretch, inset, height }, { (inset + tip) * stretch, inset, height },
        { (inset + tip) * stretch, inset + tip, height }, { inset * stretch, inset + tip, height },
    };
    its.indices = { { 0, 2, 1 }, { 0, 3, 2 }, { 4, 5, 6 }, { 4, 6, 7 } };
    for (int i = 0; i < 4; ++i) {
        const int next = (i + 1) % 4;
        its.indices.emplace_back(i, next, next + 4);
        its.indices.emplace_back(i, next + 4, i + 4);
    }
    return TriangleMesh(std::move(its));
}

} // namespace

TEST_CASE("A tapering near-square spike has walls on every layer", "[Perimeters][Regression]")
{
    const char *wall_generator = GENERATE("classic", "arachne", "tango");
    CAPTURE(wall_generator);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "wall_generator",             wall_generator },
        { "nozzle_diameter",            "0.6" },
        { "line_width",                 0.62 },
        { "outer_wall_line_width",      0.62 },
        { "inner_wall_line_width",      0.62 },
        { "layer_height",               0.3 },
        { "initial_layer_print_height", 0.3 },
        { "wall_loops",                 2 },
        { "min_length_factor",          0.5 },
        { "min_feature_size",           "25%" },
        { "min_bead_width",             "85%" },
    });
    Print print;
    init_and_process_print({ near_square_spike() }, print, config);
    REQUIRE_FALSE(print.objects().empty());

    // 12 mm at 0.3 mm layers.
    const auto layers = print.objects().front()->layers();
    REQUIRE(layers.size() == 40);
    for (const Layer *layer : layers) {
        bool has_walls = false;
        for (const LayerRegion *region : layer->regions())
            if (!region->perimeters.empty())
                has_walls = true;
        CAPTURE(layer->print_z);
        CHECK(has_walls);
    }
}

TEST_CASE("Sharp inner corners leave no tiny loops where Arachne walls cross (#4897)", "[Perimeters]")
{
    // Two plates of 2 mm. Four lines of 0.5 mm fill them, and the crossing would take more.
    const bool one_wall_top = GENERATE(false, true);
    CAPTURE(one_wall_top);
    const auto tiny_walls = [one_wall_top](bool sharp_corners) {
        DynamicPrintConfig config = base_config("arachne");
        config.set_deserialize_strict({
            { "wall_sharp_inner_corners", sharp_corners },
            { "only_one_wall_top",        one_wall_top },
            { "nozzle_diameter",          "0.4" },
            { "line_width",               0.5 },
            { "outer_wall_line_width",    0.5 },
            { "inner_wall_line_width",    0.5 },
        });
        TriangleMesh along = make_cube(30., 2., 2.);
        // A ramp at one end, so that every layer has some top surface.
        for (stl_vertex &v : along.its.vertices)
            if (one_wall_top && v.x() > 29.f && v.z() > 1.f)
                v.x() = 20.f;
        along.translate(0.f, 14.f, 0.f);
        TriangleMesh across = make_cube(2., 30., 2.);
        across.translate(14.f, 0.f, 0.f);
        Print print;
        Model model;
        object_of_parts(print, model, config, { std::move(along), std::move(across) });

        size_t tiny = 0;
        for (const Layer *layer : print.objects().front()->layers())
            for (const LayerRegion *region : layer->regions())
                for (const ExtrusionEntity *wall : region->perimeters.flatten().entities)
                    tiny += wall->length() < scaled<double>(3.);
        return tiny;
    };
    CHECK(tiny_walls(false) > 0);
    CHECK(tiny_walls(true) == 0);
}

// The small support perimeter speed changes only the speed of supports, so a modifier that sets it and nothing else
// leaves the walls of the part shared.
TEST_CASE("A modifier that changes only the small support perimeter speed leaves the walls shared", "[Perimeters]")
{
    // A 30 x 30 x 4 mm box at 0.2 mm layers, with a modifier over x from 15 past its side at 30.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",                  0.2 },
        { "initial_layer_print_height",    0.2 },
        { "wall_loops",                    2 },
        { "small_support_perimeter_speed", "20" },
    });
    Print print;
    Model model;
    init_print({ make_cube(30, 30, 4) }, print, model, config, nullptr, false);
    TriangleMesh modifier = make_cube(20, 40, 10);
    modifier.translate(15, -5, -2);
    DynamicPrintConfig modifier_config;
    modifier_config.set_deserialize_strict({ { "small_support_perimeter_speed", "7" } });
    model.objects.front()->add_volume(std::move(modifier), ModelVolumeType::PARAMETER_MODIFIER, false)
        ->config.apply(modifier_config);
    print.apply(model, config);
    print.process();

    const auto &layers = print.objects().front()->layers();
    REQUIRE(layers.size() == 20);
    for (const Layer *layer : layers) {
        CAPTURE(layer->print_z);
        CHECK(wall_groups(*layer) == 1);
    }
}

namespace {

// The plastic of a layer as a share of what a solid layer takes.
double solid_share(const Layer &layer)
{
    double volume = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntityCollection *extrusions : { &region->perimeters, &region->fills })
            for (const ExtrusionEntity *entity : extrusions->flatten().entities)
                volume += entity->total_volume();
    return volume / (unscaled(unscaled(area(layer.lslices))) * layer.height);
}

double infill_area(const Layer &layer)
{
    double sum = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const Surface &surface : region->fill_surfaces.surfaces)
            sum += unscaled(unscaled(surface.expolygon.area()));
    return sum;
}

double gap_fill_length(const Layer &layer)
{
    double length = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->fills.flatten().entities)
            if (entity->role() == erGapFill)
                length += unscaled(entity->length());
    return length;
}

// A 40mm long, 2mm tall wedge from 1mm to 5mm thick.
TriangleMesh thickening_wedge()
{
    std::vector<Vec3f> corners;
    for (const float z : { 0.f, 2.f })
        for (const Vec2f &xy : { Vec2f(0.f, 0.f), Vec2f(40.f, 0.f), Vec2f(40.f, 5.f), Vec2f(0.f, 1.f) })
            corners.emplace_back(xy.x(), xy.y(), z);
    return TriangleMesh(its_convex_hull(corners));
}

} // namespace

// A wedge goes through every thickness, and classic walls leave a gap wherever a whole number of them does not fit.
TEST_CASE("Tango walls leave less to gap infill than classic ones", "[Perimeters]")
{
    const auto wedge_gap_fill = [](const char *wall_generator, const char *min_width, const char *max_width) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({
            { "nozzle_diameter",        "0.4" },
            { "outer_wall_line_width",  0.4 },
            { "inner_wall_line_width",  0.4 },
            { "gap_infill_speed",       "50" },
            { "filter_out_gap_fill",    0 },
            { "tango_min_line_width",     min_width },
            { "tango_max_line_width",     max_width },
        });
        Print print;
        init_and_process_print({ thickening_wedge() }, print, config);
        return gap_fill_length(*print.objects().front()->layers()[5]);
    };

    const double classic = wedge_gap_fill("classic", "60%", "160%");
    REQUIRE(classic > 10.);
    CHECK(wedge_gap_fill("tango", "60%", "160%") < 0.1 * classic);
    // With walls as wide as the nozzle these limits leave no room to change the width, so the gaps are filled as with the classic walls.
    CHECK(wedge_gap_fill("tango", "100%", "100%") > 0.4 * classic);
}

// Closing the strip between two walls a side takes a 0.53mm wide line in the 2mm plate and a 0.68mm one in the 2.15mm plate.
// Walls that may widen close the first one themselves. The strips are about 38mm long.
TEST_CASE("Tango fills the strip between the innermost walls up to the maximum gap fill width", "[Perimeters]")
{
    enum class Closed { GapFill, Walls, Infill };
    auto [thickness, max_wall_width, max_width, filter, closed] = GENERATE(table<double, const char *, const char *, double, Closed>({
        { 2., "100%", "160%", 0., Closed::GapFill }, { 2., "160%", "160%", 0., Closed::Walls }, { 2., "100%", "0%", 0., Closed::Infill },
        { 2.15, "100%", "160%", 0., Closed::Infill }, { 2.15, "100%", "200%", 0., Closed::GapFill }, { 3., "100%", "200%", 0., Closed::Infill },
        { 2., "100%", "160%", 30., Closed::GapFill } }));
    CAPTURE(thickness, max_wall_width, max_width, filter);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.4" },
        { "outer_wall_line_width", 0.4 },
        { "inner_wall_line_width", 0.4 },
        { "wall_loops",            2 },
        { "gap_infill_speed",      "50" },
        { "filter_out_gap_fill",   filter },
        { "tango_max_line_width",        max_wall_width },
        { "tango_max_gap_fill_width",    max_width },
        { "tango_min_inner_wall_length", 0 },
    });
    Print print;
    init_and_process_print({ make_cube(40., thickness, 2.) }, print, config);
    const Layer &layer = *print.objects().front()->layers()[5];
    CAPTURE(gap_fill_length(layer), infill_area(layer), solid_share(layer));
    if (closed == Closed::GapFill)
        CHECK(gap_fill_length(layer) > 35.);
    else
        CHECK(gap_fill_length(layer) < 1.);
    if (closed == Closed::Infill)
        CHECK(infill_area(layer) > 15.);
    else
        CHECK(infill_area(layer) < 1.);
    if (closed != Closed::Infill)
        CHECK(solid_share(layer) > 0.95);
}

// The walls leave the same 38mm long strip on every layer of the 2mm plate. A block on half of it covers that half of the 10th layer.
TEST_CASE("Tango fills the strips of top and bottom surfaces up to a width of their own", "[Perimeters]")
{
    auto [inside, on_surfaces] = GENERATE(table<const char *, const char *>({ { "160%", "0%" }, { "0%", "160%" }, { "160%", "160%" }, { "0%", "0%" } }));
    const bool shells = GENERATE(true, false);
    CAPTURE(inside, on_surfaces, shells);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.4" },
        { "outer_wall_line_width", 0.4 },
        { "inner_wall_line_width", 0.4 },
        { "wall_loops",            2 },
        { "only_one_wall_top",     0 },
        { "top_shell_layers",      shells ? 3 : 0 },
        { "bottom_shell_layers",   shells ? 3 : 0 },
        { "gap_infill_speed",      "50" },
        { "filter_out_gap_fill",   0 },
        { "tango_max_line_width",             "100%" },
        { "tango_max_gap_fill_width",         inside },
        { "tango_max_surface_gap_fill_width", on_surfaces },
    });
    TriangleMesh mesh = make_cube(40., 2., 2.);
    TriangleMesh block = make_cube(20., 2., 2.);
    block.translate(0.f, 0.f, 2.f);
    mesh.merge(block);
    Print print;
    init_and_process_print({ mesh }, print, config);
    const auto &layers = print.objects().front()->layers();
    REQUIRE(layers.size() == 20);
    const auto filled = [](const char *width) { return std::string(width) != "0%"; };
    const bool surface_filled = shells ? filled(on_surfaces) : filled(inside);
    CHECK((gap_fill_length(*layers[0]) > 35.) == surface_filled);
    CHECK((gap_fill_length(*layers[5]) > 35.) == filled(inside));
    CHECK((gap_fill_length(*layers[19]) > 15.) == surface_filled);
    const double expected = 19. * filled(inside) + 19. * surface_filled;
    CHECK_THAT(gap_fill_length(*layers[9]), Catch::Matchers::WithinAbs(expected, 2.));
    if (shells)
        for (const size_t i : { 0, 9, 19 }) {
            CAPTURE(i);
            CHECK(solid_share(*layers[i]) > 0.93);
        }
}

// Two 2mm plates on top of each other, each with a filament of its own. The walls leave the same 38mm long strip on every layer.
TEST_CASE("Tango leaves the strip under an interface shell open once the shells are turned on", "[Perimeters]")
{
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",             "0.4,0.4" },
        { "filament_diameter",           "1.75,1.75" },
        { "outer_wall_line_width",       0.4 },
        { "inner_wall_line_width",       0.4 },
        { "wall_loops",                  2 },
        { "gap_infill_speed",            "50" },
        { "filter_out_gap_fill",         0 },
        { "tango_max_line_width",     "100%" },
        { "tango_max_gap_fill_width", "160%" },
        { "interface_shells",            false },
    });
    Print print;
    Model model;
    init_print({ make_cube(40., 2., 2.) }, print, model, config, nullptr, false);
    TriangleMesh upper = make_cube(40., 2., 2.);
    upper.translate(0.f, 0.f, 2.f);
    model.objects.front()->add_volume(std::move(upper), ModelVolumeType::MODEL_PART, false)->config.set("extruder", 2);
    print.apply(model, config);
    print.process();
    const auto gap_fill = [&print](size_t i) { return gap_fill_length(*print.objects().front()->layers()[i]); };
    REQUIRE(print.objects().front()->layer_count() == 20);
    CHECK(gap_fill(9) > 35.);
    CHECK(gap_fill(19) < 1.);

    config.set_deserialize_strict("interface_shells", "1");
    print.apply(model, config);
    print.process();
    CHECK(gap_fill(5) > 35.);
    CHECK(gap_fill(9) < 1.);
    CHECK(gap_fill(19) < 1.);
}

// The walls leave a strip 0.7mm wide in the 2.3mm plate, 9mm2 in all, which would get solid infill.
TEST_CASE("Tango walls take the place of small solid infill areas", "[Perimeters]")
{
    const char *wall_generator = GENERATE("arachne", "tango");
    CAPTURE(wall_generator);
    DynamicPrintConfig config = base_config(wall_generator);
    config.set_deserialize_strict({
        { "nozzle_diameter",            "0.4" },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "wall_loops",                 2 },
        { "sparse_infill_density",      "15%" },
        { "minimum_sparse_infill_area", 0 },
    });
    Print print;
    Model model;
    init_print({ make_cube(15., 2.3, 4.) }, print, model, config);
    print.process();
    CHECK(infill_area(*print.objects().front()->layers()[10]) > 5.);

    config.set_deserialize_strict("minimum_sparse_infill_area", "15");
    print.apply(model, config);
    const bool tango = std::string(wall_generator) == "tango";
    CHECK(print.objects().front()->is_step_done(posPerimeters) != tango);
    print.process();
    CHECK((infill_area(*print.objects().front()->layers()[10]) < 0.1) == tango);
    CHECK(solid_share(*print.objects().front()->layers()[10]) > 0.95);
}

// The outer walls leave 2.1mm of the 2.9mm plate, for two inner walls a side of 0.525mm or three of 0.35mm.
TEST_CASE("Tango prints the preferred count of walls", "[Perimeters]")
{
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.4" },
        { "outer_wall_line_width", 0.4 },
        { "inner_wall_line_width", 0.4 },
        { "wall_loops",            4 },
    });
    Print print;
    Model model;
    init_print({ make_cube(40., 2.9, 2.) }, print, model, config);
    print.process();
    const auto wall_count = [&print] {
        size_t count = 0;
        for (const LayerRegion *region : print.objects().front()->layers()[5]->regions())
            count += region->perimeters.flatten().entities.size();
        return count;
    };
    CHECK(wall_count() == 3);

    config.set_deserialize_strict("tango_wall_count_preference", GENERATE("balanced", "most"));
    print.apply(model, config);
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
    print.process();
    CHECK(wall_count() == 4);
}

// Two walls a side leave a strip of 0.3, 0.55 and 0.7mm. One more line would be 0.41mm wide.
TEST_CASE("Tango fills the narrow space between the inner walls with walls or infill", "[Perimeters]")
{
    auto [thickness, for_infill] = GENERATE(table<double, bool>({ { 1.9, false }, { 2.15, true }, { 2.3, true } }));
    CAPTURE(thickness);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",            "0.4" },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "wall_loops",                 2 },
        { "gap_infill_speed",           "50" },
        { "filter_out_gap_fill",        0 },
        { "minimum_sparse_infill_area", 15 },
        { "tango_fill_narrow_spaces",       "with_walls" },
    });
    Print print;
    Model model;
    init_print({ make_cube(15., thickness, 4.) }, print, model, config);
    print.process();
    CHECK(infill_area(*print.objects().front()->layers()[10]) < 0.1);
    CHECK(solid_share(*print.objects().front()->layers()[10]) > 0.93);

    config.set_deserialize_strict("tango_fill_narrow_spaces", "with_infill");
    print.apply(model, config);
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
    print.process();
    const Layer &layer = *print.objects().front()->layers()[10];
    CHECK((infill_area(layer) > 5.) == for_infill);
    CHECK(gap_fill_length(layer) < 1.);
    if (! for_infill)
        CHECK(solid_share(layer) > 0.93);
}

// Two walls leave a room of 7.7mm2 in the 4.5mm column. It stands on two legs, so the lowest layer of it is a bridge.
TEST_CASE("Tango inner walls fill rooms too small for infill inside the part only", "[Perimeters]")
{
    const char *one_wall_top = GENERATE("0", "1");
    CAPTURE(one_wall_top);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",            "0.4" },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "wall_loops",                 2 },
        { "only_one_wall_top",          one_wall_top },
        { "minimum_sparse_infill_area", 15 },
        { "tango_min_inner_wall_length", GENERATE("0", "2000%") },
        { "tango_small_areas",       "solid_infill" },
    });
    TriangleMesh mesh = make_cube(4.5, 4.5, 4.);
    mesh.translate(0.f, 0.f, 2.f);
    for (const float x : { 0.f, 3.5f }) {
        TriangleMesh leg = make_cube(1., 4.5, 2.);
        leg.translate(x, 0.f, 0.f);
        mesh.merge(leg);
    }
    Print print;
    Model model;
    init_print({ mesh }, print, model, config);
    print.process();
    // 0.2mm layers, so the block goes from the 11th to the 30th.
    const auto layer = [&print](size_t number) -> const Layer & { return *print.objects().front()->layers()[number - 1]; };
    REQUIRE(print.objects().front()->layer_count() == 30);
    CHECK(infill_area(layer(20)) > 5.);
    CHECK(solid_share(layer(20)) > 0.95);

    config.set_deserialize_strict("tango_small_areas", "inner_walls");
    print.apply(model, config);
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
    print.process();
    CHECK(infill_area(layer(11)) > 5.);
    for (const size_t number : { 12, 20, 29 }) {
        CAPTURE(number);
        CHECK(infill_area(layer(number)) < 0.1);
        CHECK(solid_share(layer(number)) > 0.95);
    }
    CHECK(infill_area(layer(30)) > 5.);
}

// The room inside the walls shrinks from layer to layer until it is too small for infill.
TEST_CASE("Tango prints no inner walls of a small room on sparse infill", "[Perimeters]")
{
    const char *shell_thickness = GENERATE("none", "ensure_all");
    CAPTURE(shell_thickness);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",                 "0.4" },
        { "outer_wall_line_width",           0.42 },
        { "inner_wall_line_width",           0.45 },
        { "wall_loops",                      2 },
        { "minimum_sparse_infill_area",      15 },
        { "ensure_vertical_shell_thickness", shell_thickness },
        { "tango_small_areas",            "inner_walls" },
    });
    Print print;
    init_and_process_print({ make_cone(6., 20.) }, print, config);
    size_t rooms = 0, sparse = 0;
    bool   sparse_below = false;
    for (const Layer *layer : print.objects().front()->layers()) {
        CAPTURE(layer->print_z);
        // From 3.2mm on two walls leave a room inside.
        if (infill_area(*layer) < 0.1 && unscaled(unscaled(area(layer->lslices))) > 8.) {
            ++rooms;
            CHECK_FALSE(sparse_below);
        }
        sparse_below = false;
        for (const LayerRegion *region : layer->regions())
            for (const Surface &surface : region->fill_surfaces.surfaces)
                sparse_below |= surface.surface_type == stInternal;
        sparse += sparse_below;
    }
    CHECK(rooms > 5);
    CHECK(sparse > 5);
}

// A 4.5mm column whose upper half has a filament of its own. Interface shells print a top surface between the halves.
TEST_CASE("Tango fills a small room once under an interface shell", "[Perimeters]")
{
    const char *one_wall_top = GENERATE("0", "1");
    CAPTURE(one_wall_top);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",            "0.4,0.4" },
        { "filament_diameter",          "1.75,1.75" },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "wall_loops",                 2 },
        { "only_one_wall_top",          one_wall_top },
        { "minimum_sparse_infill_area", 15 },
        { "interface_shells",           true },
        { "tango_small_areas",       "inner_walls" },
    });
    Print print;
    Model model;
    init_print({ make_cube(4.5, 4.5, 2.) }, print, model, config, nullptr, false);
    TriangleMesh upper = make_cube(4.5, 4.5, 2.);
    upper.translate(0.f, 0.f, 2.f);
    model.objects.front()->add_volume(std::move(upper), ModelVolumeType::MODEL_PART, false)->config.set("extruder", 2);
    print.apply(model, config);
    print.process();
    const auto &layers = print.objects().front()->layers();
    REQUIRE(layers.size() == 20);
    for (const size_t i : { 8, 9, 10 }) {
        CAPTURE(i);
        CHECK_THAT(solid_share(*layers[i]), Catch::Matchers::WithinAbs(1., 0.05));
    }
}

// The rim of a comb holds two walls a side, and the third one is a 13mm long loop in each of its four teeth.
TEST_CASE("Tango prints short inner walls together with the longer one beside them", "[Perimeters]")
{
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",            "0.4" },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "wall_loops",                 3 },
        { "minimum_sparse_infill_area", 0 },
        { "tango_min_inner_wall_length",  0 },
    });
    TriangleMesh comb = make_cube(34., 1.8, 2.);
    for (int i = 0; i < 4; ++i) {
        TriangleMesh tooth = make_cube(4.5, 6., 2.);
        tooth.translate(1.5f + 8.5f * i, 0.f, 0.f);
        comb.merge(tooth);
    }
    Print print;
    Model model;
    init_print({ comb }, print, model, config);
    // The number of inner walls and the plastic of all.
    const auto walls = [&print] {
        print.process();
        std::pair<size_t, double> out{ 0, 0. };
        for (const LayerRegion *region : print.objects().front()->layers()[5]->regions())
            for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
                out.first  += entity->role() == erPerimeter;
                out.second += entity->total_volume();
            }
        return out;
    };
    const auto [apart, volume] = walls();
    CHECK(apart == 5);

    // A percentage is of the 0.4mm nozzle, so this is 8mm.
    config.set_deserialize_strict("tango_min_inner_wall_length", "2000%");
    print.apply(model, config);
    CHECK(walls().first == 5);

    config.set_deserialize_strict("tango_min_inner_wall_length", GENERATE("20", "5000%"));
    print.apply(model, config);
    const auto [joined, volume_joined] = walls();
    CHECK(joined == 1);
    CHECK_THAT(volume_joined, Catch::Matchers::WithinRel(volume, 0.001));
}

TEST_CASE("Tango removes short inner walls", "[Perimeters]")
{
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",            "0.4" },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "wall_loops",                 3 },
        { "minimum_sparse_infill_area", 0 },
    });
    struct Inside { size_t walls = 0; double volume = 0., infill = 0.; };
    // The inner walls and the area for infill of a layer, with short walls combined and removed.
    const auto inside = [&config](const TriangleMesh &mesh, const char *min_length, const char *mode, int layer) {
        config.set_deserialize_strict({ { "tango_min_inner_wall_length", min_length }, { "tango_short_inner_walls", mode } });
        Print print;
        Model model;
        init_print({ mesh }, print, model, config);
        print.process();
        const auto &layers = print.objects().front()->layers();
        Inside      out;
        for (const LayerRegion *region : layers[layer < 0 ? layers.size() + layer : layer]->regions()) {
            for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
                if (entity->role() == erPerimeter) {
                    ++out.walls;
                    out.volume += entity->total_volume();
                }
            for (const Surface &surface : region->fill_surfaces.surfaces)
                out.infill += unscaled(unscaled(surface.expolygon.area()));
        }
        return out;
    };

    SECTION("in the teeth of a comb, but not on its top and bottom surfaces") {
        TriangleMesh comb = make_cube(34., 1.8, 2.);
        for (int i = 0; i < 4; ++i) {
            TriangleMesh tooth = make_cube(4.5, 6., 2.);
            tooth.translate(1.5f + 8.5f * i, 0.f, 0.f);
            comb.merge(tooth);
        }
        const int    layer    = GENERATE(0, 5, -1);
        CAPTURE(layer);
        const Inside combined = inside(comb, "20", "combine", layer), removed = inside(comb, "20", "remove_walls", layer);
        CHECK(combined.walls == 1);
        CHECK(removed.walls == 1);
        if (layer == 5)
            CHECK(removed.volume < 0.8 * combined.volume);
        else
            CHECK_THAT(removed.volume, Catch::Matchers::WithinRel(combined.volume, 0.001));
    }
    SECTION("and infill takes the place of those around it") {
        // The inner walls are 19mm and 15.5mm long.
        const TriangleMesh block    = make_cube(6., 6., 2.);
        const Inside       combined = inside(block, "17", "combine", 5), removed = inside(block, "17", "remove_walls", 5);
        CHECK(removed.walls == 1);
        CHECK_THAT(removed.infill - combined.infill, Catch::Matchers::WithinAbs(15.5 * 0.41, 0.8));
    }
    SECTION("and infill takes all of their space in a round part") {
        const TriangleMesh pin = make_cylinder(2.5, 2., PI / 32.);
        config.set_deserialize_strict({ { "wall_loops", 1 } });
        const Inside one_wall = inside(pin, "20", "remove_walls", 5);
        config.set_deserialize_strict({ { "wall_loops", 2 } });
        const Inside removed = inside(pin, "20", "remove_walls", 5);
        CHECK(removed.walls == 0);
        CHECK_THAT(removed.infill, Catch::Matchers::WithinRel(one_wall.infill, 0.03));
    }
    SECTION("but not around a hole") {
        // The inner walls around the hole are under 50mm long, and those along the outside over 70mm.
        const TriangleMesh ring     = mesh(TestMesh::cube_with_hole);
        const Inside       combined = inside(ring, "60", "combine", 5), removed = inside(ring, "60", "remove_walls", 5);
        CHECK(removed.walls == combined.walls);
        CHECK(removed.volume == combined.volume);
    }
}

// The hole of a square ring has four inner corners.
TEST_CASE("Tango corner type changes the walls it applies to", "[Perimeters]")
{
    const std::string type  = GENERATE("sharp", "round", "chamfer", "automatic");
    const std::string which = GENERATE("inner_walls", "all_walls");
    CAPTURE(type, which);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.4" },
        { "outer_wall_line_width", 0.42 },
        { "inner_wall_line_width", 0.45 },
        { "wall_loops",            3 },
        { "tango_corner_type",  type },
        { "tango_corner_walls", which },
    });
    Print print;
    Model model;
    init_print({ mesh(TestMesh::cube_with_hole) }, print, model, config);
    print.process();
    // The points of the outer and of the inner walls.
    size_t outer = 0, inner = 0;
    for (const LayerRegion *region : print.objects().front()->layers()[5]->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            (entity->role() == erExternalPerimeter ? outer : inner) += entity->as_polyline().points.size();
    CAPTURE(outer, inner);
    CHECK((outer > 12) == (type != "sharp" && which == "all_walls"));
    CHECK((inner > 24) == (type != "sharp"));
}

TEST_CASE("Tango rounds corners on its own by the depth of the infill behind them", "[Perimeters]")
{
    const auto [depth, round] = GENERATE(table<const char*, bool>({ { "600%", true }, { "5000%", false } }));
    CAPTURE(depth);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",           "0.4" },
        { "tango_corner_type",         "automatic" },
        { "tango_corner_infill_depth", depth },
    });
    Print print;
    init_and_process_print({ mesh(TestMesh::cube_with_hole) }, print, config);
    size_t inner = 0;
    for (const LayerRegion *region : print.objects().front()->layers()[5]->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (entity->role() == erPerimeter)
                inner += entity->as_polyline().points.size();
    CHECK((inner > 24) == round);
}

TEST_CASE("Tango changes the width of the outer wall at ribs only if it may", "[Perimeters]")
{
    const std::string type = GENERATE("adaptive", "steady", "fixed");
    CAPTURE(type);
    TriangleMesh plate = make_cube(40., 1.06, 2.);
    for (const float x : { 15.05f, 19.05f, 23.05f }) {
        TriangleMesh rib = make_cube(1.9, 2.5, 2.);
        rib.translate(x, 0.5f, 0.f);
        plate.merge(rib);
    }
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",         "0.4" },
        { "outer_wall_line_width",   0.42 },
        { "inner_wall_line_width",   0.45 },
        { "wall_loops",              2 },
        { "tango_outer_wall_width",  type },
        { "gap_infill_speed",        "50" },
    });
    Print print;
    init_and_process_print({ plate }, print, config);
    // How much the outer wall changes its width in all.
    double change = 0., widest = 0.;
    bool   gap_fill = false;
    for (const LayerRegion *region : print.objects().front()->layers()[5]->regions()) {
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (const ExtrusionLoop *loop = dynamic_cast<const ExtrusionLoop*>(entity); loop != nullptr && loop->role() == erExternalPerimeter)
                for (size_t i = 0; i < loop->paths.size(); ++i) {
                    change += i == 0 ? 0. : std::abs(loop->paths[i].width - loop->paths[i - 1].width);
                    widest = std::max(widest, double(loop->paths[i].width));
                }
        for (const ExtrusionEntity *entity : region->thin_fills.flatten().entities)
            gap_fill |= entity->role() == erGapFill;
    }
    CHECK((change < 0.3) == (type != "adaptive"));
    CHECK((widest < 0.43) == (type == "fixed"));
    CHECK(gap_fill == (type == "fixed"));
}

TEST_CASE("Tango closes the hole that round corners leave where bars cross", "[Perimeters]")
{
    // Two walls from each side fill bars of 2 mm.
    TriangleMesh cross = make_cube(20., 2., 2.), across = make_cube(2., 20., 2.);
    cross.translate(0.f, 9.f, 0.f);
    across.translate(9.f, 0.f, 0.f);
    cross.merge(across);
    const std::string type = GENERATE("sharp", "round", "chamfer", "automatic");
    CAPTURE(type);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",                "0.4" },
        { "outer_wall_line_width",          0.42 },
        { "inner_wall_line_width",          0.45 },
        { "wall_loops",                     3 },
        { "tango_corner_type",           type },
        { "tango_corner_walls",          "all_walls" },
        { "tango_min_inner_wall_length", 0 },
    });
    Print print;
    Model model;
    init_print({ cross }, print, model, config);
    print.process();
    size_t inner = 0;
    for (const LayerRegion *region : print.objects().front()->layers()[5]->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            inner += entity->role() == erPerimeter;
    CHECK(inner == (type == "round" || type == "chamfer" ? 2 : 1));
}

// The innermost walls leave a strip for a 1mm wide line, more than 160% of the 0.4mm outer wall nozzle and less than 160% of the
// 0.8mm inner wall nozzle. The filament of the innermost walls prints gap fill.
TEST_CASE("Tango limits the gap fill width by the nozzle that prints it", "[Perimeters]")
{
    auto [wall_loops, filled] = GENERATE(table<int, bool>({ { 1, false }, { 2, true } }));
    CAPTURE(wall_loops);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",        "0.4,0.8" },
        { "filament_diameter",      "1.75,1.75" },
        { "outer_wall_filament_id", 1 },
        { "inner_wall_filament_id", 2 },
        { "outer_wall_line_width",  0.4 },
        { "inner_wall_line_width",  0.8 },
        { "wall_loops",             wall_loops },
        { "gap_infill_speed",       "50" },
        { "filter_out_gap_fill",    0 },
        { "tango_min_line_width",     "100%" },
        { "tango_max_line_width",     "100%" },
        { "tango_max_gap_fill_width", "160%" },
    });
    Print print;
    init_and_process_print({ make_cube(40., 1. + 2. * 0.4 + (wall_loops - 1) * 2. * 0.8, 2.) }, print, config);
    const Layer &layer = *print.objects().front()->layers()[5];
    if (filled) {
        CHECK(gap_fill_length(layer) > 35.);
    } else {
        CHECK(gap_fill_length(layer) < 1.);
        CHECK(infill_area(layer) > 15.);
    }
}

// Of a 0.8mm nozzle, 33% is 0.264mm, 25% is 0.2mm and 45% is 0.36mm.
TEST_CASE("Tango prints walls down to the minimum feature size", "[Perimeters]")
{
    auto [thickness, min_size, printed] = GENERATE(table<double, const char*, bool>({ { 0.29, "33%", true }, { 0.24, "33%", false }, { 0.24, "25%", true }, { 0.29, "45%", false } }));
    CAPTURE(thickness, min_size);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.8" },
        { "layer_height",          0.4 },
        { "outer_wall_line_width", 0.8 },
        { "inner_wall_line_width", 0.8 },
        { "tango_min_line_width",    "75%" },
        { "tango_min_feature_size",  min_size },
    });
    // The block below makes the first layer.
    TriangleMesh mesh = make_cube(20., 5., 1.);
    TriangleMesh wall = make_cube(20., thickness, 3.);
    wall.translate(0.f, 2.f, 1.f);
    mesh.merge(wall);
    Print print;
    init_and_process_print({ mesh }, print, config);
    double length = 0.;
    for (const LayerRegion *region : print.objects().front()->layers().back()->regions())
        length += unscaled(collection_length(region->perimeters));
    if (printed)
        CHECK(length > 18.);
    else
        CHECK(length < 1.);
}

TEST_CASE("Tango starts single lines at their nearer ends", "[Perimeters]")
{
    // A comb with teeth 20mm long and 3mm apart.
    TriangleMesh comb = make_cube(4., 23.5, 2.);
    for (int i = 0; i < 8; ++i) {
        TriangleMesh tooth = make_cube(22., 0.5, 2.);
        tooth.translate(2.f, 1.f + 3.f * i, 0.f);
        comb.merge(tooth);
    }
    const char *overhang_detection = GENERATE("0", "1");
    CAPTURE(overhang_detection);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict("detect_overhang_wall", overhang_detection);
    Print print;
    init_and_process_print({ comb }, print, config);
    Points ends;
    for (const LayerRegion *region : print.objects().front()->layers()[5]->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (! entity->is_loop()) {
                ends.push_back(entity->first_point());
                ends.push_back(entity->last_point());
            }
    REQUIRE(ends.size() == 16);
    double travel = 0.;
    for (size_t i = 2; i < ends.size(); i += 2)
        travel += unscaled((ends[i] - ends[i - 1]).cast<double>().norm());
    CHECK(travel < 30.);
}

TEST_CASE("Tango prints no dabs inside an outer wall generated on its own", "[Perimeters]")
{
    // The steps leave pockets of 0.4 x 0.2mm inside the outer wall.
    TriangleMesh part = make_cube(40., 20., 2.);
    for (int i = 0; i < 6; ++i) {
        TriangleMesh step = make_cube(1.2, 1., 2.);
        step.translate(3.f + 6.f * i, 19.2f, 0.f);
        part.merge(step);
    }
    // The layers below it have a top surface beside it.
    TriangleMesh top = make_cube(40., 10., 1.);
    top.translate(0.f, 10.f, 2.f);
    part.merge(top);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.4" },
        { "outer_wall_line_width", 0.42 },
        { "inner_wall_line_width", 0.45 },
        { "wall_loops",            3 },
        { "only_one_wall_top",     true },
    });
    Print print;
    init_and_process_print({ part }, print, config);
    const auto &layers = print.objects().front()->layers();
    // The tenth layer is the one with the top surface, where the outer wall is generated on its own.
    REQUIRE(layers.size() == 15);
    double inner_walls[2] = {};
    int    dabs           = 0;
    for (const size_t i : { 8, 9 })
        for (const LayerRegion *region : layers[i]->regions())
            for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
                dabs += ! entity->is_loop();
                if (entity->role() == erPerimeter)
                    inner_walls[i - 8] += unscaled(entity->length());
            }
    REQUIRE(inner_walls[1] > 0.);
    REQUIRE(inner_walls[1] < 0.9 * inner_walls[0]);
    CHECK(dabs == 0);
}

TEST_CASE("Tango closes a strip under a partly covered top surface without gap fill", "[Perimeters]")
{
    // Four 0.4mm walls leave 0.6mm of the 2.1mm rim, and walls of 160% close it. The outer wall is generated on its own here.
    TriangleMesh part = make_cube(40., 2.1, 2.);
    TriangleMesh top  = make_cube(10., 2.1, 2.);
    top.translate(0.f, 0.f, 2.f);
    part.merge(top);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.4" },
        { "outer_wall_line_width", 0.4 },
        { "inner_wall_line_width", 0.4 },
        { "wall_loops",            2 },
        { "only_one_wall_top",     true },
        { "gap_infill_speed",      "50" },
        { "filter_out_gap_fill",   0 },
        { "tango_max_line_width",    "160%" },
    });
    Print print;
    init_and_process_print({ part }, print, config);
    REQUIRE(print.objects().front()->layer_count() == 20);
    for (const Layer *layer : print.objects().front()->layers()) {
        CAPTURE(layer->print_z);
        CHECK(gap_fill_length(*layer) < 1.);
        CHECK(solid_share(*layer) > 0.95);
    }
}

TEST_CASE("Tango has a minimum line width of its own on the first layer", "[Perimeters]")
{
    const auto [layer, least] = GENERATE(table<size_t, double>({ { 0, 0.36 }, { 5, 0.28 } }));
    CAPTURE(layer);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",              "0.4" },
        { "initial_layer_line_width",     0.42 },
        { "outer_wall_line_width",        0.42 },
        { "inner_wall_line_width",        0.42 },
        { "tango_min_line_width",         "70%" },
        { "initial_layer_min_bead_width", "90%" },
    });
    Print print;
    init_and_process_print({ thickening_wedge() }, print, config);
    double narrowest = 1.;
    for (const LayerRegion *region : print.objects().front()->layers()[layer]->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (const ExtrusionLoop *loop = dynamic_cast<const ExtrusionLoop*>(entity))
                for (const ExtrusionPath &path : loop->paths)
                    narrowest = std::min(narrowest, double(path.width));
    CHECK_THAT(narrowest, Catch::Matchers::WithinAbs(least, 0.02));
}

TEST_CASE("Tango limits the line width by the nozzle diameter, whatever the wall line width", "[Perimeters]")
{
    const double line_width = GENERATE(0.4, 0.5);
    CAPTURE(line_width);
    DynamicPrintConfig config = base_config("tango");
    config.set_deserialize_strict({
        { "nozzle_diameter",       "0.4" },
        { "outer_wall_line_width", line_width },
        { "inner_wall_line_width", line_width },
        { "tango_min_line_width",    "70%" },
        { "tango_max_line_width",    "140%" },
    });
    Print print;
    init_and_process_print({ thickening_wedge() }, print, config);

    double narrowest = 1., widest = 0.;
    for (const LayerRegion *region : print.objects().front()->layers()[5]->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (const ExtrusionLoop *loop = dynamic_cast<const ExtrusionLoop*>(entity))
                for (const ExtrusionPath &path : loop->paths) {
                    narrowest = std::min(narrowest, double(path.width));
                    widest    = std::max(widest, double(path.width));
                }
    // 70% and 140% of 0.4mm.
    CHECK_THAT(narrowest, Catch::Matchers::WithinAbs(0.28, 0.02));
    CHECK_THAT(widest, Catch::Matchers::WithinAbs(0.56, 0.02));
}
