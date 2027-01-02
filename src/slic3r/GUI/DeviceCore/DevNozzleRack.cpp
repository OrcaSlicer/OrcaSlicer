#include "DevNozzleRack.h"
#include "DevUtil.h"
#include "DevFilaSystem.h"

#include <cstdint>
#include <wx/event.h>
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

wxDEFINE_EVENT(DEV_RACK_EVENT_READING_FINISHED, wxCommandEvent);
namespace Slic3r
{

DevNozzleRack::DevNozzleRack(DevNozzleSystem* nozzle_system)
    : wxEvtHandler(), m_nozzle_system(nozzle_system)
{

}


void DevNozzleRack::Reset()
{
    m_position = RACK_POS_UNKNOWN;
    m_status = RACK_STATUS_UNKNOWN;
    m_rack_type = RackType_Unknown;
    m_rack_cali_detail_bits = 0;
    m_rack_nozzles.clear();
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
    if (m_rack_type != RackType_Unknown)
        return m_rack_type > RackType_AB;
    // Older reports omit the rack type. The H3C uses a direct-connected rack.
    const MachineObject* owner = m_nozzle_system ? m_nozzle_system->GetOwner() : nullptr;
    return owner && owner->printer_type == "N10";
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


bool DevNozzleRack::HasUnreliableNozzles() const
{
    for (const auto& nozzle : m_rack_nozzles)
    {
        if (!nozzle.second.IsInfoReliable())
        {
            return true;
        }
    }
    return false;
}

bool DevNozzleRack::HasUnknownNozzles() const
{
    for (const auto& nozzle : m_rack_nozzles)
    {
        if (nozzle.second.IsUnknown())
        {
            return true;
        }
    }
    return false;
}

int DevNozzleRack::GetKnownNozzleCount() const
{
    int count = 0;
    for (const auto& nozzle : m_rack_nozzles)
    {
        if (!nozzle.second.IsEmpty() && !nozzle.second.IsUnknown())
        {
            count++;
        }
    }

    return count;
}

void DevNozzleRack::ParseRackInfo(const nlohmann::json& rack_info)
{
    ParseRackInfoV1_0(rack_info);
}

void DevNozzleRack::ParseRackInfoV1_0(const nlohmann::json& rack_info)
{
    const auto info2 = rack_info.find("info2");
    const bool has_info2 = info2 != rack_info.end() && info2->is_number_integer() && *info2 >= 0;
    if (has_info2) {
        m_rack_type = static_cast<RackType>(DevUtil::get_flag_bits(info2->get<std::uint64_t>(), 1, 4));
    } else if (m_rack_type == RackType_Unknown && rack_info.contains("info") && !IsDirectConnectedRack()) {
        m_rack_type = RackType_AB;
    }

    DevJsonValParser::ParseVal(rack_info, "stat", m_status, RACK_STATUS_UNKNOWN);
    if (m_status < RACK_STATUS_UNKNOWN || m_status >= RACK_STATUS_END)
    {
        m_status = RACK_STATUS_UNKNOWN; // Reset to default if out of range
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": Invalid rack status: " << m_status << ", reset";
    }

    DevJsonValParser::ParseVal(rack_info, "pos", m_position, RACK_POS_UNKNOWN);
    if (m_position < RACK_POS_UNKNOWN || m_position >= RACK_POS_END)
    {
        m_position = RACK_POS_UNKNOWN; // Reset to default if out of range
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": Invalid rack position: " << m_position << ", reset";
    }

    if (has_info2) {
        m_cali_status = static_cast<RackCaliStatus>(DevUtil::get_flag_bits(info2->get<std::uint64_t>(), 0, 1));
        m_rack_cali_detail_bits = info2->get<int>();
    } else {
        DevJsonValParser::ParseVal(rack_info, "info", m_cali_status);
    }
}

// H3C_DATA_LAYER
int DevNozzleRack::GetTotalRackNozzleCount() const
{
    if (!IsDirectConnectedRack())
        return m_rack_type == RackType_AB ? 6 : 0;
    const MachineObject* owner = m_nozzle_system ? m_nozzle_system->GetOwner() : nullptr;
    // The H3C rack has nine positions even when only some external spools have reported.
    if (!owner || owner->printer_type == "N10" || owner->vt_slot.empty())
        return 9;
    return static_cast<int>(owner->vt_slot.size());
}

};
