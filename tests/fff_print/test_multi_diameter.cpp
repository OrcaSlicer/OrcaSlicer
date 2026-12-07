#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "test_helpers.hpp"
#include "libslic3r/AdaptiveLayerMerge.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/Flow.hpp"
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
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace Slic3r;

namespace {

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
DynamicPrintConfig reference_config(std::initializer_list<ConfigBase::SetDeserializeItem> overrides = {})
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
    project.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    project.option<ConfigOptionStrings>("filament_diameter_map", true)->values = {"0.4", "0.6"};
    std::vector<Preset> filaments{*filament, *filament_06};
    DynamicPrintConfig config = PresetBundle::construct_full_config(printer, process_copy, project, filaments, true,
        std::vector<int>(2, 1), std::vector<int>(2, nvtStandard));
    config.option<ConfigOptionStrings>("filament_ids", true)->values.assign(2, filament->filament_id);
    config.option<ConfigOptionStrings>("filament_colour", true)->values = {"#FFFFFF", "#000000"};
    // Every filament keeps a hotend of its own, so nothing is flushed between them.
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values.assign(4, 100.);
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
            CHECK(hotend == hotend_of_filament[active]);
            CHECK(nozzle_id == hotend_of_filament[active]);
            if (emitted.empty() || emitted.back() != unsigned(active))
                emitted.push_back(unsigned(active));
        }
        if (line.cmd_is("M620.6")) {
            float hotend = -1;
            REQUIRE(line.has_value('H', hotend));
            REQUIRE(active >= 0);
            CHECK_THAT(double(hotend), Catch::Matchers::WithinAbs(double(hotend_of_filament[active]), 1e-6));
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
    // The bed-contact bands end at 0.2 mm (0.4 nozzle) and 0.3 mm (0.6 nozzle). Both are first layer
    // extrusions: the part cooling fan stays off until the grid layer above them.
    const size_t first_fan  = gcode.find("\nM106 S2");
    const size_t above_band = gcode.find("; Z_HEIGHT: 0.4\n");
    REQUIRE(above_band != std::string::npos);
    REQUIRE(first_fan != std::string::npos);
    CHECK(first_fan > gcode.find("; Z_HEIGHT: 0.3\n"));
    CHECK(first_fan < above_band);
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
    // The 0.6 nozzle merges three 0.1 mm grid steps, which is the layer height of the 0.6 preset.
    bool found_band = false;
    for (const Layer *layer : print.objects().front()->layers())
        for (const LayerRegion *layerm : layer->regions())
            for (const AdaptiveMergePatch &patch : layerm->adaptive_merge_patches)
                if (patch.group_top && !patch.area().empty()) {
                    CHECK_THAT(patch.merged_height, Catch::Matchers::WithinAbs(single.opt_float("layer_height"), 1e-6));
                    found_band = true;
                }
    CHECK(found_band);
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
    const std::string feature = GENERATE(std::string("spiral vase"), std::string("skirts"), std::string("this prime tower type"),
        std::string("brims"), std::string("supports or rafts"), std::string("variable layer height"),
        std::string("different nozzle diameters within one region"), std::string("layer height grid"));
    DynamicPrintConfig config = p3c_config({"0.4", "0.6"});
    if (feature == "spiral vase") config.set_deserialize_strict("spiral_mode", "1");
    if (feature == "skirts") config.set_deserialize_strict("skirt_loops", "1");
    if (feature == "this prime tower type") config.set_deserialize_strict({{"enable_prime_tower", "1"}, {"wipe_tower_type", "type2"}});
    if (feature == "brims") config.set_deserialize_strict({{"brim_type", "outer_only"}, {"brim_width", "4"}});
    if (feature == "supports or rafts") config.set_deserialize_strict("enable_support", "1");
    if (feature == "different nozzle diameters within one region") config.set_deserialize_strict("sparse_infill_filament_id", "2");
    // 0.4 mm layers make 0.2 mm grid steps, beyond what the 0.2 mm grid nozzle prints.
    if (feature == "layer height grid") config.set_deserialize_strict("layer_height", "0.4");
    Print print;
    Model model;
    two_parts(print, model, config);
    // Only printers of other vendors build the type 2 tower.
    if (feature == "this prime tower type")
        print.is_BBL_printer() = false;
    if (feature == "variable layer height") {
        model.objects.front()->layer_height_profile.set({0., 0.2, 6., 0.2});
        print.apply(model, config);
    }
    const StringObjectException error = print.validate();
    CAPTURE(feature, error.string);
    const std::string expected = feature == "layer height grid" ?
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
    CHECK(gcode.find("; MD_TOOL 0 6 6") != std::string::npos);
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
    CHECK(gcode.find("; MD_TOOL 0 0 0") != std::string::npos);
    CHECK(gcode.find("; MD_TOOL 1 2 2") != std::string::npos);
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
};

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
    });
    return job;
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
    // a shared height and the top. The tower foundation at the first 0.1 mm grid step is one more. A grid layer
    // no nozzle prints on is no layer.
    CHECK(job.printed_z.size() == 134);
    CHECK(job.layer_changes == int(job.printed_z.size()));
    CHECK(*job.printed_z.begin() == 100);
    CHECK(gcode.find("; total layer number: 134\n") != std::string::npos);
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

TEST_CASE("Multi diameter grid layers that print nothing are no layer changes", "[MultiDiameter]")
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
    CHECK(job.layer_changes == int(job.printed_z.size()));
    CHECK(gcode.find("; total layer number: " + std::to_string(job.printed_z.size()) + "\n") != std::string::npos);
}

TEST_CASE("Multi diameter mode rejects the brim the automatic brim lays", "[MultiDiameter]")
{
    // The 0.2 nozzle prints the first grid layer, which is where the brim is laid.
    DynamicPrintConfig config = p3c_config({"0.2"});
    config.set_deserialize_strict("brim_type", "auto_brim");
    // A thin tall column gets a brim, a cube does not.
    const bool column = GENERATE(false, true);
    CAPTURE(column);
    // The GUI hands the automatic brim the fastest print speed.
    const double max_speed = Model::printSpeedMap.maxSpeed;
    Model::printSpeedMap.maxSpeed = 250.;
    Print print;
    Model model;
    print.is_BBL_printer() = true;
    Test::init_print({Test::cube(6.)}, print, model, config);
    if (column)
        model.objects.front()->scale(Vec3d(0.5, 0.5, 20.));
    print.apply(model, config);
    print.set_status_silent();
    REQUIRE(print.validate().string.empty());
    if (column)
        CHECK_THROWS_WITH(print.process(), Catch::Matchers::StartsWith("Multi-diameter mode does not support brims yet."));
    else
        CHECK_NOTHROW(print.process());
    Model::printSpeedMap.maxSpeed = max_speed;
}
