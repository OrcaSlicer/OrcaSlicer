#include "DevExtruderSystem.h"

#include "DevNozzleRack.h"
#include "DevNozzleSystem.h"
#include "DevUtil.h"
#include "DevFilaSystem.h"

#include <cstdlib>
#include <set>
#include <nlohmann/json.hpp>
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/I18N.hpp"

#include "libslic3r/libslic3r.h"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "libslic3r/PrintConfig.hpp"
#include <boost/log/trivial.hpp>
#include <wx/string.h>
#include <string>
#include "libslic3r/CommonDefs.hpp"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include <cassert>
#include <cstdint>
#include <memory>
#include <map>
#include <vector>
#include "libslic3r/MultiNozzleUtils.hpp"
#include <utility>
#include <exception>
#include <unordered_map>
#include <optional>
#include <cmath>

using json = nlohmann::json;

namespace Slic3r
{

// ---- DevNozzle: flow/volume conversions (Standard / High Flow / TPU High Flow / E3D High Flow) ------
// Device-reported U_FLOW nozzles map to nvtTPUHighFlow so a synced TPU-HF rack activates the H2C
// change_filament_gcode TPU-kit branch. nvtHybrid is a slicer-only sentinel with no device
// representation, so ToNozzleFlowType(nvtHybrid) falls through to NONE_FLOWTYPE.

NozzleFlowType DevNozzle::ToNozzleFlowType(const NozzleVolumeType& type)
{
    switch (type) {
        case NozzleVolumeType::nvtStandard:    return NozzleFlowType::S_FLOW;
        case NozzleVolumeType::nvtHighFlow:    return NozzleFlowType::H_FLOW;
        case NozzleVolumeType::nvtTPUHighFlow: return NozzleFlowType::U_FLOW;
        case NozzleVolumeType::nvtTPU285:      return NozzleFlowType::T_FLOW;
        case NozzleVolumeType::nvtE3DHighFlow: return NozzleFlowType::E_FLOW;
        default: return NozzleFlowType::NONE_FLOWTYPE;
    }
}

NozzleVolumeType DevNozzle::ToNozzleVolumeType(const NozzleFlowType& type)
{
    switch (type) {
        case NozzleFlowType::S_FLOW: return NozzleVolumeType::nvtStandard;
        case NozzleFlowType::H_FLOW: return NozzleVolumeType::nvtHighFlow;
        case NozzleFlowType::U_FLOW: return NozzleVolumeType::nvtTPUHighFlow;
        case NozzleFlowType::T_FLOW: return NozzleVolumeType::nvtTPU285;
        case NozzleFlowType::E_FLOW: return NozzleVolumeType::nvtE3DHighFlow;
        default: {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << "nozzle flow type None convert to nozzle volume type Standard";
            return NozzleVolumeType::nvtStandard;
        }
    }
}

wxString DevNozzle::GetNozzleFlowTypeStr(NozzleFlowType type)
{
    switch (type) {
    case NozzleFlowType::H_FLOW: return _L("High Flow");
    case NozzleFlowType::S_FLOW: return _L("Standard");
    case NozzleFlowType::U_FLOW: return _L("TPU High Flow");
    case NozzleFlowType::T_FLOW: return _L("TPU285");
    case NozzleFlowType::E_FLOW: return _L("E3D High Flow");
    default: break;
    }

    return _L("Unknown");
}

// Untranslated flow-type literal used for filaments_blacklist.json nozzle_flows matching.
// Keep the raw English strings; the translated GetNozzleFlowTypeStr must not be used for JSON matching.
std::string DevNozzle::GetNozzleFlowTypeString(NozzleFlowType type)
{
    switch (type) {
        case NozzleFlowType::H_FLOW: return "High Flow";
        case NozzleFlowType::S_FLOW: return "Standard";
        case NozzleFlowType::U_FLOW: return "TPU High Flow";
        case NozzleFlowType::T_FLOW: return "TPU285";
        case NozzleFlowType::E_FLOW: return "E3D High Flow";
        default: return "Unknown";
    }
}

// Untranslated flow-type literal serialized into the get_auto_nozzle_mapping payload.
// Differs from GetNozzleFlowTypeString only in the fallback: "" (empty) rather than "Unknown".
std::string DevNozzle::ToNozzleFlowString(const NozzleFlowType& type)
{
    switch (type) {
        case NozzleFlowType::S_FLOW: return "Standard";
        case NozzleFlowType::H_FLOW: return "High Flow";
        case NozzleFlowType::U_FLOW: return "TPU High Flow";
        case NozzleFlowType::T_FLOW: return "TPU285";
        case NozzleFlowType::E_FLOW: return "E3D High Flow";
        default: return std::string();
    }
}

std::string DevNozzle::ToV0FilamentNozzleVolumeString(const NozzleVolumeType& type)
{
    switch (type) {
        case NozzleVolumeType::nvtHighFlow: return "High Flow";
        case NozzleVolumeType::nvtTPU285: return ToNozzleFlowString(NozzleFlowType::T_FLOW);
        default: return "Standard";
    }
}

wxString DevNozzle::GetNozzleTypeStr(NozzleType type)
{
    switch (type) {
    case Slic3r::ntHardenedSteel:   return _L("Hardened Steel");
    case Slic3r::ntStainlessSteel:  return _L("Stainless Steel");
    case Slic3r::ntTungstenCarbide: return _L("Tungsten Carbide");
    default: break;
    }

    return _L("Unknown");
}

// ---- DevNozzle: status ------------------------------------------------------------------------------

bool DevNozzle::IsInfoReliable() const
{
    if (IsEmpty()) { return false; }
    return DevUtil::get_flag_bits(m_stat, 0, 1) == 0;
}

bool DevNozzle::IsNormal() const
{
    if (IsEmpty()) { return false; }
    return DevUtil::get_flag_bits(m_stat, 1, 2) == 0;
}

bool DevNozzle::IsAbnormal() const
{
    return DevUtil::get_flag_bits(m_stat, 1, 2) == (1 << 0);
}

bool DevNozzle::IsUnknown() const
{
    return DevUtil::get_flag_bits(m_stat, 1, 2) == (1 << 1);
}

int DevNozzle::GetNozzlePosId() const
{
    return IsOnRack() ? (m_nozzle_id + 0x10) : m_nozzle_id;
}

NozzleDiameterType DevNozzle::GetNozzleDiameterType() const
{
    if (is_approx(m_diameter, 0.2f))
        return NozzleDiameterType::NOZZLE_DIAMETER_0_2;
    else if (is_approx(m_diameter, 0.4f))
        return NozzleDiameterType::NOZZLE_DIAMETER_0_4;
    else if (is_approx(m_diameter, 0.6f))
        return NozzleDiameterType::NOZZLE_DIAMETER_0_6;
    else if (is_approx(m_diameter, 0.8f))
        return NozzleDiameterType::NOZZLE_DIAMETER_0_8;
    else
        return NozzleDiameterType::NONE_DIAMETER_TYPE;
}

DevFirmwareVersionInfo DevNozzle::GetFirmwareInfo() const
{
    const auto& nozzle_rack = m_nozzle_rack.lock();
    if (nozzle_rack) {
        if (IsOnRack()) {
            return nozzle_rack->GetNozzleFirmwareInfo(m_nozzle_id);
        } else if (m_nozzle_id == 0) {
            return nozzle_rack->GetNozzleSystem()->GetExtruderNozzleFirmware();
        }
    }

    return DevFirmwareVersionInfo();
}

std::string DevNozzle::GetSerialNumber() const
{
    return m_sn.empty() ? GetFirmwareInfo().sn : m_sn;
}

// ---- DevNozzle: location ----------------------------------------------------------------------------

int DevNozzle::GetLogicExtruderId() const
{
    int total_ext_count = GetTotalExtruderCount();
    if (total_ext_count == 1) {
        return LOGIC_UNIQUE_EXTRUDER_ID;
    } else if (total_ext_count == 2) {
        if (AtLeftExtruder()) {
            return LOGIC_L_EXTRUDER_ID;
        } else if (AtRightExtruder()) {
            return LOGIC_R_EXTRUDER_ID;
        }
    }

    assert(0);
    return LOGIC_UNIQUE_EXTRUDER_ID;
}

int DevNozzle::GetExtruderId() const
{
    int total_ext_count = GetTotalExtruderCount();
    if (total_ext_count == 1) {
        return MAIN_EXTRUDER_ID;
    } else if (total_ext_count == 2) {
        if (AtRightExtruder()) {
            return MAIN_EXTRUDER_ID;
        } else if (AtLeftExtruder()) {
            return DEPUTY_EXTRUDER_ID;
        }
    }

    return MAIN_EXTRUDER_ID;
}

bool DevNozzle::AtLeftExtruder() const
{
    assert(GetTotalExtruderCount() == 2);
    if (IsOnRack()) { return false; }
    return m_nozzle_id == DEPUTY_EXTRUDER_ID;
}

bool DevNozzle::AtRightExtruder() const
{
    assert(GetTotalExtruderCount() == 2);
    if (IsOnRack()) { return true; }
    return m_nozzle_id == MAIN_EXTRUDER_ID;
}

int DevNozzle::GetTotalExtruderCount() const
{
    auto rack = m_nozzle_rack.lock();
    if (rack) {
        MachineObject* obj = rack->GetNozzleSystem()->GetOwner();
        return obj->GetExtderSystem()->GetTotalExtderCount();
    }
    return 1;
}

// ---- DevNozzleSystem --------------------------------------------------------------------------------

DevNozzleSystem::DevNozzleSystem(MachineObject* owner)
    : m_owner(owner), m_nozzle_rack(std::make_shared<DevNozzleRack>(this))
{
}

DevNozzle DevNozzleSystem::GetExtNozzle(int id) const
{
    if (m_ext_nozzles.find(id) != m_ext_nozzles.end())
    {
        return m_ext_nozzles.at(id);
    }

    return DevNozzle();
}

DevNozzle DevNozzleSystem::GetRackNozzle(int idx) const
{
    return m_nozzle_rack->GetNozzle(idx);
}

const std::map<int, DevNozzle>& DevNozzleSystem::GetRackNozzles() const
{
    return m_nozzle_rack->GetRackNozzles();
}

void DevNozzleSystem::SetSupportNozzleRack(bool supported)
{
    m_nozzle_rack->SetSupported(supported);
}

const std::vector<DevNozzle> DevNozzleSystem::CollectNozzles(int ext_loc, NozzleFlowType flow_type, float diameter) const
{
    auto s_match = [&](const DevNozzle& nozzle) -> bool {
        if (nozzle.IsEmpty() || nozzle.IsAbnormal()) {
            return false;
        }

        if (diameter >= 0.0f && nozzle.m_diameter != diameter) {
            return false;
        }

        if (m_owner->is_nozzle_flow_type_supported() && flow_type != nozzle.GetNozzleFlowType()) {
            return false;
        }

        return true;
    };

    std::vector<DevNozzle> result;

    auto ext_nozzle = GetExtNozzle(ext_loc);
    if (s_match(ext_nozzle)) {
        result.push_back(ext_nozzle);
    }

    if (ext_loc == MAIN_EXTRUDER_ID) {
        auto rack_nozzles = m_nozzle_rack->GetRackNozzles();
        for (auto rack_nozzle : rack_nozzles) {
            if (s_match(rack_nozzle.second)) {
                result.push_back(rack_nozzle.second);
            }
        }
    }

    return result;
}

bool DevNozzleSystem::IsMatchingHotendAt(int addr_id, NozzleFlowType flow_type, float diameter) const
{
    for (const DevNozzle& nozzle : CollectNozzles(MAIN_EXTRUDER_ID, flow_type, diameter)) {
        if (nozzle.GetAddrId() == addr_id)
            return true;
    }
    return false;
}

std::vector<MultiNozzleUtils::NozzleGroupInfo> DevNozzleSystem::GetNozzleGroups() const
{
    std::vector<MultiNozzleUtils::NozzleGroupInfo> nozzle_groups;

    auto nozzle_in_extruder = this->GetExtNozzles();
    for (auto& elem : nozzle_in_extruder) {
        auto& nozzle = elem.second;
        MultiNozzleUtils::NozzleGroupInfo info;
        info.extruder_id = nozzle.GetLogicExtruderId();
        info.diameter = format_diameter_to_str(nozzle.m_diameter);
        info.volume_type = DevNozzle::ToNozzleVolumeType(nozzle.m_nozzle_flow);
        info.nozzle_count = 1;
        nozzle_groups.emplace_back(std::move(info));
    }

    auto nozzle_rack = this->GetNozzleRack();
    if (!nozzle_rack)
        return nozzle_groups;

    auto nozzle_in_rack = nozzle_rack->GetRackNozzles(); // nozzles in rack
    for (auto& elem : nozzle_in_rack) {
        auto& nozzle = elem.second;
        if (nozzle.IsUnknown() || nozzle.IsAbnormal())
            continue;
        int extruder_id = nozzle.GetLogicExtruderId();
        std::string diameter = format_diameter_to_str(nozzle.m_diameter);
        NozzleVolumeType volume_type = DevNozzle::ToNozzleVolumeType(nozzle.m_nozzle_flow);

        bool found = false;
        for (auto& group : nozzle_groups) {
            if (group.extruder_id == extruder_id &&
                group.volume_type == volume_type &&
                group.diameter == diameter) {
                found = true;
                group.nozzle_count += 1;
                break;
            }
        }
        if (!found)
            nozzle_groups.emplace_back(diameter, volume_type, extruder_id, 1);
    }
    return nozzle_groups;
}

bool DevNozzleSystem::IsRackMaximumInstalled() const
{
    auto ext_nozzle = GetExtNozzle(MAIN_EXTRUDER_ID);
    if (ext_nozzle.IsEmpty()) {
        return false;
    }

    // Only a shared rack (H2C) can run out of free docks. A direct-connected rack (H3C) has a dock per hotend, so
    // the mounted hotend's own dock is always free, as in Bambu Studio.
    if (m_nozzle_rack->IsDirectConnectedRack()) {
        return false;
    }

    const auto& rack_nozzles = m_nozzle_rack->GetRackNozzles();
    if (rack_nozzles.size() < 6) {
        return false;
    }

    for (auto item : rack_nozzles) {
        if (item.second.IsEmpty()) {
            return false;
        }
    }

    return true;
}

bool DevNozzleSystem::HasUnreliableNozzles() const
{
    for (auto nozzle : m_ext_nozzles) {
        if (!nozzle.second.IsInfoReliable()) {
            return true;
        }
    }

    if (m_nozzle_rack->HasUnreliableNozzles()) {
        return true;
    }

    return false;
}

bool DevNozzleSystem::HasUnknownNozzles() const
{
    for (auto nozzle : m_ext_nozzles) {
        if (nozzle.second.IsUnknown()) {
            return true;
        }
    }

    if (m_nozzle_rack->HasUnknownNozzles()) {
        return true;
    }

    return false;
}

void DevNozzleSystem::AddFirmwareInfoWTM(const DevFirmwareVersionInfo& info)
{
    static const std::string s_wtm_prefix = "wtm/";
    auto pos = info.name.find(s_wtm_prefix);
    if (pos == std::string::npos) {
        m_ext_nozzle_firmware_info = info;
    } else {
        try {
            auto str = info.name.substr(s_wtm_prefix.size()); // remove "wtm/" prefix
            int rack_nozzle_id = std::stoi(str) - 0x10; // rack nozzle IDs start from 0x10
            m_nozzle_rack->AddNozzleFirmwareInfo(rack_nozzle_id, info);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": Invalid nozzle ID in firmware name:  "
                                     << info.name << ", error: " << e.what();
        }
    }
}

void DevNozzleSystem::ClearFirmwareInfoWTM()
{
    m_ext_nozzle_firmware_info = DevFirmwareVersionInfo();
    m_nozzle_rack->ClearNozzleFirmwareInfo();
}

void DevNozzleSystem::ClearNozzles()
{
    m_ext_nozzles.clear();
    m_nozzle_rack->ClearRackNozzles();
}

// ---- parsing ----------------------------------------------------------------------------------------

static std::unordered_map<std::string, NozzleFlowType> _str2_nozzle_flow_type = {
    {"S", NozzleFlowType::S_FLOW},
    {"H", NozzleFlowType::H_FLOW},
    {"A", NozzleFlowType::S_FLOW},
    {"X", NozzleFlowType::S_FLOW},
    {"E", NozzleFlowType::H_FLOW}, // E3D high-flow
    {"U", NozzleFlowType::U_FLOW}, // TPU 1.75 high-flow -> nvtTPUHighFlow
    {"T", NozzleFlowType::T_FLOW}, // TPU 2.85 -> nvtTPU285
    {"B", NozzleFlowType::E_FLOW}, // E3D High Flow -> nvtE3DHighFlow
};

static std::unordered_map<std::string, NozzleType> _str2_nozzle_type = {
    {"00", NozzleType::ntStainlessSteel},
    {"01", NozzleType::ntHardenedSteel},
    {"05", NozzleType::ntTungstenCarbide}
};

// Orca: tool classification as Bambu Studio does it (s_parse_nozzle_type there): "H..." is a hotend,
// "C..." a cutting tool whose second letter 'E' marks a pen, anything else an unknown tool.
static DevNozzle::ToolKind s_parse_tool_kind(const std::string& nozzle_type_str)
{
    if (NozzleTypeStrToEumn.count(nozzle_type_str) != 0 || nozzle_type_str == "N/A")
        return DevNozzle::ToolKind::Hotend;
    if (nozzle_type_str.length() < 4)
        return DevNozzle::ToolKind::Unknown;

    switch (nozzle_type_str[0]) {
    case 'H': return DevNozzle::ToolKind::Hotend;
    case 'C': return nozzle_type_str[1] == 'E' ? DevNozzle::ToolKind::Pen : DevNozzle::ToolKind::Cutter;
    default: return DevNozzle::ToolKind::Unknown;
    }
}

static void s_parse_nozzle_type(const std::string& nozzle_type_str, DevNozzle& nozzle)
{
    if (NozzleTypeStrToEumn.count(nozzle_type_str) != 0)
    {
        nozzle.m_nozzle_type = NozzleTypeStrToEumn[nozzle_type_str];
    }
    else if (nozzle_type_str.length() >= 4)
    {
        const std::string& flow_type_str = nozzle_type_str.substr(1, 1);
        if (_str2_nozzle_flow_type.count(flow_type_str) != 0)
        {
            nozzle.m_nozzle_flow = _str2_nozzle_flow_type[flow_type_str];
        }
        const std::string& type_str = nozzle_type_str.substr(2, 2);
        if (_str2_nozzle_type.count(type_str) != 0)
        {
            nozzle.m_nozzle_type = _str2_nozzle_type[type_str];
        }
    }
    else if (nozzle_type_str == "N/A")
    {
        nozzle.m_nozzle_type = NozzleType::ntUndefine;
        nozzle.m_nozzle_flow = NozzleFlowType::NONE_FLOWTYPE;
    }
}


void DevNozzleSystemParser::ParseV1_0(const nlohmann::json& nozzletype_json,
                                      const nlohmann::json& diameter_json,
                                      DevNozzleSystem* system,
                                      std::optional<int> flag_e3d)
{
    //Since both the old and new protocols push data.
   // assert(system->m_ext_nozzles.size() < 2);
    DevNozzle nozzle;
    nozzle.SetRack(system->GetNozzleRack());
    nozzle.m_nozzle_id = 0;
    nozzle.m_nozzle_flow = NozzleFlowType::S_FLOW; // default flow type

    {
        float nozzle_diameter = 0.0f;
        if (diameter_json.is_number_float())
        {
            nozzle_diameter = diameter_json.get<float>();
        }
        else if (diameter_json.is_string())
        {
            nozzle_diameter = DevUtil::string_to_float(diameter_json.get<std::string>());
        }

        if (nozzle_diameter == 0.0f)
        {
            nozzle.m_diameter = 0.0f;
        }
        else
        {
            nozzle.m_diameter = round(nozzle_diameter * 10) / 10;
        }
    }

    {
        if (nozzletype_json.is_string())
        {
            s_parse_nozzle_type(nozzletype_json.get<std::string>(), nozzle);
        }
    }

    {
        if (flag_e3d.has_value()) {
            // 0: BBL S_FLOW; 1:E3D H_FLOW (only P)
            if (flag_e3d.value() == 1) {
                // note: E3D = E3D nozzle type + High Flow
                nozzle.m_nozzle_flow = NozzleFlowType::H_FLOW;
                nozzle.m_nozzle_type = NozzleType::ntE3D;
            } else {
                nozzle.m_nozzle_flow = NozzleFlowType::S_FLOW;
            }
        }
    }

    system->m_ext_nozzles[nozzle.m_nozzle_id] = nozzle;
}


void DevNozzleSystemParser::ParseV2_0(const json& device_json, DevNozzleSystem* system)
{
    // holder first, so the rack type is known before nozzle stat bits are decoded (as Studio does)
    if (device_json.contains("holder"))
    {
        system->m_nozzle_rack->ParseRackInfo(device_json["holder"]);
    }

    if (device_json.contains("nozzle"))
    {
        const json& nozzle_json = device_json["nozzle"];
        std::optional<int> hc_bits_opt;
        if (nozzle_json.contains("hc") && nozzle_json["hc"].is_number_integer()) {
            hc_bits_opt = nozzle_json["hc"].get<int>();
        }
        const bool direct_rack = system->m_nozzle_rack->IsDirectConnectedRack();
        if (nozzle_json.contains("exist"))
        {
            system->m_extder_exist = DevUtil::get_flag_bits(nozzle_json["exist"].get<int>(), 0, 16);
        }

        if (nozzle_json.contains("state"))
        {
            system->m_state_0_4 = DevUtil::get_flag_bits(nozzle_json["state"].get<int>(), 0, 4);
            int new_reading_idx = DevUtil::get_flag_bits(nozzle_json["state"].get<int>(), 8, 4);
            int new_reading_count = DevUtil::get_flag_bits(nozzle_json["state"].get<int>(), 4, 4);
            if (system->m_reading_count != new_reading_count || system->m_reading_idx != new_reading_idx)
            {
                system->m_reading_idx = new_reading_idx;
                system->m_reading_count = new_reading_count;
                if (system->m_reading_count == 0)
                {
                    system->m_nozzle_rack->SendReadingFinished();
                }
            }
        }

        // replace-nozzle state: a rack nozzle standing in for the toolhead position.
        // Absent for every non-rack printer's "nozzle" block => both stay std::nullopt (inert).
        if (nozzle_json.contains("src_id"))
        {
            system->m_replace_nozzle_src = std::make_optional(nozzle_json["src_id"].get<int>());
        }

        if (nozzle_json.contains("tar_id"))
        {
            system->m_replace_nozzle_tar = std::make_optional(nozzle_json["tar_id"].get<int>());
        }

        // The "exist" mask has one bit per hotend id. A hotend pulled from its dock is still listed in
        // "info", so only its bit says it is gone (from Bambu Studio's ParseV2_0). The mask can be wider
        // than an int, so read it as 64 bits.
        std::optional<uint64_t> exist_bits;
        if (nozzle_json.contains("exist") && nozzle_json["exist"].is_number_integer())
            exist_bits = nozzle_json["exist"].get<uint64_t>();

        system->ClearNozzles();
        for (auto it = nozzle_json["info"].begin(); it != nozzle_json["info"].end(); it++)
        {
            DevNozzle nozzle_obj;
            nozzle_obj.SetRack(system->GetNozzleRack());

            const auto& njon = it.value();
            nozzle_obj.m_nozzle_id = DevUtil::get_hex_bits(njon["id"].get<int>(), 0);
            if (exist_bits.has_value())
                nozzle_obj.m_is_exist = MultiNozzleUtils::reported_hotend_present(*exist_bits, njon["id"].get<int>());
            nozzle_obj.m_diameter = njon["diameter"].get<float>();
            s_parse_nozzle_type(njon["type"].get<std::string>(), nozzle_obj);
            nozzle_obj.m_tool_kind = s_parse_tool_kind(njon["type"].get<std::string>());
            if (njon.contains("stat"))/*maybe not contains*/
            {
                nozzle_obj.SetStatus(njon["stat"].get<int>());
            }

            DevJsonValParser::ParseVal(njon, "fila_id", nozzle_obj.m_fila_id);
            DevJsonValParser::ParseVal(njon, "wear", nozzle_obj.m_wear);
            if (njon.contains("p_t"))/*maybe not contains*/
            {
                nozzle_obj.m_nozzle_print_time = njon["p_t"].get<int>();
            }
            if (njon.contains("color_m"))/*maybe not contains*/
            {
                nozzle_obj.m_filament_clr = njon["color_m"].get<std::string>();
            }
            if (njon.contains("addr_id") && njon["addr_id"].is_number_integer())
                nozzle_obj.m_addr_id = njon["addr_id"].get<int>();
            if (njon.contains("snow") && njon["snow"].is_number_integer()) {
                const int snow = njon["snow"].get<int>();
                if (DevUtil::get_flag_bits(snow, 0, 8) != 0xff)
                    nozzle_obj.m_slot_now = DevAmsSlotId{ DevUtil::get_flag_bits(snow, 8, 8), DevUtil::get_flag_bits(snow, 0, 8) };
            }
            if (njon.contains("bind_ams") && njon["bind_ams"].is_array())
                for (const auto &ams_id : njon["bind_ams"])
                    if (ams_id.is_number_integer())
                        nozzle_obj.m_bind_ams.push_back(ams_id.get<int>());

            // fields ported from Bambu Studio DevNozzleSystemParser::ParseV2_0
            if (njon.contains("addr_id") && njon["addr_id"].is_number_integer()) {
                nozzle_obj.m_addr_id = njon["addr_id"].get<int>();
                if (hc_bits_opt.has_value() && *nozzle_obj.m_addr_id >= 0 && *nozzle_obj.m_addr_id < 32) {
                    nozzle_obj.m_hc_state = DevUtil::get_flag_bits(hc_bits_opt.value(), nozzle_obj.m_addr_id.value()) != 0;
                }
            }
            if (njon.contains("stat") && njon["stat"].is_number_integer() && direct_rack) {
                const int stat = njon["stat"].get<int>();
                switch (DevUtil::get_flag_bits(stat, 3, 2)) {
                case 1: nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Heating; break;
                case 2: nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Keeping; break;
                case 3: nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Cooling; break;
                default: nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Idle; break;
                }
                nozzle_obj.m_has_filament_in_nozzle = DevUtil::get_flag_bits(stat, 5, 1) == 1 || DevUtil::get_flag_bits(stat, 6, 3) != 0;
            } else if (!direct_rack) {
                nozzle_obj.m_has_filament_in_nozzle = !nozzle_obj.m_fila_id.empty() || !nozzle_obj.m_filament_clr.empty();
            }
            if (njon.contains("temp") && njon["temp"].is_number_integer()) {
                const int temp = njon["temp"].get<int>();
                nozzle_obj.m_current_temp = DevUtil::get_flag_bits(temp, 0, 16);
                nozzle_obj.m_target_temp  = DevUtil::get_flag_bits(temp, 16, 16);
            }
            if (njon.contains("sn") && njon["sn"].is_string()) {
                nozzle_obj.m_sn = njon["sn"].get<std::string>();
            }
            if (njon.contains("c_t") && njon["c_t"].is_number_integer()) {
                nozzle_obj.m_nozzle_switch_count = njon["c_t"].get<int>();
            }
            if (njon.contains("snow") && njon["snow"].is_number_integer()) {
                const int snow = njon["snow"].get<int>();
                if (DevUtil::get_flag_bits(snow, 0, 8) != 0xff) {
                    nozzle_obj.m_slot_now = DevAmsSlotId{ DevUtil::get_flag_bits(snow, 8, 8), DevUtil::get_flag_bits(snow, 0, 8) };
                } else {
                    nozzle_obj.m_slot_now.reset();
                }
            }
            if (njon.contains("bind_ams") && njon["bind_ams"].is_array()) {
                nozzle_obj.m_bind_ams.clear();
                for (const auto& b : njon["bind_ams"]) {
                    if (b.is_number_integer()) nozzle_obj.m_bind_ams.push_back(b.get<int>());
                }
            }

            if (DevUtil::get_hex_bits(njon["id"].get<int>(), 1) == 1)
            {
                system->m_nozzle_rack->AddRackNozzle(nozzle_obj);
            }
            else
            {
                system->m_ext_nozzles[nozzle_obj.m_nozzle_id] = nozzle_obj;
            }
        }
    }

}

std::optional<DevNozzle> DevNozzleSystem::GetNozzleByAddrId(int addr_id) const
{
    for (const auto& [id, nozzle] : m_ext_nozzles) {
        if (nozzle.GetAddrId().has_value() && nozzle.GetAddrId().value() == addr_id) { return nozzle; }
    }
    for (const auto& [id, nozzle] : m_nozzle_rack->GetRackNozzles()) {
        if (nozzle.GetAddrId().has_value() && nozzle.GetAddrId().value() == addr_id) { return nozzle; }
    }
    return std::nullopt;
}

DevNozzle DevNozzleSystem::GetNozzleByIdCode(int id_code) const
{
    if (id_code >= RACK_NOZZLE_POS_BASE && m_nozzle_rack->IsDirectConnectedRack()) {
        // a hotend the toolhead picked up keeps its address but leaves the rack map
        return GetNozzleByAddrId(id_code - RACK_NOZZLE_POS_BASE).value_or(DevNozzle());
    }
    return GetNozzleByPosId(id_code);
}

std::optional<int> DevNozzleSystem::GetMountedNozzleAddrId(int ext_id) const
{
    auto it = m_ext_nozzles.find(ext_id);
    if (it != m_ext_nozzles.end()) { return it->second.GetAddrId(); }
    return std::nullopt;
}

// Ported from Bambu Studio DevNozzleSystemParser::sTraverseBindAmsSlot (DevNozzleSystem.cpp 1027-1078).
// Evaluated on demand (not at parse time) so it always sees the current AMS / external-spool data.
std::optional<DevAmsSlotId> DevNozzleSystem::GetBindAmsSlot(const DevNozzle& nozzle) const
{
    if (!m_owner || !m_nozzle_rack || !m_nozzle_rack->IsDirectConnectedRack()) { return std::nullopt; }
    auto fila_sys = m_owner->GetFilaSystem();
    if (!fila_sys) { return std::nullopt; }

    // 1. the slot currently feeding this nozzle
    if (nozzle.GetSlotNowId().has_value()) {
        const DevAmsSlotId sn = nozzle.GetSlotNowId().value();
        const bool in_ams = fila_sys->GetAmsTray(std::to_string(sn.first), std::to_string(sn.second)) != nullptr;
        const bool in_vt  = m_owner->get_vt_slot(std::to_string(sn.first)) != nullptr;
        if (in_ams || in_vt) {
            if (!nozzle.IsInBindAms(sn.first) || nozzle.HasFilamentAtNozzleInlet()) { return sn; }
        }
    }

    if (!nozzle.GetAddrId().has_value()) { return std::nullopt; }
    const int addr = nozzle.GetAddrId().value();

    // 2. the slot with the same index on the AMS the printer reports as connected to the rack
    for (const auto& [ams_id, ams] : fila_sys->GetAmsList()) {
        if (ams && ams->IsRackConnected()) {
            if (fila_sys->GetAmsTray(ams_id, std::to_string(addr))) { return DevAmsSlotId{ atoi(ams_id.c_str()), addr }; }
        }
    }

    // 3. the matching external spool (255 - addr)
    const int vt_id = 255 - addr;
    if (m_owner->get_vt_slot(std::to_string(vt_id)) != nullptr) { return DevAmsSlotId{ vt_id, 0 }; }
    return std::nullopt;
}

std::vector<DevNozzleSystem::RackHotendSlot> DevNozzleSystem::GetRackHotendSlots() const
{
    std::vector<RackHotendSlot> slots;
    if (!m_owner || !m_nozzle_rack || !m_nozzle_rack->IsDirectConnectedRack()) { return slots; }
    auto fila_sys = m_owner->GetFilaSystem();
    if (!fila_sys) { return slots; }

    const auto has_slot = [this, fila_sys](const DevAmsSlotId& slot) {
        return fila_sys->GetAmsTray(std::to_string(slot.first), std::to_string(slot.second)) != nullptr ||
               (slot.second == 0 && m_owner->get_vt_slot(std::to_string(slot.first)) != nullptr);
    };
    // A unit other than the rack's own AMS feeds one hotend, so each of its trays takes a place of its own there. When
    // two hotends list the same unit, the one at the lower address counts its trays.
    std::set<int> claimed_units;
    const auto add_hotend = [&](const DevNozzle& nozzle) {
        if (nozzle.IsEmpty() || nozzle.IsUnknown() || nozzle.IsAbnormal() || !nozzle.GetAddrId().has_value()) { return; }
        const int addr = nozzle.GetAddrId().value();
        std::set<int> own_units;
        for (const int ams_id : nozzle.GetBindAms()) {
            const DevAms* ams = fila_sys->GetAmsById(std::to_string(ams_id));
            if (ams && !ams->IsRackConnected() && claimed_units.insert(ams_id).second) { own_units.insert(ams_id); }
        }
        std::set<DevAmsSlotId> seen;
        // A slot's place follows its unit, whichever way the slot is found.
        const auto add = [&](const DevAmsSlotId& slot) {
            if (has_slot(slot) && seen.insert(slot).second) { slots.push_back({ addr, slot, own_units.count(slot.first) != 0 }); }
        };

        // The slot feeding it now, else its lane on the rack's own AMS, else its external spool.
        if (const auto bound = GetBindAmsSlot(nozzle)) { add(*bound); }
        // Its lane on the rack's own AMS even while another slot feeds it.
        for (const auto& [ams_id, ams] : fila_sys->GetAmsList()) {
            if (ams && ams->IsRackConnected()) { add({ atoi(ams_id.c_str()), addr }); }
        }
        // Every tray of a unit bound to it.
        for (const int ams_id : nozzle.GetBindAms()) {
            const DevAms* ams = fila_sys->GetAmsById(std::to_string(ams_id));
            if (!ams) { continue; }
            for (const auto& [tray_id, tray] : ams->GetTrays()) {
                if (tray) { add({ ams_id, atoi(tray_id.c_str()) }); }
            }
        }
        // Its external spool.
        add({ 255 - addr, 0 });
    };

    // By address, so the list and which hotend counts a shared unit don't depend on the hotend the toolhead holds. A
    // hotend on the toolhead comes before a rack entry at the same address.
    std::map<int, const DevNozzle*> by_address;
    for (const auto& [id, nozzle] : m_ext_nozzles) {
        if (nozzle.GetAddrId().has_value()) { by_address.emplace(nozzle.GetAddrId().value(), &nozzle); }
    }
    for (const auto& [id, nozzle] : m_nozzle_rack->GetRackNozzles()) {
        if (nozzle.GetAddrId().has_value()) { by_address.emplace(nozzle.GetAddrId().value(), &nozzle); }
    }
    for (const auto& [addr, nozzle] : by_address) { add_hotend(*nozzle); }
    return slots;
}

bool DevNozzleSystem::IsRackOnSoleExtruder() const
{
    return m_nozzle_rack->IsDirectConnectedRack() && m_owner && !m_owner->is_multi_extruders();
}

// The other direction: slot n of the rack's own AMS and external spool 255 - n feed position n; any other AMS
// feeds the hotend that lists it in bind_ams.
std::optional<int> DevNozzleSystem::GetRackPositionByBindSlot(const DevAmsSlotId& slot) const
{
    if (!m_owner || !m_nozzle_rack || !m_nozzle_rack->IsDirectConnectedRack()) { return std::nullopt; }
    auto fila_sys = m_owner->GetFilaSystem();
    if (!fila_sys) { return std::nullopt; }

    auto in_rack = [this](int addr) -> std::optional<int> {
        if (addr >= 0 && addr < m_nozzle_rack->GetTotalRackNozzleCount()) { return addr; }
        return std::nullopt;
    };

    if (m_owner->get_vt_slot(std::to_string(slot.first)) != nullptr) { return in_rack(255 - slot.first); }

    const DevAms* ams = fila_sys->GetAmsById(std::to_string(slot.first));
    if (!ams) { return std::nullopt; }
    if (ams->IsRackConnected()) { return in_rack(slot.second); }

    for (int addr = 0; addr < m_nozzle_rack->GetTotalRackNozzleCount(); ++addr) {
        const std::optional<DevNozzle> nozzle = GetNozzleByAddrId(addr);
        if (nozzle && nozzle->IsInBindAms(slot.first)) { return addr; }
    }
    return std::nullopt;
}

// The hotend may be in the rack or on the toolhead. Empty when the position the slot feeds holds none.
std::optional<int> DevNozzleSystem::GetAddrIdByBindSlot(const DevAmsSlotId& slot) const
{
    const std::optional<int> addr = GetRackPositionByBindSlot(slot);
    return addr && GetNozzleByAddrId(*addr) ? addr : std::nullopt;
}

std::optional<DevNozzle> DevNozzleSystem::GetNozzleByBindSlot(const DevAmsSlotId& slot) const
{
    for (int addr = 0; addr < m_nozzle_rack->GetTotalRackNozzleCount(); ++addr) {
        const std::optional<DevNozzle> nozzle = GetNozzleByAddrId(addr);
        if (nozzle && GetBindAmsSlot(*nozzle) == slot) { return nozzle; }
    }
    const std::optional<int> addr = GetAddrIdByBindSlot(slot);
    return addr ? GetNozzleByAddrId(*addr) : std::nullopt;
}
};
