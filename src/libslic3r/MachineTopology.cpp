#include "libslic3r/MachineTopology.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

bool MachineTopology::has_nozzle_rack() const
{
    return std::any_of(tools.begin(), tools.end(), [](const Tool &tool) { return tool.nozzle_positions > 1; });
}

bool MachineTopology::is_one_tool_rack() const { return tools.size() == 1 && has_nozzle_rack(); }

std::vector<int> MachineTopology::tool_positions() const
{
    std::vector<int> positions;
    for (const Tool &tool : tools)
        positions.push_back(tool.nozzle_positions);
    return positions;
}

bool MachineTopology::lanes_pick_tools() const
{
    return tools.size() > 1 &&
           std::any_of(material_units.begin(), material_units.end(), [](const MaterialUnit &unit) { return !unit.lane_feeds.empty(); });
}

// The unit's lanes on the tool that add to its capacity, which leaves out the lanes that name a nozzle when they name
// two or more between them, since each of those holds the filament of its own nozzle.
static int capacity_lanes(const MachineTopology::MaterialUnit &unit, int tool)
{
    const bool by_lane = !unit.lane_feeds.empty();
    int        named   = 0;
    int        first   = -1;
    bool       several = false;
    for (size_t lane = 0; lane < unit.lane_nozzles.size(); ++lane) {
        const int nozzle = unit.lane_nozzles[lane];
        if (nozzle < 0 || (by_lane && (lane >= unit.lane_feeds.size() || unit.lane_feeds[lane] != tool)))
            continue;
        several |= named > 0 && nozzle != first;
        if (named++ == 0)
            first = nozzle;
    }
    const int lanes = by_lane ? int(std::count(unit.lane_feeds.begin(), unit.lane_feeds.end(), tool)) : unit.lane_count;
    return several ? lanes - named : lanes;
}

int MachineTopology::own_lanes(int tool) const
{
    int lanes = 0;
    for (const MaterialUnit &unit : material_units)
        if (!unit.lane_feeds.empty() || (unit.feeds.size() == 1 && unit.feeds.front() == tool))
            lanes += capacity_lanes(unit, tool);
    return lanes;
}

int MachineTopology::lanes_reaching(int tool) const
{
    int lanes = 0;
    for (const MaterialUnit &unit : material_units)
        if (!unit.lane_feeds.empty() || std::find(unit.feeds.begin(), unit.feeds.end(), tool) != unit.feeds.end())
            lanes += capacity_lanes(unit, tool);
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
    for (size_t e = 0; e < counts.size(); ++e) {
        if (counts[e] > tools[e].nozzle_positions)
            return none();
        total += std::max(0, counts[e]);
    }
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

MachineTopology::MaterialUnit lane_fed_unit(std::vector<int> lane_feeds)
{
    MachineTopology::MaterialUnit unit;
    unit.lane_count = int(lane_feeds.size());
    for (const int tool : lane_feeds)
        if (tool >= 0)
            unit.feeds.push_back(tool);
    std::sort(unit.feeds.begin(), unit.feeds.end());
    unit.feeds.erase(std::unique(unit.feeds.begin(), unit.feeds.end()), unit.feeds.end());
    unit.lane_feeds = std::move(lane_feeds);
    return unit;
}

bool reads_lane_feeds(const PrintConfig &config, const ReportedCapabilities *reported)
{
    if (reported != nullptr)
        return false;
    const size_t tool_count = config.nozzle_diameter.values.size();
    for (size_t i = 0; i < tool_count; ++i)
        if (nozzle_positions(config, i) > 1)
            return true;
    return tool_count > 1 && !config.single_extruder_multi_material.value && !config.is_imex.value;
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

        // A one-toolhead printer uses the profile's flow types by position when they differ, as on the H3C's rack of
        // eight Standard hotends and a TPU285 one, unless the toolhead has a concrete type with counts.
        const std::vector<NozzleVolumeType> slots = get_default_nozzle_volume_slots(full_config, int(i));
        const bool has_counts = i < stats.size() && !stats[i].empty();
        if (tool_count == 1 && !slots.empty() && int(slots.size()) == t.tools[i].nozzle_positions &&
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
        // lane_feeds gives the first unit, a lane per entry.
        const std::vector<LaneFeed> lanes = reads_lane_feeds(config, reported) ? parse_lane_feed_list(config.lane_feeds.value, t.tool_positions()) :
                                                                                 std::vector<LaneFeed>();
        if (!lanes.empty()) {
            std::vector<int> lane_feeds;
            std::vector<int> lane_nozzles;
            for (const LaneFeed &lane : lanes) {
                lane_feeds.push_back(lane.toolhead - 1);
                lane_nozzles.push_back(lane.position - 1);
            }
            MachineTopology::MaterialUnit unit = lane_fed_unit(std::move(lane_feeds));
            if (std::any_of(lane_nozzles.begin(), lane_nozzles.end(), [](int nozzle) { return nozzle >= 0; }))
                unit.lane_nozzles = std::move(lane_nozzles);
            t.material_units.push_back(std::move(unit));
        }

        // The extruder_ams_count units follow, and on a one-tool rack they feed the hotend ams_nozzle_idx names.
        const size_t first_ams_unit = t.material_units.size();
        const bool   one_tool_rack  = is_single_ext_multi_nozzle(config);
        const int    positions      = one_tool_rack ? t.tools.front().nozzle_positions : 1;
        const auto  *ams_nozzle_idx = full_config.option<ConfigOptionInts>("ams_nozzle_idx");
        const int    ams_nozzle     = one_tool_rack && ams_nozzle_idx != nullptr && !ams_nozzle_idx->values.empty() ?
                                          ams_nozzle_idx->values.front() :
                                          -1;

        // extruder_ams_count lists each tool's AMS units as lanes#units, and a count above the filament limit is read as
        // the limit.
        const int                             max_count = int(MAXIMUM_EXTRUDER_NUMBER);
        const std::vector<std::map<int, int>> ams_units = get_extruder_ams_count(config.extruder_ams_count.values);
        for (size_t i = 0; i < tool_count && i < ams_units.size(); ++i)
            for (const auto &[lanes, units] : ams_units[i])
                for (int u = 0; lanes > 0 && u < std::min(units, max_count); ++u) {
                    MachineTopology::MaterialUnit unit;
                    unit.lane_count = std::min(lanes, max_count);
                    unit.feeds      = {int(i)};
                    if (ams_nozzle >= 0 && ams_nozzle < positions)
                        unit.lane_nozzles.assign(size_t(unit.lane_count), ams_nozzle);
                    t.material_units.push_back(std::move(unit));
                }

        // The filament switcher puts every extruder_ams_count unit behind it, so each one feeds every tool.
        const auto *switcher = full_config.option<ConfigOptionBool>("has_filament_switcher");
        if (switcher != nullptr && switcher->value && tool_count > 1)
            for (size_t u = first_ams_unit; u < t.material_units.size(); ++u) {
                t.material_units[u].feeds.clear();
                for (size_t i = 0; i < tool_count; ++i)
                    t.material_units[u].feeds.push_back(int(i));
            }
    }

    t.master_tool = config.master_extruder_id.value - 1;
    return t;
}

bool filament_map_assigns_tools(const MachineTopology &topology, bool groups_filaments_onto_nozzles, bool takes_filament_mapping)
{
    return groups_filaments_onto_nozzles || topology.is_one_tool_rack() || takes_filament_mapping ||
           topology.lanes_pick_tools();
}

// The topology of a printer config no Print has applied yet, without a report.
static MachineTopology describe_printer_config(const ConfigBase &printer_config)
{
    PrintConfig config;
    config.apply(printer_config, true);
    return describe_topology(config, printer_config);
}

bool filament_map_assigns_tools(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping)
{
    // The plate icons ask on every frame, so describe the topology only where it can change the answer: neither flag is
    // set, and a tool can hold several nozzles or the lanes can pick the tools.
    if (groups_filaments_onto_nozzles || takes_filament_mapping)
        return true;
    if (!has_multi_nozzle_extruder(printer_config))
        return !configured_lane_feeds(printer_config).empty();
    // The filament switcher changes only the extruder_ams_count units, which have no lane_feeds, so it does not change
    // the answer.
    return filament_map_assigns_tools(describe_printer_config(printer_config), groups_filaments_onto_nozzles, takes_filament_mapping);
}

static size_t configured_tool_count(const DynamicPrintConfig &printer_config)
{
    const auto *nozzles = printer_config.option<ConfigOptionFloats>("nozzle_diameter");
    return nozzles != nullptr ? nozzles->size() : 0;
}

bool is_one_tool_rack(const DynamicPrintConfig &printer_config)
{
    // The plate icons ask on every frame, so describe the topology only of a printer that can have such a rack.
    return configured_tool_count(printer_config) == 1 && has_multi_nozzle_extruder(printer_config) &&
           describe_printer_config(printer_config).is_one_tool_rack();
}

bool groups_filaments(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping)
{
    return filament_map_assigns_tools(printer_config, groups_filaments_onto_nozzles, takes_filament_mapping) &&
           configured_lane_feeds(printer_config).empty();
}

bool shows_filament_map(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping)
{
    return groups_filaments(printer_config, groups_filaments_onto_nozzles, takes_filament_mapping) &&
           (configured_tool_count(printer_config) == 2 || is_one_tool_rack(printer_config));
}

std::vector<int> toolhead_positions(const ConfigBase &printer_config)
{
    return describe_printer_config(printer_config).tool_positions();
}

std::vector<LaneFeed> default_lane_feeds(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping)
{
    DynamicPrintConfig config = printer_config;
    config.set_key_value("lane_feeds", new ConfigOptionString());
    const MachineTopology topology = describe_printer_config(config);
    if (filament_map_assigns_tools(topology, groups_filaments_onto_nozzles, takes_filament_mapping))
        return {};
    std::vector<LaneFeed> lanes(topology.tools.size());
    for (size_t i = 0; i < lanes.size(); ++i)
        lanes[i].toolhead = int(i) + 1;
    return lanes;
}

// The toolhead (1-based) of each lane of the units in order, empty when a lane has no single tool among the
// tool_count tools.
static std::vector<int> toolheads_of_lanes(const std::vector<MachineTopology::MaterialUnit> &material_units, int tool_count)
{
    std::vector<int> toolheads;
    for (const MachineTopology::MaterialUnit &unit : material_units)
        for (int lane = 0; lane < unit.lane_count; ++lane) {
            int tool = -1;
            if (!unit.lane_feeds.empty())
                tool = size_t(lane) < unit.lane_feeds.size() ? unit.lane_feeds[size_t(lane)] : -1;
            else if (unit.feeds.size() == 1)
                tool = unit.feeds.front();
            if (tool < 0 || tool >= tool_count)
                return {};
            toolheads.push_back(tool + 1);
        }
    return toolheads;
}

std::vector<int> configured_lane_feeds(const ConfigBase &config)
{
    const auto *text = dynamic_cast<const ConfigOptionString*>(config.option("lane_feeds"));
    if (text == nullptr || text->value.find_first_not_of(" \t\r\n") == std::string::npos)
        return {};
    const MachineTopology topology = describe_printer_config(config);
    if (!topology.lanes_pick_tools())
        return {};
    std::vector<MachineTopology::MaterialUnit> lane_units;
    std::copy_if(topology.material_units.begin(), topology.material_units.end(), std::back_inserter(lane_units),
                 [](const MachineTopology::MaterialUnit &unit) { return !unit.lane_feeds.empty(); });
    return toolheads_of_lanes(lane_units, int(topology.tools.size()));
}

bool apply_lane_feeds(DynamicPrintConfig &config)
{
    const auto      *filament_diameter = config.option<ConfigOptionFloats>("filament_diameter");
    const auto      *filament_map_opt  = config.option<ConfigOptionInts>("filament_map");
    std::vector<int> filament_map      = filament_map_opt ? filament_map_opt->values : std::vector<int>();
    filament_map.resize(filament_diameter ? filament_diameter->values.size() : 0, 1);
    if (!apply_lane_feeds(config, filament_map))
        return false;
    config.option<ConfigOptionInts>("filament_map", true)->values = std::move(filament_map);
    config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmManual));
    return true;
}

std::vector<int> planned_lane_toolheads(const ConfigBase &printer_config, const std::vector<int> &synced)
{
    std::vector<int> toolheads = configured_lane_feeds(printer_config);
    if (toolheads.empty() || !delivers_filament_map(printer_config))
        return toolheads;
    const int tool_count = int(printer_config.option<ConfigOptionFloats>("nozzle_diameter")->size());
    for (size_t filament = 0; filament < synced.size(); ++filament) {
        if (synced[filament] < 1 || synced[filament] > tool_count)
            continue;
        if (filament >= toolheads.size())
            toolheads.resize(filament + 1, 0);
        toolheads[filament] = synced[filament];
    }
    return toolheads;
}

bool apply_lane_feeds(const ConfigBase &printer_config, const std::vector<int> &synced, std::vector<int> &filament_map)
{
    const std::vector<int> toolheads = planned_lane_toolheads(printer_config, synced);
    if (toolheads.empty())
        return false;

    for (size_t slot = 0; slot < std::min(toolheads.size(), filament_map.size()); ++slot)
        if (toolheads[slot] > 0)
            filament_map[slot] = toolheads[slot];
    return true;
}

bool apply_lane_feeds(const ConfigBase &config, std::vector<int> &filament_map)
{
    return apply_lane_feeds(config, synced_toolheads(config), filament_map);
}

std::string lane_feeds_text(const std::vector<MachineTopology::MaterialUnit> &material_units, int tool_count)
{
    std::string text;
    for (const int toolhead : toolheads_of_lanes(material_units, tool_count)) {
        if (!text.empty())
            text += ',';
        text += std::to_string(toolhead);
    }
    return text;
}

NozzleKind filament_nozzle(const MachineTopology &topology, const std::vector<int> &filament_map, bool map_assigns_tools, int filament_id)
{
    int tool = filament_id - 1;
    if (map_assigns_tools && topology.tools.size() > 1 && filament_id >= 1 && size_t(filament_id - 1) < filament_map.size())
        tool = filament_map[size_t(filament_id - 1)] - 1;
    if (tool < 0 || tool >= int(topology.tools.size()))
        tool = 0;

    NozzleKind kind;
    auto first = std::find_if(topology.nozzles.begin(), topology.nozzles.end(),
                              [tool](const MachineTopology::Nozzle &nozzle) { return nozzle.tool == tool && nozzle.installed; });
    if (first == topology.nozzles.end())
        first = std::find_if(topology.nozzles.begin(), topology.nozzles.end(),
                             [tool](const MachineTopology::Nozzle &nozzle) { return nozzle.tool == tool; });
    if (first == topology.nozzles.end())
        return kind;
    kind.diameter  = first->diameter;
    kind.flow_type = first->flow_type;
    return kind;
}

} // namespace Slic3r
