#include "DevExtruderSystem.h"

#include "DevNozzleRack.h"
#include "DevNozzleSystem.h"

#include "DevUtil.h"
#include "DevFilaSystem.h"

#include <cstdlib>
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
#include <vector>
#include "libslic3r/MultiNozzleUtils.hpp"
#include <utility>
#include <exception>
#include <unordered_map>
#include <optional>
#include <cmath>
#include <algorithm>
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

// ---- DevNozzle: location ----------------------------------------------------------------------------

static const MachineObject* rack_owner(const std::weak_ptr<DevNozzleRack>& nozzle_rack)
{
    auto rack = nozzle_rack.lock();
    return rack && rack->GetNozzleSystem() ? rack->GetNozzleSystem()->GetOwner() : nullptr;
}

int DevNozzle::GetLogicExtruderId() const
{
    int total_ext_count = GetTotalExtruderCount();

    const bool is_bbl_vendor = is_bbl_agent_printer(rack_owner(m_nozzle_rack));
    if (is_bbl_vendor) {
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

    // For some reason, BBL's logical extruder ID is inverted:
    // physical extruder id = 0 (MAIN_EXTRUDER_ID) vs logical extruder id = 1 (LOGIC_R_EXTRUDER_ID)
    // Likely because logical id reads from left to right (left = 0, right = 1)
    // For generic N extruders, this inversion does not apply.
    if (IsOnRack()) return INVALID_EXTRUDER_ID;
    return m_nozzle_id;
}

int DevNozzle::GetExtruderId() const
{
    const bool is_bbl_vendor = is_bbl_agent_printer(rack_owner(m_nozzle_rack));
    if (is_bbl_vendor) {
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

    return m_nozzle_id;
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
    {"B", NozzleFlowType::E_FLOW}, // E3D High Flow -> nvtE3DHighFlow
};

static std::unordered_map<std::string, NozzleType> _str2_nozzle_type = {
    {"00", NozzleType::ntStainlessSteel},
    {"01", NozzleType::ntHardenedSteel},
    {"05", NozzleType::ntTungstenCarbide}
};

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


bool DevNozzleSystemParser::ParseOpcp(const json& nozzle_json, DevNozzleSystem* system)
{
    if (!nozzle_json.is_object())
        return false;
    const auto info_it = nozzle_json.find("info");
    if (info_it == nozzle_json.end() || !info_it->is_array())
        return false;

    // The field type each key ParseV2_0 reads must have when it is present.
    auto has_type = [](const json& entry, const char* key, bool (json::*is_type)() const noexcept) {
        const auto it = entry.find(key);
        return it == entry.end() || ((*it).*is_type)();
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
        if (!has_type(entry, "stat", &json::is_number_integer) || !has_type(entry, "p_t", &json::is_number_integer) ||
            !has_type(entry, "color_m", &json::is_string) || !has_type(entry, "fila_id", &json::is_string) ||
            !has_type(entry, "wear", &json::is_number))
            return false;
    }

    system->m_opcp_nozzles = std::move(nozzles);
    return true;
}

void DevNozzleSystemParser::MountOpcp(DevNozzleSystem* system, const std::vector<int>& mounted)
{
    json info = json::array();
    for (int tool = 0; tool < static_cast<int>(mounted.size()); ++tool) {
        const auto it = system->m_opcp_nozzles.find(mounted[tool]);
        if (it == system->m_opcp_nozzles.end())
            continue;
        json entry  = it->second;
        entry["id"] = tool;
        info.push_back(std::move(entry));
    }
    ParseV2_0(json{{"nozzle", json{{"info", std::move(info)}}}}, system);

    system->m_opcp_spares.clear();
    for (const auto& [id, entry] : system->m_opcp_nozzles) {
        if (std::find(mounted.begin(), mounted.end(), id) != mounted.end())
            continue;
        DevNozzle spare;
        spare.m_nozzle_id = id;
        spare.m_diameter  = entry["diameter"].get<float>();
        s_parse_nozzle_type(entry["type"].get<std::string>(), spare);
        system->m_opcp_spares[id] = spare;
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

void DevNozzleSystemParser::ParseAdditive(const json& nozzle_json, DevNozzleSystem* system)
{
    if (!system || !nozzle_json.is_object())
        return;

    if (const auto state_it = nozzle_json.find("state");
        state_it != nozzle_json.end() && state_it->is_number_integer()) {
        const int state = state_it->get<int>();
        system->m_state_0_4 = DevUtil::get_flag_bits(state, 0, 4);
        int new_reading_idx = DevUtil::get_flag_bits(state, 8, 4);
        int new_reading_count = DevUtil::get_flag_bits(state, 4, 4);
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

    if (const auto it = nozzle_json.find("src_id"); it != nozzle_json.end() && it->is_number_integer())
        system->m_replace_nozzle_src = std::make_optional(it->get<int>());
    if (const auto it = nozzle_json.find("tar_id"); it != nozzle_json.end() && it->is_number_integer())
        system->m_replace_nozzle_tar = std::make_optional(it->get<int>());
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
        if (!nozzle_json.is_object())
            return;
        const auto info_it = nozzle_json.find("info");
        if (info_it == nozzle_json.end() || !info_it->is_array())
            return;
        for (const auto& entry : *info_it) {
            if (!entry.is_object())
                return;
            const auto id_it = entry.find("id");
            const auto diameter_it = entry.find("diameter");
            const auto type_it = entry.find("type");
            if (id_it == entry.end() || !id_it->is_number_integer() ||
                diameter_it == entry.end() || !diameter_it->is_number() ||
                type_it == entry.end() || !type_it->is_string())
                return;
            if (const auto it = entry.find("stat"); it != entry.end() && !it->is_number_integer())
                return;
            if (const auto it = entry.find("p_t"); it != entry.end() && !it->is_number_integer())
                return;
            if (const auto it = entry.find("color_m"); it != entry.end() && !it->is_string())
                return;
            if (const auto it = entry.find("fila_id"); it != entry.end() && !it->is_string())
                return;
            if (const auto it = entry.find("wear"); it != entry.end() && !it->is_number())
                return;
        }
        if (const auto state_it = nozzle_json.find("state");
            state_it != nozzle_json.end() && !state_it->is_number_integer())
            return;
        if (const auto src_it = nozzle_json.find("src_id");
            src_it != nozzle_json.end() && !src_it->is_number_integer())
            return;
        if (const auto tar_it = nozzle_json.find("tar_id");
            tar_it != nozzle_json.end() && !tar_it->is_number_integer())
            return;
        if (const auto exist_it = nozzle_json.find("exist");
            exist_it != nozzle_json.end() && !exist_it->is_number_integer())
            return;

        std::optional<int> hc_bits_opt;
        if (nozzle_json.contains("hc") && nozzle_json["hc"].is_number_integer()) {
            hc_bits_opt = nozzle_json["hc"].get<int>();
        }
        const bool direct_rack = system->m_nozzle_rack->IsDirectConnectedRack();
        if (nozzle_json.contains("exist"))
        {
            system->m_extder_exist = DevUtil::get_flag_bits(nozzle_json["exist"].get<int>(), 0, 16);
        }

        // Additive state and replace-nozzle fields.
        ParseAdditive(nozzle_json, system);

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

            // fields ported from Bambu Studio DevNozzleSystemParser::ParseV2_0
            if (njon.contains("addr_id") && njon["addr_id"].is_number_integer()) {
                const int addr_id = njon["addr_id"].get<int>();
                if (addr_id >= 0 && addr_id < 64) {
                    nozzle_obj.m_addr_id = addr_id;
                    if (hc_bits_opt.has_value()) {
                        nozzle_obj.m_hc_state = DevUtil::get_flag_bits(hc_bits_opt.value(), addr_id) != 0;
                    }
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
};
