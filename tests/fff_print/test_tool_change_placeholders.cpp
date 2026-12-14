// The placeholders change_filament_gcode sees on a tool change: the wipe tower sets them for the tool
// changes it plans and GCode::set_extruder sets them for every other one. Both must offer the same keys
// with the same values, so the lines below are the values each path writes for the same print.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "test_helpers.hpp"

#include <cstddef>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

// The keys both tool-change paths set, and how change_filament_gcode reads each one.
const std::vector<std::string> scalar_keys = {
    "previous_extruder", "next_extruder", "current_hotend", "next_hotend", "current_nozzle_id", "next_nozzle_id",
    "current_filament_id", "next_filament_id", "old_extruder_variant", "new_extruder_variant", "layer_num", "layer_z",
    "toolchange_z", "outer_wall_volumetric_speed", "max_layer_z", "relative_e_axis", "toolchange_count", "fan_speed",
    "old_retract_length", "new_retract_length", "filament_retract_length_nc", "old_retract_length_toolchange",
    "new_retract_length_toolchange", "new_extruder_retracted_length", "old_filament_temp", "new_filament_temp",
    "x_after_toolchange", "y_after_toolchange", "z_after_toolchange", "first_flush_volume", "second_flush_volume",
    "old_filament_e_feedrate", "new_filament_e_feedrate", "travel_point_1_x", "travel_point_1_y", "travel_point_2_x",
    "travel_point_2_y", "travel_point_3_x", "travel_point_3_y", "flush_length", "wipe_avoid_perimeter", "wipe_avoid_pos_x",
    "is_prime_tower_interface", "filament_tower_interface_purge_volume", "filament_tower_interface_print_temp",
    "flush_length_1", "flush_length_2", "flush_length_3", "flush_length_4",
    // The position where the nozzle waits to heat, under both names.
    "wipe_tower_wait_pos_x", "wipe_tower_wait_pos_y", "wipe_tower_wait_pos_valid", "wipe_tower_center_pos_x",
    "wipe_tower_center_pos_y", "wipe_tower_center_pos_valid"};
// Vectors, read by index; the first two entries are the two filaments.
const std::vector<std::string> vector_keys = {
    "nozzle_diameter_at_nozzle_id", "nozzle_volume_types", "flush_volumetric_speeds", "flush_temperatures",
    "filament_cooling_before_tower", "temperature", "first_layer_temperature", "nozzle_temperature",
    "nozzle_temperature_initial_layer"};

// The value a block printed for a key.
std::string block_value(const std::string &block, const std::string &key)
{
    const std::string text   = "\n" + block;
    const std::string prefix = "\nM118 " + key + "=";
    const size_t      start  = text.find(prefix);
    REQUIRE(start != std::string::npos);
    const size_t value = start + prefix.size();
    return text.substr(value, text.find('\n', value) - value);
}

std::string change_filament_gcode()
{
    std::string text = "M118 begin\n";
    for (const std::string &key : scalar_keys)
        text += "M118 " + key + "={" + key + "}\n";
    for (const std::string &key : vector_keys)
        for (int i = 0; i < 2; ++i)
            text += "M118 " + key + "_" + std::to_string(i) + "={" + key + "[" + std::to_string(i) + "]}\n";
    return text;
}

// A tall object on the first filament and a short one on the second, so the layers where the second filament
// stops are the ones the tower prints as interface.
DynamicPrintConfig two_filament_config(const std::string &tower, bool interface_features)
{
    return multifilament_config(2, {
        { "top_surface_filament_id",    2 },
        { "enable_prime_tower",         tower != "none" },
        { "wipe_tower_type",            tower == "type2" ? "type2" : "type1" },
        { "enable_tower_interface_features", interface_features },
        // Different per filament, so each placeholder shows which filament it was read for.
        { "nozzle_temperature",         "200,215" },
        { "nozzle_temperature_initial_layer", "205,220" },
        { "nozzle_temperature_range_high", "250,260" },
        { "filament_adhesiveness_category", "100,200" },
        { "retraction_length",          "0.8,1.1" },
        { "retract_length_toolchange",  "10,12" },
        { "filament_max_volumetric_speed", "12,15" },
        { "filament_flush_volumetric_speed", "0,9" },
        { "filament_flush_temp",        "0,230" },
        { "filament_tower_interface_purge_volume", "20,25" },
        { "filament_tower_interface_print_temp", "240,-1" },
        { "wipe_tower_x",               50 },
        { "wipe_tower_y",               50 },
        { "layer_height",               0.3 },
        { "change_filament_gcode",      change_filament_gcode() },
    });
}

struct ToolChangeBlocks {
    // The M118 lines of each tool change, one block per change.
    std::vector<std::string> blocks;
    // Where the nozzle was in X and Y when each change began, from the moves written before it.
    std::vector<std::pair<double, double>> nozzle_xy;
};

// The value of an axis word such as "X12.5" in a move, if the move has one.
void read_axis(const std::string &line, char axis, double &value)
{
    std::istringstream words(line);
    for (std::string word; words >> word;) {
        if (word[0] == ';')
            return;
        if (word.size() > 1 && word[0] == axis)
            value = std::stod(word.substr(1));
    }
}

ToolChangeBlocks tool_change_blocks(bool bambu, const std::string &tower, bool interface_features)
{
    Print print;
    print.set_machine(Machine::from_bambu_flag(bambu));
    Model model;
    const DynamicPrintConfig config = two_filament_config(tower, interface_features);
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> per_object_overrides = { { { "extruder", "1" } }, { { "extruder", "2" } } };
    init_print(std::vector<TriangleMesh>{ cube(10), cube(4) }, print, model, config, &per_object_overrides);
    print.apply(model, config);
    std::istringstream lines(gcode(print));
    ToolChangeBlocks result;
    double x = 0., y = 0.;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind("G0 ", 0) == 0 || line.rfind("G1 ", 0) == 0 || line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0) {
            read_axis(line, 'X', x);
            read_axis(line, 'Y', y);
        } else if (line.rfind("M118 begin", 0) == 0) {
            result.blocks.emplace_back();
            result.nozzle_xy.emplace_back(x, y);
        } else if (line.rfind("M118 ", 0) == 0 && !result.blocks.empty())
            result.blocks.back() += line + "\n";
    }
    return result;
}

// What each path wrote before the placeholders were built in one function: the number of tool changes in the
// slice and the lines of up to three of them (the second, the first on a tower interface or with an interface
// temperature, the last).
struct ExpectedToolChanges {
    bool                                        bambu;
    const char *                                tower;
    bool                                        interface_features;
    size_t                                      count;
    std::vector<std::pair<size_t, std::string>> blocks;
};

const std::vector<ExpectedToolChanges> expected_tool_changes = {
    {false, "type1", false, 16, {
        {1, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=0
M118 layer_z=0.2
M118 toolchange_z=0.2
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.2
M118 relative_e_axis=true
M118 toolchange_count=2
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=205
M118 new_filament_temp=205
M118 x_after_toolchange=52.4821
M118 y_after_toolchange=52.5926
M118 z_after_toolchange=0.6
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=50.4821
M118 wipe_tower_wait_pos_y=52.5926
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=50.4821
M118 wipe_tower_center_pos_y=52.5926
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
        {15, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=16
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 x_after_toolchange=78.4821
M118 y_after_toolchange=62.3426
M118 z_after_toolchange=10.5
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=true
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=80.4821
M118 wipe_tower_wait_pos_y=62.3426
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=80.4821
M118 wipe_tower_center_pos_y=62.3426
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
    }},
    {false, "type1", true, 16, {
        {1, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=0
M118 layer_z=0.2
M118 toolchange_z=0.2
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.2
M118 relative_e_axis=true
M118 toolchange_count=2
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=205
M118 new_filament_temp=205
M118 x_after_toolchange=52.4821
M118 y_after_toolchange=52.5926
M118 z_after_toolchange=0.6
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=50.4821
M118 wipe_tower_wait_pos_y=52.5926
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=50.4821
M118 wipe_tower_center_pos_y=52.5926
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
        {15, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=16
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=250
M118 x_after_toolchange=88.4821
M118 y_after_toolchange=62.3426
M118 z_after_toolchange=10.5
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=true
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=90.4821
M118 wipe_tower_wait_pos_y=62.3426
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=90.4821
M118 wipe_tower_center_pos_y=62.3426
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=250
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=250
)"},
    }},
    {false, "type2", false, 16, {
        {1, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=0
M118 layer_z=0.2
M118 toolchange_z=0.2
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.2
M118 relative_e_axis=true
M118 toolchange_count=2
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=205
M118 new_filament_temp=205
M118 x_after_toolchange=70.7991
M118 y_after_toolchange=71.0795
M118 z_after_toolchange=0.2
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
        {15, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=16
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 x_after_toolchange=52.2991
M118 y_after_toolchange=52.2795
M118 z_after_toolchange=10.1
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
    }},
    {false, "type2", true, 16, {
        {1, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=0
M118 layer_z=0.2
M118 toolchange_z=0.2
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.2
M118 relative_e_axis=true
M118 toolchange_count=2
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=205
M118 new_filament_temp=250
M118 x_after_toolchange=70.7991
M118 y_after_toolchange=71.0795
M118 z_after_toolchange=0.2
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=250
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=250
)"},
        {3, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=2
M118 layer_z=0.8
M118 toolchange_z=0.8
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.8
M118 relative_e_axis=true
M118 toolchange_count=4
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=250
M118 x_after_toolchange=70.7991
M118 y_after_toolchange=71.0795
M118 z_after_toolchange=0.8
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=250
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=250
)"},
        {15, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=16
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=250
M118 x_after_toolchange=52.2991
M118 y_after_toolchange=52.2795
M118 z_after_toolchange=10.1
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=250
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=250
)"},
    }},
    {false, "none", false, 16, {
        {1, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=0
M118 layer_z=0.2
M118 toolchange_z=0.2
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.2
M118 relative_e_axis=true
M118 toolchange_count=2
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=205
M118 new_filament_temp=205
M118 z_after_toolchange=0.2
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
        {15, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=0
M118 next_hotend=0
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=16
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 z_after_toolchange=10.1
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
    }},
    {true, "type1", false, 15, {
        {1, R"(M118 previous_extruder=1
M118 next_extruder=0
M118 current_hotend=-1
M118 next_hotend=-1
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=1
M118 next_filament_id=0
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=1
M118 layer_z=0.5
M118 toolchange_z=0.5
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.5
M118 relative_e_axis=true
M118 toolchange_count=1
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 x_after_toolchange=78.4821
M118 y_after_toolchange=76.5927
M118 z_after_toolchange=0.9
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=20
M118 filament_tower_interface_print_temp=240
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=80.4821
M118 wipe_tower_wait_pos_y=76.5927
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=80.4821
M118 wipe_tower_center_pos_y=76.5927
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=10
M118 filament_cooling_before_tower_1=10
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
        {14, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=-1
M118 next_hotend=-1
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=1
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 x_after_toolchange=78.4821
M118 y_after_toolchange=62.3426
M118 z_after_toolchange=10.5
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=true
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=80.4821
M118 wipe_tower_wait_pos_y=62.3426
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=80.4821
M118 wipe_tower_center_pos_y=62.3426
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
    }},
    {true, "type1", true, 15, {
        {1, R"(M118 previous_extruder=1
M118 next_extruder=0
M118 current_hotend=-1
M118 next_hotend=-1
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=1
M118 next_filament_id=0
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=1
M118 layer_z=0.5
M118 toolchange_z=0.5
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.5
M118 relative_e_axis=true
M118 toolchange_count=1
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 x_after_toolchange=78.4821
M118 y_after_toolchange=76.5927
M118 z_after_toolchange=0.9
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=20
M118 filament_tower_interface_print_temp=240
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=80.4821
M118 wipe_tower_wait_pos_y=76.5927
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=80.4821
M118 wipe_tower_center_pos_y=76.5927
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=10
M118 filament_cooling_before_tower_1=10
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
        {14, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=-1
M118 next_hotend=-1
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=1
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=250
M118 x_after_toolchange=88.4821
M118 y_after_toolchange=62.3426
M118 z_after_toolchange=10.5
M118 first_flush_volume=20.7876
M118 second_flush_volume=20.7876
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=41.5752
M118 wipe_avoid_perimeter=true
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=true
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=41.5752
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 wipe_tower_wait_pos_x=90.4821
M118 wipe_tower_wait_pos_y=62.3426
M118 wipe_tower_wait_pos_valid=true
M118 wipe_tower_center_pos_x=90.4821
M118 wipe_tower_center_pos_y=62.3426
M118 wipe_tower_center_pos_valid=true
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=250
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=250
)"},
    }},
    {true, "none", false, 15, {
        {1, R"(M118 previous_extruder=1
M118 next_extruder=0
M118 current_hotend=-1
M118 next_hotend=-1
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=1
M118 next_filament_id=0
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=1
M118 layer_z=0.5
M118 toolchange_z=0.5
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=0.5
M118 relative_e_axis=true
M118 toolchange_count=2
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 z_after_toolchange=0.5
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=20
M118 filament_tower_interface_print_temp=240
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
        {14, R"(M118 previous_extruder=0
M118 next_extruder=1
M118 current_hotend=-1
M118 next_hotend=-1
M118 current_nozzle_id=0
M118 next_nozzle_id=0
M118 current_filament_id=0
M118 next_filament_id=1
M118 old_extruder_variant=Direct Drive Standard
M118 new_extruder_variant=Direct Drive Standard
M118 layer_num=33
M118 layer_z=10.1
M118 toolchange_z=10.1
M118 outer_wall_volumetric_speed=12
M118 max_layer_z=10.1
M118 relative_e_axis=true
M118 toolchange_count=15
M118 fan_speed=0
M118 old_retract_length=0.8
M118 new_retract_length=0.8
M118 filament_retract_length_nc=10
M118 old_retract_length_toolchange=10
M118 new_retract_length_toolchange=10
M118 new_extruder_retracted_length=10
M118 old_filament_temp=200
M118 new_filament_temp=200
M118 z_after_toolchange=10.1
M118 first_flush_volume=17.4616
M118 second_flush_volume=17.4616
M118 old_filament_e_feedrate=299
M118 new_filament_e_feedrate=299
M118 travel_point_1_x=54
M118 travel_point_1_y=0
M118 travel_point_2_x=54
M118 travel_point_2_y=0
M118 travel_point_3_x=54
M118 travel_point_3_y=245
M118 flush_length=34.9231
M118 wipe_avoid_perimeter=false
M118 wipe_avoid_pos_x=110
M118 is_prime_tower_interface=false
M118 filament_tower_interface_purge_volume=25
M118 filament_tower_interface_print_temp=250
M118 flush_length_1=34.9231
M118 flush_length_2=0
M118 flush_length_3=0
M118 flush_length_4=0
M118 nozzle_diameter_at_nozzle_id_0=0.4
M118 nozzle_diameter_at_nozzle_id_1=0.4
M118 nozzle_volume_types_0=Standard
M118 nozzle_volume_types_1=Standard
M118 flush_volumetric_speeds_0=12
M118 flush_volumetric_speeds_1=12
M118 flush_temperatures_0=250
M118 flush_temperatures_1=250
M118 filament_cooling_before_tower_0=0
M118 filament_cooling_before_tower_1=0
M118 temperature_0=200
M118 temperature_1=215
M118 first_layer_temperature_0=205
M118 first_layer_temperature_1=205
)"},
    }},
};

} // namespace

TEST_CASE("A tool change sets the same placeholders through the tower and without it", "[ToolChange]")
{
    const ExpectedToolChanges &expected = expected_tool_changes[GENERATE(range(size_t(0), expected_tool_changes.size()))];
    CAPTURE(expected.bambu, expected.tower, expected.interface_features);

    const ToolChangeBlocks          changes = tool_change_blocks(expected.bambu, expected.tower, expected.interface_features);
    const std::vector<std::string> &blocks  = changes.blocks;

    REQUIRE(blocks.size() == expected.count);
    for (const auto &[index, text] : expected.blocks) {
        CAPTURE(index);
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);)
            CHECK_THAT(blocks[index], Catch::Matchers::ContainsSubstring(line + "\n"));

        // Without a tower the nozzle stays where the outgoing filament's last move ended. That point is not the
        // same on every platform, so it is checked against the moves, not pinned.
        if (std::string(expected.tower) == "none") {
            CHECK_THAT(std::stod(block_value(blocks[index], "x_after_toolchange")), Catch::Matchers::WithinAbs(changes.nozzle_xy[index].first, 0.002));
            CHECK_THAT(std::stod(block_value(blocks[index], "y_after_toolchange")), Catch::Matchers::WithinAbs(changes.nozzle_xy[index].second, 0.002));
        }

        // A temperature override on the tower interface replaces the block's temperature and first layer
        // temperature, and the nozzle temperature options follow them.
        if (std::string(expected.tower) == "type2" && expected.interface_features) {
            for (int i = 0; i < 2; ++i) {
                const std::string n = std::to_string(i);
                CHECK(block_value(blocks[index], "nozzle_temperature_" + n) == block_value(blocks[index], "temperature_" + n));
                CHECK(block_value(blocks[index], "nozzle_temperature_initial_layer_" + n) == block_value(blocks[index], "first_layer_temperature_" + n));
            }
        }
    }
}
