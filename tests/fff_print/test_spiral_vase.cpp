#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/GCode/SpiralVase.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

// The extrusion moves of `gcode`.
std::vector<GCodeReader::GCodeLine> extrusions(const PrintConfig &config, const std::string &gcode)
{
    std::vector<GCodeReader::GCodeLine> out;
    GCodeReader reader;
    reader.apply_config(config);
    reader.parse_buffer(gcode, [&out](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.extruding(self))
            out.push_back(line);
    });
    return out;
}

} // namespace

TEST_CASE("Range spiral keeps the line profile after the connector", "[SpiralVase][Overhang][Regression]")
{
    const std::string space = GENERATE(std::string(), std::string(" "));
    const std::string tag = ";" + space + "OVERHANG_LINE:" + space;
    const std::string profile = tag + "4,0,0,20\n" + tag + "4,2,50,80\n";
    const std::string marker = ";" + space + "OVERHANG_LINE_APPLY";
    PrintConfig config;
    config.spiral_mode.value = false;
    config.use_relative_e_distances.value = true;
    SpiralVase vase(config);
    vase.process_layer("G1 X0 Y0 Z0.2\n", false);
    vase.enable(true);
    const std::string output = vase.process_layer("G1 Z0.4\nG1 X2 Y0 F3000\n" + profile +
        "G1 F600\nG1 X2 Y4 E1 ;wall " + marker + "\n", false);
    const auto moves = extrusions(config, output);
    REQUIRE(moves.size() == 2);
    CHECK(moves.front().comment().find("wall") != std::string_view::npos);
    CHECK(moves.front().comment().find("OVERHANG_LINE_APPLY") == std::string_view::npos);
    CHECK(moves.back().raw().find(marker) != std::string::npos);
    REQUIRE(output.find(profile) != std::string::npos);
    CHECK(output.find(moves.front().raw()) < output.find(profile));
    CHECK(output.find(profile) < output.find(moves.back().raw()));
}

TEST_CASE("Spiral vase keeps the selected coordinate and extrusion precision", "[SpiralVase][Regression]")
{
    const bool high_precision = GENERATE(false, true);
    CAPTURE(high_precision);
    PrintConfig config;
    config.high_precision_gcode.value        = high_precision;
    config.use_relative_e_distances.value    = true;
    config.spiral_mode_smooth.value          = false;
    config.spiral_starting_flow_ratio.value  = 0.5;
    config.spiral_finishing_flow_ratio.value = 0.5;
    config.resolution.value                  = 0.001;

    SpiralVase vase(config);
    vase.process_layer("G1 X0 Y0 Z0.2\n", false);

    // The first spiral layer ramps Z up from 0.2 and the flow up from half. A third of the way along,
    // Z is 0.2 + 0.02 / 3 and E is 0.001234 * (0.5 + 0.5 / 3).
    vase.enable(true);
    const std::vector<GCodeReader::GCodeLine> first = extrusions(config,
        vase.process_layer("G1 Z0.22\nG1 X1 Y0 E0.001234 F3600\nG1 X1 Y2 E0.002468\n", false));
    REQUIRE(first.size() == 2);
    CHECK_THAT(first.front().precise_value(Z), Catch::Matchers::WithinAbs(high_precision ? 0.2067 : 0.207, 1e-9));
    CHECK_THAT(first.front().precise_value(E), Catch::Matchers::WithinAbs(high_precision ? 0.000823 : 0.00082, 1e-9));

    // The last layer is followed by a copy of its moves whose flow ramps down to half.
    // Halfway along, E is 0.001236 * (0.5 + 0.5 * 0.5).
    vase.enable(true);
    const std::vector<GCodeReader::GCodeLine> last = extrusions(config,
        vase.process_layer("G1 Z0.24\nG1 X1 Y0 E0.001236\nG1 X1 Y2 E0.002468\n", true));
    REQUIRE(last.size() == 4);
    CHECK_THAT(last[2].precise_value(E), Catch::Matchers::WithinAbs(high_precision ? 0.000927 : 0.00093, 1e-9));
}

TEST_CASE("Spiral vase leaves the moves of custom G-code in relative positioning as they are", "[SpiralVase][Regression]")
{
    PrintConfig config;
    config.use_relative_e_distances.value = true;
    config.spiral_mode_smooth.value       = false;
    config.resolution.value               = 0.001;

    SpiralVase vase(config);
    vase.process_layer("G1 X0 Y0 Z0.2\n", false);

    // Layer change G-code that lifts the nozzle by 2 mm and lowers it again, in relative positioning.
    vase.enable(true);
    const std::string gcode = vase.process_layer("G1 Z0.22\nG91\nG1 Z2\nG1 Z-2\nG90\nG1 X1 Y0 E0.001234 F3600\nG1 X1 Y2 E0.002468\n", false);
    CHECK_THAT(gcode, Catch::Matchers::ContainsSubstring("G91\nG1 Z2\nG1 Z-2\nG90\n"));
    // The spiral still ramps Z up from 0.2: a third of the way along, Z is 0.2 + 0.02 / 3.
    const std::vector<GCodeReader::GCodeLine> moves = extrusions(config, gcode);
    REQUIRE(moves.size() == 2);
    CHECK_THAT(moves.front().precise_value(Z), Catch::Matchers::WithinAbs(0.207, 1e-9));
}

TEST_CASE("Spiral vase ramps Z up to the layer top when the layer has a segment shorter than the resolution allows", "[SpiralVase][Regression]")
{
    PrintConfig config;
    config.use_relative_e_distances.value = true;
    config.spiral_mode_smooth.value       = false;
    // Extrusions shorter than twice the resolution (0.2 mm) are dropped from the spiral.
    config.resolution.value               = 0.1;

    SpiralVase vase(config);
    vase.process_layer("G1 X0 Y0 Z0.2\n", false);

    // A layer from Z 0.2 to 0.4: 10 mm, a 0.1 mm segment that is dropped, then 10 mm.
    // The last extrusion has to end at the layer top, so the next layer change is not a Z-only move.
    vase.enable(true);
    const std::vector<GCodeReader::GCodeLine> moves = extrusions(config,
        vase.process_layer("G1 Z0.4\nG1 X10 Y0 E0.5 F3600\nG1 X10.1 Y0 E0.005\nG1 X10.1 Y10 E0.5\n", false));
    REQUIRE(moves.size() == 2);
    CHECK_THAT(moves.back().precise_value(Z), Catch::Matchers::WithinAbs(0.4, 1e-6));
}

TEST_CASE("Spiral vase mode warns about an object that overrides infill, walls or top shells", "[SpiralVase]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "spiral_mode",           1 },
        { "sparse_infill_density", "0%" },
        { "wall_loops",            1 },
        { "top_shell_layers",      0 },
        { "layer_change_gcode",    "G92 E0\n" }, // validate() relative-E reset
    });
    const auto [opt_key, value] = GENERATE(table<std::string, std::string>({
        { "",                      "" }, // no override: the vase-ready global config applies
        { "sparse_infill_density", "13%" },
        { "wall_loops",            "2" },
        { "top_shell_layers",      "3" },
    }));
    CAPTURE(opt_key);
    std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides(1);
    if (!opt_key.empty())
        overrides.front().emplace_back(opt_key, value);

    Print print;
    Model model;
    init_print({cube(20)}, print, model, config, &overrides);

    std::vector<StringObjectException> warnings;
    REQUIRE(print.validate(&warnings).string.empty());
    const PrintObject *object = print.objects().front();
    const auto warning = std::find_if(warnings.begin(), warnings.end(),
                                      [object](const StringObjectException &w) { return w.object == object; });
    if (opt_key.empty()) {
        CHECK(warning == warnings.end());
    } else {
        REQUIRE(warning != warnings.end());
        CHECK(warning->opt_key == opt_key);
    }
}

namespace {

ModelConfig make_spiral_range_config()
{
    DynamicPrintConfig dcfg;
    dcfg.set_deserialize_strict({
        { "range_spiral_mode", true },
        { "layer_height", 0.2 },
    });
    ModelConfig cfg;
    cfg.assign_config(dcfg);
    return cfg;
}

void add_height_range(ModelObject &obj, double z_min, double z_max, const ModelConfig &cfg)
{
    obj.layer_config_ranges[{z_min, z_max}] = cfg;
}

DynamicPrintConfig base_spiral_test_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height", 0.2 },
        { "initial_layer_print_height", 0.2 },
        { "layer_change_gcode", "G92 E0\n" },
        { "wall_loops", 1 },
        { "top_shell_layers", 0 },
        { "sparse_infill_density", 0 },
        { "spiral_mode", false },
    });
    return config;
}

DynamicPrintConfig merged_spiral_test_config(const DynamicPrintConfig &config_in)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.apply(config_in);
    return config;
}

void setup_spiral_print(Print &print, Model &model, const DynamicPrintConfig &config_in, bool validate = true)
{
    init_print(std::vector<TriangleMesh>{Slic3r::Test::cube(20)}, print, model,
               merged_spiral_test_config(config_in), nullptr, false);
    if (validate)
        REQUIRE(print.validate().string.empty());
}

void apply_print_config(Print &print, Model &model, const DynamicPrintConfig &config_in)
{
    print.apply(model, merged_spiral_test_config(config_in));
}

} // namespace

TEST_CASE("layer_z_in_height_range boundaries", "[SpiralVase][unit]")
{
    const t_layer_height_range range{ 5.0, 10.0 };

    REQUIRE(layer_z_in_height_range(5.0, range));
    REQUIRE(layer_z_in_height_range(9.99, range));
    REQUIRE_FALSE(layer_z_in_height_range(10.0, range));
    REQUIRE_FALSE(layer_z_in_height_range(4.99, range));
    REQUIRE_FALSE(layer_z_in_height_range(10.0 - EPSILON, range));
    REQUIRE(layer_z_in_height_range(5.0 + EPSILON, range));
}

TEST_CASE("dynamic_config_range_spiral_mode", "[SpiralVase][unit]")
{
    REQUIRE_FALSE(dynamic_config_range_spiral_mode(nullptr));

    DynamicPrintConfig empty;
    REQUIRE_FALSE(dynamic_config_range_spiral_mode(&empty));

    DynamicPrintConfig off;
    off.set_deserialize_strict({ { "range_spiral_mode", false } });
    REQUIRE_FALSE(dynamic_config_range_spiral_mode(&off));

    DynamicPrintConfig on;
    on.set_deserialize_strict({ { "range_spiral_mode", true } });
    REQUIRE(dynamic_config_range_spiral_mode(&on));
}

TEST_CASE("range_spiral keys in print_options", "[SpiralVase][unit]")
{
    const std::vector<std::string> &opts = Preset::print_options();
    auto has_opt = [&opts](const char *key) {
        return std::find(opts.begin(), opts.end(), key) != opts.end();
    };
    REQUIRE(has_opt("range_spiral_mode"));
    REQUIRE(has_opt("range_spiral_mode_smooth"));
    REQUIRE(has_opt("range_spiral_max_xy_smoothing"));
    REQUIRE(has_opt("range_spiral_starting_flow_ratio"));
    REQUIRE(has_opt("range_spiral_finishing_flow_ratio"));
}

TEST_CASE("has_spiral_mode without height ranges", "[SpiralVase][validate]")
{
    Model    model;
    Print    print;
    const DynamicPrintConfig config = base_spiral_test_config();
    setup_spiral_print(print, model, config);
    REQUIRE_FALSE(print.has_spiral_mode());
}

TEST_CASE("has_spiral_mode with one spiral height range", "[SpiralVase][validate]")
{
    Model    model;
    Print    print;
    const DynamicPrintConfig config = base_spiral_test_config();
    setup_spiral_print(print, model, config, /*validate*/ false);
    add_height_range(*model.objects.front(), 5.0, 10.0, make_spiral_range_config());
    apply_print_config(print, model, config);
    REQUIRE(print.has_spiral_mode());
}

TEST_CASE("validate allows two non-overlapping spiral height ranges", "[SpiralVase][validate]")
{
    Model    model;
    Print    print;
    const DynamicPrintConfig config = base_spiral_test_config();
    setup_spiral_print(print, model, config, /*validate*/ false);
    ModelObject &object = *model.objects.front();
    const ModelConfig spiral_cfg = make_spiral_range_config();
    add_height_range(object, 5.0, 10.0, spiral_cfg);
    add_height_range(object, 12.0, 17.0, spiral_cfg);
    apply_print_config(print, model, config);

    const StringObjectException err = print.validate();
    REQUIRE(err.string.empty());
}

TEST_CASE("has_spiral_mode with global spiral_mode", "[SpiralVase][validate]")
{
    Model    model;
    Print    print;
    DynamicPrintConfig config = base_spiral_test_config();
    config.set_deserialize_strict({ { "spiral_mode", true } });
    setup_spiral_print(print, model, config);
    REQUIRE(print.has_spiral_mode());
}

TEST_CASE("range spiral vase slicing on height bands", "[SpiralVase][slice]")
{
    Model    model;
    Print    print;
    const DynamicPrintConfig config = base_spiral_test_config();
    setup_spiral_print(print, model, config);
    ModelObject &object = *model.objects.front();
    const ModelConfig spiral_cfg = make_spiral_range_config();
    add_height_range(object, 5.0, 10.0, spiral_cfg);
    add_height_range(object, 12.0, 17.0, spiral_cfg);
    apply_print_config(print, model, config);
    print.process();

    const PrintObject &print_object = *print.objects().front();
    REQUIRE_FALSE(print_object.layers().empty());

    const Layer *in_band  = nullptr;
    const Layer *out_band = nullptr;
    for (const Layer *layer : print_object.layers()) {
        if (layer_z_in_height_range(layer->slice_z, { 5.0, 10.0 }) && in_band == nullptr)
            in_band = layer;
        if (layer->print_z > 10.5 && layer->print_z < 11.5 && out_band == nullptr)
            out_band = layer;
    }
    REQUIRE(in_band != nullptr);
    REQUIRE(out_band != nullptr);
    REQUIRE(in_band->any_spiral_vase_active());
    REQUIRE_FALSE(out_band->any_spiral_vase_active());

    bool checked_spiral_geometry = false;
    for (const LayerRegion *layerm : in_band->regions()) {
        if (layerm->slices.empty())
            continue;
        REQUIRE(layerm->perimeters.items_count() == 1);
        REQUIRE(layerm->fills.items_count() == 0);
        checked_spiral_geometry = true;
    }
    REQUIRE(checked_spiral_geometry);
}

TEST_CASE("Spiral height bands keep their contours and preserve normal infill outside the bands", "[SpiralVase][Regression]")
{
    Model model;
    Print print;
    DynamicPrintConfig config = base_spiral_test_config();
    config.set_deserialize_strict({
        { "wall_loops", 2 }, { "sparse_infill_density", 15 },
        { "top_shell_layers", 3 }, { "bottom_shell_layers", 3 },
    });
    setup_spiral_print(print, model, config);
    add_height_range(*model.objects.front(), 5., 10., make_spiral_range_config());
    add_height_range(*model.objects.front(), 12., 17., make_spiral_range_config());
    apply_print_config(print, model, config);
    REQUIRE(print.validate().string.empty());
    print.process();

    size_t spiral_layers = 0;
    bool normal_infill_below = false;
    bool normal_infill_between = false;
    for (const Layer *layer : print.objects().front()->layers()) {
        size_t perimeters = 0;
        size_t fills = 0;
        for (const LayerRegion *region : layer->regions()) {
            perimeters += region->perimeters.items_count();
            fills += region->fills.items_count();
        }
        if (layer->any_spiral_vase_active()) {
            CAPTURE(layer->print_z, layer->slice_z);
            ++spiral_layers;
            REQUIRE_FALSE(layer->lslices.empty());
            REQUIRE(perimeters == 1);
            REQUIRE(fills == 0);
        } else if (layer->print_z > 2. && layer->print_z < 4.) {
            normal_infill_below |= fills > 0;
        } else if (layer->print_z > 10.5 && layer->print_z < 11.5) {
            normal_infill_between |= fills > 0;
        }
    }
    REQUIRE(spiral_layers > 0);
    REQUIRE(normal_infill_below);
    REQUIRE(normal_infill_between);
}

TEST_CASE("Spiral height bands emit rising extrusion only inside each selected band", "[SpiralVase][Regression]")
{
    const bool relative_e = GENERATE(true, false);
    Model model;
    Print print;
    DynamicPrintConfig config = base_spiral_test_config();
    config.set_deserialize_strict({
        { "wall_loops", 2 }, { "sparse_infill_density", 15 },
        { "top_shell_layers", 3 }, { "bottom_shell_layers", 3 },
        { "use_relative_e_distances", relative_e },
        { "layer_change_gcode", relative_e ? "G92 E0\n" : "" },
    });
    setup_spiral_print(print, model, config);
    add_height_range(*model.objects.front(), 5., 10., make_spiral_range_config());
    add_height_range(*model.objects.front(), 12., 17., make_spiral_range_config());
    apply_print_config(print, model, config);
    REQUIRE(print.validate().string.empty());
    const std::string output = gcode(print);
    GCodeReader reader;
    reader.apply_config(print.config());
    size_t first_band_moves = 0;
    size_t second_band_moves = 0;
    reader.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (!line.cmd_is("G1") || !line.extruding(self) || line.dist_XY(self) <= EPSILON || !line.has(Z))
            return;
        const double z = line.new_Z(self);
        REQUIRE(z >= 5. - EPSILON);
        REQUIRE(z <= 17. + EPSILON);
        if (z <= 10. + EPSILON)
            ++first_band_moves;
        else {
            REQUIRE(z >= 12. - EPSILON);
            ++second_band_moves;
        }
        REQUIRE(line.dist_Z(self) >= -EPSILON);
    });
    REQUIRE(first_band_moves > 0);
    REQUIRE(second_band_moves > 0);
}

TEST_CASE("Spiral height bands use their own flow configuration", "[SpiralVase][Regression]")
{
    Model model;
    Print print;
    const DynamicPrintConfig config = base_spiral_test_config();
    setup_spiral_print(print, model, config);
    ModelConfig first_band = make_spiral_range_config();
    first_band.set_key_value("range_spiral_starting_flow_ratio", new ConfigOptionFloat(0.25));
    ModelConfig second_band = make_spiral_range_config();
    second_band.set_key_value("range_spiral_starting_flow_ratio", new ConfigOptionFloat(0.75));
    add_height_range(*model.objects.front(), 5., 10., first_band);
    add_height_range(*model.objects.front(), 12., 17., second_band);
    apply_print_config(print, model, config);
    print.process();

    size_t checked_layers = 0;
    for (const Layer *layer : print.objects().front()->layers()) {
        if (!layer->any_spiral_vase_active())
            continue;
        CAPTURE(layer->slice_z);
        size_t active_regions = 0;
        for (const LayerRegion *region : layer->regions()) {
            if (!region->is_spiral_vase_active())
                continue;
            ++active_regions;
            const double expected = layer->slice_z < 10. ? 0.25 : 0.75;
            CHECK_THAT(region->region().config().range_spiral_starting_flow_ratio.value,
                       Catch::Matchers::WithinAbs(expected, 1e-6));
        }
        REQUIRE(active_regions == 1);
        ++checked_layers;
    }
    REQUIRE(checked_layers > 0);
}

TEST_CASE("Global spiral vase mode still prints the last bottom layer as a top surface", "[SpiralVase][Regression]")
{
    const int bottom_layers = 3;
    Print print;
    init_and_process_print({cube(20)}, print, {
        { "spiral_mode", true }, { "wall_loops", 1 }, { "top_shell_layers", 0 },
        { "sparse_infill_density", 0 }, { "bottom_shell_layers", bottom_layers }, { "bottom_shell_thickness", 0 },
        { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 },
        { "layer_change_gcode", "G92 E0\n" },
    });
    const auto &layers = print.objects().front()->layers();
    REQUIRE(int(layers.size()) > bottom_layers + 1);
    const auto has_role = [](const Layer *layer, ExtrusionRole role) {
        for (const LayerRegion *region : layer->regions())
            for (const ExtrusionEntity *entity : region->fills.flatten().entities)
                if (entity->role() == role)
                    return true;
        return false;
    };
    // The floor seen inside the vase is the last of the bottom layers. The spiral starts above it.
    for (int i = 0; i < bottom_layers; ++i) {
        CAPTURE(i);
        CHECK(has_role(layers[i], erTopSolidInfill) == (i == bottom_layers - 1));
        CHECK_FALSE(layers[i]->any_spiral_vase_active());
    }
    CHECK(layers[bottom_layers]->any_spiral_vase_active());
}

TEST_CASE("A filament change inside a spiral height band prints its layer flat and spirals again above it", "[SpiralVase][Slice]")
{
    const double layer_height = 0.2;
    const double band_bottom  = 5.;
    const double band_top     = 10.;
    const double change_z     = 7.4; // inside the band
    // The custom G-code lifts the nozzle in relative positioning and lowers it again.
    const std::string lift = "G91\nG1 Z2 F600\nG1 Z-2 F600\nG90\n";
    DynamicPrintConfig config = multifilament_config(2, {
        { "layer_height", layer_height }, { "initial_layer_print_height", layer_height },
        { "layer_change_gcode", "G92 E0\n" }, { "change_filament_gcode", lift },
        { "enable_prime_tower", false }, { "spiral_mode", false },
        { "wall_loops", 2 }, { "sparse_infill_density", 15 },
        { "top_shell_layers", 3 }, { "bottom_shell_layers", 3 },
    });
    Print print;
    Model model;
    init_print({cube(20)}, print, model, config);
    add_height_range(*model.objects.front(), band_bottom, band_top, make_spiral_range_config());
    CustomGCode::Info &custom = model.plates_custom_gcodes[model.curr_plate_index];
    custom.mode = CustomGCode::MultiAsSingle;
    custom.gcodes.push_back({ change_z, CustomGCode::ToolChange, 2, "", "" });
    print.apply(model, config);
    REQUIRE(print.validate().string.empty());
    const std::string output = gcode(print);

    // The lift of the filament change is left as it is.
    CHECK_THAT(output, Catch::Matchers::ContainsSubstring(lift));

    // A spiral layer rises while it extrudes, a flat layer extrudes at one height.
    const auto rising_moves = [&](double print_z) {
        GCodeReader reader;
        reader.apply_config(print.config());
        size_t rising = 0;
        reader.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
            if (!line.cmd_is("G1") || !line.extruding(self) || line.dist_XY(self) <= EPSILON)
                return;
            const double z = line.new_Z(self);
            if (z > print_z - layer_height + 0.01 && z < print_z - 0.01)
                ++rising;
        });
        return rising;
    };
    CHECK(rising_moves(change_z - layer_height) > 0);
    CHECK(rising_moves(change_z) == 0);
    CHECK(rising_moves(change_z + layer_height) > 0);
}

TEST_CASE("A spiral height band that shares layers with the prime tower raises a slicing warning", "[SpiralVase][Slice]")
{
    const double band_bottom = 5.;
    const double band_top    = 10.;
    // The prime tower is printed up to the last filament change. Without sparse layers it is printed
    // on the layers with a filament change only.
    const auto [prime_tower, sparse_layers, change_z, expect_warning] = GENERATE(table<bool, bool, double, bool>({
        { true,  true,  12., true  }, // the tower passes through the band
        { true,  true,  7.4, true  }, // the tower ends inside the band
        { true,  true,  2.,  false }, // the tower ends below the band
        { true,  false, 12., false }, // no tower layer in the band
        { false, true,  12., false }, // no tower
    }));
    CAPTURE(prime_tower, sparse_layers, change_z);
    DynamicPrintConfig config = multifilament_config(2, {
        { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 }, { "layer_change_gcode", "G92 E0\n" },
        { "enable_prime_tower", prime_tower }, { "wipe_tower_no_sparse_layers", !sparse_layers }, { "spiral_mode", false },
        { "printable_area", "0x0,250x0,250x250,0x250" }, { "wipe_tower_x", "170" }, { "wipe_tower_y", "170" },
        { "wall_loops", 2 }, { "sparse_infill_density", 15 },
        { "top_shell_layers", 3 }, { "bottom_shell_layers", 3 },
    });
    Print print;
    Model model;
    init_print({cube(20)}, print, model, config);
    add_height_range(*model.objects.front(), band_bottom, band_top, make_spiral_range_config());
    CustomGCode::Info &custom = model.plates_custom_gcodes[model.curr_plate_index];
    custom.mode = CustomGCode::MultiAsSingle;
    custom.gcodes.push_back({ change_z, CustomGCode::ToolChange, 2, "", "" });
    print.apply(model, config);
    REQUIRE(print.validate().string.empty());
    const std::string output = gcode(print);

    std::string warnings;
    for (const auto &warning : print.step_state_with_warnings(psWipeTower).warnings)
        warnings += warning.message;
    CHECK((warnings.find("spiral vase height range") != std::string::npos) == expect_warning);

    // The warning is true: the band layers that share their height with the tower are flat. Without
    // the warning the band spirals.
    const double shared_top = change_z > band_bottom ? std::min(change_z, band_top) : band_top;
    GCodeReader reader;
    reader.apply_config(print.config());
    size_t rising = 0;
    reader.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (!line.cmd_is("G1") || !line.extruding(self) || line.dist_XY(self) <= EPSILON)
            return;
        const double z      = line.new_Z(self);
        const double within = z / 0.2 - std::floor(z / 0.2 + 1e-6);
        if (z > band_bottom + 0.2 && z < shared_top && within > 0.05 && within < 0.95)
            ++rising;
    });
    CHECK((rising == 0) == expect_warning);
}

// SpiralVase rewrites every Z move of a layer it spirals, so a lift in the filament change G-code
// once drove the nozzle down into the print (#8387). The layer holding the change must stay flat.
TEST_CASE("A filament change in spiral vase mode prints its layer flat and the spiral resumes above it", "[SpiralVase][Regression]")
{
    const DynamicPrintConfig config = multifilament_config(2, {
        { "spiral_mode",           1 },
        { "sparse_infill_density", "0%" },
        { "wall_loops",            1 },
        { "top_shell_layers",      0 },
        { "skirt_loops",           0 },
        { "brim_type",             "no_brim" },
        { "layer_change_gcode",    "G92 E0\n" },
        // Lift and leave the print, as a change macro that purges elsewhere does.
        { "change_filament_gcode", "G1 Z{max_layer_z + 3} F600\nG1 X5 Y5 F3000\n" },
    });
    Print print;
    Model model;
    init_print({cube(20)}, print, model, config);
    CustomGCode::Info &ticks = model.plates_custom_gcodes[model.curr_plate_index];
    ticks.mode = CustomGCode::MultiAsSingle; // a one-filament plate, as the layer slider stores it
    ticks.gcodes.push_back({ 5.0, CustomGCode::ToolChange, 2, "", "" });
    print.apply(model, print.full_print_config());
    const std::string out = gcode(print);

    // The Z of each extrusion after the change, grouped by layer, the change layer first.
    std::vector<std::vector<double>> layers;
    bool changed = false;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_buffer(out, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.cmd() == "T1") {
            changed = true;
            layers.emplace_back();
        } else if (changed && line.comment().substr(0, 2) == "Z:")
            layers.emplace_back();
        else if (changed && line.extruding(self) && line.dist_XY(self) > 0)
            layers.back().push_back(line.new_Z(self));
    });
    REQUIRE(changed);
    REQUIRE(layers.size() > 2);

    const std::vector<double> &change_layer = layers.front();
    REQUIRE_FALSE(change_layer.empty());
    CHECK_THAT(change_layer.front(), Catch::Matchers::WithinAbs(5.0, 1e-6));
    for (double z : change_layer)
        CHECK_THAT(z, Catch::Matchers::WithinAbs(change_layer.front(), 1e-6));

    const std::vector<double> &next_layer = layers[1];
    REQUIRE_FALSE(next_layer.empty());
    CHECK(next_layer.back() > next_layer.front()); // spiralling again

    double last_z = change_layer.front();
    for (const std::vector<double> &layer : layers)
        for (double z : layer) {
            CHECK(z >= last_z - 1e-6);
            last_z = z;
        }
}
