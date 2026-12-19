#include "libslic3r/MachineTopology.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

namespace Slic3r {

bool MachineTopology::has_nozzle_rack() const
{
    return std::any_of(tools.begin(), tools.end(), [](const Tool &tool) { return tool.nozzle_positions > 1; });
}

// Whether the unit gives its lanes more than one nozzle between them, so each lane holds the filament of its nozzle.
static bool has_nozzle_per_lane(const MachineTopology::MaterialUnit &unit)
{
    return std::adjacent_find(unit.lane_nozzles.begin(), unit.lane_nozzles.end(), std::not_equal_to<int>()) != unit.lane_nozzles.end();
}

int MachineTopology::own_lanes(int tool) const
{
    int lanes = 0;
    for (const MaterialUnit &unit : material_units) {
        if (has_nozzle_per_lane(unit))
            continue;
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
        if (has_nozzle_per_lane(unit))
            continue;
        if (!unit.lane_feeds.empty())
            lanes += int(std::count(unit.lane_feeds.begin(), unit.lane_feeds.end(), tool));
        else if (std::find(unit.feeds.begin(), unit.feeds.end(), tool) != unit.feeds.end())
            lanes += unit.lane_count;
    }
    return lanes;
}

int MachineTopology::lanes_feeding(int tool, int addr_id) const
{
    int lanes = 0;
    for (const MaterialUnit &unit : material_units)
        for (size_t lane = 0; lane < unit.lane_nozzles.size(); ++lane) {
            const bool on_tool = unit.lane_feeds.empty() ? unit.feeds.size() == 1 && unit.feeds.front() == tool :
                                                           lane < unit.lane_feeds.size() && unit.lane_feeds[lane] == tool;
            if (on_tool && unit.lane_nozzles[lane] == addr_id)
                ++lanes;
        }
    return lanes;
}

bool MachineTopology::feeds_each_nozzle(int tool) const
{
    bool any = false;
    for (const Nozzle &nozzle : nozzles) {
        if (nozzle.tool != tool || !nozzle.installed)
            continue;
        if (lanes_feeding(tool, nozzle.addr_id) == 0)
            return false;
        any = true;
    }
    return any;
}

// The nozzles a tool can hold, one where extruder_max_nozzle_count leaves the tool out, nil or below one.
static int nozzle_positions(const PrintConfig &config, size_t tool)
{
    const std::vector<int> &positions = config.extruder_max_nozzle_count.values;
    if (tool >= positions.size() || positions[tool] == ConfigOptionIntsNullable::nil_value() || positions[tool] < 1)
        return 1;
    return positions[tool];
}

// The nozzles the project's per-slot rack keys give each tool, empty for every tool when the keys do not apply.
static std::vector<std::vector<MachineTopology::Nozzle>> nozzles_from_slot_keys(const PrintConfig &config,
                                                                                const std::vector<MachineTopology::Tool> &tools)
{
    const auto none = [&tools] { return std::vector<std::vector<MachineTopology::Nozzle>>(tools.size()); };

    const std::vector<int>    &counts = config.extruder_nozzle_count.values;
    const std::vector<int>    &vtypes = config.extruder_nozzle_volume_type.values;
    const std::vector<double> &diams  = config.extruder_nozzle_diameter.values;
    const std::vector<int>    &slots  = config.extruder_nozzle_slot.values;
    if (!config.handle_hotend_as_extruder.value || counts.empty() || counts.size() > tools.size())
        return none();

    int total = 0;
    for (int count : counts)
        total += std::max(0, count);
    if (total <= 0 || int(vtypes.size()) != total)
        return none();

    const bool has_diameter = int(diams.size()) == total;
    const bool has_slot_id  = int(slots.size()) == total;
    // The keys default to a one-nozzle rack, which every printer would match, so they count only when a project or a
    // sync wrote them.
    if (!has_slot_id && !(has_diameter && total >= 2))
        return none();

    std::vector<std::vector<MachineTopology::Nozzle>> result(tools.size());
    size_t                                            vi = 0;
    for (size_t e = 0; e < counts.size(); ++e) {
        const double tool_diameter = config.nozzle_diameter.values[e];
        for (int s = 0; s < counts[e]; ++s, ++vi) {
            std::vector<MachineTopology::Nozzle> &list = result[e];
            if (list.empty())
                for (int addr = 0; addr < tools[e].nozzle_positions; ++addr) {
                    MachineTopology::Nozzle empty;
                    empty.tool      = int(e);
                    empty.addr_id   = addr;
                    empty.installed = false;
                    empty.diameter  = tool_diameter;
                    list.push_back(empty);
                }
            const int addr = has_slot_id ? slots[vi] : s;
            if (addr < 0 || addr >= tools[e].nozzle_positions || list[size_t(addr)].installed)
                return none();
            MachineTopology::Nozzle &nozzle = list[size_t(addr)];
            nozzle.installed                = true;
            nozzle.diameter                 = has_diameter ? diams[vi] : tool_diameter;
            nozzle.flow_type                = NozzleVolumeType(vtypes[vi]);
        }
    }
    return result;
}

MachineTopology describe_topology(const PrintConfig &config, const ConfigBase &full_config, const ReportedCapabilities *reported)
{
    MachineTopology t;
    const size_t tool_count = config.nozzle_diameter.values.size();

    for (size_t i = 0; i < tool_count; ++i) {
        MachineTopology::Tool tool;
        tool.bowden           = i < config.extruder_type.values.size() && config.extruder_type.values[i] == etBowden;
        tool.nozzle_positions = nozzle_positions(config, i);
        t.tools.push_back(tool);
    }

    const std::vector<std::vector<MachineTopology::Nozzle>> slot_nozzles = nozzles_from_slot_keys(config, t.tools);
    const std::vector<std::map<NozzleVolumeType, int>>      stats        = get_extruder_nozzle_stats(config.extruder_nozzle_stats.values);

    for (size_t i = 0; i < tool_count; ++i) {
        const double           diameter  = config.nozzle_diameter.values[i];
        const NozzleVolumeType tool_flow = i < config.nozzle_volume_type.values.size() ? NozzleVolumeType(config.nozzle_volume_type.values[i]) :
                                                                                         nvtStandard;
        const size_t first = t.nozzles.size();
        // Appends count nozzles of one kind, numbering them by their order on the tool.
        const auto add = [&](NozzleVolumeType flow_type, int count) {
            for (int k = 0; k < count; ++k) {
                MachineTopology::Nozzle nozzle;
                nozzle.tool      = int(i);
                nozzle.addr_id   = int(t.nozzles.size() - first);
                nozzle.diameter  = diameter;
                nozzle.flow_type = flow_type;
                t.nozzles.push_back(nozzle);
            }
        };

        if (reported != nullptr)
            std::copy_if(reported->nozzles.begin(), reported->nozzles.end(), std::back_inserter(t.nozzles),
                         [i](const MachineTopology::Nozzle &nozzle) { return nozzle.tool == int(i); });
        if (t.nozzles.size() > first)
            continue;

        if (!slot_nozzles[i].empty()) {
            t.nozzles.insert(t.nozzles.end(), slot_nozzles[i].begin(), slot_nozzles[i].end());
            continue;
        }

        // The profile's flow types by position, which differ on a rack such as the H3C's (eight Standard hotends and a
        // TPU285 one). A Hybrid tool takes them whatever its counts say; a tool with a concrete type and counts takes
        // the counts.
        const std::vector<NozzleVolumeType> slots = get_default_nozzle_volume_slots(full_config, int(i));
        const bool has_counts = i < stats.size() && !stats[i].empty();
        if (!slots.empty() && int(slots.size()) == t.tools[i].nozzle_positions &&
            std::any_of(slots.begin(), slots.end(), [&slots](NozzleVolumeType type) { return type != slots.front(); }) &&
            (tool_flow == nvtHybrid || !has_counts)) {
            for (NozzleVolumeType type : slots)
                add(type, 1);
            continue;
        }

        if (has_counts) {
            if (tool_flow == nvtHybrid) {
                for (const auto &[type, count] : stats[i])
                    add(type, count);
            } else {
                const auto found = stats[i].find(tool_flow);
                if (found != stats[i].end())
                    add(tool_flow, found->second);
            }
            continue;
        }

        add(tool_flow, t.tools[i].nozzle_positions);
    }

    if (reported != nullptr) {
        t.material_units = reported->material_units;
    } else {
        // A one-tool rack has its own feeder, a unit with a lane per position.
        const bool rack_feeder = is_single_ext_multi_nozzle(config);
        const int  positions   = rack_feeder ? t.tools.front().nozzle_positions : 1;
        if (rack_feeder) {
            MachineTopology::MaterialUnit feeder;
            feeder.lane_count = positions;
            feeder.feeds      = {0};
            for (int lane = 0; lane < positions; ++lane)
                feeder.lane_nozzles.push_back(lane);
            t.material_units.push_back(std::move(feeder));
        }
        const int ams_nozzle = rack_feeder ? get_effective_ams_nozzle_idx(full_config) : -1;

        // extruder_ams_count lists each tool's AMS units as lanes#units.
        const std::vector<std::map<int, int>> ams_units = get_extruder_ams_count(config.extruder_ams_count.values);
        for (size_t i = 0; i < tool_count && i < ams_units.size(); ++i)
            for (const auto &[lanes, units] : ams_units[i])
                for (int u = 0; lanes > 0 && u < units; ++u) {
                    MachineTopology::MaterialUnit unit;
                    unit.lane_count = lanes;
                    unit.feeds      = {int(i)};
                    if (ams_nozzle >= 0 && ams_nozzle < positions)
                        unit.lane_nozzles.assign(size_t(lanes), ams_nozzle);
                    t.material_units.push_back(std::move(unit));
                }

        // The filament switcher puts every unit behind it, so each one feeds every tool.
        const auto *switcher = full_config.option<ConfigOptionBool>("has_filament_switcher");
        if (switcher != nullptr && switcher->value && tool_count > 1)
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

bool filament_map_assigns_tools(const DynamicPrintConfig &printer_config, bool vendor_groups_filaments, bool takes_filament_mapping)
{
    PrintConfig config;
    config.apply(printer_config, true);
    // The filament switcher changes only the material units, which the predicate does not read.
    return filament_map_assigns_tools(describe_topology(config, printer_config), vendor_groups_filaments, takes_filament_mapping);
}

NozzleKind filament_nozzle(const MachineTopology &topology, const std::vector<int> &filament_map, bool map_assigns_tools, int filament_id)
{
    int tool = filament_id - 1;
    if (map_assigns_tools && topology.tools.size() > 1 && filament_id >= 1 && size_t(filament_id - 1) < filament_map.size())
        tool = filament_map[size_t(filament_id - 1)] - 1;
    if (tool < 0 || tool >= int(topology.tools.size()))
        tool = 0;

    NozzleKind kind;
    const auto first = std::find_if(topology.nozzles.begin(), topology.nozzles.end(),
                                    [tool](const MachineTopology::Nozzle &nozzle) { return nozzle.tool == tool && nozzle.installed; });
    if (first == topology.nozzles.end())
        return kind;
    kind.diameter  = first->diameter;
    kind.flow_type = first->flow_type;
    return kind;
}

} // namespace Slic3r
