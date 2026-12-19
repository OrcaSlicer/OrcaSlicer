#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "catch2/catch_message.hpp"
#include "catch2/matchers/catch_matchers.hpp"
#include "test_helpers.hpp"
#include "libslic3r/AdaptiveLayerMerge.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/FilamentGroupUtils.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/GCode/ToolOrderUtils.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/NozzleInventory.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Utils.hpp"

#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/PrintBase.hpp>
#include <libslic3r/GCode/ToolOrdering.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/Slicing.hpp>
#include <libslic3r/libslic3r.h>
#include <libslic3r/MultiNozzleUtils.hpp>
#include <map>
#include <math.h>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

// The coordinate scaling factor is a global: a test that slices on another grid puts it back.
struct ScalingFactorScope
{
    explicit ScalingFactorScope(double factor) : saved(SCALING_FACTOR) { SCALING_FACTOR = factor; }
    ~ScalingFactorScope() { SCALING_FACTOR = saved; }
    ScalingFactorScope(const ScalingFactorScope &) = delete;
    ScalingFactorScope &operator=(const ScalingFactorScope &) = delete;
    const double saved;
};

// Full config of a P3C plate. The rack holds a gap and an unhealthy nozzle, so a hotend index that was
// renumbered instead of read from the rack slot shows up in the tests.
//   slot 0: 0.4 Standard    slot 1: empty           slot 2: 0.6 Standard   slot 3: 0.6 High Flow
//   slot 4: 0.6 Standard (error)   slot 5: 0.6 TPU285   slot 6: 0.2 Standard
DynamicPrintConfig p3c_config(const std::vector<std::string> &diameters, bool multi = true)
{
    set_resources_dir((std::filesystem::path(PROFILES_DIR).parent_path()).string());
    PresetBundle library, bundle;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.error_count() == 0);
    for (Preset &printer : bundle.printers) printer.is_visible = true;
    for (Preset &process : bundle.prints) process.is_visible = true;
    // The multi-diameter plate is authored on the canonical 0.4 preset. The single-diameter reference is the 0.6 one.
    REQUIRE(bundle.printers.select_preset_by_name(multi ? "Bambu Lab P3C 0.4 nozzle" : "Bambu Lab P3C 0.6 nozzle", false));
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.user_set_slots(0, {{"0.4", nvtStandard, NozzleSlotStatus::Normal},
        {}, {"0.6", nvtStandard, NozzleSlotStatus::Normal},
        {"0.6", nvtHighFlow, NozzleSlotStatus::Normal}, {"0.6", nvtStandard, NozzleSlotStatus::Error},
        {"0.6", nvtTPU285, NozzleSlotStatus::Normal}, {"0.2", nvtStandard, NozzleSlotStatus::Normal}});
    const Preset *process  = bundle.prints.find_preset(multi ? "0.20mm Standard @BBL P3C" : "0.30mm Standard @BBL P3C 0.6 nozzle", false);
    const Preset *filament = bundle.filaments.find_preset("Bambu PLA Basic @BBL P3C", false);
    REQUIRE(process);
    REQUIRE(filament);
    Preset printer      = bundle.printers.get_edited_preset();
    Preset process_copy = *process;
    DynamicPrintConfig project = bundle.project_config;
    project.set_deserialize_strict("multi_nozzle_diameter_mode", multi ? "1" : "0");
    project.option<ConfigOptionStrings>("filament_diameter_map", true)->values = diameters;
    std::vector<Preset> filaments(diameters.size(), *filament);
    DynamicPrintConfig config = PresetBundle::construct_full_config(printer, process_copy, project, filaments, true,
        std::vector<int>(diameters.size(), 1), std::vector<int>(diameters.size(), nvtStandard));
    // MD_TOOL lines report what the firmware templates are handed: filament, hotend and nozzle id.
    config.set_deserialize_strict({{"machine_start_gcode", "M83\n; MD_TOOL [initial_extruder] [current_hotend] [initial_nozzle_id]"},
        {"machine_end_gcode", ""}, {"layer_change_gcode", ""}, {"time_lapse_gcode", ""},
        {"enable_prime_tower", "0"}, {"brim_type", "no_brim"}, {"skirt_loops", "0"},
        {"use_relative_e_distances", "1"}, {"retraction_length", "0"}, {"filament_retraction_length", "0"},
        {"wipe", "0"}, {"filament_wipe", "0"}, {"wall_generator", "classic"}, {"enable_arc_fitting", "0"}});
    config.option<ConfigOptionStrings>("filament_ids", true)->values.assign(diameters.size(), filament->filament_id);
    config.option<ConfigOptionStrings>("filament_colour", true)->values.assign(diameters.size(), "#FFFFFF");
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values.assign(diameters.size() * diameters.size(), 100.);
    ConfigOptionString *change = config.option<ConfigOptionString>("change_filament_gcode");
    change->value = "; MD_TOOL [next_extruder] [next_hotend] [next_nozzle_id]\n" + change->value;
    return config;
}

// One object of two cubes side by side, the first printed by filament 1 and the second by filament 2.
void two_parts(Print &print, Model &model, const DynamicPrintConfig &config, double size = 6.)
{
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(size)}, print, model, config);
    ModelVolume *part = model.objects.front()->add_volume(Test::cube(size));
    part->set_offset(model.objects.front()->volumes.front()->get_offset() + Vec3d(size + 4., 0., 0.));
    part->config.set("extruder", 2);
    print.apply(model, config);
    print.set_status_silent();
}

// The Bambu Studio reference job: rack slot 1 holds a 0.6 Standard nozzle, slots 2-7 0.4 Standard ones, the
// "0.20mm Standard" process with its defaults (prime tower on), PLA Basic twice, filament 1 on 0.4, filament 2 on 0.6.
DynamicPrintConfig reference_config(std::initializer_list<ConfigBase::SetDeserializeItem> overrides = {},
    const std::vector<std::string> &diameters = {"0.4", "0.6"}, bool multi = true, bool presets_follow_diameters = false,
    const std::vector<std::string> &rack_diameters = {})
{
    set_resources_dir((std::filesystem::path(PROFILES_DIR).parent_path()).string());
    PresetBundle library, bundle;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.error_count() == 0);
    for (Preset &printer : bundle.printers) printer.is_visible = true;
    for (Preset &process : bundle.prints) process.is_visible = true;
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab P3C 0.4 nozzle", false));
    bundle.nozzle_inventory.select_printer(bundle.printers);
    std::vector<NozzleSlot> rack(7, NozzleSlot{"0.4", nvtStandard, NozzleSlotStatus::Normal});
    rack.front().diameter = "0.6";
    // Another rack: the diameter of every slot.
    for (size_t slot = 0; slot < rack.size() && slot < rack_diameters.size(); ++slot)
        rack[slot].diameter = rack_diameters[slot];
    bundle.nozzle_inventory.user_set_slots(0, rack);
    const Preset *process  = bundle.prints.find_preset("0.20mm Standard @BBL P3C", false);
    const Preset *filament = bundle.filaments.find_preset("Bambu PLA Basic @BBL P3C", false);
    // Bambu Studio only accepts a filament preset of the selected diameter on a nozzle.
    const Preset *filament_06 = bundle.filaments.find_preset("Bambu PLA Basic @BBL P3C 0.6 nozzle", false);
    REQUIRE(process);
    REQUIRE(filament);
    REQUIRE(filament_06);
    Preset printer      = bundle.printers.get_edited_preset();
    Preset process_copy = *process;
    DynamicPrintConfig project = bundle.project_config;
    project.set_deserialize_strict("multi_nozzle_diameter_mode", multi ? "1" : "0");
    project.option<ConfigOptionStrings>("filament_diameter_map", true)->values = diameters;
    std::vector<Preset> filaments{*filament, *filament_06};
    // Both filaments on one diameter: the filament presets of that nozzle, as the Bambu Studio CLI runs load them.
    if (presets_follow_diameters)
        for (size_t idx = 0; idx < filaments.size() && idx < diameters.size(); ++idx)
            filaments[idx] = diameters[idx] == "0.6" ? *filament_06 : *filament;
    DynamicPrintConfig config = PresetBundle::construct_full_config(printer, process_copy, project, filaments, true,
        std::vector<int>(2, 1), std::vector<int>(2, nvtStandard));
    config.option<ConfigOptionStrings>("filament_ids", true)->values.assign(2, filament->filament_id);
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FFFFFF", "#000000"};
    // The flush matrix of the Bambu Studio CLI runs. Every filament keeps a hotend of its own: a swap to a hotend
    // flushes by the filament it holds, which is the same one, so nothing is flushed between them.
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = {0., 100., 100., 0.};
    config.set_deserialize_strict(overrides);
    return config;
}

// Two cubes as two objects, the first printed by filament 1 and the second by filament 2.
void two_objects(Print &print, Model &model, const DynamicPrintConfig &config, double size = 20.)
{
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(size), Test::cube(size)}, print, model, config);
    model.objects.back()->config.set("extruder", 2);
    print.apply(model, config);
    print.set_status_silent();
}

} // namespace

TEST_CASE("P3C multi diameter parts extrude with their mapped nozzles and planned hotends", "[MultiDiameter]")
{
    const NozzleVolumeType flow = GENERATE(nvtStandard, nvtHighFlow);
    DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    config.option<ConfigOptionInts>("filament_volume_map")->values[1] = flow;
    // Rack slot holding the nozzle of each filament.
    const std::array<int, 2> hotend_of_filament{0, flow == nvtStandard ? 2 : 3};
    Print print;
    Model model;
    two_parts(print, model, config, 9.6);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    if (flow == nvtStandard) {
        const auto sample = std::filesystem::path(PROFILES_DIR).parent_path().parent_path() / "build" / "multi_diameter_sample.gcode";
        std::ofstream output(sample.string());
        if (output.is_open())
            output << gcode;
    }

    // The filament sequence ToolOrdering planned.
    std::vector<unsigned> planned;
    for (const LayerTools &layer : print.get_tool_ordering())
        for (unsigned filament : layer.extruders)
            if (planned.empty() || planned.back() != filament)
                planned.push_back(filament);
    REQUIRE(planned.size() > 2);

    const double preset_nozzle = 0.4;
    const std::array<double, 2> nozzle{0.4, 0.6};
    // A 0.2 mm process layer on the 0.2 mm nozzle grid: 0.1 mm steps, two of them per 0.4 band and three per 0.6 band.
    const std::array<double, 2> band_height{0.2, 0.3};
    std::vector<unsigned> emitted;
    std::array<int, 2> measured_walls{};
    std::array<int, 2> measured_infill{};
    int    active = -1;
    int    hotend_commands = 0;
    bool   outer_wall = false, sparse_infill = false;
    double width = 0., height = 0.;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" MD_TOOL ") == 0) {
            int hotend = -1, nozzle_id = -1;
            std::istringstream fields(comment.substr(9));
            fields >> active >> hotend >> nozzle_id;
            REQUIRE(active >= 0);
            REQUIRE(active < 2);
            // As Bambu Studio 2.9.2: the nozzle id names the rack slot, the hotend index stays -1 without a
            // dynamic nozzle map.
            CHECK(hotend == -1);
            CHECK(nozzle_id == hotend_of_filament[active]);
            if (emitted.empty() || emitted.back() != unsigned(active))
                emitted.push_back(unsigned(active));
        }
        if (line.cmd_is("M620.6")) {
            float hotend = -1;
            REQUIRE(line.has_value('H', hotend));
            REQUIRE(active >= 0);
            // Bambu Studio 2.9.2 writes "M620.6 I<filament> H-1 W1" in multi-diameter mode.
            CHECK_THAT(double(hotend), Catch::Matchers::WithinAbs(-1., 1e-6));
            ++hotend_commands;
        }
        if (comment.find(" FEATURE: ") == 0) {
            outer_wall    = comment == " FEATURE: Outer wall";
            sparse_infill = comment == " FEATURE: Sparse infill";
        }
        if (comment.find(" LINE_WIDTH: ") == 0)
            width = std::stod(comment.substr(13));
        if (comment.find(" LAYER_HEIGHT: ") == 0)
            height = std::stod(comment.substr(15));
        if (active < 0 || !line.cmd_is("G1") || !line.has_e() || line.e() <= 0. || line.dist_XY(self) < 2.)
            return;
        if (!outer_wall && !sparse_infill)
            return;
        // The width authored for the 0.4 preset, scaled to the nozzle that prints it.
        const char  *width_key      = outer_wall ? "outer_wall_line_width" : "sparse_infill_line_width";
        const double expected_width = config.option<ConfigOptionFloatOrPercent>(width_key)->get_abs_value(preset_nozzle) * nozzle[active] / preset_nozzle;
        CHECK_THAT(width, Catch::Matchers::WithinAbs(expected_width, 0.002));
        // Every wall and sparse infill line is one band of its nozzle tall.
        CHECK_THAT(height, Catch::Matchers::WithinAbs(band_height[active], 1e-3));
        // E per mm of the expected cross section, extruded by the mapped nozzle.
        const double filament_area = M_PI * std::pow(print.config().filament_diameter.get_at(active) / 2., 2);
        const double expected_e    = Flow(float(expected_width), float(band_height[active]), float(nozzle[active])).mm3_per_mm() *
            print.config().filament_flow_ratio.get_at(active) * config.opt_float("print_flow_ratio") / filament_area;
        CHECK_THAT(line.e() / line.dist_XY(self), Catch::Matchers::WithinRel(expected_e, 0.01));
        ++(outer_wall ? measured_walls : measured_infill)[active];
    });
    CHECK(emitted == planned);
    CHECK(hotend_commands > 0);
    // The fan thresholds count grid layers as Bambu Studio does: close_fan_the_first_x_layers = 1 keeps the fan
    // off on the first 0.1 mm grid layer only, so it already runs for the 0.4 nozzle band that ends at 0.2 mm.
    const size_t first_fan = gcode.find("\nM106 S2");
    REQUIRE(first_fan != std::string::npos);
    CHECK(first_fan < gcode.find("; Z_HEIGHT: 0.3\n"));
    CHECK(measured_walls[0] > 0);
    CHECK(measured_walls[1] > 0);
    CHECK(measured_infill[0] > 0);
    CHECK(measured_infill[1] > 0);

    // The layer grid: every object layer is one step of the 0.2 mm nozzle grid, the bands are merged on top of it.
    REQUIRE(print.objects().size() == 1);
    const PrintObject *object = print.objects().front();
    CHECK(layer_grid_subdivision(config) == 2);
    const double grid_step = config.opt_float("layer_height") / layer_grid_subdivision(config);
    REQUIRE(object->layer_count() == 96);
    std::array<int, 2> band_tops{};
    for (size_t i = 0; i < object->layer_count(); ++i) {
        const Layer *layer = object->get_layer(int(i));
        CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(grid_step, 1e-6));
        CHECK_THAT(layer->print_z, Catch::Matchers::WithinAbs(double(i + 1) * grid_step, 1e-6));
        for (const LayerRegion *region : layer->regions())
            for (const AdaptiveMergePatch &patch : region->adaptive_merge_patches)
                if (patch.group_top && !patch.area().empty()) {
                    const int filament = region->region().config().outer_wall_filament_id.value - 1;
                    REQUIRE(filament >= 0);
                    REQUIRE(filament < 2);
                    CHECK_THAT(patch.merged_height, Catch::Matchers::WithinAbs(band_height[filament], 1e-6));
                    CHECK(patch.top_idx - patch.bottom_idx + 1 == (filament == 0 ? 2 : 3));
                    ++band_tops[filament];
                }
    }
    CHECK(band_tops[0] == 48);
    CHECK(band_tops[1] == 32);
}

TEST_CASE("A single 0.6 multi diameter filament prints close to the 0.6 preset widths", "[MultiDiameter]")
{
    const DynamicPrintConfig multi  = p3c_config({"0.6"});
    const DynamicPrintConfig single = p3c_config({"0.6"}, false);
    Print print, reference;
    Model model, reference_model;
    print.is_BBL_printer() = true;
    reference.is_BBL_printer() = true;
    Test::init_print({Test::cube(6.)}, print, model, multi);
    Test::init_print({Test::cube(6.)}, reference, reference_model, single);
    REQUIRE(print.validate().string.empty());
    REQUIRE(reference.validate().string.empty());
    print.process();
    reference.process();
    const PrintRegion &region           = print.objects().front()->printing_region(0);
    const PrintRegion &reference_region = reference.objects().front()->printing_region(0);
    // The 0.6 presets author 0.62 mm lines. Multi-diameter mode scales the 0.4 preset widths by 0.6 / 0.4:
    // 0.42 -> 0.63 and 0.45 -> 0.675. The largest difference is 0.055 mm, hence the 0.06 mm tolerance.
    for (FlowRole role : {frExternalPerimeter, frPerimeter, frInfill, frSolidInfill, frTopSolidInfill}) {
        const Flow flow           = region.flow(*print.objects().front(), role, 0.3, false);
        const Flow reference_flow = reference_region.flow(*reference.objects().front(), role, 0.3, false);
        CHECK_THAT(double(flow.nozzle_diameter()), Catch::Matchers::WithinAbs(0.6, 1e-6));
        CHECK_THAT(double(flow.width()), Catch::Matchers::WithinAbs(double(reference_flow.width()), 0.06));
    }
    // As Bambu Studio, a plate printing with one nozzle diameter is sliced straight at the height of that nozzle's
    // band: three 0.1 mm grid steps for the 0.6 nozzle, which is the layer height of the 0.6 preset. Nothing is merged.
    CHECK_THAT(print.single_diameter_layering_nozzle(), Catch::Matchers::WithinAbs(0.6, 1e-6));
    CHECK_FALSE(print.uses_multiple_nozzle_diameters());
    REQUIRE(print.objects().front()->layer_count() == reference.objects().front()->layer_count());
    for (const Layer *layer : print.objects().front()->layers()) {
        CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(single.opt_float("layer_height"), 1e-6));
        for (const LayerRegion *layerm : layer->regions())
            CHECK(layerm->adaptive_merge_patches.empty());
    }
}

TEST_CASE("Multi diameter validation rejects unavailable and malformed selections", "[MultiDiameter]")
{
    // 0.8 is not on the rack, and "0.6junk" is no diameter at all.
    const std::string diameter = GENERATE(std::string("0.8"), std::string("0.6junk"));
    const DynamicPrintConfig config = p3c_config({"0.4", diameter});
    Print print;
    Model model;
    two_parts(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    CHECK_THAT(error.string, Catch::Matchers::ContainsSubstring(diameter == "0.8" ? "not installed" : "Select an installed nozzle"));
    // Guard callers that bypass validation.
    CHECK_THROWS_AS(print.process(), SlicingError);
    CHECK_THROWS_AS(print.export_gcode("unused.gcode", nullptr), SlicingError);
}

TEST_CASE("Multi diameter validation restricts 2.85 mm filament to TPU285", "[MultiDiameter][TPU285]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"multi_nozzle_diameter_mode", "1"}, {"printer_model", "Bambu Lab P3C"},
        {"nozzle_diameter", "0.4"}, {"handle_hotend_as_extruder", "1"}, {"extruder_max_nozzle_count", "7"},
        {"filament_diameter_map", "0.6"}, {"extruder_nozzle_diameter", "0.6,0.6"},
        {"extruder_nozzle_volume_type", "Standard,TPU285"}, {"filament_diameter", "2.85"}});
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {nvtStandard};
    CHECK_THAT(validate_multi_nozzle_selections(config, {0}), Catch::Matchers::ContainsSubstring("filament diameter"));
    config.option<ConfigOptionInts>("filament_volume_map")->values = {nvtTPU285};
    CHECK(validate_multi_nozzle_selections(config, {0}).empty());
    // A 1.75 mm filament may not take the TPU285 path either.
    config.set_deserialize_strict("filament_diameter", "1.75");
    CHECK_THAT(validate_multi_nozzle_selections(config, {0}), Catch::Matchers::ContainsSubstring("filament diameter"));
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "0");
    config.option<ConfigOptionStrings>("filament_diameter_map")->values = {"invalid"};
    CHECK(validate_multi_nozzle_selections(config, {0}).empty());
}

TEST_CASE("Multi diameter features that are not ported fail with their own validation error", "[MultiDiameter]")
{
    const std::string feature = GENERATE(std::string("this prime tower type"),
        std::string("a chosen brim filament"),
        std::string("variable layer height grid"),
        std::string("different nozzle diameters for the inner and outer walls"),
        std::string("different nozzle diameters for the solid infill and the top or bottom surfaces"), std::string("layer height grid"));
    DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    if (feature == "this prime tower type") config.set_deserialize_strict({{"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"}});
    if (feature == "a chosen brim filament") config.set_deserialize_strict({{"brim_type", "outer_only"}, {"brim_width", "4"}, {"brim_filament_id", "2"}});
    if (feature == "different nozzle diameters for the inner and outer walls") config.set_deserialize_strict("inner_wall_filament_id", "2");
    if (feature == "different nozzle diameters for the solid infill and the top or bottom surfaces") {
        const std::string surface = GENERATE(std::string("top_surface_filament_id"), std::string("bottom_surface_filament_id"));
        config.set_deserialize_strict(surface, "2");
    }
    // 0.4 mm layers make 0.2 mm grid steps, beyond what the 0.2 mm grid nozzle prints.
    if (feature == "layer height grid") config.set_deserialize_strict("layer_height", "0.4");
    Print print;
    Model model;
    two_parts(print, model, config);
    // Only printers of other vendors build the type 2 tower.
    if (feature == "this prime tower type")
        print.is_BBL_printer() = false;
    // A profile is laid on the grid like the layer height: 0.05 mm layers make 0.025 mm grid steps.
    if (feature == "variable layer height grid") {
        const double top = model.objects.front()->max_z();
        model.objects.front()->layer_height_profile.set({0., 0.2, 0.5 * top, 0.2, 0.5 * top, 0.05, top, 0.05});
        print.apply(model, config);
    }
    const StringObjectException error = print.validate();
    CAPTURE(feature, error.string);
    const std::string expected = feature == "layer height grid" || feature == "variable layer height grid" ?
        std::string("Multi-diameter layer heights must fit the pinned 0.2 mm nozzle grid.") :
        "Multi-diameter mode does not support " + feature + " yet.";
    CHECK(error.string == expected);
    // Guard callers that bypass validation.
    CHECK_THROWS_AS(print.process(), SlicingError);
    CHECK_THROWS_AS(print.export_gcode("unused.gcode", nullptr), SlicingError);
}

TEST_CASE("Multi diameter mode keeps layer pauses and ignores custom filament switches", "[MultiDiameter]")
{
    DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    Print print;
    Model model;
    two_parts(print, model, config);
    CustomGCode::Info &custom = model.plates_custom_gcodes[model.curr_plate_index];
    custom.mode   = CustomGCode::MultiAsSingle;
    custom.gcodes = {{0.6, CustomGCode::PausePrint, 1, "", ""}, {1.2, CustomGCode::ToolChange, 2, "", ""}};
    print.apply(model, config);
    REQUIRE(print.validate().string.empty());
    const CustomGCode::Info effective = CustomGCode::effective_custom_gcodes(custom, config);
    REQUIRE(effective.gcodes.size() == 1);
    CHECK(effective.gcodes.front().type == CustomGCode::PausePrint);
    CHECK_FALSE(Test::gcode(print).empty());
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "0");
    CHECK(CustomGCode::effective_custom_gcodes(custom, config).gcodes == custom.gcodes);
}

TEST_CASE("The 0.2 nozzle prints the pinned base grid with its own line widths", "[MultiDiameter]")
{
    const DynamicPrintConfig config = p3c_config({"0.2"});
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(6.)}, print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    // The 0.2 nozzle sits in rack slot 6.
    CHECK(gcode.find("; MD_TOOL 0 -1 6") != std::string::npos);
    const PrintObject *object = print.objects().front();
    // 0.42 authored for the 0.4 preset is 0.21 on the 0.2 nozzle.
    CHECK_THAT(double(object->printing_region(0).flow(*object, frExternalPerimeter, 0.1, false).width()), Catch::Matchers::WithinAbs(0.21, 1e-6));
    for (const Layer *layer : object->layers()) {
        CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(0.1, 1e-6));
        CHECK(layer->has_extrusions());
    }
}

TEST_CASE("Multi diameter infill generators use the nozzle mapped to the filament", "[MultiDiameter]")
{
    const std::string pattern = GENERATE(std::string("adaptivecubic"), std::string("supportcubic"),
        std::string("lightning"), std::string("concentric"));
    DynamicPrintConfig config = p3c_config({"0.6"});
    config.set_deserialize_strict("sparse_infill_pattern", pattern);
    config.set_deserialize_strict("top_surface_pattern", "concentric");
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(9.6)}, print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(pattern, error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    CHECK_FALSE(gcode.empty());
    // Every line the 0.6 nozzle extrudes is at least as wide as a 0.4 preset line scaled to it would allow:
    // nothing is emitted at the 0.4 preset's widths.
    int    lines = 0;
    double width = 0.;
    bool   wall_or_infill = false;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" FEATURE: ") == 0)
            wall_or_infill = comment == " FEATURE: Outer wall" || comment == " FEATURE: Inner wall" || comment == " FEATURE: Sparse infill";
        if (comment.find(" LINE_WIDTH: ") == 0)
            width = std::stod(comment.substr(13));
        if (!wall_or_infill || !line.cmd_is("G1") || !line.has_e() || line.e() <= 0. || line.dist_XY(self) < 2.)
            return;
        CHECK(width > 0.6);
        ++lines;
    });
    CHECK(lines > 0);
}

TEST_CASE("Multi diameter mode on a config it cannot use is refused by validation instead of throwing from apply", "[MultiDiameter][Apply]")
{
    // What `--multi-nozzle-diameter-mode=1` on the command line produces: the mode without a nozzle
    // selected for any filament, on a printer with a rack or without one.
    const bool no_rack = GENERATE(false, true);
    DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    ConfigOptionFloatsNullable *retraction = config.option<ConfigOptionFloatsNullable>("filament_retraction_length");
    REQUIRE(retraction != nullptr);
    retraction->values.assign(retraction->size(), ConfigOptionFloatsNullable::nil_value());
    config.option<ConfigOptionStrings>("filament_diameter_map", true)->values.clear();
    if (no_rack)
        config.set_deserialize_strict("printer_model", "Bambu Lab X1 Carbon");
    Print print;
    Model model;
    REQUIRE_NOTHROW(two_parts(print, model, config));
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    CHECK_THAT(error.string, Catch::Matchers::ContainsSubstring(no_rack ? "only supported on the Bambu Lab P3C" : "Select an installed nozzle"));
}

TEST_CASE("Multi diameter retraction defaults follow each filament nozzle and keep filament overrides", "[MultiDiameter]")
{
    DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    ConfigOptionFloatsNullable *retraction = config.option<ConfigOptionFloatsNullable>("filament_retraction_length");
    REQUIRE(retraction != nullptr);
    retraction->values.assign(retraction->size(), ConfigOptionFloatsNullable::nil_value());
    Print print;
    Model model;
    two_parts(print, model, config);
    REQUIRE(print.validate().string.empty());
    print.process();
    // resources/info/multi_nozzle_rules.json: 0.8 mm on the 0.4 nozzle and 1.4 mm on the 0.6 nozzle.
    CHECK_THAT(print.config().retraction_length.get_at(print.get_filament_config_indx(0, 0)), Catch::Matchers::WithinAbs(0.8, 1e-6));
    CHECK_THAT(print.config().retraction_length.get_at(print.get_filament_config_indx(1, 0)), Catch::Matchers::WithinAbs(1.4, 1e-6));
    // A length the filament sets itself wins over the rule.
    retraction->values.assign(retraction->size(), 0.5);
    print.apply(model, config);
    CHECK_THAT(print.config().retraction_length.get_at(print.get_filament_config_indx(0, 0)), Catch::Matchers::WithinAbs(0.5, 1e-6));
    CHECK_THAT(print.config().retraction_length.get_at(print.get_filament_config_indx(1, 0)), Catch::Matchers::WithinAbs(0.5, 1e-6));
}

TEST_CASE("Multi diameter bands fill the whole part once", "[MultiDiameter]")
{
    // 10 mm is no multiple of the 0.3 mm band of the 0.6 nozzle, so the top of the part is not a whole band.
    const double size = GENERATE(9.6, 10.);
    DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    config.set_deserialize_strict({{"sparse_infill_density", "100%"}});
    Print print;
    Model model;
    two_parts(print, model, config, size);
    const StringObjectException error = print.validate();
    CAPTURE(size, error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    std::array<double, 2> extruded{};
    std::array<double, 2> top_z{};
    int    active = -1;
    double z = 0.;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" MD_TOOL ") == 0)
            active = std::stoi(comment.substr(9));
        if (line.cmd_is("G1") && line.has_z())
            z = line.z();
        if (active < 0 || !line.cmd_is("G1") || !line.has_e() || line.e() <= 0. || line.dist_XY(self) <= 0.)
            return;
        extruded[active] += line.e();
        top_z[active] = std::max(top_z[active], z);
    });
    for (int filament = 0; filament < 2; ++filament) {
        CAPTURE(filament);
        const double filament_area = M_PI * std::pow(print.config().filament_diameter.get_at(filament) / 2., 2);
        const double volume = extruded[filament] * filament_area / print.config().filament_flow_ratio.get_at(filament);
        // A solid cube: a band left out or extruded twice is 2 % (0.4 nozzle) to 3 % (0.6 nozzle) of the part,
        // which leaves this window either way.
        // Measured 0.997 (0.6 nozzle) to 1.005 (0.4 nozzle) of the cube. With the Bambu Studio preset values
        // (precise_outer_wall off, 15 % top/bottom infill overlap) the solid infill overlaps the walls, so a solid
        // layer holds slightly more than its geometric volume. Bambu Studio 2.9.2 does the same: its solid
        // layers of this part extrude 0.6 % more than these (5.89 mm against 5.855 mm of filament a layer).
        const double ratio = volume / (size * size * size);
        CHECK(ratio > 0.99);
        CHECK(ratio < 1.015);
        // The last extrusion of each part is laid at the top of the part.
        CHECK_THAT(top_z[filament], Catch::Matchers::WithinAbs(size, 0.1 + 1e-6));
    }
}

TEST_CASE("Painted multi diameter regions print in the bands of their own nozzle", "[MultiDiameter]")
{
    const DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    Print print;
    Model model;
    two_parts(print, model, config);
    // The top face of the 0.4 part is painted with the 0.6 filament.
    ModelVolume *volume = model.objects.front()->volumes.front();
    TriangleSelector selector(volume->mesh());
    for (int facet = 0; facet < int(volume->mesh().its.indices.size()); ++facet)
        if (its_face_normal(volume->mesh().its, facet).z() > 0.99f)
            selector.set_facet(facet, EnforcerBlockerType::Extruder2);
    volume->mmu_segmentation_facets.set(selector);
    REQUIRE(volume->is_mm_painted());
    print.apply(model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    CHECK(gcode.find("; MD_TOOL 0 -1 0") != std::string::npos);
    CHECK(gcode.find("; MD_TOOL 1 -1 2") != std::string::npos);
    int bands = 0;
    for (const Layer *layer : print.objects().front()->layers())
        for (const LayerRegion *region : layer->regions())
            for (const AdaptiveMergePatch &patch : region->adaptive_merge_patches)
                if (patch.group_top && !patch.area().empty()) {
                    // No band is taller than the nozzle printing it can lay (0.7 of its diameter) or thinner than 0.2 of it.
                    const double nozzle = nozzle_diameter_for_filament(print.config(), unsigned(region->region().config().outer_wall_filament_id.value));
                    CHECK(patch.merged_height >= 0.2 * nozzle - 1e-6);
                    CHECK(patch.merged_height <= 0.7 * nozzle + 1e-6);
                    ++bands;
                }
    CHECK(bands > 0);
    // Every extrusion is as tall as its nozzle allows.
    int    active = -1;
    int    lines  = 0;
    double height = 0.;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" MD_TOOL ") == 0)
            active = std::stoi(comment.substr(9));
        if (comment.find(" LAYER_HEIGHT: ") == 0)
            height = std::stod(comment.substr(15));
        if (active < 0 || !line.cmd_is("G1") || !line.has_e() || line.e() <= 0. || line.dist_XY(self) < 1.)
            return;
        CHECK(height <= (active == 0 ? 0.4 : 0.6) + 1e-6);
        ++lines;
    });
    CHECK(lines > 0);
}

// What the G-code of a P3C job prints, read the way the printer does: the active tool comes from the T lines of
// the filament change template.
struct PrintedJob
{
    int                             layer_changes = 0;
    int                             tool_changes  = 0;
    std::set<int>                   printed_z;                   // in microns
    // Per tool: width -> heights of the prime tower extrusions.
    std::map<int, std::map<double, std::set<double>>> tower;
    std::vector<double>             filament_grams;
    // Per feature: (z in microns, tool, width, height) -> (length, extruded filament length).
    using Key = std::tuple<int, int, double, double>;
    std::map<std::string, std::map<Key, std::pair<double, double>>> features;
    // Extruded filament length of a feature per tool.
    std::map<int, double> feature_e(const std::string &feature) const {
        std::map<int, double> out;
        if (auto it = features.find(feature); it != features.end())
            for (const auto &[key, value] : it->second)
                out[std::get<1>(key)] += value.second;
        return out;
    }
};

// Length of a G1 / G2 / G3 move in the XY plane: the supports of a rack printer are always arc fitted.
static double move_length_xy(const GCodeReader &reader, const GCodeReader::GCodeLine &line)
{
    const double chord = line.dist_XY(reader);
    if (! (line.cmd_is("G2") || line.cmd_is("G3")))
        return chord;
    float i = 0.f, j = 0.f;
    line.has_value('I', i);
    line.has_value('J', j);
    const double radius = std::hypot(double(i), double(j));
    if (radius < 1e-9)
        return chord;
    const double cx = reader.x() + i, cy = reader.y() + j;
    const double a0 = std::atan2(-double(j), -double(i));
    const double a1 = std::atan2(line.new_Y(reader) - cy, line.new_X(reader) - cx);
    double sweep = line.cmd_is("G3") ? a1 - a0 : a0 - a1;
    while (sweep <= 1e-9)
        sweep += 2. * M_PI;
    return radius * sweep;
}

PrintedJob read_job(const Print &print, const std::string &gcode)
{
    PrintedJob job;
    int         tool = -1;
    std::string feature;
    double      width = 0., height = 0.;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        const std::string cmd(line.cmd());
        if (comment == " CHANGE_LAYER")
            ++job.layer_changes;
        else if (comment.find(" FEATURE: ") == 0)
            feature = comment.substr(10);
        else if (comment.find(" LINE_WIDTH: ") == 0)
            width = std::stod(comment.substr(13));
        else if (comment.find(" LAYER_HEIGHT: ") == 0)
            height = std::stod(comment.substr(15));
        else if (comment.find(" filament used [g] = ") == 0) {
            std::istringstream values(comment.substr(21));
            for (std::string value; std::getline(values, value, ',');)
                job.filament_grams.push_back(std::stod(value));
        }
        if (cmd.size() > 1 && cmd.size() < 4 && cmd.front() == 'T' && std::isdigit(cmd[1])) {
            const int next = std::stoi(cmd.substr(1));
            if (tool >= 0 && next != tool)
                ++job.tool_changes;
            tool = next;
        }
        // The start and end G-code purge on their own.
        if (feature == "Custom" || job.layer_changes == 0)
            return;
        if (!(line.cmd_is("G1") || line.cmd_is("G2") || line.cmd_is("G3")) || !line.has_e() || line.e() <= 0. || line.dist_XY(self) < 1e-3)
            return;
        job.printed_z.insert(int(std::lround(self.z() * 1000.)));
        if (feature == "Prime tower")
            job.tower[tool][std::round(width * 1000.) / 1000.].insert(std::round(height * 1000.) / 1000.);
        auto &sum = job.features[feature][{int(std::lround(self.z() * 1000.)), tool, std::round(width * 1000.) / 1000., std::round(height * 1000.) / 1000.}];
        sum.first  += move_length_xy(self, line);
        sum.second += line.e();
    });
    return job;
}

static void save_gcode(const std::string &name, const std::string &gcode);

// Everything but the lines that differ between two exports of one job.
static std::string comparable_gcode(const std::string &gcode)
{
    std::istringstream in(gcode);
    std::string        out;
    for (std::string line; std::getline(in, line);)
        // The object label ids come from the ids of the model, which differ between two models.
        if (line.find("; generated by") != 0 && line.find("label id") == std::string::npos && line.find("; object ids of") != 0)
            out += line + "\n";
    return out;
}

// Bambu Studio 2.9.2 (Print::resolve_single_diameter_layering_nozzle): a multi-diameter plate whose filaments all
// print with one nozzle diameter is sliced straight at the height of that nozzle's band, without the fine grid.
// Reference: Bambu Studio CLI, two 20 mm cubes, "0.20mm Standard @BBL P3C", PLA Basic twice, prime tower on.
//   both on 0.4: 100 layers, 6.72 / 5.72 g        both on 0.6 (two 0.6 hotends): 67 layers, 7.10 / 5.87 g
TEST_CASE("A multi diameter plate on one nozzle diameter is sliced straight", "[MultiDiameter][SingleDiameterLayering]")
{
    struct Case { std::string diameter; double layer_height; int layers; std::array<double, 2> grams; };
    const Case test = GENERATE(Case{"0.4", 0.2, 100, {6.72, 5.72}}, Case{"0.6", 0.3, 67, {7.10, 5.87}});
    CAPTURE(test.diameter);
    const DynamicPrintConfig config = reference_config({}, {test.diameter, test.diameter}, true, true,
        {"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"});
    // The P3C process presets carry the 60 mm prime tower width of Bambu Studio.
    CHECK_THAT(config.opt_float("prime_tower_width"), Catch::Matchers::WithinAbs(60., 1e-6));
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    CHECK_THAT(print.single_diameter_layering_nozzle(), Catch::Matchers::WithinAbs(std::stod(test.diameter), 1e-6));
    CHECK_FALSE(print.uses_multiple_nozzle_diameters());
    const std::string gcode = Test::gcode(print);
    for (const PrintObject *object : print.objects()) {
        CHECK(int(object->layer_count()) == test.layers);
        const SlicingParameters &params = object->slicing_parameters();
        CHECK(params.single_diameter_layering);
        // The first layer is scaled like the regular ones: 0.2 / 0.2 of the 0.4 preset gives 0.3 / 0.3 on a 0.6 nozzle.
        CHECK_THAT(params.first_print_layer_height, Catch::Matchers::WithinAbs(test.layer_height, 1e-6));
        for (const Layer *layer : object->layers()) {
            // The last layer may be lower: the cube is no multiple of 0.3 mm.
            if (layer != object->layers().back())
                CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(test.layer_height, 1e-6));
            for (const LayerRegion *layerm : layer->regions())
                CHECK(layerm->adaptive_merge_patches.empty());
        }
    }
    const PrintedJob job = read_job(print, gcode);
    CHECK(job.layer_changes == test.layers);
    REQUIRE(job.filament_grams.size() == 2);
    for (size_t idx = 0; idx < 2; ++idx)
        CHECK_THAT(job.filament_grams[idx], Catch::Matchers::WithinRel(test.grams[idx], 0.01));
    // Every extrusion is as high as the nozzle's band, the tower included. The last layer of the 0.6 plate is 0.2 high.
    for (const auto &[feature, entries] : job.features)
        for (const auto &[key, value] : entries) {
            // A bridge is a round strand as thick as the nozzle.
            if (feature.find("Bridge") != std::string::npos)
                continue;
            const double height = std::get<3>(key);
            CAPTURE(feature, std::get<0>(key), height);
            CHECK((std::abs(height - test.layer_height) < 2e-3 || std::get<0>(key) > 19900));
        }
    CHECK_THAT(print.skirt_first_layer_height(), Catch::Matchers::WithinAbs(test.layer_height, 1e-6));

    // Another diameter for one filament puts the plate back on the fine grid.
    const DynamicPrintConfig mixed = reference_config({}, {"0.4", "0.6"}, true, false, {"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"});
    print.apply(model, mixed);
    REQUIRE(print.validate().string.empty());
    CHECK(print.single_diameter_layering_nozzle() == 0.);
    CHECK(print.uses_multiple_nozzle_diameters());
    CHECK(print.objects().front()->slicing_parameters().layer_height == Catch::Approx(0.1));
}

TEST_CASE("A print applied with another nozzle selection slices like a fresh print", "[MultiDiameter][Apply]")
{
    struct Selection { std::vector<std::string> diameters; bool multi; };
    const Selection both_04{{"0.4", "0.4"}, true}, mixed{{"0.4", "0.6"}, true}, mode_off{{"0.4", "0.4"}, false};
    const auto [first, second] = GENERATE_COPY(
        std::pair<Selection, Selection>{both_04, mixed},    // filament 2 moved to the 0.6 nozzle
        std::pair<Selection, Selection>{mixed, both_04},    // and back
        std::pair<Selection, Selection>{mode_off, mixed},   // the mode switched on
        std::pair<Selection, Selection>{mixed, mode_off});  // and off
    const DynamicPrintConfig config_first  = reference_config({}, first.diameters, first.multi);
    const DynamicPrintConfig config_second = reference_config({}, second.diameters, second.multi);

    Print fresh;
    Model fresh_model;
    two_objects(fresh, fresh_model, config_second);
    REQUIRE(fresh.validate().string.empty());
    const std::string expected = Test::gcode(fresh);
    const PrintedJob  expected_job = read_job(fresh, expected);

    Print print;
    Model model;
    two_objects(print, model, config_first);
    REQUIRE(print.validate().string.empty());
    const std::string before = Test::gcode(print);
    // The two selections are different jobs: without this the comparison below proves nothing.
    const bool other_job = comparable_gcode(before) != comparable_gcode(expected);
    REQUIRE(other_job);

    print.apply(model, config_second);
    REQUIRE(print.validate().string.empty());
    const std::string after = Test::gcode(print);
    const PrintedJob  after_job = read_job(print, after);
    CHECK(after_job.layer_changes == expected_job.layer_changes);
    CHECK(after_job.tool_changes == expected_job.tool_changes);
    CHECK(after_job.filament_grams == expected_job.filament_grams);
    // Compared as a flag: a failure would print both files.
    const bool same_gcode = comparable_gcode(after) == comparable_gcode(expected);
    CHECK(same_gcode);
    if (!same_gcode) {
        save_gcode("multi_diameter_apply_after.gcode", after);
        save_gcode("multi_diameter_apply_expected.gcode", expected);
    }
}

TEST_CASE("The multi diameter reference job slices like Bambu Studio", "[MultiDiameter][Reference]")
{
    const DynamicPrintConfig config = reference_config();
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const auto sample = std::filesystem::path(PROFILES_DIR).parent_path().parent_path() / "build" / "multi_diameter_reference.gcode";
    std::ofstream output(sample.string());
    if (output.is_open())
        output << gcode;
    REQUIRE_FALSE(gcode.empty());
    REQUIRE_FALSE(print.wipe_tower_data().tool_changes.empty());

    const PrintedJob job = read_job(print, gcode);
    // The 0.4 cube prints 100 bands of 0.2 mm and the 0.6 cube 67 of 0.3 mm (the last one thinner), 33 of them at
    // a shared height and the top. The tower foundation at the first 0.1 mm grid step is one more.
    CHECK(job.printed_z.size() == 134);
    CHECK(*job.printed_z.begin() == 100);
    // As in Bambu Studio's G-code every grid layer of a plate with a tower is a layer change, also one no
    // nozzle prints on (its preview only counts the 134).
    CHECK(job.layer_changes == 200);
    CHECK(gcode.find("; total layer number: 200\n") != std::string::npos);
    CHECK(gcode.find("\nM73 L200\n") != std::string::npos);
    CHECK(gcode.find("\nM73 L201\n") == std::string::npos);
    // Bambu Studio reports "Filament change times: 132".
    CHECK(job.tool_changes == 132);

    // Each filament purges and builds the tower with the widths of its own nozzle: the purge lines with the
    // prime_tower_line_width of the nozzle rules, the walls 1.25 nozzle diameters wide. Each tower slab is as
    // tall as the band its nozzle prints.
    REQUIRE(job.tower.size() == 2);
    for (const auto &[tool, widths] : job.tower) {
        const double nozzle = nozzle_diameter_for_filament(print.config(), unsigned(tool + 1));
        CAPTURE(tool, nozzle);
        CHECK_THAT(nozzle, Catch::Matchers::WithinAbs(tool == 0 ? 0.4 : 0.6, 1e-6));
        const double purge_width = multi_nozzle_prime_tower_line_width(print.full_print_config(), nozzle, print.config().prime_tower_line_width.value);
        const double wall_width  = 1.25 * nozzle;
        bool has_purge = false, has_wall = false;
        for (const auto &[width, heights] : widths) {
            CAPTURE(width);
            const bool purge = std::abs(width - purge_width) < 1e-3;
            const bool wall  = std::abs(width - wall_width) < 1e-3;
            CHECK((purge || wall));
            has_purge |= purge;
            has_wall  |= wall;
            for (const double height : heights) {
                CAPTURE(height);
                // The first grid step under the foundation, otherwise the band of this nozzle.
                CHECK((std::abs(height - 0.1) < 1e-3 || std::abs(height - 0.5 * nozzle) < 1e-3));
            }
        }
        CHECK(has_purge);
        CHECK(has_wall);
    }

    // Bambu Studio 2.9.2: filament 1 6.94 g, filament 2 9.66 g.
    REQUIRE(job.filament_grams.size() == 2);
    CAPTURE(job.filament_grams[0], job.filament_grams[1]);
    CHECK_THAT(job.filament_grams[0], Catch::Matchers::WithinRel(6.94, 0.03));
    CHECK_THAT(job.filament_grams[1], Catch::Matchers::WithinRel(9.66, 0.03));
}

// Rack printers time a layer as Bambu Studio 2.9.2 does: the prime tower and the travels of the hotend swap that
// starts the layer count towards the minimum layer time of the filament. Every layer of one nozzle starts like that.
TEST_CASE("Multi diameter layers count the prime tower towards the minimum layer time", "[MultiDiameter][Cooling]")
{
    const DynamicPrintConfig config = reference_config();
    Print print;
    Model model;
    two_objects(print, model, config);
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);

    // Per layer change: time of the extrusions at their feed rates, and the tools extruding the objects.
    struct LayerTime { double extruding = 0.; std::set<int> object_tools; bool tower = false; };
    std::vector<LayerTime> layers;
    int         tool = -1;
    std::string feature;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        const std::string cmd(line.cmd());
        if (comment == " CHANGE_LAYER")
            layers.emplace_back();
        else if (comment.find(" FEATURE: ") == 0)
            feature = comment.substr(10);
        if (cmd.size() > 1 && cmd.size() < 4 && cmd.front() == 'T' && std::isdigit(cmd[1]))
            tool = std::stoi(cmd.substr(1));
        if (layers.empty() || feature == "Custom" || ! line.cmd_is("G1") || ! line.has_e() || line.e() <= 0. || line.dist_XY(self) < 1e-3)
            return;
        layers.back().extruding += line.dist_XY(self) / (line.new_F(self) / 60.);
        if (feature == "Prime tower")
            layers.back().tower = true;
        else
            layers.back().object_tools.insert(tool);
    });

    // The sparse layers of the cubes between 4 and 16 mm: 20 grid layers each in a period of 0.6 mm, two printed by the
    // 0.4 nozzle alone, one by the 0.6 nozzle alone and one by both.
    REQUIRE(layers.size() == 200);
    int checked[2] = {0, 0};
    for (size_t idx = 40; idx < 160; ++idx) {
        const LayerTime &layer = layers[idx];
        if (layer.object_tools.size() != 1 || ! layer.tower)
            continue;
        const int    filament = *layer.object_tools.begin();
        const double minimum  = print.config().slow_down_layer_time.get_at(filament);
        CAPTURE(idx, filament, layer.extruding);
        // Bambu Studio 2.9.2 extrudes for 3.41 s of the 4 s on the 0.4 nozzle and 4.92 s of the 6 s on the 0.6
        // nozzle, the rest are travels. Timing the cube without its tower stretched the cube alone to 4 s and 8 s.
        CHECK(layer.extruding < minimum);
        CHECK(layer.extruding > 0.75 * minimum);
        ++checked[filament];
    }
    CHECK(checked[0] == 40);
    CHECK(checked[1] == 20);
}

TEST_CASE("Multi diameter grid layers are layer changes as in Bambu Studio", "[MultiDiameter]")
{
    const bool tower = GENERATE(false, true);
    CAPTURE(tower);
    const DynamicPrintConfig config = reference_config({{"enable_prime_tower", tower ? "1" : "0"}});
    Print print;
    Model model;
    two_objects(print, model, config, 3.);
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);
    // 3 mm: 15 bands of 0.2 mm and 10 of 0.3 mm, 5 of them shared, and the tower foundation at 0.1 mm.
    CHECK(job.printed_z.size() == (tower ? 21 : 20));
    // Bambu Studio 2.9.2 emits a layer change for each of the 30 grid layers from the first to the last one
    // that takes part in a tool change. The empty first grid layer is only one when the tower prints on it
    // (its CLI: 200 layers for the 20 mm job with the tower, 199 without).
    CHECK(job.layer_changes == (tower ? 30 : 29));
    CHECK(gcode.find("; total layer number: " + std::to_string(job.layer_changes) + "\n") != std::string::npos);
}

// Writes the G-code next to the reference one, for the comparison with Bambu Studio's CLI output.
static void save_gcode(const std::string &name, const std::string &gcode)
{
    const auto path = std::filesystem::path(PROFILES_DIR).parent_path().parent_path() / "build" / name;
    std::ofstream output(path.string());
    if (output.is_open())
        output << gcode;
}

// Filament length a bead of this width and height takes per mm, for a 1.75 mm filament.
static double bead_e_per_mm(const Print &print, int tool, double width, double height)
{
    const double nozzle = nozzle_diameter_for_filament(print.config(), unsigned(tool + 1));
    return Flow(float(width), float(height), float(nozzle)).mm3_per_mm() * print.config().filament_flow_ratio.get_at(tool) /
           (0.25 * PI * 1.75 * 1.75);
}

TEST_CASE("Multi diameter brims are printed by the bed band of each object", "[MultiDiameter][Brim]")
{
    const bool tower = GENERATE(true, false);
    CAPTURE(tower);
    const DynamicPrintConfig config = reference_config({{"brim_type", "outer_only"}, {"enable_prime_tower", tower ? "1" : "0"}});
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    if (tower)
        save_gcode("multi_diameter_brim.gcode", gcode);
    const PrintedJob job = read_job(print, gcode);

    // As Bambu Studio 2.9.2: the 0.4 nozzle lays the brim of its cube at 0.2 mm, the top of its first band, 0.42 mm
    // wide and 0.2 mm tall; the 0.6 nozzle lays its own at 0.3 mm, 0.63 mm wide and 0.3 mm tall.
    REQUIRE(job.features.count("Brim") == 1);
    const auto &brims = job.features.at("Brim");
    REQUIRE(brims.size() == 2);
    for (const auto &[key, sum] : brims) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        CHECK(z == (tool == 0 ? 200 : 300));
        CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
        CHECK_THAT(height, Catch::Matchers::WithinAbs(tool == 0 ? 0.2 : 0.3, 1e-3));
        CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
    }
    CHECK(print.objects()[0]->object_brim_filament == 1);
    CHECK_THAT(print.objects()[0]->object_brim_print_z, Catch::Matchers::WithinAbs(0.2, 1e-6));
    CHECK(print.objects()[1]->object_brim_filament == 2);
    CHECK_THAT(print.objects()[1]->object_brim_print_z, Catch::Matchers::WithinAbs(0.3, 1e-6));
}

TEST_CASE("A multi diameter brim takes the filament Bambu Studio lays into it", "[MultiDiameter][Brim]")
{
    // One 20 mm cube with a 5 mm outer brim, sliced by Bambu Studio 2.9.2's CLI on each nozzle: 34.92 mm of filament
    // on the 0.4 nozzle (0.42 x 0.2 mm, at 0.2 mm), 52.38 mm on the 0.6 nozzle (0.63 x 0.3 mm, at 0.3 mm).
    const int filament = GENERATE(1, 2);
    CAPTURE(filament);
    const bool automatic = GENERATE(false, true);
    CAPTURE(automatic);
    const DynamicPrintConfig config = reference_config({{"brim_type", automatic ? "auto_brim" : "outer_only"}});
    // The GUI hands the automatic brim the fastest print speed.
    const double max_speed = Model::printSpeedMap.maxSpeed;
    Model::printSpeedMap.maxSpeed = 250.;
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(20.)}, print, model, config);
    model.objects.front()->config.set("extruder", filament);
    // A thin tall column gets an automatic brim, a cube does not.
    if (automatic)
        model.objects.front()->scale(Vec3d(0.15, 0.15, 2.));
    print.apply(model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);
    Model::printSpeedMap.maxSpeed = max_speed;
    if (! automatic)
        save_gcode("multi_diameter_brim_" + std::to_string(filament) + ".gcode", gcode);
    const PrintedJob  job   = read_job(print, gcode);
    REQUIRE(job.features.count("Brim") == 1);
    const auto &brims = job.features.at("Brim");
    REQUIRE(brims.size() == 1);
    const auto &[z, tool, width, height] = brims.begin()->first;
    CAPTURE(z, tool, width, height);
    // The automatic brim of the 0.6 nozzle is laid at 0.3 mm, two grid layers above the first one.
    CHECK(tool == filament - 1);
    CHECK(z == (filament == 1 ? 200 : 300));
    CHECK_THAT(width, Catch::Matchers::WithinAbs(filament == 1 ? 0.42 : 0.63, 1e-3));
    CHECK_THAT(height, Catch::Matchers::WithinAbs(filament == 1 ? 0.2 : 0.3, 1e-3));
    if (! automatic)
        CHECK_THAT(job.feature_e("Brim").at(tool), Catch::Matchers::WithinRel(filament == 1 ? 34.92 : 52.38, 0.02));
}

TEST_CASE("Multi diameter skirts are printed by a nozzle that can lay the step", "[MultiDiameter][Skirt]")
{
    const bool tower = GENERATE(true, false);
    CAPTURE(tower);
    const DynamicPrintConfig config = reference_config({{"skirt_loops", "2"}, {"enable_prime_tower", tower ? "1" : "0"}});
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    if (tower)
        save_gcode("multi_diameter_skirt.gcode", gcode);
    const PrintedJob job = read_job(print, gcode);

    // As Bambu Studio 2.9.2: the first grid step (0.1 mm) is too thin for both nozzles, so the skirt waits for
    // 0.2 mm, where the 0.4 nozzle prints it 0.42 mm wide and 0.2 mm tall.
    REQUIRE(job.features.count("Skirt") == 1);
    const auto &skirts = job.features.at("Skirt");
    REQUIRE(skirts.size() == 1);
    const auto &[z, tool, width, height] = skirts.begin()->first;
    CAPTURE(z, tool, width, height, skirts.begin()->second.first, skirts.begin()->second.second);
    CHECK(z == 200);
    CHECK(tool == 0);
    CHECK_THAT(width, Catch::Matchers::WithinAbs(0.42, 1e-3));
    CHECK_THAT(height, Catch::Matchers::WithinAbs(0.2, 1e-3));
    CHECK_THAT(skirts.begin()->second.second / skirts.begin()->second.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
}


TEST_CASE("A multi diameter skirt takes the filament Bambu Studio lays into it", "[MultiDiameter][Skirt]")
{
    // One 20 mm cube with two skirt loops and no tower, sliced by Bambu Studio 2.9.2's CLI on each nozzle: 5.82 mm
    // of filament on the 0.4 nozzle (0.42 x 0.2 mm, at 0.2 mm), 13.26 mm on the 0.6 nozzle (0.63 x 0.3 mm, at 0.3 mm).
    const int filament = GENERATE(1, 2);
    CAPTURE(filament);
    const DynamicPrintConfig config = reference_config({{"skirt_loops", "2"}, {"enable_prime_tower", "0"}});
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(20.)}, print, model, config);
    model.objects.front()->config.set("extruder", filament);
    print.apply(model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);
    save_gcode("multi_diameter_skirt_" + std::to_string(filament) + ".gcode", gcode);
    const PrintedJob  job   = read_job(print, gcode);
    REQUIRE(job.features.count("Skirt") == 1);
    const auto &skirts = job.features.at("Skirt");
    REQUIRE(skirts.size() == 1);
    const auto &[z, tool, width, height] = skirts.begin()->first;
    CAPTURE(z, tool, width, height);
    CHECK(tool == filament - 1);
    CHECK(z == (filament == 1 ? 200 : 300));
    CHECK_THAT(width, Catch::Matchers::WithinAbs(filament == 1 ? 0.42 : 0.63, 1e-3));
    CHECK_THAT(height, Catch::Matchers::WithinAbs(filament == 1 ? 0.2 : 0.3, 1e-3));
    CHECK_THAT(job.feature_e("Skirt").at(tool), Catch::Matchers::WithinRel(filament == 1 ? 5.82 : 13.26, 0.02));
}

TEST_CASE("A tall multi diameter skirt keeps the filament of the layer below", "[MultiDiameter][Skirt]")
{
    // Bambu Studio 2.9.2 prints the three skirt layers of the reference job at 0.2, 0.4 and 0.6 mm, each 0.2 mm
    // tall, all with the 0.4 nozzle that printed the first one, although the 0.6 nozzle also prints at 0.6 mm.
    const SkirtType type = GENERATE(stCombined, stPerObject);
    CAPTURE(int(type));
    DynamicPrintConfig config = reference_config({{"skirt_loops", "2"}, {"skirt_height", "3"}, {"enable_prime_tower", "0"}});
    config.option<ConfigOptionEnum<SkirtType>>("skirt_type", true)->value = type;
    Print print;
    Model model;
    two_objects(print, model, config);
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);
    REQUIRE(job.features.count("Skirt") == 1);
    std::map<int, std::set<int>> z_by_tool;
    for (const auto &[key, sum] : job.features.at("Skirt")) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        const double nozzle = tool == 0 ? 0.4 : 0.6;
        // Every skirt layer is as wide as its nozzle lays it and as tall as the step it closes.
        CHECK_THAT(width, Catch::Matchers::WithinAbs(1.05 * nozzle, 1e-3));
        CHECK(height >= adaptive_layer_height_range(nozzle).min_height - 1e-3);
        CHECK(height <= adaptive_layer_height_range(nozzle).max_height + 1e-3);
        CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        z_by_tool[tool].insert(z);
    }
    // The two cubes stand close enough to share one skirt also when it is laid per object: three layers, each
    // closed by the nozzle that printed the first one.
    REQUIRE(z_by_tool.size() == 1);
    CHECK(z_by_tool.at(0) == std::set<int>{200, 400, 600});
}

TEST_CASE("Each multi diameter filament leaves its first layer temperature after its own bed band", "[MultiDiameter][FirstLayer]")
{
    // The 0.2 nozzle rests on the bed with the first 0.1 mm grid layer, the 0.6 nozzle with the band that ends at 0.3 mm.
    DynamicPrintConfig config = p3c_config({"0.2", "0.6"});
    config.option<ConfigOptionInts>("nozzle_temperature_initial_layer", true)->values.assign(config.option<ConfigOptionInts>("nozzle_temperature")->size(), 235);
    config.option<ConfigOptionInts>("nozzle_temperature", true)->values.assign(config.option<ConfigOptionInts>("nozzle_temperature")->size(), 215);
    ConfigOptionString *change = config.option<ConfigOptionString>("change_filament_gcode");
    change->value = "; MD_TEMP z[layer_z] new[new_filament_temp] old[old_filament_temp]\n" + change->value;
    Print print;
    Model model;
    two_parts(print, model, config);
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);
    std::vector<std::string> changes;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);)
        if (line.rfind("; MD_TEMP ", 0) == 0)
            changes.emplace_back(line.substr(10));
    save_gcode("multi_diameter_first_layer_phase.gcode", gcode);
    REQUIRE(changes.size() > 2);
    // As Bambu Studio: at 0.3 mm the 0.6 nozzle prints its bed band at the first layer temperature, while the
    // 0.2 nozzle it replaces has left its own first layer behind at 0.1 mm.
    CHECK(changes[0] == "z0.3 new235 old215");
    // Back on the 0.2 nozzle at 0.3 mm or above: both print at their other-layer temperature... the 0.6 nozzle
    // only once the layer is above its band.
    CHECK(changes[1].find(" new215 ") != std::string::npos);
    for (size_t i = 2; i < changes.size(); ++i)
        CHECK(changes[i].find(" new215 old215") != std::string::npos);
    // The 0.2 nozzle leaves its first layer temperature at the second grid layer, before the 0.6 nozzle starts.
    const size_t cool = gcode.find("\nM104 S215");
    REQUIRE(cool != std::string::npos);
    CHECK(cool < gcode.find("; Z_HEIGHT: 0.3\n"));
    // The 0.6 nozzle prints its bed band at the first layer temperature: it is set again after the change at
    // 0.3 mm, and lowered at the layer change above the band.
    const size_t switched = gcode.find("\n; MD_TEMP z0.3");
    const size_t above  = gcode.find("; Z_HEIGHT: 0.4\n");
    const size_t hot    = gcode.find("\nM104 S235", switched);
    REQUIRE(hot != std::string::npos);
    CHECK(hot < above);
    CHECK(gcode.find("\nM104 S215", switched) > hot);
    CHECK(gcode.find("\nM104 S215", hot) < gcode.find("\n; MD_TEMP z0.4"));
}

// A T standing on its stem: a 10 x 20 x 10 mm stem carrying a 30 x 20 x 4 mm beam that overhangs 10 mm on both sides.
static TriangleMesh t_shape()
{
    const double profile[8][2] = {{10, 0}, {20, 0}, {20, 10}, {30, 10}, {30, 14}, {0, 14}, {0, 10}, {10, 10}};
    const int    caps[6][3]    = {{0, 1, 2}, {0, 2, 7}, {4, 5, 6}, {4, 6, 7}, {4, 7, 2}, {4, 2, 3}};
    indexed_triangle_set its;
    for (const double y : {0., 20.})
        for (const auto &point : profile)
            its.vertices.emplace_back(float(point[0]), float(y), float(point[1]));
    for (const auto &cap : caps) {
        its.indices.emplace_back(cap[0], cap[1], cap[2]);
        its.indices.emplace_back(cap[0] + 8, cap[2] + 8, cap[1] + 8);
    }
    for (int i = 0; i < 8; ++i) {
        const int j = (i + 1) % 8;
        its.indices.emplace_back(i, i + 8, j + 8);
        its.indices.emplace_back(i, j + 8, j);
    }
    return TriangleMesh(std::move(its));
}

// Two T shapes as two objects, the first printed by filament 1 (0.4 nozzle) and the second by filament 2 (0.6 nozzle).
// They are moved apart, so that the support flanges on the bed do not meet.
// With enforcers a support enforcer as large as the object marks the overhangs for the manual support types.
static void two_overhangs(Print &print, Model &model, const DynamicPrintConfig &config, bool enforcers = false,
                          std::vector<TriangleMesh> meshes = {})
{
    print.is_BBL_printer() = true;
    if (meshes.empty())
        meshes = {t_shape(), t_shape()};
    Test::init_print(std::move(meshes), print, model, config);
    model.objects.back()->config.set("extruder", 2);
    if (enforcers)
        for (ModelObject *object : model.objects) {
            ModelVolume *enforcer = object->add_volume(make_cube(30., 20., 14.), ModelVolumeType::SUPPORT_ENFORCER);
            enforcer->set_offset(object->volumes.front()->get_offset());
        }
    // On the bed, as the organic tree clips its supports to it.
    for (ModelObject *object : model.objects) {
        ModelInstance *instance = object->instances.front();
        instance->set_offset(instance->get_offset() + Vec3d(100., object == model.objects.back() ? 80. : 120., 0.));
    }
    print.apply(model, config);
    print.set_status_silent();
}

// Extruded filament length of all support features, and the heights carrying a support interface.
struct PrintedSupport
{
    double        filament = 0.;
    std::set<int> interface_z;
    int           top_z = 0;
};

static PrintedSupport printed_support(const PrintedJob &job)
{
    PrintedSupport out;
    for (const char *feature : {"Support", "Support interface", "Support transition"})
        if (auto it = job.features.find(feature); it != job.features.end())
            for (const auto &[key, sum] : it->second) {
                out.filament += sum.second;
                out.top_z = std::max(out.top_z, std::get<0>(key));
                if (std::string(feature) == "Support interface")
                    out.interface_z.insert(std::get<0>(key));
            }
    return out;
}

// Where two G-codes part, for the message of a failed comparison: how many lines differ, and the
// first few of them with the layer and feature they sit in.
static std::string first_differences(const std::string &left, const std::string &right, size_t shown = 8)
{
    std::istringstream in_left(left), in_right(right);
    std::string        line_left, line_right, section, out;
    size_t             differing = 0;
    for (size_t line = 1;; ++line) {
        const bool has_left = bool(std::getline(in_left, line_left)), has_right = bool(std::getline(in_right, line_right));
        if (!has_left && !has_right)
            break;
        if (has_left != has_right || line_left != line_right) {
            if (++differing <= shown)
                out += "\n  line " + std::to_string(line) + " after [" + section + "]: \"" + (has_left ? line_left : "<end>") + "\" and \"" +
                       (has_right ? line_right : "<end>") + "\"";
        }
        if (line_left.find("; Z_HEIGHT") == 0)
            section = line_left;
        else if (line_left.find("; FEATURE") == 0)
            section = section.substr(0, section.find(" /")) + " / " + line_left;
    }
    return differing == 0 ? std::string() : std::to_string(differing) + " lines differ:" + out;
}

TEST_CASE("Multi diameter support gaps set on the project replace the per nozzle gaps", "[MultiDiameter][Support]")
{
    const std::string type = GENERATE(std::string("normal(auto)"), std::string("tree(auto)"));
    CAPTURE(type);
    auto slice = [](const DynamicPrintConfig &config, Print &print, Model &model) {
        two_overhangs(print, model, config);
        const StringObjectException error = print.validate();
        CAPTURE(error.string);
        REQUIRE(error.string.empty());
        return Test::gcode(print);
    };
    const DynamicPrintConfig auto_config = reference_config({{"enable_support", "1"}, {"support_type", type}});
    // Bambu Studio: -1 is auto, the default of a project.
    REQUIRE(project_support_z_distance(auto_config, "support_top_z_distance") < 0.);
    REQUIRE(project_support_z_distance(auto_config, "support_bottom_z_distance") < 0.);
    Print auto_print;
    Model auto_model;
    const std::string auto_gcode = slice(auto_config, auto_print, auto_model);
    for (const PrintObject *object : auto_print.objects()) {
        CHECK_FALSE(object->support_top_z_fixed());
        CHECK_THAT(object->config().support_top_z_distance.value, Catch::Matchers::WithinAbs(0.2, 1e-6));
    }

    DynamicPrintConfig user_config = auto_config;
    user_config.set_deserialize_strict({{"project_support_top_z_distance", "0.3"}, {"project_support_bottom_z_distance", "0.25"}});
    Print user_print;
    Model user_model;
    const std::string user_gcode = slice(user_config, user_print, user_model);
    for (const PrintObject *object : user_print.objects()) {
        // The user's gap, whatever nozzle prints the support, and the support generators keep it.
        CHECK(object->support_top_z_fixed());
        CHECK_THAT(object->config().support_top_z_distance.value, Catch::Matchers::WithinAbs(0.3, 1e-6));
        CHECK_THAT(object->config().support_bottom_z_distance.value, Catch::Matchers::WithinAbs(0.25, 1e-6));
        CHECK_THAT(object->slicing_parameters().gap_support_object, Catch::Matchers::WithinAbs(0.3, 1e-6));
    }
    // The moves, not the config block, which lists the project gaps.
    auto moves = [](const std::string &gcode) {
        const size_t begin = gcode.find("; CONFIG_BLOCK_START"), end = gcode.find("; CONFIG_BLOCK_END");
        return comparable_gcode(begin == std::string::npos || end == std::string::npos ? gcode : gcode.substr(0, begin) + gcode.substr(end));
    };
    const bool user_gap_changes_gcode = moves(user_gcode) != moves(auto_gcode);
    CHECK(user_gap_changes_gcode);

    // Back to auto on the same print slices like a fresh auto print.
    user_print.apply(user_model, auto_config);
    REQUIRE(user_print.validate().string.empty());
    const std::string back_gcode = Test::gcode(user_print);
    for (const PrintObject *object : user_print.objects())
        CHECK_FALSE(object->support_top_z_fixed());
    const bool back_to_auto = comparable_gcode(back_gcode) == comparable_gcode(auto_gcode);
    {
        INFO(first_differences(comparable_gcode(back_gcode), comparable_gcode(auto_gcode)));
        CHECK(back_to_auto);
    }

    // Single-diameter mode keeps the gaps of the preset: the project gaps are ignored and the G-code is unchanged.
    DynamicPrintConfig single_config = reference_config({{"enable_support", "1"}, {"support_type", type}}, {"0.4", "0.4"}, false);
    Print single_print;
    Model single_model;
    const std::string single_gcode = slice(single_config, single_print, single_model);
    single_config.set_deserialize_strict({{"project_support_top_z_distance", "0.3"}, {"project_support_bottom_z_distance", "0.25"}});
    Print single_user_print;
    Model single_user_model;
    const std::string single_user_gcode = slice(single_config, single_user_print, single_user_model);
    for (const PrintObject *object : single_user_print.objects())
        CHECK_FALSE(object->support_top_z_fixed());
    const bool single_unchanged = comparable_gcode(single_user_gcode) == comparable_gcode(single_gcode);
    CHECK(single_unchanged);
}

TEST_CASE("Multi diameter normal supports are laid in the slabs of the nozzle printing them", "[MultiDiameter][Support]")
{
    const bool        tower = GENERATE(true, false);
    const std::string style = GENERATE(std::string("default"), std::string("snug"));
    const std::string type  = GENERATE(std::string("normal(auto)"), std::string("normal(manual)"));
    CAPTURE(tower, style, type);
    // Bambu Studio's P3C process lays the first layer 0.42 mm wide in multi-diameter mode: the print replaces the
    // 0.5 mm of the preset, also for the supports.
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", type},
        {"support_style", style}, {"enable_prime_tower", tower ? "1" : "0"}});
    Print print;
    Model model;
    two_overhangs(print, model, config, type == "normal(manual)");
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    if (type == "normal(auto)")
        save_gcode("multi_diameter_support_normal_" + style + (tower ? "_tower" : "") + ".gcode", gcode);
    const PrintedJob job = read_job(print, gcode);
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);

    // The gaps follow multi_nozzle_rules.json: 0.2 mm under the overhang, which starts at 10 mm.
    for (const PrintObject *object : print.objects()) {
        CHECK_THAT(object->config().support_top_z_distance.value, Catch::Matchers::WithinAbs(0.2, 1e-6));
        CHECK_THAT(object->slicing_parameters().gap_support_object, Catch::Matchers::WithinAbs(0.2, 1e-6));
    }
    const PrintedSupport support = printed_support(job);
    CHECK(support.top_z == 9800);
    CAPTURE(support.filament);
    if (tower) {
        // With a prime tower the supports are synchronized with the 0.1 mm grid, which neither nozzle prints
        // well. As Bambu Studio 2.9.2 the support base is merged into the slabs of the nozzle of its object:
        // 0.42 x 0.2 mm on the 0.4 nozzle, 0.63 x 0.3 mm on the 0.6 nozzle, the first one down to the bed.
        for (const auto &[key, sum] : job.features.at("Support")) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(z, tool, width, height);
            CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
            // The dense transition layer below the interface layers stays one grid layer thin, and so does the base
            // beside it and below it, up to the last full slab.
            if (tool == 0 && z > 9300 && z <= 9600 && std::abs(height - 0.1) < 1e-3)
                continue;
            CHECK_THAT(height, Catch::Matchers::WithinAbs(tool == 0 ? 0.2 : 0.3, 1e-3));
            CHECK(z % (tool == 0 ? 200 : 300) == 0);
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        }
        // Two interface layers under each overhang as in Bambu Studio: at 9.7 and 9.8 mm for the 0.6 object,
        // merged into one 0.2 mm slab at 9.8 mm for the 0.4 object.
        CHECK(support.interface_z == std::set<int>{9700, 9800});
        std::set<double> interface_heights;
        for (const auto &[key, sum] : job.features.at("Support interface"))
            interface_heights.insert(std::get<3>(key));
        CHECK(interface_heights == std::set<double>{0.1, 0.2});
        // Bambu Studio 2.9.2 lays 1122.48 mm of filament into the supports of this plate, 804.05 mm with snug ones.
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(style == "default" ? 1122.48 : 804.05, 0.003));
        // The dense layer of the support base flow below the interface layers, 0.1 mm thin at 9.6 mm.
        REQUIRE(job.features.count("Support transition") == 1);
        for (const auto &[key, sum] : job.features.at("Support transition")) {
            CHECK(std::get<0>(key) == 9600);
            CHECK(std::get<1>(key) == 0);
            CHECK_THAT(std::get<2>(key), Catch::Matchers::WithinAbs(0.42, 1e-3));
            CHECK_THAT(std::get<3>(key), Catch::Matchers::WithinAbs(0.1, 1e-3));
        }
    } else {
        // Without a tower the support layers are independent of the object ones: 0.139 mm layers that both
        // nozzles print, as in Bambu Studio.
        for (const auto &[key, sum] : job.features.at("Support")) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(z, tool, width, height);
            CHECK_THAT(width, Catch::Matchers::WithinAbs(0.42, 1e-3));
            CHECK((z == 100 || std::abs(height - 0.139) < 1e-3));
        }
        CHECK(support.interface_z == std::set<int>{9661, 9800});
        // Bambu Studio 2.9.2: 968.23 mm, 722.8 mm with snug supports.
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(style == "default" ? 968.23 : 722.8, 0.03));
    }
}

// Bambu Studio 2.9.2 prints everything on the bed but the bottom surface at initial_layer_speed: its P3C G-code lays
// the first support layer at F3000 (50 mm/s), in single-diameter and in multi-diameter mode. Orca's other printers
// print the supports of the first layer at initial_layer_infill_speed (105 mm/s on the P3C presets).
TEST_CASE("Rack printers lay the first layer of supports at the first layer speed", "[MultiDiameter][Support]")
{
    const bool multi = GENERATE(false, true);
    CAPTURE(multi);
    DynamicPrintConfig config = multi ? reference_config({{"enable_prime_tower", "0"}}) : p3c_config({"0.6"}, false);
    config.set_deserialize_strict({{"enable_support", "1"}, {"support_type", "normal(auto)"}});
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);

    const double first_layer_speed = print.config().initial_layer_speed.get_at(0);
    REQUIRE(first_layer_speed < print.config().initial_layer_infill_speed.get_at(0));
    REQUIRE(first_layer_speed < print.objects().front()->config().support_speed.get_at(0));
    std::string feature;
    int         on_bed = 0, above = 0;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" FEATURE: ") == 0)
            feature = comment.substr(10);
        if (feature != "Support" || ! line.cmd_is("G1") || ! line.has_e() || line.e() <= 0. || line.dist_XY(self) < 1.)
            return;
        // The first support layer ends at the first layer height, or below it on the layer grid of multi-diameter mode.
        if (self.z() < print.config().initial_layer_print_height.value + EPSILON) {
            CHECK_THAT(line.new_F(self) / 60., Catch::Matchers::WithinAbs(first_layer_speed, 0.5));
            ++on_bed;
        } else {
            if (line.new_F(self) / 60. > first_layer_speed + 0.5)
                ++above;
        }
    });
    CHECK(on_bed > 0);
    CHECK(above > 0);
}

TEST_CASE("Multi diameter organic tree supports are laid in the slabs of the nozzle printing them", "[MultiDiameter][Support]")
{
    const bool        tower = GENERATE(true, false);
    const std::string type  = GENERATE(std::string("tree(auto)"), std::string("tree(manual)"));
    // Chosen: the default tree style of the mode is tree hybrid, as in Bambu Studio.
    const std::string style = "organic";
    CAPTURE(tower, type, style);
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", type}, {"support_style", style},
        {"enable_prime_tower", tower ? "1" : "0"}});
    Print print;
    Model model;
    two_overhangs(print, model, config, type == "tree(manual)");
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    if (type == "tree(auto)")
        save_gcode(std::string("multi_diameter_support_organic") + (tower ? "_tower" : "") + ".gcode", gcode);
    const PrintedJob job = read_job(print, gcode);
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);

    // The organic tree grows on the object layers, the 0.1 mm grid here, with or without a prime tower. As in
    // Bambu Studio 2.9.2 the branches are merged into the slabs of the nozzle of their object: 0.42 x 0.2 mm on
    // the 0.4 nozzle and 0.63 x 0.3 mm on the 0.6 nozzle.
    for (const auto &[key, sum] : job.features.at("Support")) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
        CHECK_THAT(height, Catch::Matchers::WithinAbs(tool == 0 ? 0.2 : 0.3, 1e-3));
        CHECK(z % (tool == 0 ? 200 : 300) == 0);
        CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
    }
    // 0.2 mm under the overhang at 10 mm, as Bambu Studio.
    const PrintedSupport support = printed_support(job);
    CHECK(support.top_z == 9800);
    // As in Bambu Studio 2.9.2 the branch tips under the interface are a partial interface layer of their own,
    // merged into the slab of their nozzle that ends at 9.6 mm.
    CHECK(support.interface_z == std::set<int>{9600, 9700, 9800});
    // A rack printer grows the organic tree of Bambu Studio 2.9.2, with its overhang detection, its roof line
    // direction and its limited reach when merging branches: 736 mm of filament, where Bambu Studio lays
    // 726 mm into its organic trees and 1108 mm into the hybrid trees it defaults to on this plate.
    // An enforcer grows more branches.
    CAPTURE(support.filament);
    if (type == "tree(auto)")
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(726., 0.03));
}

// Bambu Studio 2.9.2 grows the organic trees of the P3C differently from this slicer's other printers: the trunks do
// not flare out towards the bed but stand on a foot sliced into their first layers, the branch tips under the
// interface are a partial interface layer of their own, and a single wall is anchored by a twelfth of its length.
TEST_CASE("Rack printers grow the organic tree supports of Bambu Studio", "[MultiDiameter][Support][Rack]")
{
    const bool rack = GENERATE(true, false);
    CAPTURE(rack);
    DynamicPrintConfig config = p3c_config({"0.6"}, false);
    config.set_deserialize_strict({{"enable_support", "1"}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"handle_hotend_as_extruder", rack ? "1" : "0"}});
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const PrintedJob     job     = read_job(print, Test::gcode(print));
    const PrintedSupport support = printed_support(job);
    REQUIRE(job.features.count("Support") == 1);

    // Filament of the tree per layer.
    std::map<int, double> base;
    for (const auto &[key, sum] : job.features.at("Support"))
        base[std::get<0>(key)] += sum.second;
    REQUIRE(base.count(300) == 1);
    REQUIRE(base.count(600) == 1);
    REQUIRE(base.count(3000) == 1);
    CAPTURE(base[300], base[600], base[3000], support.filament);
    CHECK(support.top_z == 9600);
    if (rack) {
        // The trunks are as thin above the bed as 3 mm up, and stand on a foot in the first layer.
        // (Branches merge on the way down only within the reach of Bambu Studio, so a few more trunks start.)
        CHECK(base[600] < 2. * base[3000]);
        CHECK(base[300] > 5. * base[600]);
        // Two interface layers. As in Bambu Studio 2.9.2 the branch tips below them are plain support at this
        // layer height, see the test of the tip layer below.
        CHECK(support.interface_z == std::set<int>{9300, 9600});
        // On the T model of the parity runs Bambu Studio 2.9.2 lays 306.9 mm (0.4 nozzle, 0.2 mm) where this tree
        // takes 308.8 mm, and 361.2 mm (0.6 nozzle, 0.3 mm) where this tree takes 364.9 mm. Before the merge reach
        // of Bambu Studio was ported this tree took 88.3 mm here and 291.1 mm on the T model.
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(96.06, 0.03));
    } else {
        // This slicer's own tree flares out towards the bed and takes a third more filament.
        CHECK(base[600] > 2. * base[3000]);
        CHECK(support.interface_z == std::set<int>{9300, 9600});
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(118.01, 0.03));
    }
}

TEST_CASE("Rack printers print the tips of an organic tree as interface only where Bambu Studio does", "[MultiDiameter][Support][Rack]")
{
    // Measured on Bambu Studio 2.9.2 with the T model: the layer of branch tips right below the two interface layers
    // is a partial interface layer with the default 0.8 mm tip diameter at 0.05, 0.08, 0.1 and 0.2 mm layers, and
    // plain support at 0.12, 0.16, 0.24, 0.28 and 0.3 mm layers and with tip diameters of 0.4, 0.6, 1, 1.2 and 1.6 mm.
    struct Case { const char *layer_height; const char *tip_diameter; size_t interface_layers; };
    const Case test = GENERATE(
        Case{"0.2",  "0.8", 3},
        Case{"0.1",  "0.8", 3},
        Case{"0.16", "0.8", 2},
        Case{"0.12", "0.8", 2},
        Case{"0.2",  "1",   2},
        Case{"0.2",  "1.2", 2});
    CAPTURE(test.layer_height, test.tip_diameter);
    DynamicPrintConfig config = p3c_config({"0.4"}, false);
    config.set_deserialize_strict({{"enable_support", "1"}, {"support_type", "tree(auto)"}, {"support_style", "organic"},
        {"layer_height", test.layer_height}, {"tree_support_tip_diameter", test.tip_diameter}});
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const PrintedSupport support = printed_support(read_job(print, Test::gcode(print)));
    // The two interface layers, and the tips where they are one more.
    CHECK(support.interface_z.size() == test.interface_layers);
    REQUIRE(! support.interface_z.empty());
    CHECK(*support.interface_z.rbegin() == support.top_z);
}

TEST_CASE("A hotend rack printer is sliced on the coordinate grid of Bambu Studio", "[MultiDiameter][Support][Rack][Grid]")
{
    // The factor of a rack printer is the 1e-5 of Bambu Studio whatever the current one is; other printers keep theirs.
    DynamicPrintConfig rack_printer = reference_config({}, {"0.4"}, false);
    REQUIRE(rack_printer.opt_bool("handle_hotend_as_extruder"));
    DynamicPrintConfig other_printer = rack_printer;
    other_printer.set_deserialize_strict({{"handle_hotend_as_extruder", "0"}});
    for (const double current : {SCALING_FACTOR_INTERNAL, SCALING_FACTOR_INTERNAL_LARGE_PRINTER}) {
        CHECK(printer_scaling_factor(rack_printer, current) == SCALING_FACTOR_INTERNAL_LARGE_PRINTER);
        CHECK(printer_scaling_factor(other_printer, current) == current);
    }
    CHECK(printer_scaling_factor(DynamicPrintConfig(), SCALING_FACTOR_INTERNAL) == SCALING_FACTOR_INTERNAL);

    // Support filament of Bambu Studio 2.9.2 under the T shape on a P3C with Bambu PLA Basic, in mm. The trees take
    // discrete decisions (branch merges, wall counts) that fall differently on the 1 nm grid: there the strong tree
    // takes 351.0 mm at 0.12 mm layers and 357.0 mm at 0.1 mm, the organic tree 310.3 mm at 0.16 mm and 368.9 mm
    // with the 0.6 nozzle.
    struct Case { std::string nozzle; std::string layer_height; std::string style; double bambu_studio; double tolerance; };
    const Case test_case = GENERATE(
        Case{"0.4", "0.12", "tree_strong", 337.93, 0.003},
        Case{"0.4", "0.1",  "tree_strong", 374.76, 0.003},
        Case{"0.4", "0.2",  "tree_strong", 333.59, 0.003},
        Case{"0.4", "0.2",  "organic",     306.92, 0.005},
        Case{"0.4", "0.16", "organic",     317.34, 0.005},
        Case{"0.6", "0.3",  "organic",     361.19, 0.005});
    CAPTURE(test_case.nozzle, test_case.layer_height, test_case.style);
    // The 0.4 nozzle with its 0.20mm Standard process, the 0.6 nozzle with its 0.30mm Standard one.
    DynamicPrintConfig config = test_case.nozzle == "0.4" ? reference_config({}, {"0.4"}, false) : p3c_config({"0.6"}, false);
    config.set_deserialize_strict({{"enable_support", "1"}, {"support_type", "tree(auto)"}, {"support_style", test_case.style},
        {"layer_height", test_case.layer_height}});
    const double before = SCALING_FACTOR;
    {
        const ScalingFactorScope scaling_factor(printer_scaling_factor(config, SCALING_FACTOR));
        REQUIRE(SCALING_FACTOR == SCALING_FACTOR_INTERNAL_LARGE_PRINTER);
        Print print;
        Model model;
        print.is_BBL_printer() = true;
        Test::init_print({t_shape()}, print, model, config);
        ModelInstance *instance = model.objects.front()->instances.front();
        instance->set_offset(instance->get_offset() + Vec3d(100., 100., 0.));
        print.apply(model, config);
        print.set_status_silent();
        const StringObjectException error = print.validate();
        CAPTURE(error.string);
        REQUIRE(error.string.empty());
        const PrintedJob job = read_job(print, Test::gcode(print));
        CHECK_THAT(printed_support(job).filament, Catch::Matchers::WithinRel(test_case.bambu_studio, test_case.tolerance));
        // The object itself does not depend on the grid: 14 mm of T shape.
        CHECK(job.features.count("Outer wall") == 1);
    }
    CHECK(SCALING_FACTOR == before);
}

TEST_CASE("Multi diameter tree slim, strong and hybrid supports are laid in the slabs of the nozzle printing them", "[MultiDiameter][Support]")
{
    // Tree hybrid is the default tree style of the mode, as in Bambu Studio.
    struct Case { std::string style; bool tower; std::string type; };
    const Case test_case = GENERATE(Case{"default", true, "tree(auto)"}, Case{"default", false, "tree(auto)"},
        Case{"default", true, "tree(manual)"}, Case{"tree_hybrid", true, "tree(auto)"}, Case{"tree_slim", true, "tree(auto)"},
        Case{"tree_strong", true, "tree(auto)"});
    const std::string &style = test_case.style;
    const bool         tower = test_case.tower;
    const std::string &type  = test_case.type;
    CAPTURE(style, tower, type);
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", type}, {"support_style", style},
        {"support_interface_top_layers", "2"}, {"enable_prime_tower", tower ? "1" : "0"}, {"wipe_tower_x", "178"}, {"wipe_tower_y", "15"}});
    Print print;
    Model model;
    two_overhangs(print, model, config, type == "tree(manual)");
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    if (type == "tree(auto)" && tower)
        save_gcode("multi_diameter_support_" + (style == "default" ? std::string("tree_default") : style) + ".gcode", gcode);
    const PrintedJob job = read_job(print, gcode);
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);
    REQUIRE(job.features.count("Support transition") == 1);

    // The support layers follow the slabs of the nozzle of their object, as in Bambu Studio 2.9.2: 0.42 x 0.2 mm on
    // the 0.4 nozzle and 0.63 x 0.3 mm on the 0.6 nozzle, the base and the two dense layers under the interface alike.
    std::map<int, std::set<int>> transition_z;
    for (const char *feature : {"Support", "Support transition"})
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            // Without a prime tower the supports are not synchronized with the object layers, as in Bambu Studio.
            if (tower) {
                CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
                CHECK_THAT(height, Catch::Matchers::WithinAbs(tool == 0 ? 0.2 : 0.3, 1e-3));
                CHECK(z % (tool == 0 ? 200 : 300) == 0);
            }
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
            if (std::string(feature) == "Support transition")
                transition_z[tool].insert(z);
        }
    // The transition layers are extruded for the nozzle of the interface above them. Bambu Studio 2.9.2 hands the
    // one at 9.0 mm of the object on the 0.6 nozzle to the 0.4 nozzle; here the 0.6 nozzle prints it.
    if (tower) {
        CHECK(transition_z[0] == std::set<int>{9200, 9400});
        CHECK(transition_z[1] == std::set<int>{9000, 9300});
    }

    // The object on the 0.4 nozzle starts its overhang at 10 mm and the one on the 0.6 nozzle with the band from
    // 9.9 mm on. Each support ends 0.2 mm below, with two interface layers: 9.8 and 9.6 mm on the 0.4 nozzle, and on
    // the 0.6 nozzle the slab up to 9.6 mm and the 0.1 mm left up to 9.7 mm, which that nozzle lays at the default
    // line width as in Bambu Studio.
    std::map<int, std::map<int, std::pair<double, double>>> interface_layers;
    for (const auto &[key, sum] : job.features.at("Support interface")) {
        const auto &[z, tool, width, height] = key;
        interface_layers[tool][z] = {width, height};
        CAPTURE(z, tool, width, height);
        CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
    }
    if (tower) {
        REQUIRE(interface_layers[0].size() == 2);
        REQUIRE(interface_layers[1].size() == 2);
        for (int z : {9600, 9800}) {
            REQUIRE(interface_layers[0].count(z) == 1);
            CHECK_THAT(interface_layers[0][z].first, Catch::Matchers::WithinAbs(0.42, 1e-3));
            CHECK_THAT(interface_layers[0][z].second, Catch::Matchers::WithinAbs(0.2, 1e-3));
        }
        REQUIRE(interface_layers[1].count(9600) == 1);
        CHECK_THAT(interface_layers[1][9600].first, Catch::Matchers::WithinAbs(0.63, 1e-3));
        CHECK_THAT(interface_layers[1][9600].second, Catch::Matchers::WithinAbs(0.3, 1e-3));
        if (type == "tree(manual)") {
            // The enforcer marks the overhang on the layer at 10 mm, which the generator of Bambu Studio supports up to
            // 9.8 mm with 0.2 mm of interface from the 0.6 nozzle.
            REQUIRE(interface_layers[1].count(9800) == 1);
            CHECK_THAT(interface_layers[1][9800].first, Catch::Matchers::WithinAbs(0.63, 1e-3));
            CHECK_THAT(interface_layers[1][9800].second, Catch::Matchers::WithinAbs(0.2, 1e-3));
        } else {
            REQUIRE(interface_layers[1].count(9700) == 1);
            CHECK_THAT(interface_layers[1][9700].first, Catch::Matchers::WithinAbs(0.42, 1e-3));
            CHECK_THAT(interface_layers[1][9700].second, Catch::Matchers::WithinAbs(0.1, 1e-3));
        }
    }

    // The trees are the ones of Bambu Studio 2.9.2, which lays 1107.7 mm of filament into its hybrid trees on this
    // plate, 704.1 mm into the slim and 739.6 mm into the strong ones, and 1087.0 mm into the hybrid ones without a
    // prime tower. The strong trees end up 3 % lighter here: their branches drift apart on other near ties of the
    // node distances, which this slicer resolves on a ten times finer coordinate grid.
    const PrintedSupport support = printed_support(job);
    CAPTURE(support.filament);
    if (type == "tree(auto)") {
        const double expected = style == "tree_slim" ? 704.1 : style == "tree_strong" ? 739.6 : tower ? 1107.7 : 1087.0;
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(expected, style == "tree_strong" ? 0.05 : 0.01));
    }
}

// Support extrusions of a G-code: the arcs among them.
static int support_arcs(const std::string &gcode)
{
    std::istringstream in(gcode);
    bool               in_support = false;
    int                arcs       = 0;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("; FEATURE: ", 0) == 0)
            in_support = line.rfind("; FEATURE: Support", 0) == 0;
        else if (in_support && (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0))
            ++arcs;
    }
    return arcs;
}

TEST_CASE("Rack printers build tree slim, strong and hybrid supports as Bambu Studio", "[MultiDiameter][Support][TreeBS]")
{
    // Support filament of Bambu Studio 2.9.2 under the T shape on a P3C with a 0.4 nozzle and Bambu PLA Basic, in mm.
    struct Case { std::string style; double bambu_studio; double tolerance; };
    const Case test_case = GENERATE(Case{"tree_hybrid", 495.67, 0.003}, Case{"tree_strong", 333.58, 0.003}, Case{"tree_slim", 348.18, 0.02});
    CAPTURE(test_case.style);
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "tree(auto)"},
        {"support_style", test_case.style}}, {"0.4"}, false);
    REQUIRE(config.opt_bool("handle_hotend_as_extruder"));
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    ModelInstance *instance = model.objects.front()->instances.front();
    instance->set_offset(instance->get_offset() + Vec3d(100., 100., 0.));
    print.apply(model, config);
    print.set_status_silent();
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);
    REQUIRE(job.features.count("Support transition") == 1);
    for (const char *feature : {"Support", "Support transition", "Support interface"})
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        }
    // The same contacts and branches as Bambu Studio: 36 contacts under the two overhangs, which only come out when
    // close contacts are merged on the coordinate grid of Bambu Studio.
    const PrintedSupport support = printed_support(job);
    CHECK_THAT(support.filament, Catch::Matchers::WithinRel(test_case.bambu_studio, test_case.tolerance));
    CHECK(support.top_z == 9800);
    // Bambu Studio fits arcs to its supports, whether arc fitting is enabled or not.
    REQUIRE(config.option("enable_arc_fitting")->serialize() == "disabled");
    CHECK(support_arcs(gcode) > 0);
    CHECK(gcode.find("\nG2 ") != std::string::npos);
}

TEST_CASE("Rack printers build grid and snug supports as Bambu Studio", "[MultiDiameter][Support][NormalBS]")
{
    // Support filament of Bambu Studio 2.9.2 under the T shape on a P3C with a 0.4 nozzle and Bambu PLA Basic, in mm:
    // the whole support, the dense "Support transition" layer below the interface and the two interface layers.
    struct Case { std::string style; double bambu_studio; double transition; double interface; };
    const Case test_case = GENERATE(Case{"default", 496.62, 29.78, 53.42}, Case{"snug", 371.45, 19.49, 37.99});
    const bool rack = GENERATE(true, false);
    CAPTURE(test_case.style, rack);
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "normal(auto)"},
        {"support_style", test_case.style}, {"handle_hotend_as_extruder", rack ? "1" : "0"}}, {"0.4"}, false);
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    ModelInstance *instance = model.objects.front()->instances.front();
    instance->set_offset(instance->get_offset() + Vec3d(100., 100., 0.));
    print.apply(model, config);
    print.set_status_silent();
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const PrintedJob job = read_job(print, Test::gcode(print));
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);
    if (! rack) {
        // Other printers keep the sparse base right below the interface layers.
        CHECK(job.features.count("Support transition") == 0);
        return;
    }
    REQUIRE(job.features.count("Support transition") == 1);
    auto feature_sum = [&job](const char *feature) {
        std::map<int, double> by_z;
        for (const auto &[key, sum] : job.features.at(feature))
            by_z[std::get<0>(key)] += sum.second;
        return by_z;
    };
    const std::map<int, double> transition = feature_sum("Support transition");
    const std::map<int, double> interface  = feature_sum("Support interface");
    // One transition layer of the support base flow, right below the two interface layers.
    REQUIRE(transition.size() == 1);
    REQUIRE(interface.size() == 2);
    CHECK(transition.begin()->first < interface.begin()->first);
    CHECK(feature_sum("Support").rbegin()->first < transition.begin()->first);
    CHECK_THAT(transition.begin()->second, Catch::Matchers::WithinRel(test_case.transition, 0.01));
    CHECK_THAT(interface.begin()->second + interface.rbegin()->second, Catch::Matchers::WithinRel(test_case.interface, 0.01));
    CHECK_THAT(printed_support(job).filament, Catch::Matchers::WithinRel(test_case.bambu_studio, 0.003));
}

TEST_CASE("Rack printers keep an automatic support base off the support interface filament", "[MultiDiameter][Support][NormalBS]")
{
    // The supported object prints with the interface filament and there is no prime tower: Bambu Studio 2.9.2 still
    // hands the support base and its transition layer to the other filament of the plate, other printers print them
    // with the active one.
    const bool rack = GENERATE(true, false);
    CAPTURE(rack);
    DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "normal(auto)"},
        {"support_interface_filament", "2"}, {"enable_prime_tower", "0"},
        {"handle_hotend_as_extruder", rack ? "1" : "0"}}, {"0.4", "0.4"}, false);
    Print print;
    Model model;
    // A 2 mm plate of filament 1 beside the T shape of filament 2: above it the layers only hold filament 2.
    two_overhangs(print, model, config, false, {make_cube(10., 10., 2.), t_shape()});
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const PrintedJob job = read_job(print, Test::gcode(print));
    auto tools = [&job](const char *feature) {
        std::set<int> out;
        if (auto it = job.features.find(feature); it != job.features.end())
            for (const auto &[key, sum] : it->second)
                out.insert(std::get<1>(key));
        return out;
    };
    CHECK(tools("Support interface") == std::set<int>{1});
    if (rack) {
        CHECK(tools("Support") == std::set<int>{0});
        CHECK(tools("Support transition") == std::set<int>{0});
    } else
        CHECK(tools("Support").count(1) == 1);
}

TEST_CASE("A multi diameter plate on one nozzle diameter prints with spiral vase enabled", "[MultiDiameter][SingleDiameterLayering]")
{
    // Wall filament of Bambu Studio 2.9.2 for a 20 mm cube, in mm. In multi-diameter mode it lays an inner and an
    // outer wall per layer, at the layer height of the nozzle.
    struct Case { std::string diameter; double layer_height; int layers; double bambu_studio_walls; };
    const Case test = GENERATE(Case{"0.4", 0.2, 100, 487.77}, Case{"0.6", 0.3, 67, 715.95});
    CAPTURE(test.diameter);
    const std::vector<std::string> rack{"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"};
    const DynamicPrintConfig config = reference_config({{"spiral_mode", "1"}, {"wall_loops", "1"}, {"top_shell_layers", "0"},
        {"sparse_infill_density", "0%"}}, {test.diameter, test.diameter}, true, true, rack);
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(20.)}, print, model, config);
    print.set_status_silent();
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    CHECK_THAT(print.single_diameter_layering_nozzle(), Catch::Matchers::WithinAbs(std::stod(test.diameter), 1e-6));
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);
    CHECK(int(print.objects().front()->layer_count()) == test.layers);
    // As in Bambu Studio 2.9.2 the 0.4 mm travel from the outer wall of a layer to the inner wall of the next one
    // does not retract on a rack printer: 9 retractions here for the 0.4 nozzle where Bambu Studio has 6, not the
    // 105 of a retraction after every outer wall.
    int retractions = 0;
    for (size_t pos = gcode.find("\nG1 E-"); pos != std::string::npos; pos = gcode.find("\nG1 E-", pos + 1))
        ++ retractions;
    CAPTURE(retractions);
    CHECK(retractions < 15);
    double walls = 0.;
    for (const char *feature : {"Outer wall", "Inner wall"}) {
        REQUIRE(job.features.count(feature) == 1);
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            CHECK(tool == 0);
            CHECK((std::abs(height - test.layer_height) < 2e-3 || z > 19900));
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
            walls += sum.second;
        }
    }
    CHECK_THAT(walls, Catch::Matchers::WithinRel(test.bambu_studio_walls, 0.015));

}

TEST_CASE("Spiral vase on two nozzle diameters prints every object with its own nozzle", "[MultiDiameter]")
{
    // Bambu Studio 2.9.2 does not refuse it: "By object", one filament per object, each object at the layer height
    // of its nozzle. Its wall count follows the nozzle (2 walls), so every layer is a plain layer and nothing spirals.
    const std::vector<std::string> rack{"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"};
    const DynamicPrintConfig config = reference_config({{"spiral_mode", "1"}, {"print_sequence", "by object"},
        {"enable_prime_tower", "0"}, {"wall_loops", "1"}, {"top_shell_layers", "0"}, {"sparse_infill_density", "0%"}},
        {"0.4", "0.6"}, true, false, rack);
    Print print;
    Model model;
    two_objects(print, model, config);
    // Far apart, so that the print head clears the finished cube.
    for (ModelObject *object : model.objects) {
        ModelInstance *instance = object->instances.front();
        const bool     first    = object == model.objects.front();
        instance->set_offset(Vec3d(first ? 40. : 210., first ? 210. : 40., instance->get_offset().z()));
    }
    print.apply(model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);
    // Per tool: (nozzle diameter, layer height) of filament 1 and 2.
    const std::map<int, std::pair<double, double>> nozzle{{0, {0.4, 0.2}}, {1, {0.6, 0.3}}};
    std::map<int, std::set<double>> heights;
    for (const auto &[feature, sums] : job.features)
        for (const auto &[key, sum] : sums) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            REQUIRE(nozzle.count(tool) == 1);
            // Every line is laid at the width of the nozzle of its own filament.
            CHECK(width > 1.0 * nozzle.at(tool).first);
            CHECK(width < 1.2 * nozzle.at(tool).first);
            if (z < 19800) heights[tool].insert(height);
        }
    // Bambu Studio: 104 layers of 0.2 mm on the 0.4 nozzle and 71 of 0.3 mm on the 0.6 one, every layer with an
    // inner and an outer wall; walls of 1.67 g and 2.27 g.
    CHECK(heights[0] == std::set<double>{0.2});
    CHECK(heights[1] == std::set<double>{0.3});
    CHECK(job.feature_e("Inner wall").size() == 2);
    REQUIRE(job.filament_grams.size() == 2);
    CHECK_THAT(job.filament_grams[0], Catch::Matchers::WithinRel(1.67, 0.05));
    CHECK_THAT(job.filament_grams[1], Catch::Matchers::WithinRel(2.27, 0.05));
}

TEST_CASE("A multi diameter plate on one nozzle diameter scales a variable layer height profile", "[MultiDiameter][SingleDiameterLayering]")
{
    // As Bambu Studio 2.9.2 the profile is authored for the preset nozzle and scaled by the band of the nozzle in use.
    struct Case { std::string diameter; double scale; };
    const Case test = GENERATE(Case{"0.4", 1.}, Case{"0.6", 1.5});
    CAPTURE(test.diameter);
    const std::vector<std::string> rack{"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"};
    const DynamicPrintConfig config = reference_config({}, {test.diameter, test.diameter}, true, true, rack);
    Print print;
    Model model;
    two_objects(print, model, config);
    // As in Bambu Studio 2.9.2 a prime tower takes a profile only when every height is a whole multiple of the
    // smallest one.
    for (ModelObject *object : model.objects)
        object->layer_height_profile.set({0., 0.2, 10., 0.2, 10., 0.12, 20., 0.12});
    print.apply(model, config);
    CHECK(print.validate().string == "The prime tower is only supported if all objects have the same variable layer height.");
    for (ModelObject *object : model.objects)
        object->layer_height_profile.set({0., 0.2, 10., 0.2, 10., 0.1, 20., 0.1});
    print.apply(model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    CHECK_THAT(print.single_diameter_layering_nozzle(), Catch::Matchers::WithinAbs(std::stod(test.diameter), 1e-6));
    const std::string gcode = Test::gcode(print);
    for (const PrintObject *object : print.objects()) {
        int low = 0, high = 0;
        for (const Layer *layer : object->layers()) {
            CAPTURE(layer->print_z, layer->height);
            if (layer->print_z < 9.5) {
                CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(0.2 * test.scale, 1e-6));
                ++ low;
            } else if (layer->print_z > 10.5 && layer != object->layers().back()) {
                CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(0.1 * test.scale, 1e-6));
                ++ high;
            }
            for (const LayerRegion *layerm : layer->regions())
                CHECK(layerm->adaptive_merge_patches.empty());
        }
        CHECK(low > 20);
        CHECK(high > 30);
    }
    // Every bead is laid with the flow of its own width and height.
    const PrintedJob job = read_job(print, gcode);
    for (const char *feature : {"Outer wall", "Inner wall", "Sparse infill"}) {
        REQUIRE(job.features.count(feature) == 1);
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        }
    }

    // A profile leaving the printable window of the nozzle is laid on the fine grid like a plate of two nozzle
    // diameters, and 0.05 mm layers make grid steps finer than the grid nozzle prints.
    for (ModelObject *object : model.objects)
        object->layer_height_profile.set({0., 0.2, 10., 0.2, 10., 0.05, 20., 0.05});
    print.apply(model, config);
    CHECK(print.validate().string == "Multi-diameter layer heights must fit the pinned 0.2 mm nozzle grid.");
}

TEST_CASE("A multi diameter plate on two nozzle diameters lays a variable layer height profile on the fine grid", "[MultiDiameter][VariableLayerHeight]")
{
    // As Bambu Studio 2.9.2 (PrintObject::update_layer_height_profile): the profile is authored for the preset nozzle,
    // every height is cut into the grid steps of the plate, and each nozzle merges the steps of its band.
    const bool tower = GENERATE(false, true);
    CAPTURE(tower);
    const std::vector<std::string> rack{"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"};
    const DynamicPrintConfig config = reference_config({{"enable_prime_tower", tower ? "1" : "0"}, {"wipe_tower_x", "15"}, {"wipe_tower_y", "100"}},
        {"0.4", "0.6"}, true, false, rack);
    Print print;
    Model model;
    two_objects(print, model, config);
    if (tower) {
        // As in Bambu Studio a prime tower takes only heights that are whole multiples of the smallest one.
        for (ModelObject *object : model.objects)
            object->layer_height_profile.set({0., 0.2, 10., 0.2, 10., 0.12, 20., 0.12});
        print.apply(model, config);
        CHECK(print.validate().string == "The prime tower is only supported if all objects have the same variable layer height.");
    }
    const double upper = tower ? 0.1 : 0.12;
    for (ModelObject *object : model.objects)
        object->layer_height_profile.set({0., 0.2, 10., 0.2, 10., upper, 20., upper});
    print.apply(model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    CHECK(print.single_diameter_layering_nozzle() == 0.);
    const std::string gcode = Test::gcode(print);
    // The grid steps are half the authored heights on the 0.4 mm preset.
    for (const PrintObject *object : print.objects()) {
        int low = 0, high = 0;
        for (const Layer *layer : object->layers()) {
            CAPTURE(layer->print_z, layer->height);
            if (layer->print_z > 0.5 && layer->print_z < 9.9) {
                CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(0.1, 1e-6));
                ++ low;
            } else if (layer->print_z > 10.1 && layer != object->layers().back()) {
                CHECK_THAT(layer->height, Catch::Matchers::WithinAbs(0.5 * upper, 1e-6));
                ++ high;
            }
        }
        CHECK(low > 80);
        CHECK(high > 150);
    }
    // The 0.4 mm nozzle merges two grid steps and the 0.6 mm nozzle three, each bead with the flow of its own
    // width and height. The band across the change of the profile is 0.1 + 2 x 0.06 = 0.22 mm in Bambu Studio too.
    const PrintedJob job = read_job(print, gcode);
    for (const char *feature : {"Outer wall", "Inner wall", "Sparse infill"}) {
        REQUIRE(job.features.count(feature) == 1);
        std::map<int, int> beads_low, beads_high;
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
            const double band = tool == 0 ? 2. : 3.;
            if (z > 1000 && z < 9000) {
                CHECK_THAT(height, Catch::Matchers::WithinAbs(band * 0.1, 2e-3));
                ++ beads_low[tool];
            } else if (z > 11000 && z < 19000) {
                CHECK_THAT(height, Catch::Matchers::WithinAbs(band * 0.5 * upper, 2e-3));
                ++ beads_high[tool];
            }
        }
        CHECK(beads_low.size() == 2);
        CHECK(beads_high.size() == 2);
    }
}

TEST_CASE("A multi diameter prime tower takes layers thinner than the nozzles print", "[MultiDiameter][WipeTower]")
{
    // 0.1 mm layers make 0.05 mm grid steps. The tower merges them into slabs itself, as Bambu Studio's does, so
    // no layer joins the tower layer below as the thin layers of other printers do.
    const std::vector<std::string> rack{"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"};
    const DynamicPrintConfig config = reference_config({{"layer_height", "0.1"}, {"wipe_tower_x", "15"}, {"wipe_tower_y", "150"}},
        {"0.4", "0.6"}, true, false, rack);
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    std::string gcode;
    REQUIRE_NOTHROW(gcode = Test::gcode(print));
    for (const LayerTools &layer_tools : print.wipe_tower_data().tool_ordering.layer_tools())
        CHECK_FALSE(layer_tools.joins_wipe_tower_layer_below());
    const PrintedJob job = read_job(print, gcode);
    // Both nozzles purge on the tower, at every change between them.
    CHECK(job.tower.count(0) == 1);
    CHECK(job.tower.count(1) == 1);
    CHECK(job.tool_changes > 200);
}

TEST_CASE("Rack printers default to the hybrid tree with variable layer heights or a zero top Z gap", "[MultiDiameter][Support][TreeBS]")
{
    // Bambu Studio 2.9.2 resolves the default tree style to the organic tree only with constant layer heights and a
    // top Z gap. The hybrid tree lays a "Support transition" layer below its interface, the organic one does not.
    const std::string variant = GENERATE(std::string("plain"), std::string("profile"), std::string("zero gap"));
    const bool rack = GENERATE(true, false);
    CAPTURE(variant, rack);
    DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "tree(auto)"},
        {"handle_hotend_as_extruder", rack ? "1" : "0"}}, {"0.4"}, false);
    if (variant == "zero gap")
        config.set_deserialize_strict("support_top_z_distance", "0");
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    ModelInstance *instance = model.objects.front()->instances.front();
    instance->set_offset(instance->get_offset() + Vec3d(100., 100., 0.));
    if (variant == "profile")
        model.objects.front()->layer_height_profile.set({0., 0.2, 6., 0.2, 6., 0.12, 14., 0.12});
    print.apply(model, config);
    print.set_status_silent();
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    if (! rack && variant == "profile") {
        // Other printers keep the organic tree as the default, which does not take variable layer heights.
        CHECK(error.string == "Variable layer height is not supported with Organic supports.");
        return;
    }
    REQUIRE(error.string.empty());
    const PrintedJob job = read_job(print, Test::gcode(print));
    REQUIRE(job.features.count("Support") == 1);
    CHECK((job.features.count("Support transition") == 1) == (rack && variant != "plain"));
}

TEST_CASE("Rack printers size the first raft layer as Bambu Studio", "[MultiDiameter][Support][Raft]")
{
    // The P3C process presets carry the automatic first layer expansion of Bambu Studio 2.9.2, -1. Its tree hybrid,
    // slim and strong supports draw the first raft layer in by 1 mm then; its other supports expand it by 2 mm.
    auto slice = [](const std::string &type, const std::string &style, const char *expansion) {
        DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", type}, {"support_style", style},
            {"raft_layers", "3"}}, {"0.4"}, false);
        if (expansion)
            config.set_deserialize_strict("raft_first_layer_expansion", expansion);
        if (! expansion)
            CHECK_THAT(config.opt_float("raft_first_layer_expansion"), Catch::Matchers::WithinAbs(-1., 1e-9));
        Print print;
        Model model;
        print.is_BBL_printer() = true;
        Test::init_print({t_shape()}, print, model, config);
        ModelInstance *instance = model.objects.front()->instances.front();
        instance->set_offset(instance->get_offset() + Vec3d(100., 100., 0.));
        print.apply(model, config);
        print.set_status_silent();
        REQUIRE(print.validate().string.empty());
        const PrintedJob job = read_job(print, Test::gcode(print));
        REQUIRE(job.features.count("Support") == 1);
        // Filament of the first layer and of the whole support.
        double first_layer = 0.;
        for (const auto &[key, sum] : job.features.at("Support"))
            if (std::get<0>(key) == 200)
                first_layer += sum.second;
        return std::make_pair(first_layer, printed_support(job).filament);
    };
    // Bambu Studio 2.9.2 on the T shape with a three layer raft under a hybrid tree: 65.65 mm in the first layer,
    // 675.02 mm in all.
    const auto [hybrid_first, hybrid_all] = slice("tree(auto)", "tree_hybrid", nullptr);
    CHECK_THAT(hybrid_first, Catch::Matchers::WithinRel(65.65, 0.01));
    CHECK_THAT(hybrid_all, Catch::Matchers::WithinRel(675.02, 0.005));
    // A chosen expansion widens the first layer instead.
    CHECK(slice("tree(auto)", "tree_hybrid", "2").first > 1.3 * hybrid_first);
    // Grid supports: automatic is 2 mm.
    const auto [grid_first, grid_all] = slice("normal(auto)", "default", nullptr);
    const auto [grid_first_2, grid_all_2] = slice("normal(auto)", "default", "2");
    CHECK_THAT(grid_first, Catch::Matchers::WithinRel(grid_first_2, 1e-6));
    CHECK_THAT(grid_all, Catch::Matchers::WithinRel(grid_all_2, 1e-6));
    CHECK(slice("normal(auto)", "default", "0").first < 0.95 * grid_first);
}

TEST_CASE("Rack printers extrude bridges and overhang walls as Bambu Studio", "[MultiDiameter][Bridge]")
{
    // Bambu Studio 2.9.2 has neither a bridge line width nor a bridge density. An overhang wall is extruded with the
    // flow of the inner wall, a thin bridge with that of the solid infill, and the line spacing of a bridge is
    // adjusted to its span with the flow following the spacing. The P3C process presets carry bridge_line_width 0.
    DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "normal(auto)"}}, {"0.4"}, false);
    CHECK_THAT(config.option<ConfigOptionFloatOrPercent>("bridge_line_width")->value, Catch::Matchers::WithinAbs(0., 1e-9));
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    ModelInstance *instance = model.objects.front()->instances.front();
    instance->set_offset(instance->get_offset() + Vec3d(100., 100., 0.));
    print.apply(model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const PrintedJob job = read_job(print, Test::gcode(print));
    auto totals = [&job](const std::string &feature) {
        double length = 0., e = 0.;
        if (auto it = job.features.find(feature); it != job.features.end())
            for (const auto &[key, sum] : it->second) {
                length += sum.first;
                e      += sum.second;
            }
        return std::make_pair(length, e);
    };
    // Bambu Studio on the T shape: 151.9 mm of overhang wall with 5.04 mm of filament (0.03317 mm per mm, the 0.45 mm
    // inner wall), 962.8 mm of thin bridge with 30.41 mm (0.0316 mm per mm, a 0.42 mm line respaced to 0.4306 mm).
    const auto [wall_length, wall_e] = totals("Overhang wall");
    REQUIRE(wall_length > 100.);
    CHECK_THAT(wall_e / wall_length, Catch::Matchers::WithinRel(0.03317, 0.005));
    CHECK_THAT(wall_e, Catch::Matchers::WithinRel(5.04, 0.03));
    const auto [bridge_length, bridge_e] = totals("Bridge");
    REQUIRE(bridge_length > 500.);
    CHECK_THAT(bridge_e / bridge_length, Catch::Matchers::WithinRel(0.0316, 0.005));
    CHECK_THAT(bridge_e, Catch::Matchers::WithinRel(30.41, 0.03));
}

TEST_CASE("Multi diameter tree slim, strong and hybrid supports print a support interface filament of another nozzle", "[MultiDiameter][Support][TreeBS]")
{
    const std::string style = GENERATE(std::string("default"), std::string("tree_slim"), std::string("tree_strong"));
    // Filament 2 is on the 0.6 nozzle. The base is laid by the filaments of the objects, or by the chosen filament 1.
    const std::string base  = GENERATE(std::string("0"), std::string("1"));
    CAPTURE(style, base);
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "tree(auto)"}, {"support_style", style},
        {"support_filament", base}, {"support_interface_filament", "2"}, {"wipe_tower_x", "178"}, {"wipe_tower_y", "15"}});
    Print print;
    Model model;
    two_overhangs(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);
    REQUIRE(job.features.count("Support transition") == 1);
    // The interface and the dense transition layer under it are generated for the 0.6 nozzle of the interface
    // filament, and that nozzle prints them. Bambu Studio 2.9.2 leaves the transition to the filament of the base.
    for (const char *feature : {"Support interface", "Support transition"})
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            CHECK(tool == 1);
            CHECK_THAT(width, Catch::Matchers::WithinAbs(0.63, 1e-3));
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        }
    for (const auto &[key, sum] : job.features.at("Support")) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
        if (base == "1")
            CHECK(tool == 0);
        CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
    }
    const PrintedSupport support = printed_support(job);
    CHECK(support.top_z == 9800);
    // Bambu Studio 2.9.2: 1103.0 mm of support for the hybrid, 694.4 mm for the slim trees with the base left open.
    if (base == "0" && style != "tree_strong")
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(style == "default" ? 1103.0 : 694.4, 0.01));
}

// GCode::smooth_speed_discontinuity_area() of Bambu Studio 2.9.2 (smooth_coefficient 4 on the P3C): a wall next to an
// overhang wall changes speed in steps of 0.4 mm, the step ending d mm from the overhang wall printing no faster
// than 4 * (sqrt(overhang speed / 4) + d)^2. On the T model of the parity runs the inner wall runs
// 300 281 255 230 206 184 163 143 125 107 91 77 63 51 40 31 23 16 mm/s into the 10 mm/s overhang wall, Bambu Studio
// 300 280 254 229 205 183 162 142 124 107 91 76 63 51 40 31 22 15 mm/s; before, 300 50 33 mm/s within 1.1 mm.
// The bridge keeps the bridge speed on all its lines, as in Bambu Studio (before: 16 mm/s on the two lines along
// the walls).
TEST_CASE("Rack printers ramp the wall speed next to an overhang wall as Bambu Studio does", "[MultiDiameter][Rack][Speed]")
{
    const bool rack = GENERATE(true, false);
    CAPTURE(rack);
    DynamicPrintConfig config = p3c_config({"0.4"}, false);
    config.set_deserialize_strict({{"handle_hotend_as_extruder", rack ? "1" : "0"}});
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({t_shape()}, print, model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);

    // Extrusion moves per feature run: (feed rate in mm/s, length in mm).
    struct Run { std::string feature; std::vector<std::pair<double, double>> moves; };
    std::vector<Run>   runs;
    std::set<double>   bridge_speeds;
    {
        std::istringstream lines(gcode);
        double x = 0., y = 0., feed = 0.;
        for (std::string line; std::getline(lines, line);) {
            if (line.rfind("; FEATURE: ", 0) == 0) {
                runs.push_back({line.substr(11), {}});
                continue;
            }
            if (line.rfind("G1 ", 0) != 0)
                continue;
            const std::string code = line.substr(0, line.find(';'));
            auto value = [&code](const char axis, double &out) {
                const size_t pos = code.find(std::string(" ") + axis);
                if (pos == std::string::npos)
                    return false;
                out = std::stod(code.substr(pos + 2));
                return true;
            };
            double nx = x, ny = y, e = 0.;
            value('F', feed);
            const bool moved_x  = value('X', nx);
            const bool moved_y  = value('Y', ny);
            const bool moved    = moved_x || moved_y;
            const bool extruded = value('E', e) && e > 0.;
            if (moved && extruded && ! runs.empty()) {
                runs.back().moves.emplace_back(feed / 60., std::hypot(nx - x, ny - y));
                if (runs.back().feature == "Bridge")
                    bridge_speeds.insert(std::round(feed / 60.));
            }
            x = nx;
            y = ny;
        }
    }
    // Walls that run into an overhang wall.
    int    transitions = 0;
    int    ramped      = 0;
    for (size_t idx = 0; idx + 1 < runs.size(); ++ idx) {
        const Run &wall = runs[idx], &overhang = runs[idx + 1];
        if ((wall.feature != "Inner wall" && wall.feature != "Outer wall") || overhang.feature != "Overhang wall" ||
            wall.moves.size() < 2 || overhang.moves.empty())
            continue;
        double wall_length = 0.;
        for (const auto &move : wall.moves)
            wall_length += move.second;
        const double slow = overhang.moves.front().first;
        const double fast = wall.moves.front().first;
        if (wall_length < 8. || fast - slow < 50.)
            continue;
        ++ transitions;
        // The moves of the last 2 mm before the overhang wall, from the overhang wall backwards.
        bool   follows  = true;
        double distance = 0.;
        for (auto move = wall.moves.rbegin(); move != wall.moves.rend() && distance < 2.; ++ move) {
            // The move starts this far from the overhang wall.
            distance += move->second;
            const double limit = 4. * std::pow(std::sqrt(slow / 4.) + std::ceil(distance / 0.4 - 1e-3) * 0.4, 2.);
            CAPTURE(wall.feature, slow, fast, distance, move->first, limit);
            if (rack) {
                CHECK(move->second < 0.4 + 1e-3);
                CHECK(move->first <= limit * 1.01 + 0.02);
                CHECK(move->first >= std::min(fast, limit * 0.9));
            }
            follows = follows && move->second < 0.4 + 1e-3 && move->first <= limit * 1.01 + 0.02;
        }
        if (follows)
            ++ ramped;
    }
    CAPTURE(transitions, ramped);
    REQUIRE(transitions >= 2);
    if (rack) {
        CHECK(ramped == transitions);
        // A bridge is laid at one speed.
        REQUIRE_FALSE(bridge_speeds.empty());
        CHECK(bridge_speeds.size() == 1);
    } else
        CHECK(ramped == 0);
}

// ToolOrdering::execute_filament_ordering() of Bambu Studio 2.9.2 orders the filaments of a rack printer nozzle by
// nozzle (reorder_filaments_for_multi_nozzle_extruder). With the interface on filament 2 the interface layer at
// 9.8 mm prints before the object layer of filament 1 there, because filament 2 is already loaded: one swap on that
// layer and one on the next, where ordering by flush volume alone took two swaps on one layer and made the whole
// prime tower deeper. On the T models of the parity runs: 2136.96 / 2908.23 mm of filament, Bambu Studio
// 2136.88 / 2908.31 mm (before: 2189.38 / 3035.70 mm), and the same tool order on all 96 layers.
TEST_CASE("Rack printers keep the loaded filament first on a layer as Bambu Studio does", "[MultiDiameter][Support][Rack]")
{
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "normal(auto)"},
        {"support_interface_filament", "2"}, {"wipe_tower_x", "178"}, {"wipe_tower_y", "15"}});
    Print print;
    Model model;
    two_overhangs(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);
    REQUIRE(job.features.count("Support interface") == 1);

    unsigned int last            = (unsigned int) -1;
    int          layers_with_two = 0;
    int          interface_first = 0;
    for (const LayerTools &layer : print.get_tool_ordering()) {
        if (layer.extruders.empty())
            continue;
        CAPTURE(layer.print_z, last, layer.extruders);
        // No layer drops the loaded filament only to take it up again.
        if (last != (unsigned int) -1 && std::find(layer.extruders.begin(), layer.extruders.end(), last) != layer.extruders.end())
            CHECK(layer.extruders.front() == last);
        if (layer.extruders.size() == 2) {
            ++ layers_with_two;
            if (layer.extruders.front() == 1)
                ++ interface_first;
        }
        last = layer.extruders.back();
    }
    CHECK(layers_with_two > 10);
    // The interface layer of filament 2 that shares its layer with the object of filament 1.
    CHECK(interface_first >= 1);
}

TEST_CASE("Multi diameter tree hybrid supports follow a chosen support filament", "[MultiDiameter][Support]")
{
    // Filament 2 prints on the 0.6 nozzle.
    const bool base_on_06 = GENERATE(true, false);
    CAPTURE(base_on_06);
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "tree(auto)"},
        {"support_filament", base_on_06 ? "2" : "1"}, {"wipe_tower_x", "178"}, {"wipe_tower_y", "15"}});
    Print print;
    Model model;
    two_overhangs(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob job = read_job(print, gcode);
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);
    // All of the support is laid by the chosen filament in the slabs of its nozzle, also under the object of the
    // other nozzle. Only a support top cuts a slab short.
    for (const char *feature : {"Support", "Support transition", "Support interface"})
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            // As in Bambu Studio 2.9.2 the 0.1 mm of interface left over the last slab of the object on the 0.6 nozzle
            // is laid by the filament of that object, the interface filament being left open.
            if (! (std::string(feature) == "Support interface" && z == 9700 && ! base_on_06))
                CHECK(tool == (base_on_06 ? 1 : 0));
            if (std::string(feature) != "Support interface") {
                CHECK_THAT(width, Catch::Matchers::WithinAbs(base_on_06 ? 0.63 : 0.42, 1e-3));
                CHECK_THAT(height, Catch::Matchers::WithinAbs(base_on_06 ? 0.3 : 0.2, 1e-3));
            }
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        }
    // 0.2 mm under each overhang: 9.8 mm under the object on the 0.4 nozzle, 9.7 mm under the band of the 0.6 nozzle.
    const PrintedSupport support = printed_support(job);
    CHECK(support.top_z == 9800);
    CHECK(support.interface_z.count(9700) == 1);
}

TEST_CASE("Multi diameter supports follow a chosen support filament", "[MultiDiameter][Support]")
{
    // Filament 2 prints on the 0.6 nozzle.
    const bool base_on_06 = GENERATE(true, false);
    CAPTURE(base_on_06);
    const DynamicPrintConfig config = reference_config({{"enable_support", "1"}, {"support_type", "normal(auto)"},
        {"support_filament", base_on_06 ? "2" : "1"}, {"support_interface_filament", "2"},
        {"wipe_tower_x", "150"}, {"wipe_tower_y", "150"}});
    Print print;
    Model model;
    two_overhangs(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    save_gcode(std::string("multi_diameter_support_filament_") + (base_on_06 ? "22" : "12") + ".gcode", gcode);
    const PrintedJob job = read_job(print, gcode);
    REQUIRE(job.features.count("Support") == 1);
    REQUIRE(job.features.count("Support interface") == 1);

    // The base is merged into the slabs of the nozzle of its filament, also under the object of the other nozzle.
    for (const auto &[key, sum] : job.features.at("Support")) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        CHECK(tool == (base_on_06 ? 1 : 0));
        CHECK_THAT(width, Catch::Matchers::WithinAbs(base_on_06 ? 0.63 : 0.42, 1e-3));
        // The dense layer under an interface of another filament stays one grid layer thin.
        CHECK((std::abs(height - (base_on_06 ? 0.3 : 0.2)) < 1e-3 || (z > 9300 && z <= 9700 && std::abs(height - 0.1) < 1e-3)));
    }
    // As in Bambu Studio the interface keeps the 0.1 mm grid layers under the 0.2 mm gap, 0.63 mm wide on the
    // 0.6 nozzle. That is thinner than the nozzle lays well, so it is slowed down from 80 mm/s to 80 * 0.1 / 0.3.
    for (const auto &[key, sum] : job.features.at("Support interface")) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        CHECK(tool == 1);
        CHECK_THAT(width, Catch::Matchers::WithinAbs(0.63, 1e-3));
        CHECK_THAT(height, Catch::Matchers::WithinAbs(0.1, 1e-3));
    }
    double      interface_speed = 0.;
    std::string feature;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" FEATURE: ") == 0)
            feature = comment.substr(10);
        if (feature == "Support interface" && line.cmd_is("G1") && line.has_e() && line.e() > 0. && line.dist_XY(self) > 1e-3)
            interface_speed = std::max(interface_speed, double(line.new_F(self)));
    });
    CHECK_THAT(interface_speed, Catch::Matchers::WithinAbs(1600., 1.));

    const PrintedSupport support = printed_support(job);
    CHECK(support.top_z == 9800);
    CAPTURE(support.filament);
    if (base_on_06) {
        CHECK(support.interface_z == std::set<int>{9700, 9800});
        // Bambu Studio 2.9.2: 1297.77 mm.
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(1297.77, 0.03));
    } else {
        // As Bambu Studio 2.9.2 an interface of another filament keeps both interface layers and gets two dense
        // layers of the base filament below them: 1006.49 mm.
        CHECK(support.interface_z == std::set<int>{9700, 9800});
        CHECK_THAT(support.filament, Catch::Matchers::WithinRel(1006.49, 0.003));
    }
}

TEST_CASE("Multi diameter infill of another nozzle than the walls is laid in the bands of its own nozzle", "[MultiDiameter][Infill]")
{
    // sparse: the sparse infill of every object by filament 2 (0.6 nozzle). solid: the solid infill and the
    // surfaces by filament 1 (0.4 nozzle), which then lays the first extrusion of the 0.6 object, under its walls.
    const std::string kind = GENERATE(std::string("sparse"), std::string("solid"));
    CAPTURE(kind);
    const DynamicPrintConfig config = kind == "sparse" ?
        reference_config({{"sparse_infill_filament_id", "2"}}) :
        reference_config({{"internal_solid_filament_id", "1"}, {"top_surface_filament_id", "1"}, {"bottom_surface_filament_id", "1"}});
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob job = read_job(print, gcode);

    // Every feature is extruded at a height its nozzle lays: 0.2 mm bands on the 0.4 nozzle, 0.3 mm bands on the
    // 0.6 nozzle, shorter only where a shell or the top of the cube ends a band.
    for (const char *feature : {"Outer wall", "Inner wall", "Sparse infill", "Internal solid infill", "Top surface", "Bottom surface"}) {
        const auto it = job.features.find(feature);
        if (it == job.features.end())
            continue;
        for (const auto &[key, sum] : it->second) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            CHECK(height > (tool == 0 ? 0.08 : 0.12) - 1e-3);
            CHECK(height < (tool == 0 ? 0.28 : 0.42) + 1e-3);
            if (sum.first > 50.)
                CHECK(width > 0.9 * (tool == 0 ? 0.4 : 0.6));
        }
    }
    const std::map<int, double> sparse = job.feature_e("Sparse infill");
    const std::map<int, double> bottom = job.feature_e("Bottom surface");
    REQUIRE(job.filament_grams.size() == 2);
    if (kind == "sparse") {
        // Only the 0.6 nozzle lays sparse infill, in its 0.3 mm bands. Bambu Studio 2.9.2: 5.51 g and 11.31 g.
        CHECK(sparse.count(0) == 0);
        for (const auto &[key, sum] : job.features.at("Sparse infill"))
            if (std::get<0>(key) < 19000)
                CHECK(std::get<0>(key) % 300 == 0);
        CHECK_THAT(job.filament_grams[0], Catch::Matchers::WithinAbs(5.51, 0.06));
        CHECK_THAT(job.filament_grams[1], Catch::Matchers::WithinAbs(11.31, 0.11));
    } else {
        // Only the 0.4 nozzle lays the bottom surfaces, at 0.2 mm under the 0.3 mm first band of the 0.6 walls.
        // Bambu Studio 2.9.2: 7.63 g and 8.84 g.
        CHECK(bottom.count(1) == 0);
        for (const auto &[key, sum] : job.features.at("Bottom surface"))
            CHECK(std::get<0>(key) == 200);
        CHECK_THAT(job.filament_grams[0], Catch::Matchers::WithinAbs(7.63, 0.08));
        CHECK_THAT(job.filament_grams[1], Catch::Matchers::WithinAbs(8.84, 0.09));
    }
}

TEST_CASE("A multi diameter raft is laid by one filament of its object at the heights of its nozzle", "[MultiDiameter][Raft]")
{
    const int raft_layers = GENERATE(1, 3, 5);
    CAPTURE(raft_layers);
    const DynamicPrintConfig config = reference_config({{"raft_layers", std::to_string(raft_layers)}, {"enable_prime_tower", "0"}});
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());

    // As Bambu Studio 2.9.2: the raft of an object is printed by the filament of the object. Its first layer
    // scales the 0.2 mm of the preset with the nozzle, the layers above are 3/4 of the nozzle diameter high,
    // within what the nozzle lays (0.28 mm for the 0.4 nozzle, 0.42 mm for the 0.6 nozzle).
    for (size_t idx = 0; idx < 2; ++idx) {
        const SlicingParameters &params = print.objects()[idx]->slicing_parameters();
        const double first = idx == 0 ? 0.2 : 0.3;
        const double upper = idx == 0 ? 0.28 : 0.42;
        CAPTURE(idx);
        CHECK(params.raft_filament_id == int(idx) + 1);
        CHECK(params.raft_interface_filament_id == int(idx) + 1);
        CHECK_THAT(params.raft_nozzle_diameter, Catch::Matchers::WithinAbs(idx == 0 ? 0.4 : 0.6, 1e-6));
        CHECK_THAT(params.raft_first_layer_height, Catch::Matchers::WithinAbs(first, 1e-6));
        CHECK_THAT(params.raft_contact_top_z, Catch::Matchers::WithinAbs(first + (raft_layers - 1) * upper, 1e-6));
        // 0.1 mm of raft_contact_distance under the object.
        CHECK_THAT(params.object_print_z_min, Catch::Matchers::WithinAbs(first + (raft_layers - 1) * upper + 0.1, 1e-6));
    }

    const std::string gcode = Test::gcode(print);
    const PrintedJob job = read_job(print, gcode);
    std::map<int, std::set<int>> raft_z;
    for (const char *feature : {"Support", "Support interface"})
        if (auto it = job.features.find(feature); it != job.features.end())
            for (const auto &[key, sum] : it->second) {
                const auto &[z, tool, width, height] = key;
                CAPTURE(feature, z, tool, width, height);
                const int first = tool == 0 ? 200 : 300;
                const int upper = tool == 0 ? 280 : 420;
                // Each raft is printed by the nozzle of its object only, at the width of that nozzle.
                CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
                CHECK_THAT(height, Catch::Matchers::WithinAbs((z == first ? first : upper) / 1000., 1e-3));
                CHECK((z - first) % upper == 0);
                raft_z[tool].insert(z);
            }
    CHECK(raft_z[0].size() == size_t(raft_layers));
    CHECK(raft_z[1].size() == size_t(raft_layers));
    // The objects start over their rafts, in the bands of their nozzles.
    for (const auto &[key, sum] : job.features.at("Outer wall")) {
        const auto &[z, tool, width, height] = key;
        const int object_bottom = (tool == 0 ? 200 + (raft_layers - 1) * 280 : 300 + (raft_layers - 1) * 420) + 100;
        CAPTURE(z, tool, width, height);
        CHECK(z > object_bottom);
        // The last band ends with the 20 mm of the cube.
        CHECK(((z - object_bottom) % (tool == 0 ? 200 : 300) == 0 || z == object_bottom + 20000));
    }
}

TEST_CASE("Rack printers bridge the raft gap with the bottom of the object and keep its walls at their speed", "[MultiDiameter][Raft]")
{
    const bool multi = GENERATE(false, true);
    CAPTURE(multi);
    DynamicPrintConfig config = multi ? reference_config({{"enable_prime_tower", "0"}}) : p3c_config({"0.4"}, false);
    config.set_deserialize_strict("raft_layers", "3");
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(40.)}, print, model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    const std::string gcode = Test::gcode(print);

    // As Bambu Studio 2.9.2: over the 0.1 mm gap above the raft the bottom surface is laid at the bridge speed,
    // the walls are not slowed down to the first layer speed.
    const PrintObject &object = *print.objects().front();
    const double bridge_speed      = object.printing_region(0).config().bridge_speed.get_at(0);
    const double first_layer_speed = print.config().initial_layer_speed.get_at(0);
    REQUIRE(bridge_speed < print.config().initial_layer_infill_speed.get_at(0));
    REQUIRE(object.slicing_parameters().gap_raft_object > 0.);
    std::string feature;
    double      object_bottom_z = 0.;
    int         bottom = 0, fast_walls = 0;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" FEATURE: ") == 0)
            feature = comment.substr(10);
        if (! line.cmd_is("G1") || ! line.has_e() || line.e() <= 0. || line.dist_XY(self) < 1.)
            return;
        if (feature == "Bottom surface") {
            object_bottom_z = self.z();
            CHECK_THAT(line.new_F(self) / 60., Catch::Matchers::WithinAbs(bridge_speed, 0.5));
            ++bottom;
        } else if (feature == "Outer wall" && (object_bottom_z == 0. || std::abs(self.z() - object_bottom_z) < EPSILON) &&
                   line.new_F(self) / 60. > first_layer_speed + 0.5)
            ++fast_walls;
    });
    CHECK(bottom > 0);
    CHECK(object_bottom_z > object.slicing_parameters().object_print_z_min);
    CHECK(fast_walls > 0);
}

TEST_CASE("Multi diameter rafts of different filaments are refused under a prime tower", "[MultiDiameter][Raft]")
{
    // As Bambu Studio 2.9.2: the rafts of the two nozzles end at different heights, which the prime tower
    // cannot follow. With one chosen support filament the rafts are alike and the tower is accepted.
    const bool chosen = GENERATE(false, true);
    const DynamicPrintConfig config = reference_config({{"raft_layers", "3"}, {"enable_prime_tower", "1"},
        {"support_filament", chosen ? "1" : "0"}});
    Print print;
    Model model;
    two_objects(print, model, config);
    const StringObjectException error = print.validate();
    CAPTURE(chosen, error.string);
    if (chosen) {
        CHECK(error.string.empty());
        for (const PrintObject *object : print.objects())
            CHECK(object->slicing_parameters().raft_filament_id == 0);
    } else
        CHECK(error.string == "A prime tower requires that all objects are sliced with the same layer height.");
}

TEST_CASE("Multi diameter objects printed one by one keep the brim and skirt of their nozzle", "[MultiDiameter][Skirt][Brim]")
{
    const std::string variant = GENERATE(std::string("skirt"), std::string("draft shield"), std::string("skirt per object"));
    CAPTURE(variant);
    DynamicPrintConfig config = reference_config({{"print_sequence", "by object"}, {"enable_prime_tower", "0"},
        {"brim_type", "outer_only"}, {"brim_width", "3"}, {"skirt_loops", "2"}, {"skirt_height", "3"}});
    if (variant == "draft shield") config.set_deserialize_strict("draft_shield", "enabled");
    if (variant == "skirt per object") config.set_deserialize_strict("skirt_type", "perobject");
    Print print;
    Model model;
    two_objects(print, model, config);
    // Far apart, so that the print head clears the finished cube.
    for (ModelObject *object : model.objects) {
        ModelInstance *instance = object->instances.front();
        const bool     first    = object == model.objects.front();
        instance->set_offset(Vec3d(first ? 40. : 210., first ? 210. : 40., instance->get_offset().z()));
    }
    print.apply(model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    const PrintedJob  job   = read_job(print, gcode);

    // Each cube lays its brim with its own nozzle at the top of its bed band.
    REQUIRE(job.features.count("Brim") == 1);
    REQUIRE(job.features.at("Brim").size() == 2);
    for (const auto &[key, sum] : job.features.at("Brim")) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        CHECK(z == (tool == 0 ? 200 : 300));
        CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
        CHECK_THAT(height, Catch::Matchers::WithinAbs(tool == 0 ? 0.2 : 0.3, 1e-3));
    }
    // A skirt layer is as tall as the band of the nozzle laying it and as wide as that nozzle prints. The shared
    // skirt and the draft shield go down with the first cube, a skirt per object with each cube.
    REQUIRE(job.features.count("Skirt") == 1);
    std::map<int, std::set<int>> skirt_z;
    for (const auto &[key, sum] : job.features.at("Skirt")) {
        const auto &[z, tool, width, height] = key;
        CAPTURE(z, tool, width, height);
        CHECK_THAT(width, Catch::Matchers::WithinAbs(tool == 0 ? 0.42 : 0.63, 1e-3));
        CHECK_THAT(height, Catch::Matchers::WithinAbs(tool == 0 ? 0.2 : 0.3, 1e-3));
        CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        skirt_z[tool].insert(z);
    }
    if (variant == "skirt per object") {
        CHECK(skirt_z[0] == std::set<int>{200, 400, 600});
        CHECK(skirt_z[1] == std::set<int>{300, 600, 900});
    } else {
        CHECK(skirt_z.count(1) == 0);
        if (variant == "skirt")
            CHECK(skirt_z[0] == std::set<int>{200, 400, 600});
        else {
            // The draft shield is as tall as the cubes.
            CHECK(skirt_z[0].size() == 100);
            CHECK(*skirt_z[0].rbegin() == 20000);
        }
    }
}

TEST_CASE("The multi diameter side scrape follows a prime tower without sparse layers", "[MultiDiameter][PrimeTower]")
{
    // A 12 mm cube of filament 1 next to a 6 mm cube of filament 1 carrying a 6 mm cube of filament 2: the first
    // 6 mm print with one filament, so the tower without sparse layers stays far below the tool changes above.
    const bool compacted = GENERATE(true, false);
    CAPTURE(compacted);
    const DynamicPrintConfig config = reference_config({{"prime_tower_side_scrape", "1"},
        {"wipe_tower_no_sparse_layers", compacted ? "1" : "0"}, {"wipe_tower_x", "150"}, {"wipe_tower_y", "200"}});
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(12.), Test::cube(6.)}, print, model, config);
    ModelObject *stacked = model.objects.back();
    ModelVolume *top     = stacked->add_volume(Test::cube(6.));
    top->set_offset(stacked->volumes.front()->get_offset() + Vec3d(0., 0., 6.));
    top->config.set("extruder", 2);
    for (ModelObject *object : model.objects) {
        ModelInstance *instance = object->instances.front();
        // Out of the way of the rod that carries the print head over the low tower.
        instance->set_offset(instance->get_offset() + Vec3d(object == stacked ? 40. : 80., 40., 0.));
    }
    print.apply(model, config);
    print.set_status_silent();
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    save_gcode(std::string("multi_diameter_side_scrape") + (compacted ? "_compacted" : "") + ".gcode", gcode);

    // Every scrape descends beside the tower wall and rises back to the top of the tower layer printed next. On
    // the tower without sparse layers that is the height the tower has reached, not the height of the objects.
    int         scrapes = 0, scrape_moves = 0;
    double      scrape_low = 0., scrape_top = -1., tower_top = 0., object_top = 0.;
    std::string feature;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string comment(line.comment());
        if (comment.find(" FEATURE: ") == 0)
            feature = comment.substr(10);
        if (comment == " CP TOOLCHANGE SIDE SCRAPE") {
            ++scrapes;
            scrape_moves = 2;
            return;
        }
        if (scrape_moves > 0 && line.cmd_is("G1") && line.has_z()) {
            (scrape_moves == 2 ? scrape_low : scrape_top) = line.z();
            if (--scrape_moves == 0) {
                CAPTURE(scrapes, scrape_low, scrape_top);
                CHECK(scrape_low <= scrape_top + 1e-6);
                CHECK(scrape_low > 0.);
            }
            return;
        }
        if (!line.cmd_is("G1") || !line.has_e() || line.e() <= 0. || line.dist_XY(self) < 1e-3)
            return;
        if (feature == "Prime tower") {
            tower_top = std::max(tower_top, double(self.z()));
            if (scrape_top >= 0.) {
                CAPTURE(scrapes, scrape_top);
                CHECK_THAT(double(self.z()), Catch::Matchers::WithinAbs(scrape_top, 1e-3));
                scrape_top = -1.;
            }
        } else if (feature == "Outer wall")
            object_top = std::max(object_top, double(self.z()));
    });
    CHECK(scrapes >= 30);
    CHECK_THAT(object_top, Catch::Matchers::WithinAbs(12., 1e-3));
    if (compacted)
        // The tower skips the 6 mm printed with one filament.
        CHECK(tower_top < 6.5);
    else
        CHECK(tower_top > 11.5);
}

// Hidden: slices the reference plate with overrides from the environment and writes the G-code, for comparisons
// with the Bambu Studio CLI. MD_OVERRIDES="key=value;key=value", MD_MODEL=cubes|overhangs, MD_OUT=file under build/.
TEST_CASE("Multi diameter comparison harness", "[.MultiDiameterHarness]")
{
    const char *overrides_env = std::getenv("MD_OVERRIDES");
    const char *model_env     = std::getenv("MD_MODEL");
    const char *out_env       = std::getenv("MD_OUT");
    // MD_DMAP="0.6,0.6": the nozzle diameter of every filament, each with the filament preset of that nozzle.
    std::vector<std::string> diameter_map{"0.4", "0.6"};
    if (const char *map_env = std::getenv("MD_DMAP")) {
        diameter_map.clear();
        std::istringstream diameters(map_env);
        for (std::string diameter; std::getline(diameters, diameter, ',');)
            diameter_map.push_back(diameter);
    }
    // MD_RACK="0.6,0.6,0.4,0.4,0.4,0.4,0.4": the nozzle diameter of every rack slot.
    std::vector<std::string> rack;
    if (const char *rack_env = std::getenv("MD_RACK")) {
        std::istringstream diameters(rack_env);
        for (std::string diameter; std::getline(diameters, diameter, ',');)
            rack.push_back(diameter);
    }
    DynamicPrintConfig config = reference_config({}, diameter_map, true, std::getenv("MD_DMAP") != nullptr, rack);
    std::string overrides = overrides_env ? overrides_env : "";
    for (size_t begin = 0; begin < overrides.size();) {
        const size_t end = std::min(overrides.find(';', begin), overrides.size());
        const std::string item = overrides.substr(begin, end - begin);
        if (const size_t eq = item.find('='); eq != std::string::npos)
            config.set_deserialize_strict(item.substr(0, eq), item.substr(eq + 1));
        begin = end + 1;
    }
    // As the CLI: a rack printer is sliced on the coordinate grid of Bambu Studio.
    const ScalingFactorScope scaling_factor(printer_scaling_factor(config, SCALING_FACTOR));
    Print print;
    Model model;
    // MD_STL="a.stl;b.stl": the two objects, instead of the built-in T shapes.
    if (const char *stl_env = std::getenv("MD_STL")) {
        std::vector<TriangleMesh> meshes;
        std::istringstream paths(stl_env);
        for (std::string path; std::getline(paths, path, ';');) {
            meshes.emplace_back();
            REQUIRE(meshes.back().ReadSTLFile(path.c_str()));
        }
        two_overhangs(print, model, config, false, std::move(meshes));
    } else if (model_env && std::string(model_env) == "overhangs")
        two_overhangs(print, model, config);
    else
        two_objects(print, model, config);
    // MD_EXTRUDERS="1,1": the filament of every object. MD_PROFILE="0,0.2,10,0.2,10,0.1,20,0.1": the layer height
    // profile of every object.
    if (const char *extruders_env = std::getenv("MD_EXTRUDERS")) {
        std::istringstream extruders(extruders_env);
        std::string        extruder;
        for (size_t idx = 0; std::getline(extruders, extruder, ',') && idx < model.objects.size(); ++idx)
            model.objects[idx]->config.set("extruder", std::stoi(extruder));
        print.apply(model, config);
    }
    if (const char *profile_env = std::getenv("MD_PROFILE")) {
        std::vector<coordf_t> profile;
        std::istringstream    values(profile_env);
        for (std::string value; std::getline(values, value, ',');)
            profile.push_back(std::stod(value));
        for (ModelObject *object : model.objects)
            object->layer_height_profile.set(profile);
        print.apply(model, config);
    }
    // MD_PLACE="x,y;x,y": bed centres of the objects, to lay the plate out as the Bambu Studio CLI arranged it.
    if (const char *place_env = std::getenv("MD_PLACE")) {
        std::istringstream places(place_env);
        std::string        place;
        for (size_t idx = 0; std::getline(places, place, ';') && idx < model.objects.size(); ++idx) {
            const size_t comma = place.find(',');
            REQUIRE(comma != std::string::npos);
            ModelInstance    *instance = model.objects[idx]->instances.front();
            const BoundingBoxf3 box    = model.objects[idx]->instance_bounding_box(0);
            instance->set_offset(instance->get_offset() +
                Vec3d(std::stod(place.substr(0, comma)) - box.center().x(), std::stod(place.substr(comma + 1)) - box.center().y(), 0.));
        }
        print.apply(model, config);
    }
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    REQUIRE_FALSE(gcode.empty());
    save_gcode(out_env ? out_env : "multi_diameter_harness.gcode", gcode);
}

TEST_CASE("A multi diameter prime tower takes objects with different variable layer heights of whole multiples, as Bambu Studio does", "[MultiDiameter][VariableLayerHeight][WipeTower]")
{
    // Bambu Studio 2.9.2 (Print::validate, allow_commensurate_custom_layering): in multi-diameter mode the objects
    // need not share their layers under a prime tower, every layer height has to be a whole multiple of the smallest.
    const std::vector<std::string> rack{"0.6", "0.6", "0.4", "0.4", "0.4", "0.4", "0.4"};
    const DynamicPrintConfig config = reference_config({{"wipe_tower_x", "15"}, {"wipe_tower_y", "100"}}, {"0.4", "0.6"}, true, false, rack);
    Print print;
    Model model;
    two_objects(print, model, config);
    // Only the first object has a profile: 0.2 mm below 10 mm, 0.12 mm above, which is no multiple of 0.2.
    model.objects.front()->layer_height_profile.set({0., 0.2, 10., 0.2, 10., 0.12, 20., 0.12});
    print.apply(model, config);
    CHECK(print.validate().string == "The prime tower is only supported if all objects have the same variable layer height.");
    // 0.1 mm above 10 mm: the objects have different layers above 10 mm, all on the fine grid of the plate.
    model.objects.front()->layer_height_profile.set({0., 0.2, 10., 0.2, 10., 0.1, 20., 0.1});
    print.apply(model, config);
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    std::string gcode;
    REQUIRE_NOTHROW(gcode = Test::gcode(print));
    // The first object is laid in thinner grid steps above 10 mm than the second.
    auto steps_above = [](const PrintObject *object) {
        std::set<int> heights;
        for (const Layer *layer : object->layers())
            if (layer->print_z > 10.5 && layer != object->layers().back())
                heights.insert(int(std::lround(layer->height * 1000.)));
        return heights;
    };
    CHECK(steps_above(print.objects().front()) == std::set<int>{50});
    CHECK(steps_above(print.objects().back()) == std::set<int>{100});
    // Every bead is laid with the flow of its own nozzle, width and height, and both nozzles purge on the tower.
    const PrintedJob job = read_job(print, gcode);
    for (const char *feature : {"Outer wall", "Inner wall", "Sparse infill"}) {
        REQUIRE(job.features.count(feature) == 1);
        for (const auto &[key, sum] : job.features.at(feature)) {
            const auto &[z, tool, width, height] = key;
            CAPTURE(feature, z, tool, width, height);
            CHECK_THAT(sum.second / sum.first, Catch::Matchers::WithinRel(bead_e_per_mm(print, tool, width, height), 0.01));
        }
    }
    CHECK(job.tower.count(0) == 1);
    CHECK(job.tower.count(1) == 1);
}

TEST_CASE("A project without the multi diameter flag opens in the mode its nozzle choices imply", "[MultiDiameter][Project]")
{
    // Bambu Studio (infer_multi_nozzle_diameter_mode, load_files): two nozzle diameters or more among the rack slots
    // (extruder_nozzle_diameter) or the filament nozzle choices (filament_diameter_map) open it in multi-diameter mode.
    struct Case { std::vector<double> rack; std::vector<std::string> chosen; bool multi; };
    const Case test = GENERATE(Case{{0.4, 0.4, 0.4}, {"0.4", "0.4"}, false}, Case{{0.6, 0.4, 0.4}, {"0.4", "0.4"}, true},
        Case{{0.4, 0.4}, {"0.4", "0.6"}, true}, Case{{0.4, 0.4}, {"0.4;0.6"}, true}, Case{{}, {}, false});
    CAPTURE(test.rack, test.chosen);
    DynamicPrintConfig config = p3c_config({"0.4", "0.4"});
    config.option<ConfigOptionFloats>("extruder_nozzle_diameter", true)->values = test.rack;
    config.option<ConfigOptionStrings>("filament_diameter_map", true)->values = test.chosen;
    CHECK(infer_multi_nozzle_diameter_mode(config) == test.multi);
    // The flag a project stored wins over what its choices imply.
    config.set_deserialize_strict("multi_nozzle_diameter_mode", test.multi ? "0" : "1");
    CHECK(project_multi_nozzle_diameter_mode(config) == !test.multi);
    config.erase("multi_nozzle_diameter_mode");
    CHECK(project_multi_nozzle_diameter_mode(config) == test.multi);
    // Never on a printer that does not offer the mode, whatever the file holds.
    DynamicPrintConfig other = config;
    other.set_deserialize_strict("printer_model", "Bambu Lab X1 Carbon");
    CHECK_FALSE(project_multi_nozzle_diameter_mode(other));
    other.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    CHECK_FALSE(project_multi_nozzle_diameter_mode(other));

    // Opening the project.
    PresetBundle library, bundle;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab P3C 0.4 nozzle", false));
    bundle.load_config_model("test.3mf", std::move(config));
    CHECK(multi_nozzle_diameter_mode_enabled(bundle.project_config) == test.multi);
}

namespace {

// The Bambu Studio CLI runs of the manual grouping with an AMS (w18/bsams.sh): a P3C 0.4 with seven 0.4 Standard
// nozzles in the rack, the "0.20mm Standard" process (prime tower on), PLA Basic three times and three 20 mm cubes,
// cube i printed by filament i. With an AMS connected, a filament whose filament_nozzle_map entry is the AMS slot (1)
// is in the AMS group of the grouping dialog.
DynamicPrintConfig rack_ams_config(const std::vector<int> &nozzle_map, bool ams_connected)
{
    set_resources_dir((std::filesystem::path(PROFILES_DIR).parent_path()).string());
    PresetBundle library, bundle;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.error_count() == 0);
    for (Preset &printer : bundle.printers) printer.is_visible = true;
    for (Preset &process : bundle.prints) process.is_visible = true;
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab P3C 0.4 nozzle", false));
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.user_set_slots(0, std::vector<NozzleSlot>(7, NozzleSlot{"0.4", nvtStandard, NozzleSlotStatus::Normal}));
    const Preset *process  = bundle.prints.find_preset("0.20mm Standard @BBL P3C", false);
    const Preset *filament = bundle.filaments.find_preset("Bambu PLA Basic @BBL P3C", false);
    REQUIRE(process);
    REQUIRE(filament);
    Preset printer      = bundle.printers.get_edited_preset();
    Preset process_copy = *process;
    DynamicPrintConfig project = bundle.project_config;
    project.set_deserialize_strict("multi_nozzle_diameter_mode", "0");
    std::vector<Preset> filaments(3, *filament);
    DynamicPrintConfig config = PresetBundle::construct_full_config(printer, process_copy, project, filaments, true,
        std::vector<int>(3, 1), std::vector<int>(3, nvtStandard));
    config.option<ConfigOptionStrings>("filament_ids", true)->values.assign(3, filament->filament_id);
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FFFFFF", "#000000", "#FF0000"};
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = {0., 100., 100., 100., 0., 100., 100., 100., 0.};
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = fmmManual;
    config.option<ConfigOptionInts>("filament_map", true)->values        = {1, 1, 1};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {0, 0, 0};
    config.option<ConfigOptionInts>("filament_nozzle_map", true)->values = nozzle_map;
    config.option<ConfigOptionStrings>("extruder_ams_count", true)->values =
        ams_connected ? std::vector<std::string>{"1#0|4#1"} : std::vector<std::string>{};
    // Where the Bambu Studio runs put the prime tower.
    config.option<ConfigOptionFloats>("wipe_tower_x", true)->values = {178.};
    config.option<ConfigOptionFloats>("wipe_tower_y", true)->values = {15.};
    return config;
}

void three_objects(Print &print, Model &model, const DynamicPrintConfig &config)
{
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(20.), Test::cube(20.), Test::cube(20.)}, print, model, config);
    model.objects[1]->config.set("extruder", 2);
    model.objects[2]->config.set("extruder", 3);
    print.apply(model, config);
    print.set_status_silent();
}

// Hotend swaps that purge the nozzle: the length of every "M620.10 A0 ... L<length>" line of the filament changes.
int purging_swaps(const std::string &gcode)
{
    int         count = 0;
    std::size_t pos   = 0;
    while ((pos = gcode.find("\nM620.10 A0 ", pos)) != std::string::npos) {
        ++pos;
        const std::size_t end = gcode.find('\n', pos);
        const std::string line = gcode.substr(pos, end - pos);
        const std::size_t l    = line.find(" L");
        if (l != std::string::npos && std::atof(line.c_str() + l + 2) > 0.)
            ++count;
    }
    return count;
}

} // namespace

TEST_CASE("Rack printers with an AMS print the AMS group of a manual grouping with the AMS-fed nozzle", "[MultiDiameter][AmsGroup]")
{
    struct Job
    {
        std::vector<int>    nozzle_map;
        std::vector<int>    result_map;
        int                 purging_swaps;
        std::vector<double> grams;
    };
    // Bambu Studio 2.9.2 (--ams-nozzle-idx 0 --filament-map-mode Manual --filament-nozzle-map ...): the written
    // filament_nozzle_map, the purging swaps and the filament of each cube. With every filament on a fixed nozzle
    // Bambu Studio puts filament 1 in the middle of each layer and so on more of the prime tower.
    const Job job = GENERATE(Job{{0, 0, 1}, {0, 0, 1}, 100, {13.46, 14.28, 5.83}},
                             Job{{0, 0, 0}, {0, 0, 0}, 200, {13.46, 12.29, 20.41}},
                             Job{{1, 1, 1}, {1, 2, 3}, 0, {9.27, 5.87, 5.83}});
    CAPTURE(job.nozzle_map);
    Print print;
    Model model;
    three_objects(print, model, rack_ams_config(job.nozzle_map, true));
    const StringObjectException error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    REQUIRE_FALSE(gcode.empty());
    const PrintedJob printed = read_job(print, gcode);

    CHECK(print.get_filament_nozzle_maps() == job.result_map);
    CHECK(purging_swaps(gcode) == job.purging_swaps);
    // Bambu Studio: 200 filament changes, two per layer.
    CHECK(printed.tool_changes == 200);
    REQUIRE(printed.filament_grams.size() == 3);
    for (size_t idx = 0; idx < 3; ++idx) {
        CAPTURE(idx, printed.filament_grams[idx]);
        CHECK_THAT(printed.filament_grams[idx], Catch::Matchers::WithinRel(job.grams[idx], 0.03));
    }
}

// Bambu Studio 2.9.2 (reorder_filaments_for_multi_nozzle_extruder): on a layer the nozzles of a rack extruder start with
// the one that printed last on the layer below and the others follow in ascending order; the whole order is not rotated.
TEST_CASE("Rack printers start a layer with the last nozzle and keep the others in ascending order", "[MultiDiameter][Ordering]")
{
    std::vector<MultiNozzleUtils::NozzleInfo> nozzles(3);
    for (int idx = 0; idx < 3; ++idx) {
        nozzles[idx].diameter    = "0.4";
        nozzles[idx].volume_type = nvtStandard;
        nozzles[idx].extruder_id = 0;
        nozzles[idx].group_id    = idx;
    }
    const std::vector<unsigned int> filaments{0, 1, 2};
    const auto group = MultiNozzleUtils::LayeredNozzleGroupResult::create(std::vector<int>{0, 1, 2}, nozzles, filaments);
    REQUIRE(group);
    // Every filament keeps a nozzle of its own: any order swaps as often and flushes nothing.
    const std::vector<FlushMatrix>               flush(1, FlushMatrix(3, std::vector<float>(3, 0.f)));
    const std::vector<std::vector<unsigned int>> layers(4, filaments);
    auto order = [&](bool last_nozzle_first) {
        std::vector<std::vector<unsigned int>> sequences;
        reorder_filaments_for_multi_nozzle_extruder(filaments, *group, layers, flush, {}, &sequences, {}, last_nozzle_first);
        return sequences;
    };
    CHECK(order(true) == std::vector<std::vector<unsigned int>>{{0, 1, 2}, {2, 0, 1}, {1, 0, 2}, {2, 0, 1}});
    // Other printers keep rotating the order.
    CHECK(order(false) == std::vector<std::vector<unsigned int>>{{0, 1, 2}, {2, 0, 1}, {1, 2, 0}, {0, 1, 2}});
}

// The Bambu Studio CLI runs of three cubes on three nozzles of their own (w18/bsams.sh, with an AMS and the AMS group
// 1,1,1, and without an AMS): 9.27 / 5.87 / 5.83 g, 200 filament changes without a purge, filament 1 in the middle of
// every layer above the first.
TEST_CASE("Rack printers order the filaments of fixed nozzles on a layer as Bambu Studio", "[MultiDiameter][Ordering]")
{
    const bool ams = GENERATE(true, false);
    CAPTURE(ams);
    Print print;
    Model model;
    three_objects(print, model, rack_ams_config(ams ? std::vector<int>{1, 1, 1} : std::vector<int>{0, 1, 2}, ams));
    const std::string gcode = Test::gcode(print);
    REQUIRE_FALSE(gcode.empty());
    const PrintedJob printed = read_job(print, gcode);
    CHECK(print.get_filament_nozzle_maps() == (ams ? std::vector<int>{1, 2, 3} : std::vector<int>{0, 1, 2}));
    CHECK(printed.tool_changes == 200);
    CHECK(purging_swaps(gcode) == 0);
    REQUIRE(printed.filament_grams.size() == 3);
    const std::array<double, 3> bambu_studio{9.27, 5.87, 5.83};
    for (size_t idx = 0; idx < 3; ++idx) {
        CAPTURE(idx, printed.filament_grams[idx]);
        CHECK_THAT(printed.filament_grams[idx], Catch::Matchers::WithinAbs(bambu_studio[idx], 0.015));
    }
    int layers = 0;
    for (const LayerTools &layer : print.get_tool_ordering()) {
        if (layer.extruders.size() != 3 || &layer == &print.get_tool_ordering().front())
            continue;
        ++layers;
        CHECK(layer.extruders[1] == 0);
    }
    CHECK(layers == 99);
}

TEST_CASE("Rack printers without an AMS ignore the AMS group of a manual grouping", "[MultiDiameter][AmsGroup]")
{
    // No AMS connected: every filament takes a fixed nozzle of its own, whatever filament_nozzle_map holds.
    auto sliced = [](const std::vector<int> &nozzle_map, bool ams) {
        Print print;
        Model model;
        three_objects(print, model, rack_ams_config(nozzle_map, ams));
        // The project settings in the header list the grouping input; the moves are what is compared.
        std::istringstream in(comparable_gcode(Test::gcode(print)));
        std::string        out;
        for (std::string line; std::getline(in, line);)
            if (line.find("; filament_nozzle_map = ") != 0 && line.find("; extruder_ams_count = ") != 0)
                out += line + "\n";
        return out;
    };
    const std::string plain = sliced({0, 0, 0}, false);
    REQUIRE_FALSE(plain.empty());
    CHECK(sliced({0, 0, 1}, false) == plain);
    CHECK(sliced({5, 5, 5}, false) == plain);
    // With an AMS connected and no filament in its group the grouping changes as in Bambu Studio.
    CHECK(sliced({1, 1, 1}, true) != plain);
}

TEST_CASE("Moving a filament to the other group of a rack printer with an AMS regroups the print", "[MultiDiameter][AmsGroup][Apply]")
{
    Print print;
    Model model;
    DynamicPrintConfig config = rack_ams_config({0, 0, 1}, true);
    three_objects(print, model, config);
    const std::string first = comparable_gcode(Test::gcode(print));
    REQUIRE(print.get_filament_nozzle_maps() == std::vector<int>{0, 0, 1});

    // The engine wrote the fixed filament back with its own nozzle: the same groups keep the G-code.
    config.option<ConfigOptionInts>("filament_nozzle_map")->values = {0, 0, 4};
    print.apply(model, config);
    CHECK(print.is_step_done(psWipeTower));

    // Filament 2 moved to the fixed nozzles.
    config.option<ConfigOptionInts>("filament_nozzle_map")->values = {0, 1, 1};
    print.apply(model, config);
    CHECK_FALSE(print.is_step_done(psWipeTower));
    const std::string moved = comparable_gcode(Test::gcode(print));
    CHECK(moved != first);
    CHECK(print.get_filament_nozzle_maps() == std::vector<int>{0, 1, 2});
}

// Bambu Studio's nozzle diameter mirror rows (Process > Quality and Strength): the read-only per-nozzle values of a
// layer height or line width follow its value, and so does the G-code of the objects of that nozzle.
// Reference: the Bambu Studio CLI multi-diameter job (w18/bsmd.sh, cubes 1 and 2 on 0.4 and 0.6), base and with one
// value changed: the most common outer wall (width, layer height) per filament and the filament weights.
TEST_CASE("Changing a mirrored value changes the G-code of the objects of each nozzle as in Bambu Studio", "[MultiDiameter][Mirror]")
{
    struct Job
    {
        std::string                            key, value;
        std::pair<double, double>              outer_04, outer_06;
        double                                 grams_04, grams_06;
    };
    const Job job = GENERATE(Job{"layer_height", "0.2", {0.42, 0.2}, {0.63, 0.3}, 6.97, 9.66},
                             Job{"layer_height", "0.16", {0.42, 0.16}, {0.63, 0.24}, 8.11, 10.17},
                             Job{"outer_wall_line_width", "0.5", {0.5, 0.2}, {0.75, 0.3}, 7.06, 9.81});
    CAPTURE(job.key, job.value);
    // The tower of the 0.16 mm job is deeper than the default position leaves room for.
    const DynamicPrintConfig config = reference_config({{job.key, job.value}, {"wipe_tower_x", "15"}, {"wipe_tower_y", "150"}});

    // The mirror row of the 0.6 nozzle shows what the 0.6 cube prints with.
    if (job.key == "layer_height")
        CHECK_THAT(config.opt_float("layer_height") * 0.6 / 0.4, Catch::Matchers::WithinAbs(job.outer_06.second, 1e-6));
    else
        CHECK_THAT(Flow::resolve_extrusion_width_for_nozzle(job.key, config, 0.4f, 0.6f, true),
                   Catch::Matchers::WithinAbs(job.outer_06.first, 1e-3));

    Print print;
    Model model;
    two_objects(print, model, config);
    const std::string gcode = Test::gcode(print);
    save_gcode("mirror_" + job.key + "_" + job.value + ".gcode", gcode);
    const PrintedJob printed = read_job(print, gcode);
    const auto it = printed.features.find("Outer wall");
    REQUIRE(it != printed.features.end());
    std::map<int, std::map<std::pair<double, double>, double>> outer;
    for (const auto &[key, value] : it->second)
        outer[std::get<1>(key)][{std::get<2>(key), std::get<3>(key)}] += value.first;
    auto most_common = [&](int tool) {
        std::pair<double, double> best{0., 0.};
        double                    length = -1.;
        for (const auto &[width_height, len] : outer[tool])
            if (len > length) {
                length = len;
                best   = width_height;
            }
        return best;
    };
    CHECK(most_common(0) == job.outer_04);
    CHECK(most_common(1) == job.outer_06);
    REQUIRE(printed.filament_grams.size() == 2);
    CAPTURE(printed.filament_grams[0], printed.filament_grams[1]);
    CHECK_THAT(printed.filament_grams[0], Catch::Matchers::WithinRel(job.grams_04, 0.03));
    CHECK_THAT(printed.filament_grams[1], Catch::Matchers::WithinRel(job.grams_06, 0.03));
}

// Bambu Studio 2.9.2 (Print::_make_wipe_tower): a first tower layer that prints no object and no support of its own is
// not a foundation, even once a virtual support layer is added there for the tower. The multi-diameter grid starts at
// 0.1 mm and the 0.4 cube at 0.18 mm with a 0.16 mm layer height: Bambu Studio hands 0.1 and 0.18 to the tool change
// at 0.26 mm, which prints both filaments 0.26 mm high, and lays the tower of the reference job (w18/bsmd.sh lh016)
// with 1452.4 / 1887.5 mm of filament above the first layer change. At 0.2 mm the 0.1 mm layer cannot join the 0.3 mm
// one and keeps its tower (1084.5 / 1703.1 mm).
TEST_CASE("The multi-diameter tower hands a tower-only first layer to the first tool change as Bambu Studio", "[MultiDiameter][WipeTower]")
{
    struct Job { std::string layer_height; bool prints_0_1; std::array<double, 2> tower_e; };
    const Job job = GENERATE(Job{"0.16", false, {1452.4, 1887.5}}, Job{"0.2", true, {1084.5, 1703.1}});
    CAPTURE(job.layer_height);
    const DynamicPrintConfig config = reference_config({{"layer_height", job.layer_height}, {"wipe_tower_x", "15"}, {"wipe_tower_y", "150"}});
    Print print;
    Model model;
    two_objects(print, model, config);
    const PrintedJob printed = read_job(print, Test::gcode(print));
    CHECK(printed.printed_z.count(100) == (job.prints_0_1 ? 1u : 0u));
    if (!job.prints_0_1) {
        // Both filaments lay the tower at 0.26 mm, 0.26 mm high.
        std::set<int> tools;
        for (const auto &[key, value] : printed.features.at("Prime tower"))
            if (std::get<0>(key) == 260) {
                tools.insert(std::get<1>(key));
                CHECK_THAT(std::get<3>(key), Catch::Matchers::WithinAbs(0.26, 1e-6));
            }
        CHECK(tools == std::set<int>{0, 1});
    }
    const std::map<int, double> tower = printed.feature_e("Prime tower");
    for (int tool = 0; tool < 2; ++tool) {
        CAPTURE(tool, tower.at(tool));
        CHECK_THAT(tower.at(tool), Catch::Matchers::WithinRel(job.tower_e[tool], 0.002));
    }
}

TEST_CASE("Nozzle diameters written with trailing zeros are the same size", "[MultiDiameter]")
{
    CHECK(MultiNozzleUtils::same_nozzle_diameter("0.40", "0.4"));
    CHECK(MultiNozzleUtils::same_nozzle_diameter("0.6", "0.60"));
    CHECK_FALSE(MultiNozzleUtils::same_nozzle_diameter("0.4", "0.6"));
    CHECK_FALSE(MultiNozzleUtils::same_nozzle_diameter("", "0.4"));
    CHECK_FALSE(MultiNozzleUtils::same_nozzle_diameter("0.4mm", "0.4"));
}

TEST_CASE("Multi diameter selections from a Bambu Studio project with two decimals slice like Orca's own", "[MultiDiameter]")
{
    // Bambu Studio stores the selected diameters with two decimals; the nozzle list of the grouping has "0.4".
    std::string gcode_bs, gcode_orca;
    for (const bool two_decimals : {true, false}) {
        DynamicPrintConfig config = p3c_config(two_decimals ? std::vector<std::string>{"0.40", "0.60"} : std::vector<std::string>{"0.4", "0.6"});
        REQUIRE(config.option<ConfigOptionStrings>("filament_diameter_map")->values.back() == (two_decimals ? "0.60" : "0.6"));
        Print print;
        Model model;
        two_parts(print, model, config, 9.6);
        const StringObjectException error = print.validate();
        CAPTURE(error.string);
        REQUIRE(error.string.empty());
        (two_decimals ? gcode_bs : gcode_orca) = Test::gcode(print);
    }
    // The config block echoes the selections as they were written; every printed line is the same.
    auto without_map = [](const std::string &gcode) {
        std::istringstream in(comparable_gcode(gcode));
        std::string        out;
        for (std::string line; std::getline(in, line);)
            if (line.find("; filament_diameter_map = ") != 0)
                out += line + "\n";
        return out;
    };
    CHECK(without_map(gcode_bs) == without_map(gcode_orca));
}

namespace {

// A filament the printer reports in a rack hotend.
FilamentGroupUtils::NozzleLoadedFilamentInfo loaded_in(int nozzle_id, const std::string &colour, const std::string &type = "PLA")
{
    FilamentGroupUtils::NozzleLoadedFilamentInfo info;
    info.nozzle_id   = nozzle_id;
    info.color       = FilamentGroupUtils::Color(colour);
    info.type        = type;
    info.is_support  = false;
    info.filament_id = "GFA00";
    info.valid       = true;
    return info;
}

// The three cubes of rack_ams_config in Auto For Match, with the printer's hotends loaded as given.
std::vector<int> matched_nozzles(const std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> &loaded, bool ams)
{
    Print print;
    Model model;
    DynamicPrintConfig config = rack_ams_config({0, 1, 2}, ams);
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = fmmAutoForMatch;
    print.set_nozzle_loaded_filament_info(loaded);
    three_objects(print, model, config);
    const std::string gcode = Test::gcode(print);
    REQUIRE_FALSE(gcode.empty());
    return print.get_filament_nozzle_maps();
}

} // namespace

// Bambu Studio 2.9.2 (calc_filament_group_for_nozzle_match): in Auto For Match a rack printer puts each filament on the
// hotend the printer reports loaded with the closest filament of its type, so it prints from the hotend its lane feeds.
TEST_CASE("Rack printers in Auto For Match print each filament with the hotend loaded with it", "[MultiDiameter][NozzleMatch]")
{
    // White, black and red cubes; the printer has red in hotend 4, white in hotend 2 and black in hotend 5.
    CHECK(matched_nozzles({loaded_in(4, "#FF0000"), loaded_in(2, "#FFFFFF"), loaded_in(5, "#000000")}, false) ==
          std::vector<int>{2, 5, 4});
    // The closest colour wins when none is the same.
    CHECK(matched_nozzles({loaded_in(6, "#EE1010"), loaded_in(3, "#F0F0F0"), loaded_in(0, "#101010")}, false) ==
          std::vector<int>{3, 0, 6});
}

TEST_CASE("Rack printers in Auto For Match put a filament no hotend is loaded with on a free hotend", "[MultiDiameter][NozzleMatch]")
{
    // Only black is loaded, in hotend 3; a PETG hotend takes nothing of the PLA job. White and red take free hotends,
    // the lowest first, as Bambu Studio.
    const std::vector<int> map = matched_nozzles({loaded_in(3, "#000000"), loaded_in(0, "#FFFFFF", "PETG")}, false);
    REQUIRE(map.size() == 3);
    CHECK(map[1] == 3);
    CHECK(map[0] != 3);
    CHECK(map[2] != 3);
    CHECK(map[0] != map[2]);
}

TEST_CASE("Rack printers in Auto For Match print the AMS trays of the AMS-fed hotend with it", "[MultiDiameter][NozzleMatch][AmsGroup]")
{
    // An AMS feeds hotend 0 with all three colours; red is also on the 3P lane of hotend 4. Hotend 0 holds the AMS
    // slots and the external spool, so white and black stay on it and red takes the hotend it is loaded in.
    CHECK(matched_nozzles({loaded_in(0, "#FFFFFF"), loaded_in(0, "#000000"), loaded_in(4, "#FF0000")}, true) ==
          std::vector<int>{0, 0, 4});
}

TEST_CASE("Rack printers without loaded hotends group Auto For Match to save flush", "[MultiDiameter][NozzleMatch]")
{
    // Bambu Studio: no printer data, or none for an installed hotend, groups as in Filament-Saving Mode: a hotend
    // for each cube spares the purges between them.
    const std::vector<int> plain = matched_nozzles({}, false);
    REQUIRE(plain.size() == 3);
    CHECK(std::set<int>(plain.begin(), plain.end()).size() == 3);
    CHECK(matched_nozzles({loaded_in(9, "#FF0000")}, false) == plain);
    auto invalid = loaded_in(2, "#FF0000");
    invalid.valid = false;
    CHECK(matched_nozzles({invalid}, false) == plain);
}

TEST_CASE("New filaments in the hotends of a rack printer regroup the print", "[MultiDiameter][NozzleMatch][Apply]")
{
    Print print;
    Model model;
    DynamicPrintConfig config = rack_ams_config({0, 1, 2}, false);
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = fmmAutoForMatch;
    const std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> loaded{loaded_in(4, "#FF0000"), loaded_in(2, "#FFFFFF"), loaded_in(5, "#000000")};
    print.set_nozzle_loaded_filament_info(loaded);
    three_objects(print, model, config);
    REQUIRE_FALSE(Test::gcode(print).empty());
    REQUIRE(print.get_filament_nozzle_maps() == std::vector<int>{2, 5, 4});

    // The same report keeps the plan.
    print.set_nozzle_loaded_filament_info(loaded);
    print.apply(model, config);
    CHECK(print.is_step_done(psWipeTower));

    // Red moved to hotend 6.
    print.set_nozzle_loaded_filament_info({loaded_in(6, "#FF0000"), loaded_in(2, "#FFFFFF"), loaded_in(5, "#000000")});
    print.apply(model, config);
    CHECK_FALSE(print.is_step_done(psWipeTower));
    REQUIRE_FALSE(Test::gcode(print).empty());
    CHECK(print.get_filament_nozzle_maps() == std::vector<int>{2, 5, 6});
}
