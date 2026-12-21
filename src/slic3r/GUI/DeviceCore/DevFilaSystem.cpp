#include <algorithm>
#include <array>
#include <cstddef>
#include <cassert>
#include <exception>
#include <boost/log/trivial.hpp>
#include <map>
#include <ctime>
#include <cstdlib>
#include <chrono>
#include <nlohmann/json.hpp>
#include <wx/app.h>
#include <wx/colour.h>
#include <string>
#include <wx/string.h>
#include <wx/unichar.h>
#include <optional>
#include <unordered_map>
#include <vector>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include <set>
#include <utility>
#include "DevFilaSystem.h"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp" // ORCA_PRINTER_AGENT_ID
#include "DevNozzleSystem.h" // DevNozzle / DevNozzleSystem for GetNozzleFlowStringByAmsId

// TODO: remove this include
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include "DevUtil.h"
#include "DevUtilBackend.h"
#include "DevSelectedPreset.h"
#include "slic3r/GUI/DeviceCore/DevFilaAmsSetting.h"
#include "slic3r/GUI/DeviceCore/DevFilaSwitch.h"

using namespace nlohmann;

namespace Slic3r {

bool devPrinterUtil::IsVirtualSlot(int ams_id)
{
    // When the app or preset bundle is unavailable we cannot know the vendor's
    // extruder count, so fall back deterministically to the fixed Bambu pair
    // {255, 254} rather than guessing from an unknown generic layout.
    const DevSelectedPreset* preset = dev_selected_preset();
    if (preset == nullptr || preset->bbl_vendor())
        return ams_id == VIRTUAL_TRAY_MAIN_ID || ams_id == VIRTUAL_TRAY_DEPUTY_ID;

    const int extruder_count = preset->extruder_count();
    return ams_id >= VIRTUAL_TRAY_MAIN_ID - extruder_count + 1 && ams_id <= VIRTUAL_TRAY_MAIN_ID;
}

bool devPrinterUtil::IsVirtualSlot(const std::string& ams_id)
{
    // Strict: only a fully numeric string is a valid slot id. std::stoi alone
    // would accept trailing garbage (e.g. "255abc" -> 255).
    if (ams_id.empty())
        return false;
    for (char c : ams_id) {
        if (c < '0' || c > '9')
            return false;
    }
    try {
        return IsVirtualSlot(std::stoi(ams_id));
    } catch (...) {
        return false;
    }
}

static int _hex_digit_to_int(const char c) { return (c >= '0' && c <= '9') ? c - '0' : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1; }

wxColour DevAmsTray::decode_color(const std::string &color)
{
    std::array<int, 4> ret = {0, 0, 0, 0};
    const char *       c   = color.data();
    if (color.size() == 8) {
        for (size_t j = 0; j < 4; ++j) {
            int digit1 = _hex_digit_to_int(*c++);
            int digit2 = _hex_digit_to_int(*c++);
            if (digit1 == -1 || digit2 == -1) break;
            ret[j] = static_cast<float>(digit1 * 16 + digit2);
        }
    } else { return wxColour(255, 255, 255, 255); }

    return wxColour(ret[0], ret[1], ret[2], ret[3]);
}

void DevAmsTray::UpdateColorFromStr(const std::string& color)
{
    if (color.empty()) return;
    if (this->color != color)
    {
        wx_color = "#" + wxString::FromUTF8(color);
        this->color = color;
    }
}

void DevAmsTray::UpdateEmptyState(bool material_fields_present, bool classify_empty)
{
    const auto is_zero_or_empty = [](const std::string& value) {
        return value.empty() || std::all_of(value.begin(), value.end(), [](char c) { return c == '0'; });
    };
    is_empty = material_fields_present && classify_empty && setting_id.empty() && m_fila_type.empty() &&
               is_zero_or_empty(color) && is_zero_or_empty(tag_uid);
}

void DevAmsTray::reset()
{
    tag_uid             = "";
    setting_id          = "";
    filament_setting_id = "";
    m_fila_type         = "";
    sub_brands          = "";
    color               = "";
    weight              = "";
    diameter            = "";
    temp                = "";
    time                = "";
    bed_temp_type       = "";
    bed_temp            = "";
    nozzle_temp_max     = "";
    nozzle_temp_min     = "";
    xcam_info           = "";
    uuid                = "";
    k                   = 0.0f;
    n                   = 0.0f;
    is_bbl              = false;
    is_empty            = false;
    hold_count          = 0;
    remain              = 0;
}


bool DevAmsTray::is_tray_info_ready() const
{
    if (color.empty()) return false;
    if (m_fila_type.empty()) return false;
    //if (setting_id.empty()) return false;
    return true;
}

bool DevAmsTray::is_unset_third_filament() const
{
    if (this->is_bbl) return false;
    return (color.empty() || m_fila_type.empty());
}

std::string DevAmsTray::get_display_filament_type() const
{
    if (m_fila_type == "PLA-S") return "Sup.PLA";
    if (m_fila_type == "PA-S") return "Sup.PA";
    if (m_fila_type == "ABS-S") return "Sup.ABS";
    return m_fila_type;
}

std::string DevAmsTray::get_filament_type()
{
    if (m_fila_type == "Sup.PLA") { return "PLA-S"; }
    if (m_fila_type == "Sup.PA") { return "PA-S"; }
    if (m_fila_type == "Sup.ABS") { return "ABS-S"; }
    if (m_fila_type == "Support W") { return "PLA-S"; }
    if (m_fila_type == "Support G") { return "PA-S"; }
    // setting_id is our OF id; GFS00/GFS01 are the printer's own support-filament ids.
    if (m_fila_type == "Support") {
        auto* agent = GUI::wxGetApp().getAgent();
        const std::string printer_filament_id = agent ? agent->from_orca_filament_id(setting_id) : setting_id;
        if (printer_filament_id == "GFS00") { m_fila_type = "PLA-S"; } else if (printer_filament_id == "GFS01") { m_fila_type = "PA-S"; } else { return "PLA-S"; }
    }

    return m_fila_type;
}

std::optional<Slic3r::DevFilamentDryingPreset> DevAmsTray::get_ams_drying_preset() const
{
    return DevUtilBackend::GetFilamentDryingPreset(setting_id);
}


DevAms::DevAms(const std::string& ams_id, int extruder_id, AmsType type)
{
    m_ams_id = ams_id;
    m_ext_id = extruder_id;
    m_ams_type = type;
}

DevAms::DevAms(const std::string& ams_id, int nozzle_id, int type)
{
    m_ams_id = ams_id;
    m_ext_id = nozzle_id;
    m_ams_type = (AmsType)type;
    assert(EXT_SPOOL < type && m_ams_type <= ZMULTI_B);
}

DevAms::~DevAms()
{
    for (auto it = m_trays.begin(); it != m_trays.end(); it++)
    {
        if (it->second)
        {
            delete it->second;
            it->second = nullptr;
        }
    }
    m_trays.clear();
}

static std::unordered_map<int, wxString> s_ams_display_formats = {
    {DevAms::AMS,      "AMS-%d"},
    {DevAms::AMS_LITE, "AMS Lite-%d"},
    {DevAms::N3F,      "AMS 2 PRO-%d"},
    {DevAms::N3S,      "AMS HT-%d"},
    {DevAms::ZMULTI_A, "AMS-3H"},
    {DevAms::ZMULTI_B, "AMS-3P"}
};

wxString DevAms::GetDisplayName() const
{
    if (!m_display_name.empty())
    {
        return wxString::FromUTF8(m_display_name);
    }

    wxString ams_display_format;
    // GetAmsType() maps AMS_LITE_MIXED -> AMS_LITE so N9 shows the AMS-Lite name.
    auto iter = s_ams_display_formats.find(GetAmsType());
    if (iter != s_ams_display_formats.end()) 
    {
        ams_display_format = iter->second;
    }
    else
    {
        assert(0 && __FUNCTION__);
        ams_display_format = "AMS-%d";
    }

    int num_id;
    try
    {
        num_id = std::stoi(GetAmsId());
    }
    catch (const std::exception& e) 
    {
        assert(0 && __FUNCTION__);
        BOOST_LOG_TRIVIAL(error) << "Invalid AMS ID: " << GetAmsId() << ", error: " << e.what();
        num_id = 0;
    }

    int loc = (num_id > 127) ? (num_id - 127) : (num_id + 1);
    if (num_id >= 0x10 && num_id <= 0x1f) {
        loc = num_id - 15; // rack AMS ids, as Bambu Studio
    }

    if (!ams_display_format.Contains("%")) {
        return ams_display_format; // e.g. "AMS-3H" / "AMS-3P" carry no index
    }
    return wxString::Format(ams_display_format, loc);
}

int DevAms::GetSlotCount() const
{
    // N3S is a 1-slot Bambu contract, so report 1 regardless of whether the
    // preset bundle is momentarily unavailable (m_trays.size() can be 0).
    if (GetAmsType() == N3S)
        return 1;

    if (const DevSelectedPreset* preset = dev_selected_preset(); preset != nullptr && preset->bbl_vendor()) {
        // GetAmsType() maps AMS_LITE_MIXED -> AMS_LITE, so N9 reports 4 slots like AMS-Lite.
        auto ams_type = GetAmsType();
        if (ams_type == AMS || ams_type == AMS_LITE || ams_type == N3F)
        {
            return 4;
        }
    }

    // other types (e.g. ZMULTI_A/B, 9 slots) report what the printer sent, as Bambu Studio
    if (!m_trays.empty())
    {
        return static_cast<int>(m_trays.size());
    }

    return 1;
}

int DevAms::GetTrayId(int slot_id) const
{
    int ams_id = 0;
    try
    {
        ams_id = std::stoi(m_ams_id);
    }
    catch (const std::exception& e)
    {
        BOOST_LOG_TRIVIAL(error) << "invalid ams_id " << m_ams_id << ", error: " << e.what();
        return -1;
    }

    if (m_ams_type == AMS || m_ams_type == AMS_LITE || m_ams_type == N3F)
    {
        return ams_id * 4 + slot_id;
    }
    else if (m_ams_type == N3S)
    {
        return 16 + (ams_id - 128) + slot_id;
    }
    else if (m_ams_type == AMS_LITE_MIXED)
    {
        return AMS_LITE_MIXED_TRAY_INDEX_OFFSET + slot_id;
    }
    else if (m_ams_type == ZMULTI_A)
    {
        return 28 + slot_id;
    }
    else if (m_ams_type == ZMULTI_B)
    {
        return 37 + slot_id;
    }

    return -1;
}

DevAmsTray* DevAms::GetTray(const std::string& tray_id) const
{
    auto it = m_trays.find(tray_id);
    if (it != m_trays.end())
    {
        return it->second;
    }

    return nullptr;
}

std::set<int> DevAms::GetLaneTools(int slot_id) const
{
    if (slot_id >= 0 && static_cast<std::size_t>(slot_id) < m_lane_tools.size())
        return {m_lane_tools[static_cast<std::size_t>(slot_id)]};
    return m_binded_extruder_set;
}

std::optional<int> DevAms::GetSlotTool(int slot_id) const
{
    if (slot_id >= 0 && static_cast<std::size_t>(slot_id) < m_lane_tools.size())
        return m_lane_tools[static_cast<std::size_t>(slot_id)];
    if (m_binded_extruder_set.empty())
        return std::nullopt;
    if (m_routed_tool && m_binded_extruder_set.count(*m_routed_tool) != 0)
        return *m_routed_tool;
    return *m_binded_extruder_set.begin();
}

bool DevAms::IsSupportRemoteDry(const MachineObject* obj) const
{
    // An OPCP unit dries when its manifest's topology entry gives it a dryer and the manifest reports
    // support_remote_dry (OPCP 06, print.ams_filament_drying).
    if (obj && obj->is_opcp())
        return m_opcp_dry_range.has_value() && obj->printer_supports_command("print.ams_filament_drying");
    if (obj && obj->is_support_remote_dry) {
        return SupportDrying();
    }

    return false;
}

std::optional<std::pair<int, int>> DevAms::GetDryTempRange() const
{
    if (m_opcp_dry_range)
        return m_opcp_dry_range;
    if (m_ams_type == N3F)
        return std::make_pair(45, 65);
    if (m_ams_type == N3S || m_ams_type == ZMULTI_A)
        return std::make_pair(45, 85);
    return std::nullopt;
}

DevAmsType DevAms::GetDryPresetType() const { return m_opcp_dry_range ? N3F : GetAmsType(); }

bool DevAms::CanStopDrying(const MachineObject* obj) const
{
    if (!m_dry_status)
        return false;
    if (obj && obj->is_opcp())
        return *m_dry_status == DryStatus::Checking || *m_dry_status == DryStatus::Drying || *m_dry_status == DryStatus::Error;
    return *m_dry_status != DryStatus::Off && *m_dry_status != DryStatus::Cooling;
}

bool DevAms::AmsIsDrying()
{
    if (!GetDryStatus().has_value()) {
        return false;
    }

    return GetDryStatus().value() == DevAms::DryStatus::Checking
        || GetDryStatus().value() == DevAms::DryStatus::Drying
        || GetDryStatus().value() == DevAms::DryStatus::Error
        || GetDryStatus().value() == DevAms::DryStatus::CannotStopHeatOutofControl;
}

DevFilaSystem::~DevFilaSystem()
{
    for (auto it = amsList.begin(); it != amsList.end(); it++)
    {
        if (it->second)
        {
            delete it->second;
            it->second = nullptr;
        }
    }
    amsList.clear();
}

DevAms* DevFilaSystem::GetAmsById(const std::string& ams_id) const
{
    auto it = amsList.find(ams_id);
    if (it != amsList.end())
    {
        return it->second;
    }

    return nullptr;
}

DevAmsTray* DevFilaSystem::GetAmsTray(const std::string& ams_id, const std::string& tray_id) const
{
    auto it = amsList.find(ams_id);
    if (it == amsList.end()) return nullptr;
    if (!it->second) return nullptr;
    return it->second->GetTray(tray_id);;
}

void DevFilaSystem::CollectAmsColors(std::vector<wxColour>& ams_colors) const
{
    ams_colors.clear();
    ams_colors.reserve(amsList.size());
    for (auto ams = amsList.begin(); ams != amsList.end(); ams++)
    {
        for (auto tray = ams->second->GetTrays().begin(); tray != ams->second->GetTrays().end(); tray++)
        {
            if (tray->second->is_tray_info_ready())
            {
                auto ams_color = DevAmsTray::decode_color(tray->second->color);
                ams_colors.emplace_back(ams_color);
            }
        }
    }
}

int DevFilaSystem::GetExtruderIdByAmsId(const std::string& ams_id) const
{
    auto it = amsList.find(ams_id);
    if (it != amsList.end())
    {
        return it->second->GetExtruderId();
    }

    const bool is_bbl_vendor = is_bbl_agent_printer(GetOwner());
    if (!is_bbl_vendor && GetOwner()) {
        for (const auto& tray : GetOwner()->vt_slot) {
            if (tray.id == ams_id)
                return VIRTUAL_TRAY_MAIN_ID - std::stoi(ams_id);
        }
    }

    if (is_bbl_vendor && ams_id == VIRTUAL_AMS_MAIN_ID_STR)
        return MAIN_EXTRUDER_ID;
    if (is_bbl_vendor && ams_id == VIRTUAL_AMS_DEPUTY_ID_STR)
        return DEPUTY_EXTRUDER_ID;
    if (!is_bbl_vendor && devPrinterUtil::IsVirtualSlot(ams_id)) {
        return VIRTUAL_TRAY_MAIN_ID - std::stoi(ams_id);
    }

    assert(false && __FUNCTION__);
    return 0; // not found
}

std::string DevFilaSystem::GetNozzleFlowStringByAmsId(const std::string& ams_id) const
{
    auto extruder_id = GetExtruderIdByAmsId(ams_id);
    auto nozzle      = GetOwner()->GetNozzleSystem()->GetExtNozzle(extruder_id);
    return DevNozzle::GetNozzleFlowTypeString(nozzle.GetNozzleFlowType());
}

std::map<int, DevAmsSlotId> DevFilaSystem::GetTrayIndexMap()
{
    std::map<int, DevAmsSlotId> tray_id_map;
    const bool is_bbl_vendor = is_bbl_agent_printer(GetOwner());
    if (is_bbl_vendor) {
        tray_id_map[VIRTUAL_TRAY_MAIN_ID]   = DevAmsSlotId{VIRTUAL_TRAY_MAIN_ID, 0};
        tray_id_map[VIRTUAL_TRAY_DEPUTY_ID] = DevAmsSlotId{VIRTUAL_TRAY_DEPUTY_ID, 0};
    }
    // Extra virtual slots reported by the printer (e.g. H3C 247..253), as Bambu Studio maps every
    // virtual tray; a non-Bambu printer's virtual slots all come from this list.
    if (GetOwner()) {
        for (const auto& tray : GetOwner()->vt_slot) {
            try {
                const int tray_id = std::stoi(tray.id);
                if (tray_id > 0)
                    tray_id_map[tray_id] = DevAmsSlotId{tray_id, 0};
            } catch (...) {
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << " invalid virtual tray id: " << tray.id;
            }
        }
    }

    const bool opcp               = GetOwner() && GetOwner()->is_opcp();
    int        generic_tray_index = 0;
    for (auto& [ams_id, ams_item] : GetAmsList()) {
        for (auto &[slot_id, slot_item] : ams_item->GetTrays()) {
            if (ams_item && slot_item) {
                try {
                    int ams_id_int  = stoi(ams_id);
                    int slot_id_int = stoi(slot_id);
                    int tray_index  = -1;
                    if (opcp) {
                        // An OPCP slot is named by its pair, never a flat index (OPCP 06, Slot identity).
                        tray_index = opcp_slot_key(ams_id_int, slot_id_int);
                    } else if (!is_bbl_vendor) {
                        tray_index = generic_tray_index + slot_id_int;
                    } else if (ams_item->GetAmsType() == DevAms::N3S) {
                        tray_index = ams_id_int;
                    } else if (ams_item->GetAmsType() == DevAms::AMS_LITE && ams_item->IsAmsLiteMixed()) {
                        tray_index = 24 + slot_id_int;
                    } else if (ams_item->GetAmsType() == DevAms::ZMULTI_A) {
                        tray_index = 28 + slot_id_int;
                    } else if (ams_item->GetAmsType() == DevAms::ZMULTI_B) {
                        tray_index = 37 + slot_id_int;
                    } else {
                        tray_index = (ams_id_int * 4 + slot_id_int);
                    }
                    tray_id_map[tray_index] = {ams_id_int, slot_id_int};
                } catch(...) {
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << "invalid ams id: " << ams_id << " or slot id: " << slot_id;
                }
            }
        }
        if (!is_bbl_vendor)
            generic_tray_index += static_cast<int>(ams_item->GetTrays().size());
    }

    return  tray_id_map;
}

const DevTopologyUnit* DevFilaSystem::GetTopologyUnit(int ams_id) const
{
    const auto it = m_topology_units.find(ams_id);
    return it == m_topology_units.end() ? nullptr : &it->second;
}

wxString DevFilaSystem::GetSlotLabelByPosition(int ams_id, int slot_id) const
{
    const wxString unit = GetUnitLabelByPosition(ams_id);
    if (unit.empty())
        return wxString();
    // A unit's number is kept apart from the lane's.
    return wxString::Format(unit.IsNumber() ? "%s-%d" : "%s%d", unit, slot_id + 1);
}

wxString DevFilaSystem::GetUnitLabelByPosition(int ams_id) const
{
    int unit_index = 0;
    for (const auto& [id, unit] : amsList) {
        if (id == std::to_string(ams_id))
            return unit_index < 26 ? wxString(wxUniChar('A' + unit_index)) : wxString::Format("%d", unit_index + 1);
        ++unit_index;
    }
    return wxString();
}

void DevFilaSystemParser::ParseTopology(const json& topology, DevFilaSystem* system)
{
    std::map<int, DevTopologyUnit> units;
    // find() gives end() on a value that is not an object.
    if (const auto units_it = topology.find("material_units"); units_it != topology.end() && units_it->is_array()) {
        for (const json& entry : *units_it) {
            if (!entry.is_object())
                continue;
            const auto id_it    = entry.find("ams_id");
            const auto lanes_it = entry.find("lane_count");
            if (id_it == entry.end() || !id_it->is_number_integer() || lanes_it == entry.end() || !lanes_it->is_number_integer())
                continue;
            DevTopologyUnit unit;
            unit.ams_id     = id_it->get<int>();
            unit.lane_count = lanes_it->get<int>();
            if (unit.ams_id < 0 || unit.ams_id > 239 || unit.lane_count < 1 || unit.lane_count > 64)
                continue;
            DevJsonValParser::ParseVal(entry, "model", unit.model, std::string());
            if (const auto sn_it = entry.find("sn"); sn_it != entry.end() && sn_it->is_string())
                unit.sn = sn_it->get<std::string>();
            if (const auto rfid_it = entry.find("rfid"); rfid_it != entry.end() && rfid_it->is_boolean())
                unit.rfid = rfid_it->get<bool>();
            if (const auto name_it = entry.find("unit_name"); name_it != entry.end() && name_it->is_string())
                unit.unit_name = name_it->get<std::string>();
            // A dryer comes with the temperatures it takes; one without a usable range is not offered.
            const auto dryer_it = entry.find("dryer");
            const auto min_it   = entry.find("dry_temp_min");
            const auto max_it   = entry.find("dry_temp_max");
            if (dryer_it != entry.end() && dryer_it->is_boolean() && dryer_it->get<bool>() && min_it != entry.end() &&
                min_it->is_number_integer() && max_it != entry.end() && max_it->is_number_integer() &&
                min_it->get<int>() <= max_it->get<int>()) {
                unit.dryer        = true;
                unit.dry_temp_min = min_it->get<int>();
                unit.dry_temp_max = max_it->get<int>();
            }
            if (const auto feeds_it = entry.find("feeds"); feeds_it != entry.end() && feeds_it->is_array())
                for (const json& tool : *feeds_it)
                    if (const int t = OPCP::tool_index(tool); t >= 0)
                        unit.feeds.push_back(t);
            if (const auto lanes_feeds_it = entry.find("lane_feeds"); lanes_feeds_it != entry.end() && lanes_feeds_it->is_array()) {
                for (const json& tool : *lanes_feeds_it)
                    unit.lane_feeds.push_back(OPCP::tool_index(tool));
                // A lane list that does not name a tool for every lane cannot be trusted per lane.
                const bool usable = static_cast<int>(unit.lane_feeds.size()) == unit.lane_count &&
                                    std::none_of(unit.lane_feeds.begin(), unit.lane_feeds.end(), [](int t) { return t < 0; });
                if (!usable)
                    unit.lane_feeds.clear();
            }
            if (const auto nozzles_it = entry.find("lane_nozzles"); nozzles_it != entry.end() && nozzles_it->is_array()) {
                std::vector<int> lane_nozzles;
                lane_nozzles.reserve(unit.lane_count);
                bool usable = static_cast<int>(nozzles_it->size()) == unit.lane_count;
                for (const json& nozzle : *nozzles_it) {
                    if (!nozzle.is_number_integer()) { usable = false; break; }
                    const int addr_id = nozzle.get<int>();
                    if (addr_id < -1) { usable = false; break; }
                    lane_nozzles.push_back(addr_id);
                }
                if (usable && std::any_of(lane_nozzles.begin(), lane_nozzles.end(), [](int addr_id) { return addr_id >= 0; }))
                    unit.lane_nozzles = std::move(lane_nozzles);
            }
            units[unit.ams_id] = std::move(unit);
        }
    }
    system->SetTopologyUnits(std::move(units));

    for (auto& entry : system->amsList) {
        DevAms* curr_ams = entry.second;
        if (curr_ams && (curr_ams->m_opcp_dry_range.has_value() || curr_ams->m_dry_status.has_value()))
            curr_ams->m_zones.clear();
    }
}

int DevFilaSystem::GetTrayIdByAmsSlotId(int ams_id, int slot_id)
{
    auto tray_ams_slot_map = GetTrayIndexMap();
    auto tray_it = std::find_if(tray_ams_slot_map.begin(), tray_ams_slot_map.end(),
                                [ams_id, slot_id](auto& item) {
        return ams_id == item.second.first && slot_id == item.second.second;
    });

    if (tray_it != tray_ams_slot_map.end())
        return tray_it->first;
    else
        return -1;
}

bool DevFilaSystem::IsAmsSettingUp() const
{
    int setting_up_stat = DevUtil::get_flag_bits(m_ams_cali_stat, 0, 8);
    if (setting_up_stat == 0x01 || setting_up_stat == 0x02 || setting_up_stat == 0x03 || setting_up_stat == 0x04)
    {
        return true;
    }

    return false;
}

bool DevFilaSystem::IsBBL_Filament(std::string tag_uid)
{
    if (tag_uid.empty())
    {
        return false;
    }

    for (int i = 0; i < tag_uid.length(); i++)
    {
        if (tag_uid[i] != '0') { return true; }
    }

    return false;
}

void DevFilaSystemParser::ParseAmsBits(const json& ams_json, MachineObject* obj)
{
    if (!obj || !ams_json.is_object())
        return;
    if (const auto it = ams_json.find("ams_exist_bits"); it != ams_json.end())
        DevJsonValParser::ParseLongLongVal(*it, obj->ams_exist_bits, 16);
    if (const auto it = ams_json.find("tray_exist_bits"); it != ams_json.end())
        DevJsonValParser::ParseLongLongVal(*it, obj->tray_exist_bits, 16);
}

void DevFilaSystemParser::ParseAmsTrayBits(const json& ams_json, MachineObject* obj)
{
    if (!obj || !ams_json.is_object())
        return;
    if (const auto it = ams_json.find("tray_read_done_bits"); it != ams_json.end())
        DevJsonValParser::ParseLongLongVal(*it, obj->tray_read_done_bits, 16);
    if (const auto it = ams_json.find("tray_reading_bits"); it != ams_json.end())
        DevJsonValParser::ParseLongLongVal(*it, obj->tray_reading_bits, 16);
    if (const auto it = ams_json.find("tray_is_bbl_bits"); it != ams_json.end())
        DevJsonValParser::ParseLongLongVal(*it, obj->tray_is_bbl_bits, 16);
}

void DevFilaSystemParser::ParseDryFanStatus(const std::string& info, DevAms* curr_ams)
{
    if (!curr_ams)
        return;
    curr_ams->m_dry_fan1_status = (DevAms::DryFanStatus) DevUtil::get_flag_bits(info, 18, 2);
    curr_ams->m_dry_fan2_status = (DevAms::DryFanStatus) DevUtil::get_flag_bits(info, 20, 2);
}

void DevFilaSystemParser::ParseUnitZones(const json& unit_json, DevAms* curr_ams)
{
    if (!curr_ams)
        return;
    curr_ams->m_zones.clear();
    if (!unit_json.is_object() || !unit_json.contains("zone_info") || !unit_json["zone_info"].is_array())
        return;
    for (const auto& j_zone : unit_json["zone_info"]) {
        if (!j_zone.is_object())
            continue;
        DevAms::DevAmsZone zone;
        if (const auto it = j_zone.find("zone_id"); it != j_zone.end()) {
            if (!it->is_number_integer())
                continue;
            zone.zone_id = it->get<int>();
        }
        if (const auto slots_it = j_zone.find("zone_slots"); slots_it != j_zone.end() && slots_it->is_array()) {
            for (const auto& j_slot : *slots_it) {
                try {
                    if (j_slot.is_number_integer()) zone.zone_slots.insert(j_slot.get<int>());
                    else if (j_slot.is_string()) zone.zone_slots.insert(std::stoi(j_slot.get<std::string>()));
                } catch (...) {}
            }
        }
        if (const auto temp_it = j_zone.find("temp"); temp_it != j_zone.end() && temp_it->is_string()) {
            try {
                zone.current_temperature = DevUtil::string_to_float(temp_it->get<std::string>());
            } catch (...) { zone.current_temperature = INVALID_AMS_TEMPERATURE; }
        }
        if (const auto it = j_zone.find("humidity"); it != j_zone.end() && it->is_string())
            zone.humidity_level = atoi(it->get<std::string>().c_str());
        if (const auto it = j_zone.find("humidity_raw"); it != j_zone.end() && it->is_string())
            zone.humidity_percent = atoi(it->get<std::string>().c_str());
        if (const auto it = j_zone.find("dry_time"); it != j_zone.end() && it->is_number_integer())
            zone.left_dry_time = it->get<int>();
        if (const auto info_it = j_zone.find("info"); info_it != j_zone.end() && info_it->is_string()) {
            zone.info = info_it->get<std::string>();
            zone.dry_status      = (DevAms::DryStatus) DevUtil::get_flag_bits(zone.info, 4, 4);
            zone.dry_fan1_status = (DevAms::DryFanStatus) DevUtil::get_flag_bits(zone.info, 18, 2);
            zone.dry_fan2_status = (DevAms::DryFanStatus) DevUtil::get_flag_bits(zone.info, 20, 2);
            zone.dry_sub_status  = (DevAms::DrySubStatus) DevUtil::get_flag_bits(zone.info, 22, 2);
        }
        if (const auto ds_it = j_zone.find("dry_setting"); ds_it != j_zone.end() && ds_it->is_object()) {
            const auto& j_ds = *ds_it;
            DevAms::DrySettings ds;
            if (const auto it = j_ds.find("dry_filament"); it != j_ds.end() && it->is_string())
                ds.dry_filament = it->get<std::string>();
            if (const auto it = j_ds.find("dry_temperature"); it != j_ds.end() && it->is_number_integer())
                ds.dry_temp = it->get<int>();
            if (const auto it = j_ds.find("dry_duration"); it != j_ds.end() && it->is_number_integer())
                ds.dry_hour = it->get<int>();
            zone.dry_settings = ds;
        }
        if (const auto reasons_it = j_zone.find("dry_sf_reason");
            reasons_it != j_zone.end() && reasons_it->is_array()) {
            bool valid = true;
            for (const auto& reason : *reasons_it) {
                if (!reason.is_number_integer()) {
                    valid = false;
                    break;
                }
            }
            if (valid) {
                std::vector<DevAms::CannotDryReason> reasons;
                reasons.reserve(reasons_it->size());
                for (const auto& reason : *reasons_it)
                    reasons.push_back(static_cast<DevAms::CannotDryReason>(reason.get<int>()));
                zone.dry_cannot_reasons = std::move(reasons);
            }
        }
        curr_ams->m_zones[zone.zone_id] = zone;
    }
}

void DevFilaSystemParser::ParseAdditive(const json& print_json, MachineObject* obj, DevFilaSystem* system, bool key_field_only)
{
    if (!obj || !system || !print_json.is_object())
        return;
    const auto ams_it = print_json.find("ams");
    if (ams_it == print_json.end() || !ams_it->is_object())
        return;
    const json& ams_json = *ams_it;

    ParseAmsBits(ams_json, obj);
    if (key_field_only)
        return;
    ParseAmsTrayBits(ams_json, obj);

    const auto units_it = ams_json.find("ams");
    if (units_it == ams_json.end() || !units_it->is_array())
        return;
    for (const auto& unit_json : *units_it) {
        if (!unit_json.is_object())
            continue;
        const auto id_it = unit_json.find("id");
        if (id_it == unit_json.end() || !id_it->is_string())
            continue;
        const auto unit_it = system->amsList.find(id_it->get<std::string>());
        if (unit_it == system->amsList.end() || unit_it->second == nullptr)
            continue;
        DevAms* curr_ams = unit_it->second;
        if (const auto info_it = unit_json.find("info"); info_it != unit_json.end() && info_it->is_string())
            ParseDryFanStatus(info_it->get<std::string>(), curr_ams);
        // OPCP unit-level drying owns that unit's drying state; drop any stale legacy zones.
        if (curr_ams->m_opcp_dry_range.has_value() || curr_ams->m_dry_status.has_value())
            curr_ams->m_zones.clear();
        else
            ParseUnitZones(unit_json, curr_ams);
    }
}

void DevFilaSystemParser::ParseV1_0(const json& jj, MachineObject* obj, DevFilaSystem* system, bool key_field_only)
{
    if (jj.contains("ams"))
    {
        if (jj["ams"].contains("ams"))
        {
            ParseAmsBits(jj["ams"], obj);

            if (jj["ams"].contains("cali_stat")) { system->m_ams_cali_stat = jj["ams"]["cali_stat"].get<int>(); }

            if (!key_field_only)
            {
                // Newer firmware sends the exact filament-change step sequence in ams.cfs, so the
                // client no longer hardcodes the steps per model. Absent on current firmware, which
                // keeps the list empty and the legacy hardcoded/ams_status_sub step path in effect.
                if (jj["ams"].contains("cfs")) {
                    system->m_filament_change_steps = DevJsonValParser::GetVal<std::vector<DevFilamentStep>>(jj["ams"], "cfs");
                } else {
                    system->m_filament_change_steps.clear();
                }

                ParseAmsTrayBits(jj["ams"], obj);
                if (jj["ams"].contains("version"))
                {
                    if (jj["ams"]["version"].is_number())
                    {
                        obj->ams_version = jj["ams"]["version"].get<int>();
                    }
                }

#if 0
                if (jj["ams"].contains("ams_rfid_status")) { }
#endif

                if (time(nullptr) - obj->ams_user_setting_start > HOLD_TIME_3SEC)
                {
                    if (jj["ams"].contains("insert_flag"))
                    {
                        system->m_ams_system_setting.SetDetectOnInsertEnabled(jj["ams"]["insert_flag"].get<bool>());
                    }
                    if (jj["ams"].contains("power_on_flag"))
                    {
                        system->m_ams_system_setting.SetDetectOnPowerupEnabled(jj["ams"]["power_on_flag"].get<bool>());
                    }
                    if (jj["ams"].contains("calibrate_remain_flag"))
                    {
                        system->m_ams_system_setting.SetDetectRemainEnabled(jj["ams"]["calibrate_remain_flag"].get<bool>());
                    }
                }

                json j_ams = jj["ams"]["ams"];
                std::set<std::string> ams_id_set;

                for (auto it = system->amsList.begin(); it != system->amsList.end(); it++)
                {
                    ams_id_set.insert(it->first);
                }

                // Bambu trays index their exist bit as ams_id*4+tray_id; a generic (non-Bambu) unit
                // reports its own lane count, so its trays carry a cumulative lane index instead.
                // Same index DevFilaSystem::GetTrayIndexMap() builds and the agent sets bits with.
                const bool is_bbl_vendor = is_bbl_agent_printer(obj);
                int generic_tray_base = 0;

                for (auto it = j_ams.begin(); it != j_ams.end(); it++)
                {
                    if (!it->contains("id")) continue;
                    std::string ams_id = (*it)["id"].get<std::string>();

                    int extuder_id = MAIN_EXTRUDER_ID; // Default nozzle id
                    int type_id = 1;   // 0:dummy 1:ams 2:ams-lite 3:n3f 4:n3s

                    /*ams info*/
                    std::set<int> binded_extruder_set;
                    std::optional<DevFilaSwitch::SwitchPos> binded_switcher_pos;
                    bool rack_connected = false; // a rack AMS reporting extruder 0xE without a filament switch: the rack's own AMS
                    if (it->contains("info")) {
                        const std::string& info = (*it)["info"].get<std::string>();
                        type_id = DevUtil::get_flag_bits(info, 0, 4);
                        extuder_id = DevUtil::get_flag_bits(info, 8, 4);
                        if (extuder_id == 0xE && obj->GetFilaSwitch()->IsInstalled()) {
                            int bind_switch_in = DevUtil::get_flag_bits(info, 24, 4);
                            if (bind_switch_in == 0 || bind_switch_in == 1) {
                                binded_extruder_set = { MAIN_EXTRUDER_ID, DEPUTY_EXTRUDER_ID };
                            }

                            if (bind_switch_in == 0) {
                                binded_switcher_pos = DevFilaSwitch::SwitchPos::POS_IN_B;
                            } else if (bind_switch_in == 1) {
                                binded_switcher_pos = DevFilaSwitch::SwitchPos::POS_IN_A;
                            }

                            // Orca: the switch feeds every AMS to both extruders; pin a deterministic
                            // single-extruder id so legacy GetExtruderId() consumers keep a valid value
                            // while switch-aware code reads the binding set instead.
                            extuder_id = MAIN_EXTRUDER_ID;
                        } else if (extuder_id == 0xE && (type_id == DevAms::ZMULTI_A || type_id == DevAms::ZMULTI_B)) {
                            // Rack AMS (H3C AMS-3H / AMS-3P) reports extruder 0xE; Bambu Studio binds it to the
                            // main extruder, so it is kept instead of being dropped as uninitialized below.
                            binded_extruder_set = { MAIN_EXTRUDER_ID };
                            extuder_id = MAIN_EXTRUDER_ID;
                            rack_connected = true;
                        } else if (extuder_id == 0xE && obj->GetNozzleSystem() && obj->GetNozzleSystem()->GetNozzleRack() &&
                                   obj->GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack()) {
                            // Any other unit reporting extruder 0xE on a printer with a direct-connected rack (an
                            // AMS 2 Pro or AMS HT) is bound to the main extruder too, as in Bambu Studio. It isn't
                            // the rack's own AMS: Studio feeds hotends from it through each hotend's bind_ams list
                            // (DevAmsTray::get_nozzle_addr_id()), not by slot index, so it isn't rack-connected.
                            binded_extruder_set = { MAIN_EXTRUDER_ID };
                            extuder_id = MAIN_EXTRUDER_ID;
                        } else if (extuder_id != 0xE) {
                            binded_extruder_set = { extuder_id };
                        }
                    } else {
                        if (!obj->is_enable_ams_np && obj->get_printer_ams_type() == "f1") {
                            type_id = DevAms::AMS_LITE;
                        }
                        binded_extruder_set = { MAIN_EXTRUDER_ID };
                    }

                    /*AMS without initialization*/
                    // Orca: an AMS reporting extruder 0xE without a Filament Track Switch installed has
                    // no usable extruder binding; drop it, preserving the existing display for
                    // half-initialized printers. With the switch installed the 0xE case is remapped
                    // above to both extruders and falls through to normal handling.
                    if (extuder_id == 0xE)
                    {
                        ams_id_set.erase(ams_id);
                        system->amsList.erase(ams_id);
                        continue;
                    }

                    ams_id_set.erase(ams_id);
                    DevAms* curr_ams = nullptr;
                    auto ams_it = system->amsList.find(ams_id);
                    if (ams_it == system->amsList.end())
                    {
                        DevAms* new_ams = new DevAms(ams_id, extuder_id, type_id);
                        system->amsList.insert(std::make_pair(ams_id, new_ams));
                        // new ams added event
                        curr_ams = new_ams;
                    }
                    else
                    {
                        if (extuder_id != ams_it->second->GetExtruderId())
                        {
                            ams_it->second->m_ext_id = extuder_id;
                        }

                        curr_ams = ams_it->second;
                    }
                    if (!curr_ams) continue;

                    /*set ams type flag*/
                    curr_ams->SetAmsType(type_id);

                    DevJsonValParser::ParseVal(*it, "display_name", curr_ams->m_display_name, std::string());

                    // Refresh the switch-aware extruder binding on every push (both create and
                    // update paths) so it can't go stale after an AMS is re-homed to another
                    // extruder. Without the switch the set holds the single bound extruder and
                    // the track position stays empty.
                    curr_ams->m_binded_extruder_set = binded_extruder_set;
                    curr_ams->m_binded_switcher_pos = binded_switcher_pos;
                    curr_ams->m_rack_connected = rack_connected;


                    /*set ams exist flag*/
                    try
                    {
                        if (!ams_id.empty())
                        {
                            int ams_id_int = atoi(ams_id.c_str());

                            if (type_id < 4)
                            {
                                curr_ams->m_exist = (obj->ams_exist_bits & (1LL << ams_id_int)) != 0 ? true : false;
                            }
                            else if (type_id == DevAms::AMS_LITE_MIXED)
                            {
                                // Mixed AMS-Lite (A2L / N9) exist flag lives at bit 12.
                                curr_ams->m_exist = DevUtil::get_flag_bits(obj->ams_exist_bits, 12);
                            }
                            else if (type_id == DevAms::ZMULTI_A || type_id == DevAms::ZMULTI_B)
                            {
                                // Rack AMS: AMS-3H exist flag at bit 13, AMS-3P at bit 14 (Bambu Studio DevAms::IsExist).
                                curr_ams->m_exist = DevUtil::get_flag_bits(obj->ams_exist_bits, type_id == DevAms::ZMULTI_A ? 13 : 14);
                            }
                            else
                            {
                                curr_ams->m_exist = DevUtil::get_flag_bits(obj->ams_exist_bits, 4 + (ams_id_int - 128));
                            }
                        }
                    }
                    catch (...)
                    {
                        ;
                    }


                    if (it->contains("temp"))
                    {
                        std::string temp = (*it)["temp"].get<std::string>();
                        try
                        {
                            curr_ams->m_current_temperature = DevUtil::string_to_float(temp);
                        }
                        catch (...)
                        {
                            curr_ams->m_current_temperature = INVALID_AMS_TEMPERATURE;
                        }
                    }

                    if (it->contains("humidity"))
                    {
                        try
                        {
                            std::string humidity = (*it)["humidity"].get<std::string>();
                            curr_ams->m_humidity_level = atoi(humidity.c_str());
                        }
                        catch (...)
                        {
                            ;
                        }
                    }

                    if (it->contains("humidity_raw"))
                    {
                        try
                        {
                            std::string humidity_raw = (*it)["humidity_raw"].get<std::string>();
                            curr_ams->m_humidity_percent = atoi(humidity_raw.c_str());
                        }
                        catch (...)
                        {
                            ;
                        }
                    }

                    if (it->contains("dry_time") && (*it)["dry_time"].is_number())
                    {
                        curr_ams->m_left_dry_time = (*it)["dry_time"].get<int>();
                    }

                    // Drying status — only parse if printer supports remote drying
                    if (obj->is_support_remote_dry) {
                        if (it->contains("info")) {
                            const std::string& info = (*it)["info"].get<std::string>();
                            curr_ams->m_dry_status = (DevAms::DryStatus)DevUtil::get_flag_bits(info, 4, 4);
                            ParseDryFanStatus(info, curr_ams);
                            curr_ams->m_dry_sub_status = (DevAms::DrySubStatus)DevUtil::get_flag_bits(info, 22, 2);
                        }

                        if (it->contains("dry_setting")) {
                            const auto& j_dry_settings = (*it)["dry_setting"];
                            DevAms::DrySettings dry_settings;
                            DevJsonValParser::ParseVal(j_dry_settings, "dry_filament", dry_settings.dry_filament);
                            DevJsonValParser::ParseVal(j_dry_settings, "dry_temperature", dry_settings.dry_temp);
                            DevJsonValParser::ParseVal(j_dry_settings, "dry_duration", dry_settings.dry_hour);
                            curr_ams->m_dry_settings = dry_settings;
                        }

                        if (it->contains("dry_sf_reason")) {
                            curr_ams->m_dry_cannot_reasons = DevJsonValParser::GetVal<std::vector<DevAms::CannotDryReason>>((*it), "dry_sf_reason");
                        }
                    }

                    ParseUnitZones(*it, curr_ams);

                    if (it->contains("tray"))
                    {
                        std::set<std::string> tray_id_set;
                        for (auto it = curr_ams->GetTrays().cbegin(); it != curr_ams->GetTrays().cend(); it++)
                        {
                            tray_id_set.insert(it->first);
                        }
                        for (auto tray_it = (*it)["tray"].begin(); tray_it != (*it)["tray"].end(); tray_it++)
                        {
                            if (!tray_it->contains("id")) continue;
                            std::string tray_id = (*tray_it)["id"].get<std::string>();
                            tray_id_set.erase(tray_id);
                            // compare tray_list
                            DevAmsTray* curr_tray = nullptr;
                            auto tray_iter = curr_ams->GetTrays().find(tray_id);
                            if (tray_iter == curr_ams->GetTrays().end())
                            {
                                DevAmsTray* new_tray = new DevAmsTray(tray_id);
                                curr_ams->m_trays.insert(std::make_pair(tray_id, new_tray));
                                curr_tray = new_tray;
                            }
                            else
                            {
                                curr_tray = tray_iter->second;
                            }
                            if (!curr_tray) continue;

                            if (curr_tray->hold_count > 0)
                            {
                                curr_tray->hold_count--;
                                continue;
                            }

                            curr_tray->id = (*tray_it)["id"].get<std::string>();
                            if (tray_it->contains("tag_uid"))
                                curr_tray->tag_uid = (*tray_it)["tag_uid"].get<std::string>();
                            else
                                curr_tray->tag_uid = "0";
                            if (tray_it->contains("tray_info_idx") && tray_it->contains("tray_type"))
                            {
                                curr_tray->setting_id = (*tray_it)["tray_info_idx"].get<std::string>();
                                //std::string type            = (*tray_it)["tray_type"].get<std::string>();
                                std::string type = MachineObject::setting_id_to_type(curr_tray->setting_id, (*tray_it)["tray_type"].get<std::string>());
                                // curr_tray->setting_id is our OF id; GFS00/GFS01 are the printer's own support-filament ids.
                                auto* agent = wxTheApp != nullptr ? GUI::wxGetApp().getAgent() : nullptr;
                                const std::string printer_filament_id = agent ? agent->from_orca_filament_id(curr_tray->setting_id) : curr_tray->setting_id;
                                if (printer_filament_id == "GFS00")
                                {
                                    curr_tray->m_fila_type = "PLA-S";
                                }
                                else if (printer_filament_id == "GFS01")
                                {
                                    curr_tray->m_fila_type = "PA-S";
                                }
                                else
                                {
                                    curr_tray->m_fila_type = type;
                                }
                            }
                            else
                            {
                                curr_tray->setting_id = "";
                                curr_tray->m_fila_type = "";
                            }
                            if (tray_it->contains("tray_sub_brands"))
                                curr_tray->sub_brands = (*tray_it)["tray_sub_brands"].get<std::string>();
                            else
                                curr_tray->sub_brands = "";
                            if (tray_it->contains("tray_weight"))
                                curr_tray->weight = (*tray_it)["tray_weight"].get<std::string>();
                            else
                                curr_tray->weight = "";
                            if (tray_it->contains("tray_diameter"))
                                curr_tray->diameter = (*tray_it)["tray_diameter"].get<std::string>();
                            else
                                curr_tray->diameter = "";
                            if (tray_it->contains("tray_temp"))
                                curr_tray->temp = (*tray_it)["tray_temp"].get<std::string>();
                            else
                                curr_tray->temp = "";
                            if (tray_it->contains("tray_time"))
                                curr_tray->time = (*tray_it)["tray_time"].get<std::string>();
                            else
                                curr_tray->time = "";
                            if (tray_it->contains("bed_temp_type"))
                                curr_tray->bed_temp_type = (*tray_it)["bed_temp_type"].get<std::string>();
                            else
                                curr_tray->bed_temp_type = "";
                            if (tray_it->contains("bed_temp"))
                                curr_tray->bed_temp = (*tray_it)["bed_temp"].get<std::string>();
                            else
                                curr_tray->bed_temp = "";
                            if (tray_it->contains("tray_color"))
                            {
                                auto color = (*tray_it)["tray_color"].get<std::string>();
                                curr_tray->UpdateColorFromStr(color);
                            }
                            else
                            {
                                curr_tray->color = "";
                            }
                            if (tray_it->contains("nozzle_temp_max"))
                            {
                                curr_tray->nozzle_temp_max = (*tray_it)["nozzle_temp_max"].get<std::string>();
                            }
                            else
                                curr_tray->nozzle_temp_max = "";
                            if (tray_it->contains("nozzle_temp_min"))
                                curr_tray->nozzle_temp_min = (*tray_it)["nozzle_temp_min"].get<std::string>();
                            else
                                curr_tray->nozzle_temp_min = "";
                            if (tray_it->contains("xcam_info"))
                                curr_tray->xcam_info = (*tray_it)["xcam_info"].get<std::string>();
                            else
                                curr_tray->xcam_info = "";
                            if (tray_it->contains("tray_uuid"))
                                curr_tray->uuid = (*tray_it)["tray_uuid"].get<std::string>();
                            else
                                curr_tray->uuid = "0";

                            if (tray_it->contains("ctype"))
                                curr_tray->ctype = (*tray_it)["ctype"].get<int>();
                            else
                                curr_tray->ctype = 0;
                            curr_tray->cols.clear();
                            if (tray_it->contains("cols"))
                            {
                                if ((*tray_it)["cols"].is_array())
                                {
                                    for (auto it = (*tray_it)["cols"].begin(); it != (*tray_it)["cols"].end(); it++)
                                    {
                                        curr_tray->cols.push_back(it.value().get<std::string>());
                                    }
                                }
                            }

                            if (tray_it->contains("remain"))
                            {
                                curr_tray->remain = (*tray_it)["remain"].get<int>();
                            }
                            else
                            {
                                curr_tray->remain = -1;
                            }
                            curr_tray->UpdateEmptyState(tray_it->contains("tray_info_idx") && tray_it->contains("tray_type"),
                                                        obj->printer_agent_id == ORCA_PRINTER_AGENT_ID);
                            // The tray objects are reused across status updates. Reset this
                            // state when a previously empty slot receives a filament again.
                            curr_tray->is_slot_placeholder = tray_it->contains("tray_slot_placeholder");
                            int ams_id_int = 0;
                            int tray_id_int = 0;
                            try
                            {
                                if (!ams_id.empty() && !curr_tray->id.empty())
                                {
                                    ams_id_int = atoi(ams_id.c_str());
                                    tray_id_int = atoi(curr_tray->id.c_str());

                                    if (type_id < 4)
                                    {
                                        if (is_bbl_vendor)
                                        {
                                            curr_tray->is_exists = (obj->tray_exist_bits & (1LL << (ams_id_int * 4 + tray_id_int))) != 0 ? true : false;
                                        }
                                        else
                                        {
                                            // A generic unit is not four slots wide, so its trays carry a
                                            // cumulative lane index across units instead of ams_id*4+tray_id.
                                            const int tray_bit = generic_tray_base + tray_id_int;
                                            curr_tray->is_exists = tray_bit >= 0 && tray_bit < 32 &&
                                                                   (obj->tray_exist_bits & (1UL << tray_bit)) != 0;
                                        }
                                    }
                                    else if (type_id == DevAms::AMS_LITE_MIXED)
                                    {
                                        // Mixed AMS-Lite (A2L / N9) trays occupy tray-exist bits 24..27.
                                        curr_tray->is_exists = DevUtil::get_flag_bits(obj->tray_exist_bits, AMS_LITE_MIXED_TRAY_INDEX_OFFSET + tray_id_int);
                                    }
                                    else if (type_id == DevAms::ZMULTI_A || type_id == DevAms::ZMULTI_B)
                                    {
                                        // Rack AMS: bit 28+slot (AMS-3H) / 37+slot (AMS-3P), Bambu Studio DevAms::GetTrayId.
                                        curr_tray->is_exists = DevUtil::get_flag_bits(obj->tray_exist_bits, curr_ams->GetTrayId(tray_id_int));
                                    }
                                    else
                                    {
                                        curr_tray->is_exists = DevUtil::get_flag_bits(obj->tray_exist_bits, 16 + (ams_id_int - 128));
                                    }

                                }
                            }
                            catch (...)
                            {
                            }
                            if (tray_it->contains("setting_id"))
                            {
                                curr_tray->filament_setting_id = (*tray_it)["setting_id"].get<std::string>();
                            }
                            auto curr_time = std::chrono::system_clock::now();
                            auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - obj->extrusion_cali_set_hold_start);
                            if (diff.count() > HOLD_TIMEOUT || diff.count() < 0
                                || ams_id_int != (obj->extrusion_cali_set_tray_id / 4)
                                || tray_id_int != (obj->extrusion_cali_set_tray_id % 4))
                            {
                                if (tray_it->contains("k"))
                                {
                                    curr_tray->k = (*tray_it)["k"].get<float>();
                                }
                                if (tray_it->contains("n"))
                                {
                                    curr_tray->n = (*tray_it)["n"].get<float>();
                                }
                            }

                            std::string temp = tray_it->dump();

                            if (tray_it->contains("cali_idx"))
                            {
                                curr_tray->cali_idx = (*tray_it)["cali_idx"].get<int>();
                            }
                        }
                        // remove not in trayList
                        for (auto tray_it = tray_id_set.begin(); tray_it != tray_id_set.end(); tray_it++)
                        {
                            std::string tray_id = *tray_it;
                            auto tray = curr_ams->GetTrays().find(tray_id);
                            if (tray != curr_ams->GetTrays().end())
                            {
                                curr_ams->m_trays.erase(tray_id);
                                BOOST_LOG_TRIVIAL(trace) << "parse_json: remove ams_id=" << ams_id << ", tray_id=" << tray_id;
                            }
                        }
                    }
                    if (!is_bbl_vendor && it->contains("tray") && (*it)["tray"].is_array()) {
                        generic_tray_base += static_cast<int>((*it)["tray"].size());
                    }
                }
                // remove not in amsList
                for (auto it = ams_id_set.begin(); it != ams_id_set.end(); it++)
                {
                    std::string ams_id = *it;
                    auto ams = system->amsList.find(ams_id);
                    if (ams != system->amsList.end())
                    {
                        BOOST_LOG_TRIVIAL(trace) << "parse_json: remove ams_id=" << ams_id;
                        system->amsList.erase(ams_id);
                    }
                }
            }
        }
    }

    // Give every live device extruder an external virtual tray slot (non-Bambu) so a plugin agent
    // that reaches the model only through this parser also gets the shared external-slot topology.
    if (obj)
        obj->ensure_external_virtual_tray_slots();

    // Diagnostic: summarize the AMS state this production parse produced, so the agent boundary
    // (submit_ams_payload) box/tray counts can be correlated with what actually landed in the model.
    if (obj && system) {
        size_t parsed_trays = 0;
        for (const auto& kv : system->amsList)
            parsed_trays += kv.second->GetTrays().size();
        BOOST_LOG_TRIVIAL(info) << "DevFilaSystemParser::ParseV1_0: parsed units " << system->amsList.size()
                                << " trays " << parsed_trays;
    }
}

// An OPCP printer lists the units and trays present now in ams and describes each unit in its
// manifest's topology, linked by ams_id; it sends no masks and no packed unit info (OPCP 06, Units).
// A unit the topology lists and ams does not is absent now.
void DevFilaSystemParser::ParseOpcp(const json& jj, MachineObject* obj, DevFilaSystem* system, bool key_field_only)
{
    auto remove_unit = [system](const std::string& ams_id) {
        BOOST_LOG_TRIVIAL(trace) << "parse_opcp_json: remove ams_id=" << ams_id;
        system->amsList.erase(ams_id);
    };

    const auto ams_group_it   = jj.find("ams");
    const bool has_slot_group = ams_group_it != jj.end() && ams_group_it->is_object() && ams_group_it->contains("ams") &&
                                (*ams_group_it)["ams"].is_array();
    if (!has_slot_group) {
        if (!key_field_only) {
            // No unit is listed now: the printer really reports none (a diff that omitted the slot
            // group was merged with the old report). Follow the removal below for every unit.
            std::vector<std::string> ams_ids;
            ams_ids.reserve(system->amsList.size());
            for (const auto& entry : system->amsList)
                ams_ids.push_back(entry.first);
            for (const std::string& ams_id : ams_ids)
                remove_unit(ams_id);
        }
    } else {
        const json& ams_json = *ams_group_it;
        if (ams_json.contains("cali_stat"))
            system->m_ams_cali_stat = ams_json["cali_stat"].get<int>();

        if (!key_field_only) {
            // The steps the printer runs for a filament change, in run order, each as its ams_status
            // sub code from 0x02 to 0x08, which the Device tab lists (OPCP 06, The ams object). An
            // entry that is not such a code is left out; the rest of the slot group still reads.
            system->m_filament_change_steps.clear();
            if (const auto cfs_it = ams_json.find("cfs"); cfs_it != ams_json.end() && cfs_it->is_array())
                for (const json& step : *cfs_it)
                    if (step.is_number_integer() && step.get<int>() >= 0x02 && step.get<int>() <= 0x08)
                        system->m_filament_change_steps.push_back(static_cast<DevFilamentStep>(step.get<int>()));

            if (ams_json.contains("version") && ams_json["version"].is_number())
                obj->ams_version = ams_json["version"].get<int>();

            if (time(nullptr) - obj->ams_user_setting_start > HOLD_TIME_3SEC) {
                if (ams_json.contains("insert_flag"))
                    system->m_ams_system_setting.SetDetectOnInsertEnabled(ams_json["insert_flag"].get<bool>());
                if (ams_json.contains("power_on_flag"))
                    system->m_ams_system_setting.SetDetectOnPowerupEnabled(ams_json["power_on_flag"].get<bool>());
                if (ams_json.contains("calibrate_remain_flag"))
                    system->m_ams_system_setting.SetDetectRemainEnabled(ams_json["calibrate_remain_flag"].get<bool>());
            }

            std::set<std::string> ams_id_set;
            for (const auto& [id, unit] : system->amsList)
                ams_id_set.insert(id);

            for (const json& unit_json : ams_json["ams"]) {
                if (!unit_json.contains("id"))
                    continue;
                const std::string ams_id = unit_json["id"].get<std::string>();

                int ams_id_int = -1;
                try { ams_id_int = std::stoi(ams_id); } catch (...) {}
                // A unit the held topology does not describe, as between connecting and the manifest
                // reply, shows without its details and bound to no tool until a manifest describes it;
                // the agent asks for one (OPCP 06, Topology changes).
                const DevTopologyUnit* unit = system->GetTopologyUnit(ams_id_int);

                // A unit reaches the tools its topology entry names. A switched unit names the tool it
                // is routed to now.
                std::set<int> binded_extruder_set;
                if (unit) {
                    binded_extruder_set.insert(unit->feeds.begin(), unit->feeds.end());
                    binded_extruder_set.insert(unit->lane_feeds.begin(), unit->lane_feeds.end());
                }
                std::optional<int> routed_tool;
                if (const auto tool_now_it = unit_json.find("tool_now"); tool_now_it != unit_json.end() && tool_now_it->is_number_integer())
                    routed_tool = tool_now_it->get<int>();
                int extruder_id = MAIN_EXTRUDER_ID;
                if (routed_tool && binded_extruder_set.count(*routed_tool) != 0)
                    extruder_id = *routed_tool;
                else if (!binded_extruder_set.empty())
                    extruder_id = *binded_extruder_set.begin();

                ams_id_set.erase(ams_id);
                DevAms* curr_ams = nullptr;
                auto    ams_it   = system->amsList.find(ams_id);
                if (ams_it == system->amsList.end()) {
                    curr_ams = new DevAms(ams_id, extruder_id, DevAms::AMS);
                    system->amsList.insert(std::make_pair(ams_id, curr_ams));
                } else {
                    curr_ams          = ams_it->second;
                    curr_ams->m_ext_id = extruder_id;
                }

                // A topology entry with another serial under this id describes another unit (OPCP 06,
                // Units), so nothing kept for the one before carries over: a slot the user just set
                // stops holding its setting against the new unit's reports.
                const std::string serial = unit ? unit->sn : std::string();
                if (serial != curr_ams->m_serial)
                    for (auto& [tray_id, tray] : curr_ams->m_trays)
                        tray->hold_count = 0;
                curr_ams->m_serial = serial;

                curr_ams->SetAmsType(DevAms::AMS);
                curr_ams->m_display_name        = unit ? (!unit->unit_name.empty() ? unit->unit_name : unit->model) : std::string();
                curr_ams->m_lane_tools          = unit ? unit->lane_feeds : std::vector<int>{};
                curr_ams->m_lane_nozzles        = unit ? unit->lane_nozzles : std::vector<int>{};
                curr_ams->m_routed_tool         = routed_tool;
                curr_ams->m_exist               = true;
                curr_ams->m_binded_extruder_set = binded_extruder_set;
                curr_ams->m_binded_switcher_pos.reset();

                if (unit_json.contains("temp")) {
                    try {
                        curr_ams->m_current_temperature = DevUtil::string_to_float(unit_json["temp"].get<std::string>());
                    } catch (...) {
                        curr_ams->m_current_temperature = INVALID_AMS_TEMPERATURE;
                    }
                }
                if (unit_json.contains("humidity")) {
                    try {
                        curr_ams->m_humidity_level = atoi(unit_json["humidity"].get<std::string>().c_str());
                    } catch (...) {}
                }
                if (unit_json.contains("humidity_raw")) {
                    try {
                        curr_ams->m_humidity_percent = atoi(unit_json["humidity_raw"].get<std::string>().c_str());
                    } catch (...) {}
                }
                ParseOpcpDrying(unit_json, curr_ams);
                curr_ams->m_opcp_dry_range = unit && unit->dryer ?
                                                 std::make_optional(std::make_pair(unit->dry_temp_min, unit->dry_temp_max)) :
                                                 std::nullopt;
                if (curr_ams->m_opcp_dry_range.has_value() || curr_ams->m_dry_status.has_value())
                    curr_ams->m_zones.clear();

                if (unit_json.contains("tray"))
                    ParseOpcpTrays(unit_json["tray"], obj, curr_ams, ams_id, unit ? unit->lane_count : 64);
            }

            for (const std::string& ams_id : ams_id_set)
                remove_unit(ams_id);
        }
    }

    // Give every tool's spool holder a slot even before the printer reports one.
    if (obj)
        obj->ensure_external_virtual_tray_slots();
}

// A unit's drying (OPCP 06, print.ams_filament_drying). The slot group comes whole, so a field it
// leaves out has nothing to report: no minutes left, no step, no drying set, no reason it cannot dry.
void DevFilaSystemParser::ParseOpcpDrying(const json& unit_json, DevAms* curr_ams)
{
    auto integer = [&unit_json](const char* key) -> std::optional<int> {
        const auto it = unit_json.find(key);
        return it != unit_json.end() && it->is_number_integer() ? std::make_optional(it->get<int>()) : std::nullopt;
    };
    curr_ams->m_left_dry_time = integer("dry_time").value_or(0);

    const std::optional<int> status = integer("dry_status");
    curr_ams->m_dry_status          = status ? std::make_optional(static_cast<DevAms::DryStatus>(*status)) : std::nullopt;
    curr_ams->m_dry_sub_status      = status ? std::make_optional(static_cast<DevAms::DrySubStatus>(integer("dry_sub_status").value_or(0))) :
                                               std::nullopt;

    curr_ams->m_dry_settings.reset();
    if (const auto setting_it = unit_json.find("dry_setting"); setting_it != unit_json.end() && setting_it->is_object()) {
        DevAms::DrySettings settings;
        DevJsonValParser::ParseVal(*setting_it, "dry_filament", settings.dry_filament);
        DevJsonValParser::ParseVal(*setting_it, "dry_temperature", settings.dry_temp);
        DevJsonValParser::ParseVal(*setting_it, "dry_duration", settings.dry_hour);
        curr_ams->m_dry_settings = settings;
    }

    std::vector<DevAms::CannotDryReason> reasons;
    if (const auto reasons_it = unit_json.find("dry_sf_reason"); reasons_it != unit_json.end() && reasons_it->is_array())
        for (const json& reason : *reasons_it)
            if (reason.is_number_integer())
                reasons.push_back(static_cast<DevAms::CannotDryReason>(reason.get<int>()));
    curr_ams->m_dry_cannot_reasons = std::move(reasons);
}

// A unit's trays: each slot status lists is present, and its id names one of the unit's
// `lane_count` lanes (OPCP 06, The ams object).
void DevFilaSystemParser::ParseOpcpTrays(const json& trays_json, MachineObject* obj, DevAms* curr_ams, const std::string& ams_id, int lane_count)
{
    std::set<std::string> tray_id_set;
    for (const auto& [id, tray] : curr_ams->GetTrays())
        tray_id_set.insert(id);

    for (const json& tray_json : trays_json) {
        if (!tray_json.contains("id"))
            continue;
        const std::string tray_id = tray_json["id"].get<std::string>();
        int               slot    = -1;
        try { slot = std::stoi(tray_id); } catch (...) {}
        if (slot < 0 || slot >= lane_count)
            continue;
        tray_id_set.erase(tray_id);

        DevAmsTray* curr_tray = nullptr;
        auto        tray_iter = curr_ams->GetTrays().find(tray_id);
        if (tray_iter == curr_ams->GetTrays().end()) {
            curr_tray = new DevAmsTray(tray_id);
            curr_ams->m_trays.insert(std::make_pair(tray_id, curr_tray));
        } else {
            curr_tray = tray_iter->second;
        }
        // A slot the user just set keeps its new setting for a few reports.
        if (curr_tray->hold_count > 0) {
            curr_tray->hold_count--;
            continue;
        }

        const auto string_or = [&tray_json](const char* key, const char* fallback) {
            return tray_json.contains(key) ? tray_json[key].get<std::string>() : std::string(fallback);
        };
        curr_tray->id      = tray_id;
        curr_tray->tag_uid = string_or("tag_uid", "0");
        const bool configured = tray_json.contains("tray_info_idx") && tray_json.contains("tray_type");
        if (configured) {
            curr_tray->setting_id = tray_json["tray_info_idx"].get<std::string>();
            const std::string type = MachineObject::setting_id_to_type(curr_tray->setting_id, tray_json["tray_type"].get<std::string>());
            // setting_id is the Orca filament id; GFS00 and GFS01 are the printer's own support filaments.
            auto* agent = wxTheApp != nullptr ? GUI::wxGetApp().getAgent() : nullptr;
            const std::string printer_filament_id = agent ? agent->from_orca_filament_id(curr_tray->setting_id) : curr_tray->setting_id;
            if (printer_filament_id == "GFS00")
                curr_tray->m_fila_type = "PLA-S";
            else if (printer_filament_id == "GFS01")
                curr_tray->m_fila_type = "PA-S";
            else
                curr_tray->m_fila_type = type;
        } else {
            curr_tray->setting_id  = "";
            curr_tray->m_fila_type = "";
        }
        curr_tray->sub_brands    = string_or("tray_sub_brands", "");
        curr_tray->weight        = string_or("tray_weight", "");
        curr_tray->diameter      = string_or("tray_diameter", "");
        curr_tray->temp          = string_or("tray_temp", "");
        curr_tray->time          = string_or("tray_time", "");
        curr_tray->bed_temp_type = string_or("bed_temp_type", "");
        curr_tray->bed_temp      = string_or("bed_temp", "");
        if (tray_json.contains("tray_color"))
            curr_tray->UpdateColorFromStr(tray_json["tray_color"].get<std::string>());
        else
            curr_tray->color = "";
        curr_tray->nozzle_temp_max = string_or("nozzle_temp_max", "");
        curr_tray->nozzle_temp_min = string_or("nozzle_temp_min", "");
        curr_tray->xcam_info       = string_or("xcam_info", "");
        curr_tray->uuid            = string_or("tray_uuid", "0");
        curr_tray->ctype           = tray_json.contains("ctype") ? tray_json["ctype"].get<int>() : 0;
        curr_tray->cols.clear();
        if (tray_json.contains("cols") && tray_json["cols"].is_array())
            for (const json& col : tray_json["cols"])
                curr_tray->cols.push_back(col.get<std::string>());
        curr_tray->remain = tray_json.contains("remain") ? tray_json["remain"].get<int>() : -1;
        curr_tray->UpdateEmptyState(configured, obj->printer_agent_id == ORCA_PRINTER_AGENT_ID);
        // The tray objects are reused across reports, so a slot that held a placeholder and now has
        // filament again drops the mark.
        curr_tray->is_slot_placeholder = tray_json.contains("tray_slot_placeholder");
        // A tray status lists is present.
        curr_tray->is_exists = true;
        if (tray_json.contains("setting_id"))
            curr_tray->filament_setting_id = tray_json["setting_id"].get<std::string>();
        const auto rfid_it    = tray_json.find("rfid_state");
        curr_tray->rfid_state = rfid_it != tray_json.end() && rfid_it->is_string() ? rfid_it->get<std::string>() : std::string();

        // The slot's pressure-advance values as the printer reports them: an OPCP client changes them
        // only through the printer's table, so nothing it set waits to be applied here.
        if (tray_json.contains("k"))
            curr_tray->k = tray_json["k"].get<float>();
        if (tray_json.contains("n"))
            curr_tray->n = tray_json["n"].get<float>();
        if (tray_json.contains("cali_idx"))
            curr_tray->cali_idx = tray_json["cali_idx"].get<int>();
    }

    for (const std::string& tray_id : tray_id_set) {
        curr_ams->m_trays.erase(tray_id);
        BOOST_LOG_TRIVIAL(trace) << "parse_opcp_json: remove ams_id=" << ams_id << ", tray_id=" << tray_id;
    }
}

static DevAms::AmsType ams_type_from_string(const std::string& s)
{
    if (s == "ams_lite" || s == "ams-lite") return DevAms::AMS_LITE;
    if (s == "n3f")                          return DevAms::N3F;
    if (s == "n3s")                          return DevAms::N3S;
    return DevAms::AMS; // default
}

void grow_virtual_tray_slots(std::vector<DevAmsTray>& slots, std::size_t tray_id)
{
    // Address a slot by its virtual tray id, never by a raw vector index: the slot for `tray_id`
    // lives at index VIRTUAL_TRAY_MAIN_ID - tray_id and placeholder entries carry
    // id = VIRTUAL_TRAY_MAIN_ID - index. Append-only, so a slot that already holds reported
    // metadata keeps it and a sparse/out-of-order report cannot shift the id <-> extruder mapping.
    if (tray_id > static_cast<std::size_t>(VIRTUAL_TRAY_MAIN_ID))
        return;
    const std::size_t slot_index = static_cast<std::size_t>(VIRTUAL_TRAY_MAIN_ID) - tray_id;
    while (slots.size() <= slot_index) {
        slots.emplace_back(std::to_string(VIRTUAL_TRAY_MAIN_ID - static_cast<int>(slots.size())));
        // A filler only makes the slot addressable; it is topology, not a reported spool. Callers
        // overwrite the target entry with reported metadata, which clears this marker.
        slots.back().is_slot_placeholder = true;
    }
}

void DevFilaSystemParser::ParseAgentFilament(const json& data, MachineObject* obj, DevFilaSystem* system)
{
    if (!system || !data.is_object())
        return;

    // --- AMS units ---
    if (data.contains("units") && data["units"].is_array())
    {
        std::set<std::string> seen_units;

        for (const auto& u : data["units"])
        {
            if (!u.is_object() || !u.contains("id"))
                continue;
            const std::string ams_id = u.value("id", std::string());
            if (ams_id.empty())
                continue;
            seen_units.insert(ams_id);

            const int             ext_id = u.value("extruder", MAIN_EXTRUDER_ID);
            const DevAms::AmsType type   = ams_type_from_string(u.value("type", std::string("ams")));

            DevAms* ams = nullptr;
            auto    it  = system->amsList.find(ams_id);
            if (it == system->amsList.end())
            {
                ams = new DevAms(ams_id, ext_id, type);
                system->amsList.insert(std::make_pair(ams_id, ams));
            }
            else
            {
                ams           = it->second;
                ams->m_ext_id = ext_id;
                ams->SetAmsType(type);
            }

            ams->m_exist               = true;
            ams->m_binded_extruder_set = {ext_id};
            ams->m_binded_switcher_pos.reset();
            ams->m_current_temperature = u.value("temperature", (float) INVALID_AMS_TEMPERATURE);
            ams->m_humidity_percent    = u.value("humidity_percent", -1);
            ams->m_left_dry_time       = u.value("dry_time_min", 0);

            // --- slots / trays ---
            std::set<std::string> seen_slots;
            if (u.contains("slots") && u["slots"].is_array())
            {
                for (const auto& s : u["slots"])
                {
                    if (!s.is_object())
                        continue;
                    const std::string tray_id = std::to_string(s.value("index", -1));
                    seen_slots.insert(tray_id);

                    DevAmsTray* tray = nullptr;
                    auto        tit  = ams->m_trays.find(tray_id);
                    if (tit == ams->m_trays.end())
                    {
                        tray = new DevAmsTray(tray_id);
                        ams->m_trays.insert(std::make_pair(tray_id, tray));
                    }
                    else
                    {
                        tray = tit->second;
                    }

                    tray->is_exists       = s.value("loaded", false);
                    tray->m_fila_type     = s.value("material", std::string());
                    tray->setting_id      = s.value("preset_id", std::string());
                    tray->UpdateColorFromStr(s.value("color", std::string()));
                    tray->nozzle_temp_min = std::to_string(s.value("nozzle_temp_min", 0));
                    tray->nozzle_temp_max = std::to_string(s.value("nozzle_temp_max", 0));
                    tray->remain          = s.value("remain_percent", -1);
                    tray->k               = s.value("k", 0.0f);
                    if (s.contains("diameter_mm") && s["diameter_mm"].is_number())
                        tray->diameter = std::to_string(s["diameter_mm"].get<double>());
                    if (s.contains("weight_g") && s["weight_g"].is_number())
                        tray->weight = std::to_string(s["weight_g"].get<int>());

                    tray->cols.clear();
                    if (s.contains("colors") && s["colors"].is_array())
                    {
                        for (const auto& c : s["colors"])
                            if (c.is_string())
                                tray->cols.push_back(c.get<std::string>());
                    }
                    tray->ctype = tray->cols.size() > 1 ? 1 : 0;
                }
            }

            // prune trays no longer reported
            for (auto tit = ams->m_trays.begin(); tit != ams->m_trays.end();)
            {
                if (seen_slots.count(tit->first) == 0)
                {
                    delete tit->second;
                    tit = ams->m_trays.erase(tit);
                }
                else
                {
                    ++tit;
                }
            }
        }

        // prune units no longer reported
        for (auto it = system->amsList.begin(); it != system->amsList.end();)
        {
            if (seen_units.count(it->first) == 0)
            {
                delete it->second;
                it = system->amsList.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    // --- external / direct spools -> obj->vt_slot ---
    // Keep one virtual slot per extruder. The legacy two-extruder mapping uses
    // 255 for extruder 0 and 254 for extruder 1; continue that sequence for
    // additional extruders (253, 252, ...).
    if (obj && data.contains("external") && data["external"].is_array())
    {
        std::map<int, DevAmsTray> external_slots;
        for (const auto& e : data["external"])
        {
            if (!e.is_object())
                continue;
            const int  ext   = e.value("extruder", MAIN_EXTRUDER_ID);
            if (ext < MAIN_EXTRUDER_ID || ext >= VIRTUAL_TRAY_MAIN_ID)
                continue;

            const int  vt_id = VIRTUAL_TRAY_MAIN_ID - ext;
            DevAmsTray tray(std::to_string(vt_id));
            tray.is_exists       = e.value("loaded", false);
            tray.m_fila_type     = e.value("material", std::string());
            tray.setting_id      = e.value("preset_id", std::string());
            tray.UpdateColorFromStr(e.value("color", std::string()));
            tray.nozzle_temp_min = std::to_string(e.value("nozzle_temp_min", 0));
            tray.nozzle_temp_max = std::to_string(e.value("nozzle_temp_max", 0));
            tray.remain          = e.value("remain_percent", -1);
            external_slots.insert_or_assign(ext, std::move(tray));
        }

        // Place each reported spool at its own index (VIRTUAL_TRAY_MAIN_ID - extruder_id) instead of
        // appending in report order: a sparse or out-of-order report must not compact the vector and
        // shift the slot -> extruder association.
        obj->vt_slot.clear();
        for (const auto& entry : external_slots)
        {
            // entry.first is the extruder id; its virtual tray id is VIRTUAL_TRAY_MAIN_ID - extruder_id
            // and the slot lives at vector index extruder_id (the id <-> index mapping grow applies).
            grow_virtual_tray_slots(obj->vt_slot, static_cast<std::size_t>(VIRTUAL_TRAY_MAIN_ID - entry.first));
            obj->vt_slot[entry.first] = entry.second;
        }
    }

    // Fill any extruder still missing a slot so the model always has one external slot per live
    // extruder, even when the agent reported no external data at all. Preserves reported metadata.
    if (obj)
        obj->ensure_external_virtual_tray_slots();
}

const DevAms::DevAmsZone* DevAms::FindZoneBySlot(int slot_id) const
{
    for (const auto& [id, zone] : m_zones) {
        if (zone.zone_slots.count(slot_id)) { return &zone; }
    }
    return nullptr;
}

const DevAms::DevAmsZone* DevAms::FindDryZone() const
{
    for (const auto& [id, zone] : m_zones) {
        if (zone.SupportDrying()) { return &zone; }
    }
    return nullptr;
}

const DevAms::DevAmsZone* DevAms::FindEnvZone() const
{
    for (const auto& [id, zone] : m_zones) {
        if (!zone.SupportDrying()) { return &zone; }
    }
    return nullptr;
}

}
