#pragma once

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <string>
#include <vector>

namespace Slic3r {

// A printer's multi-material hardware, named after OPCP's capabilities.topology. describe_topology() builds it
// from the printer's settings and what a printer agent reports.
struct MachineTopology
{
    // An independent head, which OPCP calls a tool and Orca an extruder; not the T<n> filament index of G-code.
    // Every tool also has one external spool, OPCP's vir_slot with ams_id 255 minus the tool, which
    // material_units does not list. On a tool whose nozzles have their own lanes, the nozzle at addr_id N has
    // external slot 255 minus N.
    struct Tool
    {
        bool bowden           = false;
        int  nozzle_positions = 1; // more than one on a nozzle rack

        bool operator==(const Tool &rhs) const { return bowden == rhs.bowden && nozzle_positions == rhs.nozzle_positions; }
    };

    // One nozzle position on a tool, so a rack of six is six entries.
    struct Nozzle
    {
        int              tool      = 0;
        int              addr_id   = 0;    // the position on its tool, 0-based; an order number on a rack known only by counts
        bool             installed = true; // false: the position holds no hotend
        double           diameter  = 0.4;
        NozzleVolumeType flow_type = nvtStandard;

        bool operator==(const Nozzle &rhs) const
        {
            return tool == rhs.tool && addr_id == rhs.addr_id && installed == rhs.installed && diameter == rhs.diameter &&
                   flow_type == rhs.flow_type;
        }
    };

    // A filament changer, such as an AMS or a Box Turtle, and the tools its lanes feed.
    struct MaterialUnit
    {
        int lane_count = 1;
        // The tools the whole unit feeds, more than one when it is behind a switch such as the H2D's filament
        // switcher.
        std::vector<int> feeds;
        // The tool each lane feeds, one entry per lane, for a unit whose lanes go to different tools; when set, it
        // replaces feeds.
        std::vector<int> lane_feeds;
        // The addr_id each lane feeds on its tool, one entry per lane, with -1 for a lane that reaches every nozzle of
        // its tool; empty when no lane names a nozzle.
        std::vector<int> lane_nozzles;

        bool operator==(const MaterialUnit &rhs) const
        {
            return lane_count == rhs.lane_count && feeds == rhs.feeds && lane_feeds == rhs.lane_feeds && lane_nozzles == rhs.lane_nozzles;
        }
    };

    std::vector<Tool>         tools;
    std::vector<Nozzle>       nozzles;
    std::vector<MaterialUnit> material_units;
    int                       master_tool = 0;

    // Whether any tool holds more than one nozzle.
    bool has_nozzle_rack() const;
    // Whether the printer's one tool takes its nozzles from a rack.
    bool is_one_tool_rack() const;
    // The number of nozzle positions on each tool.
    std::vector<int> tool_positions() const;
    // Whether a unit lists the tool of each lane, on a printer with more than one tool.
    bool lanes_pick_tools() const;
    // The lanes that feed the tool alone and add to its capacity, which leaves out the lanes that name two or more of
    // its nozzles between them.
    int own_lanes(int tool) const;
    // The same for the lanes that can feed the tool, its own and those of units behind a switch that reaches it.
    int lanes_reaching(int tool) const;
    // The lanes that feed the nozzle at addr_id on the tool, and no other nozzle.
    int lanes_feeding(int tool, int addr_id) const;
    // Whether every installed nozzle of the tool has a lane that feeds it, as on a rack with a lane per hotend; false
    // for nozzles that share one path, and for a tool with no installed nozzle.
    bool feeds_each_nozzle(int tool) const;

    bool operator==(const MachineTopology &rhs) const
    {
        return tools == rhs.tools && nozzles == rhs.nozzles && material_units == rhs.material_units && master_tool == rhs.master_tool;
    }
};

// The units a printer agent reports before slicing, in OPCP's shape, and whether the printer takes a
// filament_mapping when a print starts. It is kept in memory and never saved with the project.
struct ReportedCapabilities
{
    std::vector<MachineTopology::MaterialUnit> material_units;
    // The nozzles mounted, in addr_id order on each tool, with installed false for an empty position; empty when the
    // printer reports none.
    std::vector<MachineTopology::Nozzle> nozzles;
    bool                                 takes_filament_mapping = false;

    bool operator==(const ReportedCapabilities &rhs) const
    {
        return material_units == rhs.material_units && nozzles == rhs.nozzles && takes_filament_mapping == rhs.takes_filament_mapping;
    }
};

// A unit whose lanes go to the tools lane_feeds lists, one per lane; its feeds holds each listed tool once, leaving out
// a negative entry, which marks a lane with no known tool.
MachineTopology::MaterialUnit lane_fed_unit(std::vector<int> lane_feeds);

// Whether the topology reads lane_feeds, which it does with no report when a toolhead holds more than one nozzle or the
// printer has two or more toolheads and neither single extruder multi-material nor IDEX/IQEX mode.
bool reads_lane_feeds(const PrintConfig &config, const ReportedCapabilities *reported);

// Describes the printer that config configures. full_config is the print's full config, which holds the keys the static
// PrintConfig lacks (has_filament_switcher, default_nozzle_volume_type, ams_nozzle_idx). The nozzles of a tool come from
// reported, the project's per-slot rack keys, the profile's per-slot defaults (on one toolhead that is Hybrid or has no
// counts), extruder_nozzle_stats or the tool's own settings, the first that answers for it. The units come from
// reported when there is a report; otherwise from lane_feeds as one unit where reads_lane_feeds() holds, and then from
// extruder_ams_count.
MachineTopology describe_topology(const PrintConfig &config, const ConfigBase &full_config, const ReportedCapabilities *reported = nullptr);

// Whether filament_map says which tool prints each filament, whoever filled it in: the slicer's grouping, the user
// or the printer through its agent. It does on a printer whose slicer groups the filaments onto its nozzles
// (Machine::groups_filaments_onto_nozzles()), on one tool with a nozzle rack, on a printer that takes a
// filament_mapping when a print starts, and on one whose lanes pick its tools.
bool filament_map_assigns_tools(const MachineTopology &topology, bool groups_filaments_onto_nozzles, bool takes_filament_mapping);

// The same for a printer config no Print has applied yet, such as the printer selected in the GUI.
bool filament_map_assigns_tools(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping);

// Whether the topology that a printer config describes is_one_tool_rack().
bool is_one_tool_rack(const DynamicPrintConfig &printer_config);

// Whether the slicer or the user can choose the tool of each filament: filament_map assigns the tools, and the printer's
// lanes do not already fix them (lane_feeds).
bool groups_filaments(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping);

// Whether the GUI's filament map dialog fits the printer: it groups filaments, and the dialog has a zone for each of its
// two tools or each hotend of its rack.
bool shows_filament_map(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping);

// The tool_positions() of the topology that a printer config describes.
std::vector<int> toolhead_positions(const ConfigBase &printer_config);

// The lanes an empty lane_feeds stands for, one for each toolhead in order, or none where filament_map assigns the tools.
std::vector<LaneFeed> default_lane_feeds(const DynamicPrintConfig &printer_config, bool groups_filaments_onto_nozzles, bool takes_filament_mapping);

// The 1-based toolhead of each lane when the printer's lanes pick its tools, read from the config's topology, without a
// printer report. Empty otherwise.
std::vector<int> configured_lane_feeds(const ConfigBase &config);
// The 1-based toolhead each filament prints from on such a printer, 0 for none: filament n is in lane n, or, where
// Orca tells the printer which lane to load, on the toolhead of `synced` (synced_toolheads()). Empty where
// configured_lane_feeds() is.
std::vector<int> planned_lane_toolheads(const ConfigBase &printer_config, const std::vector<int> &synced);
// Sets filament_map to planned_lane_toolheads() (slots without a toolhead keep their value). Returns whether it did.
bool apply_lane_feeds(const ConfigBase &printer_config, const std::vector<int> &synced, std::vector<int> &filament_map);
// The same for a config that holds both the printer's settings and the project's.
bool apply_lane_feeds(const ConfigBase &config, std::vector<int> &filament_map);
// The same for the filament_map of config, sized to its filaments. Also selects the manual filament map mode, because
// the lanes fix each filament's toolhead.
bool apply_lane_feeds(DynamicPrintConfig &config);

// The lane_feeds text for the units a printer reports: the toolhead (1-based) of each lane of the units in order. Empty
// when a lane has no single tool among the tool_count tools.
std::string lane_feeds_text(const std::vector<MachineTopology::MaterialUnit> &material_units, int tool_count);

// The diameter and flow type of a nozzle.
struct NozzleKind
{
    double           diameter  = 0.4;
    NozzleVolumeType flow_type = nvtStandard;
};

// The kind of nozzle that prints a filament (1-based), which is the first installed nozzle of the tool that
// filament_map gives it where the map assigns tools, and of the tool with the filament's number otherwise, the first
// tool for 0 or a number past the tools. A tool with no installed nozzle gives the kind of its first nozzle; a tool
// with no nozzle at all gives the default kind.
NozzleKind filament_nozzle(const MachineTopology &topology, const std::vector<int> &filament_map, bool map_assigns_tools, int filament_id);

} // namespace Slic3r
