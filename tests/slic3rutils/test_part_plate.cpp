#include "libslic3r/CustomGCode.hpp"
// PartPlate.hpp reaches wx/wxprec.h, which needs the Windows headers first.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    // Match the GUI precompiled header: wx/msw/wrapcctl.h needs HDITEM from CommCtrl.h.
    #include <CommCtrl.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "../fff_print/test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {
DynamicPrintConfig nozzle_config(std::vector<double> nozzle_diameters,
                                 std::vector<int>    filament_map,
                                 std::vector<int>    physical_extruder_map)
{
    DynamicPrintConfig config;
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats(std::move(nozzle_diameters)));
    config.set_key_value("filament_map", new ConfigOptionInts(std::move(filament_map)));
    config.set_key_value("physical_extruder_map", new ConfigOptionInts(std::move(physical_extruder_map)));
    return config;
}

// Print settings for three filaments with no print-wide feature filament, brim, support or raft.
DynamicPrintConfig config_with_object_filaments_only()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("filament_colour", new ConfigOptionStrings(3, "#FFFFFF"));
    for (const char* key : {"outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
                            "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id"})
        config.set(key, 0);
    config.set("enable_support", false);
    config.set("raft_layers", 0);
    config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btNoBrim));
    return config;
}

struct ObjectOnPlate
{
    Model        model;
    PartPlate    plate{nullptr, Vec3d::Zero(), 200, 200, 200., nullptr, &model, true, ptFFF};
    ModelObject* object{model.add_object()};
    ModelVolume* part{object->add_volume(make_cube(10., 10., 10.), ModelVolumeType::MODEL_PART, false)};

    ObjectOnPlate()
    {
        object->config.set("extruder", 1);
        object->add_instance()->set_offset(Vec3d(95., 95., 0.));
        plate.set_shape({{0., 0.}, {200., 0.}, {200., 200.}, {0., 200.}}, {}, {}, {}, Vec2d::Zero(), 0.f, 0.f);
        plate.add_instance(0, 0, false);
    }
};
} // namespace

TEST_CASE("Plate filament estimates use the layer switches of copies on that plate", "[PartPlate][InstanceLayerEvents]")
{
    ObjectOnPlate scene;
    scene.plate.set_index(0);
    auto config = config_with_object_filaments_only();
    scene.object->instances.front()->layer_events = {CustomGCode::MultiAsSingle, {{1., CustomGCode::ToolChange, 2, {}, {}}}};
    scene.object->add_instance()->layer_events = {CustomGCode::MultiAsSingle, {{1., CustomGCode::ToolChange, 3, {}, {}}}};
    scene.model.plates_custom_gcodes[0] = {CustomGCode::MultiAsSingle, {{1., CustomGCode::ToolChange, 3, {}, {}}}};
    config.set_deserialize_strict("print_sequence", "by object");
    CHECK(scene.plate.get_extruders(true, config, config) == std::vector<int>{1, 2});
    CHECK(scene.plate.get_extruders_under_cli(true, config) == std::vector<int>{1, 2});
    scene.plate.config()->set_deserialize_strict("print_sequence", "by layer");
    CHECK(scene.plate.get_extruders(true, config, config) == std::vector<int>{1, 3});
}

TEST_CASE("Vase preview clears only filament switches from the copies on its plate", "[PartPlate][InstanceLayerEvents][Preview]")
{
    ObjectOnPlate scene;
    ModelInstance *first = scene.object->instances.front();
    ModelInstance *second = scene.object->add_instance();
    second->set_offset(Vec3d(150., 95., 0.));
    scene.plate.add_instance(0, 1, false);
    ModelInstance *elsewhere = scene.object->add_instance();
    elsewhere->set_offset(Vec3d(300., 95., 0.));
    elsewhere->printable = false; // Excluded from this plate's slice.

    const CustomGCode::Info kept{CustomGCode::MultiAsSingle, {{0.4, CustomGCode::PausePrint, 1, {}, {}},
        {0.8, CustomGCode::Custom, 1, {}, "M117 keep"}}};
    auto marked = kept;
    marked.gcodes.push_back({0.8, CustomGCode::ToolChange, 2, {}, {}});
    marked.gcodes.push_back({100., CustomGCode::ToolChange, 2, {}, {}});
    first->layer_events = second->layer_events = elsewhere->layer_events = marked;
    scene.model.plates_custom_gcodes[0] = marked;

    Print print;
    const auto config = Test::multifilament_config(2, {{"print_sequence", "by object"}, {"spiral_mode", 1},
        {"enable_prime_tower", 0}, {"initial_layer_print_height", 0.2}, {"layer_height", 0.2}, {"layer_change_gcode", "G92 E0"},
        {"machine_pause_gcode", "M117 pause"}, {"change_filament_gcode", "T[next_extruder]"}});
    print.apply(scene.model, config);
    REQUIRE(Test::gcode(print).find("\nT1\n") != std::string::npos);

    scene.plate.update_slice_result_valid_state(true);
    REQUIRE(scene.plate.clear_instance_tool_changes());
    CHECK_FALSE(scene.plate.is_slice_result_valid());
    CHECK(first->layer_events == kept);
    CHECK(second->layer_events == kept);
    CHECK(elsewhere->layer_events == marked);
    CHECK(scene.model.plates_custom_gcodes.at(0) == marked);

    print.apply(scene.model, config);
    const std::string gcode = Test::gcode(print);
    CHECK(gcode.find("\nT1\n") == std::string::npos);
    CHECK(gcode.find("\nM117 pause\n") != std::string::npos);
    CHECK(gcode.find("\nM117 keep\n") != std::string::npos);
    scene.plate.update_slice_result_valid_state(true);
    CHECK_FALSE(scene.plate.clear_instance_tool_changes());
    CHECK(scene.plate.is_slice_result_valid());
}

TEST_CASE("A multi-nozzle printer without its own physical extruder map puts each filament on its own nozzle", "[PartPlate]")
{
    // Four nozzles, filament n on nozzle n, and the single-entry physical_extruder_map default.
    const DynamicPrintConfig config = nozzle_config({0.4, 0.4, 0.4, 0.4}, {1, 2, 3, 4}, {0});
    const PartPlate          plate;

    const int filament_id = GENERATE(1, 2, 3, 4);
    CHECK(plate.get_physical_extruder_by_filament_id(config, filament_id) == filament_id - 1);
}

TEST_CASE("A physical extruder map the profile sets decides the physical nozzle", "[PartPlate]")
{
    // Two nozzles whose physical order is the reverse of the logical one, as on a two-nozzle Bambu printer.
    const DynamicPrintConfig config = nozzle_config({0.4, 0.4}, {1, 2}, {1, 0});
    const PartPlate          plate;

    CHECK(plate.get_physical_extruder_by_filament_id(config, 1) == 1);
    CHECK(plate.get_physical_extruder_by_filament_id(config, 2) == 0);
}

TEST_CASE("A filament with no extruder to map to has no physical nozzle", "[PartPlate]")
{
    // Filament 2 is mapped to a fifth extruder the printer does not have; filament 0 and 3 do not exist.
    const DynamicPrintConfig config = nozzle_config({0.4, 0.4, 0.4, 0.4}, {1, 5}, {0});
    const PartPlate          plate;

    CHECK(plate.get_physical_extruder_by_filament_id(config, 2) == -1);
    CHECK(plate.get_physical_extruder_by_filament_id(config, 0) == -1);
    CHECK(plate.get_physical_extruder_by_filament_id(config, 3) == -1);
}

TEST_CASE("A feature filament a part or layer range sets is a filament the plate uses", "[PartPlate]")
{
    const std::string key = GENERATE("outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
                                     "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id");
    const bool        in_layer_range = GENERATE(false, true);
    ObjectOnPlate      on_plate;
    if (in_layer_range)
        on_plate.object->layer_config_ranges[{2., 5.}].set(key, 2);
    else
        on_plate.part->config.set(key, 2);
    DynamicPrintConfig config = config_with_object_filaments_only();

    CHECK(on_plate.plate.get_extruders(false, config, config) == std::vector<int>{1, 2});
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == std::vector<int>{1, 2});
}

TEST_CASE("The filament a layer range prints with is a filament the plate uses", "[PartPlate]")
{
    ObjectOnPlate on_plate;
    on_plate.object->layer_config_ranges[{2., 5.}].set("extruder", 2);
    DynamicPrintConfig config = config_with_object_filaments_only();

    CHECK(on_plate.plate.get_extruders(false, config, config) == std::vector<int>{1, 2});
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == std::vector<int>{1, 2});
}

TEST_CASE("A filament an object, part or layer range sets past the last filament slot is filament 1 on the plate", "[PartPlate]")
{
    enum class Where { Object, Part, PaintedPart, LayerRange };
    const auto [where, key, expected] = GENERATE(table<Where, std::string, std::vector<int>>({
        {Where::Object, "outer_wall_filament_id", {1, 2}},
        {Where::Part, "outer_wall_filament_id", {1, 2}},
        {Where::LayerRange, "outer_wall_filament_id", {1, 2}},
        {Where::Object, "extruder", {1}},
        {Where::Part, "extruder", {1}},
        {Where::PaintedPart, "extruder", {1, 3}},
        {Where::LayerRange, "extruder", {1, 2}},
    }));
    ObjectOnPlate on_plate;
    on_plate.object->config.set("extruder", 2);
    if (where == Where::Object)
        on_plate.object->config.set(key, 4);
    else if (where == Where::LayerRange)
        on_plate.object->layer_config_ranges[{2., 5.}].set(key, 4);
    else
        on_plate.part->config.set(key, 4);
    if (where == Where::PaintedPart) {
        TriangleSelector selector(on_plate.part->mesh());
        selector.set_facet(0, EnforcerBlockerType::Extruder3);
        REQUIRE(on_plate.part->mmu_segmentation_facets.set(selector));
    }
    DynamicPrintConfig config       = config_with_object_filaments_only();
    DynamicPrintConfig print_config = config;
    print_config.erase("filament_colour");

    CHECK(on_plate.plate.get_extruders(false, print_config, config) == expected);
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == expected);
}

TEST_CASE("A print-wide filament past the last filament slot resolves as the app's preset reset or the slicer's clamp does", "[PartPlate]")
{
    const auto [key, reset_by_app, clamped_by_slicer] = GENERATE(table<std::string, std::vector<int>, std::vector<int>>({
        {"outer_wall_filament_id", {2}, {1, 2}},
        {"support_filament", {2, 3}, {1, 2}},
        {"brim_filament_id", {2}, {2}},
    }));
    ObjectOnPlate on_plate;
    on_plate.object->config.set("extruder", 2);
    DynamicPrintConfig config = config_with_object_filaments_only();
    config.set(key, 4);
    config.set("enable_support", key == "support_filament");
    if (key == "brim_filament_id")
        config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
    DynamicPrintConfig print_config = config;
    print_config.erase("filament_colour");

    CHECK(on_plate.plate.get_extruders(false, print_config, config, true, true) == reset_by_app);
    CHECK(on_plate.plate.get_extruders(false, config, config) == clamped_by_slicer);
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == clamped_by_slicer);
}

TEST_CASE("A volume's feature filament is a filament the plate uses only when the volume makes print regions", "[PartPlate]")
{
    const auto [type, expected] = GENERATE(table<ModelVolumeType, std::vector<int>>({
        {ModelVolumeType::PARAMETER_MODIFIER, {1, 2}},
        {ModelVolumeType::PAINTED_MODIFIER, {1, 2}},
        {ModelVolumeType::NEGATIVE_VOLUME, {1}},
        {ModelVolumeType::SUPPORT_BLOCKER, {1}},
        {ModelVolumeType::SUPPORT_ENFORCER, {1}},
        {ModelVolumeType::PRECISE_SEAM_CENTER, {1}},
    }));
    ObjectOnPlate on_plate;
    on_plate.object->add_volume(make_cube(5., 5., 5.), type, false)->config.set("outer_wall_filament_id", 2);
    DynamicPrintConfig config = config_with_object_filaments_only();

    CHECK(on_plate.plate.get_extruders(false, config, config) == expected);
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == expected);
}

TEST_CASE("A mixed filament a part sets for its outer wall stands for its components on the plate", "[PartPlate]")
{
    ObjectOnPlate on_plate;
    on_plate.part->config.set("outer_wall_filament_id", 3);
    DynamicPrintConfig config = config_with_object_filaments_only();
    // Filament 3 mixes filaments 1 and 2.
    config.set_key_value("filament_is_mixed", new ConfigOptionBools({false, false, true}));
    config.set_key_value("filament_mixed_components", new ConfigOptionStrings({"", "", "1,2"}));

    CHECK(on_plate.plate.get_extruders(false, config, config) == std::vector<int>{1, 2});
    CHECK(on_plate.plate.get_extruders(false, config, config, false) == std::vector<int>{1, 3});
    CHECK(on_plate.plate.get_extruders_under_cli(false, config) == std::vector<int>{1, 2});
}
