#include "libslic3r/MachineTopology.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <vector>

namespace Slic3r {

bool MachineTopology::has_nozzle_rack() const
{
    return std::any_of(tools.begin(), tools.end(), [](const Tool &tool) { return tool.nozzle_positions > 1; });
}

int MachineTopology::own_lanes(int tool) const
{
    int lanes = 0;
    for (const MaterialUnit &unit : material_units) {
        if (!unit.lane_feeds.empty())
            lanes += int(std::count(unit.lane_feeds.begin(), unit.lane_feeds.end(), tool));
        else if (unit.feeds.size() == 1 && unit.feeds.front() == tool)
            lanes += unit.lane_count;
    }
    return lanes;
}

int MachineTopology::lanes_reaching(int tool) const
{
    int lanes = 0;
    for (const MaterialUnit &unit : material_units) {
        if (!unit.lane_feeds.empty())
            lanes += int(std::count(unit.lane_feeds.begin(), unit.lane_feeds.end(), tool));
        else if (std::find(unit.feeds.begin(), unit.feeds.end(), tool) != unit.feeds.end())
            lanes += unit.lane_count;
    }
    return lanes;
}

// The nozzles a tool can hold, one where extruder_max_nozzle_count leaves the tool out, nil or below one.
static int nozzle_positions(const PrintConfig &config, size_t tool)
{
    const std::vector<int> &positions = config.extruder_max_nozzle_count.values;
    if (tool >= positions.size() || positions[tool] == ConfigOptionIntsNullable::nil_value() || positions[tool] < 1)
        return 1;
    return positions[tool];
}

MachineTopology describe_topology(const PrintConfig &config, bool has_filament_switcher, const ReportedCapabilities *reported)
{
    MachineTopology t;
    const size_t tool_count = config.nozzle_diameter.values.size();

    for (size_t i = 0; i < tool_count; ++i) {
        MachineTopology::Tool tool;
        tool.bowden           = i < config.extruder_type.values.size() && config.extruder_type.values[i] == etBowden;
        tool.nozzle_positions = nozzle_positions(config, i);
        t.tools.push_back(tool);

        // Every position holds the tool's own nozzle, as the profile has one diameter and flow type per tool.
        MachineTopology::Nozzle nozzle;
        nozzle.tool      = int(i);
        nozzle.diameter  = config.nozzle_diameter.values[i];
        nozzle.flow_type = i < config.nozzle_volume_type.values.size() ? NozzleVolumeType(config.nozzle_volume_type.values[i]) : nvtStandard;
        t.nozzles.insert(t.nozzles.end(), size_t(tool.nozzle_positions), nozzle);
    }

    if (reported != nullptr) {
        t.material_units = reported->material_units;
    } else {
        // extruder_ams_count lists each tool's AMS units as lanes#units.
        const std::vector<std::map<int, int>> ams_units = get_extruder_ams_count(config.extruder_ams_count.values);
        for (size_t i = 0; i < tool_count && i < ams_units.size(); ++i)
            for (const auto &[lanes, units] : ams_units[i])
                for (int u = 0; lanes > 0 && u < units; ++u)
                    t.material_units.push_back({lanes, {int(i)}, {}});

        // The filament switcher puts every unit behind it, so each one feeds every tool.
        if (has_filament_switcher && tool_count > 1)
            for (MachineTopology::MaterialUnit &unit : t.material_units) {
                unit.feeds.clear();
                for (size_t i = 0; i < tool_count; ++i)
                    unit.feeds.push_back(int(i));
            }
    }

    t.master_tool = config.master_extruder_id.value - 1;
    return t;
}

bool filament_map_assigns_tools(const MachineTopology &topology, bool vendor_groups_filaments, bool takes_filament_mapping)
{
    return vendor_groups_filaments || (topology.tools.size() == 1 && topology.has_nozzle_rack()) || takes_filament_mapping;
}

NozzleKind filament_nozzle(const MachineTopology &topology, const std::vector<int> &filament_map, bool map_assigns_tools, int filament_id,
                           double picked_diameter)
{
    int tool = filament_id - 1;
    if (map_assigns_tools && topology.tools.size() > 1 && filament_id >= 1 && size_t(filament_id - 1) < filament_map.size())
        tool = filament_map[size_t(filament_id - 1)] - 1;
    if (tool < 0 || tool >= int(topology.tools.size()))
        tool = 0;

    NozzleKind kind;
    const auto on_tool = [tool](const MachineTopology::Nozzle &nozzle) { return nozzle.tool == tool; };
    const auto first   = std::find_if(topology.nozzles.begin(), topology.nozzles.end(), on_tool);
    if (first == topology.nozzles.end())
        return kind;
    kind.diameter  = first->diameter;
    kind.flow_type = first->flow_type;
    if (picked_diameter > 0.) {
        kind.diameter = picked_diameter;
        const auto picked = std::find_if(topology.nozzles.begin(), topology.nozzles.end(), [&](const MachineTopology::Nozzle &nozzle) {
            return on_tool(nozzle) && std::abs(nozzle.diameter - picked_diameter) < EPSILON;
        });
        if (picked != topology.nozzles.end())
            kind.flow_type = picked->flow_type;
    }
    return kind;
}

} // namespace Slic3r
