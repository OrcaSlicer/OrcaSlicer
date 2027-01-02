#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_all.hpp>

#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/GCode/WipeTower.hpp"
#include "libslic3r/GCode/WipeTower2.hpp"
#include "libslic3r/GCode/WipeTowerEstimate.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/FilamentMixer.hpp"

#include <cmath>
#include "libslic3r/Config.hpp"
#include <cstddef>
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include <numeric>
#include <optional>
#include <string>
#include <vector>
#include "libslic3r/clonable_ptr.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

// Rectangle wall, one nozzle, 100 mm3 prime volume on a 50 mm wide tower at 0.2 mm layers. Type2 lays
// 0.5 mm lines in the 48.5 mm between its walls: one purge is 1093.9 mm of line, 23 rows, 11.5 mm of
// depth, and the tower adds one line width to its purges. The flush matrix is off here; the shipped-default case covers it.
// Built as PresetBundle::full_config builds the GUI's: apply() creates each enum as a
// ConfigOptionEnumGeneric, where full_print_config() would clone the static defaults'
// ConfigOptionEnum<T>. The estimate has to read either.
static DynamicPrintConfig preset_shaped_defaults()
{
    DynamicPrintConfig config;
    config.apply(FullPrintConfig::defaults());
    return config;
}

static DynamicPrintConfig make_config(const char *wall_type = "rectangle")
{
    DynamicPrintConfig config = preset_shaped_defaults();
    config.set_key_value("prime_tower_width", new ConfigOptionFloat(50.));
    config.set_key_value("prime_volume", new ConfigOptionFloat(100.));
    config.set_key_value("filament_prime_volume", new ConfigOptionFloats({100.}));
    config.set_key_value("filament_adhesiveness_category", new ConfigOptionInts({0}));
    config.set_key_value("prime_tower_infill_gap", new ConfigOptionPercent(100.));
    config.set_key_value("wipe_tower_extra_spacing", new ConfigOptionPercent(100.));
    config.set_key_value("prime_tower_brim_width", new ConfigOptionFloat(3.));
    config.set_deserialize_strict("wipe_tower_wall_type", wall_type);
    config.set_key_value("wipe_tower_rib_width", new ConfigOptionFloat(8.));
    config.set_key_value("wipe_tower_extra_rib_length", new ConfigOptionFloat(0.));
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(0.2));
    config.set_deserialize_strict("timelapse_type", "0");
    config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    config.set_key_value("raft_layers", new ConfigOptionInt(0));
    config.set_key_value("purge_in_prime_tower", new ConfigOptionBool(false));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(false));
    return config;
}

static std::vector<unsigned int> filaments(size_t count)
{
    std::vector<unsigned int> ids(count);
    std::iota(ids.begin(), ids.end(), 0u);
    return ids;
}

// The first `count` filaments on the given planner; Type2 unless a case says otherwise.
static WipeTowerFootprint estimate(const ConfigBase &config, size_t count, double layer_height, double height, WipeTowerType type = WipeTowerType::Type2)
{
    return estimate_wipe_tower_footprint(config, type, filaments(count), layer_height, height);
}

// What both planners print for a 3 mm brim at 0.4 nozzle and 0.2 first layer (0.4571 mm loops).
static double printed_brim(double configured, WipeTowerType type)
{
    return WipeTower::estimate_brim_real_width(float(configured), 0.4f, 0.2f, type == WipeTowerType::Type2);
}

TEST_CASE("A rectangle wall tower is sized by the purge volume", "[WipeTowerEstimate]") {
    const DynamicPrintConfig config = make_config();
    // Three filaments purge twice per layer; a 5 mm object keeps the stability floor at 5 mm.
    const WipeTowerFootprint fp = estimate(config, 3, 0.2, 5.);
    CHECK_THAT(fp.width, WithinAbs(50., 1e-9));
    CHECK_THAT(fp.depth, WithinAbs(2. * 11.5 + 0.5, 1e-5));
    CHECK_THAT(fp.height, WithinAbs(5., 1e-9));
    CHECK_THAT(fp.brim_width, WithinAbs(printed_brim(3., WipeTowerType::Type2), 1e-6));
    // Thinner layers need more depth for the same volume: 44 rows a purge.
    CHECK_THAT(estimate(config, 3, 0.1, 5.).depth, WithinAbs(2. * 22. + 0.5, 1e-5));
    // The walls take a larger share of a narrow tower: 129 rows in the 8.5 mm left of 10 mm.
    DynamicPrintConfig narrow = config;
    narrow.set_key_value("prime_tower_width", new ConfigOptionFloat(10.));
    CHECK_THAT(estimate(narrow, 3, 0.2, 5.).depth, WithinAbs(2. * 64.5 + 0.5, 1e-5));
}

TEST_CASE("Each planner spaces its purge lines by its own option", "[WipeTowerEstimate]") {
    // Type2 reads wipe_tower_extra_spacing and Type1 prime_tower_infill_gap; neither sees the
    // other's key.
    DynamicPrintConfig config = make_config();
    config.set_key_value("wipe_tower_extra_spacing", new ConfigOptionPercent(150.));
    CHECK_THAT(estimate(config, 3, 0.2, 5.).depth, WithinAbs(2. * 23. * 0.75 + 0.5, 1e-5));
    const double type1_spaced = estimate(config, 3, 0.2, 5., WipeTowerType::Type1).depth;
    config.set_key_value("prime_tower_infill_gap", new ConfigOptionPercent(150.));
    CHECK_THAT(estimate(config, 3, 0.2, 5.).depth, WithinAbs(2. * 23. * 0.75 + 0.5, 1e-5));
    // Type2's extra flow lays fewer rows as much further apart, 10 whole ones here.
    config.set_key_value("wipe_tower_extra_flow", new ConfigOptionPercent(250.));
    CHECK_THAT(estimate(config, 3, 0.2, 5.).depth, WithinAbs(2. * 10. * 1.875 + 0.5, 1e-5));
    // Type1 stacks whole lines behind one 0.5 mm perimeter width, so only the stack scales.
    CHECK_THAT(estimate(config, 3, 0.2, 5., WipeTowerType::Type1).depth - 0.5, WithinAbs(1.5 * (type1_spaced - 0.5), 1e-6));
}

TEST_CASE("Type1 sizes the tower from each filament's own prime volume", "[WipeTowerEstimate]") {
    // The Bambu P1S project of the WipeTower cases: 30 and 45 mm3 in two categories on a 35 mm
    // tower at 0.21 mm, 150 % gap, is 18.5 mm of stacked blocks (11 mm sharing one category).
    DynamicPrintConfig config = make_config();
    config.set_key_value("prime_tower_width", new ConfigOptionFloat(35.));
    config.set_key_value("prime_tower_infill_gap", new ConfigOptionPercent(150.));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(0.21));
    config.set_key_value("filament_prime_volume", new ConfigOptionFloats({30., 45.}));
    config.set_key_value("filament_adhesiveness_category", new ConfigOptionInts({100, 0}));
    const std::vector<WipeTower::PurgeEstimate> purges{{30.f, 100}, {45.f, 0}};
    const double blocks = WipeTower::estimate_tower_blocks_depth(purges, 35.f, 0.21f, 0.4f, 1.5f);
    REQUIRE_THAT(blocks, WithinAbs(18.5, 0.01));
    CHECK_THAT(estimate(config, 2, 0.21, 5., WipeTowerType::Type1).depth, WithinAbs(blocks, 1e-4));
    // The ids pick the volumes, so their order does not matter and a lone filament has no purge.
    CHECK_THAT(estimate_wipe_tower_footprint(config, WipeTowerType::Type1, {1, 0}, 0.21, 5.).depth, WithinAbs(blocks, 1e-4));
    CHECK_THAT(estimate(config, 1, 0.21, 5., WipeTowerType::Type1).depth, WithinAbs(0., 1e-9));
    config.set_key_value("filament_adhesiveness_category", new ConfigOptionInts({0, 0}));
    CHECK_THAT(estimate(config, 2, 0.21, 5., WipeTowerType::Type1).depth, WithinAbs(11., 0.01));
    // A rib wall squares the same stack.
    config.set_deserialize_strict("wipe_tower_wall_type", "rib");
    const WipeTowerFootprint rib = estimate(config, 2, 0.21, 5., WipeTowerType::Type1);
    CHECK_THAT(rib.width, WithinAbs(rib.depth, 1e-9));
    CHECK_THAT(rib.depth, WithinAbs(WipeTower::estimate_rib_tower_bbox_side({{30.f, 0}, {45.f, 0}}, 35.f, 0.21f, 0.4f, 1.5f, 8.f, 0.f, 5.f), 1e-4));
}

TEST_CASE("Type1 sizes the tower from the configured tower line width", "[WipeTowerEstimate]") {
    // The shared-category stack above at a 0.8 mm prime_tower_line_width (the H3C process presets
    // set 0.6 or 0.8) instead of 0 for the nozzle-based 0.5 mm. Each purge is whole 0.8 mm lines
    // over the 33.4 mm between the perimeters at a 1.2 mm gap: 6 lines for 30 mm3 and 9 for
    // 45 mm3, of which the worst layer purges the 45, behind one 0.8 mm perimeter.
    DynamicPrintConfig config = make_config();
    config.set_key_value("prime_tower_width", new ConfigOptionFloat(35.));
    config.set_key_value("prime_tower_infill_gap", new ConfigOptionPercent(150.));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(0.21));
    config.set_key_value("filament_prime_volume", new ConfigOptionFloats({30., 45.}));
    config.set_key_value("filament_adhesiveness_category", new ConfigOptionInts({0, 0}));
    REQUIRE(WipeTower::perimeter_width(0.4f, 0.f) == 0.5f);
    REQUIRE(WipeTower::perimeter_width(0.4f, 0.8f) == 0.8f);
    const WipeTowerFootprint nozzle_based = estimate(config, 2, 0.21, 5., WipeTowerType::Type1);
    CHECK_THAT(nozzle_based.depth, WithinAbs(11., 0.01));
    const double type2_depth = estimate(config, 2, 0.21, 5.).depth;

    config.set_key_value("prime_tower_line_width", new ConfigOptionFloat(0.8));
    const WipeTowerFootprint fp = estimate(config, 2, 0.21, 5., WipeTowerType::Type1);
    CHECK_THAT(fp.width, WithinAbs(35., 1e-9));
    CHECK_THAT(fp.depth, WithinAbs(0.8 + 9 * 1.2, 0.01));
    // Four 0.755 mm brim loops plus half a loop, where the 0.455 mm default lays seven.
    CHECK_THAT(fp.brim_width, WithinAbs(WipeTower::estimate_brim_real_width(3.f, 0.4f, 0.21f, false, 0.8f), 1e-6));
    CHECK_THAT(fp.brim_width, WithinAbs(3.397, 0.001));
    CHECK_THAT(nozzle_based.brim_width, WithinAbs(3.412, 0.001));
    // A rib wall squares the stack at the same line width.
    config.set_deserialize_strict("wipe_tower_wall_type", "rib");
    const WipeTowerFootprint rib = estimate(config, 2, 0.21, 5., WipeTowerType::Type1);
    CHECK_THAT(rib.depth, WithinAbs(WipeTower::estimate_rib_tower_bbox_side({{30.f, 0}, {45.f, 0}}, 35.f, 0.21f, 0.4f, 1.5f, 8.f, 0.f, 5.f, 0.8f), 1e-4));
    CHECK(rib.depth > WipeTower::estimate_rib_tower_bbox_side({{30.f, 0}, {45.f, 0}}, 35.f, 0.21f, 0.4f, 1.5f, 8.f, 0.f, 5.f) + 0.1);
    // Type2 sizes from its purge volume and does not read the setting.
    config.set_deserialize_strict("wipe_tower_wall_type", "rectangle");
    CHECK_THAT(estimate(config, 2, 0.21, 5.).depth, WithinAbs(type2_depth, 1e-9));
}

TEST_CASE("An explicit line width equal to the automatic width keeps the tower brim in place", "[WipeTowerEstimate]") {
    // Even one float step can move the tower footprint across a coordinate rounding boundary.
    const float automatic = WipeTower::estimate_brim_real_width(3.f, 0.4f, 0.2f, true);
    const float width     = WipeTower::perimeter_width(0.4f, 0.f);
    CHECK_THAT(automatic, WithinAbs(WipeTower::estimate_brim_real_width(3.f, 0.4f, 0.2f, true, width), 0.));
}

TEST_CASE("A mixed slot is purged as its physical components", "[WipeTowerEstimate]") {
    // Slots 4 and 5 blend 1+2 and 1+3: every layer prints one component per mixed slot, so a
    // plate using all five slots purges the three physical filaments and nothing more.
    const WipeTowerType type = GENERATE(WipeTowerType::Type1, WipeTowerType::Type2);
    DynamicPrintConfig  config = make_config();
    config.set_key_value("filament_prime_volume", new ConfigOptionFloats({100., 100., 100., 100., 100.}));
    config.set_key_value("filament_adhesiveness_category", new ConfigOptionInts({0, 0, 0, 0, 0}));
    config.set_key_value("filament_is_mixed", new ConfigOptionBools(std::vector<unsigned char>{0, 0, 0, 1, 1}));
    config.set_key_value("filament_mixed_components", new ConfigOptionStrings({"", "", "", "1,2", "1,3"}));
    const double physical = estimate(config, 3, 0.2, 5., type).depth;
    REQUIRE(physical > estimate(config, 2, 0.2, 5., type).depth);
    CHECK_THAT(estimate(config, 5, 0.2, 5., type).depth, WithinAbs(physical, 1e-9));
    // The same slots with the mixed flags cleared are five filaments, which is what sized the
    // tower before and refused positions the printed tower fits.
    DynamicPrintConfig unmixed = config;
    unmixed.set_key_value("filament_is_mixed", new ConfigOptionBools(std::vector<unsigned char>{0, 0, 0, 0, 0}));
    CHECK(estimate(unmixed, 5, 0.2, 5., type).depth > physical);
    // Mixed slots alone still purge their components, and a single one already changes tools.
    CHECK_THAT(estimate_wipe_tower_footprint(config, type, {3, 4}, 0.2, 5.).depth, WithinAbs(physical, 1e-9));
    CHECK_THAT(estimate_wipe_tower_footprint(config, type, {3}, 0.2, 5.).depth, WithinAbs(estimate(config, 2, 0.2, 5., type).depth, 1e-9));
}

TEST_CASE("A second nozzle adds the ramming of one nozzle change per layer", "[WipeTowerEstimate]") {
    // Two filaments on two nozzles: the tool order crosses once per layer, and Type1 rams 10 mm
    // of filament as three 1.0 mm nozzle-change lines (see the WipeTower case).
    DynamicPrintConfig config = make_config();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4}));
    config.set_key_value("filament_change_length", new ConfigOptionFloats({10., 10.}));
    config.set_key_value("filament_diameter", new ConfigOptionFloats({1.75, 1.75}));
    config.set_key_value("filament_map", new ConfigOptionInts({1, 1}));
    const double same_nozzle = estimate(config, 2, 0.2, 5., WipeTowerType::Type1).depth;
    config.set_key_value("filament_map", new ConfigOptionInts({1, 2}));
    CHECK_THAT(estimate(config, 2, 0.2, 5., WipeTowerType::Type1).depth - same_nozzle, WithinAbs(3., 1e-4));
}

TEST_CASE("A cyclic two-nozzle tower rounds each nozzle change to whole rows", "[WipeTowerEstimate]") {
    DynamicPrintConfig config = make_config();
    config.set_deserialize_strict({{"nozzle_diameter", "0.4,0.4"}, {"filament_map", "1,2"}, {"toolchange_ordering", "cyclic"},
                                   {"filament_change_length", "0,0"}, {"filament_diameter", "1.75,1.75"}, {"prime_tower_width", "60"}});
    const double without_ramming = estimate(config, 2, 0.2, 5., WipeTowerType::Type1).depth;
    // At this width 10 mm takes three rows and 5 mm takes two. A single 15 mm ram would use four.
    config.set_key_value("filament_change_length", new ConfigOptionFloats({10., 5.}));
    CHECK_THAT(estimate(config, 2, 0.2, 5., WipeTowerType::Type1).depth - without_ramming, WithinAbs(5., 1e-4));
}

TEST_CASE("A hotend rack adds the ramming of a hotend change for each filament after the first", "[WipeTowerEstimate]") {
    // One toolhead carries the rack, so nozzle_diameter has one entry. The hotends are chosen while slicing, so
    // the estimate counts every filament as its own hotend, as the two-nozzle case above does for two nozzles.
    DynamicPrintConfig config = make_config();
    config.set_key_value("filament_prime_volume", new ConfigOptionFloats({100., 100., 100.}));
    config.set_key_value("filament_adhesiveness_category", new ConfigOptionInts({0, 0, 0}));
    config.set_key_value("filament_change_length", new ConfigOptionFloats({10., 10., 10.}));
    config.set_key_value("filament_diameter", new ConfigOptionFloats({1.75, 1.75, 1.75}));
    const double two_on_one_hotend   = estimate(config, 2, 0.2, 5., WipeTowerType::Type1).depth;
    const double three_on_one_hotend = estimate(config, 3, 0.2, 5., WipeTowerType::Type1).depth;
    config.set_key_value("handle_hotend_as_extruder", new ConfigOptionBool(true));
    CHECK_THAT(estimate(config, 2, 0.2, 5., WipeTowerType::Type1).depth - two_on_one_hotend, WithinAbs(3., 1e-4));
    CHECK_THAT(estimate(config, 3, 0.2, 5., WipeTowerType::Type1).depth - three_on_one_hotend, WithinAbs(6., 1e-4));
}

TEST_CASE("The tower is sized for the first layer when it is the thinnest", "[WipeTowerEstimate]") {
    // Both planners reserve the worst layer: a 0.28 mm print with a 0.2 mm first layer needs
    // the 0.2 mm depth, while a thicker first layer changes nothing.
    DynamicPrintConfig config = make_config();
    const double at_thinnest = estimate(config, 3, 0.2, 5.).depth;
    CHECK_THAT(estimate(config, 3, 0.28, 5.).depth, WithinAbs(at_thinnest, 1e-9));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(0.3));
    CHECK(estimate(config, 3, 0.28, 5.).depth < at_thinnest);
}

TEST_CASE("Object height sets the stability floor and the auto brim", "[WipeTowerEstimate]") {
    DynamicPrintConfig config = make_config();
    // Two filaments purge once: 12 mm, lifted to the 20 mm floor of a 100 mm tower.
    CHECK_THAT(estimate(config, 2, 0.2, 100.).depth, WithinAbs(20., 1e-9));
    config.set_key_value("prime_tower_brim_width", new ConfigOptionFloat(-1.));
    const double auto_brim = WipeTower::get_auto_brim_by_height(50.f);
    CHECK_THAT(estimate(config, 2, 0.2, 50.).brim_width, WithinAbs(printed_brim(auto_brim, WipeTowerType::Type2), 1e-6));
    CHECK_THAT(estimate(config, 2, 0.2, 50., WipeTowerType::Type1).brim_width, WithinAbs(printed_brim(auto_brim, WipeTowerType::Type1), 1e-6));
}

TEST_CASE("A single filament only gets a tower when one is printed anyway", "[WipeTowerEstimate]") {
    DynamicPrintConfig config = make_config();
    CHECK_THAT(estimate(config, 1, 0.2, 100.).depth, WithinAbs(0., 1e-9));
    CHECK_THAT(estimate(config, 0, 0.2, 100.).width, WithinAbs(0., 1e-9));

    // Wrapping detection prints a tower on the first layers whatever the filament count: the
    // Type1 planner's fixed 10 mm, the stability floor otherwise.
    config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(true));
    CHECK_THAT(estimate(config, 1, 0.2, 100.).depth, WithinAbs(20., 1e-9));
    CHECK_THAT(estimate(config, 1, 0.2, 100., WipeTowerType::Type1).depth, WithinAbs(WipeTower::get_wrapping_detection_depth(), 1e-9));
    config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));

    // A raft is not one of them: normalize_fdm_2 clears enable_prime_tower for a plate that
    // purges one filament unless smooth timelapse or wrapping detection is on, so a raft
    // alone leaves no tower to reserve for.
    config.set_key_value("raft_layers", new ConfigOptionInt(3));
    CHECK_THAT(estimate(config, 1, 0.2, 100.).depth, WithinAbs(0., 1e-9));
    config.set_key_value("raft_layers", new ConfigOptionInt(0));

    config.set_deserialize_strict("timelapse_type", "1");
    // A tower printed with no tool change is exactly the planner's idle depth: there is
    // nothing to purge, and WipeTower2 sizes it at the stability floor.
    CHECK_THAT(estimate(config, 1, 0.2, 100.).depth, WithinAbs(20., 1e-9));
    CHECK_THAT(estimate(config, 1, 0.2, 5.).depth, WithinAbs(WipeTower::get_limit_depth_by_height(5.f), 1e-9));
}

TEST_CASE("A tool change reserves a tower even with nothing to purge", "[WipeTowerEstimate]") {
    // The purge volumes are configurable down to zero, but the tool changes are still printed
    // on the tower and both planners still floor it - so the estimate has to floor it too.
    // Type1 plans per filament and already reserves one; Type2 has only the volume to go on.
    const double     height = GENERATE(5., 100.);
    const float      floor  = WipeTower::get_limit_depth_by_height(float(height));
    const char      *wall   = GENERATE("rectangle", "rib");
    DynamicPrintConfig config = make_config(wall);
    config.set_key_value("prime_volume", new ConfigOptionFloat(0.));
    config.set_key_value("filament_prime_volume", new ConfigOptionFloats({0.}));

    CHECK(estimate(config, 3, 0.2, height, WipeTowerType::Type2).depth >= floor);
    CHECK(estimate(config, 3, 0.2, height, WipeTowerType::Type1).depth >= floor);
    // Still nothing for a lone filament with no other reason.
    CHECK_THAT(estimate(config, 1, 0.2, height, WipeTowerType::Type2).depth, WithinAbs(0., 1e-9));
    CHECK_THAT(estimate(config, 1, 0.2, height, WipeTowerType::Type1).depth, WithinAbs(0., 1e-9));
}

TEST_CASE("Both wall types agree on whether there is a tower at all", "[WipeTowerEstimate]") {
    // A wall type may only change the shape of the tower, never whether one is reserved:
    // reporting no tower for one that is built collapses the validation hull to a point.
    const double height = GENERATE(5., 100.);
    DynamicPrintConfig rect = make_config();
    DynamicPrintConfig rib  = make_config("rib");

    // No tool change and nothing else that prints a tower - neither wall type reserves one.
    CHECK_THAT(estimate(rect, 1, 0.2, height).depth, WithinAbs(0., 1e-9));
    CHECK_THAT(estimate(rib, 1, 0.2, height).depth, WithinAbs(0., 1e-9));

    // Not even on a dual-nozzle printer, where a lone filament still needs no purge.
    rect.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4}));
    rib.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4}));
    CHECK_THAT(estimate(rect, 1, 0.2, height).depth, WithinAbs(0., 1e-9));
    CHECK_THAT(estimate(rib, 1, 0.2, height).depth, WithinAbs(0., 1e-9));

    // With a tool change both reserve one, and both respect the stability floor.
    CHECK(estimate(rect, 2, 0.2, height).depth >= WipeTower::get_limit_depth_by_height(float(height)));
    CHECK(estimate(rib, 2, 0.2, height).depth >= WipeTower::get_limit_depth_by_height(float(height)));
}

TEST_CASE("A rib wall squares the tower and caps the rib width", "[WipeTowerEstimate]") {
    DynamicPrintConfig config = make_config("rib");
    // sqrt(23.5 * 50) rounded up to whole lines is 34.5 mm. Laid again at that width the purges take 34 rows
    // each, 34.5 mm of depth. The 8 mm rib bulge along the diagonal comes on top.
    const double body = 34.5;
    WipeTowerFootprint fp = estimate(config, 3, 0.2, 5.);
    CHECK_THAT(fp.depth, WithinAbs(8. / std::sqrt(2.) + body, 1e-5));
    CHECK_THAT(fp.width, WithinAbs(fp.depth, 1e-9));
    // The extra rib length runs along the diagonal and grows the footprint by its projection.
    config.set_key_value("wipe_tower_extra_rib_length", new ConfigOptionFloat(4.));
    CHECK_THAT(estimate(config, 3, 0.2, 5.).depth, WithinAbs((8. + 4.) / std::sqrt(2.) + body, 1e-5));
    // A tiny tower caps the rib width at half its depth: 9 x 4.5 mm body, 2.25 mm rib. The planner purges
    // at least the minimal purge, so that goes too.
    config.set_key_value("wipe_tower_extra_rib_length", new ConfigOptionFloat(0.));
    config.set_key_value("prime_volume", new ConfigOptionFloat(5.));
    config.set_key_value("filament_minimal_purge_on_wipe_tower", new ConfigOptionFloats({0.}));
    CHECK_THAT(estimate(config, 2, 0.2, 5.).depth, WithinAbs(2.25 / std::sqrt(2.) + 9., 1e-5));
}

TEST_CASE("Every wall and tower type is read the same from a preset and a static config", "[WipeTowerEstimate]") {
    // The GUI, arrange and the CLI pass a DynamicPrintConfig whose enums are
    // ConfigOptionEnumGeneric; Print passes a static config whose enums are ConfigOptionEnum<T>.
    // Both the wall type and the planner selection are read by value, so both give the same shape.
    const char *wall_type  = GENERATE("rectangle", "cone", "rib");
    const char *tower_type = GENERATE("type1", "type2");
    DynamicPrintConfig preset = make_config(wall_type);
    preset.set_deserialize_strict("wipe_tower_type", tower_type);
    REQUIRE(dynamic_cast<const ConfigOptionEnumGeneric *>(preset.option("wipe_tower_wall_type")) != nullptr);

    FullPrintConfig static_config;
    static_config.apply(preset, true);
    REQUIRE(static_config.wipe_tower_wall_type.serialize() == wall_type);
    REQUIRE(static_config.wipe_tower_type.serialize() == tower_type);

    const WipeTowerType type = resolve_wipe_tower_type(preset);
    CHECK(type == (std::string(tower_type) == "type1" ? WipeTowerType::Type1 : WipeTowerType::Type2));
    CHECK(resolve_wipe_tower_type(static_config) == type);

    // Three filaments purge twice per layer on a 5 mm object.
    const WipeTowerFootprint fp          = estimate(preset, 3, 0.2, 5., type);
    const WipeTowerFootprint from_static = estimate(static_config, 3, 0.2, 5., type);
    CHECK(fp.depth > 0.);
    if (std::string(wall_type) == "rib")
        CHECK_THAT(fp.width, WithinAbs(fp.depth, 1e-9));
    else
        CHECK_THAT(fp.width, WithinAbs(50., 1e-9));
    CHECK_THAT(from_static.width, WithinAbs(fp.width, 1e-9));
    CHECK_THAT(from_static.depth, WithinAbs(fp.depth, 1e-9));
    CHECK_THAT(from_static.brim_width, WithinAbs(fp.brim_width, 1e-9));

    // Smooth timelapse is the other enum the estimate reads: a lone filament gets a tower
    // through both storages too.
    preset.set_deserialize_strict("timelapse_type", "1");
    static_config.apply(preset, true);
    CHECK(estimate(preset, 1, 0.2, 5., type).depth > 0.);
    CHECK(estimate(static_config, 1, 0.2, 5., type).depth > 0.);
}

TEST_CASE("The first-layer outline bulges only for a Type2 cone wall", "[WipeTowerEstimate]") {
    // Read off a preset-shaped config, whose enums are ConfigOptionEnumGeneric: a cast to
    // ConfigOptionEnum<T> sees no wall type there and would never find the cone.
    DynamicPrintConfig config = make_config("cone");
    config.set_key_value("wipe_tower_cone_angle", new ConfigOptionFloat(25.));
    REQUIRE(dynamic_cast<const ConfigOptionEnumGeneric *>(config.option("wipe_tower_wall_type")) != nullptr);
    const Polygon box = Polygon::new_scale({{0., 0.}, {35., 0.}, {35., 20.}, {0., 20.}});
    auto is_box = [&box](const Polygon &outline) { return diff(Polygons{outline}, Polygons{box}).empty(); };

    // A 25-degree cone on a 100 mm tower has a 22 mm base radius, past the 10 mm half-depth.
    const Polygon cone = estimate_wipe_tower_first_layer_outline(config, WipeTowerType::Type2, 35., 20., 100.);
    CHECK(unscaled(get_extents(cone).max.y()) > 20. + 1.);
    CHECK(diff(Polygons{box}, Polygons{cone}).empty());
    // Type1 ignores the cone option, and the other wall types have no cone.
    CHECK(is_box(estimate_wipe_tower_first_layer_outline(config, WipeTowerType::Type1, 35., 20., 100.)));
    for (const char *wall_type : {"rectangle", "rib"}) {
        config.set_deserialize_strict("wipe_tower_wall_type", wall_type);
        CHECK(is_box(estimate_wipe_tower_first_layer_outline(config, WipeTowerType::Type2, 35., 20., 100.)));
    }
    // The static config Print holds gives the same outline.
    config.set_deserialize_strict("wipe_tower_wall_type", "cone");
    FullPrintConfig static_config;
    static_config.apply(config, true);
    const Polygon from_static = estimate_wipe_tower_first_layer_outline(static_config, WipeTowerType::Type2, 35., 20., 100.);
    CHECK(from_static.points == cone.points);
}

TEST_CASE("A Bambu Lab printer always gets the Type1 planner", "[WipeTowerEstimate]") {
    DynamicPrintConfig config = make_config();
    config.set_deserialize_strict("wipe_tower_type", "type2");
    config.set_key_value("printer_model", new ConfigOptionString("Bambu Lab X1 Carbon"));
    CHECK(resolve_wipe_tower_type(config) == WipeTowerType::Type1);
    config.set_key_value("printer_model", new ConfigOptionString("Voron 2.4"));
    CHECK(resolve_wipe_tower_type(config) == WipeTowerType::Type2);
    config.erase("wipe_tower_type");
    CHECK(resolve_wipe_tower_type(config) == WipeTowerType::Type2);
}

TEST_CASE("A Type2 tower on two nozzles purges every filament and nothing for the filament change", "[WipeTowerEstimate]") {
    // The Type2 planner purges the prime volume at each change; only Type1 rams the filament
    // change length, and it plans that per filament.
    DynamicPrintConfig config = make_config();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.4}));
    config.set_key_value("filament_diameter", new ConfigOptionFloats({31.22, 31.22}));
    // Two purges of 100 mm3.
    for (const double change_length : {0., 10.}) {
        CAPTURE(change_length);
        config.set_key_value("filament_change_length", new ConfigOptionFloats({change_length, change_length}));
        CHECK_THAT(estimate(config, 2, 0.2, 5.).depth, WithinAbs(2. * 11.5 + 0.5, 1e-5));
    }
}

TEST_CASE("The shipped defaults size the tower from the flush matrix", "[WipeTowerEstimate]") {
    // Both keys default to true, so the shipped configuration purges the flush volumes rather
    // than the prime volume.
    DynamicPrintConfig config = preset_shaped_defaults();
    REQUIRE(config.opt_bool("purge_in_prime_tower"));
    REQUIRE(config.opt_bool("single_extruder_multi_material"));
    config.set_key_value("prime_tower_width", new ConfigOptionFloat(50.));
    config.set_deserialize_strict("wipe_tower_wall_type", "rectangle");
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));

    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({0., 200., 300., 0.}));
    config.set_key_value("flush_multiplier", new ConfigOptionFloats({1.}));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(0.2));
    config.set_key_value("enable_filament_ramming", new ConfigOptionBool(false));

    // One change per layer, in either direction: 300 mm3 are 68 rows.
    CHECK_THAT(estimate(config, 2, 0.2, 5.).depth, WithinAbs(34.5, 1e-5));
    // Cyclic ordering changes in both directions on every layer: 46 more rows for 200 mm3.
    config.set_deserialize_strict("toolchange_ordering", "cyclic");
    CHECK_THAT(estimate(config, 2, 0.2, 5.).depth, WithinAbs(57.5, 1e-5));
    // A lone filament makes no tool change.
    CHECK_THAT(estimate(config, 1, 0.2, 5.).depth, WithinAbs(0., 1e-9));
}

TEST_CASE("The flush estimate counts the filaments on the plate in the order that flushes least", "[WipeTowerEstimate]") {
    DynamicPrintConfig config = preset_shaped_defaults();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    config.set_key_value("filament_minimal_purge_on_wipe_tower", new ConfigOptionFloats({0.}));
    config.set_key_value("flush_multiplier", new ConfigOptionFloats({0.5}));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({
          0., 100., 300., 900.,
        200.,   0.,  80., 900.,
        400., 500.,   0., 900.,
        900., 900., 900.,   0.}));

    // From filament 3 the cheapest order is 1 then 2: 400 + 100. The other starts flush less, and the unused
    // fourth filament does not count.
    CHECK(WipeTower2::estimate_semm_flush_volumes(config, {0, 1, 2}) == std::vector<float>{200.f, 50.f});
    CHECK(WipeTower2::estimate_semm_flush_volumes(config, {0, 1}) == std::vector<float>{100.f});
    CHECK(WipeTower2::estimate_semm_flush_volumes(config, {2}).empty());
    // Cyclic ordering keeps its sequence whatever it flushes, and changes back to its first filament.
    config.set_deserialize_strict("toolchange_ordering", "cyclic");
    CHECK(WipeTower2::estimate_semm_flush_volumes(config, {0, 1, 2}) == std::vector<float>{50.f, 40.f, 200.f});
    config.set_deserialize_strict("toolchange_cyclic_order", "4,3,2");
    CHECK(WipeTower2::estimate_semm_flush_volumes(config, {0, 1, 2}) == std::vector<float>{250.f, 100.f, 150.f});
    CHECK(WipeTower2::estimate_semm_flush_volumes(config, {2}).empty());
    config.set_deserialize_strict("toolchange_ordering", "default");
    // An empty plate is sized for filaments the matrix may not hold.
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({0.}));
    CHECK(WipeTower2::estimate_semm_flush_volumes(config, {0, 1}).size() == 1);
}

TEST_CASE("A config missing a tower key falls back to that key's default", "[WipeTowerEstimate]") {
    // The signature takes any ConfigBase: an absent key must read as its declared default.
    const DynamicPrintConfig full = make_config();
    DynamicPrintConfig       partial = full;
    partial.erase("wipe_tower_extra_spacing");
    REQUIRE(partial.option("wipe_tower_extra_spacing") == nullptr);

    DynamicPrintConfig defaulted = full;
    defaulted.set_key_value("wipe_tower_extra_spacing",
                            print_config_def.get("wipe_tower_extra_spacing")->default_value->clone());
    CHECK_THAT(estimate(partial, 3, 0.2, 5.).depth, WithinAbs(estimate(defaulted, 3, 0.2, 5.).depth, 1e-9));
}

TEST_CASE("prime_tower_is_printed answers exactly what normalize_fdm_2 decides", "[WipeTowerEstimate]") {
    // The estimate says how big a tower is; this says whether there is one, and the authority is
    // normalize_fdm_2, which clears enable_prime_tower before the plate is sliced. Pre-slice
    // consumers cannot call it (it mutates a config), so the rule is mirrored - and mirrored rules
    // drift, which is what this pins. Every combination the rule looks at, both verdicts compared.
    const int  used_filaments = GENERATE(1, 2, 3);
    const bool has_mixed      = GENERATE(false, true);
    const int  num_instances  = GENERATE(1, 2);
    const bool by_object      = GENERATE(false, true);
    const bool smooth         = GENERATE(false, true);
    const bool wrapping       = GENERATE(false, true);

    DynamicPrintConfig config = preset_shaped_defaults();
    config.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
    // A plate can inherit or override either process preset sequence.
    config.set_deserialize_strict("print_sequence", GENERATE("by layer", "by object"));
    config.set_deserialize_strict("timelapse_type", smooth ? "1" : "0");
    config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(wrapping));
    config.set_key_value("filament_is_mixed", new ConfigOptionBools(
        has_mixed ? std::vector<unsigned char>{0, 1} : std::vector<unsigned char>{0, 0}));
    REQUIRE(has_any_mixed_filament(config.option<ConfigOptionBools>("filament_is_mixed")->values) == has_mixed);

    DynamicPrintConfig normalized = config;
    normalized.set_deserialize_strict("print_sequence", by_object ? "by object" : "by layer");
    normalized.normalize_fdm_2(num_instances, used_filaments);
    const bool slicer_prints_one = normalized.opt_bool("enable_prime_tower");

    const PrintSequence sequence = by_object ? PrintSequence::ByObject : PrintSequence::ByLayer;
    CHECK(prime_tower_is_printed(config, sequence, used_filaments, num_instances, has_mixed) == slicer_prints_one);
}

TEST_CASE("prime_tower_is_printed follows the option the user set", "[WipeTowerEstimate]") {
    DynamicPrintConfig config = preset_shaped_defaults();
    config.set_key_value("enable_prime_tower", new ConfigOptionBool(false));
    CHECK_FALSE(prime_tower_is_printed(config, PrintSequence::ByLayer, 2, 1, false));

    // Below one filament normalize_fdm_2 leaves the option alone, so this does too.
    config.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
    CHECK(prime_tower_is_printed(config, PrintSequence::ByLayer, 0, 1, false));
}

// A size x size mm footprint anchored at its lower-left corner, on a plate whose anchors may
// lie anywhere in [0, 90] x [0, 90].
static Polygon square_footprint(double size) { return Polygon({ {0, 0}, {scaled(size), 0}, {scaled(size), scaled(size)}, {0, scaled(size)} }); }
static Polygon box(double x0, double y0, double x1, double y1)
{
    return Polygon({ {scaled(x0), scaled(y0)}, {scaled(x1), scaled(y0)}, {scaled(x1), scaled(y1)}, {scaled(x0), scaled(y1)} });
}
static const BoundingBox plate_anchors(Point(0, 0), Point(scaled(90.), scaled(90.)));

// The footprint placed at `anchor` overlaps no obstacle: at most it touches one.
static bool clear_of(Polygon footprint, const Point &anchor, const Polygons &obstacles)
{
    footprint.translate(anchor);
    double overlap = 0.;
    for (const Polygon &shared : intersection(Polygons{ footprint }, obstacles))
        overlap += std::abs(shared.area());
    return overlap < scaled(0.01) * scaled(0.01);
}

TEST_CASE("A tower already clear of every object stays where it is", "[WipeTowerEstimate]") {
    const Point target(scaled(10.), scaled(70.));
    const std::optional<Point> anchor = nearest_clear_wipe_tower_anchor(plate_anchors, square_footprint(10.), { box(40., 0., 60., 100.) }, target);
    REQUIRE(anchor.has_value());
    CHECK(*anchor == target);
}

TEST_CASE("A tower that lands on an object moves to the nearest side of it", "[WipeTowerEstimate]") {
    // A strip from x 40 to 60 covers the plate's full depth. Anchored at x 42 the footprint
    // spans 42-52, so it clears the strip at x 30 (12 mm left) or x 60 (18 mm right).
    const Polygons obstacles = { box(40., 0., 60., 100.) };
    const std::optional<Point> anchor = nearest_clear_wipe_tower_anchor(plate_anchors, square_footprint(10.), obstacles,
                                                                        Point(scaled(42.), scaled(50.)));
    REQUIRE(anchor.has_value());
    CHECK(clear_of(square_footprint(10.), *anchor, obstacles));
    CHECK_THAT(unscaled(anchor->x()), WithinAbs(30., 1e-3));
    CHECK_THAT(unscaled(anchor->y()), WithinAbs(50., 1e-3));
}

TEST_CASE("A tower is placed nearest its saved position even when that is off the plate", "[WipeTowerEstimate]") {
    // Saved at y 120, past the plate. An object covers the top-left corner, so the nearest
    // anchor on the plate is the top edge right of the object (x 30), not straight below.
    const Polygons obstacles = { box(0., 60., 30., 100.) };
    const std::optional<Point> anchor = nearest_clear_wipe_tower_anchor(plate_anchors, square_footprint(10.), obstacles,
                                                                        Point(scaled(20.), scaled(120.)));
    REQUIRE(anchor.has_value());
    CHECK(clear_of(square_footprint(10.), *anchor, obstacles));
    CHECK_THAT(unscaled(anchor->x()), WithinAbs(30., 1e-3));
    CHECK_THAT(unscaled(anchor->y()), WithinAbs(90., 1e-3));
}

TEST_CASE("A rotated tower keeps its turned footprint off the objects", "[WipeTowerEstimate]") {
    // Turned 90 degrees about its anchor, the footprint spans x - 10 to x. Saved at x 65 it
    // would reach back to 55, so it moves right until it starts at the strip's edge.
    Polygon footprint = square_footprint(10.);
    footprint.rotate(PI / 2.);
    const Polygons obstacles = { box(40., 0., 60., 100.) };
    const std::optional<Point> anchor = nearest_clear_wipe_tower_anchor(plate_anchors, footprint, obstacles,
                                                                        Point(scaled(65.), scaled(50.)));
    REQUIRE(anchor.has_value());
    CHECK(clear_of(footprint, *anchor, obstacles));
    CHECK_THAT(unscaled(anchor->x()), WithinAbs(70., 1e-3));
}

TEST_CASE("A plate with no room for the tower reports that no anchor is clear", "[WipeTowerEstimate]") {
    CHECK_FALSE(nearest_clear_wipe_tower_anchor(plate_anchors, square_footprint(10.), { box(-5., -5., 105., 105.) },
                                                Point(scaled(50.), scaled(50.)))
                    .has_value());
}

TEST_CASE("A tower pinned to one coordinate by a cramped plate can still move along the other", "[WipeTowerEstimate]") {
    // The plate is only as wide as the tower: every anchor has x 0.
    const BoundingBox column(Point(0, 0), Point(0, scaled(90.)));
    const Polygons obstacles = { box(-5., 42., 15., 62.) };
    const std::optional<Point> anchor = nearest_clear_wipe_tower_anchor(column, square_footprint(10.), obstacles,
                                                                        Point(0, scaled(45.)));
    // Blocked from y 32 to 62: down 13 mm beats up 17 mm.
    REQUIRE(anchor.has_value());
    CHECK(clear_of(square_footprint(10.), *anchor, obstacles));
    CHECK_THAT(unscaled(anchor->x()), WithinAbs(0., 1e-3));
    CHECK_THAT(unscaled(anchor->y()), WithinAbs(32., 1e-3));
}

TEST_CASE("A single anchor is kept when clear and refused when taken", "[WipeTowerEstimate]") {
    // Bounds that are one point ask whether that exact spot is clear.
    const Point     spot(scaled(10.), scaled(10.));
    const BoundingBox only_spot(spot, spot);
    const std::optional<Point> clear = nearest_clear_wipe_tower_anchor(only_spot, square_footprint(10.), { box(40., 0., 60., 100.) }, spot);
    REQUIRE(clear.has_value());
    CHECK(*clear == spot);
    CHECK_FALSE(nearest_clear_wipe_tower_anchor(only_spot, square_footprint(10.), { box(15., 0., 60., 100.) }, spot).has_value());
}

TEST_CASE("A tower slides off a slanted side of an object", "[WipeTowerEstimate]") {
    // The triangle's left side runs from (40, 0) to (50, 40), x = 40 + y / 4. The footprint's
    // lower-right corner leads into it, so the clear anchors stop at x = 30 + y / 4, a line
    // 13.75 / sqrt(1 + 1/16) mm from the saved anchor (45, 5): shorter than moving straight left.
    const Polygons obstacles = { Polygon({ {scaled(40.), 0}, {scaled(60.), 0}, {scaled(50.), scaled(40.)} }) };
    const Point    target(scaled(45.), scaled(5.));
    const std::optional<Point> anchor = nearest_clear_wipe_tower_anchor(plate_anchors, square_footprint(10.), obstacles, target);
    REQUIRE(anchor.has_value());
    CHECK(clear_of(square_footprint(10.), *anchor, obstacles));
    CHECK_THAT(unscaled((*anchor - target).cast<double>().norm()), WithinAbs(13.75 / std::sqrt(1. + 1. / 16.), 1e-3));
}
