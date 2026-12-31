#pragma once

#include "AMSItem.hpp"

#include <wx/string.h>

#include <optional>
#include <string>
#include <vector>

namespace Slic3r {
class MachineObject;
}

namespace Slic3r { namespace GUI {

// A read-only snapshot of how the selected printer's filament sources reach its tools, built from
// the shared device model so every agent can show it: OPCP adds lane_feeds/tool_now, while Bambu
// and generic agents contribute tools, bound AMS units and external slots.
struct AMSTopologyLane
{
    int              slot_id    = -1;
    bool             configured = false; // reported in ams.ams[].tray (status)
    Caninfo          can;
    std::vector<int> tools;              // tools this lane can reach
    int              nozzle     = -1;    // addr_id this lane feeds on its tool, -1 for any hotend
    wxString         label;              // existing slot label, e.g. A1 or B9
};

struct AMSTopologyUnit
{
    int                       ams_id = -1;
    wxString                  label;     // unit letter as the Device tab draws it
    wxString                  name;      // manifest model/unit_name or DevAms display name
    int                       lane_count = 0;
    bool                      present    = false; // listed in status now
    bool                      has_topology = false; // described by the manifest topology
    bool                      dryer = false;
    bool                      rfid = false;
    bool                      has_humidity = false;
    int                       humidity_display_idx = 0;
    int                       humidity_raw = -1;
    bool                      support_drying = false;
    int                       left_dry_time = 0;
    bool                      is_drying = false;
    std::vector<int>          feeds;
    std::optional<int>        routed_tool;
    std::vector<AMSTopologyLane> lanes;
};

struct AMSTopologyTool
{
    int         id = -1;
    wxString    label;
    bool        current = false;
    bool        loaded = false;
    int         loaded_ams_id = -1; // unit id, or 255 - tool for its own holder
    int         loaded_slot = -1;
    bool        loaded_external = false;
};

// A hotend position on a direct-connected rack (H3C): addr_id is its dock minus one.
struct AMSTopologyNozzle
{
    int      addr_id = -1;
    int      tool = -1; // tool the rack belongs to
    bool     installed = false;
    bool     mounted = false; // the hotend is on the toolhead now
    wxString diameter;
    wxString flow;
};

struct AMSTopologyExternal
{
    int      tool{-1}; // tool the holder feeds, -1 when its id does not name a reported tool
    int      ams_id{-1};
    bool     present = false; // vir_slot has an entry for this holder
    Caninfo  can;
    wxString label;
};

struct AMSTopologyModel
{
    std::vector<AMSTopologyTool>     tools;
    std::vector<AMSTopologyUnit>     units;
    std::vector<AMSTopologyNozzle>   nozzles;
    std::vector<AMSTopologyExternal> externals;

    const AMSTopologyTool*     tool(int id) const;
    const AMSTopologyUnit*     unit(int ams_id) const;
    const AMSTopologyExternal* external(int tool) const;
    const AMSTopologyExternal* external_by_slot(int ams_id) const;
};

AMSTopologyModel build_ams_topology(MachineObject* obj);

}} // namespace Slic3r::GUI
