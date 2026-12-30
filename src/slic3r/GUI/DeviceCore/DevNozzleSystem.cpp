#include "DevExtruderSystem.h"

#include "DevNozzleRack.h"
#include "DevNozzleSystem.h"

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
#include <wx/app.h>
#include <wx/string.h>
#include <string>
#include "libslic3r/CommonDefs.hpp"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include <cassert>
#include <cstdint>
#include <memory>
#include <map>
#include <set>
#include <vector>
#include "libslic3r/MultiNozzleUtils.hpp"
#include <utility>
#include <exception>
#include <unordered_map>
#include <optional>
#include <cmath>
#include <algorithm>
#include <initializer_list>
#include "slic3r/GUI/GUI_App.hpp"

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
    return m_metadata_reliable;
}

bool DevNozzle::IsNormal() const
{
    if (IsEmpty()) { return false; }
    return m_condition == NozzleCondition::Normal;
}

bool DevNozzle::IsAbnormal() const
{
    return m_condition == NozzleCondition::Abnormal;
}

bool DevNozzle::IsUnknown() const
{
    return m_condition == NozzleCondition::Unknown;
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
    // The rack feeds tool 0.
    const int  tool = IsOnRack() ? MAIN_EXTRUDER_ID : m_nozzle_id;
    const auto rack = m_nozzle_rack.lock();
    // Only a two-tool preset orders its extruders apart from the tools.
    if (!rack || GetTotalExtruderCount() != 2)
        return tool;
    return rack->GetNozzleSystem()->GetOwner()->get_preset_extruder_index(tool);
}

int DevNozzle::GetExtruderId() const
{
    return m_nozzle_id;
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

void DevNozzleSystem::SetNozzleRackDirect(bool direct)
{
    m_nozzle_rack->SetDirectConnected(direct);
}

void DevNozzleSystem::ParseOpcpRackTopology(const nlohmann::json& topology)
{
    if (m_nozzle_rack)
        m_nozzle_rack->ParseOpcpTopology(topology);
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

        if (m_owner->is_nozzle_flow_type_supported() && !nozzle.IsFlowWildcard() &&
            flow_type != nozzle.GetNozzleFlowType()) {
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
        if (nozzle.GetAddrId() == addr_id || nozzle.GetHomePositionId() == addr_id || nozzle.GetRackPositionId() == addr_id ||
            (!nozzle.GetRackId().has_value() && nozzle.m_nozzle_id == addr_id))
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

static bool s_is_material_only_nozzle_type(const std::string& nozzle_type_str)
{
    return nozzle_type_str == "stainless_steel" || nozzle_type_str == "hardened_steel" ||
           nozzle_type_str == "tungsten_carbide" || nozzle_type_str == "brass" || nozzle_type_str == "E3D";
}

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


// Decodes one canonical device.nozzle entry. Mounted entries pass the synthetic tool id; spare
// entries keep their canonical OPCP id. Only canonical named fields are read here.
DevNozzle DevNozzleSystemParser::decode_entry(const json& njon, DevNozzleSystem* system,
                                              std::optional<int> id_override)
{
    DevNozzle nozzle_obj;
    nozzle_obj.SetRack(system->GetNozzleRack());
    const int raw_id = njon["id"].get<int>();
    nozzle_obj.m_nozzle_id = id_override.has_value() ? *id_override : raw_id;
    nozzle_obj.m_diameter  = njon["diameter"].get<float>();
    // Canonical entries start with unknown flow; only a type code or flow_class names one.
    nozzle_obj.m_nozzle_flow = NozzleFlowType::NONE_FLOWTYPE;
    const std::string raw_type = njon["type"].get<std::string>();
    s_parse_nozzle_type(raw_type, nozzle_obj);
    nozzle_obj.m_tool_kind = s_parse_tool_kind(raw_type);

    // Explicit canonical fields overlay the type code; null means unknown and does not fall back.
    if (const auto it = njon.find("material"); it != njon.end()) {
        if (!it->is_string()) {
            nozzle_obj.m_nozzle_type = NozzleType::ntUndefine;
        } else {
            const std::string& material = it->get_ref<const std::string&>();
            if (material == "brass")
                nozzle_obj.m_nozzle_type = NozzleType::ntBrass;
            else if (material == "stainless_steel")
                nozzle_obj.m_nozzle_type = NozzleType::ntStainlessSteel;
            else if (material == "hardened_steel")
                nozzle_obj.m_nozzle_type = NozzleType::ntHardenedSteel;
            else if (material == "tungsten_carbide")
                nozzle_obj.m_nozzle_type = NozzleType::ntTungstenCarbide;
            else
                nozzle_obj.m_nozzle_type = NozzleType::ntUndefine;
        }
    }
    if (const auto it = njon.find("flow_class"); it != njon.end()) {
        if (!it->is_string()) {
            nozzle_obj.m_nozzle_flow = NozzleFlowType::NONE_FLOWTYPE;
        } else {
            const std::string& flow_class = it->get_ref<const std::string&>();
            if (flow_class == "standard")
                nozzle_obj.m_nozzle_flow = NozzleFlowType::S_FLOW;
            else if (flow_class == "high_flow")
                nozzle_obj.m_nozzle_flow = NozzleFlowType::H_FLOW;
            else if (flow_class == "tpu_high_flow")
                nozzle_obj.m_nozzle_flow = NozzleFlowType::U_FLOW;
            else if (flow_class == "e3d_high_flow")
                nozzle_obj.m_nozzle_flow = NozzleFlowType::E_FLOW;
            else {
                nozzle_obj.m_nozzle_flow = NozzleFlowType::NONE_FLOWTYPE;
                nozzle_obj.m_flow_unfamiliar = !flow_class.empty();
            }
        }
    }
    if (njon.find("flow_class") == njon.end() && s_is_material_only_nozzle_type(raw_type))
        nozzle_obj.m_flow_not_reported = true;

    if (const auto it = njon.find("p_t"); it != njon.end() && it->is_number_integer())
        nozzle_obj.m_nozzle_print_time = it->get<int>();
    if (const auto it = njon.find("c_t"); it != njon.end() && it->is_number_integer())
        nozzle_obj.m_nozzle_switch_count = it->get<int>();

    if (const auto it = njon.find("home_position"); it != njon.end() && it->is_object()) {
        if (const auto rack_it = it->find("rack_id"); rack_it != it->end() && rack_it->is_string())
            nozzle_obj.m_home_rack_id = rack_it->get<std::string>();
        if (const auto pos_it = it->find("position_id"); pos_it != it->end() && pos_it->is_number_integer())
            nozzle_obj.m_home_position_id = pos_it->get<int>();
    }
    if (const auto it = njon.find("metadata_reliable"); it != njon.end() && it->is_boolean())
        nozzle_obj.m_metadata_reliable = it->get<bool>();
    if (const auto it = njon.find("condition"); it != njon.end() && it->is_string()) {
        const std::string& condition = it->get_ref<const std::string&>();
        nozzle_obj.m_condition = condition == "normal"   ? DevNozzle::NozzleCondition::Normal :
                                 condition == "abnormal" ? DevNozzle::NozzleCondition::Abnormal :
                                                           DevNozzle::NozzleCondition::Unknown;
    }
    if (const auto it = njon.find("thermal_state"); it != njon.end() && it->is_string()) {
        const std::string& state = it->get_ref<const std::string&>();
        if (state == "idle")
            nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Idle;
        else if (state == "heating")
            nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Heating;
        else if (state == "holding")
            nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Keeping;
        else if (state == "cooling")
            nozzle_obj.m_temp_status = DevNozzle::NozzleTempStatus::Cooling;
    }
    if (const auto it = njon.find("wear"); it != njon.end() && it->is_number())
        nozzle_obj.m_wear = it->get<float>();
    if (const auto it = njon.find("fila_id"); it != njon.end() && it->is_string())
        nozzle_obj.m_fila_id = it->get<std::string>();
    if (const auto it = njon.find("color_m"); it != njon.end() && it->is_string())
        nozzle_obj.m_filament_clr = it->get<std::string>();
    if (const auto it = njon.find("wear_percent"); it != njon.end() && it->is_number())
        nozzle_obj.m_wear = it->get<float>();
    if (const auto it = njon.find("sn"); it != njon.end() && it->is_string())
        nozzle_obj.m_sn = it->get<std::string>();
    return nozzle_obj;
}

bool DevNozzleSystemParser::ParseOpcp(const json& nozzle_json, DevNozzleSystem* system)
{
    if (!nozzle_json.is_object())
        return false;
    const auto info_it = nozzle_json.find("info");
    if (info_it == nozzle_json.end() || !info_it->is_array())
        return false;

    // Validate the canonical fields this reader consumes when present.
    auto has_type = [](const json& entry, const char* key, bool (json::*is_type)() const noexcept) {
        const auto it = entry.find(key);
        return it == entry.end() || ((*it).*is_type)();
    };
    const auto is_int_in_range = [](const json& entry, const char* key, long long min_value, long long max_value) {
        const auto it = entry.find(key);
        if (it == entry.end())
            return true;
        if (!it->is_number_integer())
            return false;
        const long long value = it->get<long long>();
        return value >= min_value && value <= max_value;
    };
    const auto is_valid_choice = [](const json& entry, const char* key, std::initializer_list<const char*> choices) {
        const auto it = entry.find(key);
        if (it == entry.end())
            return true;
        if (!it->is_string())
            return false;
        const std::string& value = it->get_ref<const std::string&>();
        return std::any_of(choices.begin(), choices.end(), [&value](const char* choice) { return value == choice; });
    };
    const auto is_valid_optional_string = [](const json& entry, const char* key) {
        const auto it = entry.find(key);
        if (it == entry.end() || it->is_null())
            return true;
        return it->is_string() && !it->get_ref<const std::string&>().empty();
    };

    std::map<int, json> nozzles;
    for (const json& entry : *info_it) {
        if (!entry.is_object())
            return false;
        const auto id_it = entry.find("id");
        if (id_it == entry.end() || !id_it->is_number_integer())
            return false;
        const int id = id_it->get<int>();
        if (id < 0 || id > 63 || !nozzles.emplace(id, entry).second)
            return false;
        const auto diameter_it = entry.find("diameter");
        if (diameter_it == entry.end() || !diameter_it->is_number() || !(diameter_it->get<double>() > 0.0))
            return false;
        const auto type_it = entry.find("type");
        if (type_it == entry.end() || !type_it->is_string())
            return false;
        if (!has_type(entry, "stat", &json::is_number_integer) || !has_type(entry, "color_m", &json::is_string) ||
            !has_type(entry, "fila_id", &json::is_string) || !has_type(entry, "wear", &json::is_number) ||
            !is_int_in_range(entry, "p_t", 0, 2147483647) || !is_int_in_range(entry, "c_t", 0, 2147483647) ||
            !has_type(entry, "metadata_reliable", &json::is_boolean) ||
            !is_valid_choice(entry, "condition", {"normal", "abnormal", "unknown"}) ||
            !is_valid_choice(entry, "thermal_state", {"idle", "heating", "holding", "cooling"}) ||
            !is_valid_optional_string(entry, "material") || !is_valid_optional_string(entry, "flow_class"))
            return false;
        if (const auto wear_it = entry.find("wear_percent"); wear_it != entry.end()) {
            if (!wear_it->is_number() || wear_it->get<double>() < 0.0 || wear_it->get<double>() > 100.0)
                return false;
        }
        if (const auto home_it = entry.find("home_position"); home_it != entry.end()) {
            if (!home_it->is_object())
                return false;
            const auto rack_it = home_it->find("rack_id");
            const auto pos_it  = home_it->find("position_id");
            if (rack_it == home_it->end() || !rack_it->is_string() || rack_it->get_ref<const std::string&>().empty() ||
                pos_it == home_it->end() || !pos_it->is_number_integer() || pos_it->get<long long>() < 0)
                return false;
        }
    }

    // Validate the canonical live rack state when present: ids are unique, each position is
    // occupied or not with a unique id, and an identified nozzle names an entry of this complete
    // info list. Electrical connection is not occupancy.
    if (const auto racks_it = nozzle_json.find("racks"); racks_it != nozzle_json.end()) {
        if (!racks_it->is_array())
            return false;
        std::set<std::string> rack_ids;
        const auto valid_position = [](const std::string& value) {
            return value == "center" || value == "a_top" || value == "b_top" || value == "unknown";
        };
        const auto valid_state = [](const std::string& value) {
            return value == "idle" || value == "centering_nozzle" || value == "centering_tool" ||
                   value == "calibrating" || value == "cutting" || value == "unlocking" ||
                   value == "lifting" || value == "placing" || value == "picking" ||
                   value == "locking" || value == "unknown";
        };
        for (const json& rack : *racks_it) {
            if (!rack.is_object())
                return false;
            const auto id_it = rack.find("id");
            const auto pos_it = rack.find("position");
            const auto state_it = rack.find("state");
            const auto positions_it = rack.find("positions");
            if (id_it == rack.end() || !id_it->is_string() || id_it->get_ref<const std::string&>().empty() ||
                !rack_ids.insert(id_it->get<std::string>()).second ||
                pos_it == rack.end() || !pos_it->is_string() ||
                !valid_position(pos_it->get_ref<const std::string&>()) ||
                state_it == rack.end() || !state_it->is_string() ||
                !valid_state(state_it->get_ref<const std::string&>()) ||
                positions_it == rack.end() || !positions_it->is_array())
                return false;
            if (!has_type(rack, "calibrated", &json::is_boolean))
                return false;
            std::set<int> position_ids;
            for (const json& position : *positions_it) {
                if (!position.is_object())
                    return false;
                const auto pid_it = position.find("id");
                const auto occupied_it = position.find("occupied");
                if (pid_it == position.end() || !pid_it->is_number_integer() || pid_it->get<long long>() < 0 ||
                    !position_ids.insert(pid_it->get<int>()).second ||
                    occupied_it == position.end() || !occupied_it->is_boolean() ||
                    !has_type(position, "connected", &json::is_boolean))
                    return false;
                if (const auto nozzle_it = position.find("nozzle_id"); nozzle_it != position.end()) {
                    if (!occupied_it->get<bool>() || !nozzle_it->is_number_integer())
                        return false;
                    const long long nozzle_id = nozzle_it->get<long long>();
                    if (nozzle_id < 0 || nozzle_id > 63 ||
                        nozzles.find(static_cast<int>(nozzle_id)) == nozzles.end())
                        return false;
                }
            }
        }
    }

    system->m_opcp_nozzles = std::move(nozzles);

    // Canonical named reader state and exchange fields.
    if (const auto state_it = nozzle_json.find("reader_state");
        state_it != nozzle_json.end() && state_it->is_string()) {
        system->m_state_0_4 = state_it->get_ref<const std::string&>() == "refreshing" ? 1 : 0;
    }
    const auto reading_count_it = nozzle_json.find("reading_count");
    const auto reading_index_it = nozzle_json.find("reading_index");
    if ((reading_count_it != nozzle_json.end() && reading_count_it->is_number_integer()) ||
        (reading_index_it != nozzle_json.end() && reading_index_it->is_number_integer())) {
        const int new_count = reading_count_it != nozzle_json.end() && reading_count_it->is_number_integer()
                                  ? reading_count_it->get<int>()
                                  : system->m_reading_count;
        const int new_index = reading_index_it != nozzle_json.end() && reading_index_it->is_number_integer()
                                  ? reading_index_it->get<int>()
                                  : system->m_reading_idx;
        if (new_count >= 0 && new_count <= 15 && new_index >= 0 && new_index <= 15 &&
            (system->m_reading_count != new_count || system->m_reading_idx != new_index)) {
            system->m_reading_count = new_count;
            system->m_reading_idx   = new_index;
            if (system->m_reading_count == 0 && system->m_nozzle_rack)
                system->m_nozzle_rack->SendReadingFinished();
        }
    }
    if (const auto exchange_it = nozzle_json.find("exchange"); exchange_it != nozzle_json.end()) {
        if (exchange_it->is_null()) {
            system->m_replace_nozzle_src.reset();
            system->m_replace_nozzle_tar.reset();
        } else if (exchange_it->is_object()) {
            const auto src_it = exchange_it->find("source_nozzle_id");
            const auto tar_it = exchange_it->find("target_nozzle_id");
            system->m_replace_nozzle_src = src_it != exchange_it->end() && src_it->is_number_integer()
                                               ? std::make_optional(src_it->get<int>())
                                               : std::nullopt;
            system->m_replace_nozzle_tar = tar_it != exchange_it->end() && tar_it->is_number_integer()
                                               ? std::make_optional(tar_it->get<int>())
                                               : std::nullopt;
        }
    }
    if (system->m_nozzle_rack)
        system->m_nozzle_rack->ParseOpcp(nozzle_json);
    return true;
}

void DevNozzleSystemParser::ClearOpcp(DevNozzleSystem* system)
{
    if (!system)
        return;
    system->m_opcp_nozzles.clear();
    system->m_opcp_spares.clear();
    system->ClearNozzles();
    if (system->m_nozzle_rack)
        system->m_nozzle_rack->Reset();
}

void DevNozzleSystemParser::MountOpcp(DevNozzleSystem* system, const std::vector<int>& mounted)
{
    system->ClearNozzles();
    const auto* owner = system->GetOwner();
    const std::optional<json> ext =
        owner ? owner->opcp_extension_state("orca.rack_feeds") : std::nullopt;

    const auto number = [](const json& v, unsigned limit) {
        if (!v.is_number_integer())
            return -1;
        if (v.is_number_unsigned())
            return v.get<std::uint64_t>() <= limit ? v.get<int>() : -1;
        const long long value = v.get<long long>();
        return value >= 0 && value <= static_cast<long long>(limit)
            ? static_cast<int>(value) : -1;
    };

    const auto apply_feed = [&](DevNozzle& n, int nozzle_id) {
        const auto rid = n.IsOnRack() ? n.GetRackId() : n.GetHomeRackId();
        const auto addr = n.GetAddrId();
        if (!rid || !addr || !system->m_nozzle_rack)
            return;

        const auto* rack = system->m_nozzle_rack->FindOpcpRack(*rid);
        if (!rack || !rack->direct)
            return;

        const auto pos = rack->positions.find(*addr);
        if (pos == rack->positions.end())
            return;
        n.m_hc_state = pos->second.connected.value_or(true);

        if (nozzle_id < 0 || !ext || !ext->contains("rack_id") ||
            ext->at("rack_id") != *rid || !ext->contains("feeds") ||
            !ext->at("feeds").is_array())
            return;

        for (const json& f : ext->at("feeds")) {
            if (!f.is_object() ||
                number(f.value("nozzle_id", json()), 63) != nozzle_id)
                continue;

            if (const auto it = f.find("filament_at_inlet");
                it != f.end() && it->is_boolean())
                n.m_has_filament_in_nozzle = it->get<bool>();

            if (const auto it = f.find("bound_units");
                it != f.end() && it->is_array()) {
                for (const auto& v : *it)
                    if (const int unit = number(v, 239); unit >= 0)
                        n.m_bind_ams.push_back(unit);
            }

            if (const auto it = f.find("source");
                it != f.end() && it->is_object()) {
                const int unit = number(it->value("ams_id", json()), 255);
                const int slot = number(it->value("slot_id", json()), 63);
                if (unit >= 0 && unit != 240 && slot >= 0 &&
                    (unit < 240 || slot == 0))
                    n.m_slot_now = DevAmsSlotId{unit, slot};
            }
            break;
        }
    };

    for (int tool = 0; tool < static_cast<int>(mounted.size()); ++tool) {
        const auto it = system->m_opcp_nozzles.find(mounted[tool]);
        if (it == system->m_opcp_nozzles.end())
            continue;
        json entry  = it->second;
        entry["id"] = tool;
        DevNozzle nozzle_obj = decode_entry(entry, system, tool);
        apply_feed(nozzle_obj, mounted[tool]);
        system->m_ext_nozzles[nozzle_obj.m_nozzle_id] = nozzle_obj;
    }

    system->m_opcp_spares.clear();
    for (const auto& [id, entry] : system->m_opcp_nozzles) {
        if (std::find(mounted.begin(), mounted.end(), id) != mounted.end())
            continue;
        DevNozzle spare = decode_entry(entry, system, id);
        spare.SetRack(system->GetNozzleRack());
        system->m_opcp_spares[id] = spare;
    }

    // Connect the live canonical rack positions to the decoded nozzles: an occupied identified
    // position uses that nozzle entry, an occupied unidentified position is an unknown nozzle,
    // and positions are kept per rack id for printers with more than one rack.
    if (system->m_nozzle_rack) {
        std::map<std::string, std::map<int, DevNozzle>> rack_nozzles;
        for (const auto& [rack_id, rack] : system->m_nozzle_rack->GetOpcpRacks()) {
            for (const auto& [position_id, position] : rack.positions) {
                if (!position.occupied)
                    continue;
                if (position.nozzle_id.has_value()) {
                    if (std::find(mounted.begin(), mounted.end(), *position.nozzle_id) != mounted.end())
                        continue;
                    const auto entry_it = system->m_opcp_nozzles.find(*position.nozzle_id);
                    if (entry_it == system->m_opcp_nozzles.end())
                        continue;
                    DevNozzle rack_nozzle = decode_entry(entry_it->second, system, position_id);
                    rack_nozzle.SetOnRack(true);
                    rack_nozzle.SetRack(system->GetNozzleRack());
                    rack_nozzle.m_rack_id          = rack_id;
                    rack_nozzle.m_rack_position_id = position_id;
                    if (rack.direct)
                        rack_nozzle.m_rack_kind = "direct";
                    else if (!rack.kind.empty())
                        rack_nozzle.m_rack_kind = rack.kind;
                    apply_feed(rack_nozzle, *position.nozzle_id);
                    rack_nozzles[rack_id][position_id] = std::move(rack_nozzle);
                } else {
                    DevNozzle rack_nozzle;
                    rack_nozzle.m_nozzle_id = position_id;
                    rack_nozzle.SetOnRack(true);
                    rack_nozzle.SetRack(system->GetNozzleRack());
                    rack_nozzle.m_rack_id          = rack_id;
                    rack_nozzle.m_rack_position_id = position_id;
                    if (rack.direct)
                        rack_nozzle.m_rack_kind = "direct";
                    else if (!rack.kind.empty())
                        rack_nozzle.m_rack_kind = rack.kind;
                    rack_nozzle.m_metadata_reliable = false;
                    rack_nozzle.m_condition = DevNozzle::NozzleCondition::Unknown;
                    apply_feed(rack_nozzle, -1);
                    rack_nozzles[rack_id][position_id] = std::move(rack_nozzle);
                }
            }
        }
        system->m_nozzle_rack->SetOpcpRackNozzles(rack_nozzles);
    }
}

std::vector<float> DevNozzleSystem::GetOpcpNozzleDiameters() const
{
    // Diameters are compared to the hundredth of a millimetre, as the commands send them.
    std::map<long, float> diameters;
    for (const auto& [id, entry] : m_opcp_nozzles) {
        const float diameter = entry["diameter"].get<float>();
        diameters.emplace(std::lround(diameter * 100.0f), diameter);
    }
    std::vector<float> result;
    for (const auto& [key, diameter] : diameters)
        result.push_back(diameter);
    return result;
}

std::optional<DevNozzle> DevNozzleSystem::GetNozzleByAddrId(int addr_id) const
{
    for (const auto& [id, nozzle] : m_ext_nozzles) {
        if (nozzle.GetAddrId().has_value() && nozzle.GetAddrId().value() == addr_id) { return nozzle; }
        if (nozzle.GetHomePositionId().has_value() && nozzle.GetHomePositionId().value() == addr_id) { return nozzle; }
    }
    for (const auto& [id, nozzle] : m_nozzle_rack->GetRackNozzles()) {
        if (nozzle.GetAddrId().has_value() && nozzle.GetAddrId().value() == addr_id) { return nozzle; }
        if (nozzle.GetRackPositionId().has_value() && nozzle.GetRackPositionId().value() == addr_id) { return nozzle; }
        if (!nozzle.GetRackId().has_value() && nozzle.m_nozzle_id == addr_id) { return nozzle; }
    }
    if (m_nozzle_rack) {
        for (const auto& [rack_id, rack] : m_nozzle_rack->GetOpcpRacks()) {
            for (const auto& [position_id, position] : rack.positions) {
                if (!position.occupied || position_id != addr_id)
                    continue;
                const auto nozzle_it = rack.nozzles.find(position_id);
                if (nozzle_it != rack.nozzles.end())
                    return nozzle_it->second;
            }
        }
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
    if (it != m_ext_nozzles.end()) {
        if (it->second.GetAddrId().has_value())
            return it->second.GetAddrId();
        if (it->second.GetHomePositionId().has_value())
            return it->second.GetHomePositionId();
    }
    return std::nullopt;
}

// Ported from Bambu Studio DevNozzleSystemParser::sTraverseBindAmsSlot (DevNozzleSystem.cpp 1027-1078).
// Evaluated on demand (not at parse time) so it always sees the current AMS / external-spool data.
std::optional<DevAmsSlotId> DevNozzleSystem::GetBindAmsSlot(const DevNozzle& nozzle) const
{
    if (!m_owner || !m_nozzle_rack || !m_nozzle_rack->IsDirectConnectedRack()) { return std::nullopt; }
    auto fila_sys = m_owner->GetFilaSystem();
    if (!fila_sys) { return std::nullopt; }

    const auto usable_external = [this](int id) {
        const auto* tray = m_owner->get_vt_slot(std::to_string(id));
        return tray && !tray->is_slot_placeholder && !tray->is_empty;
    };

    // 1. the slot currently feeding this nozzle
    if (nozzle.GetSlotNowId().has_value()) {
        const DevAmsSlotId sn = nozzle.GetSlotNowId().value();
        const bool in_ams = fila_sys->GetAmsTray(std::to_string(sn.first), std::to_string(sn.second)) != nullptr;
        const bool in_vt  = sn.second == 0 && usable_external(sn.first);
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
    if (usable_external(vt_id)) { return DevAmsSlotId{ vt_id, 0 }; }
    return std::nullopt;
}

std::vector<int> DevNozzleSystem::GetRackLaneNozzles(int ams_id, int lane_count) const
{
    if (lane_count <= 0 || !m_nozzle_rack || !m_nozzle_rack->IsDirectConnectedRack())
        return {};
    std::vector<int> nozzles(static_cast<std::size_t>(lane_count), -1);
    const auto bind = [&](const DevNozzle& nozzle) {
        const auto addr = nozzle.GetAddrId();
        if (!addr || *addr < 0 || *addr >= 64)
            return;
        const auto slot = GetBindAmsSlot(nozzle);
        if (!slot || slot->first != ams_id || slot->second < 0 || slot->second >= lane_count)
            return;
        int& target = nozzles[static_cast<std::size_t>(slot->second)];
        if (target < 0)
            target = *addr;
    };
    for (const auto& [id, nozzle] : m_ext_nozzles)
        bind(nozzle);
    for (const auto& [id, nozzle] : m_nozzle_rack->GetRackNozzles())
        bind(nozzle);
    for (int slot = 0; slot < std::min(lane_count, 64); ++slot) {
        int& target = nozzles[static_cast<std::size_t>(slot)];
        if (target < 0)
            target = slot;
    }
    return nozzles;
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
};
