#pragma once

#include "libslic3r/PrintConfig.hpp"

#include <vector>

namespace Slic3r {

// A printer's multi-material hardware, named after OPCP's capabilities.topology. describe_topology() builds it
// from the printer's settings and what a printer agent reports.
struct MachineTopology
{
    // An independent head, which OPCP calls a tool and Orca an extruder; not the T<n> filament index of G-code.
    // Every tool also has one external spool, OPCP's vir_slot with ams_id 255 minus the tool, which
    // material_units does not list.
    struct Tool
    {
        bool bowden           = false;
        int  nozzle_positions = 1; // more than one on a nozzle rack
        // The nozzle, an index into nozzles, that the tool's units and external spool feed when its nozzles keep
        // their own filament; -1 when every nozzle on the tool prints the filament the tool holds.
        int fed_nozzle = -1;

        bool operator==(const Tool &rhs) const
        {
            return bowden == rhs.bowden && nozzle_positions == rhs.nozzle_positions && fed_nozzle == rhs.fed_nozzle;
        }
    };

    // One nozzle the profile expects on a tool, so a rack of six is six entries.
    struct Nozzle
    {
        int              tool      = 0;
        double           diameter  = 0.4;
        NozzleVolumeType flow_type = nvtStandard;
        // Keeps its own filament loaded while parked, so it holds one filament and a change to it loads none.
        bool own_path = false;

        bool operator==(const Nozzle &rhs) const
        {
            return tool == rhs.tool && diameter == rhs.diameter && flow_type == rhs.flow_type && own_path == rhs.own_path;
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

        bool operator==(const MaterialUnit &rhs) const
        {
            return lane_count == rhs.lane_count && feeds == rhs.feeds && lane_feeds == rhs.lane_feeds;
        }
    };

    std::vector<Tool>         tools;
    std::vector<Nozzle>       nozzles;
    std::vector<MaterialUnit> material_units;
    int                       master_tool = 0;

    // Whether any tool holds more than one nozzle.
    bool has_nozzle_rack() const;
    // The lanes that feed the tool alone.
    int own_lanes(int tool) const;
    // The lanes that can feed the tool, its own and those of units behind a switch that reaches it.
    int lanes_reaching(int tool) const;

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
    bool                                       takes_filament_mapping = false;

    bool operator==(const ReportedCapabilities &rhs) const
    {
        return material_units == rhs.material_units && takes_filament_mapping == rhs.takes_filament_mapping;
    }
};

// Describes the printer that config configures, with has_filament_switcher from the project setting of that name.
// The units come from reported when there is a report, and from extruder_ams_count otherwise.
MachineTopology describe_topology(const PrintConfig &config, bool has_filament_switcher, const ReportedCapabilities *reported = nullptr);

// Whether filament_map says which tool prints each filament, whoever filled it in: the slicer's grouping, the user
// or the printer through its agent. It does on a printer family whose slicer groups the filaments onto its nozzles
// (vendor_groups_filaments), on one tool with a nozzle rack, and on a printer that takes a filament_mapping when a
// print starts.
bool filament_map_assigns_tools(const MachineTopology &topology, bool vendor_groups_filaments, bool takes_filament_mapping);

// The diameter and flow type of a nozzle.
struct NozzleKind
{
    double           diameter  = 0.4;
    NozzleVolumeType flow_type = nvtStandard;
};

// The kind of nozzle that prints a filament (1-based), which is the first nozzle of the tool that filament_map gives
// it where the map assigns tools, and of the tool with the filament's number otherwise, the first tool for 0 or a
// number past the tools. A picked_diameter above zero, the diameter a user picked for the filament, replaces the
// tool's and takes the flow type of the tool's first nozzle of that diameter.
NozzleKind filament_nozzle(const MachineTopology &topology, const std::vector<int> &filament_map, bool map_assigns_tools, int filament_id,
                           double picked_diameter = 0.);

} // namespace Slic3r
