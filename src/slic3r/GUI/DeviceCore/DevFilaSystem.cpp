#include <algorithm>
#include <array>
#include <cstddef>
#include <cassert>
#include <cctype>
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
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include <set>
#include <utility>
#include "DevFilaSystem.h"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"
#include "DevNozzleSystem.h" // DevNozzle / DevNozzleSystem for GetNozzleFlowStringByAmsId

// TODO: remove this include
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include "DevUtil.h"
#include "DevUtilBackend.h"
#include "DevSelectedPreset.h"
#include "slic3r/GUI/DeviceCore/DevFilaAmsSetting.h"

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
    // The printer sends "RRGGBBAA"; colours picked in the send dialog are stored as "#RRGGBBAA".
    const size_t       skip = (!color.empty() && color[0] == '#') ? 1 : 0;
    const char *       c    = color.data() + skip;
    if (color.size() - skip == 8) {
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
    is_remain_measured  = false;
}


bool DevAmsTray::is_tray_info_ready() const
{
    if (color.empty()) return false;
    if (m_fila_type.empty()) return false;
    //if (setting_id.empty()) return false;
    return true;
}

bool DevAmsTray::is_remain_known() const
{
    return (is_remain_measured || DevFilaSystem::IsBBL_Filament(tag_uid)) && remain >= 0 && remain <= 100;
}

bool DevAmsTray::is_unset_third_filament() const
{
    if (this->is_bbl) return false;
    return (color.empty() || m_fila_type.empty());
}

bool DevAmsTray::keeps_project_filament(bool is_bbl_vendor) const
{
    // OPCP marks no real slot as a placeholder, so outside Bambu a slot naming neither material nor preset is one.
    return is_slot_placeholder || (!is_bbl_vendor && setting_id.empty() && m_fila_type.empty());
}

void DevAmsTray::write_sync_flags(DynamicPrintConfig& slot_config, bool is_bbl_vendor) const
{
    slot_config.set_key_value("filament_exist", new ConfigOptionBools{has_spool()});
    slot_config.set_key_value("filament_slot_placeholder", new ConfigOptionBools{keeps_project_filament(is_bbl_vendor)});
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

int DevAms::GetTrayId(int slot_id) const
{
    int ams_id = 0;
    try {
        ams_id = std::stoi(m_ams_id);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "invalid ams_id " << m_ams_id << ", error: " << e.what();
        return -1;
    }
    if (m_ams_type == AMS || m_ams_type == AMS_LITE || m_ams_type == N3F)
        return ams_id * 4 + slot_id;
    else if (m_ams_type == N3S)
        return 16 + (ams_id - 128) + slot_id;
    else if (m_ams_type == ZMULTI_A)
        return 28 + slot_id;
    else if (m_ams_type == ZMULTI_B)
        return 37 + slot_id;
    return -1;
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
    // A unit dries when its manifest's topology entry gives it a dryer and the manifest reports
    // support_remote_dry (OPCP 06, print.ams_filament_drying), while the agent takes the command.
    return obj && obj->is_support_remote_dry && m_opcp_dry_range.has_value() &&
           obj->printer_supports_command("print.ams_filament_drying");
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
    if (!m_dry_status || !IsSupportRemoteDry(obj))
        return false;
    return *m_dry_status == DryStatus::Checking || *m_dry_status == DryStatus::Drying || *m_dry_status == DryStatus::Error;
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
    if (m_owner && !m_owner->is_multi_extruders()) {
        // A topology that names more than one tool describes a multi-tool printer even before
        // its extruder status has set the extruder count.
        std::set<int> tools;
        for (const auto& entry : GetTopologyUnits())
            tools.insert(entry.second.feeds.begin(), entry.second.feeds.end());
        if (tools.size() <= 1)
            return MAIN_EXTRUDER_ID;
    }

    if (GetOwner()) {
        for (const auto& tray : GetOwner()->vt_slot) {
            if (tray.id == ams_id)
                return VIRTUAL_TRAY_MAIN_ID - std::stoi(ams_id);
        }
    }

    if (devPrinterUtil::IsVirtualSlot(ams_id)) {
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
    // The printer's virtual slots all come from the reported list.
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

    for (auto& [ams_id, ams_item] : GetAmsList()) {
        for (auto &[slot_id, slot_item] : ams_item->GetTrays()) {
            if (ams_item && slot_item) {
                try {
                    int ams_id_int  = stoi(ams_id);
                    int slot_id_int = stoi(slot_id);
                    // A slot is named by its pair, never a flat index (OPCP 06, Slot identity).
                    const int tray_index = opcp_slot_key(ams_id_int, slot_id_int);
                    tray_id_map[tray_index] = {ams_id_int, slot_id_int};
                } catch(...) {
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << "invalid ams id: " << ams_id << " or slot id: " << slot_id;
                }
            }
        }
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

int DevFilaSystem::GetCalibrationTrayId(int ams_id, int slot_id)
{
    const int tray_id = GetTrayIdByAmsSlotId(ams_id, slot_id);
    // A result can arrive before the printer has reported its AMS units.
    return tray_id == -1 ? ams_id * 4 + slot_id : tray_id;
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

std::optional<std::vector<std::string>> DevFilaSystem::GetMappableExtSpoolIds() const
{
    if (!m_owner) return std::nullopt;

    std::vector<std::pair<int, std::string>> reported; // id, as the printer spells it
    bool                                     has_other = false;
    for (const auto& spool : m_owner->vt_slot) {
        int id = -1;
        try {
            id = std::stoi(spool.id);
        } catch (...) {
            continue;
        }
        if (id < 241 || id > VIRTUAL_TRAY_MAIN_ID)
            continue;
        has_other |= id != VIRTUAL_TRAY_MAIN_ID &&
                     id != VIRTUAL_TRAY_DEPUTY_ID;
        if (!spool.is_slot_placeholder)
            reported.emplace_back(id, spool.id);
    }
    // On a direct-connected rack, keep the spools a hotend is fed from, by the feed the printer reports for it. A
    // rack with two hotends reports only 255 and 254, and still needs this: the old slots hide 254 on one extruder.
    const DevNozzleSystem* nozzle_system = m_owner->GetNozzleSystem();
    const auto             rack          = nozzle_system ? nozzle_system->GetNozzleRack() : nullptr;
    const bool             direct_rack   = rack && rack->IsDirectConnectedRack();
    if (!has_other && !direct_rack) return std::nullopt;

    if (direct_rack) {
        std::set<int> fed;
        for (int addr = 0; addr < rack->GetTotalRackNozzleCount(); ++addr) {
            const std::optional<DevNozzle> nozzle = nozzle_system->GetNozzleByAddrId(addr);
            if (!nozzle) continue;
            const std::optional<DevAmsSlotId> slot = nozzle_system->GetBindAmsSlot(*nozzle);
            if (slot && m_owner->get_vt_slot(std::to_string(slot->first)) != nullptr) fed.insert(slot->first);
        }
        reported.erase(std::remove_if(reported.begin(), reported.end(), [&fed](const auto& r) { return fed.count(r.first) == 0; }),
                       reported.end());
    }

    std::sort(reported.begin(), reported.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::string> ids;
    for (const auto& [id, id_str] : reported)
        if (ids.empty() || ids.back() != id_str) ids.push_back(id_str);
    return ids;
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

// Canonical topology names a unit by its model; map the fixed Bambu model families back to the
// unit types the UI uses.
static DevAms::AmsType s_ams_type_from_opcp_unit(const DevTopologyUnit* unit)
{
    std::string model = unit ? unit->model : std::string();
    std::transform(model.begin(), model.end(), model.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto has = [&model](const char* text) { return model.find(text) != std::string::npos; };
    if (has("ams 2 pro") || has("ams 2pro") || has("ams2 pro") || has("ams2pro") || has("n3f"))
        return DevAms::N3F;
    if (has("ams ht") || has("ams-ht") || has("amsht") || has("n3s"))
        return DevAms::N3S;
    if (has("ams-3h") || has("ams 3h") || has("zmulti_a"))
        return DevAms::ZMULTI_A;
    if (has("ams-3p") || has("ams 3p") || has("zmulti_b"))
        return DevAms::ZMULTI_B;
    if (has("ams lite") || has("ams-lite") || has("amslite") || has("ams_f1"))
        return DevAms::AMS_LITE;
    return DevAms::AMS;
}

// An OPCP printer lists the units and trays present now in ams and describes each unit in its
// manifest's topology, linked by ams_id; it sends no masks and no packed unit info (OPCP 06, Units).
// A unit the topology lists and ams does not is absent now.
void DevFilaSystemParser::ParseOpcp(const json& jj, MachineObject* obj, DevFilaSystem* system, bool key_field_only,
                                    bool consume_tray_holds)
{
    auto remove_unit = [system](const std::string& ams_id) {
        BOOST_LOG_TRIVIAL(trace) << "parse_json: remove ams_id=" << ams_id;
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
            system->m_backup_groups.clear();
        }
    } else {
        const json& ams_json = *ams_group_it;
        if (ams_json.contains("cali_stat"))
            system->m_ams_cali_stat = ams_json["cali_stat"].get<int>();
        // Legacy additive masks: kept for readers outside the slot model, never for tray existence.
        if (obj) {
            if (ams_json.contains("ams_exist_bits"))
                DevJsonValParser::ParseLongLongVal(ams_json["ams_exist_bits"], obj->ams_exist_bits, 16);
            if (ams_json.contains("tray_exist_bits"))
                DevJsonValParser::ParseLongLongVal(ams_json["tray_exist_bits"], obj->tray_exist_bits, 16);
        }

        if (!key_field_only) {
            // backup_groups belongs to the whole slot group: a report that omits it, or a group it
            // leaves out, drops that candidate state. Parse before the units so the complete
            // present-slot list is available when consumers look groups up.
            system->m_backup_groups.clear();
            if (const auto backup_it = ams_json.find("backup_groups");
                backup_it != ams_json.end() && backup_it->is_array()) {
                for (const json& group : *backup_it) {
                    if (!group.is_object())
                        continue;
                    const int tool = group.contains("tool_id") ? OPCP::tool_index(group["tool_id"]) : -1;
                    const auto slots_it = group.find("slots");
                    if (tool < 0 || slots_it == group.end() || !slots_it->is_array())
                        continue;
                    std::vector<DevAmsSlotId> slots;
                    for (const json& slot : *slots_it) {
                        if (!slot.is_object())
                            continue;
                        const auto ams_it = slot.find("ams_id");
                        const auto slot_id_it = slot.find("slot_id");
                        if (ams_it == slot.end() || !ams_it->is_number_integer() ||
                            slot_id_it == slot.end() || !slot_id_it->is_number_integer())
                            continue;
                        const long long ams_id = ams_it->get<long long>();
                        const long long slot_id = slot_id_it->get<long long>();
                        if (ams_id < 0 || ams_id > 255 || slot_id < 0 || slot_id > 63)
                            continue;
                        if (ams_id >= 241 && slot_id != 0)
                            continue;
                        const DevAmsSlotId ref{static_cast<int>(ams_id), static_cast<int>(slot_id)};
                        if (std::find(slots.begin(), slots.end(), ref) == slots.end())
                            slots.push_back(ref);
                    }
                    if (slots.size() >= 2 && system->m_backup_groups.count(tool) == 0)
                        system->m_backup_groups.emplace(tool, std::move(slots));
                }
            }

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
                const DevAms::AmsType ams_type = s_ams_type_from_opcp_unit(unit);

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
                    curr_ams = new DevAms(ams_id, extruder_id, ams_type);
                    system->amsList.insert(std::make_pair(ams_id, curr_ams));
                } else {
                    curr_ams          = ams_it->second;
                    curr_ams->m_ext_id = extruder_id;
                    curr_ams->SetAmsType(ams_type);
                }

                // A topology entry with another serial under this id describes another unit (OPCP 06,
                // Units), so nothing kept for the one before carries over: a slot the user just set
                // stops holding its setting against the new unit's reports.
                const std::string serial = unit ? unit->sn : std::string();
                if (serial != curr_ams->m_serial)
                    for (auto& [tray_id, tray] : curr_ams->m_trays)
                        tray->hold_count = 0;
                curr_ams->m_serial = serial;

                curr_ams->m_rack_connected      = (ams_type == DevAms::ZMULTI_A || ams_type == DevAms::ZMULTI_B);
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

                // Per-zone environment and dryer status ("zone_info").
                if (const auto zones_it = unit_json.find("zone_info"); zones_it != unit_json.end()) {
                    curr_ams->m_zones.clear();
                    if (zones_it->is_array()) {
                        for (const auto& j_zone : *zones_it) {
                            DevAms::DevAmsZone zone;
                            DevJsonValParser::ParseVal(j_zone, "zone_id", zone.zone_id);
                            if (const auto slots_it = j_zone.find("zone_slots");
                                slots_it != j_zone.end() && slots_it->is_array()) {
                                for (const auto& j_slot : *slots_it) {
                                    try {
                                        if (j_slot.is_number_integer())
                                            zone.zone_slots.insert(j_slot.get<int>());
                                        else if (j_slot.is_string())
                                            zone.zone_slots.insert(std::stoi(j_slot.get<std::string>()));
                                    } catch (...) {}
                                }
                            }
                            if (const auto temp_it = j_zone.find("temp");
                                temp_it != j_zone.end() && temp_it->is_string()) {
                                try {
                                    zone.current_temperature = DevUtil::string_to_float(temp_it->get<std::string>());
                                } catch (...) { zone.current_temperature = INVALID_AMS_TEMPERATURE; }
                            }
                            if (const auto humidity_it = j_zone.find("humidity");
                                humidity_it != j_zone.end() && humidity_it->is_string())
                                zone.humidity_level = atoi(humidity_it->get<std::string>().c_str());
                            if (const auto humidity_raw_it = j_zone.find("humidity_raw");
                                humidity_raw_it != j_zone.end() && humidity_raw_it->is_string())
                                zone.humidity_percent = atoi(humidity_raw_it->get<std::string>().c_str());
                            DevJsonValParser::ParseVal(j_zone, "dry_time", zone.left_dry_time);
                            if (const auto info_it = j_zone.find("info");
                                info_it != j_zone.end() && info_it->is_string()) {
                                zone.info            = info_it->get<std::string>();
                                zone.dry_status      = (DevAms::DryStatus) DevUtil::get_flag_bits(zone.info, 4, 4);
                                zone.dry_fan1_status = (DevAms::DryFanStatus) DevUtil::get_flag_bits(zone.info, 18, 2);
                                zone.dry_fan2_status = (DevAms::DryFanStatus) DevUtil::get_flag_bits(zone.info, 20, 2);
                                zone.dry_sub_status  = (DevAms::DrySubStatus) DevUtil::get_flag_bits(zone.info, 22, 2);
                            }
                            if (const auto ds_it = j_zone.find("dry_setting"); ds_it != j_zone.end()) {
                                DevAms::DrySettings ds;
                                DevJsonValParser::ParseVal(*ds_it, "dry_filament", ds.dry_filament);
                                DevJsonValParser::ParseVal(*ds_it, "dry_temperature", ds.dry_temp);
                                DevJsonValParser::ParseVal(*ds_it, "dry_duration", ds.dry_hour);
                                zone.dry_settings = ds;
                            }
                            if (j_zone.contains("dry_sf_reason"))
                                zone.dry_cannot_reasons =
                                    DevJsonValParser::GetVal<std::vector<DevAms::CannotDryReason>>(j_zone, "dry_sf_reason");
                            curr_ams->m_zones[zone.zone_id] = zone;
                        }
                    }
                }

                if (unit_json.contains("tray"))
                    ParseOpcpTrays(unit_json["tray"], curr_ams, ams_id, unit ? unit->lane_count : 64,
                                   consume_tray_holds);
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
    curr_ams->m_left_dry_time = integer("dry_time");

    const std::optional<int> status = integer("dry_status");
    curr_ams->m_dry_status          = status ? std::make_optional(static_cast<DevAms::DryStatus>(*status)) : std::nullopt;
    curr_ams->m_dry_sub_status      = status ? std::make_optional(static_cast<DevAms::DrySubStatus>(integer("dry_sub_status").value_or(0))) :
                                               std::nullopt;

    // dry_fan1_on and dry_fan2_on say whether the unit's drying fans run (OPCP 06, Units).
    const auto fan = [&unit_json](const char* key) -> std::optional<DevAms::DryFanStatus> {
        const auto it = unit_json.find(key);
        if (it == unit_json.end() || !it->is_boolean())
            return std::nullopt;
        return it->get<bool>() ? DevAms::DryFanStatus::On : DevAms::DryFanStatus::Off;
    };
    curr_ams->m_dry_fan1_status = fan("dry_fan1_on");
    curr_ams->m_dry_fan2_status = fan("dry_fan2_on");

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
// `lane_count` lanes (OPCP 06, Units).
void DevFilaSystemParser::ParseOpcpTrays(const json& trays_json, DevAms* curr_ams, const std::string& ams_id,
                                         int lane_count, bool consume_tray_holds)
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
        // A slot the user just set keeps its new setting for a few reports. A manifest topology
        // replay re-reads the stored status without consuming a status hold.
        if (curr_tray->hold_count > 0) {
            if (consume_tray_holds)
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
        curr_tray->is_remain_measured = tray_json.value("remain_measured", false);
        const bool explicit_placeholder = tray_json.contains("tray_slot_placeholder");
        curr_tray->UpdateEmptyState(configured, !explicit_placeholder);
        // The tray objects are reused across reports, so a slot that held a placeholder and now has
        // filament again drops the mark.
        curr_tray->is_slot_placeholder = explicit_placeholder;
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
        BOOST_LOG_TRIVIAL(trace) << "parse_json: remove ams_id=" << ams_id << ", tray_id=" << tray_id;
    }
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
