#include <algorithm>
#include <cstddef>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "test_helpers.hpp"
#include "libslic3r/AdaptiveLayerMerge.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include <cmath>
#include <functional>
#include <libslic3r/libslic3r.h>
#include <limits>
#include <map>
#include <vector>
#include <string>
#include <string_view>
#include <utility>
#include "libslic3r/Flow.hpp"
#include "libslic3r/GCode/WipeTower.hpp"
#include "libslic3r/GCode/WipeTowerEstimate.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeReader.hpp"
#include <set>

using namespace Slic3r;
using namespace Slic3r::Test;
using Catch::Matchers::WithinAbs;

namespace {
void collect_heights(const ExtrusionEntityCollection &collection, std::vector<double> &heights)
{
    for (const ExtrusionEntity *entity : collection.entities) {
        if (const auto *nested = dynamic_cast<const ExtrusionEntityCollection *>(entity))
            collect_heights(*nested, heights);
        else if (const auto *path = dynamic_cast<const ExtrusionPath *>(entity))
            heights.push_back(path->height);
        else if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(entity))
            for (const auto &path : loop->paths)
                heights.push_back(path.height);
        else if (const auto *multi = dynamic_cast<const ExtrusionMultiPath *>(entity))
            for (const auto &path : multi->paths)
                heights.push_back(path.height);
    }
}

DynamicPrintConfig layer_config(unsigned int filaments = 2)
{
    // Construct at the final count: growing set_num_filaments() later leaves variant
    // metadata and the per-nozzle flush blocks at their original size.
    auto config = multifilament_config(filaments);
    config.set_deserialize_strict({
        {"nozzle_diameter", "0.4,0.4"}, {"extruder_layer_height", "0.1,0.2"},
        {"min_layer_height", "0.05,0.05"}, {"max_layer_height", "0.3,0.3"},
        {"layer_height", "0.2"}, {"initial_layer_print_height", "0.1"},
        {"filament_map", "1,2"}, {"enable_prime_tower", "0"},
        {"brim_type", "no_brim"}, {"skirt_loops", "0"},
        {"thick_bridges", "0"}, {"thick_internal_bridges", "0"},
        {"wall_loops", "2"}, {"sparse_infill_density", "20%"},
        {"top_shell_layers", "2"}, {"bottom_shell_layers", "2"},
        {"top_shell_thickness", "0"}, {"bottom_shell_thickness", "0"}
    });
    config.set_num_extruders(filaments);
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode")->value = fmmManual;
    size_flush_to_nozzles(config);
    return config;
}
}

TEST_CASE("Per-tool heights require a resolved mapping on a printer that accepts filament assignments", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    config.set_deserialize_strict({{"filament_map_mode", "Auto For Flush"}, {"layer_change_gcode", "G92 E0"}});
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.1)}, print, model, config);
    REQUIRE_FALSE(print.filament_map_assigns_tools());
    CHECK(print.validate().string == "");

    ReportedCapabilities reported;
    reported.takes_filament_mapping = true;
    print.set_reported_capabilities(reported);
    print.apply(model, config);
    REQUIRE(print.filament_map_assigns_tools());
    CHECK(print.validate().opt_key == "filament_map_mode");

    config.set_deserialize_strict("filament_map_mode", "Manual");
    print.apply(model, config);
    CHECK(print.validate().string == "");
}

TEST_CASE("Horizontal shells count the surface tool's layers on the fine grid", "[ExtruderLayerHeight][Regression]")
{
    auto config = layer_config();
    config.set_deserialize_strict({{"ensure_vertical_shell_thickness", "none"},
                                   {"top_surface_filament_id", "2"}, {"bottom_surface_filament_id", "2"}});
    Print print;
    Model model;
    init_print({make_cube(20., 20., 2.1)}, print, model, config);
    print.set_status_silent();
    print.process();

    // Two 0.2 mm shell layers on a 0.1 mm grid span four steps on top.
    // At the bottom the shared 0.1 mm first layer counts as one of the two.
    const auto &layers = print.objects().front()->layers();
    REQUIRE(layers.size() == 21);
    for (size_t i = 0; i < layers.size(); ++i) {
        bool sparse = false;
        for (const LayerRegion *region : layers[i]->regions())
            for (const Surface &surface : region->fill_surfaces.surfaces)
                if (surface.surface_type == stInternal)
                    sparse = true;
        CAPTURE(i);
        CHECK(sparse == (i >= 3 && i < layers.size() - 4));
    }
}

TEST_CASE("Equal and mixed nozzle diameters print their own layer heights", "[ExtruderLayerHeight]")
{
    const double scale = GENERATE(1., 1.5);
    auto config = layer_config();
    if (scale == 1.5)
        config.set_deserialize_strict({{"extruder_layer_height", "0.15,0.3"}, {"initial_layer_print_height", "0.15"}});
    const bool mixed_nozzles = GENERATE(false, true);
    if (mixed_nozzles) {
        // Exercise the reported 0.2 mm nozzle / 0.15 mm layer combination without
        // changing the shipped printer profile's 0.14 mm maximum.
        config.set_deserialize_strict({{"nozzle_diameter", "0.2,0.6"}, {"max_layer_height", "0.15,0.42"}});
        for (const char *key : {"line_width", "outer_wall_line_width", "inner_wall_line_width",
                               "sparse_infill_line_width", "internal_solid_infill_line_width",
                               "top_surface_line_width", "initial_layer_line_width"})
            config.set_deserialize_strict(key, "100%");
    }
    CAPTURE(scale, mixed_nozzles);
    config.set_deserialize_strict("wall_generator", GENERATE("classic", "arachne"));
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 1.1 * scale), make_cube(8., 8., 1.1 * scale)}, print, model, config, &overrides);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 2);
    for (size_t object_id = 0; object_id < 2; ++object_id) {
        const double expected = (object_id == 0 ? 0.1 : 0.2) * scale;
        size_t extruding_layers = 0;
        for (const Layer *layer : print.objects()[object_id]->layers()) {
            std::vector<double> wall_heights;
            std::vector<double> fill_heights;
            for (const LayerRegion *region : layer->regions()) {
                collect_heights(region->perimeters, wall_heights);
                collect_heights(region->fills, fill_heights);
            }
            CAPTURE(object_id, layer->id(), layer->print_z, wall_heights, fill_heights);
            for (const LayerRegion *region : layer->regions()) {
                INFO("wall=" << region->region().extruder(frExternalPerimeter) << " sparse=" << region->region().extruder(frInfill) << " solid=" << region->region().extruder(frSolidInfill));
            }
            if (wall_heights.empty()) {
                REQUIRE(fill_heights.empty());
                continue;
            }
            ++extruding_layers;
            for (double height : wall_heights)
                REQUIRE_THAT(height, WithinAbs(layer->id() == 0 ? 0.1 * scale : expected, 1e-5));
            for (double height : fill_heights)
                REQUIRE_THAT(height, WithinAbs(layer->id() == 0 ? 0.1 * scale : expected, 1e-5));
        }
        REQUIRE(extruding_layers == (object_id == 0 ? 11 : 6));
    }
}

TEST_CASE("Explicit and automatic nozzle heights share the same layer grid", "[ExtruderLayerHeight]")
{
    PrintConfig config;
    config.nozzle_diameter.values = {0.4, 0.2, 0.6, 0.1};
    config.extruder_layer_height.values = {0., 0.15, 0., 0.04};
    const std::vector<unsigned> used = {1, 2};
    const double reference = mixed_layer_reference_nozzle(config, used);
    PrintRegionConfig region;
    REQUIRE_THAT(reference, WithinAbs(0.2, 1e-6));
    REQUIRE_THAT(region_layer_height_for_filament(config, region, 2, 0.2, reference), WithinAbs(0.15, 1e-6));
    REQUIRE_THAT(region_layer_height_for_filament(config, region, 3, 0.2, reference), WithinAbs(0.3, 1e-6));
    REQUIRE_THAT(extruder_layer_height_grid(config, 0.2, used), WithinAbs(0.15, 1e-6));

    config.extruder_layer_height.values = {0., 0., 0., 0.04};
    REQUIRE(has_extruder_layer_heights(config, used));
    REQUIRE_FALSE(has_extruder_layer_heights(config, {2}));
    REQUIRE_THAT(extruder_layer_height_grid(config, 0.2, used), WithinAbs(0.1, 1e-6));

    config.extruder_layer_height.values = {0.};
    config.filament_map_mode.value = fmmManual;
    config.filament_map.values = {3, 2};
    REQUIRE_THAT(mixed_layer_reference_nozzle(config, {0, 1}), WithinAbs(0.2, 1e-6));
    REQUIRE_THAT(extruder_layer_height_for_filament(config, 1, 0.2, 0.2), WithinAbs(0.3, 1e-6));

    config.handle_hotend_as_extruder.value = true;
    config.nozzle_diameter.values = {0.4};
    config.filament_map_mode.value = fmmNozzleManual;
    config.filament_nozzle_map.values = {1, 0};
    config.filament_diameter_map.values = {"0.6", "0.2"};
    config.extruder_layer_height.values = {0.15, 0.};
    const std::vector<unsigned> rack_filaments = {0, 1};
    REQUIRE_THAT(mixed_layer_reference_nozzle(config, rack_filaments), WithinAbs(0.2, 1e-6));
    REQUIRE_THAT(extruder_layer_height_for_filament(config, 1, 0.2, 0.2), WithinAbs(0.3, 1e-6));
    REQUIRE_THAT(extruder_layer_height_for_filament(config, 2, 0.2, 0.2), WithinAbs(0.15, 1e-6));
}

TEST_CASE("Only interchangeable rack slots with unequal effective heights require assignment", "[ExtruderLayerHeight]")
{
    PrintConfig config;
    PrintRegionConfig region;
    config.handle_hotend_as_extruder.value = true;
    config.nozzle_diameter.values = {0.4};
    config.filament_diameter_map.values = {"0.4"};
    config.extruder_nozzle_diameter.values = {0.4, 0.4, 0.6};
    config.extruder_nozzle_slot.values = {1, 3, 4};
    config.extruder_layer_height.values = {0., 0., 0., 0.15, 0.3};
    config.filament_map_mode.value = fmmAutoForFlush;
    bool ambiguous = false;
    auto height = [&] { return region_layer_height_for_filament(config, region, 1, 0.2, 0., &ambiguous); };
    REQUIRE(has_extruder_layer_heights(config, {0}));
    height();
    CHECK(ambiguous);
    config.extruder_layer_height.values[3] = 0.2;
    CHECK_THAT(height(), WithinAbs(0.2, 1e-6));
    CHECK_FALSE(ambiguous);
    config.extruder_layer_height.values[3] = 0.15;
    region.range_base_layer_height.value = 0.12;
    region.range_height_all_extruders.value = true;
    CHECK_THAT(height(), WithinAbs(0.12, 1e-6));
    CHECK_FALSE(ambiguous);
    region.range_height_all_extruders.value = false;
    config.filament_map_mode.value = fmmNozzleManual;
    config.filament_nozzle_map.values = {3};
    CHECK_THAT(height(), WithinAbs(0.15, 1e-6));
    CHECK_FALSE(ambiguous);
}

TEST_CASE("Moving a filament between equal diameter rack hotends refreshes its sliced layers", "[ExtruderLayerHeight][Rack]")
{
    auto config = multifilament_config(1, {
        {"handle_hotend_as_extruder", 1}, {"nozzle_diameter", "0.4"},
        {"extruder_max_nozzle_count", "2"}, {"extruder_nozzle_count", "2"},
        {"extruder_nozzle_slot", "0,1"}, {"extruder_nozzle_diameter", "0.4,0.4"},
        {"extruder_nozzle_volume_type", "Standard,Standard"},
        {"filament_map_mode", "Nozzle Manual"}, {"filament_nozzle_map", "0"},
        {"extruder_layer_height", "0.16,0.2"}, {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"}, {"enable_prime_tower", 0}
    });
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.8)}, print, model, config);
    print.set_status_silent();
    print.process();
    print.apply(model, config);
    REQUIRE(print.objects().front()->is_step_done(posSlice));
    REQUIRE(print.objects().front()->layer_count() == 11);

    config.set_deserialize_strict("filament_nozzle_map", "1");
    print.apply(model, config);
    CHECK_FALSE(print.objects().front()->is_step_done(posSlice));
    CHECK_THAT(print.objects().front()->slicing_parameters().layer_height, WithinAbs(0.2, 1e-6));
    print.process();
    CHECK(print.objects().front()->layer_count() == 9);
}

TEST_CASE("Extruder layer heights follow manual filament assignments", "[ExtruderLayerHeight]")
{
    PrintConfig config;
    config.nozzle_diameter.values = {0.4, 0.6};
    config.extruder_layer_height.values = {0.12, 0.3};
    config.filament_map_mode.value = fmmManual;
    config.filament_map.values = {2, 1, 2};
    REQUIRE_THAT(extruder_layer_height_for_filament(config, 1, 0.2), WithinAbs(0.3, 1e-6));
    REQUIRE_THAT(extruder_layer_height_for_filament(config, 2, 0.2), WithinAbs(0.12, 1e-6));
    REQUIRE_THAT(extruder_layer_height_for_filament(config, 3, 0.2), WithinAbs(0.3, 1e-6));
    REQUIRE_THAT(extruder_layer_height_grid(config, 0.2, {0, 1, 2}), WithinAbs(0.06, 1e-6));
    config.extruder_layer_height.values = {0.};
    REQUIRE_FALSE(has_extruder_layer_heights(config));
    REQUIRE_THAT(extruder_layer_height_for_filament(config, 1, 0.2), WithinAbs(0.2, 1e-6));
}

TEST_CASE("Adjoining materials retain separate layer schedules in one object", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.1)}, print, model, config);
    ModelObject *object = model.objects.front();
    object->volumes.front()->config.set_key_value("extruder", new ConfigOptionInt(1));
    TriangleMesh second = make_cube(8., 8., 1.1);
    second.translate(8., 0., 0.);
    ModelVolume *volume = object->add_volume(std::move(second));
    volume->config.set_key_value("extruder", new ConfigOptionInt(2));
    // Both colors occupy the same height range. A scalar written by the editor
    // must not flatten the two nozzle schedules just because the range exists.
    DynamicPrintConfig range;
    range.set_deserialize_strict("layer_height", "0.125");
    object->layer_config_ranges[{0., 1.1}].assign_config(std::move(range));
    print.apply(model, config);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 1);
    size_t printed[2] = {0, 0};
    for (const Layer *layer : print.objects().front()->layers()) {
        for (const LayerRegion *region : layer->regions()) {
            const unsigned int filament = region->region().extruder(frExternalPerimeter);
            REQUIRE(filament >= 1);
            REQUIRE(filament <= 2);
            std::vector<double> heights;
            collect_heights(region->perimeters, heights);
            if (heights.empty())
                continue;
            ++printed[filament - 1];
            for (double height : heights)
                REQUIRE_THAT(height, WithinAbs(layer->id() == 0 || filament == 1 ? 0.1 : 0.2, 1e-5));
        }
    }
    REQUIRE(printed[0] == 11);
    REQUIRE(printed[1] == 6);
    const std::string output = gcode(print);
    REQUIRE(output.find("T0") != std::string::npos);
    REQUIRE(output.find("T1") != std::string::npos);
}

TEST_CASE("Layer heights with a nonintegral ratio share an exact slicing grid", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    config.set_deserialize_strict("extruder_layer_height", "0.12,0.3");
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 2.5), make_cube(8., 8., 2.5)}, print, model, config, &overrides);
    print.set_status_silent();
    print.process();
    for (size_t object_id = 0; object_id < 2; ++object_id) {
        const double expected = object_id == 0 ? 0.12 : 0.3;
        double previous_z = 0.;
        size_t count = 0;
        for (const Layer *layer : print.objects()[object_id]->layers()) {
            std::vector<double> heights;
            for (const LayerRegion *region : layer->regions())
                collect_heights(region->perimeters, heights);
            if (heights.empty())
                continue;
            ++count;
            REQUIRE_THAT(layer->print_z - previous_z, WithinAbs(count == 1 ? 0.1 : expected, 1e-5));
            for (double height : heights)
                REQUIRE_THAT(height, WithinAbs(count == 1 ? 0.1 : expected, 1e-5));
            previous_z = layer->print_z;
        }
        REQUIRE(count == (object_id == 0 ? 21 : 9));
        REQUIRE_THAT(previous_z, WithinAbs(2.5, 1e-5));
    }
}

TEST_CASE("Mixed nozzle sizes retain the common first layer", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    config.set_deserialize_strict({{"nozzle_diameter", "0.2,0.8"},
        {"extruder_layer_height", "0.1,0.4"}, {"min_layer_height", "0.04,0.16"},
        {"max_layer_height", "0.14,0.56"}});
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 2.1), make_cube(8., 8., 2.1)}, print, model, config, &overrides);
    print.set_status_silent();
    print.process();
    size_t coarse_layers = 0;
    for (const Layer *layer : print.objects()[1]->layers()) {
        std::vector<double> heights;
        for (const LayerRegion *region : layer->regions())
            collect_heights(region->perimeters, heights);
        if (heights.empty())
            continue;
        ++coarse_layers;
        for (double height : heights)
            REQUIRE_THAT(height, WithinAbs(coarse_layers == 1 ? 0.1 : 0.4, 1e-5));
    }
    REQUIRE(coarse_layers == 6);
    REQUIRE(print.objects()[1]->layers().front()->has_extrusions());
}

TEST_CASE("Supports use the selected extruder's process height", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    const auto support_type = GENERATE("normal(auto)", "tree(auto)");
    CAPTURE(support_type);
    config.set_deserialize_strict({{"enable_support", "1"}, {"support_filament", "2"},
        {"support_interface_filament", "2"}, {"support_type", support_type}, {"support_style", "tree_slim"},
        {"support_top_z_distance", "0.2"}, {"support_bottom_z_distance", "0.2"},
        {"support_interface_top_layers", "2"}, {"independent_support_layer_height", "0"}});
    TriangleMesh overhang = make_cube(6., 6., 4.1);
    TriangleMesh roof = make_cube(20., 6., 1.);
    roof.translate(-7., 0., 4.);
    overhang.merge(roof);
    Print print;
    Model model;
    init_print({overhang}, print, model, config);
    print.set_status_silent();
    print.process();
    bool has_requested_height = false;
    REQUIRE_FALSE(print.objects().front()->support_layers().empty());
    for (const SupportLayer *layer : print.objects().front()->support_layers()) {
        if (!layer->has_extrusions())
            continue;
        REQUIRE(layer->height <= 0.2 + 1e-5);
        has_requested_height |= std::abs(layer->height - 0.2) < 1e-5;
    }
    REQUIRE(has_requested_height);
}

TEST_CASE("A Type 1 tower reserves the full PVA layer between fine PLA passes", "[ExtruderLayerHeight][WipeTower][Regression]")
{
    const auto fine = GENERATE("0.08", "0.12");
    CAPTURE(fine);
    auto config = layer_config();
    config.set_deserialize_strict({
        {"enable_prime_tower", "1"}, {"wipe_tower_type", "type1"}, {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"},
        {"nozzle_diameter", "0.2,0.4"}, {"nozzle_volume_type", "Standard,High Flow"},
        {"min_layer_height", "0.04,0.08"}, {"max_layer_height", "0.14,0.28"},
        {"layer_height", fine}, {"extruder_layer_height", std::string(fine) + ",0.24"},
        {"filament_type", "PLA;PVA"}, {"filament_soluble", "0,1"}, {"filament_is_support", "0,1"},
        {"filament_adhesiveness_category", "100,704"}, {"filament_prime_volume", "30,45"},
        {"enable_tower_interface_features", "1"}, {"change_filament_gcode", "T[next_filament_id]\n"}});
    for (const char *key : {"line_width", "outer_wall_line_width", "inner_wall_line_width", "sparse_infill_line_width",
                            "internal_solid_infill_line_width", "top_surface_line_width", "initial_layer_line_width"})
        config.set_deserialize_strict(key, "100%");

    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "1"}}, {{"extruder", "2"}}};
    init_print({make_cube(8., 8., 2.5), make_cube(8., 8., 2.5)}, print, model, config, &overrides);
    print.set_status_silent();
    GCodeProcessorResult processed;
    gcode(print, &processed);
    REQUIRE(print.has_wipe_tower());

    const double pla_height = std::stod(fine);
    std::map<int, BoundingBoxf> pva_layers;
    for (const auto &move : processed.moves) {
        if (move.type != EMoveType::Extrude || move.extrusion_role != erWipeTower || move.position.z() < 0.10001)
            continue;
        const bool pva = move.extruder_id == 1;
        const double height = pva ? 0.24 : pla_height;
        REQUIRE_THAT(move.height, WithinAbs(height, 1e-5));
        if (pva)
            pva_layers[int(std::lround(move.position.z() * 1000.))].merge(Vec2d(move.position.x(), move.position.y()));
    }
    // A ram can follow a purge before the next full PVA layer. Their
    // footprints must be disjoint until the previous strip is clear.
    constexpr int pva_height_um = 240;
    REQUIRE(pva_layers.size() >= 3);
    bool consecutive = false;
    for (auto current = pva_layers.begin(); current != pva_layers.end(); ++current) {
        for (auto previous = pva_layers.upper_bound(current->first - pva_height_um); previous != current; ++previous) {
            consecutive = true;
            CHECK_FALSE(current->second.overlap(previous->second));
        }
    }
    CHECK(consecutive);
}

TEST_CASE("Independent tower placement reserves the tool bands without purging on empty grid steps", "[ExtruderLayerHeight][WipeTower][Regression]")
{
    const bool cyclic = GENERATE(false, true);
    const int shell = GENERATE(0, 3);
    CAPTURE(cyclic, shell);
    auto config = layer_config(3);
    config.set_deserialize_strict({
        {"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"}, {"wipe_tower_wall_type", "rectangle"},
        {"prime_tower_width", "30"}, {"prime_volume", "40"}, {"wipe_tower_extra_spacing", "150%"},
        {"wipe_tower_extra_flow", "100%"}, {"single_extruder_multi_material", "0"}, {"filament_multitool_ramming", "0,0,0"},
        {"nozzle_diameter", "0.4,0.4,0.4"}, {"filament_map", "1,2,3"}, {"initial_layer_print_height", "0.2"},
        {"extruder_layer_height", "0.15,0.20,0.30"}, {"toolchange_ordering", cyclic ? "cyclic" : "default"},
        {"toolchange_cyclic_order", "1,2,3"}, {"toolchange_cyclic_first_layer", "1"},
        {"wipe_tower_filament", shell}, {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"}
    });
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "1"}}, {{"extruder", "2"}}, {{"extruder", "3"}}};
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.4), make_cube(8., 8., 1.4), make_cube(8., 8., 1.4)}, print, model, config, &overrides);
    print.set_status_silent();
    const double placement = estimate_wipe_tower_footprint(config, WipeTowerType::Type2, {0, 1, 2}, 0.2, 1.4).depth;
    const float estimate = print.wipe_tower_data(3).depth;
    CHECK_THAT(placement, WithinAbs(estimate, 1e-4));
    print.process();
    const auto &tower = print.wipe_tower_data();
    REQUIRE(tower.depth > 0.f);
    CHECK(estimate + 1e-4 >= tower.depth);
    if (cyclic && shell == 3) {
        // The first shell band sees the 0.15 and 0.20 mm grids at these three Zs.
        // The empty 0.45 mm grid step must not add a fourth change.
        std::set<int> returns;
        for (const auto &layer : tower.tool_changes)
            for (const auto &change : layer)
                for (const auto &part : change.segments)
                    if (part.new_tool == 2 && std::abs(part.print_z - 0.5) < 1e-5)
                        returns.insert(int(std::lround(change.print_z * 1000.)));
        CHECK(returns == std::set<int>{350, 400, 500});
        CHECK_THAT(estimate, WithinAbs(tower.depth, 1e-4));
    }
}

TEST_CASE("A cyclic Type 2 tower reserves the outgoing ram in each nozzle's own height band", "[ExtruderLayerHeight][WipeTower][Regression]")
{
    // The first filament owns the shell on nozzle 2. Each return to it can add another
    // purge and ram in a single thick band, independently of nozzle 1's finer rows.
    const bool automatic = GENERATE(false, true);
    const bool expanded = GENERATE(false, true);
    CAPTURE(automatic, expanded);
    auto config = layer_config();
    config.set_deserialize_strict({
        {"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"}, {"wipe_tower_wall_type", "rectangle"},
        {"prime_tower_width", "30"}, {"prime_volume", "40"}, {"wipe_tower_extra_spacing", "150%"},
        {"single_extruder_multi_material", "0"}, {"filament_multitool_ramming", expanded ? "1,1,1" : "1,1"},
        // The extra high-flow row belongs to filament 1. Neither standard nozzle uses it.
        {"extruder_type", "Direct Drive,Direct Drive"}, {"nozzle_volume_type", "Standard,Standard"},
        {"filament_self_index", expanded ? "1,1,2" : "1,2"},
        {"filament_extruder_variant", expanded ? "Direct Drive Standard;Direct Drive High Flow;Direct Drive Standard"
                                               : "Direct Drive Standard;Direct Drive Standard"},
        {"filament_multitool_ramming_volume", expanded ? "8,12,24" : "8,24"},
        {"filament_multitool_ramming_flow", expanded ? "10,10,10" : "10,10"},
        {"nozzle_diameter", "0.4,0.6"}, {"filament_map", "2,1"}, {"initial_layer_print_height", "0.2"},
        {"extruder_layer_height", automatic ? "0.15,0" : "0.15,0.25"},
        {"toolchange_ordering", "cyclic"}, {"toolchange_cyclic_order", "2,1"}, {"toolchange_cyclic_first_layer", "1"},
        {"wipe_tower_filament", "1"}, {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"}
    });
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "1"}}, {{"extruder", "2"}}};
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.7), make_cube(8., 8., 1.7)}, print, model, config, &overrides);
    print.set_status_silent();
    const double placement = estimate_wipe_tower_footprint(config, WipeTowerType::Type2, {0, 1}, 0.2, 1.7).depth;
    REQUIRE(print.config().filament_multitool_ramming_volume.values == std::vector<double>{8., 24.});
    const float estimate = print.wipe_tower_data(2).depth;
    CHECK_THAT(placement, WithinAbs(estimate, 1e-4));
    print.process();
    const auto &tower = print.wipe_tower_data();
    REQUIRE(tower.depth > 0.f);
    CHECK_THAT(estimate, WithinAbs(tower.depth, 1e-4));
}

TEST_CASE("A stepped tower waits for the interface boost on the incoming heater with tower waiting off",
          "[ExtruderLayerHeight][WipeTower][Regression]")
{
    const bool early_cooldown = GENERATE(false, true);
    const bool template_wait = GENERATE(false, true);
    CAPTURE(early_cooldown, template_wait);
    auto config = layer_config(3);
    config.set_deserialize_strict({
        {"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"}, {"prime_tower_width", "30"},
        {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"}, {"single_extruder_multi_material", "0"},
        {"filament_map", "1,2,3"}, {"extruder_layer_height", "0.1,0.2,0.2"},
        {"wait_for_temp_on_wipe_tower", "0"}, {"enable_tower_interface_features", "1"},
        {"enable_tower_interface_cooldown_during_tower", early_cooldown ? "1" : "0"},
        {"filament_tower_interface_print_temp", "0,0,240"}, {"nozzle_temperature", "215,215,215"},
        {"nozzle_temperature_initial_layer", "215,215,215"},
        {"change_filament_gcode", template_wait ? "T[next_extruder]\nM109 S[new_filament_temp] T[next_extruder]\n" : "T[next_extruder]\n"},
        {"gcode_comments", "1"}
    });
    const std::string output = slice_with_object_overrides(
        {make_cube(8., 8., 1.3), make_cube(8., 8., 1.3)}, config, {{{"extruder", 1}}, {{"extruder", 3}}});
    REQUIRE(output.find("Clear stepped tower surface") != std::string::npos);
    const size_t boost = output.find("M109 S240 T2");
    REQUIRE(boost != std::string::npos);
    const size_t end = output.find("; CP TOOLCHANGE END", boost);
    REQUIRE(end != std::string::npos);
    CHECK(output.find("M104 S215 T2", boost) < end);
    CHECK(output.find("M109 S240 T2", boost + 1) > end);
}

TEST_CASE("One prime tower uses per-tool heights on a fine object grid", "[ExtruderLayerHeight][WipeTower]")
{
    const bool mixed_nozzles = GENERATE(false, true);
    const int shell_filament = GENERATE(1, 2);
    const bool ramming = GENERATE(false, true);
    const auto wall = GENERATE("rectangle", "rib", "cone");
    CAPTURE(mixed_nozzles, ramming, wall, shell_filament);
    auto config = layer_config();
    config.set_deserialize_strict({{"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"},
        {"single_extruder_multi_material", "0"}, {"prime_tower_width", "30"},
        {"nozzle_diameter", mixed_nozzles ? "0.2,0.6" : "0.4,0.4"},
        {"extruder_layer_height", "0.05,0.3"}, {"max_layer_height", "0.14,0.42"},
        {"filament_multitool_ramming", ramming ? "1,1" : "0,0"},
        {"wipe_tower_filament", shell_filament}, {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"},
        {"wipe_tower_wall_type", wall}, {"wipe_tower_extra_rib_length", "8"}, {"wipe_tower_cone_angle", "30"}, {"wipe_tower_rotation_angle", "30"},
        {"change_filament_gcode", "T[next_extruder]\n"}, {"gcode_comments", "1"}});
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 1.25), make_cube(8., 8., 1.25)}, print, model, config, &overrides);
    print.set_status_silent();
    GCodeProcessorResult processed;
    const std::string output = gcode(print, &processed);
    REQUIRE(output.find("T0") != std::string::npos);
    REQUIRE(output.find("T1") != std::string::npos);
    REQUIRE(output.find("Clear stepped tower surface") != std::string::npos);
    REQUIRE(print.has_wipe_tower());
    size_t brim_count = 0;
    for (size_t pos = 0; (pos = output.find("; WIPE_TOWER_BRIM_START", pos)) != std::string::npos; ++pos)
        ++brim_count;
    REQUIRE(brim_count == 1);
    unsigned int active_tool = 0;
    bool outer_wall = false;
    size_t wall_moves = 0;
    std::map<int, BoundingBoxf> wall_bounds;
    GCodeReader wall_reader;
    wall_reader.parse_buffer(output, [&](GCodeReader &reader, const GCodeReader::GCodeLine &line) {
        const std::string command(line.cmd());
        if (command.size() > 1 && command.front() == 'T')
            active_tool = static_cast<unsigned int>(std::stoul(command.substr(1)));
        if (line.comment().find("SHARED_TOWER_WALL_START") != std::string_view::npos) outer_wall = true;
        if (line.comment().find("SHARED_TOWER_WALL_END") != std::string_view::npos) outer_wall = false;
        if (!outer_wall || !line.extruding(reader)) return;
        CHECK(active_tool == unsigned(shell_filament - 1)); // The explicitly selected tower filament owns the entire shell.
        ++wall_moves;
        wall_bounds[int(std::lround(line.new_Z(reader) * 1000.))].merge(Vec2d(line.new_X(reader), line.new_Y(reader)));
    });
    REQUIRE(wall_moves > 0);
    CHECK_THAT(wall_bounds.rbegin()->first / 1000., WithinAbs(print.wipe_tower_data().height, 1e-4));
    if (std::string(wall) == "rib") {
        REQUIRE(wall_bounds.size() > 1);
        CHECK(wall_bounds.rbegin()->second.size().norm() < wall_bounds.begin()->second.size().norm());
    }
    std::set<int> coarse_tops;
    size_t coarse_visits = 0;
    for (const auto &layer : print.wipe_tower_data().tool_changes)
        for (const auto &visit : layer) {
            if (visit.combined_away)
                continue;
            REQUIRE_FALSE(visit.segments.empty());
            for (const auto &part : visit.segments) {
                REQUIRE(part.independent_column);
                // All tools share the same body width. Their adjacent purge
                // regions have no separate surrounding brim or rib structure.
                REQUIRE_THAT(part.column_offset.x(), WithinAbs(0., 1e-6));
                const double requested = part.new_tool == 0 ? 0.05 : 0.3;
                REQUIRE_THAT(part.layer_height, WithinAbs(part.print_z < 0.10001 ? 0.1 : requested, 1e-5));
                if (part.new_tool == 1 && part.print_z > 0.10001) {
                    ++coarse_visits;
                    coarse_tops.insert(int(std::lround(part.print_z * 1000000)));
                }
            }
        }
    REQUIRE(coarse_tops.size() >= 3);
    // Fine-grid revisits must share the reserved purge space in a thick layer,
    // rather than depositing another thick layer on the same footprint.
    REQUIRE(coarse_visits >= coarse_tops.size());
    if (shell_filament == 2)
        CHECK(coarse_visits > coarse_tops.size());
    size_t coarse_moves = 0;
    for (const auto &move : processed.moves)
        if (move.type == EMoveType::Extrude && move.extrusion_role == erWipeTower && move.position.z() > 0.10001) {
            const double requested = move.extruder_id == 0 ? 0.05 : 0.3;
            CHECK_THAT(move.height, WithinAbs(requested, 1e-5));
            const double band = (move.position.z() - 0.1) / requested;
            CHECK_THAT(band, WithinAbs(std::round(band), 1e-4));
            coarse_moves += move.extruder_id == 1;
        }
    REQUIRE(coarse_moves > 0);
}

TEST_CASE("Tower columns stay supported before and between model uses", "[ExtruderLayerHeight][WipeTower]")
{
    auto config = layer_config();
    config.set_deserialize_strict({{"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"},
        {"single_extruder_multi_material", "0"}, {"wipe_tower_filament", "1"},
        {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"}});

    Print print;
    Model model;
    init_print({make_cube(8., 8., 2.1)}, print, model, config);
    auto *object = model.objects.front();
    object->volumes.front()->config.set_key_value("extruder", new ConfigOptionInt(1));
    const bool used_at_base = GENERATE(false, true);
    if (used_at_base) {
        TriangleMesh foot = make_cube(4., 4., 0.5);
        foot.translate(10., 0., 0.);
        object->add_volume(std::move(foot))->config.set_key_value("extruder", new ConfigOptionInt(2));
    }
    TriangleMesh chimney = make_cube(4., 4., 1.);
    chimney.translate(0., 0., 2.1);
    object->add_volume(std::move(chimney))->config.set_key_value("extruder", new ConfigOptionInt(2));
    print.apply(model, config);
    print.set_status_silent();
    print.process();

    std::set<int> foundation_bands;
    for (const auto &layer : print.wipe_tower_data().tool_changes)
        for (const auto &visit : layer)
            for (const auto &part : visit.segments)
                if (part.new_tool == 1 && part.print_z < 2.1 - EPSILON && !part.extrusions.empty()) {
                    CHECK(visit.print_z <= part.print_z + EPSILON);
                    foundation_bands.insert(int(std::lround(part.print_z * 1000)));
                }
    for (int z = 100; z < 2100; z += 200)
        CHECK(foundation_bands.count(z) == 1);
}

TEST_CASE("Mixed-height tower visits switch tools before returning to the model", "[ExtruderLayerHeight][WipeTower]")
{
    const auto wall = GENERATE("rectangle", "rib", "cone");
    const int rotation = GENERATE(0, 30);
    CAPTURE(wall, rotation);
    auto config = layer_config();
    config.set_deserialize_strict({{"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"},
        {"single_extruder_multi_material", "0"}, {"prime_tower_width", "30"},
        {"nozzle_diameter", "0.2,0.6"}, {"extruder_layer_height", "0.15,0.3"},
        {"max_layer_height", "0.2,0.42"}, {"filament_multitool_ramming", "1,1"},
        {"filament_multitool_ramming_volume", "5,5"}, {"wipe_tower_x", "100"}, {"wipe_tower_y", "100"},
        {"wipe_tower_wall_type", wall}, {"wipe_tower_rotation_angle", rotation},
        {"change_filament_gcode", "T[next_extruder]\n"}, {"gcode_comments", "1"}});
    Print print;
    Model model;
    auto second = make_cube(8., 8., 1.3);
    second.translate(20., 0., 0.);
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 1.3), second}, print, model, config, &overrides, false);
    print.set_status_silent();
    const std::string output = gcode(print);
    bool tower_extruded = false;
    bool returned_to_model = false;
    bool landed_without_printing = false;
    size_t switches_after_tower = 0;
    GCodeReader reader;
    reader.apply_config(config);
    reader.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const auto command = line.cmd();
        if (tower_extruded && line.has_z() && line.new_Z(self) < self.z() &&
            line.new_X(self) < 40. && line.new_Y(self) < 40.)
            landed_without_printing = true;
        if (landed_without_printing && line.travel() && line.dist_XY(self) > 0.)
            CHECK_FALSE(landed_without_printing);
        if (command.size() > 1 && command.front() == 'T' && tower_extruded) {
            ++switches_after_tower;
            CHECK_FALSE(returned_to_model);
            tower_extruded = false;
            returned_to_model = false;
            landed_without_printing = false;
        }
        if (line.extruding(self) && line.dist_XY(self) > 0.) {
            tower_extruded = line.new_X(self) >= 40. || line.new_Y(self) >= 40.;
            returned_to_model = false;
            landed_without_printing = false;
        } else if (tower_extruded && line.travel() && line.dist_XY(self) > 0. &&
                   line.new_X(self) < 40. && line.new_Y(self) < 40.) {
            returned_to_model = true;
        }
    });
    REQUIRE(switches_after_tower > 2);
}

TEST_CASE("A shared three-tool tower fits in the bed corner", "[ExtruderLayerHeight][WipeTower]")
{
    auto config = layer_config(3);
    config.set_deserialize_strict({
        {"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"}, {"single_extruder_multi_material", "0"},
        {"nozzle_diameter", "0.2,0.2,0.6"}, {"extruder_layer_height", "0.05,0.1,0.3"},
        {"max_layer_height", "0.14,0.14,0.42"}, {"prime_tower_width", "30"},
        {"filament_multitool_ramming", "1,1,1"}, {"filament_multitool_ramming_volume", "5,5,5"},
        {"wipe_tower_wall_type", "rib"}, {"wipe_tower_x", "185"}, {"wipe_tower_y", "181"},
        {"printable_area", "0x0,270x0,270x270,0x270"}});
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}, {{"extruder", "3"}}
    };
    init_print({make_cube(8., 8., 1.3), make_cube(8., 8., 1.3), make_cube(8., 8., 1.3)}, print, model, config, &overrides);
    print.set_status_silent();
    REQUIRE_NOTHROW(print.process());
    REQUIRE(print.has_wipe_tower());
    std::set<unsigned int> tools;
    for (const auto &layer : print.wipe_tower_data().tool_changes)
        for (const auto &visit : layer)
            for (const auto &part : visit.segments)
                tools.insert(part.new_tool);
    REQUIRE(tools.size() == 3);
}

TEST_CASE("Unused configured tool heights do not activate regional tower scheduling", "[ExtruderLayerHeight][WipeTower]")
{
    auto config = layer_config(3);
    config.set_deserialize_strict({{"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"},
        {"single_extruder_multi_material", "0"}, {"prime_tower_width", "30"},
        {"nozzle_diameter", "0.4,0.4,0.8"}, {"extruder_layer_height", "0,0,0.3"},
        {"max_layer_height", "0.3,0.3,0.6"}, {"filament_map", "1,2,3"},
        {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"},
        {"change_filament_gcode", "T[next_extruder]\n"}});
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 1.1), make_cube(8., 8., 1.1)}, print, model, config, &overrides);
    print.set_status_silent();
    REQUIRE_FALSE(gcode(print).empty());
    for (const auto &layer : print.wipe_tower_data().tool_changes)
        for (const auto &change : layer)
            REQUIRE(change.segments.empty());
}

TEST_CASE("Type 2 keeps one outer wall with ordinary or per-tool heights", "[ExtruderLayerHeight][WipeTower]")
{
    const auto heights = GENERATE("0,0", "0.15,0.15", "0.15,0.3");
    CAPTURE(heights);
    auto config = layer_config();
    config.set_deserialize_strict({{"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"},
        {"single_extruder_multi_material", "0"}, {"prime_tower_width", "30"},
        {"extruder_layer_height", heights}, {"initial_layer_print_height", "0.15"},
        {"filament_multitool_ramming", "0,0"}, {"wipe_tower_wall_type", "rectangle"},
        {"prime_tower_skip_points", "0"},
        {"wipe_tower_x", "60"}, {"wipe_tower_y", "60"}, {"wipe_tower_no_sparse_layers", "0"},
        {"gcode_comments", "1"}});
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 1.35), make_cube(8., 8., 1.35)}, print, model, config, &overrides);
    print.set_status_silent();
    REQUIRE_FALSE(gcode(print).empty());
    const auto &tower = print.wipe_tower_data();
    if (std::string(heights) != "0.15,0.3") {
        for (const auto &layer : tower.tool_changes)
            for (const auto &visit : layer)
                REQUIRE(visit.segments.empty());
        return;
    }
    double wall_length = 0.;
    size_t first_layer_parts = 0;
    double region_boundary = 0.;
    for (const auto &layer : tower.tool_changes)
        for (const auto &visit : layer)
            for (const auto &part : visit.segments)
                if (part.new_tool == 1)
                    region_boundary = part.column_offset.y();
    REQUIRE(region_boundary > 0.);
    for (const auto &layer : tower.tool_changes)
        for (const auto &visit : layer)
            for (const auto &part : visit.segments) {
                const bool first_layer = part.print_z <= 0.15001;
                if (first_layer)
                    ++first_layer_parts;
                bool wall = false;
                GCodeReader reader;
                reader.parse_buffer(part.gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
                    if (line.raw().find("SHARED_TOWER_WALL_START") != std::string::npos)
                        wall = true;
                    else if (line.raw().find("SHARED_TOWER_WALL_END") != std::string::npos)
                        wall = false;
                    else if (wall && line.has_e() && line.e() > 0.f && (line.has_x() || line.has_y())) {
                        const double x = 0.5 * (self.x() + line.new_X(self));
                        const double y = 0.5 * (self.y() + line.new_Y(self)) + part.column_offset.y();
                        // Only the combined outline is a wall: no enclosing
                        // rectangles at the internal purge-region boundaries.
                        const double edge_distance = std::min({std::abs(x), std::abs(x - tower.width),
                            std::abs(y), std::abs(y - tower.depth)});
                        CHECK(edge_distance < 0.002);
                        if (first_layer)
                            wall_length += std::hypot(line.dist_X(self), line.dist_Y(self));
                        else {
                            // A fine nozzle must not descend into the end cap of
                            // the neighboring coarse wall at the shared seam.
                            const double radius = 0.5 * config.opt_float("nozzle_diameter", part.new_tool);
                            const double start_y = self.y() + part.column_offset.y();
                            const double end_y = line.new_Y(self) + part.column_offset.y();
                            if (part.new_tool == 0)
                                CHECK(std::max(start_y, end_y) <= region_boundary - radius + 0.002);
                            else
                                CHECK(std::min(start_y, end_y) >= region_boundary + radius - 0.002);
                        }
                    }
                });
            }
    REQUIRE(first_layer_parts >= 2);
    CHECK_THAT(wall_length, WithinAbs(2. * (tower.width + tower.depth), 0.02));
}

TEST_CASE("Height ranges select the mapped tool and can override its deposited height", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    config.set_deserialize_strict({{"extruder_layer_height", "0,0.2"}, {"filament_map", "2,1"}, {"layer_change_gcode", "G92 E0"}});
    Print print;
    Model model;
    init_print({make_cube(8., 8., 2.5)}, print, model, config);
    const bool all_tools = GENERATE(false, true);
    const bool per_tool = GENERATE(false, true);
    for (int index = 0; index < 2; ++index) {
        DynamicPrintConfig settings;
        settings.set_deserialize_strict({{"extruder", index == 0 ? "1" : "2"}, {"layer_height", "0.15"}});
        if (all_tools)
            settings.set_deserialize_strict("range_height_all_extruders", "1");
        if (per_tool)
            settings.set_deserialize_strict("range_extruder_layer_height", "nil,0.3");
        model.objects.front()->layer_config_ranges[{0.1 + index * 1.2, 0.1 + (index + 1) * 1.2}].assign_config(std::move(settings));
    }
    print.apply(model, config);
    const auto error = print.validate();
    INFO(error.string);
    REQUIRE(error.string.empty());
    print.set_status_silent();
    print.process();
    size_t deposited[2] = {};
    for (const Layer *layer : print.objects().front()->layers()) {
        if (layer->id() == 0)
            continue;
        const int index = layer->slice_z < 1.3 ? 0 : 1;
        for (const LayerRegion *region : layer->regions()) {
            std::vector<double> heights;
            collect_heights(region->perimeters, heights);
            if (heights.empty())
                continue;
            REQUIRE(region->region().extruder(frExternalPerimeter) == unsigned(index + 1));
            const double expected = index == 1 ? 0.15 : per_tool ? 0.3 : all_tools ? 0.15 : 0.2;
            for (double height : heights)
                REQUIRE_THAT(height, WithinAbs(expected, 1e-5));
            ++deposited[index];
        }
    }
    REQUIRE(deposited[0] > 0);
    REQUIRE(deposited[1] > 0);
}

TEST_CASE("Unsupported layer schedules are rejected before slicing", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    config.set_deserialize_strict("extruder_layer_height", "0.101,0.2");
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 1.), make_cube(8., 8., 1.)}, print, model, config, &overrides);
    const auto error = print.validate();
    REQUIRE(error.opt_key == "extruder_layer_height");
    REQUIRE(error.string.find("0.01") != std::string::npos);
}


TEST_CASE("Unused nozzle heights do not constrain a single used tool", "[ExtruderLayerHeight]")
{
    const bool explicit_height = GENERATE(false, true);
    const int filament = GENERATE(1, 2);
    auto config = layer_config(4);
    config.set_deserialize_strict({{"nozzle_diameter", "0.2,0.4,0.6,0.8"}, {"filament_map", "2,2,3,4"},
        {"min_layer_height", "0.05,0.07,0.1,0.15"}, {"max_layer_height", "0.15,0.3,0.45,0.6"},
        {"extruder_layer_height", explicit_height ? "0.101,0.2,0.233,0.377" : "0.101,0,0.233,0.377"}});
    config.set_deserialize_strict("layer_change_gcode", "G92 E0");
    REQUIRE(config.option<ConfigOptionStrings>("filament_type")->size() == 4);
    REQUIRE(config.option<ConfigOptionFloats>("flush_volumes_matrix")->size() == 4 * 4 * 4);
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", std::to_string(filament)}}};
    init_print({make_cube(8., 8., 1.1)}, print, model, config, &overrides);
    const auto error = print.validate();
    CAPTURE(explicit_height, filament, error.opt_key);
    INFO(error.string);
    REQUIRE(error.string.empty());
    REQUIRE_THAT(print.objects().front()->slicing_parameters().layer_height, WithinAbs(0.2, 1e-6));
    REQUIRE(has_extruder_layer_heights(*print.objects().front()) == explicit_height);
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().front()->layer_count() == 6);
}

TEST_CASE("Changes in used tools invalidate the shared slicing grid", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    config.set_deserialize_strict("gcode_comments", "1");
    config.set_deserialize_strict("extruder_layer_height", GENERATE("0.1,0.2", "0.1,0"));
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{"extruder", "1"}}, {{"extruder", "2"}}
    };
    init_print({make_cube(8., 8., 1.1), make_cube(8., 8., 1.1)}, print, model, config, &overrides);
    print.set_status_silent();
    // Warm the slicing parameters with an identical apply before editing the other object.
    print.apply(model, config);
    print.process();
    REQUIRE_THAT(print.objects()[1]->slicing_parameters().layer_height, WithinAbs(0.1, 1e-6));
    model.objects[0]->config.set_key_value("extruder", new ConfigOptionInt(2));
    print.apply(model, config);
    REQUIRE_THAT(print.objects()[1]->slicing_parameters().layer_height, WithinAbs(0.2, 1e-6));
    print.process();
    REQUIRE(print.objects()[1]->layer_count() == 6);

    Print fresh;
    fresh.set_status_silent();
    fresh.apply(model, config);
    fresh.process();
    const auto &layers = print.objects()[1]->layers();
    const auto &expected = fresh.objects()[1]->layers();
    REQUIRE(layers.size() == expected.size());
    for (size_t i = 0; i < layers.size(); ++i)
        CHECK_THAT(layers[i]->print_z, WithinAbs(expected[i]->print_z, 1e-6));
}

TEST_CASE("Automatic supports follow changes to a part's filament", "[ExtruderLayerHeight][SupportMaterial]")
{
    const bool fixed_interface = GENERATE(false, true);
    const bool second_height = GENERATE(false, true);
    auto config = layer_config();
    config.set_deserialize_strict({{"gcode_comments", "1"}, {"enable_support", "1"}, {"support_filament", "0"},
        {"support_interface_filament", fixed_interface ? "1" : "0"},
        {"extruder_layer_height", second_height ? "0.1,0.2" : "0.1,0"}});
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.1)}, print, model, config);
    print.process();
    print.apply(model, config);
    REQUIRE(print.objects().front()->is_step_done(posSupportMaterial));
    REQUIRE(print.objects().front()->config().support_filament.value == 1);

    model.objects.front()->volumes.front()->config.set_key_value("extruder", new ConfigOptionInt(2));
    print.apply(model, config);
    const auto &object = *print.objects().front();
    // Once the only tool with a height override is gone, restore Auto.
    const int automatic = fixed_interface || second_height ? 2 : 0;
    CHECK(object.config().support_filament.value == automatic);
    CHECK(object.config().support_interface_filament.value == (fixed_interface ? 1 : automatic));
    CHECK_THAT(object.slicing_parameters().layer_height, WithinAbs(fixed_interface ? 0.1 : 0.2, 1e-6));
}

TEST_CASE("Line widths follow the deposited height and nozzle of each role", "[ExtruderLayerHeight]")
{
    const std::string key = GENERATE("outer_wall_line_width", "inner_wall_line_width", "line_width", "bridge_line_width",
                                     "support_line_width", "internal_solid_infill_line_width", "top_surface_line_width",
                                     "sparse_infill_line_width", "skin_infill_line_width", "skeleton_infill_line_width");
    CAPTURE(key);
    auto config = layer_config();
    // The object and interface print 0.3 mm layers. Only the support body prints at 0.1 mm.
    config.set_deserialize_strict({{"nozzle_diameter", "0.25,0.6"}, {"filament_map", "2,1"},
        {"extruder_layer_height", "0.1,0.3"}, {"sparse_infill_pattern", "lockedzag"},
        {"enable_support", "1"}, {"support_type", "normal(auto)"}, {"support_filament", "2"},
        {"support_interface_filament", "1"}, {"layer_change_gcode", "G92 E0"}});
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.)}, print, model, config);
    REQUIRE_THAT(print.objects().front()->slicing_parameters().layer_height, WithinAbs(0.1, 1e-6));
    config.set_deserialize_strict(key, "0.25");
    print.apply(model, config);
    CHECK(print.validate().opt_key == key);
    config.set_deserialize_strict(key, "100%");
    print.apply(model, config);
    CHECK(print.validate().string.empty());
    if (key == "sparse_infill_line_width") {
        config.set_deserialize_strict({{"sparse_infill_filament_id", "2"}, {"sparse_infill_line_width", "0.18"}});
        print.apply(model, config);
        CHECK(print.validate().string.empty());
    }
}

TEST_CASE("A height range can make an otherwise valid wall width too thin", "[ExtruderLayerHeight]")
{
    auto config = layer_config();
    config.set_deserialize_strict({{"outer_wall_line_width", "0.25"}, {"layer_change_gcode", "G92 E0"}});
    Print print;
    Model model;
    init_print({make_cube(8., 8., 1.)}, print, model, config);
    REQUIRE(print.validate().string.empty());
    DynamicPrintConfig range;
    range.set_deserialize_strict({{"layer_height", "0.1"}, {"range_extruder_layer_height", "0.3,nil"}});
    model.objects.front()->layer_config_ranges[{0.1, 0.7}].assign_config(std::move(range));
    print.apply(model, config);
    CHECK(print.validate().opt_key == "outer_wall_line_width");
}

namespace {
void check_support_heights(const char *style, bool zero_gap, bool coarse_interface, bool mapped,
                           double fine_height, int interface_count, bool staggered)
{
    CAPTURE(style, zero_gap, coarse_interface, mapped, fine_height, interface_count, staggered);
    const bool normal = std::string(style) == "normal" || std::string(style) == "snug";
    auto config = layer_config(3);
    config.set_deserialize_strict({
        {"nozzle_diameter", coarse_interface ? "0.2,0.6,0.2" : "0.6,0.2,0.2"},
        {"extruder_layer_height", coarse_interface ? "0.1,0.3,0.1" : "0.3,0.1,0.1"},
        {"min_layer_height", "0.04,0.04,0.04"}, {"max_layer_height", "0.42,0.42,0.16"},
        {"filament_map", "1,2,3"}, {"enable_support", "1"}, {"support_filament", "1"},
        {"support_interface_filament", "2"}, {"support_type", normal ? "normal(auto)" : "tree(auto)"},
        {"support_style", std::string(style) == "normal" ? "grid" : style},
        {"support_top_z_distance", zero_gap ? "0" : "0.2"}, {"support_bottom_z_distance", "0.2"},
        // Measure the top interface depth independently of tree branches landing on the model.
        {"support_interface_bottom_layers", "0"},
        {"independent_support_layer_height", "0"}, {"thick_bridges", "0"},
        {"layer_change_gcode", "G92 E0\n"}});
    config.set_deserialize_strict("support_interface_top_layers", std::to_string(interface_count));
    // Make Organic tips wide enough to carry an interface from the 0.6 mm tool;
    // its ordinary tiny-tip fallback intentionally prints base material instead.
    if (std::string(style) == "organic" || std::string(style) == "default")
        config.set_deserialize_strict("tree_support_tip_diameter", "2");
    auto &heights = config.option<ConfigOptionFloats>("extruder_layer_height")->values;
    heights[coarse_interface ? 0 : 1] = fine_height;
    if (mapped) {
        std::swap(heights[0], heights[1]);
        auto &nozzles = config.option<ConfigOptionFloats>("nozzle_diameter")->values;
        std::swap(nozzles[0], nozzles[1]);
        config.set_deserialize_strict("filament_map", "2,1,3");
    }
    REQUIRE(config.option<ConfigOptionStrings>("filament_type")->size() == 3);
    REQUIRE(config.option<ConfigOptionFloats>("flush_volumes_matrix")->size() == 3 * 3 * 3);
    TriangleMesh overhang = make_cube(6., 6., 4.1);
    TriangleMesh roof = make_cube(20., 6., 1.);
    roof.translate(-7., 0., 4.);
    overhang.merge(roof);
    if (staggered) {
        TriangleMesh second_pillar = make_cube(6., 6., 4.2);
        second_pillar.translate(25., 0., 0.);
        TriangleMesh second_roof = make_cube(20., 6., 1.);
        second_roof.translate(18., 0., 4.1);
        overhang.merge(second_pillar);
        overhang.merge(second_roof);
    }
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "3"}}};
    Print print;
    Model model;
    init_print({overhang}, print, model, config, &overrides);
    print.set_status_silent();
    const auto error = print.validate();
    INFO(error.string);
    REQUIRE(error.string.empty());
    print.process();
    std::vector<double> base_heights, interface_heights;
    double print_z = 0.;
    double interface_bottom = std::numeric_limits<double>::max();
    double interface_top = 0.;
    std::function<void(const ExtrusionEntity &)> collect = [&](const ExtrusionEntity &entity) {
        if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection *>(&entity)) {
            for (const auto *child : collection->entities)
                collect(*child);
        } else if (const auto *path = dynamic_cast<const ExtrusionPath *>(&entity)) {
            if (path->role() == erSupportMaterial)
                base_heights.push_back(path->height);
            else if (path->role() == erSupportMaterialInterface) {
                interface_heights.push_back(path->height);
                interface_bottom = std::min(interface_bottom, print_z - path->height);
                interface_top = std::max(interface_top, print_z);
            }
        } else if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(&entity)) {
            for (const auto &path : loop->paths)
                collect(path);
        } else if (const auto *multi = dynamic_cast<const ExtrusionMultiPath *>(&entity)) {
            for (const auto &path : multi->paths)
                collect(path);
        }
    };
    for (const auto *layer : print.objects().front()->support_layers()) {
        print_z = layer->print_z;
        if (print_z > 0.1 + 1e-5)
            collect(layer->support_fills);
    }
    const auto check = [](const std::vector<double> &heights, double requested) {
        REQUIRE_FALSE(heights.empty());
        bool has_requested = false;
        for (double height : heights) {
            CHECK(height > 0.);
            CHECK(height <= requested + 1e-5);
            has_requested |= std::abs(height - requested) < 1e-5;
        }
        CAPTURE(heights, requested);
        CHECK(has_requested);
    };
    CAPTURE(base_heights.size(), interface_heights.size(), interface_bottom, interface_top);
    check(base_heights, coarse_interface ? fine_height : 0.3);
    check(interface_heights, coarse_interface ? 0.3 : fine_height);
    // Mixed-height Organic adds an adhesion layer outside the configured interface stack.
    // Other support styles count it as one of the configured layers.
    // A second ceiling introduces extra geometry boundaries. They may subdivide the
    // deposited layers, but must not shorten the requested physical interface depth.
    const bool organic = std::string_view(style) == "organic" || std::string_view(style) == "default";
    const int interface_layers = !organic && interface_count > 1 ? interface_count - 1 : interface_count;
    const double interface_depth = interface_layers * (coarse_interface ? 0.3 : fine_height);
    CHECK(interface_top - interface_bottom >= interface_depth - 1e-5);
    CHECK(interface_top - interface_bottom <= interface_depth + (staggered ? 0.1 : 0.) + 1e-5);
}

}
TEST_CASE("Staggered contact heights do not overfill a continuous support column", "[ExtruderLayerHeight][SupportMaterial][Regression]")
{
    const double coarse_height = GENERATE(0.2, 0.3);
    CAPTURE(coarse_height);
    auto config = layer_config();
    config.option<ConfigOptionFloats>("extruder_layer_height")->values[1] = coarse_height;
    config.set_deserialize_strict({
        {"layer_height", "0.1"}, {"independent_support_layer_height", "0"}, {"bridge_no_support", "0"},
        {"support_threshold_angle", "30"}, {"support_object_xy_distance", "0.35"},
        {"enable_support", "1"}, {"support_type", "normal(auto)"}, {"support_style", "grid"},
        {"support_filament", "2"}, {"support_interface_filament", "2"}, {"support_interface_top_layers", "1"},
        {"support_top_z_distance", "0"}, {"support_line_width", "0.44"}, {"support_base_pattern_spacing", "2.5"},
        {"filament_flow_ratio", "1,1"}, {"use_relative_e_distances", "1"}, {"layer_change_gcode", "G92 E0\n"},
        {"change_filament_gcode", "T[next_extruder]\n"}});
    // The first two roofs start one 0.1 mm model layer apart. The taller third
    // roof needs uninterrupted coarse support through both contact elevations.
    TriangleMesh mesh;
    double x = 0.;
    for (double z : {4., 4.1, 6.}) {
        TriangleMesh post = make_cube(6., 8., z + 0.1);
        post.translate(x, 0., 0.);
        mesh.merge(post);
        TriangleMesh roof = make_cube(20., 8., 1.);
        roof.translate(x - 7., 0., z);
        mesh.merge(roof);
        x += 25.;
    }
    Print print;
    Model model;
    init_print({mesh}, print, model, config);
    // Read the emitted moves directly. Preview can split a straight extrusion
    // into shorter moves with different endpoints on successive layers.
    using XY = std::pair<float, float>;
    std::map<std::pair<XY, XY>, double> last_z;
    bool support = false;
    bool repeated_coarse_pass = false;
    GCodeReader reader;
    reader.apply_config(config);
    reader.parse_buffer(gcode(print), [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.comment().find("TYPE:") == 0)
            support = line.comment() == "TYPE:Support";
        if (!support || !line.cmd_is("G1") || !line.extruding(self) || line.dist_XY(self) < 2.)
            return;
        const XY a{self.x(), self.y()}, b{line.new_X(self), line.new_Y(self)};
        const double z = line.new_Z(self);
        double &previous = last_z[std::minmax(a, b)];
        if (previous > 0.) {
            const double dz = z - previous;
            repeated_coarse_pass |= std::abs(dz - coarse_height) < 1e-5;
            if (dz < coarse_height - 1e-5) {
                const double volume = line.dist_E(self) * PI * 1.75 * 1.75 / 4.;
                CAPTURE(a, b, previous, z, dz, volume);
                REQUIRE(dz > 0.);
                CHECK(volume <= line.dist_XY(self) * Flow(0.44f, float(dz), 0.4f).mm3_per_mm() + 1e-4);
            }
        }
        previous = z;
    });
    REQUIRE(repeated_coarse_pass);
}

TEST_CASE("Support bodies and interfaces use independent tool heights", "[ExtruderLayerHeight][SupportMaterial]")
{
    const auto style = GENERATE("normal", "snug", "tree_slim", "tree_strong", "tree_hybrid");
    const bool zero_gap = GENERATE(false, true);
    const bool coarse_interface = GENERATE(false, true);
    const bool mapped = GENERATE(false, true);
    const double fine_height = GENERATE(0.1, 0.15);
    const int interface_count = GENERATE(1, 3);
    const bool staggered = GENERATE(false, true);
    check_support_heights(style, zero_gap, coarse_interface, mapped, fine_height, interface_count, staggered);
}

TEST_CASE("Support paths of different heights at one Z do not report an empty layer", "[ExtruderLayerHeight][SupportMaterial][Regression]")
{
    auto config = layer_config();
    config.set_deserialize_strict({
        {"extruder_layer_height", "0.25,0.15"}, {"initial_layer_print_height", "0.2"},
        {"min_layer_height", "0.07,0.07"}, {"line_width", "0.45"}, {"outer_wall_line_width", "0.45"},
        {"raft_layers", "2"}, {"raft_contact_distance", "0"}, {"support_bottom_z_distance", "0"},
        {"enable_support", "1"}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"support_on_build_plate_only", "1"}, {"support_top_z_distance", "0"},
        {"support_filament", "1"}, {"support_interface_filament", "1"}, {"support_interface_spacing", "0"},
        {"support_interface_top_layers", "3"}, {"independent_support_layer_height", "0"},
        {"support_threshold_angle", "30"}, {"layer_change_gcode", "G92 E0\n"}
    });
    // The flange forces a tree above the raft. A thin edge can share its top Z with a taller pass.
    TriangleMesh part = make_cube(6., 10., 1.2);
    TriangleMesh flange = make_cube(14., 10., 1.);
    flange.translate(-4.f, 0.f, 1.2f);
    part.merge(flange);
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "2"}}};
    Print print;
    Model model;
    init_print({part}, print, model, config, &overrides);
    print.set_status_silent();
    const auto error = print.validate();
    INFO(error.string);
    REQUIRE(error.string.empty());
    print.process();
    bool has_taller_path = false;
    for (const SupportLayer *layer : print.objects().front()->support_layers()) {
        std::vector<double> heights;
        collect_heights(layer->support_fills, heights);
        if (!heights.empty() && *std::max_element(heights.begin(), heights.end()) > layer->height + EPSILON) {
            has_taller_path = true;
            break;
        }
    }
    REQUIRE(has_taller_path);
    REQUIRE_FALSE(gcode(print).empty());
    for (const auto &warning : print.step_state_with_warnings(psGCodeExport).warnings) {
        INFO(warning.message);
        CHECK(warning.message_id != PrintStateBase::SlicingEmptyGcodeLayers);
    }
}

TEST_CASE("Organic support preserves per-tool heights and interface depth", "[ExtruderLayerHeight][SupportMaterial][OrganicMultiHeight]")
{
    const auto style = GENERATE("organic", "default");
    const bool zero_gap = GENERATE(false, true);
    const bool coarse_interface = GENERATE(false, true);
    const double fine_height = GENERATE(0.1, 0.15);
    const int interface_count = GENERATE(1, 2, 3);
    const bool staggered = GENERATE(false, true);
    check_support_heights(style, zero_gap, coarse_interface, true, fine_height, interface_count, staggered);
}

TEST_CASE("Automatic support tools resolve before multi-height slicing", "[ExtruderLayerHeight][SupportMaterial][AutomaticSupportHeight]")
{
    const auto style = GENERATE("normal", "tree_slim", "organic");
    const bool automatic_interface = GENERATE(false, true);
    const bool multi_height = GENERATE(false, true);
    CAPTURE(style, automatic_interface, multi_height);
    auto config = layer_config();
    config.set_deserialize_strict({{"enable_support", "1"}, {"support_filament", "0"},
        {"support_interface_filament", automatic_interface ? "0" : "1"},
        {"support_type", std::string(style) == "normal" ? "normal(auto)" : "tree(auto)"},
        {"support_style", std::string(style) == "normal" ? "grid" : style},
        {"support_top_z_distance", "0.2"}, {"support_interface_top_layers", "2"},
        {"layer_change_gcode", "G92 E0\n"},
        {"filament_map", "2,1"}, {"extruder_layer_height", multi_height ? "0.1,0.2" : "0,0"}});
    TriangleMesh overhang = make_cube(6., 6., 4.1);
    TriangleMesh roof = make_cube(20., 6., 1.);
    roof.translate(-7., 0., 4.);
    overhang.merge(roof);
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "2"}}};
    Print print;
    Model model;
    init_print({overhang}, print, model, config, &overrides);
    print.set_status_silent();
    const auto validation = print.validate();
    INFO(validation.string);
    REQUIRE(validation.string.empty());
    const auto &effective = print.objects().front()->config();
    CHECK(effective.support_filament.value == (multi_height ? 2 : 0));
    CHECK(effective.support_interface_filament.value == (automatic_interface ? (multi_height ? 2 : 0) : 1));
    CHECK(config.opt_int("support_filament") == 0);
    print.process();
    REQUIRE_FALSE(print.objects().front()->support_layers().empty());
    REQUIRE_FALSE(gcode(print).empty());
    // Reapplying and switching the feature off must not retain the derived tool.
    print.apply(model, config);
    CHECK(print.objects().front()->config().support_filament.value == (multi_height ? 2 : 0));
    config.set_deserialize_strict("extruder_layer_height", "0,0");
    print.apply(model, config);
    CHECK(print.objects().front()->config().support_filament.value == 0);
    CHECK(print.objects().front()->config().support_interface_filament.value == (automatic_interface ? 0 : 1));
}
