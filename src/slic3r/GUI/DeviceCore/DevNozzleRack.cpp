#include "DevNozzleRack.h"
#include "DevFilaSystem.h"

#include <slic3r/GUI/DeviceCore/DevUtil.h>
#include <wx/event.h>
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <utility>
#include "slic3r/Utils/OPCPCommands.hpp"

wxDEFINE_EVENT(DEV_RACK_EVENT_READING_FINISHED, wxCommandEvent);
namespace Slic3r
{

DevNozzleRack::DevNozzleRack(DevNozzleSystem* nozzle_system)
    : wxEvtHandler(), m_nozzle_system(nozzle_system)
{

}


void DevNozzleRack::ClearOpcpState()
{
    m_position = RACK_POS_UNKNOWN;
    m_status = RACK_STATUS_UNKNOWN;
    m_cali_status = Rack_CALI_UNKNOWN;
    m_rack_cali_detail_bits = 0;
    m_primary_opcp_rack_id.clear();
    m_opcp_racks.clear();
    m_rack_nozzles.clear();
}

void DevNozzleRack::Reset()
{
    ClearOpcpState();
}

bool DevNozzleRack::IsHotendDockingCalibrated(int addr_id) const
{
    if (addr_id < 0) {
        return false;
    }
    return DevUtil::get_flag_bits(m_rack_cali_detail_bits, 5 + addr_id, 1) == 1;
}

bool DevNozzleRack::HasHotendSlotDockingCalibrated() const
{
    const int slot_count = GetTotalRackNozzleCount();
    for (int addr_id = 0; addr_id < slot_count; ++addr_id) {
        if (IsHotendDockingCalibrated(addr_id)) {
            return true;
        }
    }
    return false;
}

void DevNozzleRack::SendReadingFinished()
{
   wxCommandEvent evt(DEV_RACK_EVENT_READING_FINISHED);
   evt.SetEventObject(this);
   wxPostEvent(this, evt);
}

bool DevNozzleRack::IsDirectConnectedRack() const
{
    return m_direct_connected;
}

DevNozzle DevNozzleRack::GetNozzle(int idx) const
{
    auto iter = m_rack_nozzles.find(idx);
    if (iter == m_rack_nozzles.end()) {
        DevNozzle nozzle;
        nozzle.SetOnRack(true);
        return nozzle;
    }

    return iter->second;
}

DevFirmwareVersionInfo DevNozzleRack::GetNozzleFirmwareInfo(int nozzle_id) const
{
    auto iter = m_rack_nozzles_firmware.find(nozzle_id);
    return iter != m_rack_nozzles_firmware.end() ? iter->second : DevFirmwareVersionInfo();
}


namespace {
template<typename Fn>
void for_each_rack_nozzle(const std::map<int, DevNozzle>& legacy, const std::map<std::string, DevNozzleRack::OpcpRackState>& racks, Fn&& fn)
{
    if (racks.empty()) {
        for (const auto& [id, nozzle] : legacy)
            fn(id, nozzle);
        return;
    }
    for (const auto& [rack_id, rack] : racks)
        for (const auto& [id, nozzle] : rack.nozzles)
            fn(id, nozzle);
}
} // namespace

bool DevNozzleRack::HasUnreliableNozzles() const
{
    bool result = false;
    for_each_rack_nozzle(m_rack_nozzles, m_opcp_racks, [&result](int, const DevNozzle& nozzle) {
        if (!nozzle.IsInfoReliable())
            result = true;
    });
    return result;
}

bool DevNozzleRack::HasUnknownNozzles() const
{
    bool result = false;
    for_each_rack_nozzle(m_rack_nozzles, m_opcp_racks, [&result](int, const DevNozzle& nozzle) {
        if (nozzle.IsUnknown())
            result = true;
    });
    return result;
}

int DevNozzleRack::GetKnownNozzleCount() const
{
    int count = 0;
    for_each_rack_nozzle(m_rack_nozzles, m_opcp_racks, [&count](int, const DevNozzle& nozzle) {
        if (!nozzle.IsEmpty() && !nozzle.IsUnknown())
            ++count;
    });
    return count;
}

namespace {
DevNozzleRack::RackPos s_rack_pos_from_string(const std::string& position)
{
    if (position == "center")
        return DevNozzleRack::RACK_POS_CENTRE;
    if (position == "a_top")
        return DevNozzleRack::RACK_POS_A_TOP;
    if (position == "b_top")
        return DevNozzleRack::RACK_POS_B_TOP;
    return DevNozzleRack::RACK_POS_UNKNOWN;
}

DevNozzleRack::RackStatus s_rack_status_from_string(const std::string& state)
{
    if (state == "idle")
        return DevNozzleRack::RACK_STATUS_IDLE;
    if (state == "centering_nozzle")
        return DevNozzleRack::RACK_STATUS_HOTEND_CENTRE;
    if (state == "centering_tool")
        return DevNozzleRack::RACK_STATUS_TOOLHEAD_CENTRE;
    if (state == "calibrating")
        return DevNozzleRack::RACK_STATUS_CALIBRATE_HOTEND_RACK;
    if (state == "cutting")
        return DevNozzleRack::RACK_STATUS_CUT_MATERIAL;
    if (state == "unlocking")
        return DevNozzleRack::RACK_STATUS_UNLOCK_HOTEND;
    if (state == "lifting")
        return DevNozzleRack::RACK_STATUS_LIFT_HOTEND_RACK;
    if (state == "placing")
        return DevNozzleRack::RACK_STATUS_PLACE_HOTEND;
    if (state == "picking")
        return DevNozzleRack::RACK_STATUS_PICK_HOTEND;
    if (state == "locking")
        return DevNozzleRack::RACK_STATUS_LOCK_HOTEND;
    return DevNozzleRack::RACK_STATUS_UNKNOWN;
}
} // namespace

void DevNozzleRack::ParseOpcp(const nlohmann::json& nozzle_json)
{
    if (!nozzle_json.is_object())
        return;
    const auto racks_it = nozzle_json.find("racks");
    if (racks_it == nozzle_json.end()) {
        // `racks` is optional; an absent key does not say the rack list is empty. `[]` clears.
        return;
    }
    ClearOpcpState();
    if (!racks_it->is_array() || racks_it->empty())
        return;

    for (const auto& rack : *racks_it) {
        if (!rack.is_object())
            continue;
        const auto id_it = rack.find("id");
        if (id_it == rack.end() || !id_it->is_string() || id_it->get_ref<const std::string&>().empty())
            continue;
        OpcpRackState state;
        state.id = id_it->get<std::string>();
        if ((state.id.empty()) || m_opcp_racks.count(state.id) != 0)
            continue;
        if (const TopologyRack* topo = FindTopologyRack(state.id)) {
            state.direct = topo->direct;
            state.kind   = topo->direct ? "direct" : "shared";
        }
        if (const auto it = rack.find("position"); it != rack.end() && it->is_string())
            state.position = s_rack_pos_from_string(it->get_ref<const std::string&>());
        if (const auto it = rack.find("state"); it != rack.end() && it->is_string())
            state.status = s_rack_status_from_string(it->get_ref<const std::string&>());
        if (const auto it = rack.find("calibrated"); it != rack.end() && it->is_boolean())
            state.cali_status = it->get<bool>() ? Rack_CALI_OK : Rack_CALI_NOT;

        if (const auto positions_it = rack.find("positions");
            positions_it != rack.end() && positions_it->is_array()) {
            for (const auto& pos : *positions_it) {
                if (!pos.is_object())
                    continue;
                const auto pos_id_it = pos.find("id");
                const auto occupied_it = pos.find("occupied");
                if (pos_id_it == pos.end() || !pos_id_it->is_number_integer() ||
                    pos_id_it->get<long long>() < 0 || occupied_it == pos.end() || !occupied_it->is_boolean())
                    continue;
                const int position_id = pos_id_it->get<int>();
                if (state.positions.count(position_id) != 0)
                    continue;
                OpcpRackPosition position;
                position.id = position_id;
                position.occupied = occupied_it->get<bool>();
                if (position.occupied) {
                    if (const auto nozzle_it = pos.find("nozzle_id");
                        nozzle_it != pos.end() && nozzle_it->is_number_integer()) {
                        const long long nozzle_id = nozzle_it->get<long long>();
                        if (nozzle_id >= 0 && nozzle_id <= 63)
                            position.nozzle_id = static_cast<int>(nozzle_id);
                    }
                }
                if (const auto connected_it = pos.find("connected");
                    connected_it != pos.end() && connected_it->is_boolean())
                    position.connected = connected_it->get<bool>();
                state.positions.emplace(position_id, std::move(position));
            }
        }

        if (m_primary_opcp_rack_id.empty()) {
            m_primary_opcp_rack_id = state.id;
            m_position  = state.position;
            m_status    = state.status;
            m_cali_status = state.cali_status;
            m_rack_cali_detail_bits = 0;
            if (state.cali_status == Rack_CALI_OK) {
                for (const auto& [position_id, position] : state.positions) {
                    if (position_id >= 0 && position_id < 26)
                        m_rack_cali_detail_bits |= (1 << (5 + position_id));
                }
            }
        }
        m_opcp_racks.emplace(state.id, std::move(state));
    }
    if (!m_opcp_racks.empty())
        m_is_supported = true;
}

void DevNozzleRack::ParseOpcpTopology(const nlohmann::json& topology)
{
    m_topology_racks.clear();
    m_is_supported = false;
    m_direct_connected = false;
    for (auto& [id, rack] : m_opcp_racks) {
        rack.kind.clear();
        rack.direct = false;
    }
    if (!topology.is_object())
        return;
    const auto racks_it = topology.find("nozzle_racks");
    if (racks_it == topology.end() || !racks_it->is_array())
        return;
    bool any_direct = false;
    for (const auto& rack : *racks_it) {
        if (!rack.is_object())
            continue;
        const auto id_it = rack.find("id");
        const auto kind_it = rack.find("kind");
        if (id_it == rack.end() || !id_it->is_string() || id_it->get_ref<const std::string&>().empty() ||
            kind_it == rack.end() || !kind_it->is_string())
            continue;
        const std::string& kind = kind_it->get_ref<const std::string&>();
        if (kind != "shared" && kind != "direct")
            continue;
        TopologyRack topo;
        topo.id = id_it->get<std::string>();
        if (m_topology_racks.count(topo.id) != 0)
            continue;
        topo.direct = kind == "direct";
        any_direct = any_direct || topo.direct;
        if (const auto positions_it = rack.find("positions");
            positions_it != rack.end() && positions_it->is_array()) {
            for (const auto& pos : *positions_it) {
                if (!pos.is_object())
                    continue;
                const auto pos_id_it = pos.find("id");
                const auto tools_it = pos.find("tools");
                if (pos_id_it == pos.end() || !pos_id_it->is_number_integer() ||
                    pos_id_it->get<long long>() < 0 || tools_it == pos.end() || !tools_it->is_array())
                    continue;
                TopologyRackPosition position;
                position.id = pos_id_it->get<int>();
                if (topo.positions.count(position.id) != 0)
                    continue;
                for (const auto& tool : *tools_it) {
                    const int tool_index = OPCP::tool_index(tool);
                    if (tool_index >= 0 && std::find(position.tools.begin(), position.tools.end(), tool_index) == position.tools.end())
                        position.tools.push_back(tool_index);
                }
                if (!position.tools.empty())
                    topo.positions.emplace(position.id, std::move(position));
            }
        }
        if (const auto live_it = m_opcp_racks.find(topo.id); live_it != m_opcp_racks.end()) {
            live_it->second.direct = topo.direct;
            live_it->second.kind   = topo.direct ? "direct" : "shared";
        }
        m_topology_racks.emplace(topo.id, std::move(topo));
        m_is_supported = true;
    }
    m_direct_connected = any_direct;
}

const DevNozzleRack::OpcpRackState* DevNozzleRack::FindOpcpRack(const std::string& id) const
{
    const auto it = m_opcp_racks.find(id);
    return it == m_opcp_racks.end() ? nullptr : &it->second;
}

const DevNozzleRack::TopologyRack* DevNozzleRack::FindTopologyRack(const std::string& id) const
{
    const auto it = m_topology_racks.find(id);
    return it == m_topology_racks.end() ? nullptr : &it->second;
}

std::optional<DevNozzle> DevNozzleRack::GetOpcpRackNozzle(const std::string& rack_id, int position_id) const
{
    const OpcpRackState* rack = FindOpcpRack(rack_id);
    if (!rack)
        return std::nullopt;
    const auto it = rack->nozzles.find(position_id);
    return it == rack->nozzles.end() ? std::nullopt : std::make_optional(it->second);
}

void DevNozzleRack::SetOpcpRackNozzles(const std::map<std::string, std::map<int, DevNozzle>>& nozzles)
{
    for (auto& [id, rack] : m_opcp_racks) {
        const auto it = nozzles.find(id);
        rack.nozzles = it == nozzles.end() ? std::map<int, DevNozzle>{} : it->second;
        for (auto& [position_id, nozzle] : rack.nozzles) {
            nozzle.m_rack_id          = id;
            nozzle.m_rack_position_id = position_id;
            if (rack.direct)
                nozzle.m_rack_kind = "direct";
            else if (!rack.kind.empty())
                nozzle.m_rack_kind = rack.kind;
        }
    }

    // Keep the legacy single-rack map usable for the primary rack's position ids, and merge
    // additional racks under non-colliding keys so inventory consumers see every rack nozzle.
    // A nozzle from another rack carries its true rack id/position alongside the unique key, and
    // its m_nozzle_id takes the key so GetNozzlePosId cannot collide across racks either.
    m_rack_nozzles.clear();
    auto append_rack = [this](const OpcpRackState& rack, bool primary) {
        for (const auto& [position_id, source_nozzle] : rack.nozzles) {
            DevNozzle nozzle = source_nozzle;
            nozzle.m_rack_id          = rack.id;
            nozzle.m_rack_position_id = position_id;
            if (rack.direct)
                nozzle.m_rack_kind = "direct";
            else if (!rack.kind.empty())
                nozzle.m_rack_kind = rack.kind;
            int key = position_id;
            while (m_rack_nozzles.count(key) != 0)
                key += 0x100;
            if (!primary)
                nozzle.m_nozzle_id = key;
            m_rack_nozzles.emplace(key, std::move(nozzle));
        }
    };
    if (const OpcpRackState* primary = FindOpcpRack(m_primary_opcp_rack_id))
        append_rack(*primary, true);
    for (const auto& [id, rack] : m_opcp_racks) {
        if (id == m_primary_opcp_rack_id)
            continue;
        append_rack(rack, false);
    }
}

int DevNozzleRack::GetTotalRackNozzleCount() const
{
    // One position per external spool the printer reports, so 0 until the external spools are reported.
    if (!IsDirectConnectedRack())
        return 0;
    // Canonical rack positions directly name the docks the printer reports.
    if (const OpcpRackState* rack = FindOpcpRack(m_primary_opcp_rack_id); rack && !rack->positions.empty()) {
        int max_position = -1;
        for (const auto& [id, pos] : rack->positions)
            max_position = std::max(max_position, id);
        return max_position + 1;
    }
    if (!m_topology_racks.empty()) {
        for (const auto& [id, topo] : m_topology_racks) {
            if (topo.direct && !topo.positions.empty()) {
                int max_position = -1;
                for (const auto& [pos_id, pos] : topo.positions)
                    max_position = std::max(max_position, pos_id);
                return max_position + 1;
            }
        }
    }
    MachineObject* obj = m_nozzle_system ? m_nozzle_system->GetOwner() : nullptr;
    return obj ? (int) obj->vt_slot.size() : 0;
}

};
