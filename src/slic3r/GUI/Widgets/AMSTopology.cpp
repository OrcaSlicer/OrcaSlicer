#include "AMSTopology.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/Widgets/AMSItem.hpp"

#include <wx/app.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include <wx/string.h>

namespace Slic3r { namespace GUI {

namespace {

wxString slot_label_for(MachineObject* obj, int ams_id, int slot_id, const wxString& unit_label)
{
    if (obj && wxTheApp != nullptr) {
        if (const wxString label = slot_automation_name(obj, std::to_string(ams_id), std::to_string(slot_id)); !label.empty())
            return label;
    }
    if (unit_label.StartsWith("#"))
        return wxString::Format("%s-%d", unit_label, slot_id + 1);
    return wxString::Format(unit_label.IsNumber() ? "%s-%d" : "%s%d", unit_label, slot_id + 1);
}

wxString external_label_for(MachineObject* obj, int ams_id)
{
    if (const wxString label = slot_automation_name(obj, std::to_string(ams_id), "0"); !label.empty())
        return label;
    return _L("Ext");
}

} // namespace

const AMSTopologyTool* AMSTopologyModel::tool(int id) const
{
    for (const auto& t : tools)
        if (t.id == id)
            return &t;
    return nullptr;
}

const AMSTopologyUnit* AMSTopologyModel::unit(int ams_id) const
{
    for (const auto& u : units)
        if (u.ams_id == ams_id)
            return &u;
    return nullptr;
}

const AMSTopologyExternal* AMSTopologyModel::external(int tool_id) const
{
    for (const auto& e : externals)
        if (e.tool == tool_id)
            return &e;
    return nullptr;
}

const AMSTopologyExternal* AMSTopologyModel::external_by_slot(int ams_id) const
{
    for (const auto& e : externals)
        if (e.ams_id == ams_id)
            return &e;
    return nullptr;
}

AMSTopologyModel build_ams_topology(MachineObject* obj)
{
    AMSTopologyModel model;
    if (!obj)
        return model;

    DevExtderSystem* ext_sys = obj->GetExtderSystem();
    DevFilaSystem* fila = obj->GetFilaSystem().get();

    // Tools reported by the device: Bambu/OPCP device.extruder, or the legacy single/dual pair.
    std::vector<int> tool_ids;
    if (ext_sys) {
        const int count = ext_sys->GetTotalExtderCount();
        for (int display_index = 0; display_index < count; ++display_index) {
            const int tool = obj->device_tool_for_display_index(display_index);
            if (tool >= 0)
                tool_ids.push_back(tool);
        }
        if (tool_ids.empty()) {
            for (const DevExtder& ext : ext_sys->GetExtruders())
                tool_ids.push_back(ext.GetExtId());
        }
        if (tool_ids.empty()) {
            for (int id = 0; id < std::max(1, count); ++id)
                tool_ids.push_back(id);
        }
    }
    if (tool_ids.empty())
        tool_ids.push_back(0);
    const int current_tool = ext_sys ? ext_sys->GetCurrentExtderId() : 0;
    const int tool_count = static_cast<int>(tool_ids.size());

    for (const int id : tool_ids) {
        AMSTopologyTool tool;
        tool.id = id;
        tool.label = MachineObject::tool_display_name(id);
        tool.current = id == current_tool;
        if (ext_sys) {
            if (const auto ext = ext_sys->GetExtderById(id)) {
                const DevAmsSlotInfo& now = ext->GetSlotNow();
                if (now.slot_id != "255" && !now.slot_id.empty() && !now.ams_id.empty()) {
                    try {
                        const int ams = std::stoi(now.ams_id);
                        const int slot = std::stoi(now.slot_id);
                        tool.loaded = true;
                        tool.loaded_ams_id = ams;
                        tool.loaded_slot = slot;
                        tool.loaded_external = ams >= 241 && ams <= VIRTUAL_TRAY_MAIN_ID;
                    } catch (...) {}
                }
            }
        }
        model.tools.push_back(std::move(tool));
    }

    // The rack's hotend positions (H3C / P3C direct-connected rack), one entry per dock the printer reports.
    if (DevNozzleSystem* nozzle_sys = obj->GetNozzleSystem()) {
        const std::shared_ptr<DevNozzleRack> rack = nozzle_sys->GetNozzleRack();
        if (rack && rack->IsDirectConnectedRack()) {
            constexpr int kMaxRackNozzles = 64;
            int count = std::min(std::max(0, rack->GetTotalRackNozzleCount()), kMaxRackNozzles);
            const auto consider = [&count](const std::map<int, DevNozzle>& nozzles) {
                for (const auto& [id, nozzle] : nozzles)
                    if (const auto addr = nozzle.GetAddrId(); addr && *addr >= 0 && *addr < kMaxRackNozzles)
                        count = std::max(count, *addr + 1);
            };
            consider(nozzle_sys->GetExtNozzles());
            consider(nozzle_sys->GetRackNozzles());
            const std::optional<int> mounted = nozzle_sys->GetMountedNozzleAddrId(MAIN_EXTRUDER_ID);
            for (int addr = 0; addr < count; ++addr) {
                AMSTopologyNozzle nozzle;
                nozzle.addr_id = addr;
                nozzle.tool = MAIN_EXTRUDER_ID;
                nozzle.mounted = mounted.has_value() && *mounted == addr;
                if (const auto dev_nozzle = nozzle_sys->GetNozzleByAddrId(addr)) {
                    nozzle.installed = !dev_nozzle->IsEmpty();
                    if (dev_nozzle->GetNozzleDiameter() > 0)
                        nozzle.diameter = dev_nozzle->GetNozzleDiameterStr();
                    if (dev_nozzle->GetNozzleFlowType() != NozzleFlowType::NONE_FLOWTYPE)
                        nozzle.flow = dev_nozzle->GetNozzleFlowTypeStr();
                }
                model.nozzles.push_back(std::move(nozzle));
            }
        }
    }

    // Units: every topology entry plus every unit currently in status, present or absent.
    std::set<int> unit_ids;
    if (fila) {
        for (const auto& [id, unit] : fila->GetTopologyUnits())
            unit_ids.insert(id);
        for (const auto& [id, ams] : fila->GetAmsList()) {
            try { unit_ids.insert(std::stoi(id)); } catch (...) {}
        }
    }

    int unit_position = 0;
    for (const int ams_id : unit_ids) {
        DevAms* ams = fila ? fila->GetAmsById(std::to_string(ams_id)) : nullptr;
        const DevTopologyUnit* topo = fila ? fila->GetTopologyUnit(ams_id) : nullptr;
        const bool present = ams && ams->IsExist();

        AMSTopologyUnit unit;
        unit.ams_id = ams_id;
        unit.present = present;
        unit.has_topology = topo != nullptr;
        const int position = unit_position++;
        unit.label = present ? ams_unit_label(obj, ams_id, position) : wxString::Format("#%d", ams_id);
        if (topo) {
            const std::string display = !topo->unit_name.empty() ? topo->unit_name : topo->model;
            unit.name = wxString::FromUTF8(display);
            unit.dryer = topo->dryer;
            unit.rfid = topo->rfid;
            unit.feeds = topo->feeds;
        }
        AMSinfo info;
        if (present) {
            info.parse_ams_info(obj, ams, fila ? fila->IsDetectRemainEnabled() : false, obj->is_support_ams_humidity);
            if (unit.name.empty())
                unit.name = ams->GetDisplayName();
            if (!info.feeds.empty())
                unit.feeds = info.feeds;
            unit.routed_tool = info.routed_tool;
            unit.has_humidity = info.ams_type == AMSModel::GENERIC_AMS || info.ams_type == AMSModel::N3F_AMS ||
                                info.ams_type == AMSModel::N3S_AMS || is_rack_ams_model(info.ams_type);
            unit.humidity_display_idx = unit.has_humidity ? info.get_humidity_display_idx() : 0;
            unit.humidity_raw = info.ams_type == AMSModel::GENERIC_AMS ? -1 : info.humidity_raw;
            unit.support_drying = info.support_drying();
            unit.left_dry_time = info.left_dray_time;
            unit.is_drying     = info.is_drying;
        }
        unit.lane_count = topo ? topo->lane_count : (ams ? ams->GetSlotCount() : 0);
        if (!topo && present) {
            const auto& trays = ams->GetTrays();
            for (const auto& [tray_id, tray] : trays) {
                try {
                    const int id = std::stoi(tray_id);
                    if (id >= 0 && id < 64)
                        unit.lane_count = std::max(unit.lane_count, id + 1);
                } catch (...) {}
            }
        }

        const bool unbound_opcp = present && ams->GetBindedExtruderSet().empty();
        const int extruder_id = present ? ams->GetExtruderId() : -1;
        for (int slot = 0; slot < unit.lane_count; ++slot) {
            AMSTopologyLane lane;
            lane.slot_id = slot;
            lane.label = slot_label_for(obj, ams_id, slot, unit.label);
            lane.can = Caninfo();
            lane.can.can_id = std::to_string(slot);
            lane.can.material_state = AMSCanType::AMS_CAN_TYPE_NONE;
            if (present) {
                for (const Caninfo& can : info.cans) {
                    try {
                        if (std::stoi(can.can_id) == slot) {
                            lane.configured = true;
                            lane.can = can;
                            break;
                        }
                    } catch (...) {}
                }
            }
            std::set<int> reach;
            if (topo) {
                if (!topo->lane_feeds.empty()) {
                    if (slot < static_cast<int>(topo->lane_feeds.size()))
                        reach.insert(topo->lane_feeds[static_cast<size_t>(slot)]);
                } else {
                    reach.insert(topo->feeds.begin(), topo->feeds.end());
                }
            }
            if (present) {
                const std::set<int> lane_tools = ams->GetLaneTools(slot);
                reach.insert(lane_tools.begin(), lane_tools.end());
                if (!unbound_opcp && reach.empty() && extruder_id >= 0)
                    reach.insert(extruder_id);
                if (!unbound_opcp && reach.empty() && lane.configured) {
                    const std::vector<int> can_tools = info.can_tools(lane.can);
                    reach.insert(can_tools.begin(), can_tools.end());
                }
            }
            lane.tools.assign(reach.begin(), reach.end());
            if (topo && slot < static_cast<int>(topo->lane_nozzles.size()))
                lane.nozzle = topo->lane_nozzles[static_cast<std::size_t>(slot)];
            if (present) {
                const int info_nozzle = info.lane_nozzle(slot);
                if (info_nozzle >= 0)
                    lane.nozzle = info_nozzle;
            }
            unit.lanes.push_back(std::move(lane));
        }
        model.units.push_back(std::move(unit));
    }

    const int no_rank = std::numeric_limits<int>::max();
    const auto tool_rank = [&model](int tool_id) {
        for (int i = 0; i < static_cast<int>(model.tools.size()); ++i)
            if (model.tools[static_cast<std::size_t>(i)].id == tool_id)
                return i;
        return no_rank;
    };
    const auto unit_sort_key = [&](const AMSTopologyUnit& unit) {
        int first = no_rank;
        int last = -1;
        const auto consider = [&](int tool_id) {
            const int rank = tool_rank(tool_id);
            if (rank == no_rank)
                return;
            first = std::min(first, rank);
            last = std::max(last, rank);
        };
        for (const AMSTopologyLane& lane : unit.lanes)
            for (const int tool_id : lane.tools)
                consider(tool_id);
        if (last < 0)
            for (const int tool_id : unit.feeds)
                consider(tool_id);
        return last < 0 ? std::pair<int, int>{ no_rank, no_rank } : std::pair<int, int>{ first, last };
    };
    std::sort(model.units.begin(), model.units.end(), [&](const AMSTopologyUnit& a, const AMSTopologyUnit& b) {
        const auto ka = unit_sort_key(a);
        const auto kb = unit_sort_key(b);
        return ka != kb ? ka < kb : a.ams_id < b.ams_id;
    });

    // External spool holders are filament sources, drawn in the top row beside AMS units and above
    // the tools they feed. A printer can report more holders than tools (e.g. the H3C's 247..255),
    // so every reported slot is kept by its id.
    std::set<int> added_externals;
    const auto add_external = [&](int ams_id, int tool) {
        if (ams_id < 0 || ams_id > VIRTUAL_TRAY_MAIN_ID || !added_externals.insert(ams_id).second)
            return;
        AMSTopologyExternal ext;
        ext.tool = tool;
        ext.ams_id = ams_id;
        ext.label = external_label_for(obj, ams_id);
        DevAmsTray* tray = obj->get_external_virtual_tray(std::to_string(ams_id));
        ext.present = tray != nullptr;
        ext.can = Caninfo();
        ext.can.can_id = "0";
        ext.can.material_state = AMSCanType::AMS_CAN_TYPE_NONE;
        if (tray) {
            AMSinfo info;
            info.parse_ext_info(obj, *tray);
            if (!info.cans.empty())
                ext.can = info.cans.front();
        }
        model.externals.push_back(std::move(ext));
    };
    for (const int tool_id : tool_ids) {
        if (tool_id < 0 || tool_id > 14)
            continue; // ams_id 240 (a 16th tool's holder) is unused (OPCP 06, Slot identity)
        add_external(VIRTUAL_TRAY_MAIN_ID - tool_id, tool_id);
    }
    for (const DevAmsTray& tray : obj->vt_slot) {
        if (tray.is_slot_placeholder)
            continue;
        try {
            const int ams_id = std::stoi(tray.id);
            if (ams_id >= VIRTUAL_TRAY_MAIN_ID - 14 && ams_id <= VIRTUAL_TRAY_MAIN_ID && added_externals.count(ams_id) == 0)
                add_external(ams_id, external_holder_tool(obj, ams_id));
        } catch (...) {}
    }

    return model;
}

}} // namespace Slic3r::GUI
