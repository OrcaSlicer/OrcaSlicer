#pragma once

// Helpers defined in GCode.cpp that the wipe tower integration shares with it. Only GCode.cpp and
// WipeTowerIntegration.cpp include this header.

#include <memory>
#include <string>
#include <vector>

#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r {

class Print;

extern Vec2d travel_point_1;
extern Vec2d travel_point_2;
extern Vec2d travel_point_3;
extern const float g_purge_volume_one_time;
extern const int   g_max_flush_count;
void check_add_eol(std::string &gcode);
LiftType lift_type_in_place(ZHopType z_hop_type);
int hotend_id_for_gcode_placeholder(const std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> &group_result,
                                    bool selects_hotend_by_nozzle_group, int filament_id, int extruder_id, int layer_id = -1);
int nozzle_id_for_gcode_placeholder(const std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> &group_result,
                                    int filament_id, int extruder_id, int layer_id = -1);
std::vector<double> get_nozzle_diameters_by_nozzle_id(const MultiNozzleUtils::NozzleGroupResultBase *group_result);
std::vector<std::string> get_nozzle_volume_types_by_nozzle_id(const MultiNozzleUtils::NozzleGroupResultBase *group_result);
bool custom_gcode_changes_tool(const std::string &custom_gcode, const std::string &tch_prefix, unsigned next_extruder);
float get_outer_wall_volumetric_speed(const FullPrintConfig &config, const Print &print, int filament_id, int filament_variant_idx, int extruder_id);
std::string wrap_custom_gcode_for_fan_mover(const FullPrintConfig &config, const std::string &gcode);

} // namespace Slic3r
