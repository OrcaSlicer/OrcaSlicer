#include "PrinterNetworkTypes.hpp"
#include <nlohmann/json.hpp>
#include "DeviceManager.hpp"
#include "format.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"
#include "slic3r/Utils/PayloadLogRedaction.hpp"
#include "slic3r/Utils/PrinterSequenceIds.hpp"
#include "HMS.hpp"
#include "I18N.hpp"
#include "GUI.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"

#include "GUI_App.hpp"
#include "format.hpp"
#include "DeviceErrorDialog.hpp"
#include "StatusPanel.hpp"
#include "MainFrame.hpp"
#include "Plater.hpp"
#include "ReleaseNote.hpp"
#include <slic3r/GUI/DeviceErrorText.hpp>
#include <string>
#include <boost/log/trivial.hpp>
#include <cstdlib>
#include <cstddef>
#include <cmath>
#include "libslic3r/PrintConfig.hpp"
#include <cassert>
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "libslic3r/Utils.hpp"
#include <boost/filesystem/operations.hpp>
#include <chrono>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <memory>
#include "slic3r/GUI/DeviceCore/DevCalib.h"
#include <boost/algorithm/string/predicate.hpp>
#include <cstdint>
#include <map>
#include "libslic3r/calib.hpp"
#include <ctime>
#include <cstdio>
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceCore/DevSelectedPreset.h"
#include <optional>
#include <exception>
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/LifecycleEvents.hpp"
#include <system_error>
#include "libslic3r/ProjectTask.hpp"
#include <cstring>
#include <boost/chrono/duration.hpp>
#include <iterator>
#include "slic3r/GUI/UserNotification.hpp"
#include <cctype>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include "libslic3r/Config.hpp"
#include <set>
#include <sstream>
#include <ios>
#include <iomanip>
#include <thread>
#include <mutex>
#include <charconv>
#include <codecvt>
#include <boost/foreach.hpp>
#include <boost/typeof/typeof.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <unordered_set>
#include <utility>
#include <vector>
#include <wx/colour.h>
#include <tuple>
#include <wx/app.h>
#include <wx/dir.h>
#include <wx/string.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/timer.h>
#include "fast_float/fast_float.h"

#include "DeviceCore/DevFilaSystem.h"
#include "DeviceCore/DevFilaSwitch.h"
#include "DeviceCore/DevExtensionTool.h"
#include "DeviceCore/DevExtruderSystem.h"
#include "DeviceCore/ToolDisplayOrder.hpp"
#include "DeviceCore/DevNozzleSystem.h"
#include "DeviceCore/DevNozzleRack.h"
#include "DeviceCore/DevBed.h"
#include "DeviceCore/DevLamp.h"
#include "DeviceCore/DevFan.h"
#include "DeviceCore/DevStorage.h"

#include "DeviceCore/DevConfig.h"
#include "DeviceCore/DevCtrl.h"
#include "DeviceCore/DevPrintOptions.h"
#include "DeviceCore/DevPrintTaskInfo.h"
#include "DeviceCore/DevHMS.h"

#include "DeviceCore/DevMappingNozzle.h"
#include "DeviceCore/DevManager.h"
#include "DeviceCore/DevUtil.h"

// Orca: adopt DeviceCore split — axis/calib/chamber/status/upgrade modules
#include "DeviceCore/DevAxis.h"
#include "DeviceCore/DevChamber.h"
#include "DeviceCore/DevStatus.h"
#include "DeviceCore/DevUpgrade.h"

#include "IPrinterAgent.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/Jobs/SendJob.hpp"

using json = nlohmann::json;

class wxWindow;

namespace fs = boost::filesystem;
using namespace std::chrono_literals;

#define CALI_DEBUG
#define MINUTE_30 1800000    //ms
#define TIME_OUT  5000       //ms

#define ORCA_NETWORK_DEBUG

float string_to_float(const std::string& str_value) {
    float value = 0.0;
    fast_float::from_chars(str_value.c_str(), str_value.c_str() + str_value.size(), value);
    return value;
}

int get_tray_id_by_ams_id_and_slot_id(int ams_id, int slot_id)
{
    if (ams_id == VIRTUAL_TRAY_MAIN_ID || ams_id == VIRTUAL_TRAY_DEPUTY_ID) {
        return ams_id;
    } else {
        return ams_id * 4 + slot_id;
    }
}

namespace {

// Stringing-prone filament IDs per nozzle-diameter bucket.
// Mirrors the printer firmware tables (see g_leak_pron_idx_for_0_4 / _0_6_0_8).
// Keep these in sync with firmware when new stringing-prone filaments are added.
const std::unordered_set<std::string> g_stringing_prone_for_0_4 = {
    "GFA11", // PLA Aero
    "GFU90", // TPU 90A
    "GFU00", // TPU 95A HF
    "GFU02", // Generic TPU for AMS
    "GFU98", // TPU for AMS
};

const std::unordered_set<std::string> g_stringing_prone_for_0_6_0_8 = {
    "GFA11", // PLA Aero
    "GFU00", // TPU 95A HF
};

// Pick the right table for the given nozzle diameter; returns nullptr if the
// nozzle bucket has no entries (e.g. 0.2 mm) or the diameter is invalid.
const std::unordered_set<std::string>* pick_stringing_set(float nozzle_diameter)
{
    if (!(nozzle_diameter > 0.f)) return nullptr;
    if (nozzle_diameter < 0.3f) return nullptr;            // 0.2 nozzle: empty
    if (nozzle_diameter < 0.5f) return &g_stringing_prone_for_0_4;
    return &g_stringing_prone_for_0_6_0_8;                 // 0.6 / 0.8 nozzles
}

// A print_error is normally an unsigned 32-bit code. Any other value is still a
// usable identity for the error dialog, so keep its text rather than inventing a
// numeric code. An empty JSON string is dumped as `""` so it cannot be mistaken
// for "no error".
struct PrintErrorIdentity
{
    bool        numeric{ false };
    uint32_t    code{ 0 };
    std::string raw;
};

PrintErrorIdentity parse_print_error_identity(const json& value)
{
    PrintErrorIdentity identity;
    if (value.is_number_unsigned()) {
        const uint64_t number = value.get<uint64_t>();
        if (number <= UINT32_MAX) {
            identity.numeric = true;
            identity.code    = static_cast<uint32_t>(number);
            return identity;
        }
    } else if (value.is_number_integer()) {
        const int64_t number = value.get<int64_t>();
        if (number >= 0 && number <= static_cast<int64_t>(UINT32_MAX)) {
            identity.numeric = true;
            identity.code    = static_cast<uint32_t>(number);
            return identity;
        }
    }

    if (value.is_string()) {
        identity.raw = value.get<std::string>();
        if (identity.raw.empty())
            identity.raw = value.dump();
    } else {
        identity.raw = value.dump();
    }
    return identity;
}

// Parses a decimal code string without narrowing to int; 0 when it is not a
// complete unsigned 32-bit decimal number.
uint32_t parse_decimal_uint32(const std::string& text)
{
    uint32_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() ? value : 0;
}

} // namespace

bool Slic3r::is_stringing_prone_filament(const std::string& filament_id, float nozzle_diameter,
                                         const NetworkAgent* agent)
{
    if (filament_id.empty()) return false;
    const auto* set = pick_stringing_set(nozzle_diameter);
    if (!set) return false;
    if (!agent)
        agent = wxTheApp != nullptr ? GUI::wxGetApp().getAgent() : nullptr;
    // filament_id is one of our content-addressed OF ids; the table above is keyed by the printer's own.
    return set->count(agent ? agent->from_orca_filament_id(filament_id) : filament_id) > 0;
}

bool Slic3r::is_stringing_prone_filament(const std::string& filament_id, float nozzle_diameter)
{
    return is_stringing_prone_filament(filament_id, nozzle_diameter, nullptr);
}

wxString Slic3r::get_stage_string(int stage)
{
    switch(stage) {
    case 0:
        return _L("Printing");
    case 1:
        return _L("Auto bed leveling");
    case 2:
        return _L("Heatbed preheating");
    case 3:
        return _L("Vibration compensation");
    case 4:
        return _L("Changing filament");
    case 5:
        return _L("M400 pause");
    case 6:
        return _L("Paused (filament ran out)");
    case 7:
        return _L("Heating nozzle");
    case 8:
        return _L("Calibrating dynamic flow");
    case 9:
        return _L("Scanning bed surface");
    case 10:
        return _L("Inspecting first layer");
    case 11:
        return _L("Identifying build plate type");
    case 12:
        return _L("Calibrating Micro Lidar");
    case 13:
        return _L("Homing toolhead");
    case 14:
        return _L("Cleaning nozzle tip");
    case 15:
        return _L("Checking extruder temperature");
    case 16:
        return _L("Paused by the user");
    case 17:
        return _L("Pause (front cover fall off)");
    case 18:
        return _L("Calibrating the micro lidar");
    case 19:
        return _L("Calibrating flow ratio");
    case 20:
        return _L("Pause (nozzle temperature malfunction)");
    case 21:
        return _L("Pause (heatbed temperature malfunction)");
    case 22:
        return _L("Filament unloading");
    case 23:
        return _L("Pause (step loss)");
    case 24:
        return _L("Filament loading");
    case 25:
        return _L("Motor noise cancellation");
    case 26:
        return _L("Pause (AMS offline)");
    case 27:
        return _L("Pause (low speed of the heatbreak fan)");
    case 28:
        return _L("Pause (chamber temperature control problem)");
    case 29:
        return _L("Cooling chamber");
    case 30:
        return _L("Pause (G-code inserted by user)");
    case 31:
        return _L("Motor noise showoff");
    case 32:
        return _L("Pause (nozzle clumping)");
    case 33:
        return _L("Pause (cutter error)");
    case 34:
        return _L("Pause (first layer error)");
    case 35:
        return _L("Pause (nozzle clog)");
    case 36:
        return _L("Measuring motion precision");
    case 37:
        return _L("Enhancing motion precision");
    case 38:
        return _L("Measure motion accuracy");
    case 39:
        return _L("Nozzle offset calibration");
    case 40:
        return _L("High temperature auto bed leveling");
    case 41:
        return _L("Auto Check: Quick Release Lever");
    case 42:
        return _L("Auto Check: Door and Upper Cover");
    case 43:
        return _L("Laser Calibration");
    case 44:
        return _L("Auto Check: Platform");
    case 45:
        return _L("Confirming BirdsEye Camera location");
    case 46:
        return _L("Calibrating BirdsEye Camera");
    case 47:
        return _L("Auto bed leveling -phase 1");
    case 48:
        return _L("Auto bed leveling -phase 2");
    case 49:
        return _L("Heating chamber");
    case 50:
        return _L("Cooling heatbed");
    case 51:
        return _L("Printing calibration lines");
    case 52:
        return _L("Auto Check: Material");
    case 53:
        return _L("Live View Camera Calibration");
    case 54:
        return _L("Waiting for heatbed to reach target temperature");
    case 55:
        return _L("Auto Check: Material Position");
    case 56:
        return _L("Cutting Module Offset Calibration");
    case 57:
        return _L("Measuring Surface");
    case 58:
        return _L("Thermal Preconditioning for first layer optimization");
    case 65:
        return _L("Calibrating the detection position of nozzle clumping"); // N7
    case 66:
        return _L("Purifying the chamber air");
    default:
        BOOST_LOG_TRIVIAL(info) << "stage = " << stage;
    }
    return "";
}

std::string to_string_nozzle_diameter(float nozzle_diameter)
{
    float eps = 1e-3;
    if (abs(nozzle_diameter - 0.2) < eps) {
        return "0.2";
    }
    else if (abs(nozzle_diameter - 0.4) < eps) {
        return "0.4";
    }
    else if (abs(nozzle_diameter - 0.6) < eps) {
        return "0.6";
    }
    else if (abs(nozzle_diameter - 0.8) < eps) {
        return "0.8";
    }
    return "0";
}

void sanitizeToUtf8(std::string& str) {
    std::string result;
    size_t i = 0;

    while (i < str.size()) {
        unsigned char c = str[i];
        size_t remainingBytes = 0;
        bool valid = true;

        if ((c & 0x80) == 0x00) { // 1-byte character (ASCII)
            remainingBytes = 0;
        }
        else if ((c & 0xE0) == 0xC0) { // 2-byte character
            remainingBytes = 1;
        }
        else if ((c & 0xF0) == 0xE0) { // 3-byte character
            remainingBytes = 2;
        }
        else if ((c & 0xF8) == 0xF0) { // 4-byte character
            remainingBytes = 3;
        }
        else {
            valid = false; // Invalid first byte
        }

        if (valid && i + remainingBytes < str.size()) {
            for (size_t j = 1; j <= remainingBytes; ++j) {
                if ((str[i + j] & 0xC0) != 0x80) {
                    valid = false; // Invalid continuation byte
                    break;
                }
            }
        }
        else {
            valid = false; // Truncated character
        }

        if (valid) {
            // Append valid UTF-8 character
            result.append(str, i, remainingBytes + 1);
            i += remainingBytes + 1;
        }
        else {
            // Replace invalid character with space
            result += ' ';
            ++i; // Skip the invalid byte
        }
    }
    str = std::move(result);
}

namespace Slic3r {

static ToolDisplayOrder device_tool_display_order(const MachineObject& obj)
{
    const int count = obj.GetExtderSystem() ? obj.GetExtderSystem()->GetTotalExtderCount() : 0;
    if (count <= 0)
        return {};

    std::vector<int> order;
    const auto agent = obj.get_agent() ? obj.get_agent()->get_printer_agent() : nullptr;
    if (agent && (obj.printer_agent_id.empty() || agent->get_agent_info().id == obj.printer_agent_id))
        order = agent->tool_display_order(obj.get_dev_id(), count);

    if (order.empty()) {
        order.reserve(count);
        for (int i = 0; i < count; ++i)
            order.push_back(i);
        // Preserve the existing Bambu two-tool convention when its agent is unavailable.
        if (count == 2 && obj.printer_agent_id == BBL_PRINTER_AGENT_ID)
            std::swap(order[0], order[1]);
    }
    return ToolDisplayOrder(std::move(order), count);
}

int MachineObject::display_index_for_device_tool(int tool_id) const
{
    return device_tool_display_order(*this).display_index_of(tool_id);
}

int MachineObject::device_tool_for_display_index(int display_index) const
{
    return device_tool_display_order(*this).tool_at(display_index);
}

wxString MachineObject::tool_display_name(int tool)
{
    // TRN %d is a tool's number, counted from 1.
    return wxString::Format(_L("T%d"), tool + 1);
}

std::vector<wxString> MachineObject::tool_picker_names() const
{
    std::vector<wxString> names;
    const int tools = m_extder_system->GetTotalExtderCount();
    if (tools <= 2)
        return names;
    names.reserve(tools);
    for (int tool = 0; tool < tools; ++tool)
        names.push_back(tool_display_name(tool));
    return names;
}

int MachineObject::get_preset_extruder_index(int extder_id) const
{
    if (!is_multi_extruders())
        return 0;
    auto* bundle = wxTheApp ? GUI::wxGetApp().preset_bundle : nullptr;
    const auto* nozzles = bundle ? bundle->printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter") : nullptr;
    if (m_extder_system && m_extder_system->GetTotalExtderCount() == 2 && nozzles && nozzles->values.size() == 2) {
        const auto* physical_map = bundle->printers.get_edited_preset().config.option<ConfigOptionInts>("physical_extruder_map");
        if (bundle->is_bbl_vendor() && (!physical_map || physical_map->values.size() != 2))
            return display_index_for_device_tool(extder_id);
        const auto effective_map = effective_physical_extruder_map(physical_map, 2);
        for (int logical = 0; logical < 2; ++logical)
            if (effective_map.values[logical] == extder_id)
                return logical;
        return INVALID_EXTRUDER_ID;
    }
    if (bundle && !bundle->is_bbl_vendor())
        return extder_id;
    return is_main_extruder_on_left() ? extder_id : 1 - extder_id;
}

/* Common Functions */
void split_string(std::string s, std::vector<std::string>& v) {

    std::string t = "";
    for (int i = 0; i < s.length(); ++i) {
        if (s[i] == ',') {
            v.push_back(t);
            t = "";
        }
        else {
            t.push_back(s[i]);
        }
    }
    v.push_back(t);
}

static wxString _generate_nozzle_id(NozzleVolumeType nozzle_type, const std::string& diameter)
{
    // HS00-0.4
    std::string nozzle_id = "H";
    switch (nozzle_type) {
    case NozzleVolumeType::nvtStandard: {
        nozzle_id += "S";
        break;
    }
    case NozzleVolumeType::nvtHighFlow: {
        nozzle_id += "H";
        break;
    }
    case NozzleVolumeType::nvtE3DHighFlow: {
        nozzle_id += "B";
        break;
    }
    default:
        nozzle_id += "H";
        break;
    }
    nozzle_id += "00";
    nozzle_id += "-";
    nozzle_id += diameter;
    return nozzle_id;
}

NozzleVolumeType convert_to_nozzle_type(const std::string &str)
{
    if (str.size() < 8) {
        assert(false);
        return NozzleVolumeType::nvtStandard;
    }
    NozzleVolumeType res = NozzleVolumeType::nvtStandard;
    if (str[1] == 'S')
        res = NozzleVolumeType::nvtStandard;
    else if (str[1] == 'H')
        res = NozzleVolumeType::nvtHighFlow;
    else if (str[1] == 'B')
        res = NozzleVolumeType::nvtE3DHighFlow;
    return res;
}

std::string resolve_filament_printer_model(const std::string& printer_type, PresetBundle* preset_bundle)
{
    if (!preset_bundle)
        return {};

    // Devices with a shipped printer config (Bambu) resolve directly.
    if (const std::string display_name = DevPrinterConfigUtil::get_printer_display_name(printer_type); !display_name.empty())
        return display_name;

    // A vendor model id the device reported (a discovery answer, manual binding).
    if (!printer_type.empty()) {
        if (const std::string model_name = preset_bundle->get_printer_model_display_name(printer_type); !model_name.empty())
            return model_name;
    }

    // OrcaSonar's model id is optional; a generic device resolves against the selected profile.
    if (const ConfigOptionString* model = preset_bundle->printers.get_selected_preset().config.opt<ConfigOptionString>("printer_model");
        model && !model->value.empty()) {
        BOOST_LOG_TRIVIAL(info) << "resolve_filament_printer_model: device type \"" << printer_type
                                << "\" has no installed model; using the selected profile \"" << model->value << "\"";
        return model->value;
    }

    return {};
}

const Preset* resolve_filament_printer_preset(const std::string& printer_type, const std::string& nozzle_diameter_str,
                                              PresetBundle* preset_bundle)
{
    const std::string model = resolve_filament_printer_model(printer_type, preset_bundle);
    if (model.empty())
        return nullptr;
    const std::set<std::string> names = preset_bundle->get_printer_names_by_printer_type_and_nozzle(model, nozzle_diameter_str);
    return names.empty() ? nullptr : preset_bundle->printers.find_preset(*names.begin());
}

wxString MachineObject::get_printer_type_display_str() const
{
    std::string display_name = DevPrinterConfigUtil::get_printer_display_name(printer_type);

    // Bambu printers use m_resource_file_path + "/printers/" + type_str + ".json", which is a semantic that only works for their profiles.
    // For any other profile, we can simply consult preset bundle if the model_id exists. An empty
    // printer_type is unknown, not a match for a vendor model whose model_id is also empty.
    if (display_name.empty() && !printer_type.empty()) {
        for (const auto& [vendor_id, vendor] : GUI::wxGetApp().preset_bundle->vendors) {
            for (const auto& model : vendor.models) {
                if (!model.model_id.empty() && printer_type == model.model_id)
                    display_name = model.name;
            }
        }
    }

    if (!display_name.empty())
        return display_name;
    else if (printer_type == "orcasonar")
        return "OrcaSonar Printer";
    else
        return _L("Unknown");
}

std::string MachineObject::get_printer_thumbnail_img_str() const
{
    std::string img_str = DevPrinterConfigUtil::get_printer_thumbnail_img(printer_type);
    std::string img_url;

     if (!img_str.empty())
     {
        img_url = Slic3r::resources_dir() + "\\images\\" + img_str ;
        if (fs::exists(img_url + ".svg"))
        {
            return img_url;
        }
        else
        {
            img_url = img_str;
        }
     }
     else
     {
        img_url =  "printer_thumbnail";
     }

    return img_url;
}

std::string MachineObject::get_auto_pa_cali_thumbnail_img_str() const
{
    return DevPrinterConfigUtil::get_printer_auto_pa_cali_image(printer_type);
}

std::string MachineObject::get_ftp_folder()
{
    return DevPrinterConfigUtil::get_ftp_folder(printer_type);
}

std::string MachineObject::dev_id_from_address(const std::string& host, const std::string& port)
{
    std::string result = host;
    // Normalize host: strip protocol and path
    if (result.find("http://") == 0)
        result = result.substr(7);
    else if (result.find("https://") == 0)
        result = result.substr(8);
    auto slash = result.find('/');
    if (slash != std::string::npos)
        result = result.substr(0, slash);

    // Build full address (host:port)
    if (!port.empty()) {
        // Strip inline port if present (port comes from printhost_port)
        auto colon = result.find(':');
        if (colon != std::string::npos)
            result = result.substr(0, colon);

        result += ":" + port;
    }
    return result;
}

bool MachineObject::HasRecentCloudMessage()
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_cloud_msg_time_);
    return diff.count() < 5000;
}

bool MachineObject::HasRecentLanMessage()
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_lan_msg_time_);
    return diff.count() < 5000;
}

bool MachineObject::has_access_right() const
{
    return !m_access_revoked && (printer_agent_id == MOONRAKER_PRINTER_AGENT_ID || !get_access_code().empty());
}

void MachineObject::revoke_access()
{
    // UI panels retain this object; revoke its binding without invalidating their pointers.
    access_code.clear();
    m_access_revoked = true;
}

std::string MachineObject::get_access_code() const
{
    return access_code;
}

void MachineObject::set_access_code(std::string code, bool only_refresh)
{
    this->access_code = code;
    m_access_revoked = false;
    if (only_refresh) {
        AppConfig* config = m_manager ? m_manager->get_app_config() : GUI::wxGetApp().app_config;
        if (config) {
            if (is_lan_mode_printer()) {
                // why: LAN codes are scoped via BBLocalMachine::access_code, keyed by dev_id and
                // scoped by that record's own printer_agent_id field - see the matching comment
                // on get_access_code_with_legacy_fallback() in DevManager.cpp - so binding this
                // device under one printer agent doesn't silently read as already-bound under a
                // different, independent one. Cloud devices (the else branch below) aren't
                // scoped this way: they're never recalled from a stale local cache across a
                // session boundary, since parse_user_print_info() always overwrites their code
                // fresh from the cloud API's current response, so there's no cross-agent leakage
                // risk to guard against there.
                if (has_access_right()) {
                    DeviceManager::update_local_machine(*this, config);
                } else {
                    config->clear_local_machine_access_code(get_dev_id(), printer_agent_id);
                }
            } else {
                if (!code.empty())
                    config->set_str("access_code", get_dev_id(), code);
                else
                    config->erase("access_code", get_dev_id());
            }
        }
    }
}

void MachineObject::set_ca_file(std::string path, bool only_refresh)
{
    ca_file = std::move(path);
    if (only_refresh && is_lan_mode_printer() && has_access_right()) {
        if (AppConfig* config = m_manager ? m_manager->get_app_config() : GUI::wxGetApp().app_config)
            DeviceManager::update_local_machine(*this, config);
    }
}

std::string MachineObject::get_show_printer_type() const
{
    std::string printer_type = this->printer_type;
    if (this->is_support_upgrade_kit && this->installed_upgrade_kit)
        printer_type = "C12";
    return printer_type;
}
PrinterSeries MachineObject::get_printer_series() const
{
    std::string series =  DevPrinterConfigUtil::get_printer_series_str(printer_type);
    if (series == "series_x1" || series == "series_o")
        return PrinterSeries::SERIES_X1;
    else if (series == "series_p1p")
        return PrinterSeries::SERIES_P1P;
    else
        return PrinterSeries::SERIES_P1P;
}

PrinterArch MachineObject::get_printer_arch() const
{
    return DevPrinterConfigUtil::get_printer_arch(printer_type);
}

std::string MachineObject::get_printer_ams_type() const
{
    return DevPrinterConfigUtil::get_printer_use_ams_type(printer_type);
}

bool MachineObject::is_series_n(const std::string& series_str) { return series_str == "series_n";  }
bool MachineObject::is_series_p(const std::string& series_str) { return series_str == "series_p1p";}
bool MachineObject::is_series_x(const std::string& series_str) { return series_str == "series_x1"; }
bool MachineObject::is_series_o(const std::string& series_str) { return series_str == "series_o";  }

bool MachineObject::is_series_n() const { return is_series_n(DevPrinterConfigUtil::get_printer_series_str(printer_type)); }
bool MachineObject::is_series_p() const { return is_series_p(DevPrinterConfigUtil::get_printer_series_str(printer_type)); }
bool MachineObject::is_series_x() const { return is_series_x(DevPrinterConfigUtil::get_printer_series_str(printer_type)); }
bool MachineObject::is_series_o() const { return is_series_o(DevPrinterConfigUtil::get_printer_series_str(printer_type)); }

bool MachineObject::can_use_emmc_print() const
{
    AppConfig* config = GUI::wxGetApp().app_config;
    std::string disable_emmc_print = config ? config->get("disable_emmc_print") : "true";
    return is_support_print_with_emmc && (disable_emmc_print == "0" || disable_emmc_print == "false");
}

std::string MachineObject::get_printer_series_str() const{ return DevPrinterConfigUtil::get_printer_series_str(printer_type);};

void MachineObject::reload_printer_settings()
{
    // Native OPCP takes capabilities from its manifest; a settings refresh has no overlay to
    // reload and changes no state. No synthetic report is parsed, so liveness, timers, holds,
    // acknowledgements and job state do not change.
}

bool MachineObject::schedule_version_retry()
{
    // Reports and this timer run on the GUI thread. Owning the timer keeps
    // retries from outliving the machine or posting after wx has shut down.
    if (!m_version_retry_timer) {
        m_version_retry_timer = std::make_unique<wxTimer>();
        m_version_retry_timer->Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
            if (wxTheApp && !GUI::wxGetApp().is_closing())
                command_get_version(false);
        });
    }
    return !m_version_retry_timer->IsRunning() && m_version_retry_timer->StartOnce(RETRY_INTERNAL);
}

MachineObject::MachineObject(DeviceManager* manager, NetworkAgent* agent, std::string name, std::string id, std::string ip)
    :dev_name(name),
    dev_id(id),
    dev_ip(ip),
    subtask_(nullptr),
    model_task(nullptr),
    slice_info(nullptr),
    m_is_online(false)
{
    m_manager = manager;
    m_agent = agent;

    reset();

    /* temprature fields */

    chamber_temp        = 0.0f;
    chamber_temp_target = 0.0f;
    frame_temp          = 0.0f;

    /* ams fileds */
    ams_exist_bits = 0;
    tray_exist_bits = 0;
    tray_is_bbl_bits = 0;

    /* signals */
    wifi_signal = "";

    /* upgrade */
    upgrade_force_upgrade = false;
    upgrade_new_version = false;
    upgrade_consistency_request = false;


    /* printing */
    mc_print_stage = 0;
    mc_print_error_code = 0;
    print_error = 0;
    m_print_error_raw.clear();
    mc_print_line_number = 0;
    mc_print_percent = 0;
    mc_print_sub_stage = 0;
    mc_left_time = 0;
    hw_switch_state = 0;
    m_print_error_img_id = "";

    has_ipcam = true; // default true


    auto vslot = DevAmsTray(std::to_string(VIRTUAL_TRAY_MAIN_ID));
    vt_slot.push_back(vslot);

    {
        m_lamp = new DevLamp(this);
        m_fan = new DevFan(this);
        m_bed = new DevBed(this);
        m_storage       = new DevStorage(this);
        m_extder_system = new DevExtderSystem(this);
        m_extension_tool = DevExtensionTool::Create(this);
        m_nozzle_system = new DevNozzleSystem(this);
        m_fila_system = std::make_shared<DevFilaSystem>(this);
        m_fila_switch   = new DevFilaSwitch(this);
        m_hms_system    = new DevHMS(this);
        m_config = new DevConfig(this);

        m_ctrl = new DevCtrl(this);
        m_print_options = new DevPrintOptions(this);

        m_nozzle_mapping_ptr = std::make_shared<DevNozzleMappingCtrl>(this);

        // Orca: adopt DeviceCore split — axis/calib/chamber/status/upgrade modules
        m_axis    = DevAxis::Create(this);
        m_chamber = DevChamber::Create(this);
        m_upgrade = DevUpgrade::Create(this);
        m_status  = new DevStatus(this);
        m_calib   = new DevCalib(this);
    }
}

MachineObject::~MachineObject()
{
    m_version_retry_timer.reset();

    if (subtask_) {
        delete subtask_;
        subtask_ = nullptr;
    }

    if (model_task) {
        delete model_task;
        model_task = nullptr;
    }

    free_slice_info();

    while (!m_command_error_code_dlgs.empty()) {
        delete *m_command_error_code_dlgs.begin();/*element will auto remove from m_command_error_code_dlgs on deleted*/
    }

    {
        delete m_lamp;
        m_lamp = nullptr;

        delete m_fan;
        m_fan  = nullptr;

        delete m_bed;
        m_bed = nullptr;

        delete m_extder_system;
        m_extder_system = nullptr;

        delete m_nozzle_system;
        m_nozzle_system = nullptr;

        delete m_ctrl;
        m_ctrl = nullptr;


        delete m_fila_switch;
        m_fila_switch = nullptr;

        delete m_hms_system;
        m_hms_system = nullptr;

        delete m_config;
        m_config = nullptr;

        delete m_print_options;
        m_print_options = nullptr;

        // Orca: adopt DeviceCore split
        delete m_calib;
        m_calib = nullptr;

        delete m_status;
        m_status = nullptr;
    }
}

bool MachineObject::is_in_extrusion_cali()
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_extrusion_cali_start_time);
    if (diff.count() < EXTRUSION_OMIT_TIME) {
        mc_print_percent = 0;
        return true;
    }

    if (is_in_printing_status(print_status)
        && print_type == "system"
        && boost::contains(m_gcode_file, "extrusion_cali")
        )
    {
        return true;
    }
    return false;
}

bool MachineObject::is_extrusion_cali_finished()
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_extrusion_cali_start_time);
    if (diff.count() < EXTRUSION_OMIT_TIME) {
        return false;
    }

    if (boost::contains(m_gcode_file, "extrusion_cali")
        && this->mc_print_percent == 100)
        return true;
    else
        return false;
}


DevAmsTray *MachineObject::get_curr_tray()
{
    const std::string& cur_ams_id = m_extder_system->GetCurrentAmsId();
    if (is_opcp()) {
        // An OPCP tool with nothing loaded reports 65535, and any value whose slot is 0xFF reads as
        // none whatever its high byte (OPCP 06, Active slot); each tool's spool holder is its own
        // external slot.
        if (m_extder_system->GetCurrentSlotId() == "255")
            return nullptr;
        if (is_opcp_spool_holder(std::atoi(cur_ams_id.c_str())))
            return get_external_virtual_tray(cur_ams_id);
    } else if (devPrinterUtil::IsVirtualSlot(cur_ams_id)) {
        for (auto& tray : vt_slot) {
            if (tray.id == cur_ams_id)
                return &tray;
        }
        return nullptr;
    }
    if (DevAmsTray* vt = get_vt_slot(cur_ams_id)) {
        return vt;
    }

    DevAms* curr_ams = get_curr_Ams();
    if (!curr_ams) return nullptr;

    auto it = curr_ams->GetTrays().find(m_extder_system->GetCurrentSlotId());
    if (it != curr_ams->GetTrays().end())
    {
        return it->second;
    }

    return nullptr;
}

DevAmsTray *MachineObject::get_external_virtual_tray(const std::string &ams_id)
{
    for (auto &tray : vt_slot) {
        if (tray.id == ams_id)
            return &tray;
    }
    return nullptr;
}

std::string MachineObject::get_filament_id(std::string ams_id, std::string tray_id) const {
    return this->get_tray(ams_id, tray_id).setting_id;
}

std::string MachineObject::get_filament_type(const std::string& ams_id, const std::string& tray_id) const {
    return this->get_tray(ams_id, tray_id).get_filament_type();
}

std::string MachineObject::get_filament_display_type(const std::string& ams_id, const std::string& tray_id) const {
    return this->get_tray(ams_id, tray_id).get_display_filament_type();
}

bool MachineObject::any_loaded_filament_is_stringing_prone() const
{
    if (!m_extder_system) return false;

    for (const auto& ext : m_extder_system->GetExtruders()) {
        const float d = ext.GetNozzleDiameter();
        if (d <= 0.f) continue;
        const DevAmsSlotInfo& now = ext.GetSlotNow();
        if (now.ams_id.empty() || now.slot_id.empty() || now.slot_id == "255") continue;
        if (!contains_tray(now.ams_id, now.slot_id)) continue;
        const DevAmsTray tray = get_tray(now.ams_id, now.slot_id);
        if (tray.is_slot_placeholder || tray.is_empty) continue;
        if (Slic3r::is_stringing_prone_filament(tray.setting_id, d, get_agent()))
            return true;
    }
    return false;
}

void MachineObject::_parse_ams_status(int ams_status)
{
    ams_status_sub = ams_status & 0xFF;
    int ams_status_main_int = (ams_status & 0xFF00) >> 8;
    if (ams_status_main_int == (int)AmsStatusMain::AMS_STATUS_MAIN_IDLE) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_IDLE;
    } else if (ams_status_main_int == (int) AmsStatusMain::AMS_STATUS_MAIN_FILAMENT_CHANGE) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_FILAMENT_CHANGE;
    } else if (ams_status_main_int == (int) AmsStatusMain::AMS_STATUS_MAIN_RFID_IDENTIFYING) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_RFID_IDENTIFYING;
    } else if (ams_status_main_int == (int) AmsStatusMain::AMS_STATUS_MAIN_ASSIST) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_ASSIST;
    } else if (ams_status_main_int == (int) AmsStatusMain::AMS_STATUS_MAIN_CALIBRATION) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_CALIBRATION;
    } else if (ams_status_main_int == (int) AmsStatusMain::AMS_STATUS_MAIN_SELF_CHECK) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_SELF_CHECK;
    } else if (ams_status_main_int == (int) AmsStatusMain::AMS_STATUS_MAIN_DEBUG) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_DEBUG;
    } else if (ams_status_main_int == (int) AmsStatusMain::AMS_STATUS_MAIN_COLD_PULL) {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_COLD_PULL;
    } else {
        ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_UNKNOWN;
    }

    BOOST_LOG_TRIVIAL(trace) << "ams_debug: main = " << ams_status_main_int << ", sub = " << ams_status_sub;
}

bool MachineObject::can_unload_filament()
{
    bool result = false;
    if (!HasAms())
        return true;

    if (ams_status_main == AMS_STATUS_MAIN_IDLE && hw_switch_state == 1 && m_extder_system->GetCurrentAmsId() == "255") {
        return true;
    }
    return result;
}

void MachineObject::get_ams_colors(std::vector<wxColour> &ams_colors) {
    m_fila_system->CollectAmsColors(ams_colors);
}

std::string MachineObject::get_firmware_type_str()
{
    // The canonical firmware channel is parsed from device.firmware.build_channel; this string
    // keeps the existing display fallback.
    return "product";
}

std::string MachineObject::get_lifecycle_type_str()
{
    return "product";
}

bool MachineObject::is_in_upgrading() const
{
    return upgrade_display_state == DevFirmwareUpgradingState::UpgradingInProgress;
}

bool MachineObject::is_upgrading_avalable()
{
    return upgrade_display_state == DevFirmwareUpgradingState::UpgradingAvaliable;
}

int MachineObject::get_upgrade_percent() const
{
    if (upgrade_progress.empty())
        return 0;
    try {
        int result = atoi(upgrade_progress.c_str());
        return result;
    } catch(...) {
        ;
    }
    return 0;
}

std::string MachineObject::get_ota_version()
{
    auto it = module_vers.find("ota");
    if (it != module_vers.end()) {
        //double check name
        if (it->second.name == "ota") {
            return it->second.sw_ver;
        }
    }
    return "";
}

bool MachineObject::check_version_valid()
{
    bool valid = true;
    for (auto module : module_vers) {
        if (module.second.sn.empty()
            && module.first != "ota"
            && module.first != "xm")
            return false;
        if (module.second.sw_ver.empty())
            return false;
    }
    get_version_retry = 0;
    return valid;
}

wxString MachineObject::get_upgrade_result_str(int err_code)
{
    switch(err_code) {
    case UpgradeNoError:
        return _L("Update successful.");
    case UpgradeDownloadFailed:
        return _L("Downloading failed.");
    case UpgradeVerfifyFailed:
        return _L("Verification failed.");
    case UpgradeFlashFailed:
        return _L("Update failed.");
    case UpgradePrinting:
        return _L("Update failed.");
    default:
        return _L("Update failed.");
    }
    return "";
}

std::map<int, DevFirmwareVersionInfo> MachineObject::get_ams_version()
{
    std::vector<std::string> multi_tray_ams_type = {"ams", "n3f"};
    std::map<int, DevFirmwareVersionInfo> result;
    for (int i = 0; i < 8; i++) {
        std::string ams_id;
        for (auto type : multi_tray_ams_type)
        {
            ams_id = type + "/" + std::to_string(i);
            auto it = module_vers.find(ams_id);
            if (it != module_vers.end()) {
                result.emplace(std::pair(i, it->second));
            }
        }
    }

    std::string single_tray_ams_type = "n3s";
    int n3s_start_id = 128;
    for (int i = n3s_start_id; i < n3s_start_id + 8; i++) {
        std::string ams_id;
        ams_id = single_tray_ams_type + "/" + std::to_string(i);
        auto it = module_vers.find(ams_id);
        if (it != module_vers.end()) {
            result.emplace(std::pair(i, it->second));
        }
    }
    return result;
}

void MachineObject::clear_version_info()
{
    air_pump_version_info = DevFirmwareVersionInfo();
    laser_version_info = DevFirmwareVersionInfo();
    cutting_module_version_info = DevFirmwareVersionInfo();
    extinguish_version_info = DevFirmwareVersionInfo();
    rotary_version_info = DevFirmwareVersionInfo();
    exhaustfan_version_info = DevFirmwareVersionInfo();
    amshub_version_info = DevFirmwareVersionInfo();
    filatrack_version_info = DevFirmwareVersionInfo();
    module_vers.clear();
    // Drop cached rack-hotend (WTM) firmware alongside the module list.
    // Inert for non-rack printers (rack firmware map is empty).
    m_nozzle_system->ClearFirmwareInfoWTM();
}

void MachineObject::store_version_info(const DevFirmwareVersionInfo& info)
{
    if (info.isAirPump()) {
        air_pump_version_info = info;
    } else if (info.isLaszer()) {
        laser_version_info = info;
    } else if (info.isCuttingModule()) {
        cutting_module_version_info = info;
    } else if (info.isExtinguishSystem()) {
        extinguish_version_info = info;
    } else if (info.isRotary()) {
        rotary_version_info = info;
    } else if (info.isWTM()) {
        // Route rack-hotend / extruder-nozzle firmware into the nozzle system so
        // the rack upgrade UI can read per-nozzle versions. isWTM() is false for every non-rack
        // printer's modules, so this branch never fires outside H2C.
        m_nozzle_system->AddFirmwareInfoWTM(info);
    } else if (info.isExhaustFan()) {
        exhaustfan_version_info = info;
    } else if (info.isHmshub()) {
        amshub_version_info = info;
    } else if (info.isFilaTrackSwitch()) {
        filatrack_version_info = info;
    }

    module_vers.emplace(info.name, info);
}

bool MachineObject::is_system_printing()
{
    if (is_in_calibration() && is_in_printing_status(print_status))
        return true;
    //FIXME
    //if (print_type == "system" && is_in_printing_status(print_status))
        //return true;
    return false;
}

bool MachineObject::check_pa_result_validation(PACalibResult& result)
{
    if (result.k_value < 0 || result.k_value > 10)
        return false;

    return true;
}

bool MachineObject::is_axis_at_home(std::string axis)
{
    if (m_homed_axes && (axis == "X" || axis == "Y" || axis == "Z"))
        return m_homed_axes->find(static_cast<char>(std::tolower(static_cast<unsigned char>(axis[0])))) != std::string::npos;

    // Without homed_axes, treat every axis as homed and let the Printer refuse a jog.
    return true;
}

bool MachineObject::is_filament_at_extruder()
{
    if (hw_switch_state == 1)
        return true;
    else if (hw_switch_state == 0)
        return false;
    else {
       //default
        return true;
    }
}

wxString MachineObject::get_curr_stage()
{
    if (stage_list_info.empty()) {
        return "";
    }
    return get_stage_string(stage_curr);
}

int MachineObject::get_curr_stage_idx()
{
    int result = -1;
    for (int i = 0; i < stage_list_info.size(); i++) {
        if (stage_list_info[i] == stage_curr) {
            return i;
        }
    }
    return -1;
}

bool MachineObject::is_in_calibration()
{
    // The built-in calibration gcode names the run; canonical status carries gcode_state as the
    // only stage and parse_state_changed_event() owns its calibration_done.
    return boost::contains(m_gcode_file, "auto_cali_for_user");
}

bool MachineObject::is_calibration_done()
{
    return calibration_done;
}

bool MachineObject::is_calibration_running()
{
    if (is_in_calibration() && is_in_printing_status(print_status))
        return true;
    return false;
}

void MachineObject::parse_state_changed_event()
{
    // The built-in calibration is done once its run ends. Canonical status (OPCP and the translated
    // BBL stream) follows the run through gcode_file and the flat gcode_state and ends it in FINISH
    // (OPCP 05, print.calibration).
    if (last_opcp_print_status != print_status)
        calibration_done = print_status == "FINISH" && boost::contains(m_gcode_file, "auto_cali_for_user");
    last_opcp_print_status = print_status;
}

static bool nozzle_type_reports_flow_type(const json& nozzle_type);

// An OPCP printer reports its tools in device.extruder and the nozzles it knows in device.nozzle,
// each tool's hnow naming the nozzle mounted on it (OPCP 04, Tool status and Nozzle status). `print`
// is the merged report, which keeps a block through the diffs that leave it out, so a block is
// missing only when a full snapshot withdrew it: the tools then return to the one tool, and the
// nozzles are forgotten. A block that fails its checks is ignored, and the previous tools or
// nozzle list stay. A swap that only moves nozzles changes hnow alone, so each tool's nozzle is
// looked up in the list again on every report.
void MachineObject::parse_opcp_tools(const json& print)
{
    const auto device_it = print.find("device");
    const json* device   = device_it != print.end() && device_it->is_object() ? &*device_it : nullptr;
    m_tools_block_rejected = false;

    const auto extruder_it = device ? device->find("extruder") : json::const_iterator{};
    if (device && extruder_it != device->end()) {
        if (!ExtderSystemParser::ParseOpcp(*extruder_it, m_extder_system)) {
            // A rejected canonical block keeps the previous tools and must not fall through to
            // the flat readers for this status.
            m_tools_block_rejected = true;
            BOOST_LOG_TRIVIAL(warning) << "parse_opcp_tools: device.extruder failed its checks, keeping the previous tools dev_id="
                                       << dev_id;
        }
    } else if (m_extder_system->GetTotalExtderSize() != 1 || m_extder_system->m_tools_from_opcp_block) {
        ExtderSystemParser::ResetToSingleTool(m_extder_system);
    }

    const auto nozzle_it = device ? device->find("nozzle") : json::const_iterator{};
    bool       nozzle_opcp_accepted = false;
    if (device && nozzle_it != device->end()) {
        const bool has_nozzle_list = nozzle_it->is_object() && nozzle_it->contains("info");
        if (has_nozzle_list) {
            if (!DevNozzleSystemParser::ParseOpcp(*nozzle_it, m_nozzle_system)) {
                // Rejected canonical list retains the previous nozzles.
                BOOST_LOG_TRIVIAL(warning) << "parse_opcp_tools: device.nozzle failed its checks, keeping the previous nozzles dev_id="
                                           << dev_id;
            } else {
                nozzle_opcp_accepted = true;
                for (const auto& nozzle_entry : m_nozzle_system->GetOpcpNozzles()) {
                    const auto type_it = nozzle_entry.second.find("type");
                    if (type_it != nozzle_entry.second.end() && nozzle_type_reports_flow_type(*type_it)) {
                        has_nozzle_flow_type_info = true;
                        break;
                    }
                }
            }
        }
    } else {
        DevNozzleSystemParser::ClearOpcp(m_nozzle_system);
    }
    // A rejected list keeps the previous canonical nozzles. Tool-only reports still remount
    // those retained entries (hnow swaps), while a flat-only nozzle state has no canonical map
    // and must not be cleared by an empty MountOpcp.
    if (nozzle_opcp_accepted || !m_nozzle_system->GetOpcpNozzles().empty())
        DevNozzleSystemParser::MountOpcp(m_nozzle_system, m_extder_system->GetOpcpMountedNozzles());
}

// Tools and nozzles for native OPCP: device.extruder/device.nozzle are validated once per block.
// Rejected canonical blocks retain previous state.
void MachineObject::parse_status_tools_nozzles(const json& print)
{
    if (!print.is_object())
        return;
    parse_opcp_tools(print);
}

void MachineObject::parse_status_ams(const json& print, bool key_field_only, bool consume_tray_holds)
{
    if (!print.is_object())
        return;
    DevFilaSystemParser::ParseOpcp(print, this, m_fila_system.get(), key_field_only, consume_tray_holds);
}

// External spool holders: native OPCP replaces the reported set, removes omitted holders and
// recreates placeholders for the live tools.
void MachineObject::parse_external_slots(const json& print, bool key_field_only)
{
    if (!print.is_object() || key_field_only)
        return;
    const auto read_entry = [this](const json& tray_json) -> std::optional<DevAmsTray> {
        if (!tray_json.is_object())
            return std::nullopt;
        DevAmsTray vslot = parse_vt_tray(tray_json);
        // OPCP names the selected pressure-advance entry explicitly.
        if (const auto cali_it = tray_json.find("cali_idx"); cali_it != tray_json.end() && cali_it->is_number_integer())
            vslot.cali_idx = cali_it->get<int>();
        return vslot;
    };
    const auto parse_slot_id = [](const json& tray_json, int& tray_id) {
        if (!tray_json.is_object() || !tray_json.contains("id") || !tray_json["id"].is_string())
            return false;
        const auto tray_id_str = tray_json["id"].get<std::string>();
        const auto result      = std::from_chars(tray_id_str.data(), tray_id_str.data() + tray_id_str.size(), tray_id);
        return result.ec == std::errc{} && result.ptr == tray_id_str.data() + tray_id_str.size() && tray_id >= 0 &&
               tray_id <= VIRTUAL_TRAY_MAIN_ID;
    };

    try {
        const auto vir_slot_it = print.find("vir_slot");
        const bool has_vir_slots = vir_slot_it != print.end() && vir_slot_it->is_array();
        if (!has_vir_slots) {
            ams_support_virtual_tray = false;
            vt_slot.clear();
            return;
        }
        std::set<std::size_t> reported;
        for (const auto& tray_json : *vir_slot_it) {
            try {
                int tray_id = 0;
                if (!parse_slot_id(tray_json, tray_id))
                    continue;
                const auto vslot = read_entry(tray_json);
                if (!vslot)
                    continue;
                grow_virtual_tray_slots(vt_slot, static_cast<std::size_t>(tray_id));
                const auto index = static_cast<std::vector<DevAmsTray>::size_type>(VIRTUAL_TRAY_MAIN_ID - tray_id);
                vt_slot[index] = *vslot;
                reported.insert(index);
            } catch (...) {
                continue;
            }
        }
        const std::size_t keep = reported.empty() ? 1 : *reported.rbegin() + 1;
        if (vt_slot.size() > keep)
            vt_slot.erase(vt_slot.begin() + keep, vt_slot.end());
        for (std::size_t index = 0; index < vt_slot.size(); ++index) {
            if (reported.count(index) != 0)
                continue;
            vt_slot[index]                     = DevAmsTray(std::to_string(VIRTUAL_TRAY_MAIN_ID - static_cast<int>(index)));
            vt_slot[index].is_slot_placeholder = true;
        }
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "parse_external_slots failed: " << e.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(warning) << "parse_external_slots failed: unknown exception";
    }
}

// OPCP reports the homing, print-option and device readback state as named fields. Each option
// sets the member its switch toggles, with the same hold after the user changes it.
void MachineObject::parse_opcp_printer_state(const json& print)
{
    if (const auto homed_it = print.find("homed_axes"); homed_it != print.end() && homed_it->is_string()) {
        std::string homed = homed_it->get<std::string>();
        std::transform(homed.begin(), homed.end(), homed.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        m_homed_axes = std::move(homed);
    }
    if (const auto home_state_it = print.find("home_state"); home_state_it != print.end() && home_state_it->is_string())
        m_home_state = home_state_it->get<std::string>();

    DevPrintOptionsParser::ParseOpcpBase(m_print_options, print);
    DevPrintOptionsParser::ParseOpcpDetection(m_print_options, print);

    const auto options_it = print.find("print_options");
    if (options_it == print.end() || !options_it->is_object())
        return;
    const json& options = *options_it;
    const time_t now     = time(nullptr);
    // Reports the option's setting through `on`, unless the report has no boolean for it or
    // the user changed the option less than 3 s ago (hold_start).
    auto setting = [&options, now](const char* key, time_t hold_start, bool& on) {
        const auto it = options.find(key);
        if (it == options.end() || !it->is_boolean() || now - hold_start <= HOLD_TIME_3SEC)
            return false;
        on = it->get<bool>();
        return true;
    };

    bool on = false;
    if (setting("auto_recovery", xcam_auto_recovery_hold_start, on))
        xcam_auto_recovery_step_loss = on;
    if (setting("sound_enable", xcam_prompt_sound_hold_start, on))
        xcam_allow_prompt_sound = on;
    if (setting("filament_tangle_detect", xcam_filament_tangle_detect_hold_start, on))
        xcam_filament_tangle_detect = on;
    if (setting("nozzle_blob_detect", nozzle_blob_detection_hold_start, on))
        nozzle_blob_detection_enabled = on;
    if (setting("auto_switch_filament", ams_switch_filament_start, on))
        m_fila_system->GetAmsSystemSetting().SetAutoRefillEnabled(on);
    if (setting("air_print_detect", ams_air_print_hold_start, on))
        ams_air_print_status = on;
    // The purification after a print, 0 to 2, unless the user changed it less than 3 s ago.
    auto* purify = m_print_options->GetDetectionOption(PrintOptionEnum::Purify_Air_At_Print_End);
    if (const auto it = options.find("air_purification"); purify && it != options.end() && it->is_number_integer()) {
        const int level = it->get<int>();
        if (level >= 0 && level <= 2 && now - purify->detect_hold_start > HOLD_TIME_3SEC)
            purify->current_detect_value = level;
    }
}

int MachineObject::get_bed_temperature_limit()
{
    if (get_printer_series() == PrinterSeries::SERIES_X1) {
        if (!is_220V_voltage_measured)
            return 110; // conservative protection while the input voltage is unknown
        if (is_220V_voltage)
            return 110;
        else {
            return 120;
        }
    } else {
        int limit = bed_temperature_limit < 0?BED_TEMP_LIMIT:bed_temperature_limit;
        return limit;
    }
    return BED_TEMP_LIMIT;
}

bool MachineObject::is_filament_installed()
{
    // if (m_extder_system->GetTotalExtderCount() > 0) {
    //     // right//or single
    //     auto ext = m_extder_system->m_extders[MAIN_EXTRUDER_ID];
    //     if (ext.m_ext_has_filament) {
    //         return true;
    //     }
    // }
    // /*left*/
    // if (m_extder_system->GetTotalExtderCount() > 1) {
    //     auto ext = m_extder_system->m_extders[DEPUTY_EXTRUDER_ID];
    //     if (ext.m_ext_has_filament) {
    //         return true;
    //     }
    // }

    for (auto& ext : m_extder_system->m_extders) {
        if (ext.m_ext_has_filament)
            return true;
    }
    return false;
}

bool MachineObject::is_makeworld_subtask()
{
    if (model_task && model_task->design_id > 0) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " model task id: " << model_task->task_id << " is makeworld model";
        return true;
    }
    return false;
}

bool MachineObject::is_sdcard_printing()
{
    if (can_abort()
        && (obj_subtask_id.compare("0") == 0 || obj_subtask_id.empty())
        && (profile_id_ == "0" || profile_id_.empty())
        && (project_id_ == "0" || project_id_.empty()))
        return true;
    else
        return false;
}



bool MachineObject::is_timelapse()
{
    return camera_timelapse;
}

bool MachineObject::is_recording_enable()
{
    return camera_recording_when_printing;
}

bool MachineObject::is_recording()
{
    return camera_recording;
}

int MachineObject::get_liveview_remote()
{
    if (is_support_agora) {
        return liveview_remote == LVR_None ? LVR_Agora : liveview_remote == LVR_Tutk ? LVR_TutkAgora : liveview_remote;
    }
    return liveview_remote;
}

int MachineObject::get_file_remote()
{
    if (is_support_agora)
        file_remote = file_remote == FR_None ? FR_Agora : file_remote == FR_Tutk ? FR_TutkAgora : file_remote;
    return file_remote;
}

std::string MachineObject::parse_version()
{
    auto ota_version = module_vers.find("ota");
    if (ota_version != module_vers.end()) return ota_version->second.sw_ver;
    auto series = get_printer_series();
    if (series == PrinterSeries::SERIES_X1) {
        auto rv1126_version = module_vers.find("rv1126");
        if (rv1126_version != module_vers.end()) return rv1126_version->second.sw_ver;
    } else if (series == PrinterSeries::SERIES_P1P) {
        auto esp32_version = module_vers.find("esp32");
        if (esp32_version != module_vers.end()) return esp32_version->second.sw_ver;
    }
    return "";
}

void MachineObject::parse_version_func()
{
}

bool MachineObject::is_studio_cmd(int sequence_id)
{
    return PrinterSequenceIds::in_band(sequence_id);
}

bool MachineObject::canEnableTimelapse(wxString &error_message) const
{
    if (!is_support_timelapse) {
        error_message = _L("Timelapse is not supported on this printer.");
        return false;
    }

    if (is_support_internal_timelapse)
    {
        return true;
    }

    if (m_storage->get_sdcard_state() != DevStorage::SdcardState::HAS_SDCARD_NORMAL && !m_has_timelapse_kit) {
        if (m_storage->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD) {
            error_message = _L("Timelapse is not supported while the storage does not exist.");
        } else if (m_storage->get_sdcard_state() == DevStorage::SdcardState::HAS_SDCARD_ABNORMAL) {
            error_message = _L("Timelapse is not supported while the storage is unavailable.");
        } else if (m_storage->get_sdcard_state() == DevStorage::SdcardState::HAS_SDCARD_READONLY) {
            error_message = _L("Timelapse is not supported while the storage is readonly.");
        }

        return false;
    }

    return true;
}

int MachineObject::command_get_version(bool with_retry)
{
    BOOST_LOG_TRIVIAL(info) << "command_get_version";
    json j = OPCP::info::get_version(MachineObject::m_sequence_id++);
    if (with_retry)
        get_version_retry = GET_VERSION_RETRYS;
    return this->publish_json(j, 1);
}

int MachineObject::command_get_access_code() {
    BOOST_LOG_TRIVIAL(info) << "command_get_access_code";
    const int sequence_id = MachineObject::m_sequence_id++;
    json j = OPCP::system::get_access_code(sequence_id);
    m_access_code_requests.insert(sequence_id);
    const int rc = this->publish_json(j);
    if (rc != 0)
        m_access_code_requests.erase(sequence_id);
    return rc;
}

void MachineObject::start_status_session()
{
    m_opcp_unsupported_commands.clear();
    m_opcp_notices = {};
    // Every agent's report stream is canonical now (including the translated BBL stream), so a
    // new connection starts from an empty merged base for all of them.
    m_opcp_manifest_received = false;
    m_access_code_requests.clear();
    last_opcp_print_status.clear();
    json none = json::object();
    print_json.diff2all_base_reset(none);
    reset_opcp_extensions();
}

int MachineObject::command_request_push_all(bool request_now)
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_request_push);

    if (diff.count() < REQUEST_PUSH_MIN_TIME) {
        if (request_now) {
            BOOST_LOG_TRIVIAL(trace) << "static: command_request_push_all, dev_id=" << dev_id;
            last_request_push = std::chrono::system_clock::now();
        }
        else {
            BOOST_LOG_TRIVIAL(trace) << "static: command_request_push_all: send request too fast, dev_id=" << dev_id;
            return -1;
        }
    } else {
        BOOST_LOG_TRIVIAL(trace) << "static: command_request_push_all, dev_id=" << dev_id;
        last_request_push = std::chrono::system_clock::now();
    }

    json j = OPCP::pushing::pushall(MachineObject::m_sequence_id++);
    return this->publish_json(j);
}

int MachineObject::command_pushing(std::string cmd)
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_request_start);
    if (diff.count() < REQUEST_START_MIN_TIME) {
        BOOST_LOG_TRIVIAL(trace) << "static: command_request_start: send request too fast, dev_id=" << dev_id;
        return -1;
    }
    else {
        BOOST_LOG_TRIVIAL(trace) << "static: command_request_start, dev_id=" << dev_id;
        last_request_start = std::chrono::system_clock::now();
    }

    if (cmd == "start" || cmd == "stop") {
        json j = OPCP::pushing::pushing(MachineObject::m_sequence_id++, cmd);
        return this->publish_json(j);
    }
    return -1;
}

bool MachineObject::error_dialog_command_allowed(uint32_t error_code) const
{
    if (!is_opcp())
        return true;
    return print_error_is_fault() && print_error != 0 && m_print_error_raw.empty() &&
           error_code != 0 && error_code == print_error;
}

int MachineObject::command_clean_print_error(std::string subtask_id, uint32_t print_error)
{
    BOOST_LOG_TRIVIAL(info) << "command_clean_print_error, id = " << subtask_id;
    if (!error_dialog_command_allowed(print_error))
        return 0;
    json j = OPCP::print::clean_print_error(MachineObject::m_sequence_id++, subtask_id, print_error);
    return this->publish_json(j);
}

int MachineObject::command_clean_print_error_uiop(uint32_t print_error)
{
    if (!error_dialog_command_allowed(print_error))
        return 0;
    json j = OPCP::system::close_print_error_dialog(MachineObject::m_sequence_id++, print_error);

    return this->publish_json(j);
}

int MachineObject::command_upgrade_confirm()
{
    BOOST_LOG_TRIVIAL(info) << "command_upgrade_confirm";
    json j = OPCP::upgrade::upgrade_confirm(MachineObject::m_sequence_id++);
    return this->publish_json(j);
}

int MachineObject::command_consistency_upgrade_confirm()
{
    if (is_opcp() && !is_support_consistency_recovery)
        return -1;
    BOOST_LOG_TRIVIAL(info) << "command_consistency_upgrade_confirm";
    json j = OPCP::upgrade::consistency_confirm(MachineObject::m_sequence_id++);
    return this->publish_json(j);
}

int MachineObject::command_upgrade_firmware(FirmwareInfo info)
{
    json j = OPCP::upgrade::start(MachineObject::m_sequence_id++, info.url, info.module_type, info.version);

    return this->publish_json(j);
}

int MachineObject::command_upgrade_module(std::string url, std::string module_type, std::string version)
{
    json j = OPCP::upgrade::start(MachineObject::m_sequence_id++, url, module_type, version);

    return this->publish_json(j);
}

int MachineObject::command_xyz_abs()
{
    if (!m_agent) return -1;
    return command_with_dialog(m_agent->command_xyz_abs(get_dev_id(), MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

int MachineObject::command_auto_leveling()
{
    if (!m_agent) return -1;
    return command_with_dialog(m_agent->command_auto_leveling(get_dev_id(), MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

int MachineObject::command_go_home()
{
    if (!m_agent) return -1;
    return command_with_dialog(m_agent->command_go_home(get_dev_id(), this->is_in_printing(), m_support_mqtt_homing, MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

bool MachineObject::offers_part_skip() const
{
    if (!is_support_skip_objects)
        return false;
    return !is_opcp() || boost::iends_with(m_gcode_file, ".gcode.3mf");
}

int MachineObject::command_task_partskip(std::vector<int> part_ids)
{
    BOOST_LOG_TRIVIAL(trace) << "command_task_partskip: ";
    json j = OPCP::print::skip_objects(MachineObject::m_sequence_id++, part_ids);

    return this->publish_json(j, 1);
}

int MachineObject::command_task_abort()
{
    BOOST_LOG_TRIVIAL(trace) << "command_task_abort: ";
    json j = OPCP::print::stop(MachineObject::m_sequence_id++);

    return this->publish_json(j, 1);
}

int MachineObject::command_task_cancel(std::string job_id)
{
    BOOST_LOG_TRIVIAL(trace) << "command_task_cancel: " << job_id;
    json j = OPCP::print::stop_job(MachineObject::m_sequence_id++, job_id);

    return this->publish_json(j, 1);
}

int MachineObject::command_task_pause()
{
    json j = OPCP::print::pause(MachineObject::m_sequence_id++);

    return this->publish_json(j, 1);
}

int MachineObject::command_task_resume()
{
    if(check_resume_condition()) return 0;

    json j = OPCP::print::resume(MachineObject::m_sequence_id++);

    return this->publish_json(j, 1);
}

int MachineObject::command_emergency_stop()
{
    BOOST_LOG_TRIVIAL(warning) << "command_emergency_stop: dev_id=" << dev_id;
    return publish_json(OPCP::print::emergency_stop(MachineObject::m_sequence_id++), 1);
}

int MachineObject::command_motors_off()
{
    return publish_json(OPCP::print::motors_off(MachineObject::m_sequence_id++));
}

bool MachineObject::can_turn_motors_off() const
{
    return print_status != "PREPARE" && print_status != "SLICING" && print_status != "RUNNING" && print_status != "PAUSE";
}

int MachineObject::command_console_gcode(const std::string& typed)
{
    const std::string script = OPCP::gcode_script(typed);
    if (script.empty())
        return -1;
    const int sequence_id = MachineObject::m_sequence_id++;
    // The printer lists a script as one entry, without the line break at its end (OPCP 04, Console output).
    m_console.add_sent(sequence_id, script.substr(0, script.size() - 1));
    const int result = publish_json(OPCP::print::gcode_line(sequence_id, script));
    if (result == 0)
        m_console_requests.insert(sequence_id);
    else
        m_console.add_failure(sequence_id, _u8L("The command could not be sent to the printer."));
    return result;
}

bool MachineObject::offers_command(const std::string& command) const
{
    return is_opcp() && m_opcp_unsupported_commands.count(command) == 0;
}

std::vector<std::string> MachineObject::opcp_extension_names() const
{
    std::vector<std::string> names;
    names.reserve(m_opcp_extension_capabilities.size());
    for (const auto& [name, capabilities] : m_opcp_extension_capabilities)
        names.push_back(name);
    return names;
}

std::optional<json> MachineObject::opcp_extension_capabilities(const std::string& name) const
{
    const auto it = m_opcp_extension_capabilities.find(name);
    if (it == m_opcp_extension_capabilities.end())
        return std::nullopt;
    return std::optional<json>(it->second);
}

std::optional<json> MachineObject::opcp_extension_state(const std::string& name) const
{
    const json& merged = m_opcp_extension_state.merged();
    const auto  it     = merged.find("extensions");
    if (it == merged.end() || !it->is_object())
        return std::nullopt;
    const auto entry = it->find(name);
    if (entry == it->end())
        return std::nullopt;
    return std::optional<json>(*entry);
}

std::optional<MachineObject::OpcpExtensionReply> MachineObject::opcp_extension_reply(const std::string& name) const
{
    const auto it = m_opcp_extension_replies.find(name);
    if (it == m_opcp_extension_replies.end())
        return std::nullopt;
    return std::optional<OpcpExtensionReply>(it->second);
}

int MachineObject::command_opcp_extension(const std::string& name, const std::string& action, const json& params)
{
    if (!is_opcp() || !OPCP::extension_identifier_valid(name) || !OPCP::extension_identifier_valid(action) || !params.is_object())
        return -1;
    if (m_opcp_extension_capabilities.count(name) == 0)
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;

    const int sequence_id = MachineObject::m_sequence_id++;
    const int result      = publish_json(OPCP::system::ext_cmd(sequence_id, name, action, params));
    if (result == 0)
        m_opcp_extension_requests[sequence_id] = {name, action};
    return result;
}

int MachineObject::command_get_print_history(const OPCP::info::PrintHistoryQuery& query)
{
    if (OPCP::utf8_length(query.filter) > 256 || query.status.size() > 6 || query.offset < 0)
        return -1;
    for (const std::string& status : query.status)
        if (!OPCP::print_history_status_valid(status))
            return -1;
    const bool same_query = m_print_history_query.filter == query.filter && m_print_history_query.status == query.status &&
                            m_print_history_query.since == query.since && m_print_history_query.until == query.until &&
                            m_print_history_query.limit == query.limit;
    m_print_history_append       = query.offset > 0 && same_query && query.offset == print_history_received &&
                                   m_print_history_state == PrintHistoryState::Ready;
    m_print_history_query          = query;
    m_print_history_pending_offset = query.offset;
    m_print_history_sequence_id    = MachineObject::m_sequence_id++;
    m_print_history_requested_at = std::chrono::steady_clock::now();
    m_print_history_state        = PrintHistoryState::Waiting;
    print_history_failure.clear();
    ++print_history_updates;
    const int result = publish_json(OPCP::info::get_print_history(m_print_history_sequence_id, query));
    if (result != 0)
        m_print_history_state = PrintHistoryState::Failed;
    return result;
}

int MachineObject::command_more_print_history()
{
    OPCP::info::PrintHistoryQuery query = m_print_history_query;
    query.offset                  = print_history_received;
    return command_get_print_history(query);
}

MachineObject::PrintHistoryState MachineObject::print_history_state(std::chrono::steady_clock::time_point now) const
{
    if (m_print_history_state == PrintHistoryState::Waiting && now - m_print_history_requested_at >= kPrintHistoryTimeout)
        return PrintHistoryState::Failed;
    return m_print_history_state;
}

bool MachineObject::supports_print_history_delete() const
{
    return is_opcp() && is_support_print_history_delete && offers_command("info.delete_print_history");
}

int MachineObject::send_print_history_delete_request(int sequence_id, const nlohmann::json& request)
{
    m_print_history_delete_sequence_id  = sequence_id;
    m_print_history_delete_requested_at = std::chrono::steady_clock::now();
    m_print_history_delete_state        = PrintHistoryDeleteState::Waiting;
    print_history_delete                = OPCP::PrintHistoryDeleteOutcome{};
    ++print_history_delete_updates;
    const int result = publish_json(request);
    if (result != 0)
        m_print_history_delete_state = PrintHistoryDeleteState::Failed;
    return result;
}

int MachineObject::command_delete_print_history_ids(const std::vector<std::string>& ids)
{
    if (!supports_print_history_delete())
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (ids.empty() || ids.size() > 50)
        return -1;
    for (const std::string& id : ids)
        if (id.empty() || OPCP::utf8_length(id) > 64)
            return -1;
    const int sequence_id = MachineObject::m_sequence_id++;
    return send_print_history_delete_request(sequence_id, OPCP::info::delete_print_history(sequence_id, ids));
}

int MachineObject::command_delete_print_history_range(std::optional<std::int64_t> since, std::optional<std::int64_t> until)
{
    if (!supports_print_history_delete())
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (!since && !until)
        return -1;
    const int sequence_id = MachineObject::m_sequence_id++;
    return send_print_history_delete_request(sequence_id, OPCP::info::delete_print_history_range(sequence_id, since, until));
}

int MachineObject::command_delete_print_history_all()
{
    if (!supports_print_history_delete())
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    const int sequence_id = MachineObject::m_sequence_id++;
    return send_print_history_delete_request(sequence_id, OPCP::info::delete_print_history_all(sequence_id));
}

MachineObject::PrintHistoryDeleteState MachineObject::print_history_delete_state(std::chrono::steady_clock::time_point now) const
{
    if (m_print_history_delete_state == PrintHistoryDeleteState::Waiting &&
        now - m_print_history_delete_requested_at >= kPrintHistoryTimeout)
        return PrintHistoryDeleteState::Failed;
    return m_print_history_delete_state;
}

bool MachineObject::checks_timelapse_storage(std::optional<bool> timelapse) const
{
    return is_opcp() && is_support_timelapse && timelapse.value_or(camera_timelapse);
}

bool MachineObject::timelapse_storage_lacks_room() const
{
    return timelapse_storage_check_done && timelapse_storage_check_result == 0 && !timelapse_storage_is_enough &&
           timelapse_storage_file_count > 0;
}

int MachineObject::command_hms_idle_ignore(const std::string &error_str, int type)
{
    if(check_resume_condition()) return 0;
    if (!error_dialog_command_allowed(parse_decimal_uint32(error_str)))
        return 0;

    json j = OPCP::print::idle_ignore(MachineObject::m_sequence_id++, error_str, type);
    return this->publish_json(j, 1);
}

int MachineObject::command_hms_resume(const std::string& error_str, const std::string& job_id)
{
    if(check_resume_condition()) return 0;

    json j = OPCP::print::hms_action(MachineObject::m_sequence_id++, "resume", error_str, job_id);
    return this->publish_json(j, 1);
}

int MachineObject::command_hms_ignore(const std::string& error_str, const std::string& job_id)
{
    if(check_resume_condition()) return 0;
    if (!error_dialog_command_allowed(parse_decimal_uint32(error_str)))
        return 0;

    json j = OPCP::print::hms_action(MachineObject::m_sequence_id++, "ignore", error_str, job_id);
    return this->publish_json(j, 1);
}

int MachineObject::command_hms_stop(const std::string &error_str, const std::string &job_id) {
    json j = OPCP::print::hms_action(MachineObject::m_sequence_id++, "stop", error_str, job_id);
    return this->publish_json(j, 1);
}

int MachineObject::command_stop_buzzer(uint32_t error_code)
{
    if (!error_dialog_command_allowed(error_code))
        return 0;
    json j = OPCP::print::stop_buzzer(MachineObject::m_sequence_id++);

    return this->publish_json(j, 1);
}

int MachineObject::command_set_bed(int temp)
{
    if (!m_agent) return -1;
    return command_with_dialog(m_agent->command_set_bed(get_dev_id(), temp, m_support_mqtt_bet_ctrl, MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

int MachineObject::command_set_nozzle(int temp)
{
    if (!m_agent) return -1;
    return command_with_dialog(m_agent->command_set_nozzle(get_dev_id(), temp, MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

int MachineObject::command_set_nozzle_new(int nozzle_id, int temp)
{
    BOOST_LOG_TRIVIAL(info) << "set_nozzle_temp";

    json j = OPCP::print::set_nozzle_temp(MachineObject::m_sequence_id++, nozzle_id, temp);

    return this->publish_json(j, 1);
}

int MachineObject::command_refresh_nozzle(){
    json j = OPCP::print::refresh_nozzle(MachineObject::m_sequence_id++);

    return this->publish_json(j, 1);
}

int MachineObject::command_set_chamber(int temp)
{
    json j = OPCP::print::set_chamber_temp(MachineObject::m_sequence_id++, temp);

    return this->publish_json(j, 1);
}

bool MachineObject::resume_only_at_printer() const
{
    return jobState_ > 1;
}

int MachineObject::check_resume_condition()
{
    if (resume_only_at_printer()) {
        GUI::wxGetApp().show_dialog(_L("To ensure your safety, certain processing tasks (such as laser) can only be resumed on printer."));
        return 1;
    }
    return 0;
}
bool MachineObject::is_opcp_spool_holder(int ams_id) const
{
    const int tools = std::max(1, m_extder_system->GetTotalExtderCount());
    return ams_id <= VIRTUAL_TRAY_MAIN_ID && ams_id >= VIRTUAL_TRAY_MAIN_ID + 1 - tools;
}

std::set<int> MachineObject::opcp_slot_tools(int ams_id, int slot_id) const
{
    if (is_opcp_spool_holder(ams_id))
        return {VIRTUAL_TRAY_MAIN_ID - ams_id};
    const DevAms* unit = m_fila_system->GetAmsById(std::to_string(ams_id));
    return unit ? unit->GetLaneTools(slot_id) : std::set<int>{};
}

int MachineObject::opcp_load_tool(int ams_id, int slot_id) const
{
    // Only a tool the printer reports takes a load: a printer with more than 15 tools reports tool 0
    // alone and refuses a load into any other, so a lane that cannot reach tool 0 loads nowhere
    // (OPCP 06, Slot identity).
    std::set<int> tools = opcp_slot_tools(ams_id, slot_id);
    tools.erase(tools.lower_bound(std::max(1, m_extder_system->GetTotalExtderCount())), tools.end());
    if (tools.empty())
        return -1;
    // A switched unit keeps its route when the lane reaches it; then the current tool, so a lane
    // that reaches several tools loads where the user is working; else the lane's first tool.
    if (const DevAms* unit = m_fila_system->GetAmsById(std::to_string(ams_id)); unit && unit->GetRoutedTool() &&
        tools.count(*unit->GetRoutedTool()) != 0)
        return *unit->GetRoutedTool();
    if (tools.count(m_extder_system->GetCurrentExtderId()) != 0)
        return m_extder_system->GetCurrentExtderId();
    return *tools.begin();
}

int MachineObject::opcp_unload_tool(int ams_id, int slot_id) const
{
    // The tool that holds the slot now, or with no lane named (slot_id < 0) any lane of the unit. An
    // empty tool holds nothing: its slot is 0xFF, whatever unit the high byte names (OPCP 06, Active
    // slot).
    for (const DevExtder& ext : m_extder_system->GetExtruders()) {
        const DevAmsSlotInfo& now = ext.GetSlotNow();
        if (now.slot_id != "255" && now.ams_id == std::to_string(ams_id) &&
            (is_opcp_spool_holder(ams_id) || slot_id < 0 || now.slot_id == std::to_string(slot_id)))
            return ext.GetExtId();
    }
    return -1;
}

std::optional<int> MachineObject::opcp_sync_tool(int ams_id, int slot_id) const
{
    const DevAms* unit = m_fila_system->GetAmsById(std::to_string(ams_id));
    if (!unit)
        return std::nullopt;
    const int reported = std::max(1, m_extder_system->GetTotalExtderCount());
    if (const std::optional<int> tool = unit->GetSlotTool(slot_id); tool && *tool < reported)
        return tool;
    for (const int tool : unit->GetLaneTools(slot_id))
        if (tool < reported)
            return tool;
    return std::nullopt;
}

bool MachineObject::opcp_unit_reads_tags(int ams_id) const
{
    // Only a unit has a topology entry, so a spool holder never reads a tag.
    const DevTopologyUnit* unit = m_fila_system->GetTopologyUnit(ams_id);
    return unit && unit->rfid && printer_supports_command("print.ams_get_rfid");
}

namespace {
// The midpoint of a slot's nozzle range; -1 when either bound is empty or "0", as a slot without a
// range reports it.
int slot_temp_hint(const DevAmsTray* tray)
{
    if (!tray)
        return -1;
    const int low  = std::atoi(tray->nozzle_temp_min.c_str());
    const int high = std::atoi(tray->nozzle_temp_max.c_str());
    return low > 0 && high > 0 ? (low + high) / 2 : -1;
}
} // namespace

std::pair<int, int> MachineObject::opcp_load_temp_hints(int ams_id, int slot_id)
{
    if (is_opcp_spool_holder(ams_id)) {
        const int hint = slot_temp_hint(get_external_virtual_tray(std::to_string(ams_id)));
        return {hint, hint};
    }
    const int current = slot_temp_hint(get_curr_tray());
    const int target  = slot_temp_hint(get_ams_tray(std::to_string(ams_id), std::to_string(slot_id)));
    if (current < 0 || target < 0)
        return {-1, -1};
    return {current, target};
}

int MachineObject::command_ams_change_filament(bool load, std::string ams_id, std::string slot_id, int old_temp, int new_temp, std::optional<int> extruder_id)
{
    if (!printer_supports_command("print.ams_change_filament")) {
        BOOST_LOG_TRIVIAL(warning) << "command_ams_change_filament: printer agent does not support the command";
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    if (is_opcp()) {
        // OPCP names the slot by its pair and the tool in extruder_id; an unload is slot_id 255 on
        // the tool to unload, and target means nothing (OPCP 06, print.ams_change_filament). An
        // unload given a lane unloads the tool that holds it; given 255, any lane of the unit.
        int ams = -1, slot = -1;
        try {
            ams  = std::stoi(ams_id);
            slot = std::stoi(slot_id);
        } catch (...) {}
        if (!load && slot == 255)
            slot = -1;
        const int tool = extruder_id ? *extruder_id : load ? opcp_load_tool(ams, slot) : opcp_unload_tool(ams, slot);
        if (ams < 0 || (load && slot < 0) || tool < 0) {
            BOOST_LOG_TRIVIAL(warning) << "command_ams_change_filament: no tool reaches ams_id=" << ams_id << " slot_id=" << slot_id;
            return -1;
        }
        json j;
        j["print"]["command"]     = "ams_change_filament";
        j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
        j["print"]["ams_id"]      = ams;
        j["print"]["slot_id"]     = load ? slot : 255;
        j["print"]["extruder_id"] = tool;
        j["print"]["curr_temp"]   = old_temp;
        j["print"]["tar_temp"]    = new_temp;
        return this->publish_json(j);
    }

    json j;
    try {
        auto tray_id = 0;
        if (atoi(ams_id.c_str()) < 16) {
            tray_id = atoi(ams_id.c_str()) * 4 + atoi(slot_id.c_str());
        }

        const bool is_bbl          = effective_printer_agent_id() == BBL_PRINTER_AGENT_ID;
        // TODO: Orca hack
        if (is_bbl && ams_id == "254")
            ams_id = "255";

        j["print"]["command"]     = "ams_change_filament";
        j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
        j["print"]["curr_temp"]   = old_temp;
        j["print"]["tar_temp"]    = new_temp;
        j["print"]["ams_id"]      = atoi(ams_id.c_str());

        if (!load) {
            j["print"]["target"]  = 255;
            j["print"]["slot_id"] = 255; // the new protocol to mark unload

        } else {
            if (tray_id == 0) {
                j["print"]["target"]  = atoi(ams_id.c_str());
            } else {
                j["print"]["target"]  = tray_id;
            }

            j["print"]["slot_id"] = atoi(slot_id.c_str());
        }

        // Filament Track Switch: route the load to the chosen extruder. Only present when the
        // caller supplied a value (FTS-installed+ready path), so every other caller is unchanged.
        if (extruder_id.has_value())
        {
            j["print"]["extruder_id"] = *extruder_id;
        }

    } catch (const std::exception &) {}
    return this->publish_json(j);
}

int MachineObject::command_ams_user_settings(bool start_read_opt, bool tray_read_opt, bool remain_flag)
{
    if (!printer_supports_command("print.ams_user_setting")) {
        BOOST_LOG_TRIVIAL(warning) << "command_ams_user_settings: printer agent does not support the command";
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
    json j = OPCP::print::ams_user_setting(MachineObject::m_sequence_id++, start_read_opt, tray_read_opt, remain_flag);
    const int rc = this->publish_json(j);
    if (rc == 0) {
        m_fila_system->GetAmsSystemSetting().SetDetectOnInsertEnabled(tray_read_opt);
        m_fila_system->GetAmsSystemSetting().SetDetectOnPowerupEnabled(start_read_opt);
        m_fila_system->GetAmsSystemSetting().SetDetectRemainEnabled(remain_flag);
        ams_user_setting_start = time(nullptr);
    }
    return rc;
}

int MachineObject::command_ams_calibrate(int ams_id)
{
    if (!m_agent) return -1;
    if (!m_agent->owns_agent(printer_agent_id))
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    return command_with_dialog(m_agent->command_ams_calibrate(get_dev_id(), ams_id, MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

bool MachineObject::printer_supports_command(const char* command) const
{
    if (!command || !m_agent)
        return false;
    return m_agent->supports_command(printer_agent_id, get_dev_id(), command);
}

bool MachineObject::printer_uses_filament_mapping() const
{
    // Only OPCP's start carries a per-print filament_mapping, and the live agent formats the payload:
    // a printer recorded as another agent's gets none, and an unrecorded one takes the live agent's
    // dialect.
    return m_agent && m_agent->owns_agent(printer_agent_id) && m_agent->owns_agent(ORCA_PRINTER_AGENT_ID);
}

bool MachineObject::printer_supports_feature(const char* feature) const
{
    return feature && m_agent && m_agent->supports_feature(printer_agent_id, get_dev_id(), feature);
}

bool MachineObject::supports_extrusion_cali() const
{
    // Devices with no agent id predate the agent split and keep the Bambu path.
    return printer_agent_id.empty() || printer_agent_id == BBL_PRINTER_AGENT_ID;
}

bool MachineObject::pa_entry_fits_tool(const PACalibResult& entry, int extruder_id) const
{
    if (entry.extruder_id != extruder_id || !m_extder_system || extruder_id < 0 ||
        extruder_id >= m_extder_system->GetTotalExtderSize())
        return false;
    if (std::lround(entry.nozzle_diameter * 100.0f) != std::lround(m_extder_system->GetNozzleDiameter(extruder_id) * 100.0f))
        return false;
    const NozzleFlowType flow = m_extder_system->GetNozzleFlowType(extruder_id);
    return entry.nozzle_id.empty() || flow == NozzleFlowType::NONE_FLOWTYPE || entry.nozzle_volume_type == DevNozzle::ToNozzleVolumeType(flow);
}

static bool preset_is_bbl_vendor()
{
    const DevSelectedPreset* preset = dev_selected_preset();
    return preset != nullptr && preset->bbl_vendor();
}

bool MachineObject::knows_own_agent() const
{
    return m_manager != nullptr && m_manager->cross_agent_selection() && !printer_agent_id.empty();
}

bool MachineObject::is_bbl_agent_printer() const
{
    return knows_own_agent() ? printer_agent_id == BBL_PRINTER_AGENT_ID : preset_is_bbl_vendor();
}

bool is_bbl_agent_printer(const MachineObject* obj)
{
    return obj != nullptr ? obj->is_bbl_agent_printer() : preset_is_bbl_vendor();
}

bool is_bbl_agent_selected_printer()
{
    DeviceManager* dev = wxTheApp != nullptr ? GUI::wxGetApp().getDeviceManager() : nullptr;
    return is_bbl_agent_printer(dev != nullptr ? dev->get_selected_machine() : nullptr);
}

int MachineObject::command_ams_filament_settings(int ams_id, int slot_id, std::string filament_id, std::string setting_id, std::string tray_color, std::string tray_type,
                                                 int nozzle_temp_min, int nozzle_temp_max, const std::vector<std::string>& tray_colors, int tray_ctype)
{
    if (!printer_supports_command("print.ams_filament_setting")) {
        BOOST_LOG_TRIVIAL(warning) << "command_ams_filament_settings: printer agent does not support slot metadata updates";
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    int tag_tray_id = 0;
    int tag_ams_id  = ams_id;
    int tag_slot_id = slot_id;

    if (tag_ams_id == VIRTUAL_TRAY_MAIN_ID || tag_ams_id == VIRTUAL_TRAY_DEPUTY_ID) {
        tag_tray_id = VIRTUAL_TRAY_DEPUTY_ID;
    } else {
        tag_tray_id = tag_slot_id;
    }

    BOOST_LOG_TRIVIAL(info) << "command_ams_filament_settings, ams_id = " << tag_ams_id << ", slot_id = " << tag_slot_id << ", tray_id = " << tag_tray_id << ", tray_color = " << tray_color
                            << ", tray_type = " << tray_type << ", filament_id = " << filament_id
                            << ", setting_id = " << setting_id << ", temp_min: = " << nozzle_temp_min << ", temp_max: = " << nozzle_temp_max;
    json j;
    j["print"]["command"]       = "ams_filament_setting";
    j["print"]["sequence_id"]   = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["ams_id"]        = tag_ams_id;
    j["print"]["slot_id"]       = tag_slot_id;
    j["print"]["tray_id"]       = tag_tray_id;
    j["print"]["tray_info_idx"] = filament_id;
    j["print"]["setting_id"]    = setting_id;
    // format "FFFFFFFF"   RGBA
    j["print"]["tray_color"]        = tray_color;
    j["print"]["nozzle_temp_min"]   = nozzle_temp_min;
    j["print"]["nozzle_temp_max"]   = nozzle_temp_max;
    j["print"]["tray_type"]         = tray_type;
    if (!tray_colors.empty()) {
        j["print"]["cols"]  = tray_colors;
        j["print"]["ctype"] = tray_ctype;
    }

    return this->publish_json(j);
}

int MachineObject::command_ams_refresh_rfid(int ams_id, int slot_id)
{
    if (!m_agent) return -1;
    if (!printer_supports_command("print.ams_get_rfid")) {
        BOOST_LOG_TRIVIAL(warning) << "command_ams_refresh_rfid: printer agent does not support the command";
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
    return command_with_dialog(m_agent->command_ams_refresh_rfid(get_dev_id(), ams_id, slot_id, MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

int MachineObject::command_start_camera()
{
    if (!m_agent) return -1;
    return m_agent->command_start_camera(get_dev_id());
}


int MachineObject::command_ams_select_tray(std::string tray_id)
{
    if (!m_agent) return -1;
    if (!printer_supports_command("print.ams_change_filament")) {
        BOOST_LOG_TRIVIAL(warning) << "command_ams_select_tray: printer agent does not support the command";
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
    return command_with_dialog(m_agent->command_ams_select_tray(get_dev_id(), tray_id, MachineObject::m_sequence_id++, is_lan_mode_printer()));
}

int MachineObject::command_ams_control(std::string action)
{
    if (!printer_supports_command("print.ams_control")) {
        BOOST_LOG_TRIVIAL(warning) << "command_ams_control: printer agent does not support the command";
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
    if (action == "resume" && check_resume_condition()) return 0;

    //valid actions
    if (action == "resume" || action == "reset" || action == "pause" || action == "done" || action == "abort") {
        json j = OPCP::print::ams_control(MachineObject::m_sequence_id++, action);
        return this->publish_json(j);
    }
    return -1;
}

int MachineObject::command_ams_drying_stop()
{
    if (!printer_supports_command("print.auto_stop_ams_dry")) {
        BOOST_LOG_TRIVIAL(warning) << "command_ams_drying_stop: printer agent does not support the command";
        return command_with_dialog(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
    json j = OPCP::print::auto_stop_ams_dry(MachineObject::m_sequence_id++);
    return this->publish_json(j);
}

int MachineObject::command_start_extrusion_cali(int tray_index, int nozzle_temp, int bed_temp, float max_volumetric_speed, std::string setting_id)
{
    BOOST_LOG_TRIVIAL(trace) << "extrusion_cali: tray_id = " << tray_index << ", nozzle_temp = " << nozzle_temp << ", bed_temp = " << bed_temp
                            << ", max_volumetric_speed = " << max_volumetric_speed;

    json j;
    j["print"]["command"] = "extrusion_cali";
    j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["tray_id"] = tray_index;
    //j["print"]["setting_id"] = setting_id;
    //j["print"]["name"] = "";
    j["print"]["nozzle_temp"] = nozzle_temp;
    j["print"]["bed_temp"] = bed_temp;
    j["print"]["max_volumetric_speed"] = max_volumetric_speed;

    // enter extusion cali
    last_extrusion_cali_start_time = std::chrono::system_clock::now();
    BOOST_LOG_TRIVIAL(trace) << "extrusion_cali: " << j.dump();
    return this->publish_json(j);
}

int MachineObject::command_stop_extrusion_cali()
{
    BOOST_LOG_TRIVIAL(trace) << "extrusion_cali: stop";
    if (is_in_extrusion_cali()) {
        return command_task_abort();
    }
    return 0;
}

int MachineObject::command_extrusion_cali_set(int tray_index, std::string setting_id, std::string name, float k, float n, int bed_temp, int nozzle_temp, float max_volumetric_speed)
{
    BOOST_LOG_TRIVIAL(trace) << "extrusion_cali: tray_id = " << tray_index << ", setting_id = " << setting_id << ", k = " << k
                            << ", n = " << n;
    // An OPCP printer stores pressure-advance values only in its table, which it keeps while it
    // reports a cali_version of 0 or more; the single-slot form is not sent to it (OPCP 05,
    // Calibration).
    if (is_opcp()) {
        BOOST_LOG_TRIVIAL(warning) << "extrusion_cali_set: an OPCP printer takes only the table form";
        return -1;
    }
    json j;
    j["print"]["command"] = "extrusion_cali_set";
    j["print"]["sequence_id"]   = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["tray_id"]       = tray_index;
    //j["print"]["setting_id"]    = setting_id;
    //j["print"]["name"]          = name;
    j["print"]["k_value"]       = k;
    j["print"]["n_coef"]        = 1.4f;     // fixed n
    //j["print"]["n_coef"]        = n;
    if (bed_temp >= 0 && nozzle_temp >= 0 && max_volumetric_speed >= 0) {
        j["print"]["bed_temp"]      = bed_temp;
        j["print"]["nozzle_temp"]   = nozzle_temp;
        j["print"]["max_volumetric_speed"] = max_volumetric_speed;
    }
    return this->publish_json(j);
}


int MachineObject::command_set_printing_speed(DevPrintingSpeedLevel lvl)
{
    json j = OPCP::print::print_speed(MachineObject::m_sequence_id++, static_cast<int>(lvl));

    return this->publish_json(j);
}

int MachineObject::command_set_printing_option(bool auto_recovery)
{
    int print_option = (int)auto_recovery << (int)PRINT_OP_AUTO_RECOVERY;
    json j = OPCP::print::print_option_auto_recovery(MachineObject::m_sequence_id++, print_option, auto_recovery);

    return this->publish_json(j);
}

// An OPCP printer is sent the blob and air-printing detections only while its manifest offers them (OPCP 05,
// print.print_option).
int MachineObject::command_nozzle_blob_detect(bool nozzle_blob_detect)
{
    if (is_opcp() && !is_support_nozzle_blob_detection)
        return -1;
    json j = OPCP::print::print_option(MachineObject::m_sequence_id++, "nozzle_blob_detect", nozzle_blob_detect);
    nozzle_blob_detection_enabled = nozzle_blob_detect;
    nozzle_blob_detection_hold_start = time(nullptr);
    return this->publish_json(j);
}

int MachineObject::command_set_prompt_sound(bool prompt_sound){
    json j = OPCP::print::print_option(MachineObject::m_sequence_id++, "sound_enable", prompt_sound);
    return this->publish_json(j);
}

int MachineObject::command_set_filament_tangle_detect(bool filament_tangle_detect) {
    json j = OPCP::print::print_option(MachineObject::m_sequence_id++, "filament_tangle_detect", filament_tangle_detect);
    return this->publish_json(j);
}

int MachineObject::command_ams_switch_filament(bool switch_filament)
{
    json j = OPCP::print::print_option(MachineObject::m_sequence_id++, "auto_switch_filament", switch_filament);
    m_fila_system->GetAmsSystemSetting().SetAutoRefillEnabled(switch_filament);
    BOOST_LOG_TRIVIAL(trace) << "command_ams_filament_settings:" << switch_filament;
    ams_switch_filament_start = time(nullptr);

    return this->publish_json(j);
}

int MachineObject::command_ams_air_print_detect(bool air_print_detect)
{
    if (is_opcp() && !is_support_air_print_detection)
        return -1;
    json j = OPCP::print::print_option(MachineObject::m_sequence_id++, "air_print_detect", air_print_detect);
    ams_air_print_status     = air_print_detect;
    ams_air_print_hold_start = time(nullptr);
    BOOST_LOG_TRIVIAL(trace) << "command_ams_air_print_detect:" << air_print_detect;

    return this->publish_json(j);
}


int MachineObject::command_axis_control(std::string axis, double unit, double input_val, int speed)
{
    if (!m_agent) return -1;
    return command_with_dialog(m_agent->command_axis_control(get_dev_id(), axis, unit, input_val, speed, is_core_xy(),
                                                             m_support_mqtt_axis_control, MachineObject::m_sequence_id++,
                                                             is_lan_mode_printer()));
}

int MachineObject::command_extruder_control(int nozzle_id, double val)
{
    json j = OPCP::print::set_extrusion_length(MachineObject::m_sequence_id++, nozzle_id, static_cast<int>(val));
    return this->publish_json(j);
}

bool MachineObject::is_support_command_calibration()
{
    if (get_printer_series() == PrinterSeries::SERIES_X1) {
        auto ap_ver_it = module_vers.find("rv1126");
        if (ap_ver_it != module_vers.end()) {
            if (ap_ver_it->second.sw_ver.compare("00.00.15.79") < 0)
                return false;
        }
    }
    return true;
}

int MachineObject::command_start_calibration(bool vibration, bool bed_leveling, bool xcam_cali, bool motor_noise, bool nozzle_cali, bool bed_cali, bool clumppos_cali)
{
    if (!is_support_command_calibration()) {
        // fixed gcode file
        json j;
        j["print"]["command"] = "gcode_file";
        j["print"]["param"] = "/usr/etc/print/auto_cali_for_user.gcode";
        j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
        return this->publish_json(j);
    } else {
        json j;
        j["print"]["command"] = "calibration";
        j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
        j["print"]["option"]  = +   (clumppos_cali ? 1 << 6 : 0)
                                +   (bed_cali     ? 1 << 5 : 0)
                                +   (nozzle_cali  ? 1 << 4 : 0)
                                +   (motor_noise  ? 1 << 3 : 0)
                                +   (vibration    ? 1 << 2 : 0)
                                +   (bed_leveling ? 1 << 1 : 0)
                                +   (xcam_cali    ? 1 << 0 : 0);
        return this->publish_json(j);
    }
}

int MachineObject::command_start_pa_calibration(const X1CCalibInfos &pa_data, int mode)
{
    CNumericLocalesSetter locales_setter;

    pa_calib_results.clear();
    json j;
    j["print"]["command"]         = "extrusion_cali";
    j["print"]["sequence_id"]     = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(pa_data.calib_datas[0].nozzle_diameter);
    j["print"]["mode"]            = mode;

    std::string filament_ids;
    for (int i = 0; i < pa_data.calib_datas.size(); ++i) {
        // An OPCP entry names its slot by ams_id and slot_id alone (OPCP 06, Calibration commands).
        if (!is_opcp())
            j["print"]["filaments"][i]["tray_id"]          = pa_data.calib_datas[i].tray_id;
        j["print"]["filaments"][i]["extruder_id"]          = pa_data.calib_datas[i].extruder_id;
        j["print"]["filaments"][i]["bed_temp"]             = pa_data.calib_datas[i].bed_temp;
        j["print"]["filaments"][i]["filament_id"]          = pa_data.calib_datas[i].filament_id;
        j["print"]["filaments"][i]["setting_id"]           = pa_data.calib_datas[i].setting_id;
        j["print"]["filaments"][i]["nozzle_temp"]          = pa_data.calib_datas[i].nozzle_temp;
        j["print"]["filaments"][i]["ams_id"]               = pa_data.calib_datas[i].ams_id;
        j["print"]["filaments"][i]["slot_id"]              = pa_data.calib_datas[i].slot_id;
        j["print"]["filaments"][i]["nozzle_id"]            = _generate_nozzle_id(pa_data.calib_datas[i].nozzle_volume_type,to_string_nozzle_diameter(pa_data.calib_datas[i].nozzle_diameter)).ToStdString();
        j["print"]["filaments"][i]["nozzle_diameter"]      = to_string_nozzle_diameter(pa_data.calib_datas[i].nozzle_diameter);
        j["print"]["filaments"][i]["max_volumetric_speed"] = std::to_string(pa_data.calib_datas[i].max_volumetric_speed);

        if (i > 0) filament_ids += ",";
        filament_ids += pa_data.calib_datas[i].filament_id;
    }

    BOOST_LOG_TRIVIAL(info) << "extrusion_cali: " << j.dump();

    return this->publish_json(j);
}

int MachineObject::command_set_pa_calibration(const std::vector<PACalibResult> &pa_calib_values, bool is_auto_cali)
{
    CNumericLocalesSetter locales_setter;

    if (pa_calib_values.size() > 0) {
        json j;
        j["print"]["command"]     = "extrusion_cali_set";
        j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
        j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(pa_calib_values[0].nozzle_diameter);

        for (int i = 0; i < pa_calib_values.size(); ++i) {
            // An OPCP entry names its slot by ams_id and slot_id alone, and a new entry carries
            // cali_idx -1 (OPCP 05, print.extrusion_cali_set; OPCP 06, Calibration commands).
            if (is_opcp()) {
                j["print"]["filaments"][i]["cali_idx"] = std::max(pa_calib_values[i].cali_idx, -1);
            } else {
                if (pa_calib_values[i].cali_idx >= 0)
                    j["print"]["filaments"][i]["cali_idx"] = pa_calib_values[i].cali_idx;
                j["print"]["filaments"][i]["tray_id"] = pa_calib_values[i].tray_id;
            }
            j["print"]["filaments"][i]["extruder_id"] = pa_calib_values[i].extruder_id;
            // An entry read from an OPCP printer's table keeps the nozzle label the printer gave it.
            j["print"]["filaments"][i]["nozzle_id"]   = is_opcp() && !pa_calib_values[i].nozzle_id.empty() ?
                                                            pa_calib_values[i].nozzle_id :
                                                            _generate_nozzle_id(pa_calib_values[i].nozzle_volume_type, to_string_nozzle_diameter(pa_calib_values[i].nozzle_diameter)).ToStdString();
            j["print"]["filaments"][i]["nozzle_diameter"] = to_string_nozzle_diameter(pa_calib_values[i].nozzle_diameter);
            int ams_id  = pa_calib_values[i].ams_id;
            int slot_id = pa_calib_values[i].slot_id;
            if ((ams_id < 0 || slot_id < 0) && pa_calib_values[i].tray_id >= 0) {
                const int tray_id = pa_calib_values[i].tray_id;
                if (is_opcp()) {
                    if (is_opcp_spool_holder(tray_id)) {
                        ams_id  = tray_id;
                        slot_id = 0;
                    } else {
                        ams_id  = tray_id >> 8;
                        slot_id = tray_id & 0xFF;
                    }
                } else {
                    const auto tray_map = m_fila_system->GetTrayIndexMap();
                    if (const auto map_it = tray_map.find(tray_id); map_it != tray_map.end()) {
                        ams_id  = map_it->second.first;
                        slot_id = map_it->second.second;
                    }
                }
            }
            // Never fabricate address (0,0) for a row that reported none, including a history edit.
            if (ams_id >= 0 && slot_id >= 0) {
                j["print"]["filaments"][i]["ams_id"]  = ams_id;
                j["print"]["filaments"][i]["slot_id"] = slot_id;
            }
            j["print"]["filaments"][i]["filament_id"] = pa_calib_values[i].filament_id;
            j["print"]["filaments"][i]["setting_id"]  = pa_calib_values[i].setting_id;
            j["print"]["filaments"][i]["name"]        = pa_calib_values[i].name;
            j["print"]["filaments"][i]["k_value"]     = std::to_string(pa_calib_values[i].k_value);
            if (is_auto_cali)
                j["print"]["filaments"][i]["n_coef"] = std::to_string(pa_calib_values[i].n_coef);
            else
                j["print"]["filaments"][i]["n_coef"]  = "0.0";
            if (pa_calib_values[i].nozzle_pos_id >= 0) {
                j["print"]["filaments"][i]["nozzle_pos"] = pa_calib_values[i].nozzle_pos_id;
                j["print"]["filaments"][i]["nozzle_sn"]  = pa_calib_values[i].nozzle_sn;
            }
        }

        BOOST_LOG_TRIVIAL(info) << "extrusion_cali_set: " << j.dump();
        return this->publish_json(j);
    }

    return -1;
}

int MachineObject::command_delete_pa_calibration(const PACalibIndexInfo& pa_calib)
{
    json j;
    j["print"]["command"]         = "extrusion_cali_del";
    j["print"]["sequence_id"]     = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["extruder_id"]     = pa_calib.extruder_id;
    // An OPCP entry's nozzle label goes back as the printer gave it, and an entry it filed under none
    // names none (OPCP 05, Calibration).
    if (!is_opcp())
        j["print"]["nozzle_id"] = _generate_nozzle_id(pa_calib.nozzle_volume_type, to_string_nozzle_diameter(pa_calib.nozzle_diameter)).ToStdString();
    else if (!pa_calib.nozzle_id.empty())
        j["print"]["nozzle_id"] = pa_calib.nozzle_id;
    j["print"]["filament_id"]     = pa_calib.filament_id;
    j["print"]["cali_idx"]        = pa_calib.cali_idx;
    if (pa_calib.nozzle_pos_id >= 0) {
        j["print"]["nozzle_pos"] = pa_calib.nozzle_pos_id;
        j["print"]["nozzle_sn"]  = pa_calib.nozzle_sn;
    }
    j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(pa_calib.nozzle_diameter);

    BOOST_LOG_TRIVIAL(info) << "extrusion_cali_del: " << j.dump();
    return this->publish_json(j);
}

bool MachineObject::supports_full_pa_calib_table() const
{
    // Bambu Studio MachineObject::supports_full_pa_calib_table(): multi-extruder and nozzle-rack printers
    // are asked for the whole PA table (no nozzle_diameter / extruder_id / nozzle_id) and filtered client-side.
    if (is_multi_extruders())
        return true;

    if (!m_nozzle_system)
        return false;

    auto rack = m_nozzle_system->GetNozzleRack();
    if (rack && rack->IsSupported())
        return true;

    // Orca: the H3C reports rack nozzles in device.nozzle.info; treat that as a rack even if the function bit is not set
    return !m_nozzle_system->GetRackNozzles().empty();
}

int MachineObject::command_get_pa_calibration_tab(const PACalibExtruderInfo &calib_info)
{
    // An OPCP printer's table is read whole, whichever diameter or tool the caller shows: each view picks its
    // entries from it, and the version it claims is then the whole table's (OPCP 05, print.extrusion_cali_get).
    if (is_opcp())
        return command_get_opcp_pa_table();
    reset_pa_cali_history_result();
    pa_tab_reads.clear();
    pa_tab_filters.clear();
    pa_tab_read_succeeded = false;
    pa_tab_by_diameter    = false;
    pa_tab_diameters.clear();
    pa_tab_whole_read = -1;
    return publish_pa_tab_read(calib_info);
}

// The whole table, every filament's entries for every nozzle diameter, each entry naming its own: the slot
// dialog picks a tool's entries from it, so a nozzle swap, which leaves cali_version as it is, needs no new
// read (OPCP 05, print.extrusion_cali_get).
int MachineObject::command_get_opcp_pa_table()
{
    reset_pa_cali_history_result();
    pa_tab_reads.clear();
    pa_tab_filters.clear();
    pa_tab_read_succeeded = false;
    pa_tab_by_diameter    = false;
    pa_tab_diameters.clear();

    const int sequence_id = MachineObject::m_sequence_id++;
    json      j;
    j["print"]["command"]     = "extrusion_cali_get";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    j["print"]["filament_id"] = "";
    BOOST_LOG_TRIVIAL(info) << "extrusion_cali_get: " << j.dump();
    request_tab_from_bbs = true;
    pa_tab_whole_read    = sequence_id;
    pa_tab_reads.insert(sequence_id);
    pa_tab_filters[sequence_id] = PaTabFilter{};
    const int rc = this->publish_json(j);
    if (rc != 0) {
        pa_tab_reads.erase(sequence_id);
        pa_tab_filters.erase(sequence_id);
        if (sequence_id == pa_tab_whole_read)
            pa_tab_whole_read = -1;
    }
    return rc;
}

int MachineObject::command_get_new_opcp_pa_diameters()
{
    if (!pa_tab_by_diameter)
        return 0;
    std::vector<float> diameters = m_nozzle_system->GetOpcpNozzleDiameters();
    if (diameters.empty())
        diameters.push_back(m_extder_system->GetNozzleDiameter(0));
    int result = 0;
    for (const float diameter : diameters) {
        if (!pa_tab_diameters.insert(std::lround(diameter * 100.0f)).second)
            continue;
        PACalibExtruderInfo calib_info;
        calib_info.nozzle_diameter        = diameter;
        calib_info.use_extruder_id        = false;
        calib_info.use_nozzle_volume_type = false;
        if (publish_pa_tab_read(calib_info) != 0)
            result = -1;
    }
    return result;
}

int MachineObject::publish_pa_tab_read(const PACalibExtruderInfo &calib_info)
{
    const int sequence_id = MachineObject::m_sequence_id++;
    // Bambu Studio PrepareFetchQueue(): the full-table fetch clears use_nozzle_diameter, use_extruder_id and use_nozzle_volume_type.
    // A native OPCP by-diameter read is not a full-table request: it still sends the diameter.
    const bool full_table   = supports_full_pa_calib_table() && !is_opcp();

    json j;
    j["print"]["command"]         = "extrusion_cali_get";
    j["print"]["sequence_id"]     = std::to_string(sequence_id);
    j["print"]["filament_id"]     = calib_info.filament_id;
    if (!full_table && calib_info.use_extruder_id)
        j["print"]["extruder_id"] = calib_info.extruder_id;
    if (!full_table && calib_info.use_nozzle_volume_type)
        j["print"]["nozzle_id"] = _generate_nozzle_id(calib_info.nozzle_volume_type, to_string_nozzle_diameter(calib_info.nozzle_diameter)).ToStdString();
    if (!full_table)
        j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(calib_info.nozzle_diameter);

    if (!full_table && calib_info.nozzle_pos_id >= 0) {
        j["print"]["nozzle_pos"] = calib_info.nozzle_pos_id;
        j["print"]["nozzle_sn"]  = calib_info.nozzle_sn;
    }

    BOOST_LOG_TRIVIAL(info) << "extrusion_cali_get: " << j.dump();
    request_tab_from_bbs = true;
    // Register the request for every agent: the shared OPCP reply handler requires a correlated
    // sequence id, including for translated BBL calibration-history and cali_version refreshes.
    pa_tab_reads.insert(sequence_id);
    if (full_table)
        pa_tab_whole_read = sequence_id;
    if (!calib_info.full_table_unfiltered &&
        (calib_info.nozzle_diameter > 0.0f || calib_info.use_extruder_id)) {
        PaTabFilter filter;
        filter.nozzle_diameter = calib_info.nozzle_diameter;
        filter.use_extruder_id = calib_info.use_extruder_id;
        filter.extruder_id     = calib_info.use_extruder_id ? calib_info.extruder_id : -1;
        pa_tab_filters[sequence_id] = filter;
    }
    const int rc = this->publish_json(j);
    if (rc != 0) {
        pa_tab_reads.erase(sequence_id);
        pa_tab_filters.erase(sequence_id);
        if (sequence_id == pa_tab_whole_read)
            pa_tab_whole_read = -1;
    }
    return rc;
}

int MachineObject::command_get_pa_calibration_result(float nozzle_diameter)
{
    json j;
    j["print"]["command"]         = "extrusion_cali_get_result";
    j["print"]["sequence_id"]     = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(nozzle_diameter);

    BOOST_LOG_TRIVIAL(info) << "extrusion_cali_get_result: " << j.dump();
    return this->publish_json(j);
}

int MachineObject::commnad_select_pa_calibration(const PACalibIndexInfo& pa_calib_info)
{
    json j;
    j["print"]["command"]         = "extrusion_cali_sel";
    j["print"]["sequence_id"]     = std::to_string(MachineObject::m_sequence_id++);
    if (!is_opcp())
        j["print"]["tray_id"]     = pa_calib_info.tray_id;
    j["print"]["ams_id"]          = pa_calib_info.ams_id;
    j["print"]["slot_id"]         = pa_calib_info.slot_id;
    j["print"]["cali_idx"]        = pa_calib_info.cali_idx;
    j["print"]["filament_id"]     = pa_calib_info.filament_id;
    if (pa_calib_info.nozzle_pos_id >= 0) {
        j["print"]["nozzle_pos"] = pa_calib_info.nozzle_pos_id;
        j["print"]["nozzle_sn"]  = pa_calib_info.nozzle_sn;
    }
    j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(pa_calib_info.nozzle_diameter);

    BOOST_LOG_TRIVIAL(info) << "extrusion_cali_sel: " << j.dump();
    return this->publish_json(j);
}

int MachineObject::command_start_flow_ratio_calibration(const X1CCalibInfos& calib_data)
{
    CNumericLocalesSetter locales_setter;

    if (calib_data.calib_datas.size() > 0) {
        json j;
        j["print"]["command"]     = "flowrate_cali";
        j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
        // An OPCP printer names the first slot, and each entry's, by ams_id and slot_id alone (OPCP
        // 06, Calibration commands).
        if (is_opcp()) {
            j["print"]["ams_id"]  = calib_data.calib_datas[0].ams_id;
            j["print"]["slot_id"] = calib_data.calib_datas[0].slot_id;
        } else {
            j["print"]["tray_id"] = calib_data.calib_datas[0].tray_id;
        }
        j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(calib_data.calib_datas[0].nozzle_diameter);

        std::string filament_ids;
        for (int i = 0; i < calib_data.calib_datas.size(); ++i) {
            if (!is_opcp())
                j["print"]["filaments"][i]["tray_id"]          = calib_data.calib_datas[i].tray_id;
            j["print"]["filaments"][i]["bed_temp"]             = calib_data.calib_datas[i].bed_temp;
            j["print"]["filaments"][i]["filament_id"]          = calib_data.calib_datas[i].filament_id;
            j["print"]["filaments"][i]["setting_id"]           = calib_data.calib_datas[i].setting_id;
            j["print"]["filaments"][i]["nozzle_temp"]          = calib_data.calib_datas[i].nozzle_temp;
            j["print"]["filaments"][i]["def_flow_ratio"]       = std::to_string(calib_data.calib_datas[i].flow_rate);
            j["print"]["filaments"][i]["max_volumetric_speed"] = std::to_string(calib_data.calib_datas[i].max_volumetric_speed);
            j["print"]["filaments"][i]["extruder_id"]          = calib_data.calib_datas[i].extruder_id;
            j["print"]["filaments"][i]["ams_id"]               = calib_data.calib_datas[i].ams_id;
            j["print"]["filaments"][i]["slot_id"]              = calib_data.calib_datas[i].slot_id;

            if (i > 0)
                filament_ids += ",";
            filament_ids += calib_data.calib_datas[i].filament_id;
        }

        BOOST_LOG_TRIVIAL(info) << "flowrate_cali: " << j.dump();
        return this->publish_json(j);
    }
    return -1;
}

int MachineObject::command_get_flow_ratio_calibration_result(float nozzle_diameter)
{
    json j;
    j["print"]["command"]         = "flowrate_get_result";
    j["print"]["sequence_id"]     = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["nozzle_diameter"] = to_string_nozzle_diameter(nozzle_diameter);

    BOOST_LOG_TRIVIAL(info) << "flowrate_get_result: " << j.dump();
    return this->publish_json(j);
}

bool MachineObject::offers_camera_recording() const
{
    return has_ipcam && (!is_opcp() || m_storage->get_sdcard_state() == DevStorage::SdcardState::HAS_SDCARD_NORMAL);
}

int MachineObject::command_ipcam_record(bool on_off)
{
    BOOST_LOG_TRIVIAL(info) << "command_ipcam_record = " << on_off;
    json j = OPCP::camera::ipcam_record_set(MachineObject::m_sequence_id++, on_off);
    camera_recording_ctl_start          = time(nullptr);
    this->camera_recording_when_printing = on_off;
    return this->publish_json(j);
}

int MachineObject::command_ipcam_timelapse(bool on_off)
{
    BOOST_LOG_TRIVIAL(info) << "command_ipcam_timelapse " << on_off;
    const int sequence_id = MachineObject::m_sequence_id++;
    json      j           = OPCP::camera::ipcam_timelapse(sequence_id, on_off);
    camera_timelapse_sequence_id    = sequence_id;
    camera_timelapse_before_request = camera_timelapse;
    camera_timelapse_hold_count = HOLD_COUNT_CAMERA;
    this->camera_timelapse = on_off;
    return this->publish_json(j);
}

int MachineObject::command_ipcam_resolution_set(std::string resolution)
{
    BOOST_LOG_TRIVIAL(info) << "command:ipcam_resolution_set" << ", resolution:" << resolution;
    json j = OPCP::camera::ipcam_resolution_set(MachineObject::m_sequence_id++, resolution);
    camera_resolution_hold_count = HOLD_COUNT_CAMERA;
    camera_recording_ctl_start = time(nullptr);
    this->camera_resolution = resolution;
    return this->publish_json(j);
}

int MachineObject::command_xcam_control(std::string module_name, bool on_off, std::string lvl)
{
    json j = OPCP::xcam::xcam_control_set(MachineObject::m_sequence_id++, module_name, on_off, lvl);

    BOOST_LOG_TRIVIAL(info) << "command:xcam_control_set" << ", module_name:" << module_name << ", control:" << on_off << ", halt_print_sensitivity:" << lvl;
    return this->publish_json(j);
}

int MachineObject::command_ack_proceed(json& proceed) {
    if (proceed["command"].empty()) return -1;

    proceed["err_code"] = 0;
    if (proceed.contains("err_ignored")) {
        proceed["err_ignored"].push_back(proceed["err_index"]);
    } else {
        proceed["err_ignored"] = std::vector<int>{proceed["err_index"]};
    }

    for (auto& item : proceed["err_ignored"]) {
        json error_item;
        error_item["idx"] = item.get<int>();
        error_item["mode"] = 0;
        proceed["rm_idx"].push_back(error_item);
    }

    proceed["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);

    json j;
    j["print"] = proceed;
    return this->publish_json(j);
}

bool MachineObject::is_timelapse_storage_low(const std::string& storage) const
{
    return m_storage && m_storage->is_timelapse_storage_low(storage);
}

int MachineObject::command_ipcam_check_timelapse_storage(const std::string& storage, int total_layer)
{
    timelapse_check_sequence_id = MachineObject::m_sequence_id++;
    json j = OPCP::camera::timelapse_storage_check(timelapse_check_sequence_id, storage, total_layer);
    return this->publish_json(j);
}

int MachineObject::command_ipcam_delete_oldest_timelapse(const std::string& storage, int total_layer)
{
    timelapse_delete_sequence_id = MachineObject::m_sequence_id++;
    timelapse_delete_done        = false;
    json j = OPCP::camera::delete_oldest_timelapse(timelapse_delete_sequence_id, storage, total_layer);
    return this->publish_json(j);
}

bool MachineObject::can_skip_air_purification() const
{
    return is_opcp() && stage_curr == 66 && !stage_list_info.empty() && printer_supports_command("print.close_air_filt");
}

int MachineObject::command_purification_disable()
{
    json j = OPCP::print::close_air_filter(MachineObject::m_sequence_id++);

    return this->publish_json(j, 1);
}

int MachineObject::command_dont_remind_next_time(json& mqtt_guard_json)
{
    if (!mqtt_guard_json.contains("command") ||
        !mqtt_guard_json.contains("err_index") ||
        mqtt_guard_json["err_index"].empty()) return -1;

    json j;
    j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);

    try {
        j["print"]["command"] = mqtt_guard_json["command"].get<std::string>();
        int err_index = mqtt_guard_json["err_index"].get<int>();

        if (mqtt_guard_json.contains("err_ignored") &&
            mqtt_guard_json["err_ignored"].is_array()) {
            j["print"]["err_ignored"] = mqtt_guard_json["err_ignored"];
            j["print"]["err_ignored"].push_back(err_index);
        } else {
            j["print"]["err_ignored"] = std::vector<int>{err_index};
        }

        for (auto& item : j["print"]["err_ignored"]) {
            if (!item.is_number_integer()) continue;

            json item_json;
            item_json["idx"] = item.get<int>();
            item_json["mode"] = 1; // 1-next time ignore, 2-always ignore
            j["print"]["rm_idx"].push_back(item_json);
        }
    } catch (const json::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "JSON parsing error in command_dont_remind_next_time: " << e.what();
        return -1;
    }

    return this->publish_json(j, 1);
}

int MachineObject::command_xcam_control_ai_monitoring(bool on_off, std::string lvl)
{

    xcam_ai_monitoring = on_off;
    xcam_ai_monitoring_hold_start  = time(nullptr);
    xcam_ai_monitoring_sensitivity = lvl;
    return command_xcam_control("printing_monitor", on_off, lvl);
}

// refine printer function options
int MachineObject::command_xcam_control_spaghetti_detection(bool on_off, std::string lvl)
{

    xcam_spaghetti_detection       = on_off;
    xcam_ai_monitoring_hold_start  = time(nullptr);
    xcam_spaghetti_detection_sensitivity = lvl;
    return command_xcam_control("spaghetti_detector", on_off, lvl);
}

int MachineObject::command_xcam_control_purgechutepileup_detection(bool on_off, std::string lvl)
{

    xcam_purgechutepileup_detection = on_off;
    xcam_ai_monitoring_hold_start  = time(nullptr);
    xcam_purgechutepileup_detection_sensitivity = lvl;
    return command_xcam_control("pileup_detector", on_off, lvl);
}

int MachineObject::command_xcam_control_nozzleclumping_detection(bool on_off, std::string lvl)
{

    xcam_nozzleclumping_detection  = on_off;
    xcam_ai_monitoring_hold_start  = time(nullptr);
    xcam_nozzleclumping_detection_sensitivity = lvl;
    return command_xcam_control("clump_detector", on_off, lvl);
}

int MachineObject::command_xcam_control_airprinting_detection(bool on_off, std::string lvl)
{

    xcam_airprinting_detection     = on_off;
    xcam_ai_monitoring_hold_start  = time(nullptr);
    xcam_airprinting_detection_sensitivity = lvl;
    return command_xcam_control("airprint_detector", on_off, lvl);
}

int MachineObject::command_xcam_control_buildplate_marker_detector(bool on_off)
{
    xcam_buildplate_marker_detector = on_off;
    xcam_buildplate_marker_hold_start = time(nullptr);
    return command_xcam_control("buildplate_marker_detector", on_off);
}

int MachineObject::command_xcam_control_first_layer_inspector(bool on_off, bool print_halt)
{
    xcam_first_layer_inspector = on_off;
    xcam_first_layer_hold_start = time(nullptr);
    return command_xcam_control("first_layer_inspector", on_off);
}

int MachineObject::command_xcam_control_auto_recovery_step_loss(bool on_off)
{
    xcam_auto_recovery_step_loss = on_off;
    xcam_auto_recovery_hold_start = time(nullptr);
    return command_set_printing_option(on_off);
}

int MachineObject::command_xcam_control_allow_prompt_sound(bool on_off)
{
    xcam_allow_prompt_sound = on_off;
    xcam_prompt_sound_hold_start = time(nullptr);
    return command_set_prompt_sound(on_off);
}

int MachineObject::command_xcam_control_filament_tangle_detect(bool on_off)
{
    xcam_filament_tangle_detect = on_off;
    xcam_filament_tangle_detect_hold_start = time(nullptr);
    return command_set_filament_tangle_detect(on_off);
}

void MachineObject::set_bind_status(std::string status)
{
    bind_user_name = status;
}

std::string MachineObject::get_bind_str()
{
    std::string default_result = "N/A";
    if (bind_user_name.compare("null") == 0) {
        return "Free";
    }
    else if (!bind_user_name.empty()) {
        return bind_user_name;
    }
    return default_result;
}

bool MachineObject::can_print()
{
    if (print_status.compare("RUNNING") == 0) {
        return false;
    }
    if (print_status.compare("IDLE") == 0 || print_status.compare("FINISH") == 0) {
        return true;
    }
    return true;
}

bool MachineObject::can_resume()
{
    if (print_status.compare("PAUSE") == 0)
        return true;
    return false;
}

bool MachineObject::can_pause()
{
    if (print_status.compare("RUNNING") == 0)
        return true;
    return false;
}

bool MachineObject::can_abort()
{
    return MachineObject::is_in_printing_status(print_status);
}

bool MachineObject::is_in_printing_status(std::string status)
{
    if (status.compare("PAUSE") == 0
        || status.compare("RUNNING") == 0
        || status.compare("SLICING") == 0
        || status.compare("PREPARE") == 0) {
        return true;
    }
    return false;
}


bool MachineObject::is_in_printing()
{
    /* use print_status if print_status is valid */
    if (!print_status.empty())
        return MachineObject::is_in_printing_status(print_status);
    else {
        return MachineObject::is_in_printing_status(iot_print_status);
    }
    return false;
}

bool MachineObject::is_in_prepare()
{
    return print_status == "PREPARE";
}

bool MachineObject::is_in_printing_pause() const
{
    return print_status == "PAUSE";
}

bool MachineObject::is_printing_finished()
{
    if (print_status.compare("FINISH") == 0
        || print_status.compare("FAILED") == 0) {
        return true;
    }
    return false;
}

bool MachineObject::is_core_xy()
{
    if (get_printer_arch() == PrinterArch::ARCH_CORE_XY)
        return true;
    return false;
}

void MachineObject::reset_update_time()
{
    BOOST_LOG_TRIVIAL(trace) << "reset reset_update_time, dev_id =" << dev_id;
    last_update_time = std::chrono::system_clock::now();
    subscribe_counter = SUBSCRIBE_RETRY_COUNT;
}

void MachineObject::reset()
{
    BOOST_LOG_TRIVIAL(trace) << "reset dev_id=" << dev_id;
    m_opcp_notices = {};
    m_access_code_requests.clear();
    last_update_time = std::chrono::system_clock::now();
    subscribe_counter = SUBSCRIBE_RETRY_COUNT;
    m_push_count = 0;
    m_full_msg_count = 0;
    is_220V_voltage = false;
    is_220V_voltage_measured = false;
    m_opcp_manifest_received = false;
    m_firmware_support_print_tpu_left.reset();
    get_version_retry = 0;
    camera_recording = false;
    camera_recording_when_printing = false;
    camera_timelapse = false;
    //camera_resolution = "";
    printing_speed_mag = 100;
    gcode_file_prepare_percent = 0;
    iot_print_status = "";
    print_status = "";
    last_opcp_print_status.clear();
    m_new_ver_list_exist = false;
    network_wired = false;
    dev_connection_name = "";
    job_id_ = "";
    jobState_ = 0;
    m_plate_index = -1;
    device_cert_installed = false;
    clear_auto_nozzle_mapping();// reset nozzle mapping

    // reset print_json state; a reconnect may bind this object to a different agent.
    json empty_j;
    print_json.diff2all_base_reset(empty_j);

    for (auto i = 0; i < vt_slot.size(); i++) {
        vt_slot[i].reset();
    }
    // keep only the main virtual slot (drops deputy and any extra virtual slots)
    if (vt_slot.size() > 1) {
        vt_slot.erase(vt_slot.begin() + 1, vt_slot.end());
    }
    // why: reset reuses MachineObject, so release its lazy subtask
    // before dropping the pointer to prevent reconnect leaks.
    if (subtask_) {
        delete subtask_;
        subtask_ = nullptr;
    }
    has_extra_flow_type = false;
    has_nozzle_flow_type_info = false;
    m_partskip_ids.clear();

    // An OPCP printer's reconnect starts from one tool with no nozzle, so no tool or nozzle of the
    // previous session shows until the printer reports again. The constructor resets before it
    // creates them.
    if (is_opcp()) {
        if (m_extder_system)
            ExtderSystemParser::ResetToSingleTool(m_extder_system);
        if (m_nozzle_system)
            DevNozzleSystemParser::ClearOpcp(m_nozzle_system);
    }
    m_homed_axes.reset();
    m_home_state.reset();
    reset_opcp_extensions();
}

void MachineObject::set_print_state(std::string status)
{
    const bool changed = (print_status != status);
    if (is_in_printing_status(status) && !is_in_printing_status(print_status))
        ++job_start_count;
    print_status = status;
    if (changed) {
        LifecycleEventContext ctx;
        ctx.name  = dev_id;
        ctx.code  = LifecycleEvtCode::Ok;
        ctx.msg   = print_status;
        fire_lifecycle_event(LifecycleEvent::PrintStateChanged, ctx);
    }
}

// why: printer agents can report progress without BBL cloud task identity.
void MachineObject::update_print_progress(const json& value)
{
    if (value.is_string()) {
        const std::string progress = value.get<std::string>();
        int              parsed_progress;
        const auto       result = std::from_chars(progress.data(), progress.data() + progress.size(), parsed_progress);
        if (result.ec != std::errc{} || result.ptr != progress.data() + progress.size())
            return;
        mc_print_percent = parsed_progress;
    } else if (value.is_number_integer())
        mc_print_percent = value.get<int>();
    else
        return;

    if (BBLSubTask* curr_task = get_subtask())
        curr_task->task_progress = mc_print_percent;
}

// Orca: the agents that inherit MoonrakerPrinterAgent's connection and discovery.
static bool connects_through_moonraker_agent(const std::string& agent_id)
{
    return agent_id == MOONRAKER_PRINTER_AGENT_ID || agent_id == QIDI_PRINTER_AGENT_ID ||
           agent_id == SNAPMAKER_PRINTER_AGENT_ID || agent_id == CREALITYPRINT_PRINTER_AGENT_ID;
}

std::string MachineObject::get_web_ui_host() const
{
    // A Moonraker agent's dev_ip carries Moonraker's API port. The web interface is on the
    // printer's default HTTP port. A Creality K2 serves Mainsail on the same port as its proxy to
    // Moonraker, and nothing on the default port, so CrealityPrint keeps the port.
    if (connects_through_moonraker_agent(printer_agent_id) && printer_agent_id != CREALITYPRINT_PRINTER_AGENT_ID)
        return Http::get_host_from_url(get_dev_ip());
    return get_dev_ip();
}

int MachineObject::connect()
{
    if (m_access_revoked || get_dev_ip().empty()) return -1;
    std::string username = m_agent ? m_agent->default_lan_username() : std::string();
    // The stored access code may be the "no API key" sentinel; agents expect an empty credential.
    std::string password = normalize_access_code(get_access_code());

    std::string port;
    std::string input = get_dev_ip();

    bool use_ssl = input.rfind("https", 0) == 0;

    // This strips out the http/https prefix
    std::string host = Http::get_host_from_url(input, &port);
    // Orca: a print host's dev_id is its host:port. Records saved by older builds can hold the
    // bare IP as dev_ip, so take the port from the dev_id rather than falling back to port 80.
    if (port.empty() && connects_through_moonraker_agent(printer_agent_id))
        Http::get_host_from_url(get_dev_id(), &port);
    // A Bambu printer's CA is chosen per device in the connect dialog. Never take it from the
    // selected preset: it may belong to another printer, or come from an imported profile.
    // A local machine saved before agent ids existed belongs to the agent that connects it now.
    const bool  is_bbl  = effective_printer_agent_id() == BBL_PRINTER_AGENT_ID;
    std::string ca_file = is_bbl ? get_ca_file() : std::string();

    if (wxTheApp && GUI::wxGetApp().preset_bundle) {
        const auto& config = GUI::wxGetApp().preset_bundle->printers.get_edited_preset().config;
        if (port.empty())
            port = config.opt_string("printhost_port");
        if (!is_bbl)
            ca_file = config.opt_string("printhost_cafile");

        // Refresh credentials from the matching preset for connections that bypass GUI_App::select_machine().
        const std::string print_host = config.opt_string("print_host");
        if (printer_agent_id == MOONRAKER_PRINTER_AGENT_ID && config.opt_string("printer_agent") == MOONRAKER_PRINTER_AGENT_ID &&
            !print_host.empty() && dev_id_from_address(print_host, config.opt_string("printhost_port")) == get_dev_id()) {
            password = config.opt_string("printhost_apikey");
            use_ssl  = boost::istarts_with(print_host, "https://");
            if (password != get_access_code())
                set_access_code(password);
        }
    }

    if (host.empty())
        host = get_dev_ip();

    if (m_agent) {
        const std::string identity_model = !printer_type.empty() ? printer_type : reported_printer_model;
        if (!identity_model.empty())
            m_agent->set_device_identity(effective_printer_agent_id(), get_dev_id(), identity_model);
        try {
            PrinterConnectionParams params{
                get_dev_id(),
                host,
                port,
                username,
                password,
                use_ssl,
                ca_file
            };
            return m_agent->connect_printer(params);
        } catch (...) {
            ;
        }
    }
    return -1;
}

int MachineObject::disconnect()
{
    if (m_agent) {
        const int result = m_agent->disconnect_printer();
        if (result == 0)
            set_online_state(false);
        return result;
    }
    return -1;
}

bool MachineObject::is_connected()
{
    // An OPCP printer's session and service report their own end (OPCP 02, Keep-alive and liveness), so
    // once one that has reported goes offline it reads disconnected at once, whatever reset the timer
    // since; the next report brings it back.
    if (is_opcp() && !m_is_online && m_push_count > 0)
        return false;

    std::chrono::system_clock::time_point curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_update_time);
    if (diff.count() > DISCONNECT_TIMEOUT) {
        BOOST_LOG_TRIVIAL(trace) << "machine_object: dev_id=" << dev_id <<", diff count = " << diff.count();
        return false;
    }

    if (!is_lan_mode_printer()) {
        NetworkAgent* m_agent = Slic3r::GUI::wxGetApp().getAgent();
        if (m_agent) {
            return m_agent->is_server_connected(Slic3r::GUI::wxGetApp().get_printer_cloud_provider());
        }
    }
    return true;
}

bool MachineObject::is_connecting()
{
    return is_connected() && m_push_count == 0;
}

void MachineObject::set_online_state(bool on_off)
{
    const bool changed = (m_is_online != on_off);
    m_is_online = on_off;
    if (!on_off) {
        m_opcp_notices = {};
        m_active_state = NotActive;
    }
    if (changed) {
        LifecycleEventContext ctx;
        ctx.name  = dev_id;
        ctx.code  = LifecycleEvtCode::Ok;
        ctx.msg   = on_off ? "online" : "offline";
        fire_lifecycle_event(on_off ? LifecycleEvent::DeviceOnline : LifecycleEvent::DeviceOffline, ctx);
    }
}

bool MachineObject::is_info_ready(bool check_version) const
{
    if (check_version && module_vers.empty())
    {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": not ready, failed to check version";
        return false;
    }

    std::chrono::system_clock::time_point curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::microseconds>(last_push_time - curr_time);
    if (m_full_msg_count > 0 && m_push_count > 0 && diff.count() < PUSHINFO_TIMEOUT) {
        return true;
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__
        << ": not ready, m_full_msg_count=" << m_full_msg_count
        << ", m_push_count=" << m_push_count
        << ", diff.count()=" << diff.count()
        << ", dev_id=" << dev_id;
    return false;
}


bool MachineObject::is_security_control_ready() const
{
    return device_cert_installed;
}

std::vector<std::string> MachineObject::get_resolution_supported()
{
    return camera_resolution_supported;
}

std::vector<std::string> MachineObject::get_compatible_machine() const
{
    return DevPrinterConfigUtil::get_compatible_machine(printer_type);
}

bool MachineObject::is_camera_busy_off()
{
    if (get_printer_series() == PrinterSeries::SERIES_P1P)
        return is_in_prepare() || is_in_upgrading();
    return false;
}

int MachineObject::publish_json(const json& json_item, int qos, int flag)
{
    int rtn = 0;
    if (m_agent && !m_agent->owns_agent(printer_agent_id)) {
        rtn = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    } else if (is_lan_mode_printer()) {
        rtn = local_publish_json(json_item.dump(), qos, flag);
    } else {
        rtn = cloud_publish_json(json_item.dump(), qos, flag);
    }

    if (rtn == 0) {
        BOOST_LOG_TRIVIAL(info) << "publish_json: " << json_item.dump() << " code: " << rtn;
    } else {
        BOOST_LOG_TRIVIAL(error) << "publish_json: " << json_item.dump() << " code: " << rtn;
    }

    // why: the agent is the only thing that knows what it can translate, so it reports
    // not-supported in its return value and this - the single funnel every command_* builder
    // passes through - is the one place that turns it into something the user sees. No list of
    // unsupported commands is needed anywhere: an agent that has no case for a command says so.
    if (rtn == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED || rtn == ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE) {
        show_unsupported_dlg(rtn);
    }

    return rtn;
}

int MachineObject::cloud_publish_json(std::string json_str, int qos, int flag)
{
    int result = -1;
    if (m_agent)
        result = m_agent->send_message(get_dev_id(), json_str, qos, flag);

    return result;
}

int MachineObject::local_publish_json(std::string json_str, int qos, int flag)
{
    int result = -1;
    if (m_agent) {
        result = m_agent->send_message_to_printer(get_dev_id(), json_str, qos, flag);
    }
    return result;
}

std::string MachineObject::setting_id_to_type(std::string setting_id, std::string tray_type)
{
    std::string type;
    if (wxTheApp == nullptr) return tray_type;
    PresetBundle* preset_bundle = GUI::wxGetApp().preset_bundle;
    if (preset_bundle) {
        for (auto it = preset_bundle->filaments.begin(); it != preset_bundle->filaments.end(); it++) {

            if (it->filament_id.compare(setting_id) == 0 && it->is_system) {
                std::string display_filament_type;
                it->config.get_filament_type(display_filament_type);
                type = display_filament_type;
                break;
            }
        }
    }

    if (tray_type != type || type.empty()) {
        if (type.empty()) { type = tray_type; }
        BOOST_LOG_TRIVIAL(info) << "The values of tray_info_idx and tray_type do not match tray_info_idx " << setting_id << " tray_type " << tray_type << " system_type" << type;
    }
    return type;
}

template <class ENUM>
static ENUM enum_index_of(char const *key, char const **enum_names, int enum_count, ENUM defl = static_cast<ENUM>(0))
{
    for (int i = 0; i < enum_count; ++i)
        if (strcmp(enum_names[i], key) == 0) return static_cast<ENUM>(i);
    return defl;
}

// A flow-capable nozzle type names its flow variant in the second character:
// "HS00" standard, "HH00" high flow, "HU00" TPU high flow, "HB00" E3D high
// flow. Plain type names and "N/A" carry no flow information. Keep this in step
// with DevNozzleSystemParser's _str2_nozzle_flow_type table.
static bool nozzle_type_reports_flow_type(const json& nozzle_type)
{
    if (!nozzle_type.is_string())
        return false;

    const std::string type = nozzle_type.get<std::string>();
    if (type.size() < 4)
        return false;

    switch (type[1]) {
    case 'S':
    case 'H':
    case 'A':
    case 'X':
    case 'E':
    case 'U':
    case 'B': return true;
    default: return false;
    }
}

// Reads an unsigned 32-bit reply code. OPCP defines a reply's err_code as an
// unsigned 32-bit device condition; legacy vendor values can be signed.
static bool read_uint32(const json& value, uint32_t& out)
{
    if (value.is_number_unsigned()) {
        const auto number = value.get<uint64_t>();
        if (number > UINT32_MAX)
            return false;
        out = static_cast<uint32_t>(number);
        return true;
    }
    if (value.is_number_integer()) {
        const auto number = value.get<int64_t>();
        if (number < 0 || number > static_cast<int64_t>(UINT32_MAX))
            return false;
        out = static_cast<uint32_t>(number);
        return true;
    }
    return false;
}

// A real OPCP command reply carries an integer result; its optional err_code is an
// independent device condition, including on a successful result.
static bool opcp_reply_has_integer_result(const json& reply)
{
    if (!reply.is_object())
        return false;
    const auto it = reply.find("result");
    return it != reply.end() && it->is_number_integer();
}

// Canonical replies carry the numeric result contract (0 success, negative failure); a reply
// that omits result is accepted as before for commands that answer without one, while any
// non-integer result is not canonical and fails.
static bool reply_echo_failed(const json& reply)
{
    if (!reply.is_object())
        return true;
    const auto result_it = reply.find("result");
    if (result_it == reply.end())
        return false;
    if (!result_it->is_number_integer())
        return true;
    return !OPCP::reply_succeeded(reply);
}

// Whether a canonical reply reports failure. A missing result is accepted (some commands answer
// without one), a nonzero or non-integer result fails.
static bool reply_failed(const json& reply)
{
    if (!reply.is_object())
        return true;
    const auto result_it = reply.find("result");
    if (result_it == reply.end())
        return false;
    if (!result_it->is_number_integer())
        return true;
    return !OPCP::reply_succeeded(reply);
}

static uint32_t opcp_reply_err_code(const json& reply)
{
    if (!reply.is_object())
        return 0;
    const auto it = reply.find("err_code");
    uint32_t   code = 0;
    return it != reply.end() && read_uint32(*it, code) ? code : 0;
}

static int opcp_reply_sequence_id(const json& reply)
{
    if (!reply.is_object())
        return -1;
    const auto it = reply.find("sequence_id");
    if (it == reply.end() || !it->is_string())
        return -1;
    const std::string text = it->get<std::string>();
    int               id   = -1;
    const auto        result = std::from_chars(text.data(), text.data() + text.size(), id);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() ? id : -1;
}

constexpr uint32_t opcp_chamber_soften_code     = 0x0300D001;
constexpr uint32_t opcp_low_temp_filament_code  = 0x0300D002;
constexpr uint32_t opcp_low_chamber_target_code = 0x0300D003;
constexpr uint32_t opcp_box_soften_code         = 0x0700D001;

static bool opcp_is_box_soften_code(uint32_t err_code)
{
    return (err_code & 0xFF00FFFFu) == opcp_box_soften_code;
}

static std::optional<int> opcp_soft_temp(const json& reply)
{
    const auto it = reply.find("soft_temp");
    if (it == reply.end() || !it->is_number_integer())
        return std::nullopt;
    return it->get<int>();
}

// The specialized temperature notice for a temperature err_code, with the printer's
// threshold (soft_temp) when the reply supplies a valid one.
static wxString opcp_temperature_notice(uint32_t err_code, const json& reply)
{
    if (err_code == opcp_chamber_soften_code) {
        const std::optional<int> soft_temp = opcp_soft_temp(reply);
        if (soft_temp)
            return GUI::format_wxstr(_L("The chamber temperature is too high, which may cause the filament to soften. Please wait until the chamber temperature drops below %d℃. You may open the front door or enable fans to cool down."), *soft_temp);
        return _L("The current chamber temperature or the target chamber temperature exceeds 45℃. In order to avoid extruder clogging, low temperature filament(PLA/PETG/TPU) is not allowed to be loaded.");
    }
    if (opcp_is_box_soften_code(err_code)) {
        const std::optional<int> soft_temp = opcp_soft_temp(reply);
        if (soft_temp)
            return GUI::format_wxstr(_L("AMS temperature is too high, which may cause the filament to soften. Please wait until the AMS temperature drops below %d℃."), *soft_temp);
        return _L("AMS temperature is too high, which may cause the filament to soften.");
    }
    if (err_code == opcp_low_temp_filament_code)
        return _L("Low temperature filament(PLA/PETG/TPU) is loaded in the extruder. In order to avoid extruder clogging, it is not allowed to set the chamber temperature.");
    if (err_code == opcp_low_chamber_target_code)
        return _L("When you set the chamber temperature below 40℃, the chamber temperature control will not be activated, "
                  "and the target chamber temperature will automatically be set to 0℃." /* 0°C */);
    return {};
}

static std::string opcp_dialog_code_key(uint32_t code)
{
    char buffer[9];
    std::snprintf(buffer, sizeof(buffer), "%08X", static_cast<unsigned>(code));
    return buffer;
}

// A level-D reply notice composed from `reply` and the catalogue entry `info`.
// Pure: no GUI access, lookup, dispatch or deduplication.
OpcpNotice compose_opcp_reply_notice(const json& reply, bool print_namespace, const PrinterErrorInfo& info)
{
    if (!reply.is_object())
        return {};
    const uint32_t code = opcp_reply_err_code(reply);
    if (code == 0 || info.internal || (info.message.has_value() && info.message->empty()))
        return {};
    const auto command_it = reply.find("command");
    const std::string command =
        command_it != reply.end() && command_it->is_string() ? command_it->get<std::string>() : std::string();
    if (print_namespace && command == "ams_change_filament" &&
        (code == opcp_chamber_soften_code || opcp_is_box_soften_code(code))) {
        wxString text = opcp_temperature_notice(code, reply);
        if (!text.empty())
            return {std::move(text), OpcpNotice::Kind::Filament};
    }
    if (print_namespace && command == "set_ctt" &&
        (code == opcp_low_temp_filament_code || code == opcp_low_chamber_target_code)) {
        wxString text = opcp_temperature_notice(code, reply);
        if (!text.empty())
            return {std::move(text), OpcpNotice::Kind::ChamberTarget};
    }
    const std::string key = opcp_dialog_code_key(code);
    const GUI::ComposedErrorText composed =
        GUI::compose_device_error_text(info.message, std::string(), GUI::DeviceErrorOrigin::Command, key);
    if (composed.suppressed)
        return {};
    std::string text = composed.message;
    if (OPCP::reply_failure(reply) < 0) {
        const auto result_it = reply.find("result");
        if (result_it != reply.end() && result_it->is_number_integer()) {
            const std::string result_text = result_it->dump();
            if (!text.empty())
                text += '\n';
            // TRN: A device-error notification opened by an err_code on a failed command reply.
            text += std::string(GUI::format_wxstr(_L("Command failed: %1%"), result_text).ToUTF8().data());
        }
    }
    text = GUI::append_opcp_reply_reason(text, reply, true);
    return {wxString::FromUTF8(text), OpcpNotice::Kind::Generic};
}

bool OpcpNoticeState::begin_status(uint32_t code, bool eligible) noexcept
{
    if (!is_opcp_notice(code)) { *this = {}; return false; }
    if (code == handled_status) return false;
    const bool paired = pending_reply == code;
    *this = {};
    if (paired || eligible) handled_status = code;
    return eligible && !paired;
}

bool OpcpNoticeState::take_reply(uint32_t code) noexcept
{
    const bool paired = std::exchange(pending_status, false) && handled_status == code;
    pending_reply = code == handled_status ? 0u : code;
    return !paired;
}

// Supplementary text for a Command-origin dialog opened by a reply's err_code: the
// integer result and the printer's bounded reason.
static std::string opcp_reply_error_detail(const json& reply, bool for_notification = false,
                                           bool legacy_temperature = false)
{
    std::string detail;
    const auto result_it = reply.find("result");
    if (result_it != reply.end() && result_it->is_number_integer()) {
        const std::string result_text = result_it->dump();
        if (OPCP::reply_succeeded(reply)) {
            // TRN: A device-error dialog opened by an err_code on a successful command reply.
            detail = std::string(GUI::format_wxstr(_L("Command result: %1%"), result_text).ToUTF8().data());
        } else {
            // TRN: A device-error dialog opened by an err_code on a failed command reply.
            detail = std::string(GUI::format_wxstr(_L("Command failed: %1%"), result_text).ToUTF8().data());
        }
    }
    if (legacy_temperature) {
        const wxString temperature_notice = opcp_temperature_notice(opcp_reply_err_code(reply), reply);
        if (!temperature_notice.empty()) {
            if (!detail.empty())
                detail += '\n';
            detail += temperature_notice.ToUTF8().data();
        }
    }
    return GUI::append_opcp_reply_reason(detail, reply, for_notification);
}

// Schedule the shared Command-origin dialog once for this app's real OPCP reply
// with a nonzero err_code, whether the reply succeeded or failed. Returns whether
// the dialog was actually scheduled; a suppressed dialog can let its failure notice
// still be shown by the calling domain handler.
static bool schedule_opcp_reply_error_dialog(MachineObject* obj, const json& reply)
{
    if (!obj || !opcp_reply_has_integer_result(reply))
        return false;
    const uint32_t err_code = opcp_reply_err_code(reply);
    if (err_code == 0 || !obj->is_studio_cmd(opcp_reply_sequence_id(reply)))
        return false;
    obj->last_requested_command_error_code = err_code;
    // Build no translated GUI text and open no dialog without a running app.
    if (wxTheApp == nullptr)
        return false;
    const json action_json = reply.contains("err_index") ? reply : json{};
    return obj->add_command_error_code_dlg(err_code, action_json, opcp_reply_error_detail(reply, false, !obj->is_opcp()));
}

static bool opcp_notice_gui_ready()
{
    return wxTheApp != nullptr && GUI::wxGetApp().mainframe != nullptr && !GUI::wxGetApp().is_closing();
}

static bool opcp_notice_selected(const MachineObject* obj)
{
    GUI::GUI_App& app = GUI::wxGetApp();
    if (app.is_enable_multi_machine()) {
        if (DeviceManager* devices = app.getDeviceManager())
            if (obj != devices->get_selected_machine())
                return false;
    }
    return true;
}

static PrinterErrorInfo opcp_lookup_dialog_info(const MachineObject* obj, uint32_t code)
{
    PrinterErrorInfo info;
    if (wxTheApp == nullptr)
        return info;
    GUI::HMSQuery* query = GUI::wxGetApp().get_hms_query();
    if (!query)
        return info;
    const std::string key = opcp_dialog_code_key(code);
    return query->lookup_error(GUI::HMSQuery::context_for(obj), PrinterErrorKind::dialog, key, key);
}

OpcpReplyFeedback MachineObject::present_opcp_reply_condition(const json& reply, bool key_field_only, bool print_namespace)
{
    if (!reply.is_object())
        return OpcpReplyFeedback::Fallback;

    const int      sequence_id        = opcp_reply_sequence_id(reply);
    const bool     studio_owned       = sequence_id >= 0 && is_studio_cmd(sequence_id);
    const bool     has_integer_result = opcp_reply_has_integer_result(reply);
    const uint32_t err_code           = opcp_reply_err_code(reply);
    if (!is_opcp_notice(err_code) || !is_opcp()) {
        if (key_field_only || !has_integer_result || !studio_owned)
            return OpcpReplyFeedback::Fallback;
        return schedule_opcp_reply_error_dialog(this, reply) ? OpcpReplyFeedback::Covered : OpcpReplyFeedback::Fallback;
    }

    const auto command_it = reply.find("command");
    const std::string command =
        command_it != reply.end() && command_it->is_string() ? command_it->get<std::string>() : std::string();
    if (!has_integer_result || !studio_owned || (print_namespace && !m_agent))
        return OpcpReplyFeedback::Covered;

    const bool filament_notice = print_namespace && command == "ams_change_filament" &&
                                 (err_code == opcp_chamber_soften_code || opcp_is_box_soften_code(err_code));
    const bool chamber_target_notice = print_namespace && command == "set_ctt" &&
                                       (err_code == opcp_low_temp_filament_code || err_code == opcp_low_chamber_target_code);
#if __WXOSX__
    const bool mac_chamber_target = chamber_target_notice && wxTheApp != nullptr;
#else
    const bool mac_chamber_target = false;
#endif
    const bool eligible =
        mac_chamber_target || (!key_field_only && opcp_notice_gui_ready() && opcp_notice_selected(this));
    if (!eligible && !filament_notice && !chamber_target_notice)
        return OpcpReplyFeedback::Notice;

    const PrinterErrorInfo info = opcp_lookup_dialog_info(this, err_code);
    if (info.internal || (info.message.has_value() && info.message->empty()))
        return OpcpReplyFeedback::Fallback;

    if (!eligible) {
        if (filament_notice) {
            const wxString text = opcp_temperature_notice(err_code, reply);
            if (!text.empty())
                notify_command_refused(text, wxEmptyString, OpcpReplyFeedback::Notice);
        }
        return OpcpReplyFeedback::Covered;
    }

    const OpcpNotice notice = compose_opcp_reply_notice(reply, print_namespace, info);
    if (notice.text.empty())
        return OpcpReplyFeedback::Fallback;

    const bool unpaired = m_opcp_notices.take_reply(err_code);
    if (!unpaired) {
        if (filament_notice)
            notify_command_refused(notice.text, wxEmptyString, OpcpReplyFeedback::Notice);
        return filament_notice || chamber_target_notice ? OpcpReplyFeedback::Covered : OpcpReplyFeedback::Notice;
    }

    if (filament_notice) {
        notify_command_refused(notice.text);
        return OpcpReplyFeedback::Covered;
    }
    if (chamber_target_notice) {
#if __WXOSX__
        if (wxTheApp != nullptr)
            set_ctt_dlg(notice.text);
#else
        GUI::wxGetApp().push_notification(this, notice.text);
#endif
        return OpcpReplyFeedback::Covered;
    }
    GUI::wxGetApp().push_notification(this, notice.text);
    return OpcpReplyFeedback::Notice;
}

// Whether a reply has the fields of a real OPCP reply: an integer result, a
// numeric sequence_id, and an optional err_code of its OPCP type.
static bool has_valid_opcp_reply_fields(const json& reply)
{
    if (!opcp_reply_has_integer_result(reply) || opcp_reply_sequence_id(reply) < 0)
        return false;
    const auto err_code_it = reply.find("err_code");
    uint32_t   err_code    = 0;
    if (err_code_it != reply.end() && !read_uint32(*err_code_it, err_code))
        return false;
    return true;
}

// A bounded OPCP command reply is request-scoped: it may surface a failure, but it
// never becomes persistent printer state. `require_reply_fields` makes callers that
// also see legacy or out-of-protocol messages ignore anything without an integer
// result, so status and event reports are not interpreted as replies. Each domain's
// existing handler keeps its own state handling.
static void handle_opcp_command_reply(MachineObject* obj, const json& reply, bool require_reply_fields,
                                      bool suppress_generic_failure = false)
{
    if (!obj || !reply.is_object())
        return;

    const auto command_it = reply.find("command");
    if (command_it == reply.end() || !command_it->is_string())
        return;
    const std::string command = command_it->get<std::string>();
    if (command.empty() || command == "push_status")
        return;

    const int sequence_id = opcp_reply_sequence_id(reply);
    if (sequence_id < 0 || !obj->is_studio_cmd(sequence_id))
        return;

    // Namespaces that also see legacy and out-of-protocol messages only treat a
    // message carrying an integer result as an OPCP reply.
    if (require_reply_fields && !opcp_reply_has_integer_result(reply))
        return;

    if (!has_valid_opcp_reply_fields(reply)) {
        BOOST_LOG_TRIVIAL(warning) << "OPCP command reply malformed: dev_id=" << obj->get_dev_id()
                                   << ", command=" << command
                                   << ", sequence_id=" << sequence_id;
        if (wxTheApp != nullptr)
            GUI::wxGetApp().push_notification(obj, _L("Unknown error: malformed command reply"));
        return;
    }

    const bool success = OPCP::reply_succeeded(reply);
    // The shared handler has only the reply object; the two command-specific
    // temperature notices are recognized by their print command names.
    const bool print_namespace = command == "ams_change_filament" || command == "set_ctt";
    const OpcpReplyFeedback feedback = obj->present_opcp_reply_condition(reply, false, print_namespace);
    if (feedback != OpcpReplyFeedback::Fallback || success)
        return;
    // A legacy condition already presented this reply; keep any independent err_code dialog
    // checked above, but do not add a duplicate generic failure notice.
    if (suppress_generic_failure)
        return;

    // The reply failed without an active err_code dialog or notice: surface its
    // integer result and bounded reason once as a notification when the app can show one.
    ++obj->command_notice_presentations;
    if (wxTheApp == nullptr)
        return;
    const std::string failure_text = opcp_reply_error_detail(reply, true, !obj->is_opcp());
    GUI::wxGetApp().push_notification(obj, wxString::FromUTF8(failure_text));
}

// Canonical OPCP status fields outside the main print registry (stg_cd, gcode_line_number and
// flat gcode_state).
void MachineObject::parse_status_additional(const json& jj)
{
    if (!jj.is_object())
        return;
    if (const auto it = jj.find("stg_cd"); it != jj.end() && it->is_number_integer())
        stage_remaining_seconds = it->get<int>();
    if (const auto it = jj.find("gcode_line_number"); it != jj.end() && it->is_number_integer())
        mc_print_line_number = it->get<int>();
    if (const auto state_it = jj.find("gcode_state"); state_it != jj.end() && state_it->is_string()) {
        if (const auto state = DevStatus::JobStateFromGcodeState(state_it->get<std::string>()))
            jobState_ = static_cast<int>(*state);
    }
}

// Canonical named fields of the status device object: settings readbacks, power, upgrade kit,
// firmware channel, links, camera storage flag, device mode and extension modules.
void MachineObject::parse_device_additional(const json& device)
{
    if (!device.is_object())
        return;

    if (const auto mode_it = device.find("mode"); mode_it != device.end() && mode_it->is_string()) {
        const std::string& mode = mode_it->get_ref<const std::string&>();
        if (mode == "fdm")
            m_device_mode = DEVICE_MODE_FDM;
        else if (mode == "laser")
            m_device_mode = DEVICE_MODE_LASER;
        else if (mode == "cutting")
            m_device_mode = DEVICE_MODE_CUT;
    }

    const time_t now = time(nullptr);
    if (const auto settings_it = device.find("settings");
        settings_it != device.end() && settings_it->is_object()) {
        const json& settings = *settings_it;
        if (const auto it = settings.find("save_remote_print_file_to_storage");
            it != settings.end() && it->is_boolean()) {
            if (now - xcam__save_remote_print_file_to_storage_start_time > HOLD_TIME_3SEC)
                xcam__save_remote_print_file_to_storage = it->get<bool>();
        }
        if (const auto it = settings.find("door_open_check");
            it != settings.end() && it->is_number_integer()) {
            const int door = it->get<int>();
            if (door >= 0 && door <= 2 && now - xcam_door_open_check_start_time > HOLD_TIME_3SEC)
                xcam_door_open_check = static_cast<DoorOpenCheckState>(door);
        }
        if (const auto it = settings.find("lamp_close_recheck");
            it != settings.end() && it->is_boolean())
            m_lamp->SetLampCloseRecheck(it->get<bool>());
    }

    if (const auto power_it = device.find("power");
        power_it != device.end() && power_it->is_object()) {
        if (const auto it = power_it->find("input_voltage_v"); it != power_it->end() && it->is_number()) {
            const double voltage = it->get<double>();
            if (voltage > 0.0) {
                is_220V_voltage          = voltage >= 200.0;
                is_220V_voltage_measured = true;
            }
        }
    }
    if (const auto it = device.find("upgrade_kit_installed");
        it != device.end() && it->is_boolean())
        installed_upgrade_kit = it->get<bool>();

    if (const auto firmware_it = device.find("firmware");
        firmware_it != device.end() && firmware_it->is_object()) {
        if (const auto it = firmware_it->find("build_channel");
            it != firmware_it->end() && it->is_string()) {
            const std::string& channel = it->get_ref<const std::string&>();
            if (channel == "engineering")
                firmware_type = PrinterFirmwareType::FIRMWARE_TYPE_ENGINEER;
            else if (channel == "production")
                firmware_type = PrinterFirmwareType::FIRMWARE_TYPE_PRODUCTION;
        }
    }

    if (const auto links_it = device.find("links");
        links_it != device.end() && links_it->is_array()) {
        std::string toolhead_state;
        std::string material_unit_state;
        for (const json& link : *links_it) {
            if (!link.is_object())
                continue;
            const auto kind_it  = link.find("kind");
            const auto state_it = link.find("state");
            if (kind_it == link.end() || !kind_it->is_string() || state_it == link.end() || !state_it->is_string())
                continue;
            const std::string& kind  = kind_it->get_ref<const std::string&>();
            const std::string& state = state_it->get_ref<const std::string&>();
            if (kind == "toolhead" && toolhead_state.empty())
                toolhead_state = state;
            else if (kind == "material_unit" && material_unit_state.empty())
                material_unit_state = state;
        }
        link_th  = std::move(toolhead_state);
        link_ams = std::move(material_unit_state);
    }

    if (const auto cam_it = device.find("cam");
        cam_it != device.end() && cam_it->is_object()) {
        if (const auto kit_it = cam_it->find("has_timelapse_kit");
            kit_it != cam_it->end() && kit_it->is_boolean())
            m_has_timelapse_kit = kit_it->get<bool>();
    }

    if (const auto modules_it = device.find("extension_modules");
        modules_it != device.end() && modules_it->is_array()) {
        try {
            DevExtensionToolParser::ParseOpcp(*modules_it, m_extension_tool);
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "parse_device_additional: extension module parse failed";
        }
    }
}

void MachineObject::parse_project_prepare_ack(const json& jj)
{
    if (!m_agent || !jj.is_object() || !jj.contains("job_id"))
        return;
    if (reply_failed(jj))
        return;
    job_id_ = DevJsonValParser::get_longlong_val(jj["job_id"]);
}

// Optional t_utc is envelope timing, not printer state. Use the incoming frame only: a diff
// without t_utc must not reuse a timestamp restored from the stored snapshot.
void MachineObject::update_utc_timing(const json& incoming_frame)
{
    uint64_t t_utc = 0;
    if (incoming_frame.is_object()) {
        if (const auto it = incoming_frame.find("t_utc"); it != incoming_frame.end()) {
            if (it->is_number_unsigned()) {
                t_utc = it->get<uint64_t>();
            } else if (it->is_number_integer()) {
                const auto value = it->get<int64_t>();
                t_utc = value > 0 ? static_cast<uint64_t>(value) : 0;
            }
            // Reject timestamps the system clock cannot represent as a time_point.
            if (t_utc != 0) {
                using milliseconds = std::chrono::milliseconds;
                const auto max_ms = std::chrono::duration_cast<milliseconds>(std::chrono::system_clock::duration::max()).count();
                if (max_ms <= 0 || t_utc > static_cast<uint64_t>(max_ms))
                    t_utc = 0;
            }
        }
    }
    if (t_utc == 0) {
        last_utc_time = last_update_time;
        return;
    }
    last_utc_time = std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::milliseconds(static_cast<std::chrono::milliseconds::rep>(t_utc))));
    const auto now = std::chrono::system_clock::now();
    const auto now_count = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    const uint64_t now_ms = now_count > 0 ? static_cast<uint64_t>(now_count) : 0;
    const uint64_t delay = t_utc <= now_ms ? now_ms - t_utc : 0;
    const std::string message_type = is_lan_mode_printer() ? "Local Mqtt" : is_tunnel_mqtt ? "Tunnel Mqtt" : "Cloud Mqtt";
    if (!message_delay.empty()) {
        const uint64_t first_stamp = std::get<1>(message_delay.front());
        const uint64_t last_stamp  = std::get<1>(message_delay.back());
        if (t_utc < last_stamp || (t_utc >= first_stamp && t_utc - first_stamp >= MINUTE_30)) {
            BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << ", message delay, last time stamp: " << last_stamp
                                     << ", total: " << message_delay.size();
            message_delay.clear();
            message_delay.shrink_to_fit();
        } else if (t_utc == last_stamp) {
            return;
        } else if (message_delay.size() >= 1024) {
            message_delay.erase(message_delay.begin());
        }
    }
    message_delay.emplace_back(message_type, t_utc, delay);
}

// A status report's console entries, which are a history and no state (OPCP 04, Console output): they come
// from the report itself and stay out of the merged status, where every later diff would seem to print
// them again.
bool MachineObject::take_opcp_console(json& print, bool full_snapshot)
{
    const auto console_it = print.find("console");
    if (console_it == print.end())
        return false;
    // Entries from before a session's first full snapshot wait for it: it has them too, after those the console
    // missed while the connection was down.
    if (full_snapshot || print_json.has_status_base())
        m_console.read_report(*console_it, full_snapshot);
    print.erase(console_it);
    const json& rest = print;
    return !full_snapshot && std::all_of(rest.items().begin(), rest.items().end(), [](const auto& field) {
        return field.key() == "command" || field.key() == "msg" || field.key() == "sequence_id";
    });
}

int MachineObject::parse_json(const std::string& tunnel, std::string payload, bool key_field_only)
{
    // Decode and repair the payload once before classifying it, so request-scoped replies whose
    // reason carries an invalid UTF-8 byte still reach the files handling below.
    json raw = json::parse(payload, nullptr, false);
    if (raw.is_discarded()) {
        sanitizeToUtf8(payload);
        raw = json::parse(payload, nullptr, false);
    }

    // Preserve a get_access_code reply's credential privately before stripping the field from the
    // payload, so it can never enter stored status state or logs. Only a successful reply is used.
    if (!raw.is_discarded() && raw.is_object()) {
        if (const auto system_it = raw.find("system");
            system_it != raw.end() && system_it->is_object()) {
            const auto command_it = system_it->find("command");
            if (command_it != system_it->end() && command_it->is_string() &&
                command_it->get_ref<const std::string&>() == "get_access_code") {
                const int sequence_id = opcp_reply_sequence_id(*system_it);
                // Only a reply correlated with a request this Slicer sent may supply credentials;
                // unsolicited replies on the report topic (including compatible pass-through) are ignored.
                const bool pending = sequence_id >= 0 && m_access_code_requests.erase(sequence_id) != 0;
                const auto result_it = system_it->find("result");
                const bool failed = result_it != system_it->end() &&
                                    (!result_it->is_number_integer() || !OPCP::reply_succeeded(*system_it));
                const auto code_it = system_it->find("access_code");
                if (pending && !failed && code_it != system_it->end() && code_it->is_string()) {
                    const std::string code = code_it->get<std::string>();
                    if (!code.empty())
                        set_access_code(code);
                }
            }
            system_it->erase("access_code");
        }
    }
#ifdef ORCA_NETWORK_DEBUG
    BOOST_LOG_TRIVIAL(info) << "parse_json: payload = "
                            << (raw.is_discarded() ? redact_diagnostic_text(payload) : redact_diagnostic_text(raw));
    flush_logs();
#endif

    // A files.* reply forwarded by the protocol lane is request-scoped: it never changes the
    // printer's liveness or persistent status. Handle its err_code diagnostic before any
    // timestamps or online-state update. Storage UI owns failure notices, so show no second
    // generic refusal notice here.
    if (!raw.is_discarded() && raw.is_object() &&
        raw.contains("files") && raw["files"].is_object()) {
        const json& files_reply = raw["files"];
        if (!key_field_only) {
            const auto command_it = files_reply.find("command");
            const std::string command = command_it != files_reply.end() && command_it->is_string()
                                            ? command_it->get<std::string>()
                                            : std::string();
            const auto reason_it = files_reply.find("reason");
            const std::string reason = reason_it != files_reply.end() && reason_it->is_string()
                                           ? reason_it->get<std::string>()
                                           : std::string();
            const int failure = OPCP::reply_failure(files_reply);
            if (!command.empty())
                opcp_note_unsupported("files." + command, failure, reason);
            const OpcpReplyFeedback feedback =
                present_opcp_reply_condition(files_reply, key_field_only, false);
            // MediaFilePanel skips storage refusals that carry an err_code because the
            // request-scoped dialog or notice normally presents them. If presentation was
            // suppressed, present the one actionable refusal here instead so the reason is not lost.
            if (failure < 0 && opcp_reply_err_code(files_reply) != 0 && !command.empty() &&
                is_studio_cmd(opcp_reply_sequence_id(files_reply))) {
                wxString notice = opcp_refusal_notice("files." + command, reason);
                if (notice.empty())
                    notice = wxString::FromUTF8(opcp_reply_error_detail(files_reply, true));
                if (!notice.empty())
                    notify_command_refused(notice, wxEmptyString, feedback);
            }
        }
        return 0;
    }

    if (tunnel == "lan") last_lan_msg_time_ = std::chrono::system_clock::now();
    if (tunnel == "cloud") last_cloud_msg_time_ = std::chrono::system_clock::now();
    parse_msg_count++;

    bool client_disconnected = false;
    if (!raw.is_discarded() && raw.is_object() && raw.contains("event") && raw["event"].is_object() &&
        raw["event"].contains("event") && raw["event"]["event"].is_string()) {
        client_disconnected = raw["event"]["event"].get<std::string>() == "client.disconnected";
    }
    // A disconnect notification is a transport message too, but it must not first mark an
    // already-offline printer online. It also ends liveness at once.
    set_online_state(!client_disconnected);
    last_update_time = client_disconnected ? std::chrono::system_clock::time_point{} : std::chrono::system_clock::now();
    update_utc_timing(raw);
    if (!raw.is_discarded() && raw.is_object())
        raw.erase("t_utc");

    if (raw.is_discarded()) {
        DeviceManager::update_local_machine(*this, m_manager ? m_manager->get_app_config() : GUI::wxGetApp().app_config);
        return 0;
    }
    if (!raw.is_object()) {
        DeviceManager::update_local_machine(*this, m_manager ? m_manager->get_app_config() : GUI::wxGetApp().app_config);
        return 0;
    }
    if (raw.empty())
        return 0;

    try {
        CNumericLocalesSetter locales_setter;

        const json* incoming_print = nullptr;
        if (const auto print_it = raw.find("print"); print_it != raw.end() && print_it->is_object()) {
            incoming_print = &*print_it;
            if (m_active_state == NotActive)
                m_active_state = Active;
        }

        bool is_push_status = false;
        if (incoming_print) {
            const auto command_it = incoming_print->find("command");
            is_push_status = command_it != incoming_print->end() && command_it->is_string() &&
                             command_it->get<std::string>() == "push_status";
        }

        bool report_print_status = false;
        bool full_snapshot   = false;
        bool process_domains = true;
        json accepted;

        if (!is_push_status) {
            accepted = raw;
        } else {
            const auto msg_it = incoming_print->find("msg");
            // Compare the JSON integer itself against 0/1 before any narrowing: a value such as 4294967296
            // must not wrap to 0 and be accepted as a full snapshot.
            const auto msg_value = [incoming_print, msg_it]() -> int {
                if (msg_it == incoming_print->end() || !msg_it->is_number_integer())
                    return -1;
                if (msg_it->is_number_unsigned()) {
                    const auto value = msg_it->get<uint64_t>();
                    return value == 0 ? 0 : value == 1 ? 1 : -1;
                }
                const auto value = msg_it->get<int64_t>();
                return value == 0 ? 0 : value == 1 ? 1 : -1;
            };
            // OPCP 04, print.push_status: a report carries an integer msg of 0 (full snapshot) or 1
            // (diff); anything else is accepted without domain processing. A diff replaces the slot
            // group whole (OPCP 06, The slot group).
            const int msg = msg_value();
            // A diff of console entries alone changes no state and needs no full snapshot. Reading the state
            // again for it would also use up the reports for which a setting the user just made is held.
            if ((msg == 0 || msg == 1) && take_opcp_console(raw["print"], msg == 0)) {
                process_domains = false;
            } else if (msg == 1) {
                static const std::vector<std::string> slot_group = {"ams", "vir_slot"};
                if (print_json.diff2all(raw, accepted, slot_group) != 0) {
                    // The first diff without a base asks for a full snapshot. The request's own rate
                    // limit keeps the diffs that follow from asking again before the snapshot can come.
                    BOOST_LOG_TRIVIAL(trace) << "parse_json: diff without a base, count = " << parse_msg_count;
                    command_request_push_all();
                    return -1;
                }
                report_print_status = true;
                full_snapshot = false;
            } else if (msg == 0) {
                m_full_msg_count++;
                accepted = raw;
                print_json.diff2all_base_reset(accepted);
                report_print_status = true;
                full_snapshot = true;
            } else {
                BOOST_LOG_TRIVIAL(warning) << "parse_json: unsupported msg, dev_id=" << dev_id;
                process_domains = false;
            }
        }

        if (process_domains) {
            if (incoming_print) {
                // Frame-local status state comes from the raw incoming report, never from values a diff
                // restored out of the stored copy: print_error, message, s_obj and plate_idx belong to
                // the report that carried them. A full snapshot withdraws a plate index it leaves out
                // and D notices are paired.
                const json& print_pre = *incoming_print;

                if (report_print_status) {
                    if (full_snapshot && !print_pre.contains("plate_idx"))
                        m_plate_index = -1;
                    parse_opcp_extension_status(print_pre, full_snapshot);

                    const auto          error_it              = print_pre.find("print_error");
                    const bool          has_reported_identity = error_it != print_pre.end();
                    PrintErrorIdentity  reported_identity;
                    if (has_reported_identity)
                        reported_identity = parse_print_error_identity(*error_it);
                    const bool identity_changed =
                        has_reported_identity &&
                        (reported_identity.numeric
                             ? (reported_identity.code != print_error || !m_print_error_raw.empty())
                             : (reported_identity.raw != m_print_error_raw || print_error != 0));
                    std::string proposed_error_message = m_opcp_error_message;
                    if (identity_changed)
                        proposed_error_message.clear();
                    const auto message_it = print_pre.find("message");
                    if (reported_identity.numeric && reported_identity.code == 0)
                        proposed_error_message.clear();
                    else if (message_it != print_pre.end()) {
                        if (message_it->is_string())
                            proposed_error_message = message_it->get<std::string>();
                        else
                            proposed_error_message.clear();
                    } else if (full_snapshot) {
                        proposed_error_message.clear();
                    }
                    if (has_reported_identity) {
                        if (identity_changed)
                            ++m_print_error_episode;
                        if (reported_identity.numeric) {
                            print_error = reported_identity.code;
                            m_print_error_raw.clear();
                        } else {
                            print_error       = 0;
                            m_print_error_raw = std::move(reported_identity.raw);
                        }
                    }
                    m_opcp_error_message = std::move(proposed_error_message);
                    if (print_error == 0 && m_print_error_raw.empty()) {
                        m_print_error_img_id.clear();
                    } else {
                        if (identity_changed)
                            m_print_error_img_id.clear();
                        const auto err2_it = print_pre.find("err2");
                        if (err2_it != print_pre.end() && err2_it->is_object()) {
                            const auto img_it = err2_it->find("img_id");
                            if (img_it != err2_it->end() && img_it->is_string())
                                m_print_error_img_id = img_it->get<std::string>();
                        }
                    }

                    if (has_reported_identity) {
                        const bool     reported_d  = reported_identity.numeric && is_opcp_notice(reported_identity.code);
                        const uint32_t notice_code = reported_d ? reported_identity.code : 0u;
                        if (reported_d && identity_changed)
                            GUI::StatusPanel::retire_status_dialog_for_notice(this);
                        const bool eligible = reported_d && !key_field_only && opcp_notice_gui_ready() &&
                                              opcp_notice_selected(this);
                        if (m_opcp_notices.begin_status(notice_code, eligible)) {
                            const PrinterErrorInfo info = opcp_lookup_dialog_info(this, reported_identity.code);
                            if (!info.internal) {
                                const std::string key = opcp_dialog_code_key(reported_identity.code);
                                const GUI::ComposedErrorText text = GUI::compose_device_error_text(
                                    info.message, m_opcp_error_message, GUI::DeviceErrorOrigin::Status, key);
                                if (!text.suppressed && !text.message.empty()) {
                                    m_opcp_notices.status_attempted();
                                    GUI::wxGetApp().push_notification(this, wxString::FromUTF8(text.message));
                                }
                            }
                        }
                    }

                    if (print_pre.contains("s_obj") && print_pre["s_obj"].is_array()) {
                        m_partskip_ids.clear();
                        for (const auto& id : print_pre["s_obj"])
                            m_partskip_ids.push_back(id.get<int>());
                    }
                }

                if (print_pre.contains("plate_idx")) {
                    if (print_pre["plate_idx"].is_number()) {
                        m_plate_index = print_pre["plate_idx"].get<int>();
                    } else if (print_pre["plate_idx"].is_string()) {
                        try {
                            m_plate_index = std::stoi(print_pre["plate_idx"].get<std::string>());
                        } catch (...) {
                            BOOST_LOG_TRIVIAL(error) << "parse_json: failed to convert plate_idx to int";
                        }
                    }
                }
            }

            parse_opcp_message(accepted, key_field_only);
        }
    } catch (...) {
        BOOST_LOG_TRIVIAL(trace) << "parse_json failed! dev_id=" << get_dev_id();
    }

    DeviceManager::update_local_machine(*this, m_manager ? m_manager->get_app_config() : GUI::wxGetApp().app_config);
    return 0;
}

// Shared OPCP field readers for the OPCP domain dispatch.
namespace {
// The string `key` of `object`, or empty when it is absent or not a string.
std::string opcp_string(const json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// The number `key` of `object`, sent as a JSON number or as a decimal string; 0 when it is neither.
float opcp_number(const json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
        return 0.0f;
    if (it->is_number())
        return it->get<float>();
    return it->is_string() ? string_to_float(it->get<std::string>()) : 0.0f;
}

// An integer field of `object`, in the int range; none when absent or not an integer.
std::optional<int> opcp_int(const json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
        return std::nullopt;
    if (it->is_number_unsigned()) {
        const auto value = it->get<uint64_t>();
        if (value > static_cast<uint64_t>(std::numeric_limits<int>::max()))
            return std::nullopt;
        return static_cast<int>(value);
    }
    if (it->is_number_integer()) {
        const auto value = it->get<int64_t>();
        if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max())
            return std::nullopt;
        return static_cast<int>(value);
    }
    return std::nullopt;
}

// A level flag of `object` (OPCP 04, Capability flags): an integer from 0 to 2, where an older printer's
// boolean true is level 1; none when it is absent or neither.
std::optional<int> opcp_level(const json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
        return std::nullopt;
    if (it->is_number_integer())
        return std::clamp(it->get<int>(), 0, 2);
    if (it->is_boolean())
        return it->get<bool>() ? 1 : 0;
    return std::nullopt;
}
} // namespace

void MachineObject::handle_ams_filament_setting_ack(const json& reply)
{
    if (!reply.is_object() || reply_echo_failed(reply))
        return;
    // BBS trigger AMS UI update.
    ams_version = -1;
    const auto ams_it = reply.find("ams_id");
    if (ams_it == reply.end() || !ams_it->is_number_integer())
        return;
    const int  ams_id = ams_it->get<int>();
    // OPCP addresses a slot by its pair; the reply need not echo tray_id (OPCP 06, Slot editing).
    const auto slot_it = reply.find("slot_id");
    if (slot_it == reply.end() || !slot_it->is_number_integer()) {
        BOOST_LOG_TRIVIAL(warning) << "ams_filament_setting, missing slot_id, ams_id=" << ams_id;
        return;
    }
    const int tray_id = slot_it->get<int>();

    const auto update_tray = [this, &reply](DevAmsTray* tray) {
        if (!tray)
            return;
        if (const auto it = reply.find("nozzle_temp_max"); it != reply.end() && it->is_number_integer())
            tray->nozzle_temp_max = std::to_string(it->get<int>());
        if (const auto it = reply.find("nozzle_temp_min"); it != reply.end() && it->is_number_integer())
            tray->nozzle_temp_min = std::to_string(it->get<int>());
        if (const auto it = reply.find("tray_color"); it != reply.end() && it->is_string()) {
            const std::string color = it->get<std::string>();
            if (color.empty()) {
                tray->color.clear();
                tray->wx_color = wxColour();
            } else {
                tray->UpdateColorFromStr(color);
            }
        }
        if (const auto it = reply.find("setting_id"); it != reply.end() && it->is_string())
            tray->filament_setting_id = it->get<std::string>();
        if (const auto it = reply.find("tray_info_idx"); it != reply.end() && it->is_string())
            tray->setting_id = it->get<std::string>();
        if (const auto it = reply.find("tray_type"); it != reply.end() && it->is_string())
            tray->m_fila_type = setting_id_to_type(tray->setting_id, it->get<std::string>());
        tray->UpdateEmptyState(true, is_opcp() || printer_agent_id == BBL_PRINTER_AGENT_ID);
        tray->set_hold_count();
    };

    DevAmsTray* vt = nullptr;
    if (is_vt_slot_id(std::to_string(ams_id)))
        vt = get_vt_slot(std::to_string(ams_id));
    if (vt) {
        update_tray(vt);
        return;
    }
    if (DevAms* ams = m_fila_system->GetAmsById(std::to_string(ams_id))) {
        const auto tray_it = ams->GetTrays().find(std::to_string(tray_id));
        if (tray_it != ams->GetTrays().end())
            update_tray(tray_it->second);
        else
            BOOST_LOG_TRIVIAL(warning) << "ams_filament_setting, can not find in trayList, tray_id=" << tray_id;
    } else {
        BOOST_LOG_TRIVIAL(warning) << "ams_filament_setting, can not find in amsList, ams_id=" << ams_id;
    }
}

void MachineObject::handle_legacy_xcam_control_echo(const json& reply)
{
    if (!reply.is_object() || opcp_string(reply, "command") != "xcam_control_set" || reply_echo_failed(reply))
        return;
    const auto module_it = reply.find("module_name");
    if (module_it == reply.end() || !module_it->is_string())
        return;
    bool has_enable = false;
    bool enable     = false;
    if (const auto it = reply.find("enable"); it != reply.end() && it->is_boolean()) {
        enable     = it->get<bool>();
        has_enable = true;
    }
    if (const auto it = reply.find("control"); it != reply.end() && it->is_boolean()) {
        enable     = it->get<bool>();
        has_enable = true;
    }
    if (!has_enable)
        return;
    const std::string module_name = module_it->get<std::string>();
    const time_t now = time(nullptr);
    if (module_name == "first_layer_inspector") {
        if (now - xcam_first_layer_hold_start > HOLD_TIME_3SEC)
            xcam_first_layer_inspector = enable;
    } else if (module_name == "buildplate_marker_detector") {
        if (now - xcam_buildplate_marker_hold_start > HOLD_TIME_3SEC)
            xcam_buildplate_marker_detector = enable;
    } else if (module_name == "printing_monitor") {
        if (now - xcam_ai_monitoring_hold_start > HOLD_TIME_3SEC) {
            xcam_ai_monitoring = enable;
            if (const auto it = reply.find("halt_print_sensitivity"); it != reply.end() && it->is_string())
                xcam_ai_monitoring_sensitivity = it->get<std::string>();
        }
    } else if (module_name == "spaghetti_detector") {
        if (now - xcam_ai_monitoring_hold_start > HOLD_TIME_3SEC) {
            xcam_ai_monitoring = enable;
            if (const auto it = reply.find("print_halt"); it != reply.end() && it->is_boolean() && it->get<bool>())
                xcam_ai_monitoring_sensitivity = "medium";
        }
    }
}

bool MachineObject::fill_pa_calibration_common(const json& row, PACalibResult& result, float default_diameter,
                                               float default_k, float default_n)
{
    if (!row.is_object())
        return false;
    // OPCP treats confidence 0 as a usable result; an omitted confidence keeps that meaning.
    result.confidence = 0;
    const auto read_string = [&row](const char* key, std::string& out) -> bool {
        const auto it = row.find(key);
        if (it == row.end() || it->is_null())
            return true;
        if (!it->is_string())
            return false;
        out = it->get<std::string>();
        return true;
    };
    const auto read_integer = [&row](const char* key, int& out) -> bool {
        const auto it = row.find(key);
        if (it == row.end() || it->is_null())
            return true;
        if (!it->is_number_integer())
            return false;
        out = it->get<int>();
        return true;
    };
    const auto read_float = [&row](const char* key, float& out) -> bool {
        const auto it = row.find(key);
        if (it == row.end() || it->is_null())
            return true;
        if (it->is_number()) {
            out = it->get<float>();
            return true;
        }
        if (it->is_string()) {
            out = string_to_float(it->get<std::string>());
            return true;
        }
        return false;
    };

    if (!read_string("filament_id", result.filament_id) || !read_string("name", result.name) ||
        !read_string("setting_id", result.setting_id) || !read_string("nozzle_sn", result.nozzle_sn) ||
        !read_string("nozzle_id", result.nozzle_id))
        return false;
    if (!result.nozzle_id.empty())
        result.nozzle_volume_type = convert_to_nozzle_type(result.nozzle_id);

    if (!read_integer("cali_idx", result.cali_idx) || !read_integer("nozzle_pos", result.nozzle_pos_id) ||
        !read_integer("extruder_id", result.extruder_id) || !read_integer("confidence", result.confidence) ||
        !read_integer("ams_id", result.ams_id) || !read_integer("slot_id", result.slot_id) ||
        !read_integer("tray_id", result.tray_id))
        return false;

    float value = default_diameter;
    if (!read_float("nozzle_diameter", value))
        return false;
    result.nozzle_diameter = value;
    value = default_k;
    if (!read_float("k_value", value))
        return false;
    result.k_value = value;
    value = default_n;
    if (!read_float("n_coef", value))
        return false;
    result.n_coef = value;
    return true;
}

// One accepted, reconstructed OPCP message. Domains read the accepted message; acceptance and
// frame-local status state have already run in parse_json().
void MachineObject::parse_opcp_message(json& j, bool key_field_only)
{
    BOOST_LOG_TRIVIAL(trace) << "parse_json: dev_id=" << dev_id << ", merged payload=" << redact_diagnostic_text(j);

    // Present a reply's err_code condition before its domain notice handler runs, so
    // that handler knows whether a dialog or notice already covers it. When the
    // condition is suppressed, the handler may still show its failure notice.
    OpcpReplyFeedback print_feedback  = OpcpReplyFeedback::Fallback;
    OpcpReplyFeedback info_feedback   = OpcpReplyFeedback::Fallback;
    OpcpReplyFeedback camera_feedback = OpcpReplyFeedback::Fallback;
    OpcpReplyFeedback upgrade_feedback = OpcpReplyFeedback::Fallback;
    OpcpReplyFeedback system_feedback = OpcpReplyFeedback::Fallback;
    OpcpReplyFeedback pushing_feedback = OpcpReplyFeedback::Fallback;
    OpcpReplyFeedback xcam_feedback   = OpcpReplyFeedback::Fallback;
    if (j.contains("print") && j["print"].is_object() && opcp_string(j["print"], "command") != "push_status")
        print_feedback = present_opcp_reply_condition(j["print"], key_field_only, true);
    if (j.contains("info") && j["info"].is_object())
        info_feedback = present_opcp_reply_condition(j["info"], key_field_only, false);
    if (j.contains("camera") && j["camera"].is_object())
        camera_feedback = present_opcp_reply_condition(j["camera"], key_field_only, false);
    if (j.contains("upgrade") && j["upgrade"].is_object())
        upgrade_feedback = present_opcp_reply_condition(j["upgrade"], key_field_only, false);
    if (j.contains("system") && j["system"].is_object())
        system_feedback = present_opcp_reply_condition(j["system"], key_field_only, false);
    if (j.contains("pushing") && j["pushing"].is_object())
        pushing_feedback = present_opcp_reply_condition(j["pushing"], key_field_only, false);
    if (j.contains("xcam") && j["xcam"].is_object())
        xcam_feedback = present_opcp_reply_condition(j["xcam"], key_field_only, false);

    if (j.contains("info") && j["info"].is_object())
        (void) parse_opcp_info(j["info"]);

    if (j.contains("print") && j["print"].is_object()) {
        json& jj        = j["print"];
        int sequence_id = opcp_reply_sequence_id(jj);
        if (sequence_id < 0)
            sequence_id = 0;

        if (!key_field_only)
            parse_opcp_capability_flags(jj);

        if (jj.contains("command")) {
            const std::string command = jj["command"].get<std::string>();
            parse_opcp_command_notices(jj, command, sequence_id, key_field_only, print_feedback);
            if (command == "push_status")
                parse_opcp_status(jj, key_field_only);
            else
                parse_opcp_print_reply(jj, command, key_field_only, print_feedback);
        }
    }

    if (!key_field_only) {
        if (j.contains("camera") && j["camera"].is_object())
            parse_opcp_camera_reply(j["camera"]);
        if (j.contains("upgrade") && j["upgrade"].is_object())
            parse_opcp_upgrade_reply(j["upgrade"]);
        if (j.contains("system") && j["system"].is_object())
            parse_opcp_system_reply(j["system"]);

        // A failed non-print reply still records its refusal and gets an actionable
        // notice when no dialog or D notice already owns the presentation; domain
        // state/rollback has already run.
        const auto notify_reply_failure = [this](const char* namespace_name, const json& reply, OpcpReplyFeedback feedback) {
            if (!reply.is_object())
                return;
            const std::string command = opcp_string(reply, "command");
            if (command.empty() || command == "push_status")
                return;
            const int         failure = OPCP::reply_failure(reply);
            const std::string reason  = opcp_string(reply, "reason");
            const bool hidden = opcp_note_unsupported(std::string(namespace_name) + "." + command, failure, reason);
            if (failure >= 0 || hidden || !m_agent)
                return;
            const int sequence_id = opcp_reply_sequence_id(reply);
            if (sequence_id < 0 || !is_studio_cmd(sequence_id))
                return;
            if (std::string(namespace_name) == "camera" &&
                (command == "ipcam_get_media_info" || command == "ipcam_delete_oldest_timelapse"))
                return;
            // The History view tells a refused deletion, with its failed ids and reason.
            if (std::string(namespace_name) == "info" && command == "delete_print_history")
                return;
            wxString notice = opcp_refusal_notice(std::string(namespace_name) + "." + command, reason);
            if (notice.empty())
                notice = wxString::FromUTF8(opcp_reply_error_detail(reply, true));
            if (!notice.empty())
                notify_command_refused(notice, wxEmptyString, feedback);
        };
        if (j.contains("info") && j["info"].is_object())
            notify_reply_failure("info", j["info"], info_feedback);
        if (j.contains("camera") && j["camera"].is_object())
            notify_reply_failure("camera", j["camera"], camera_feedback);
        if (j.contains("upgrade") && j["upgrade"].is_object())
            notify_reply_failure("upgrade", j["upgrade"], upgrade_feedback);
        if (j.contains("system") && j["system"].is_object())
            notify_reply_failure("system", j["system"], system_feedback);
        if (j.contains("pushing") && j["pushing"].is_object())
            notify_reply_failure("pushing", j["pushing"], pushing_feedback);
        if (j.contains("xcam") && j["xcam"].is_object()) {
            handle_legacy_xcam_control_echo(j["xcam"]);
            notify_reply_failure("xcam", j["xcam"], xcam_feedback);
        }
    }

    if (j.contains("print") && j["print"].is_object()) {
        // Message-level handling runs once per accepted frame: status/job state, filament-switch
        // device data, correlated nozzle mapping and fan callbacks, then project_prepare's ack.
        json& jj = j["print"];
        const bool has_command = jj.contains("command") && jj["command"].is_string();
        std::string command;
        if (has_command)
            command = jj["command"].get<std::string>();

        if (!key_field_only) {
            try {
                m_status->ParseStatus(jj);
            } catch (...) {
                BOOST_LOG_TRIVIAL(warning) << "parse_json: job status parse failed";
            }
            if (command != "push_status") {
                try {
                    m_fila_switch->ParseFilamentSwitches(jj);
                } catch (...) {
                    BOOST_LOG_TRIVIAL(warning) << "parse_json: filament switch parse failed";
                }
            }
        }
        if (has_command) {
            try {
                m_nozzle_mapping_ptr->ParseAutoNozzleMapping(jj);
            } catch (...) {
                BOOST_LOG_TRIVIAL(warning) << "parse_json: nozzle mapping parse failed";
            }
            try {
                m_fan->command_handle_response(jj);
            } catch (...) {
                BOOST_LOG_TRIVIAL(warning) << "parse_json: fan command reply parse failed";
            }
            if (command == "project_prepare")
                parse_project_prepare_ack(jj);
        }
    }
    if (!key_field_only) {
        refresh_private_transport_state();
        parse_state_changed_event();
    }
}

void MachineObject::refresh_private_transport_state()
{
    PrinterPrivateTransportState state;
    bool have_state = false;
    if (m_agent)
        have_state = m_agent->get_private_transport_state(effective_printer_agent_id(), get_dev_id(), state);

    // TPU-left is model-gated and private: SelectMachine checks the model profile's applicability
    // flag and reads m_firmware_support_print_tpu_left, populated only from the agent's private
    // feature/transport state (canonical material_support is informational only).
    const bool model_applicable = DevPrinterConfigUtil::support_print_check_firmware_for_tpu_left(printer_type);
    const bool feature_supported = printer_supports_feature("firmware_support_print_tpu_left");
    if (have_state || model_applicable || feature_supported)
        m_firmware_support_print_tpu_left = feature_supported ||
                                            (have_state && state.firmware_support_print_tpu_left);
    else
        m_firmware_support_print_tpu_left.reset();

    if (!have_state)
        return;

    const auto parse_liveview_local = [](const std::string& value) {
        if (value == "disabled")
            return LVL_Disable;
        if (value == "local")
            return LVL_Local;
        if (value == "rtsps")
            return LVL_Rtsps;
        if (value == "rtsp")
            return LVL_Rtsp;
        return LVL_None;
    };
    const auto parse_liveview_remote = [](const std::string& value) {
        if (value == "tutk")
            return LVR_Tutk;
        if (value == "agora")
            return LVR_Agora;
        if (value == "tutk_agora")
            return LVR_TutkAgora;
        return LVR_None;
    };
    const auto parse_file_remote = [](const std::string& value) {
        if (value == "tutk")
            return FR_Tutk;
        if (value == "agora")
            return FR_Agora;
        if (value == "tutk_agora")
            return FR_TutkAgora;
        return FR_None;
    };

    liveview_local      = parse_liveview_local(state.liveview_local);
    liveview_remote     = parse_liveview_remote(state.liveview_remote);
    file_local          = state.file_local == "local" ? FL_Local : FL_None;
    file_remote         = parse_file_remote(state.file_remote);
    is_support_remote_liveview      = state.liveview_remote != "none";
    is_support_remote_file_transfer = state.file_remote != "none";
    is_support_model_download       = state.model_download;
    file_model_download             = state.model_download;
    tutk_state                      = state.tutk_state;
    is_support_agora                = state.support_agora;
    if (is_support_agora)
        is_support_tunnel_mqtt = false;
    is_support_brtc = state.support_brtc;
}

// One advertised model identity from a status printer_type or a capability manifest. An empty or
// missing report makes no claim; a nonempty report is resolved against installed models and an
// unrecognized one clears the trusted identity while keeping what the printer reported.
bool MachineObject::apply_advertised_printer_model(const std::string& reported_model, const char* source)
{
    if (reported_model.empty())
        return false;
    const std::string previous_type = printer_type;
    const std::string resolved_type = DevPrinterConfigUtil::resolve_printer_model_id(reported_model);
    // Warn only when the known identity changes to unknown, not on every repeated report of the
    // same unrecognized model.
    if (resolved_type.empty() && previous_type != resolved_type)
        BOOST_LOG_TRIVIAL(warning) << "Printer identity: " << source
                                   << " reported an unrecognized model: " << reported_model;
    printer_type             = resolved_type;
    printer_model_advertised = !resolved_type.empty();
    reported_printer_model   = reported_model;
    return resolved_type != previous_type;
}

// info.get_version parsing. Numeric failures and legacy string failures keep the last module
// list; successful replies replace it and track OTA, then retry an invalid version.
bool MachineObject::parse_version_info(const json& info)
{
    if (!info.is_object() || opcp_string(info, "command") != "get_version")
        return false;
    if (reply_failed(info)) {
        BOOST_LOG_TRIVIAL(warning) << "parse_json: get_version failed, keeping the modules dev_id=" << dev_id
                                   << " reason=" << redact_diagnostic_field(opcp_string(info, "reason"));
        return false;
    }

    const json j_module = info.contains("module") && info["module"].is_array() ? info["module"] : json::array();
    clear_version_info();
    for (const auto& module : j_module) {
        if (!module.is_object() || !module.contains("name") || !module["name"].is_string())
            continue;
        DevFirmwareVersionInfo ver_info;
        ver_info.name = module["name"].get<std::string>();
        if (ver_info.name.empty())
            continue;
        if (const auto it = module.find("product_name"); it != module.end() && it->is_string())
            ver_info.product_name = wxString::FromUTF8(it->get<std::string>());
        if (const auto it = module.find("sw_ver"); it != module.end() && it->is_string())
            ver_info.sw_ver = it->get<std::string>();
        if (const auto it = module.find("sw_new_ver"); it != module.end() && it->is_string())
            ver_info.sw_new_ver = it->get<std::string>();
        if (module.contains("visible") && module.contains("new_ver") && module["new_ver"].is_string())
            ver_info.sw_new_ver = module["new_ver"].get<std::string>();
        if (const auto it = module.find("sn"); it != module.end() && it->is_string())
            ver_info.sn = it->get<std::string>();
        if (const auto it = module.find("hw_ver"); it != module.end() && it->is_string())
            ver_info.hw_ver = it->get<std::string>();
        if (const auto it = module.find("flag"); it != module.end() && it->is_number_integer())
            ver_info.firmware_flag = it->get<int>();
        if (const auto it = module.find("visible"); it != module.end() && it->is_boolean())
            ver_info.visible = it->get<bool>();

        store_version_info(ver_info);
        if (ver_info.name == "ota") {
            auto* app = dynamic_cast<GUI::GUI_App*>(wxTheApp);
            if (NetworkAgent* agent = app != nullptr ? app->getAgent() : nullptr)
                agent->track_update_property("dev_ota_ver:" + get_dev_id(), ver_info.sw_ver);
        }
    }

    parse_version_func();

    if (!check_version_valid() && get_version_retry >= 0 && schedule_version_retry()) {
        --get_version_retry;
        BOOST_LOG_TRIVIAL(info) << "get_version_retry = " << get_version_retry;
    }

    return false;
}

// info.get_version and info.get_capabilities (OPCP 04, Version reporting and Capability reporting), and
// the replies to this client's latest info.get_print_history and info.delete_print_history (OPCP 05).
bool MachineObject::parse_opcp_info(json& info)
{
    const auto sequence_of = [](const json& reply) { return opcp_reply_sequence_id(reply); };
    if (opcp_string(info, "command") == "delete_print_history") {
        const int sequence_id = sequence_of(info);
        if (sequence_id < 0 || sequence_id != m_print_history_delete_sequence_id)
            return false;
        m_print_history_delete_sequence_id = -1;
        ++print_history_delete_updates;
        OPCP::PrintHistoryDeleteOutcome outcome;
        if (!OPCP::read_print_history_delete(info, outcome)) {
            outcome.result = OPCP::reply_failure(info);
            outcome.reason = opcp_string(info, "reason");
            print_history_delete = std::move(outcome);
            m_print_history_delete_state = PrintHistoryDeleteState::Failed;
            opcp_note_unsupported("info.delete_print_history", print_history_delete.result, print_history_delete.reason);
            return false;
        }
        print_history_delete = std::move(outcome);
        m_print_history_delete_state = PrintHistoryDeleteState::Ready;
        opcp_note_unsupported("info.delete_print_history", print_history_delete.result, print_history_delete.reason);
        return false;
    }
    if (opcp_string(info, "command") == "get_print_history") {
        const int sequence_id = sequence_of(info);
        if (sequence_id < 0 || sequence_id != m_print_history_sequence_id)
            return false;
        m_print_history_sequence_id = -1;
        ++print_history_updates;
        const int failure = OPCP::reply_failure(info);
        std::vector<OPCP::PrintJob> jobs;
        bool                        truncated = false;
        std::optional<std::int64_t> total;
        const int                   offset = m_print_history_pending_offset;
        const bool                  append = m_print_history_append;
        m_print_history_append = false;
        if (failure < 0 || !OPCP::read_print_history(info, jobs, truncated, &total)) {
            print_history.clear();
            print_history_truncated = false;
            print_history_total.reset();
            print_history_received  = 0;
            print_history_failure   = opcp_string(info, "reason");
            m_print_history_state   = PrintHistoryState::Failed;
            opcp_note_unsupported("info.get_print_history", failure, print_history_failure);
            BOOST_LOG_TRIVIAL(warning) << "parse_json: get_print_history failed dev_id=" << dev_id << " result=" << failure
                                       << " reason=" << redact_diagnostic_field(print_history_failure);
            return false;
        }
        const int received = static_cast<int>(jobs.size());
        if (!append) {
            print_history = std::move(jobs);
        } else {
            std::set<std::string> seen;
            for (const OPCP::PrintJob& job : print_history)
                seen.insert(job.id);
            for (OPCP::PrintJob& job : jobs)
                if (seen.insert(job.id).second)
                    print_history.push_back(std::move(job));
        }
        print_history_received  = offset + received;
        print_history_truncated = truncated;
        print_history_total     = total;
        m_print_history_state   = PrintHistoryState::Ready;
        return false;
    }
    try {
        (void) parse_version_info(info);
    } catch (...) {}

    try {
        // Each usable manifest replaces what the last one said, so one without capabilities describes
        // nothing: the fans and topology, which are OPCP's own, and through apply_capability_manifest the identity
        // and the flags every agent's manifest carries. A failed reply advertises nothing and changes
        // nothing (OPCP 04, Manifest lifetime). The flags status reports are read again after it, since
        // a gate may take a flag from either (OPCP 05, Summary).
        apply_manifest_info(info);
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "parse_json: failed to parse the capability info";
    }
    return false;
}

// The status-level capability flags OPCP defines (OPCP 04, Storage and status-level capability
// flags), read from any print message.
void MachineObject::parse_opcp_capability_flags(const json& jj)
{
    if (jj.contains("nozzle_temp_range") && jj["nozzle_temp_range"].is_array()) {
        nozzle_temp_range.clear();
        for (const auto& value : jj["nozzle_temp_range"])
            nozzle_temp_range.push_back(value.get<int>());
    }
    if (jj.contains("bed_temp_range") && jj["bed_temp_range"].is_array()) {
        bed_temp_range.clear();
        for (const auto& value : jj["bed_temp_range"])
            bed_temp_range.push_back(value.get<int>());
    }

    // The fan flags are the manifest's alone (OPCP 04, Capability flags), so status does not set them. The
    // nozzle offset calibration is a level, which the device config reads as whether it is offered at all.
    if (const auto level = opcp_level(jj, "support_nozzle_offset_calibration")) {
        opcp_nozzle_offset_calibration = *level;
        json config                                 = jj;
        config["support_nozzle_offset_calibration"] = *level >= 1;
        m_config->ParseConfig(config);
    } else {
        m_config->ParseConfig(jj);
    }

    const auto read_bool = [&jj](const char* key, bool& member) {
        if (jj.contains(key) && jj[key].is_boolean())
            member = jj[key].get<bool>();
    };
    read_bool("support_build_plate_marker_detect", is_support_build_plate_marker_detect);
    read_bool("support_ai_monitoring", is_support_spaghetti_detection);
    read_bool("support_send_to_sd", is_support_send_to_sdcard);
    read_bool("support_filament_backup", is_support_filament_backup);
    read_bool("support_update_remain", is_support_update_remain);
    read_bool("support_auto_recovery_step_loss", is_support_auto_recovery_step_loss);
    read_bool("support_prompt_sound", is_support_prompt_sound);
    read_bool("support_filament_tangle_detect", is_support_filament_tangle_detect);
    read_bool("support_1080dpi", is_support_1080dpi);
    read_bool("support_cloud_print_only", is_support_cloud_print_only);
    read_bool("support_motor_noise_cali", is_support_motor_noise_cali);
    read_bool("support_timelapse", is_support_timelapse);
    read_bool("support_user_preset", is_support_user_preset);
    read_bool("support_refresh_nozzle", is_support_refresh_nozzle);
    if (const auto level = opcp_level(jj, "support_bed_leveling"))
        is_support_bed_leveling = *level;
    if (jj.contains("bed_temperature_limit") && jj["bed_temperature_limit"].is_number_integer())
        bed_temperature_limit = jj["bed_temperature_limit"].get<int>();
}

// What a reply to the Slicer's own command tells the user: a refused load, home, chamber target or
// tool switch, the printer's reason for any other command the user asked for, or a temperature
// notice in err_code (OPCP 03, Reply fields; OPCP 05; OPCP 14, Temperature notifications).
void MachineObject::parse_opcp_command_notices(json& jj, const std::string& command, int sequence_id, bool key_field_only,
                                             OpcpReplyFeedback feedback)
{
    const int      failure  = OPCP::reply_failure(jj);
    const bool     own      = m_agent && is_studio_cmd(sequence_id);
    // Whether a notice of the command's own already told the user.
    bool told = opcp_note_unsupported("print." + command, failure, opcp_string(jj, "reason"));
    // The console logs the refusal of its script itself; a successful reply needs no notice.
    if (command == "gcode_line" && m_console_requests.count(sequence_id) != 0)
        told = true;

    // print.home refuses while a job runs, for Z while one is paused, and during another homing;
    // the refusal's reason says which.
    if (command == "home" && own && failure < 0) {
        const std::string reason = opcp_string(jj, "reason");
        // TRN %1% is the printer's own reason, such as "a job is printing".
        notify_command_refused(reason.empty() ? _L("The printer refused to home.")
                                              : GUI::format_wxstr(_L("The printer refused to home: %1%"), reason),
                               wxEmptyString, feedback);
        told = true;
    }

    // A refused tool switch leaves none pending, so the Device tab offers the tools again.
    if (command == "select_extruder" && own && failure < 0)
        targ_nozzle_id_from_pc = INVALID_EXTRUDER_ID;

    if (own && failure < 0 && !told) {
        const wxString notice = opcp_refusal_notice("print." + command, opcp_string(jj, "reason"));
        if (!notice.empty())
            notify_command_refused(notice, wxEmptyString, feedback);
    }
}

// Replies to system.* commands (OPCP 05, System and settings). The printer reports the print-file
// storage and the door settings in no status field, so a refused print_cache_set or set_door_stat puts
// back the setting it had.
void MachineObject::parse_opcp_system_reply(const json& system)
{
    const std::string command     = opcp_string(system, "command");
    const int         sequence_id = opcp_reply_sequence_id(system);
    if (command == "ext_cmd") {
        parse_opcp_extension_reply(system);
        handle_opcp_extension_reply(system);
    }
    const int failure = OPCP::reply_failure(system);
    if (failure >= 0 || !m_agent || !is_studio_cmd(sequence_id))
        return;
    if (command == "print_cache_set" && sequence_id == print_cache_set_sequence_id) {
        xcam__save_remote_print_file_to_storage            = print_cache_before_request;
        xcam__save_remote_print_file_to_storage_start_time = 0;
        print_cache_set_sequence_id                        = -1;
    }
    if (command == "set_door_stat" && sequence_id == door_stat_sequence_id) {
        xcam_door_open_check            = door_stat_before_request;
        xcam_door_open_check_start_time = 0;
        door_stat_sequence_id           = -1;
    }
}

bool MachineObject::opcp_note_unsupported(const std::string& command, int failure, const std::string& reason)
{
    // A printer that implements a command may still answer it -19 for another reason, such as
    // skip_objects while no job runs, so only this reason tells that it has none (OPCP 05, Summary).
    if (failure != -19 || reason != "unsupported command")
        return false;
    m_opcp_unsupported_commands.insert(command);
    // The commands of the OPCP-only controls of the Device and Storage tabs, which hide instead of
    // telling the refusal.
    static const std::set<std::string> hidden_controls = {"print.emergency_stop",     "print.motors_off",
                                                          "print.gcode_line",         "files.move",
                                                          "files.mkdir",              "files.rmdir",
                                                          "info.get_print_history",   "info.delete_print_history"};
    return hidden_controls.count(command) != 0;
}

wxString opcp_refusal_notice(const std::string& command, const std::string& reason)
{
    if (command == "print.project_file" || command == "print.gcode_file") {
        if (reason.empty())
            return _L("The printer did not start the print.");
        // TRN %1% is the printer's own reason, such as "a job is printing".
        return GUI::format_wxstr(_L("The printer did not start the print: %1%"), reason);
    }
    if (command == "print.select_extruder") {
        if (reason.empty())
            return _L("The printer did not switch to the tool.");
        // TRN %1% is the printer's own reason, such as "a job is in progress".
        return GUI::format_wxstr(_L("The printer did not switch to the tool: %1%"), reason);
    }
    // The Storage tab's changes to the printer's files, whose reply comes back to the tab itself.
    if (command == "files.mkdir") {
        if (reason.empty())
            return _L("The printer did not create the folder.");
        // TRN %1% is the printer's own reason, such as "path leaves the root".
        return GUI::format_wxstr(_L("The printer did not create the folder: %1%"), reason);
    }
    if (command == "files.rmdir") {
        if (reason.empty())
            return _L("The printer did not delete the folder.");
        // TRN %1% is the printer's own reason, such as "directory not empty".
        return GUI::format_wxstr(_L("The printer did not delete the folder: %1%"), reason);
    }
    if (command == "files.move") {
        if (reason.empty())
            return _L("The printer did not move the file.");
        // TRN %1% is the printer's own reason, such as "a job is loaded".
        return GUI::format_wxstr(_L("The printer did not move the file: %1%"), reason);
    }
    // The other commands the Device tab sends when the user asks, whose refusal only the reply tells.
    static const std::set<std::string> user_commands = {
        "print.pause",           "print.resume",          "print.stop",           "print.emergency_stop",
        "print.clean_print_error", "print.idle_ignore",   "print.ignore",         "print.buzzer_ctrl",
        "print.set_bed_temp",    "print.set_nozzle_temp", "print.set_ctt",        "print.xyz_ctrl",
        "print.set_extrusion_length", "print.motors_off", "print.gcode_line",     "print.print_speed",
        "print.print_option",    "print.set_fan",         "print.close_air_filt", "print.calibration",
        "print.extrusion_cali_set", "print.extrusion_cali_del", "print.extrusion_cali_sel", "print.refresh_nozzle",
        "print.ams_change_filament",
        "print.ams_control",     "print.ams_user_setting", "print.ams_filament_setting", "print.ams_get_rfid",
        "print.auto_stop_ams_dry", "print.ams_filament_drying", "print.skip_objects",
        "system.ledctrl",        "system.print_cache_set", "system.set_door_stat", "system.ext_cmd",
        "camera.ipcam_timelapse", "camera.ipcam_record_set", "camera.ipcam_resolution_set", "camera.ipcam_cap_pic_set",
    };
    if (user_commands.count(command) == 0)
        return {};
    if (reason.empty())
        return _L("The printer refused the command.");
    // TRN %1% is the printer's own reason, such as "xyz_ctrl is not allowed while printing".
    return GUI::format_wxstr(_L("The printer refused the command: %1%"), reason);
}

void MachineObject::notify_command_refused(const wxString& text, const wxString& title, OpcpReplyFeedback feedback)
{
    if (feedback == OpcpReplyFeedback::Covered)
        return;
    last_command_refusal = text;
    BOOST_LOG_TRIVIAL(warning) << "command refused: dev_id=" << dev_id
                               << " notice=" << redact_diagnostic_field(text.ToUTF8().data());
    // Only the running app shows notifications; a D notice has already presented the condition.
    if (feedback == OpcpReplyFeedback::Fallback && wxTheApp != nullptr)
        GUI::wxGetApp().push_notification(this, text, title,
                                          title.empty() ? UserNotificationStyle::UNS_NORMAL : UserNotificationStyle::UNS_WARNING_CONFIRM);
}

// print.push_status, field by field as OPCP 04's field registry lists them.
void MachineObject::parse_opcp_status(json& jj, bool key_field_only)
{
    m_push_count++;
    last_push_time = last_update_time;
    // The canonical status grammar reports modern tool blocks and the slot group; mark the paths
    // that distinguish it from the legacy packed report format even before a manifest arrives.
    // is_enable_ams_np stays a legacy capability flag, not a report-grammar marker.
    is_enable_np = true;

    // Job and progress. gcode_state is OPCP's only stage.
    if (jj.contains("print_type"))
        print_type = jj["print_type"].get<std::string>();
    if (jj.contains("print_percent"))
        update_print_progress(jj["print_percent"]);
    if (jj.contains("print_remain_time")) {
        if (jj["print_remain_time"].is_string())
            mc_left_time = stoi(jj["print_remain_time"].get<std::string>()) * 60;
        else if (jj["print_remain_time"].is_number_integer())
            mc_left_time = jj["print_remain_time"].get<int>() * 60;
    }
    DevStorage::ParseOpcp(jj, m_storage);
    if (const auto device_it = jj.find("device"); device_it != jj.end() && device_it->is_object())
        parse_device_additional(*device_it);

    if (!key_field_only) {
        try {
            m_fila_switch->ParseFilamentSwitches(jj);
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "parse_json: filament switch parse failed";
        }
        try {
            parse_status_tools_nozzles(jj);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "parse_json: tools/nozzles parse failed: " << e.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "parse_json: tools/nozzles parse failed: unknown exception";
        }
        parse_opcp_printer_state(jj);

        if (jj.contains("net")) {
            if (jj["net"].contains("conf"))
                network_wired = (jj["net"]["conf"].get<int>() & (0x1)) != 0;
            if (jj["net"].contains("info")) {
                for (auto& info_item : jj["net"]["info"]) {
                    if (!info_item.contains("ip"))
                        break;
                    const auto ip = info_item["ip"].get<int64_t>();
                    if (ip != 0)
                        set_dev_ip(DevUtil::convertToIp(ip));
                }
            }
        }

        try {
            if (jj.contains("online")) {
                if (jj["online"].contains("ahb"))
                    online_ahb = jj["online"]["ahb"].get<bool>();
                if (jj["online"].contains("rfid"))
                    online_rfid = jj["online"]["rfid"].get<bool>();
                if (jj["online"].contains("version"))
                    online_version = jj["online"]["version"].get<int>();
                // A new firmware version makes the Slicer ask for the versions again.
                if (last_online_version != online_version) {
                    last_online_version = online_version;
                    if (auto* app = dynamic_cast<GUI::GUI_App*>(wxTheApp))
                        app->CallAfter([this] { this->command_get_version(); });
                }
            }
        } catch (...) {}
    }

    if (jj.contains("gcode_state"))
        set_print_state(jj["gcode_state"].get<std::string>());
    is_support_wait_sending_finish = jj.contains("job_id");
    if (jj.contains("job_id"))
        job_id_ = DevJsonValParser::get_longlong_val(jj["job_id"]);
    if (jj.contains("subtask_name"))
        subtask_name = jj["subtask_name"].get<std::string>();

    if (!key_field_only) {
        if (jj.contains("layer_num"))
            curr_layer = jj["layer_num"].get<int>();
        if (jj.contains("total_layer_num")) {
            total_layers         = jj["total_layer_num"].get<int>();
            is_support_layer_num = total_layers != 0;
        } else {
            is_support_layer_num = false;
        }
        queue_number = jj.contains("queue_number") ? jj["queue_number"].get<int>() : 0;
        if (jj.contains("task_id"))
            task_id_ = jj["task_id"].get<std::string>();
        if (jj.contains("thumbnail_url") && jj["thumbnail_url"].is_string())
            m_agent_thumbnail_url = jj["thumbnail_url"].get<std::string>();
        if (jj.contains("gcode_file"))
            m_gcode_file = jj["gcode_file"].get<std::string>();
        if (jj.contains("gcode_file_prepare_percent")) {
            const std::string percent_str = jj["gcode_file_prepare_percent"].get<std::string>();
            if (!percent_str.empty())
                gcode_file_prepare_percent = atoi(percent_str.c_str());
        }
    }

    // A job of another vendor's cloud service carries its task ids; OPCP sends them as "0" or not at all.
    if (jj.contains("project_id") && jj.contains("profile_id") && jj.contains("subtask_id")) {
        obj_subtask_id = jj["subtask_id"].get<std::string>();
        int plate_index = -1;
        if (obj_subtask_id == "0" && jj["profile_id"].get<std::string>() != "0" && jj.contains("gcode_file")) {
            m_gcode_file        = jj["gcode_file"].get<std::string>();
            const int idx_start = m_gcode_file.find_last_of("_") + 1;
            const int idx_end   = m_gcode_file.find_last_of(".");
            if (idx_start > 0 && idx_end > idx_start) {
                plate_index   = atoi(m_gcode_file.substr(idx_start, idx_end - idx_start).c_str());
                m_plate_index = plate_index;
            }
        }
        update_slice_info(jj["project_id"].get<std::string>(), jj["profile_id"].get<std::string>(), jj["subtask_id"].get<std::string>(), plate_index);
        if (BBLSubTask* curr_task = get_subtask()) {
            curr_task->printing_status = print_status;
            curr_task->task_id         = jj["subtask_id"].get<std::string>();
        }
    }

    // Temperatures, fans and speed
    if (!key_field_only) {
        const auto  device_it = jj.find("device");
        const json* device    = device_it != jj.end() && device_it->is_object() ? &*device_it : nullptr;
        try {
            m_axis->ParseAxis(jj);
            m_chamber->ParseOpcp(jj);
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "parse_json: axis/chamber parse failed";
        }
        DevBed::ParseOpcp(jj, m_bed);
        if (jj.contains("frame_temper") && jj["frame_temper"].is_number())
            frame_temp = jj["frame_temper"].get<float>();
        // device.extruder reports whole degrees, and the flat fields add tool 0's decimals.
        if (!m_tools_block_rejected)
            ExtderSystemParser::ParseOpcpFlatTemps(jj, m_extder_system);

        const bool chamber_flat_reported = jj.contains("chamber_temper") && jj["chamber_temper"].is_number();
        const bool chamber_target_flat   = jj.contains("ctt") && jj["ctt"].is_number();
        if (chamber_flat_reported) {
            chamber_temp          = jj["chamber_temper"].get<float>();
            chamber_temp_reported = true;
        }
        if (chamber_target_flat)
            chamber_temp_target = jj["ctt"].get<float>();
        if (chamber_flat_reported || chamber_target_flat) {
            try {
                m_chamber->ParseOpcp(jj);
            } catch (...) {}
            if (!chamber_flat_reported)
                chamber_temp = m_chamber->GetChamberTemp();
            if (!chamber_target_flat)
                chamber_temp_target = m_chamber->GetChamberTempTarget();
        }
        if (jj.contains("wifi_signal"))
            wifi_signal = jj["wifi_signal"].get<std::string>();

        m_fan->ParseOpcpFan(jj);
        try {
            m_fan->ParseOpcpAirflow(jj);
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "parse_json: airflow parse failed";
        }
        // The room of the timelapse storage (OPCP 08, Timelapse storage). The merged status keeps it
        // through the diffs that leave it out, so a report without it means none.
        const auto cam_it   = device ? device->find("cam") : json::const_iterator{};
        const json* cam     = device && cam_it != device->end() && cam_it->is_object() ? &*cam_it : nullptr;
        auto        room_kb = [cam](const char* key) -> std::optional<std::uint64_t> {
            const auto it = cam ? cam->find(key) : json::const_iterator{};
            return cam && it != cam->end() && it->is_number_integer() && it->get<int64_t>() >= 0
                       ? std::make_optional(static_cast<std::uint64_t>(it->get<int64_t>()))
                       : std::nullopt;
        };
        timelapse_free_kb  = room_kb("tl_free_kb");
        timelapse_total_kb = room_kb("tl_total_kb");
        try {
            if (jj.contains("spd_mag"))
                printing_speed_mag = jj["spd_mag"].get<int>();
        } catch (...) {}
    }

    // Stages
    try {
        if (jj.contains("stg")) {
            stage_list_info.clear();
            if (jj["stg"].is_array()) {
                for (const auto& stage : jj["stg"])
                    for (const auto& value : stage)
                        stage_list_info.push_back(value.get<int>());
            }
        }
        if (jj.contains("stg_cur"))
            stage_curr = jj["stg_cur"].get<int>();
    } catch (...) {}

    // Lights: the chamber light is the one the Device tab switches, with chamber_light2 when the
    // printer has one. lights_report lists every light the printer shows, and the status it merges
    // into keeps it through the diffs, so a status without it, or with a list that leaves
    // chamber_light out, has no chamber light to switch, and it is off (OPCP 04, Fans, speed and lights).
    if (!key_field_only) {
        bool listed = false, second_listed = false;
        const auto lights_it = jj.find("lights_report");
        const bool has_lights_report = lights_it != jj.end() && lights_it->is_array();
        if (has_lights_report)
            for (const auto& light : *lights_it) {
                const std::string node = light.is_object() ? opcp_string(light, "node") : std::string();
                if (node == "chamber_light") {
                    listed = true;
                    m_lamp->SetChamberLight(opcp_string(light, "mode"));
                }
                second_listed = second_listed || node == "chamber_light2";
            }
        if (!listed)
            m_lamp->SetChamberLight(DevLamp::LIGHT_EFFECT_OFF);
        m_lamp->SetChamberLightListed(listed);
        m_lamp->SetChamberLight2Listed(second_listed);
    }

    parse_opcp_upgrade_state(jj);

    if (!key_field_only) {
        parse_opcp_camera_state(jj);
        DevPrintOptionsParser::ParseOpcpSnapshot(m_print_options, jj);
        if (jj.contains("hms"))
            m_hms_system->ParseHMSItems(jj["hms"]);
    }

    // Filament change progress: main 0 is no change and main 1 a load or an unload, whose sub names
    // the step. An absent ams_status, or a reserved main, names no step (OPCP 04, Filament change
    // progress).
    const auto ams_status_it = jj.find("ams_status");
    const int  ams_status    = ams_status_it != jj.end() && ams_status_it->is_number_integer() ? ams_status_it->get<int>() : -1;
    const int  change_state  = ams_status >= 0 ? (ams_status & 0xFF00) >> 8 : -1;
    if (change_state == AMS_STATUS_MAIN_IDLE || change_state == AMS_STATUS_MAIN_FILAMENT_CHANGE) {
        _parse_ams_status(ams_status);
    } else {
        ams_status_main = AMS_STATUS_MAIN_UNKNOWN;
        ams_status_sub  = 0;
    }

    // The pressure-advance table version: a canonical integer at the top level of the print
    // object. Absent (or malformed) means the printer keeps no table.
    cali_version = opcp_int(jj, "cali_version").value_or(-1);

    // The selected presets follow the printer only in the running app.
    if (wxTheApp != nullptr) {
        update_printer_preset_name();
        update_filament_list();
    }
    // The merged report holds the whole slot group, so a diff that omitted it still has the old one.
    parse_status_ams(jj, key_field_only);
    parse_external_slots(jj, key_field_only);
    parse_status_additional(jj);
    // Every tool has a spool holder even before the printer reports one.
    ensure_external_virtual_tray_slots();
}

// upgrade_state (OPCP 04, Firmware update state).
void MachineObject::parse_opcp_upgrade_state(json& jj)
{
    try {
        if (!jj.contains("upgrade_state"))
            return;
        json& state = jj["upgrade_state"];
        if (const auto it = state.find("consistency_request"); it != state.end() && it->is_boolean())
            upgrade_consistency_request = it->get<bool>();
        if (state.contains("status"))
            upgrade_status = state["status"].get<std::string>();
        if (state.contains("progress"))
            upgrade_progress = state["progress"].get<std::string>();
        if (state.contains("new_version_state"))
            upgrade_new_version = state["new_version_state"].get<int>() == 1;
        if (state.contains("ota_new_version_number"))
            ota_new_version_number = state["ota_new_version_number"].get<std::string>();
        if (state.contains("module"))
            upgrade_module = state["module"].get<std::string>();
        if (state.contains("message"))
            upgrade_message = state["message"].get<std::string>();
        if (state.contains("force_upgrade"))
            upgrade_force_upgrade = state["force_upgrade"].get<bool>();
        if (state.contains("err_code"))
            upgrade_err_code = state["err_code"].get<int>();

        if (state.contains("dis_state")) {
            const int dis_state = state["dis_state"].get<int>();
            // A finished update makes the Slicer ask for the versions again.
            if ((int) upgrade_display_state != dis_state && dis_state == 3) {
                if (auto* app = dynamic_cast<GUI::GUI_App*>(wxTheApp))
                    app->CallAfter([this] { this->command_get_version(); });
            }
            if (upgrade_display_hold_count > 0) {
                upgrade_display_hold_count--;
            } else {
                upgrade_display_state = (DevFirmwareUpgradingState) dis_state;
                if (upgrade_display_state == DevFirmwareUpgradingState::UpgradingAvaliable && is_lan_mode_printer())
                    upgrade_display_state = DevFirmwareUpgradingState::UpgradingUnavaliable;
            }
        } else if (upgrade_display_hold_count > 0) {
            upgrade_display_hold_count--;
        } else if (upgrade_status == "DOWNLOADING" || upgrade_status == "FLASHING" || upgrade_status == "UPGRADE_REQUEST" ||
                   upgrade_status == "PRE_FLASH_START" || upgrade_status == "PRE_FLASH_SUCCESS") {
            upgrade_display_state = DevFirmwareUpgradingState::UpgradingInProgress;
        } else if (upgrade_status == "UPGRADE_SUCCESS" || upgrade_status == "DOWNLOAD_FAIL" || upgrade_status == "FLASH_FAIL" ||
                   upgrade_status == "PRE_FLASH_FAIL" || upgrade_status == "UPGRADE_FAIL") {
            upgrade_display_state = DevFirmwareUpgradingState::UpgradingFinished;
        } else {
            upgrade_display_state = upgrade_new_version ? DevFirmwareUpgradingState::UpgradingAvaliable :
                                                          DevFirmwareUpgradingState::UpgradingUnavaliable;
        }

        if (state.contains("new_ver_list")) {
            m_new_ver_list_exist = true;
            new_ver_list.clear();
            for (auto& ver_item : state["new_ver_list"]) {
                if (!ver_item.contains("name"))
                    continue;
                DevFirmwareVersionInfo ver_info;
                ver_info.name = ver_item["name"].get<std::string>();
                if (ver_item.contains("cur_ver"))
                    ver_info.sw_ver = ver_item["cur_ver"].get<std::string>();
                if (ver_item.contains("new_ver"))
                    ver_info.sw_new_ver = ver_item["new_ver"].get<std::string>();
                if (ver_info.name == "ota")
                    ota_new_version_number = ver_info.sw_new_ver;
                new_ver_list.insert(std::make_pair(ver_info.name, ver_info));
            }
        } else {
            new_ver_list.clear();
        }
    } catch (...) {}
}

// ipcam's recording, timelapse and resolution settings and xcam's detectors (OPCP 08). The agent
// reads the stream and the picture's orientation itself.
void MachineObject::parse_opcp_camera_state(json& jj)
{
    const auto ipcam_it = jj.find("ipcam");
    const bool has_ipcam_block = ipcam_it != jj.end() && ipcam_it->is_object();
    const auto xcam_it = jj.find("xcam");
    const json* xcam   = xcam_it != jj.end() && xcam_it->is_object() ? &*xcam_it : nullptr;

    try {
        if (has_ipcam_block) {
            const json& ipcam = *ipcam_it;
            if (ipcam.contains("ipcam_record") && ipcam["ipcam_record"].is_string() &&
                time(nullptr) - camera_recording_ctl_start > HOLD_TIME_3SEC)
                camera_recording_when_printing = ipcam["ipcam_record"].get<std::string>() == "enable";
            if (ipcam.contains("recording") && ipcam["recording"].is_boolean())
                camera_recording = ipcam["recording"].get<bool>();
            if (ipcam.contains("virtual_camera") && ipcam["virtual_camera"].is_string())
                virtual_camera = ipcam["virtual_camera"].get<std::string>() == "enabled";
            if (ipcam.contains("timelapse") && ipcam["timelapse"].is_string()) {
                if (camera_timelapse_hold_count > 0)
                    camera_timelapse_hold_count--;
                else
                    camera_timelapse = ipcam["timelapse"].get<std::string>() == "enable";
            }
            if (ipcam.contains("ipcam_dev") && ipcam["ipcam_dev"].is_string()) {
                has_ipcam = ipcam["ipcam_dev"].get<std::string>() == "1";
                if (!has_ipcam)
                    webcam_stream_url.clear();
            }
            if (ipcam.contains("resolution") && ipcam["resolution"].is_string()) {
                if (camera_resolution_hold_count > 0)
                    camera_resolution_hold_count--;
                else
                    camera_resolution = ipcam["resolution"].get<std::string>();
            }
            if (ipcam.contains("resolution_supported") && ipcam["resolution_supported"].is_array()) {
                std::vector<std::string> resolution_supported;
                for (const auto& res : ipcam["resolution_supported"])
                    resolution_supported.emplace_back(res.get<std::string>());
                camera_resolution_supported.swap(resolution_supported);
            }
            if (ipcam.contains("rtsp_url") && ipcam["rtsp_url"].is_string()) {
                local_rtsp_url = ipcam["rtsp_url"].get<std::string>();
                liveview_local = local_rtsp_url.empty()          ? LVL_None :
                                 local_rtsp_url == "disable"     ? LVL_Disable :
                                 boost::algorithm::starts_with(local_rtsp_url, "rtsps") ? LVL_Rtsps : LVL_Rtsp;
            }
        }
    } catch (...) {}

    try {
        const bool refined_detector_support =
            is_support_spaghetti_detection || is_support_purgechutepileup_detection ||
            is_support_nozzleclumping_detection || is_support_airprinting_detection;
        xcam_disable_ai_detection_display = xcam != nullptr && refined_detector_support;

        if (xcam) {
            const json& xcam_json = *xcam;
            const auto read_sensitivity = [&xcam_json](const char* key, std::string& out) {
                const auto it = xcam_json.find(key);
                if (it == xcam_json.end())
                    return;
                if (it->is_null()) {
                    out.clear();
                    return;
                }
                if (!it->is_string()) {
                    out.clear();
                    return;
                }
                const std::string& value = it->get_ref<const std::string&>();
                out = (value == "low" || value == "medium" || value == "high") ? value : std::string();
            };
            const auto read_bool = [&xcam_json](const char* key, bool& out) {
                const auto it = xcam_json.find(key);
                if (it != xcam_json.end() && it->is_boolean())
                    out = it->get<bool>();
            };

            if (time(nullptr) - xcam_ai_monitoring_hold_start > HOLD_TIME_3SEC) {
                if (const auto it = xcam_json.find("printing_monitor"); it != xcam_json.end() && it->is_boolean()) {
                    xcam_ai_monitoring = it->get<bool>();
                } else if (const auto legacy = xcam_json.find("spaghetti_detector");
                           legacy != xcam_json.end() && legacy->is_boolean()) {
                    xcam_ai_monitoring = legacy->get<bool>();
                    if (const auto halt = xcam_json.find("print_halt");
                        halt != xcam_json.end() && halt->is_boolean() && halt->get<bool>())
                        xcam_ai_monitoring_sensitivity = "medium";
                }
                if (const auto it = xcam_json.find("halt_print_sensitivity"); it != xcam_json.end()) {
                    if (it->is_string()) {
                        const std::string& value = it->get_ref<const std::string&>();
                        if (value == "low" || value == "medium" || value == "high")
                            xcam_ai_monitoring_sensitivity = value;
                    }
                }
                read_bool("pileup_detector", xcam_purgechutepileup_detection);
                read_sensitivity("pileup_detector_sensitivity", xcam_purgechutepileup_detection_sensitivity);
                read_bool("clump_detector", xcam_nozzleclumping_detection);
                read_sensitivity("clump_detector_sensitivity", xcam_nozzleclumping_detection_sensitivity);
                read_bool("airprint_detector", xcam_airprinting_detection);
                read_sensitivity("airprint_detector_sensitivity", xcam_airprinting_detection_sensitivity);
            }
            if (time(nullptr) - xcam_first_layer_hold_start > HOLD_TIME_3SEC)
                read_bool("first_layer_inspector", xcam_first_layer_inspector);
            if (time(nullptr) - xcam_buildplate_marker_hold_start > HOLD_TIME_3SEC) {
                if (const auto it = xcam_json.find("buildplate_marker_detector");
                    it != xcam_json.end() && it->is_boolean()) {
                    is_support_build_plate_marker_detect = true;
                    xcam_buildplate_marker_detector       = it->get<bool>();
                } else {
                    is_support_build_plate_marker_detect = false;
                }
            }
        }
    } catch (...) {}
}

// A print.gcode_line reply to the console's request: a refusal shows its reason in the log. A
// successful reply is a plain ack and reports no output or end of the script
// (OPCP 03, Outcome after the reply).
void MachineObject::parse_opcp_console_reply(const json& print)
{
    const int sequence_id = opcp_reply_sequence_id(print);
    if (m_console_requests.erase(sequence_id) == 0)
        return;
    if (OPCP::reply_failure(print) < 0)
        m_console.add_failure(sequence_id, GUI::into_u8(opcp_refusal_notice("print.gcode_line", opcp_string(print, "reason"))));
}

void MachineObject::parse_opcp_print_reply(json& jj, const std::string& command, bool key_field_only,
                                            OpcpReplyFeedback feedback)
{
    // A canonical reply may carry the updated table version; keep state in step if so.
    if (const auto version = opcp_int(jj, "cali_version"))
        cali_version = *version;
    if (command == "gcode_line") {
        parse_opcp_console_reply(jj);
        return;
    }
    // The id the calibration pages key a slot by: a spool holder's own id, else the slot's pair.
    const auto calibration_tray_id = [this](int ams_id, int slot_id) {
        if (ams_id < 0 || slot_id < 0)
            return -1;
        return is_opcp_spool_holder(ams_id) ? ams_id : opcp_slot_key(ams_id, slot_id);
    };
    if (command == "ams_filament_setting" && !key_field_only) {
        handle_ams_filament_setting_ack(jj);
    } else if (command == "xcam_control_set" && !key_field_only) {
        handle_legacy_xcam_control_echo(jj);
    } else if (command == "extrusion_cali" || command == "flowrate_cali") {
        if (OPCP::reply_failure(jj) < 0) {
            const std::string reason = opcp_string(jj, "reason");
            wxString          info;
            if (reason == "invalid nozzle_diameter" || reason == "nozzle_diameter is not supported")
                info = _L("This calibration does not support the currently selected nozzle diameter");
            else if (reason == "invalid handle_flowrate_cali param")
                info = _L("Current flowrate cali param is invalid");
            else if (reason == "nozzle_diameter is not matched")
                info = _L("Selected diameter and machine diameter do not match");
            else if (reason == "generate auto filament cali gcode failure")
                info = _L("Failed to generate calibration G-code");
            else
                info = reason;
            notify_command_refused(info, _L("Calibration error"), feedback);
            BOOST_LOG_TRIVIAL(info) << command << " result fail, reason = " << redact_diagnostic_field(reason);
        }
    } else if (command == "extrusion_cali_get") {
        // The whole table's reply replaces the table. A printer whose table does not fit one reply answers
        // the whole read -1, and is read once per nozzle diameter instead: each of those replies holds one
        // diameter's entries, which replace the ones the table had for it, so they merge. A reply that answers
        // no awaited request is another read's (OPCP 05, print.extrusion_cali_get).
        const int sequence_id = opcp_reply_sequence_id(jj);
        if (sequence_id < 0 || pa_tab_reads.erase(sequence_id) == 0)
            return;
        PaTabFilter filter;
        if (const auto filter_it = pa_tab_filters.find(sequence_id); filter_it != pa_tab_filters.end()) {
            filter = filter_it->second;
            pa_tab_filters.erase(filter_it);
        }
        BOOST_LOG_TRIVIAL(info) << "extrusion_cali_get: " << redact_diagnostic_text(jj);
        const bool whole = sequence_id == pa_tab_whole_read;
        if (whole)
            pa_tab_whole_read = -1;
        if (whole && OPCP::reply_failure(jj) == -1) {
            pa_tab_by_diameter = true;
            command_get_new_opcp_pa_diameters();
        } else if (OPCP::reply_succeeded(jj)) {
            pa_tab_read_succeeded = true;
            last_cali_version     = cali_version;
            // Each entry names its diameter; the reply names one only when the request did.
            const float diameter  = opcp_number(jj, "nozzle_diameter");
            if (whole)
                pa_calib_tab.clear();
            else
                pa_calib_tab.erase(std::remove_if(pa_calib_tab.begin(), pa_calib_tab.end(),
                                                  [diameter](const PACalibResult& entry) {
                                                      return std::lround(entry.nozzle_diameter * 100.0f) == std::lround(diameter * 100.0f);
                                                  }),
                                   pa_calib_tab.end());
            if (const auto filaments_it = jj.find("filaments"); filaments_it != jj.end() && filaments_it->is_array()) {
                for (const json& filament : *filaments_it) {
                    // An entry whose fields have the wrong types is left out.
                    try {
                        PACalibResult result;
                        result.tray_id = -1;
                        result.ams_id  = -1;
                        result.slot_id = -1;
                        if (!fill_pa_calibration_common(filament, result, diameter, 0.0f, 0.0f))
                            continue;
                        // A whole-table response fills the shared table unfiltered; individual
                        // views filter their own copy by tool/diameter/flow. Partial (merge)
                        // responses keep the request's per-diameter/extruder filter.
                        if (!whole) {
                            if (filter.nozzle_diameter > 0.0f &&
                                std::lround(result.nozzle_diameter * 100.0f) != std::lround(filter.nozzle_diameter * 100.0f))
                                continue;
                            if (filter.use_extruder_id && filter.extruder_id >= 0 && result.extruder_id != filter.extruder_id)
                                continue;
                        }
                        if (result.ams_id >= 0 && result.slot_id >= 0) {
                            result.tray_id = calibration_tray_id(result.ams_id, result.slot_id);
                        } else if (result.tray_id < 0) {
                            result.tray_id = -1; // no slot address was reported; never invent one
                        }
                        if (check_pa_result_validation(result))
                            pa_calib_tab.push_back(result);
                        else
                            BOOST_LOG_TRIVIAL(info) << "pa result is invalid";
                    } catch (...) {}
                }
            }
        }
        if (pa_tab_reads.empty()) {
            pa_tab_filters.clear();
            request_tab_from_bbs = false;
            has_get_pa_calib_tab = pa_tab_read_succeeded;
        }
    } else if (command == "extrusion_cali_get_result") {
        // The results of the last pressure-advance run, each naming its slot by its pair (OPCP 06,
        // Calibration commands). A failed reply answers the request with no result.
        BOOST_LOG_TRIVIAL(info) << "extrusion_cali_get_result: " << redact_diagnostic_text(jj);
        reset_pa_cali_result();
        get_pa_calib_result = true;
        if (!OPCP::reply_succeeded(jj))
            return;
        const float diameter = opcp_number(jj, "nozzle_diameter");
        if (const auto filaments_it = jj.find("filaments"); filaments_it != jj.end() && filaments_it->is_array()) {
            for (const json& filament : *filaments_it) {
                try {
                    PACalibResult result;
                    result.tray_id = -1;
                    result.ams_id  = -1;
                    result.slot_id = -1;
                    if (!fill_pa_calibration_common(filament, result, diameter, 0.0f, 0.0f))
                        continue;
                    if (result.ams_id >= 0 && result.slot_id >= 0) {
                        result.tray_id = calibration_tray_id(result.ams_id, result.slot_id);
                    } else if (result.tray_id < 0) {
                        result.tray_id = -1; // no slot address was reported; never invent one
                    }
                    // A result that names no tool is the one the calibration ran the slot on.
                    if (!filament.contains("extruder_id")) {
                        if (const auto preset = std::find_if(selected_cali_preset.begin(), selected_cali_preset.end(),
                                                             [&result](const CaliPresetInfo& info) { return info.tray_id == result.tray_id; });
                            preset != selected_cali_preset.end())
                            result.extruder_id = preset->extruder_id;
                    }
                    if (check_pa_result_validation(result))
                        pa_calib_results.push_back(result);
                    else
                        BOOST_LOG_TRIVIAL(info) << "pa result is invalid";
                } catch (...) {}
            }
        }
    } else if (command == "flowrate_get_result" && !key_field_only) {
        // As above, each result names its slot by its pair.
        reset_flow_rate_cali_result();
        get_flow_calib_result = true;
        if (!OPCP::reply_succeeded(jj))
            return;
        const float diameter = opcp_number(jj, "nozzle_diameter");
        if (const auto filaments_it = jj.find("filaments"); filaments_it != jj.end() && filaments_it->is_array()) {
            for (const json& filament : *filaments_it) {
                try {
                    const auto ams_it  = filament.find("ams_id");
                    const auto slot_it = filament.find("slot_id");
                    const auto tray_it = filament.find("tray_id");
                    if ((ams_it != filament.end() && !ams_it->is_number_integer()) ||
                        (slot_it != filament.end() && !slot_it->is_number_integer()) ||
                        (tray_it != filament.end() && !tray_it->is_number_integer()))
                        continue;
                    FlowRatioCalibResult result;
                    result.tray_id = -1;
                    if (ams_it != filament.end() && slot_it != filament.end())
                        result.tray_id = calibration_tray_id(ams_it->get<int>(), slot_it->get<int>());
                    else if (tray_it != filament.end())
                        result.tray_id = tray_it->get<int>();
                    result.filament_id     = opcp_string(filament, "filament_id");
                    result.setting_id      = opcp_string(filament, "setting_id");
                    result.nozzle_diameter = diameter;
                    result.flow_ratio      = opcp_number(filament, "flow_ratio");
                    result.confidence      = filament.contains("confidence") && filament["confidence"].is_number_integer()
                                                 ? filament["confidence"].get<int>()
                                                 : 0;
                    flow_ratio_results.push_back(result);
                } catch (...) {}
            }
        }
    }
}

// Replies to camera.ipcam_* commands: a setting's successful reply echoes the setting it applied, and
// a failed one echoes nothing; the timelapse storage check's two replies answer the requests they
// match (OPCP 08).
void MachineObject::parse_opcp_camera_reply(json& camera)
{
    try {
        const std::string command     = opcp_string(camera, "command");
        const int         sequence_id = opcp_reply_sequence_id(camera);
        if (command == "ipcam_get_media_info" && sequence_id >= 0 && sequence_id == timelapse_check_sequence_id) {
            // A failed check counts as no answer: the print goes ahead.
            const int  failure             = OPCP::reply_failure(camera);
            timelapse_storage_check_result = OPCP::reply_succeeded(camera) ? 0 : failure < 0 ? failure : -1;
            const auto enough_it           = camera.find("is_enough");
            timelapse_storage_is_enough    = enough_it == camera.end() || !enough_it->is_boolean() || enough_it->get<bool>();
            const auto count_it            = camera.find("file_count");
            timelapse_storage_file_count   = count_it != camera.end() && count_it->is_number_integer() ? count_it->get<int>() : 0;
            timelapse_storage_check_done   = true;
            BOOST_LOG_TRIVIAL(info) << "timelapse storage check: result=" << timelapse_storage_check_result
                                    << " is_enough=" << timelapse_storage_is_enough << " file_count=" << timelapse_storage_file_count;
        } else if (command == "ipcam_delete_oldest_timelapse" && sequence_id >= 0 && sequence_id == timelapse_delete_sequence_id) {
            // Any reply ends the wait, including one sent before the deletions finish (OPCP 08, Timelapse storage).
            timelapse_delete_done = true;
            BOOST_LOG_TRIVIAL(info) << "timelapse deletion answered: result=" << camera.value("result", json()).dump();
        } else if (!OPCP::reply_succeeded(camera)) {
            BOOST_LOG_TRIVIAL(info) << "camera." << command << " failed: "
                                    << redact_diagnostic_field(opcp_string(camera, "reason"));
            if (command == "ipcam_timelapse" && sequence_id >= 0 && sequence_id == camera_timelapse_sequence_id) {
                camera_timelapse             = camera_timelapse_before_request;
                camera_timelapse_hold_count  = 0;
                camera_timelapse_sequence_id = -1;
            }
        } else if (command == "ipcam_timelapse") {
            if (camera_timelapse_hold_count > 0) {
                camera_timelapse_hold_count--;
            } else {
                if (camera["control"].get<std::string>() == "enable") camera_timelapse = true;
                if (camera["control"].get<std::string>() == "disable") camera_timelapse = false;
                BOOST_LOG_TRIVIAL(info) << "ack of timelapse = " << camera_timelapse;
            }
        } else if (command == "ipcam_record_set") {
            if (time(nullptr) - camera_recording_ctl_start > HOLD_TIME_3SEC) {
                if (camera["control"].get<std::string>() == "enable") camera_recording_when_printing = true;
                if (camera["control"].get<std::string>() == "disable") camera_recording_when_printing = false;
                BOOST_LOG_TRIVIAL(info) << "ack of ipcam_record_set " << camera_recording_when_printing;
            }
        } else if (command == "ipcam_resolution_set") {
            if (camera_resolution_hold_count > 0) {
                camera_resolution_hold_count--;
            } else {
                camera_resolution = camera["resolution"].get<std::string>();
                BOOST_LOG_TRIVIAL(info) << "ack of resolution = " << camera_resolution;
            }
        }
    } catch (...) {}
}

// Replies to upgrade.* commands (OPCP 05, Firmware and upgrade).
void MachineObject::parse_opcp_upgrade_reply(json& upgrade)
{
    try {
        if (!upgrade.contains("command"))
            return;
        if (upgrade["command"].get<std::string>() == "upgrade_confirm" && !reply_echo_failed(upgrade)) {
            upgrade_display_state      = DevFirmwareUpgradingState::UpgradingInProgress;
            upgrade_display_hold_count = HOLD_COUNT_MAX;
            BOOST_LOG_TRIVIAL(info) << "ack of upgrade_confirm";
        }
    } catch (...) {}
}

void MachineObject::set_ctt_dlg( wxString text){
    if (wxTheApp == nullptr)
        return;
    if (!m_set_ctt_dlg) {
        m_set_ctt_dlg = true;
        // Parented so it is destroyed with the main frame: a parentless top-level window,
        // even hidden, keeps wx from leaving the event loop on exit.
        auto print_error_dlg = new GUI::SecondaryCheckDialog(GUI::wxGetApp().mainframe, wxID_ANY, _L("Warning"), GUI::SecondaryCheckDialog::VisibleButtons::ONLY_CONFIRM); // ORCA VisibleButtons instead ButtonStyle
        print_error_dlg->update_text(text);
        print_error_dlg->Bind(wxEVT_SHOW, [this](auto& e) {
            if (!e.IsShown()) {
                m_set_ctt_dlg = false;
            }
            });
        print_error_dlg->Bind(wxEVT_CLOSE_WINDOW, [this](auto& e) {
            e.Skip();
            m_set_ctt_dlg = false;
            });
        print_error_dlg->on_show();

    }
}

void MachineObject::show_unsupported_dlg(int code)
{
    // why: a dead control invites repeat clicks, and the frame is modeless - without the guard
    // every click stacks another one. Same shape as set_ctt_dlg above, including the reset on
    // both hide and close so a dismissed dialog can reappear on the next attempt.
    if (m_unsupported_dlg_shown) {
        return;
    }
    m_unsupported_dlg_shown = true;

    // why: two codes so the user learns which kind of dead end this is - the slicer having no
    // translation for the command, or the printer's own config lacking the hardware to run it.
    const wxString text = (code == ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE) ?
                              _L("This printer is not configured with the hardware this control needs.") :
                              _L("This control is not supported on this printer.");

    // note: constructed directly rather than through CallAfter because every publish_json caller
    // is on the UI thread - clicks come from wx handlers, and the agent marshals its own push
    // callbacks back to main before parse_json runs. set_ctt_dlg relies on the same property.
    // Parented for the same reason as in set_ctt_dlg.
    auto unsupported_dlg = new GUI::SecondaryCheckDialog(GUI::wxGetApp().mainframe, wxID_ANY, _L("Warning"),
                                                         GUI::SecondaryCheckDialog::VisibleButtons::ONLY_CONFIRM);
    unsupported_dlg->update_text(text);
    unsupported_dlg->Bind(wxEVT_SHOW, [this](auto& e) {
        if (!e.IsShown()) {
            m_unsupported_dlg_shown = false;
        }
        });
    unsupported_dlg->Bind(wxEVT_CLOSE_WINDOW, [this](auto& e) {
        e.Skip();
        m_unsupported_dlg_shown = false;
        });
    unsupported_dlg->on_show();
}

int MachineObject::publish_gcode(std::string gcode_str)
{
    json j;
    j["print"]["command"] = "gcode_line";
    j["print"]["param"] = gcode_str;
    j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);

    return publish_json(j);
}

void MachineObject::update_device_cert_state(bool ready)
{
    device_cert_installed = ready;
}

BBLSubTask* MachineObject::get_subtask()
{
    if (!subtask_)
        subtask_ = new BBLSubTask(nullptr);
    return subtask_;
}

BBLModelTask* MachineObject::get_modeltask()
{
    return model_task;
}

void MachineObject::set_modeltask(BBLModelTask* task)
{
    model_task = task;
}

void MachineObject::update_model_task()
{
    if (request_model_result > 10) return;
    if (!m_agent) return;
    if (!model_task) return;
    if (!subtask_) return;
    if (model_task->task_id != subtask_->task_id) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " times: " << request_model_result << " model_task_id !=subtask_id";
        return;
    }
    if (model_task->instance_id <= 0) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " times: " << request_model_result << " instance_id <= 0";
        return;
    }

    if ((!subtask_id_.empty() && last_subtask_id_ != subtask_id_) || get_model_mall_result_need_retry) {
        if (!subtask_id_.empty() && last_subtask_id_ != subtask_id_) {
            BOOST_LOG_TRIVIAL(info) << "update_model_task: last=" << last_subtask_id_ << ", curr=" << subtask_id_;
            last_subtask_id_     = subtask_id_;
            request_model_result = 0;
        }
        if (get_model_mall_result_need_retry) {
            BOOST_LOG_TRIVIAL(info) << "need retry";
            get_model_mall_result_need_retry = false;
        }
    } else {
        BOOST_LOG_TRIVIAL(info) << "subtask_id_ no change and do not need retry";
        return;
    }

    int curr_instance_id = model_task->instance_id;
    if (rating_info) {
        delete rating_info;
        rating_info = nullptr;
    }
    get_model_task_thread = new boost::thread([this, curr_instance_id, token = std::weak_ptr<int>(m_token)]{
        if (token.expired()) { return; }
        try {
            std::string  rating_result;
            unsigned int http_code = 404;
            std::string  http_error;
            int          res = -1;
            res = m_agent->get_model_mall_rating_result(curr_instance_id, rating_result, http_code, http_error, Slic3r::GUI::wxGetApp().get_printer_cloud_provider());
            request_model_result++;
            BOOST_LOG_TRIVIAL(info) << "request times: " << request_model_result << " http code: " << http_code;
            auto rating_info = new DevPrintTaskRatingInfo();
            rating_info->http_code = http_code;
            if (0 == res && 200 == http_code) {
                try {
                    json rating_json = json::parse(rating_result);
                    if (rating_json.contains("id")) {
                        rating_info->rating_id = rating_json["id"].get<unsigned int>();
                        //rating id is necessary info, so rating id must have
                        request_model_result            = 0;
                        rating_info->request_successful = true;
                        BOOST_LOG_TRIVIAL(info) << "get rating id";
                    } else {
                        rating_info->request_successful = false;
                        BOOST_LOG_TRIVIAL(info) << "can not get rating id";
                        Slic3r::GUI::wxGetApp().CallAfter([this, token, rating_info]() {
                            if (!token.expired()) this->rating_info = rating_info;
                        });
                        return;
                    }
                    if (rating_json.contains("score")) {
                            rating_info->start_count = rating_json["score"].get<int>();
                        }
                    if (rating_json.contains("content"))
                        rating_info->content = rating_json["content"].get<std::string>();
                    if (rating_json.contains("successPrinted"))
                        rating_info->success_printed = rating_json["successPrinted"].get<bool>();
                    if (rating_json.contains("images")) {
                        rating_info->image_url_paths = rating_json["images"].get<std::vector<std::string>>();
                    }
                    Slic3r::GUI::wxGetApp().CallAfter([this, token, rating_info]() {
                        if (!token.expired()) this->rating_info = rating_info;
                    });
                } catch (...) {
                    BOOST_LOG_TRIVIAL(info) << "parse model mall result json failed";
                }
            }
            else {
                rating_info->request_successful = false;
                Slic3r::GUI::wxGetApp().CallAfter([this, token, rating_info]() {
                    if (!token.expired()) this->rating_info = rating_info;
                });
                BOOST_LOG_TRIVIAL(info) << "model mall result request failed, request time: " << request_model_result << " http_code: " << http_code
                                        << " error msg: " << http_error;
                return;
            }
        }
        catch (...) {
            BOOST_LOG_TRIVIAL(info) << "get mall model rating id failed and hide scoring page";
        }
    });
}

void MachineObject::free_slice_info()
{
    if (get_slice_info_thread)
    {
        if (get_slice_info_thread->joinable())
        {
            get_slice_info_thread->interrupt();
            get_slice_info_thread->join();
        }

        delete get_slice_info_thread;
        get_slice_info_thread = nullptr;
    }

    if (slice_info)
    {
        delete slice_info;
        slice_info = nullptr;
    }
}

void MachineObject::update_slice_info(std::string project_id, std::string profile_id, std::string subtask_id, int plate_idx)
{
    if (!m_agent) return;

    if (project_id_ != project_id || profile_id_ != profile_id || slice_info == nullptr || subtask_id_ != subtask_id) {
        project_id_ = project_id;
        profile_id_ = profile_id;
        subtask_id_ = subtask_id;

        if (project_id.empty()
            || profile_id.empty()
            || subtask_id.empty()) {
            return;
        }

        if (project_id.compare("0") == 0
            || profile_id.compare("0") == 0
            || subtask_id.compare("0") == 0) return;

        BOOST_LOG_TRIVIAL(trace) << "slice_info: start";
        slice_info = new BBLSliceInfo();
        get_slice_info_thread = new boost::thread([this, project_id, profile_id, subtask_id, plate_idx] {
            int plate_index = -1;

            if (!m_agent) return;
            if (!slice_info) return;
            if (!get_slice_info_thread) return;/*STUDIO-12264*/
            if (get_slice_info_thread->interruption_requested()) { return;}

            if (plate_idx >= 0) {
                plate_index = plate_idx;
                this->m_plate_index = plate_idx;
            }
            else {
                std::string subtask_json;
                unsigned http_code = 0;
                std::string http_body;
                if (m_agent->get_subtask_info(subtask_id, &subtask_json, &http_code, &http_body,
                                              Slic3r::GUI::wxGetApp().get_printer_cloud_provider()) == 0) {
                    try {
                        if (!subtask_json.empty()) {

                            json task_j = json::parse(subtask_json);
                            if (task_j.contains("content")) {
                                std::string content_str = task_j["content"].get<std::string>();
                                json content_j = json::parse(content_str);
                                plate_index = content_j["info"]["plate_idx"].get<int>();
                            }

                            if (task_j.contains("context") && task_j["context"].contains("plates")) {
                                for (int i = 0; i < task_j["context"]["plates"].size(); i++) {
                                    if (task_j["context"]["plates"][i].contains("index") && task_j["context"]["plates"][i]["index"].get<int>() == plate_index) {
                                        if (task_j["context"]["plates"][i].contains("thumbnail") && task_j["context"]["plates"][i]["thumbnail"].contains("url")) {
                                            slice_info->thumbnail_url = task_j["context"]["plates"][i]["thumbnail"]["url"].get<std::string>();
                                        }
                                        if (task_j["context"]["plates"][i].contains("prediction")) {
                                            slice_info->prediction = task_j["context"]["plates"][i]["prediction"].get<int>();
                                        }
                                        if (task_j["context"]["plates"][i].contains("weight")) {
                                            slice_info->weight = task_j["context"]["plates"][i]["weight"].get<float>();
                                        }
                                        if (!task_j["context"]["plates"][i]["filaments"].is_null()) {
                                            for (auto filament : task_j["context"]["plates"][i]["filaments"]) {
                                                FilamentInfo f;
                                                if(filament.contains("color")){
                                                    f.color = filament["color"].get<std::string>();
                                                }
                                                if (filament.contains("type")) {
                                                    f.type = filament["type"].get<std::string>();
                                                }
                                                if (filament.contains("used_g")) {
                                                    f.used_g = stof(filament["used_g"].get<std::string>());
                                                }
                                                if (filament.contains("used_m")) {
                                                    f.used_m = stof(filament["used_m"].get<std::string>());
                                                }
                                                slice_info->filaments_info.push_back(f);
                                            }
                                        }
                                        BOOST_LOG_TRIVIAL(trace) << "task_info: thumbnail url=" << slice_info->thumbnail_url;
                                    }
                                }
                            }
                            else {
                                BOOST_LOG_TRIVIAL(error) << "task_info: no context or plates";
                            }
                        }
                    }
                    catch (...) {
                    }
                }
                else {
                    BOOST_LOG_TRIVIAL(error) << "task_info: get subtask id failed!";
                }
            }
            // this->m_plate_index = plate_index;
            });
    }
}

void MachineObject::get_firmware_info()
{
    m_firmware_valid = false;
    if (m_firmware_thread_started)
        return;

    boost::thread update_info_thread = Slic3r::create_thread(
        [&] {
            m_firmware_thread_started = true;
            int          result = 0;
            unsigned int http_code;
            std::string  http_body;
            if (!m_agent) return;
            result = m_agent->get_printer_firmware(get_dev_id(), &http_code, &http_body, Slic3r::GUI::wxGetApp().get_printer_cloud_provider());
            if (result < 0) {
                // get upgrade list failed
                return;
            }
            try {
                json j = json::parse(http_body);
                if (j.contains("devices") && !j["devices"].is_null()) {
                    firmware_list.clear();
                    for (json::iterator it = j["devices"].begin(); it != j["devices"].end(); it++) {
                        if ((*it)["dev_id"].get<std::string>() == this->get_dev_id()) {
                            try {
                                json firmware = (*it)["firmware"];
                                for (json::iterator firmware_it = firmware.begin(); firmware_it != firmware.end(); firmware_it++) {
                                    FirmwareInfo item;
                                    item.version = (*firmware_it)["version"].get<std::string>();
                                    item.url = (*firmware_it)["url"].get<std::string>();
                                    if ((*firmware_it).contains("description"))
                                        item.description = (*firmware_it)["description"].get<std::string>();
                                    item.module_type = "ota";
                                    int name_start = item.url.find_last_of('/') + 1;
                                    if (name_start > 0) {
                                        item.name = item.url.substr(name_start, item.url.length() - name_start);
                                        firmware_list.push_back(item);
                                    }
                                    else {
                                        BOOST_LOG_TRIVIAL(trace) << "skip";
                                    }
                                }
                            }
                            catch (...) {}
                            try {
                                if ((*it).contains("ams")) {
                                    json ams_list = (*it)["ams"];
                                    if (ams_list.size() > 0) {
                                        auto ams_front = ams_list.front();
                                        json firmware_ams = (ams_front)["firmware"];
                                        for (json::iterator ams_it = firmware_ams.begin(); ams_it != firmware_ams.end(); ams_it++) {
                                            FirmwareInfo item;
                                            item.version = (*ams_it)["version"].get<std::string>();
                                            item.url = (*ams_it)["url"].get<std::string>();
                                            if ((*ams_it).contains("description"))
                                                item.description = (*ams_it)["description"].get<std::string>();
                                            item.module_type = "ams";
                                            int name_start = item.url.find_last_of('/') + 1;
                                            if (name_start > 0) {
                                                item.name = item.url.substr(name_start, item.url.length() - name_start);
                                                firmware_list.push_back(item);
                                            }
                                            else {
                                                BOOST_LOG_TRIVIAL(trace) << "skip";
                                            }
                                        }
                                    }
                                }
                            }
                            catch (...) {
                                ;
                            }
                        }
                    }
                }
            }
            catch (...) {
                return;
            }
            m_firmware_thread_started = false;
            m_firmware_valid = true;
        }
    );
    return;
}

bool MachineObject::is_firmware_info_valid()
{
    return m_firmware_valid;
}


DevAmsTray MachineObject::parse_vt_tray(json vtray)
{
    auto vt_tray = DevAmsTray(std::to_string(VIRTUAL_TRAY_MAIN_ID));

    if (vtray.contains("id"))
        vt_tray.id = vtray["id"].get<std::string>();
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - extrusion_cali_set_hold_start);
    if (diff.count() > HOLD_TIMEOUT || diff.count() < 0
        || extrusion_cali_set_tray_id != VIRTUAL_TRAY_MAIN_ID) {
        if (vtray.contains("k"))
            vt_tray.k = vtray["k"].get<float>();
        if (vtray.contains("n"))
            vt_tray.n = vtray["n"].get<float>();
    }
    ams_support_virtual_tray = true;

    if (vt_tray.hold_count > 0) {
        vt_tray.hold_count--;
    }
    else {
        if (vtray.contains("tag_uid"))
            vt_tray.tag_uid = vtray["tag_uid"].get<std::string>();
        else
            vt_tray.tag_uid = "0";
        if (vtray.contains("tray_info_idx") && vtray.contains("tray_type")) {
            vt_tray.setting_id = vtray["tray_info_idx"].get<std::string>();
            //std::string type = vtray["tray_type"].get<std::string>();
            std::string type = setting_id_to_type(vt_tray.setting_id, vtray["tray_type"].get<std::string>());
            // vt_tray.setting_id is our OF id (translated on the way in); the two support ids below are the printer's own.
            auto* agent = wxTheApp != nullptr ? GUI::wxGetApp().getAgent() : nullptr;
            const std::string printer_filament_id = agent ? agent->from_orca_filament_id(vt_tray.setting_id) : vt_tray.setting_id;
            if (printer_filament_id == "GFS00") {
                vt_tray.m_fila_type = "PLA-S";
            }
            else if (printer_filament_id == "GFS01") {
                vt_tray.m_fila_type = "PA-S";
            }
            else {
                vt_tray.m_fila_type = type;
            }
        }
        else {
            vt_tray.setting_id = "";
            vt_tray.m_fila_type = "";
        }
        if (vtray.contains("tray_sub_brands"))
            vt_tray.sub_brands = vtray["tray_sub_brands"].get<std::string>();
        else
            vt_tray.sub_brands = "";
        if (vtray.contains("tray_weight"))
            vt_tray.weight = vtray["tray_weight"].get<std::string>();
        else
            vt_tray.weight = "";
        if (vtray.contains("tray_diameter"))
            vt_tray.diameter = vtray["tray_diameter"].get<std::string>();
        else
            vt_tray.diameter = "";
        if (vtray.contains("tray_temp"))
            vt_tray.temp = vtray["tray_temp"].get<std::string>();
        else
            vt_tray.temp = "";
        if (vtray.contains("tray_time"))
            vt_tray.time = vtray["tray_time"].get<std::string>();
        else
            vt_tray.time = "";
        if (vtray.contains("bed_temp_type"))
            vt_tray.bed_temp_type = vtray["bed_temp_type"].get<std::string>();
        else
            vt_tray.bed_temp_type = "";
        if (vtray.contains("bed_temp"))
            vt_tray.bed_temp = vtray["bed_temp"].get<std::string>();
        else
            vt_tray.bed_temp = "";
        if (vtray.contains("tray_color")) {
            auto color = vtray["tray_color"].get<std::string>();
            vt_tray.UpdateColorFromStr(color);
        }
        else {
            vt_tray.color = "";
        }
        if (vtray.contains("ctype")) {
            vt_tray.ctype = vtray["ctype"].get<int>();
        }
        else {
            vt_tray.ctype = 1;
        }
        if (vtray.contains("nozzle_temp_max"))
            vt_tray.nozzle_temp_max = vtray["nozzle_temp_max"].get<std::string>();
        else
            vt_tray.nozzle_temp_max = "";
        if (vtray.contains("nozzle_temp_min"))
            vt_tray.nozzle_temp_min = vtray["nozzle_temp_min"].get<std::string>();
        else
            vt_tray.nozzle_temp_min = "";
        if (vtray.contains("xcam_info"))
            vt_tray.xcam_info = vtray["xcam_info"].get<std::string>();
        else
            vt_tray.xcam_info = "";
        if (vtray.contains("tray_uuid"))
            vt_tray.uuid = vtray["tray_uuid"].get<std::string>();
        else
            vt_tray.uuid = "0";

        if (vtray.contains("cali_idx"))
            vt_tray.cali_idx = vtray["cali_idx"].get<int>();
        else
            vt_tray.cali_idx = -1;
        vt_tray.cols.clear();
        if (vtray.contains("cols")) {
            if (vtray["cols"].is_array()) {
                for (auto it = vtray["cols"].begin(); it != vtray["cols"].end(); it++) {
                    vt_tray.cols.push_back(it.value().get<std::string>());
                }
            }
        } else {
            vt_tray.cols.push_back(vt_tray.color);
        }

        if (vtray.contains("remain")) {
            vt_tray.remain = vtray["remain"].get<int>();
        }
        else {
            vt_tray.remain = -1;
        }
        vt_tray.UpdateEmptyState(vtray.contains("tray_info_idx") && vtray.contains("tray_type"),
                                 (is_opcp() || printer_agent_id == BBL_PRINTER_AGENT_ID) &&
                                     !vtray.contains("tray_slot_placeholder"));
    }

    return vt_tray;
}

void MachineObject::ensure_external_virtual_tray_slots()
{
    // Without the printer's own agent or a preset bundle the layout is unknown, and Bambu owns its
    // own fixed pair (255, 254) reported through vir_slot/vt_tray; in both cases leave vt_slot untouched.
    if ((!knows_own_agent() && dev_selected_preset() == nullptr) ||
        is_bbl_agent_printer()) {
        return;
    }

    const int extruder_count = m_extder_system != nullptr ? m_extder_system->GetTotalExtderCount() : 0;
    if (extruder_count <= 0) {
        return;
    }

    // One slot per live extruder, addressed by VIRTUAL_TRAY_MAIN_ID - extruder_id. Grow with
    // placeholders and only fill slots that do not exist yet, so a slot already populated from a
    // reported tray keeps its metadata and the slot -> extruder mapping never shifts.
    for (int extruder_id = 0; extruder_id < extruder_count; ++extruder_id) {
        const int tray_id = VIRTUAL_TRAY_MAIN_ID - extruder_id;
        grow_virtual_tray_slots(vt_slot, static_cast<std::vector<DevAmsTray>::size_type>(tray_id));
        auto& tray = vt_slot[extruder_id];
        // The constructor seeds id 255 without a placeholder flag. Mark any empty generic slot as
        // synthetic, but leave a slot carrying reported filament data eligible for sync/mapping.
        tray.is_slot_placeholder = !tray.is_exists && tray.setting_id.empty() && tray.m_fila_type.empty();
    }

    // A printer with an external-slot layout supports virtual trays even when the payload carried
    // no vir_slot/vt_tray data, which would otherwise clear this flag and hide the synthetic slots.
    ams_support_virtual_tray = true;
}

bool MachineObject::contains_tray(const std::string &ams_id, const std::string &tray_id) const
{
    if (!is_vt_slot_id(ams_id))
        return m_fila_system->GetAmsTray(ams_id, tray_id) != nullptr;

    for (const auto& tray : vt_slot) {
        if (tray.id == ams_id) return true;
    }

    // A generic printer may name a main/deputy slot that has no reported virtual tray entry.
    return !is_bbl_agent_printer() && m_fila_system->GetAmsTray(ams_id, tray_id) != nullptr;
}

DevAmsTray MachineObject::get_tray(const std::string &ams_id, const std::string &tray_id) const
{
    if (ams_id.empty() && tray_id.empty())
    {
        return DevAmsTray(tray_id);
    }

    if (!is_vt_slot_id(ams_id)) {
        auto tray = m_fila_system->GetAmsTray(ams_id, tray_id);
        if (tray) return *tray;
    }
    else {
        for (const auto &tray : vt_slot) {
            if (tray.id == ams_id) return tray;
        }
        if (!is_bbl_agent_printer()) {
            auto tray = m_fila_system->GetAmsTray(ams_id, tray_id);
            if (tray) return *tray;
        }
    }

    assert(0);/*use contains_tray() check first*/
    return DevAmsTray(tray_id);
}

bool MachineObject::is_nozzle_flow_type_supported() const
{
    if (has_extra_flow_type || has_nozzle_flow_type_info)
        return true;

    // Preserve the previous Bambu validation path: its pre-print check must still reject an invalid
    // (NONE) nozzle report.
    if (!is_enable_np)
        return false;

    const std::string agent_id = effective_printer_agent_id();
    // Empty means no agent identity is known (legacy object or no manager); keep the previous Bambu
    // behavior for it.
    return agent_id.empty() || agent_id == BBL_PRINTER_AGENT_ID;
}

std::string MachineObject::effective_printer_agent_id() const
{
    return !printer_agent_id.empty() ? printer_agent_id : m_manager ? m_manager->get_current_printer_agent_id() : std::string();
}

bool MachineObject::is_opcp() const
{
    return effective_printer_agent_id() == ORCA_PRINTER_AGENT_ID;
}

bool MachineObject::supports_per_tool_commands() const
{
    const std::string agent_id = effective_printer_agent_id();
    if (agent_id == ORCA_PRINTER_AGENT_ID)
        return true;
    if (agent_id == BBL_PRINTER_AGENT_ID)
        return printer_supports_feature("per_tool_commands");
    return reports_tool_block();
}

bool MachineObject::supports_addressed_ams_commands() const
{
    const std::string agent_id = effective_printer_agent_id();
    if (agent_id == ORCA_PRINTER_AGENT_ID)
        return true;
    if (agent_id == BBL_PRINTER_AGENT_ID)
        return printer_supports_feature("addressed_ams_commands");
    return reports_tool_block();
}

bool MachineObject::print_error_is_fault() const
{
    constexpr uint32_t opcp_cancel_code = 0x0300400C;
    return has_print_error() && !(print_error == opcp_cancel_code && is_opcp());
}

bool MachineObject::print_error_needs_dialog() const
{
    return print_error_is_fault() && !(is_opcp() && m_print_error_raw.empty() && is_opcp_notice(print_error));
}

bool MachineObject::shows_chamber_temp() const
{
    const DevConfig* config = GetConfig();
    return get_printer_series() == PrinterSeries::SERIES_X1 || (is_opcp() && chamber_temp_reported) ||
           (config && config->SupportChamberTempDisplayExplicit());
}

bool MachineObject::take_cali_version_change()
{
    if (last_cali_version == cali_version)
        return false;
    last_cali_version = cali_version;
    return !is_opcp() || cali_version >= 0;
}

bool MachineObject::job_blocks_tool_switch()
{
    return is_opcp() ? is_in_printing() : is_in_printing() && !is_in_printing_pause();
}

bool MachineObject::offers_tool_switch() const
{
    return !is_opcp() || printer_supports_command("print.select_extruder");
}

bool MachineObject::allows_slot_edit_while_printing() const
{
    return is_opcp() ? printer_supports_command("print.ams_filament_setting")
                     : is_support_filament_setting_inprinting ||
                           printer_supports_feature("support_filament_setting_inprinting");
}

std::vector<DevFirmwareVersionInfo> MachineObject::visible_extra_modules() const
{
    std::vector<DevFirmwareVersionInfo> modules;
    for (const auto& [name, info] : module_vers)
        if (info.visible && name != "ota" && !info.isAccessory())
            modules.push_back(info);
    return modules;

}

DevAmsTray* MachineObject::get_vt_slot(const std::string& vt_id)
{
    for (auto& tray : vt_slot) {
        if (tray.id == vt_id) { return &tray; }
    }
    return nullptr;
}

const DevAmsTray* MachineObject::get_vt_slot(const std::string& vt_id) const
{
    for (const auto& tray : vt_slot) {
        if (tray.id == vt_id) { return &tray; }
    }
    return nullptr;
}

bool MachineObject::is_vt_slot_id(const std::string& id) const
{
    if (id == VIRTUAL_AMS_MAIN_ID_STR || id == VIRTUAL_AMS_DEPUTY_ID_STR) { return true; }
    return !id.empty() && get_vt_slot(id) != nullptr;
}

// Manifest acceptance: a successful info.get_capabilities reply replaces the whole manifest.
void MachineObject::apply_manifest_info(const json& info)
{
    if (!info.is_object() || info.value("command", "") != "get_capabilities")
        return;
    // A failed manifest reply advertises nothing and changes nothing; only a canonical numeric
    // result 0 is a usable manifest.
    if (!OPCP::reply_succeeded(info))
        return;
    static const json none     = json::object();
    const auto capabilities_it = info.find("capabilities");
    parse_opcp_manifest(capabilities_it != info.end() && capabilities_it->is_object() ? *capabilities_it : none);
    parse_opcp_extensions(info);
    apply_capability_manifest(info);
    const json& merged = print_json.merged();
    if (const auto print_it = merged.find("print"); print_it != merged.end() && print_it->is_object())
        parse_opcp_capability_flags(*print_it);
}

void MachineObject::apply_capability_manifest(const json& info)
{
    if (!info.is_object() || info.value("command", "") != "get_capabilities")
        return;

    // An OPCP manifest is sent whole, so each one replaces every flag read here: one it leaves out or
    // sends as null is not supported (OPCP 04, Capability reporting).
    m_opcp_manifest_received = true;
    // A canonical manifest (including the translated BBL one) means the printer reports the
    // modern tool/unit grammar and per-unit slot records; the old packed report markers are gone.
    // Command support comes from the manifest's capability flags, not this grammar marker.
    is_enable_np = true;
    static const json none    = json::object();
    const auto        capabilities_it  = info.find("capabilities");
    const json& capabilities = capabilities_it != info.end() && capabilities_it->is_object() ? *capabilities_it : none;

    // A get_capabilities report carries the printer's own model identity, which is a fresh
    // advertisement like a status printer_type field. An absent, empty or malformed field makes
    // no claim; a nonempty report is resolved against the installed models and an unrecognized
    // one leaves the identity unknown, so a saved value is never trusted.
    if (const auto machine_model_it = capabilities.find("machine_model");
        machine_model_it != capabilities.end() && machine_model_it->is_object()) {
        if (const auto model_id_it = machine_model_it->find("model_id");
            model_id_it != machine_model_it->end() && model_id_it->is_string())
            apply_advertised_printer_model(model_id_it->get<std::string>(), "capabilities");
    }

    const auto  flags_it  = capabilities.find("flags");
    const json& flags = flags_it != capabilities.end() && flags_it->is_object() ? *flags_it : none;
    BOOST_LOG_TRIVIAL(info) << "apply_capability_manifest: capability flags=" << redact_diagnostic_text(flags);

    auto parse_bool = [&flags](const char* name, bool& target) {
        const auto it = flags.find(name);
        if (it != flags.end() && it->is_boolean())
            target = it->get<bool>();
        else
            target = false;
    };

    parse_bool("support_send_to_sd", is_support_send_to_sdcard);
    parse_bool("support_filament_backup", is_support_filament_backup);
    parse_bool("support_update_remain", is_support_update_remain);
    parse_bool("support_auto_recovery_step_loss", is_support_auto_recovery_step_loss);
    parse_bool("support_prompt_sound", is_support_prompt_sound);
    parse_bool("support_filament_tangle_detect", is_support_filament_tangle_detect);
    parse_bool("support_1080dpi", is_support_1080dpi);
    parse_bool("support_cloud_print_only", is_support_cloud_print_only);
    parse_bool("support_motor_noise_cali", is_support_motor_noise_cali);
    parse_bool("support_timelapse", is_support_timelapse);
    parse_bool("support_user_preset", is_support_user_preset);
    parse_bool("support_refresh_nozzle", is_support_refresh_nozzle);
    parse_bool("support_build_plate_marker_detect", is_support_build_plate_marker_detect);
    parse_bool("support_internal_timelapse", is_support_internal_timelapse);
    parse_bool("support_upgrade_kit", is_support_upgrade_kit);
    parse_bool("support_remote_dry", is_support_remote_dry);
    parse_bool("support_zone_drying", is_support_zone_drying);
    parse_bool("support_consistency_recovery", is_support_consistency_recovery);
    parse_bool("support_remote_liveview", is_support_remote_liveview);
    parse_bool("support_remote_file_transfer", is_support_remote_file_transfer);
    parse_bool("support_model_download", is_support_model_download);
    file_model_download = is_support_model_download;
    parse_bool("support_manual_multicolor", is_support_filament_manual_multi_color);
    parse_bool("support_internal_storage_print", is_support_print_with_emmc);
    parse_bool("support_pa_profile_mode", is_support_pa_mode);
    parse_bool("support_external_change_assist", is_support_ext_change_assist);
    parse_bool("support_ai_monitoring", is_support_spaghetti_detection);
    parse_bool("support_xcam_pileup_detector", is_support_purgechutepileup_detection);
    parse_bool("support_xcam_clump_detector", is_support_nozzleclumping_detection);
    parse_bool("support_xcam_airprint_detector", is_support_airprinting_detection);
    parse_bool("support_idle_heating_protection", is_support_idelheadingprotect_detection);
    // OPCP's own flags for the commands outside its levels, which only the manifest carries
    // (OPCP 04, Capability flags): the wizard's Auto-Calibration of each kind, the door option and
    // skipping objects. Pressure-advance calibration is a level, which also offers a print's own.
    opcp_pa_calibration       = opcp_level(flags, "support_pa_calibration").value_or(0);
    is_support_pa_calibration = opcp_pa_calibration >= 1;
    parse_bool("support_flow_ratio_calibration", is_support_flow_calibration);
    parse_bool("support_door_check", is_support_door_open_check);
    parse_bool("support_skip_objects", is_support_skip_objects);
    parse_bool("support_files_batch", is_support_files_batch);
    parse_bool("support_print_history_delete", is_support_print_history_delete);
    parse_bool("support_nozzle_blob_detect", is_support_nozzle_blob_detection);
    parse_bool("support_air_print_detect", is_support_air_print_detection);
    // A level, 1 purifying inside and 2 outside too.
    opcp_air_purification = opcp_level(flags, "support_air_purification").value_or(0);
    if (auto* purify = m_print_options->GetDetectionOption(PrintOptionEnum::Purify_Air_At_Print_End))
        purify->is_support_detect = opcp_air_purification >= 1;

    const auto read_flag_bool = [&flags](const char* name) {
        const auto it = flags.find(name);
        return it != flags.end() && it->is_boolean() && it->get<bool>();
    };
    auto set_detection_support = [this](PrintOptionEnum option, bool supported) {
        if (PrintOptionData* data = m_print_options->GetDetectionOption(option))
            data->is_support_detect = supported;
    };
    set_detection_support(PrintOptionEnum::Idle_Heating_Protect_Detection, read_flag_bool("support_idle_heating_protection"));
    set_detection_support(PrintOptionEnum::Buildplate_Align_Detection, read_flag_bool("support_xcam_plate_offset_switch"));
    set_detection_support(PrintOptionEnum::FOD_Check_Detection, read_flag_bool("support_xcam_fod_check"));
    set_detection_support(PrintOptionEnum::Displacement_Detection, read_flag_bool("support_xcam_model_movement_check"));
    if (auto* filters = m_fan)
        filters->SetSupportCoolingFilter(read_flag_bool("support_cooling_filter"));
    m_fan->SetSupportAirflow(read_flag_bool("support_airflow_control"));

    is_support_new_auto_cali_method = false;
    if (const auto calibration_it = capabilities.find("calibration");
        calibration_it != capabilities.end() && calibration_it->is_object()) {
        if (const auto method_it = calibration_it->find("pa_auto_method");
            method_it != calibration_it->end() && method_it->is_string())
            is_support_new_auto_cali_method = method_it->get_ref<const std::string&>() == "slot_aware";
    }

    is_support_bed_leveling = opcp_level(flags, "support_bed_leveling").value_or(0);

    auto copy_bool = [&flags](json& target, const char* name) {
        const auto it = flags.find(name);
        if (it != flags.end() && it->is_boolean())
            target[name] = *it;
        else
            target[name] = false;
    };

    // The capability manifest uses an object for this range, while the legacy
    // DeviceCore parser consumes a boolean plus a two-element range array.
    json device_config;
    copy_bool(device_config, "support_chamber");
    copy_bool(device_config, "support_first_layer_inspect");
    copy_bool(device_config, "support_ai_monitoring");
    copy_bool(device_config, "support_lidar_calibration");
    // Flags an OPCP printer reports in both places, which a gate may take from either (OPCP 05, Summary).
    // A level, which the device config reads as whether the calibration is offered at all.
    opcp_nozzle_offset_calibration                     = opcp_level(flags, "support_nozzle_offset_calibration").value_or(0);
    device_config["support_nozzle_offset_calibration"] = opcp_nozzle_offset_calibration >= 1;
    copy_bool(device_config, "support_high_tempbed_calibration");
    copy_bool(device_config, "support_clump_position_calibration");
    copy_bool(device_config, "support_save_remote_print_file_to_storage");
    const auto chamber_edit_it = flags.find("support_chamber_temp_edit");
    if (chamber_edit_it != flags.end() && chamber_edit_it->is_boolean()) {
        device_config["support_chamber_temp_edit"] = *chamber_edit_it;
    } else if (chamber_edit_it != flags.end() && chamber_edit_it->is_object()) {
        const auto min_it = chamber_edit_it->find("min");
        const auto max_it = chamber_edit_it->find("max");
        if (min_it != chamber_edit_it->end() && max_it != chamber_edit_it->end() && min_it->is_number() && max_it->is_number()) {
            device_config["support_chamber_temp_edit"]       = true;
            device_config["support_chamber_temp_edit_range"] = {*min_it, *max_it};
        }
    }
    if (!device_config.contains("support_chamber_temp_edit"))
        device_config["support_chamber_temp_edit"] = false;

    m_config->ParseConfig(device_config);
    m_fan->SetSupportFans(read_flag_bool("support_aux_fan"), read_flag_bool("support_chamber_fan"));
}

// An OPCP printer's hardware, from its manifest's topology (OPCP 06, Topology): the units and each
// tool's part-cooling fan. A manifest without one describes neither. The units status lists now are
// bound again at once, so a unit the printer moved shows on its new tool before the next report.
void MachineObject::parse_opcp_topology(const json& topology)
{
    DevFilaSystemParser::ParseTopology(topology, m_fila_system.get());
    m_nozzle_system->ParseOpcpRackTopology(topology);

    // Each tool's part_fan, placed by the tool's id: tools[] comes in no particular order. The tools
    // are T0 to Tn-1, and only the first 15 are ever reported as tools, so an id past either is not one.
    std::vector<std::optional<bool>> tool_part_fans;
    if (const auto tools_it = topology.find("tools"); tools_it != topology.end() && tools_it->is_array()) {
        const int tool_limit = std::min(static_cast<int>(tools_it->size()), 15);
        for (const json& tool : *tools_it) {
            if (!tool.is_object())
                continue;
            const int  index       = OPCP::tool_index(tool.value("id", json()));
            const auto part_fan_it = tool.find("part_fan");
            if (index < 0 || index >= tool_limit || part_fan_it == tool.end() || !part_fan_it->is_boolean())
                continue;
            if (tool_part_fans.size() <= static_cast<size_t>(index))
                tool_part_fans.resize(static_cast<size_t>(index) + 1);
            tool_part_fans[static_cast<size_t>(index)] = part_fan_it->get<bool>();
        }
    }
    m_fan->SetToolPartFans(std::move(tool_part_fans));

    const json& merged = print_json.merged();
    if (const auto print_it = merged.find("print"); print_it != merged.end() && print_it->is_object() && print_it->contains("ams"))
        DevFilaSystemParser::ParseOpcp(*print_it, this, m_fila_system.get(), false, false);
}

// The parts of an OPCP manifest the device model keeps (OPCP 04, Capability reporting): the
// printer-wide fans and the topology. Every usable manifest replaces them, a reply or one the printer
// pushed because something in it changed (OPCP 04, Manifest lifetime).
void MachineObject::parse_opcp_manifest(const json& capabilities)
{
    // The auxiliary and the chamber fan, print.set_fan's fan_index 2 and 3, each when the manifest's
    // support_aux_fan or support_chamber_fan is true. An absent or null flag offers none, and the
    // flags' values in status are not read for this.
    bool aux = false, chamber = false;
    if (const auto flags_it = capabilities.find("flags"); flags_it != capabilities.end() && flags_it->is_object()) {
        aux     = flags_it->value("support_aux_fan", json()).is_boolean() && (*flags_it)["support_aux_fan"].get<bool>();
        chamber = flags_it->value("support_chamber_fan", json()).is_boolean() && (*flags_it)["support_chamber_fan"].get<bool>();
    }
    m_fan->SetManifestFans(aux, chamber);

    static const json none;
    const auto        topology_it = capabilities.find("topology");
    parse_opcp_topology(topology_it != capabilities.end() ? *topology_it : none);
}

void MachineObject::parse_opcp_extensions(const json& info)
{
    std::map<std::string, json> capabilities;
    const auto                    extensions_it = info.find("extensions");
    if (extensions_it != info.end() && extensions_it->is_object()) {
        for (const auto& [name, entry] : extensions_it->items()) {
            if (!entry.is_object() || !OPCP::extension_identifier_valid(name))
                continue;
            capabilities[name] = entry;
        }
    }
    m_opcp_extension_capabilities = std::move(capabilities);

    // A manifest lists every extension the printer has: drop the state, replies and pending
    // requests of any it no longer lists (OPCP 12, The extensions object).
    prune_opcp_extensions();
}

void MachineObject::parse_opcp_extension_status(const json& print, bool full_snapshot)
{
    const auto extensions_it  = print.find("extensions");
    const bool has_extensions = extensions_it != print.end() && extensions_it->is_object();
    if (!has_extensions && !full_snapshot)
        return;

    json report = json::object();
    report["extensions"] = json::object();
    if (has_extensions) {
        for (const auto& [name, entry] : extensions_it->items()) {
            if (!entry.is_object() || !OPCP::extension_identifier_valid(name))
                continue;
            // Before the manifest arrives the state is kept, so a status that came first is not lost.
            if (m_opcp_manifest_received && m_opcp_extension_capabilities.count(name) == 0)
                continue;
            report["extensions"][name] = entry;
        }
    }
    if (full_snapshot) {
        m_opcp_extension_state.diff2all_base_reset(report);
    } else {
        json merged;
        if (m_opcp_extension_state.diff2all(report, merged) != 0)
            return;
    }
}

void MachineObject::parse_opcp_extension_reply(const json& system)
{
    const int  sequence_id = opcp_reply_sequence_id(system);
    const auto pending_it  = m_opcp_extension_requests.find(sequence_id);
    if (pending_it == m_opcp_extension_requests.end())
        return;
    const OpcpExtensionRequest request = pending_it->second;
    m_opcp_extension_requests.erase(pending_it);

    OpcpExtensionReply reply;
    reply.ok     = OPCP::reply_succeeded(system);
    reply.result = OPCP::reply_failure(system);
    if (reply.ok)
        reply.result = 0;
    else if (reply.result == 0)
        reply.result = -1;
    reply.reason = opcp_string(system, "reason");
    // The pending request is authoritative for the extension and action: a malformed echo must
    // not move the reply to another extension.
    reply.name   = request.name;
    reply.action = request.action;
    if (const auto extension_it = system.find("extension"); extension_it != system.end() && extension_it->is_object())
        reply.extension = *extension_it;
    m_opcp_extension_replies[reply.name] = std::move(reply);
}

void MachineObject::handle_opcp_extension_reply(const json& /*system*/)
{
}

void MachineObject::prune_opcp_extensions()
{
    json        kept   = json::object();
    const json& merged = m_opcp_extension_state.merged();
    if (const auto state_it = merged.find("extensions"); state_it != merged.end() && state_it->is_object()) {
        for (const auto& [name, entry] : m_opcp_extension_capabilities) {
            const auto it = state_it->find(name);
            if (it != state_it->end())
                kept[name] = *it;
        }
    }
    json state = json::object();
    state["extensions"] = std::move(kept);
    m_opcp_extension_state.diff2all_base_reset(state);

    for (auto it = m_opcp_extension_replies.begin(); it != m_opcp_extension_replies.end();) {
        if (m_opcp_extension_capabilities.count(it->first) == 0)
            it = m_opcp_extension_replies.erase(it);
        else
            ++it;
    }
    for (auto it = m_opcp_extension_requests.begin(); it != m_opcp_extension_requests.end();) {
        if (m_opcp_extension_capabilities.count(it->second.name) == 0)
            it = m_opcp_extension_requests.erase(it);
        else
            ++it;
    }
}

void MachineObject::reset_opcp_extensions()
{
    m_opcp_extension_capabilities.clear();
    json empty = json::object();
    m_opcp_extension_state.diff2all_base_reset(empty);
    m_opcp_extension_requests.clear();
    m_opcp_extension_replies.clear();
}

static bool is_hex_digit(char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

int MachineObject::get_flag_bits(std::string str, int start, int count) const
{
    try {
        unsigned long long decimal_value = std::stoull(str, nullptr, 16);
        unsigned long long mask = (1ULL << count) - 1;
        int flag = (decimal_value >> start) & mask;
        return flag;
    }
    catch (...) {
        return 0;
    }
}

uint32_t MachineObject::get_flag_bits_no_border(std::string str, int start_idx, int count) const
{
    if (start_idx < 0 || count <= 0) return 0;

    try {
        // --- 1) trim ---
        auto ltrim = [](std::string& s) {
            s.erase(s.begin(), std::find_if(s.begin(), s.end(),
                [](unsigned char ch) { return !std::isspace(ch); }));
            };
        auto rtrim = [](std::string& s) {
            s.erase(std::find_if(s.rbegin(), s.rend(),
                [](unsigned char ch) { return !std::isspace(ch); }).base(), s.end());
            };
        ltrim(str); rtrim(str);

        // --- 2) remove 0x/0X prefix ---
        if (str.size() >= 2 && str[0] == '0' && (str[1] == 'x' || str[1] == 'X')) {
            str.erase(0, 2);
        }

        // --- 3) keep only hex digits ---
        std::string hex;
        hex.reserve(str.size());
        for (char c : str) {
            if (std::isxdigit(static_cast<unsigned char>(c))) hex.push_back(c);
        }
        if (hex.empty()) return 0;

        // --- 4) use size_t for all index/bit math ---
        const size_t total_bits = hex.size() * 4ULL;

        const size_t ustart = static_cast<size_t>(start_idx);
        if (ustart >= total_bits) return 0;

        const int int_bits = std::numeric_limits<uint32_t>::digits; // typically 32
        const size_t need_bits = static_cast<size_t>(std::min(count, int_bits));

        // [first_bit, last_bit]
        const size_t first_bit = ustart;
        const size_t last_bit = std::min(ustart + need_bits, total_bits) - 1ULL;
        if (last_bit < first_bit) return 0;


        const size_t right_index = hex.size() - 1ULL;

        const size_t first_nibble = first_bit / 4ULL;
        const size_t last_nibble = last_bit / 4ULL;

        const size_t start_idx = right_index - last_nibble;
        const size_t end_idx = right_index - first_nibble;
        if (end_idx < start_idx) return 0;

        const size_t sub_len = end_idx - start_idx + 1ULL;
        if (end_idx >= hex.size()) return 0;

        const std::string sub_hex = hex.substr(start_idx, sub_len);

        unsigned long long chunk = std::stoull(sub_hex, nullptr, 16);

        const unsigned nibble_offset = static_cast<unsigned>(first_bit % 4ULL);
        const unsigned long long shifted =
            (nibble_offset == 0U) ? chunk : (chunk >> nibble_offset);

        uint32_t mask;
        if (need_bits >= static_cast<size_t>(std::numeric_limits<uint32_t>::digits)) {
            mask = std::numeric_limits<uint32_t>::max();
        }
        else {
            mask = static_cast<uint32_t>((1ULL << need_bits) - 1ULL);
        }

        const uint32_t val = static_cast<uint32_t>(shifted & mask);
        return val;
    }
    catch (const std::invalid_argument&) {
        return 0;
    }
    catch (const std::out_of_range&) {
        return 0;
    }
    catch (...) {
        return 0;
    }
}

int MachineObject::get_flag_bits(int num, int start, int count, int base) const
{
    try {
        unsigned long long mask = (1ULL << count) - 1;
        unsigned long long value;
        if (base == 10) {
            value = static_cast<unsigned long long>(num);
        } else if (base == 16) {
            value = static_cast<unsigned long long>(std::stoul(std::to_string(num), nullptr, 16));
        } else {
            throw std::invalid_argument("Unsupported base");
        }

        int flag = (value >> start) & mask;
        return flag;
    } catch (...) {
        return 0;
    }
}

void MachineObject::update_filament_list()
{
    PresetBundle *preset_bundle = Slic3r::GUI::wxGetApp().preset_bundle;

    // custom filament
    typedef std::map<std::string, std::pair<std::vector<int>, std::vector<int>>> map_pair;
    std::map<std::string, map_pair>                    map_list;
    for (auto &pair : m_nozzle_filament_data) {
        map_list[pair.second.printer_preset_name] = map_pair{};
    }
    for (auto &preset : preset_bundle->filaments()) {
        if (preset.is_user() && preset.inherits() == "") {
            ConfigOption *       printer_opt  = const_cast<Preset &>(preset).config.option("compatible_printers");
            ConfigOptionStrings *printer_strs = dynamic_cast<ConfigOptionStrings *>(printer_opt);
            for (const std::string &printer_str : printer_strs->values) {
                if (map_list.find(printer_str) != map_list.end()) {
                    auto &        filament_list = map_list[printer_str];
                    // Every variant's range, so a change to any of them rechecks the trays
                    std::vector<int> min_temps{-1}, max_temps{-1};
                    if (auto *opt_min = preset.config.option<ConfigOptionInts>("nozzle_temperature_range_low"))
                        min_temps = opt_min->values;
                    if (auto *opt_max = preset.config.option<ConfigOptionInts>("nozzle_temperature_range_high"))
                        max_temps = opt_max->values;
                    filament_list[preset.filament_id] = std::make_pair(min_temps, max_temps);
                    break;
                }
            }
        }
    }

    for (auto& pair : m_nozzle_filament_data) {
        auto & m_printer_preset_name = pair.second.printer_preset_name;
        auto & m_filament_list       = pair.second.filament_list;
        auto & m_checked_filament    = pair.second.checked_filament;
        auto & filament_list         = map_list[m_printer_preset_name];

        for (auto it = filament_list.begin(); it != filament_list.end(); it++) {
            if (m_filament_list.find(it->first) != m_filament_list.end()) {
                // User roots may legitimately carry adopted system-shaped ids (GF*/OF*/P-hex
                // system), so a non-'P' id here is expected, not an invariant violation.
                if (it->first.size() != 8 || it->first[0] != 'P')
                    BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << ": user-root filament_id is not user-shaped: " << it->first;

                if (it->second.first != m_filament_list[it->first].first) {
                    BOOST_LOG_TRIVIAL(info) << "old min temp is not equal to new min temp and filament id: " << it->first;
                    continue;
                }

                if (it->second.second != m_filament_list[it->first].second) {
                    BOOST_LOG_TRIVIAL(info) << "old max temp is not equal to new max temp and filament id: " << it->first;
                    continue;
                }

                m_filament_list.erase(it->first);
            }
        }

        for (auto it = m_filament_list.begin(); it != m_filament_list.end(); it++) { m_checked_filament.insert(it->first); }

        m_filament_list = filament_list;
    }
}

void MachineObject::update_printer_preset_name()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << __LINE__ << "start update preset_name";
    PresetBundle *     preset_bundle = Slic3r::GUI::wxGetApp().preset_bundle;
    if (!preset_bundle) return;
    auto               printer_model = DevPrinterConfigUtil::get_printer_display_name(this->printer_type);
    std::set<std::string> diameter_set;
    for (auto &nozzle : m_extder_system->m_extders) {
        float diameter = nozzle.GetNozzleDiameter();
        std::ostringstream stream;
        stream << std::fixed << std::setprecision(1) << diameter;
        std::string nozzle_diameter_str = stream.str();
        diameter_set.insert(nozzle_diameter_str);
        if (m_nozzle_filament_data.find(nozzle_diameter_str) != m_nozzle_filament_data.end()) continue;
        auto data = FilamentData();
        auto printer_set = preset_bundle->get_printer_names_by_printer_type_and_nozzle(printer_model, nozzle_diameter_str);
        if (printer_set.size() > 0) {
            data.printer_preset_name = *printer_set.begin();
            m_nozzle_filament_data[nozzle_diameter_str] = data;
        }
        else
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << __LINE__ << " update printer preset name failed: "<< "printer_type: " << printer_type << "nozzle_diameter_str" << nozzle_diameter_str;
    }

    for (auto iter = m_nozzle_filament_data.begin(); iter != m_nozzle_filament_data.end();)
    {
        if (diameter_set.find(iter->first) == diameter_set.end())
        {
            iter = m_nozzle_filament_data.erase(iter);
        }
        else
        {
            ++iter;
        }
    }
}

void MachineObject::check_ams_filament_valid()
{
    PresetBundle * preset_bundle = Slic3r::GUI::wxGetApp().preset_bundle;
    // A tray id carried by ANY system filament preset is not a dangling user-preset id
    // (ten shipped P-hex system ids pass the 'P' shape gates below), so the destructive
    // tray-wipe / temp-rewrite handling must never fire for it.
    auto is_system_filament_id = [preset_bundle](const std::string &id) {
        if (!preset_bundle)
            return false;
        for (auto it = preset_bundle->filaments.begin(); it != preset_bundle->filaments.end(); it++)
            if (it->is_system && it->filament_id == id)
                return true;
        return false;
    };
    auto printer_model = DevPrinterConfigUtil::get_printer_display_name(this->printer_type);
    std::map<std::string, std::set<std::string>> need_checked_filament_id;
    for (auto &ams_pair : m_fila_system->GetAmsList()) {
        auto ams_id = ams_pair.first;
        auto &ams = ams_pair.second;
        std::ostringstream stream;
        if (ams->GetExtruderId() < 0 || ams->GetExtruderId() >= m_extder_system->GetTotalExtderCount()) {
            return;
        }
        stream << std::fixed << std::setprecision(1) << m_extder_system->GetNozzleDiameter(ams->GetExtruderId());
        std::string nozzle_diameter_str = stream.str();
        assert(nozzle_diameter_str.size() == 3);
        if (m_nozzle_filament_data.find(nozzle_diameter_str) == m_nozzle_filament_data.end()) {
            //assert(false);
            continue;
        }
        auto &data = m_nozzle_filament_data[nozzle_diameter_str];
        auto &filament_list = data.filament_list;
        auto &checked_filament = data.checked_filament;
        for (const auto &[slot_id, curr_tray] : ams->GetTrays()) {

            if (curr_tray->setting_id.size() == 8 && curr_tray->setting_id[0] == 'P' && is_system_filament_id(curr_tray->setting_id))
                continue;
            if (curr_tray->setting_id.size() == 8 && curr_tray->setting_id[0] == 'P' && filament_list.find(curr_tray->setting_id) == filament_list.end()) {
                if (checked_filament.find(curr_tray->setting_id) != checked_filament.end()) {
                    need_checked_filament_id[nozzle_diameter_str].insert(curr_tray->setting_id);
                    wxColour color = *wxWHITE;
                    char     col_buf[10];
                    sprintf(col_buf, "%02X%02X%02XFF", (int) color.Red(), (int) color.Green(), (int) color.Blue());
                    try {
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << __LINE__ << " ams settings_id is not exist in filament_list and reset, ams_id: " << ams_id << " tray_id"
                                                << slot_id << "filament_id: " << curr_tray->setting_id;

                        command_ams_filament_settings(std::stoi(ams_id), std::stoi(slot_id), "", "", std::string(col_buf), "", 0, 0);
                        continue;
                    } catch (...) {
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << __LINE__ << " stoi error and ams_id: " << ams_id << " tray_id" << slot_id;
                    }
                }
            }
            if (curr_tray->setting_id.size() == 8 && curr_tray->setting_id[0] == 'P' && curr_tray->nozzle_temp_min != "" && curr_tray->nozzle_temp_max != "") {
                if (checked_filament.find(curr_tray->setting_id) != checked_filament.end()) {
                    need_checked_filament_id[nozzle_diameter_str].insert(curr_tray->setting_id);
                    try {
                        std::string preset_setting_id;
                        const int   extruder_id = ams->GetExtruderId();
                        const int   preset_extruder_index = get_preset_extruder_index(extruder_id);
                        if (preset_extruder_index < 0) {
                            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << " " << __LINE__
                                                       << " unmapped device extruder for AMS temp check, ams_id: " << ams_id
                                                       << " tray_id" << slot_id << " extruder_id: " << extruder_id;
                            continue;
                        }
                        bool        is_equation = preset_bundle->check_filament_temp_equation_by_printer_type_and_nozzle_for_mas_tray(printer_model, nozzle_diameter_str,
                                                                                                                               curr_tray->setting_id, curr_tray->tag_uid,
                                                                                                                               curr_tray->nozzle_temp_min,
                                                                                                                               curr_tray->nozzle_temp_max, preset_setting_id,
                                                                                                                               preset_extruder_index,
                                                                                                                               DevNozzle::ToNozzleVolumeType(m_extder_system->GetNozzleFlowType(extruder_id)));
                        if (!is_equation) {
                            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << __LINE__ << " ams filament is not match min max temp and reset, ams_id: " << ams_id << " tray_id"
                                                    << slot_id << "filament_id: " << curr_tray->setting_id;


                            command_ams_filament_settings(std::stoi(ams_id), std::stoi(slot_id), curr_tray->setting_id, preset_setting_id, curr_tray->color, curr_tray->m_fila_type,
                                                          std::stoi(curr_tray->nozzle_temp_min), std::stoi(curr_tray->nozzle_temp_max));
                        }
                        continue;
                    } catch (...) {
                        BOOST_LOG_TRIVIAL(info) << "check fail and curr_tray ams_id" << ams_id << " curr_tray tray_id" << slot_id;
                    }
                }
            }
        }
    }

    for (auto vt_tray : vt_slot) {
        int vt_id = std::stoi(vt_tray.id);
        int index = 255 - vt_id;
        if (index >= m_extder_system->GetTotalExtderCount()) {
            BOOST_LOG_TRIVIAL(error) << " vt_tray id map for nozzle id is not exist, index is: " << index << " nozzle count" << m_extder_system->GetTotalExtderCount();
            continue;
        }
        auto diameter = m_extder_system->GetNozzleDiameter(index);
        std::ostringstream stream;
        stream << std::fixed << std::setprecision(1) << diameter;
        std::string nozzle_diameter_str = stream.str();
        if (m_nozzle_filament_data.find(nozzle_diameter_str) == m_nozzle_filament_data.end()) {
            continue;
        }
        auto &data = m_nozzle_filament_data[nozzle_diameter_str];
        auto &checked_filament = data.checked_filament;
        auto &filament_list    = data.filament_list;
        if (vt_tray.setting_id.size() == 8 && vt_tray.setting_id[0] == 'P' && is_system_filament_id(vt_tray.setting_id))
            continue;
        if (vt_tray.setting_id.size() == 8 && vt_tray.setting_id[0] == 'P' && filament_list.find(vt_tray.setting_id) == filament_list.end()) {
            if (checked_filament.find(vt_tray.setting_id) != checked_filament.end()) {
                need_checked_filament_id[nozzle_diameter_str].insert(vt_tray.setting_id);
                wxColour color = *wxWHITE;
                char     col_buf[10];
                sprintf(col_buf, "%02X%02X%02XFF", (int) color.Red(), (int) color.Green(), (int) color.Blue());
                try {
                    BOOST_LOG_TRIVIAL(info) << "vt_tray.setting_id is not exist in filament_list and reset vt_tray and the filament_id is: " << vt_tray.setting_id;
                    command_ams_filament_settings(vt_id, 0, "", "", std::string(col_buf), "", 0, 0);
                    continue;
                } catch (...) {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << __LINE__ << " stoi error and tray_id" << vt_tray.id;
                }
            }
        }
        if (vt_tray.setting_id.size() == 8 && vt_tray.setting_id[0] == 'P' && vt_tray.nozzle_temp_min != "" && vt_tray.nozzle_temp_max != "") {
            if (checked_filament.find(vt_tray.setting_id) != checked_filament.end()) {
                need_checked_filament_id[nozzle_diameter_str].insert(vt_tray.setting_id);
                try {
                    std::string        preset_setting_id;
                    PresetBundle *     preset_bundle = Slic3r::GUI::wxGetApp().preset_bundle;
                    std::ostringstream stream;
                    stream << std::fixed << std::setprecision(1) << m_extder_system->GetNozzleDiameter(MAIN_EXTRUDER_ID);
                    std::string nozzle_diameter_str = stream.str();
                    const int preset_extruder_index = get_preset_extruder_index(index);
                    if (preset_extruder_index < 0) {
                        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << " " << __LINE__
                                                   << " unmapped device extruder for vt tray temp check, vt_tray.id: " << vt_tray.id
                                                   << " extruder_id: " << index;
                        continue;
                    }
                    bool        is_equation = preset_bundle->check_filament_temp_equation_by_printer_type_and_nozzle_for_mas_tray(DevPrinterConfigUtil::get_printer_display_name(
                                                                                                                               this->printer_type),
                                                                                                                           nozzle_diameter_str, vt_tray.setting_id,
                                                                                                                           vt_tray.tag_uid, vt_tray.nozzle_temp_min,
                                                                                                                           vt_tray.nozzle_temp_max, preset_setting_id,
                                                                                                                           preset_extruder_index,
                                                                                                                           DevNozzle::ToNozzleVolumeType(m_extder_system->GetNozzleFlowType(index)));
                    if (!is_equation) {
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << __LINE__
                                                << " vt_tray filament is not match min max temp and reset, filament_id: " << vt_tray.setting_id;
                        command_ams_filament_settings(vt_id, 0, vt_tray.setting_id, preset_setting_id, vt_tray.color, vt_tray.m_fila_type, std::stoi(vt_tray.nozzle_temp_min),
                                                          std::stoi(vt_tray.nozzle_temp_max));

                    }
                } catch (...) {
                    BOOST_LOG_TRIVIAL(info) << "check fail and vt_tray.id" << vt_tray.id;
                }
            }
        }
    }

    for (auto &diameter_pair : m_nozzle_filament_data) {
        auto &diameter = diameter_pair.first;
        auto &data     = diameter_pair.second;
        for (auto &filament_id : need_checked_filament_id[diameter]) {
            data.checked_filament.erase(filament_id);
        }
    }
}


void MachineObject::command_set_door_open_check(DoorOpenCheckState state)
{
    int config = 0;
    switch (state)
    {
         case Slic3r::MachineObject::DOOR_OPEN_CHECK_DISABLE:            config = 0; break;
         case Slic3r::MachineObject::DOOR_OPEN_CHECK_ENABLE_WARNING:     config = 1; break;
         case Slic3r::MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT: config = 2; break;
         default: assert(0); return;
    }
    const int sequence_id = MachineObject::m_sequence_id++;
    json      j           = OPCP::system::set_door_stat(sequence_id, config);

    if (publish_json(j) == 0)
    {
        door_stat_sequence_id    = sequence_id;
        door_stat_before_request = xcam_door_open_check;
        xcam_door_open_check = state;
        xcam_door_open_check_start_time = time(nullptr);
    }
}


void MachineObject::command_set_save_remote_print_file_to_storage(bool save)
{
    if (get_save_remote_print_file_to_storage() != save)
    {
        const int sequence_id = MachineObject::m_sequence_id++;
        json      j           = OPCP::system::print_cache_set(sequence_id, save);

        if (publish_json(j) == 0)
        {
            print_cache_set_sequence_id = sequence_id;
            print_cache_before_request  = xcam__save_remote_print_file_to_storage;
            xcam__save_remote_print_file_to_storage = save;
            xcam__save_remote_print_file_to_storage_start_time = time(nullptr);
        }
    }
}

wxString MachineObject::get_nozzle_replace_url() const
{
    const wxString& strLanguage = GUI::wxGetApp().app_config->get("language");
    const wxString& lan_code = strLanguage.BeforeFirst('_');

    const json& link_map = DevPrinterConfigUtil::get_json_from_config(printer_type, "print", "nozzle_replace_wiki");
    if (link_map.contains(lan_code.ToStdString())) {
        return link_map[lan_code.ToStdString()].get<wxString>();
    }

    if (link_map.contains("en")){
        return link_map["en"].get<wxString>();
    }/*retry with en*/

    // Orca: no neutral wiki equivalent for this fallback — return empty so the caller hides the link
    // (PrinterPartsDialog::OnWikiClicked reports "No wiki link available" instead of opening a browser)
    return wxEmptyString;
}

std::string MachineObject::get_error_code_str(uint32_t error_code)
{
    char buf[32];
    ::sprintf(buf, "%08X", static_cast<unsigned>(error_code));
    std::string print_error_str = std::string(buf);
    if (print_error_str.size() > 4) { print_error_str.insert(4, "-"); }
    return print_error_str;
}

bool MachineObject::add_command_error_code_dlg(uint32_t command_err, json action_json, const std::string& detail)
{
    if (command_err == 0 || wxTheApp == nullptr)
        return false;

    // Resolve suppression before scheduling so a found-empty or internal entry opens no
    // dialog and the caller can still surface the reply's request failure. Without the
    // query the dialog cannot render at all, so treat that like suppression rather than
    // losing the failure notification.
    GUI::HMSQuery* query = Slic3r::GUI::wxGetApp().get_hms_query();
    if (!query)
        return false;

    char buffer[9];
    std::snprintf(buffer, sizeof(buffer), "%08X", static_cast<unsigned>(command_err));
    const std::string key = buffer;
    const Slic3r::PrinterErrorInfo info =
        query->lookup_error(GUI::HMSQuery::context_for(this), Slic3r::PrinterErrorKind::dialog, key, key);
    if (info.internal || (info.message.has_value() && info.message->empty()))
        return false;

    GUI::wxGetApp().CallAfter([this, command_err, action_json, detail, token = std::weak_ptr<int>(m_token)]
    {
        if (token.expired()) { return;}
        GUI::DeviceErrorDialog* device_error_dialog = new GUI::DeviceErrorDialog(this, (wxWindow*)GUI::wxGetApp().mainframe);
        device_error_dialog->Bind(wxEVT_DESTROY, [this, token = std::weak_ptr<int>(m_token)](auto& event)
            {
                if (!token.expired()) { m_command_error_code_dlgs.erase((GUI::DeviceErrorDialog*)event.GetEventObject());}
                event.Skip();
            });

        if(!action_json.is_null()) device_error_dialog->set_action_json(action_json);
        if(!detail.empty()) device_error_dialog->set_command_detail(detail);
        // A command reply is not the printer's status error: no system.uiop
        // acknowledgement and no persistent status text.
        device_error_dialog->set_error_origin(GUI::DeviceErrorOrigin::Command);
        device_error_dialog->show_error_code(command_err);
        m_command_error_code_dlgs.insert(device_error_dialog);
    });
    return true;
}

bool MachineObject::is_multi_extruders() const
{
    return m_extder_system->GetTotalExtderCount() > 1;
}

int MachineObject::get_extruder_id_by_ams_id(const std::string& ams_id)
{
    return m_fila_system->GetExtruderIdByAmsId(ams_id);
}

Slic3r::DevPrintingSpeedLevel MachineObject::GetPrintingSpeedLevel() const
{
    return m_print_options->GetPrintingSpeedLevel();
}

bool MachineObject::is_target_slot_unload() const
{
    return m_extder_system->GetTargetSlotId().compare("255") == 0;
}

Slic3r::DevAms* MachineObject::get_curr_Ams()
{
    return m_fila_system->GetAmsById(m_extder_system->GetCurrentAmsId());
}

Slic3r::DevAmsTray* MachineObject::get_ams_tray(std::string ams_id, std::string tray_id)
{
    return m_fila_system->GetAmsTray(ams_id, tray_id);
}

bool MachineObject::HasAms() const
{
    return m_fila_system->HasAms();
}

int MachineObject::command_with_dialog(int cmd_result)
{
    if (!m_agent)
        return -1;
    if (cmd_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED || cmd_result == ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE)
        show_unsupported_dlg(cmd_result);
    return cmd_result;
}

void change_the_opacity(wxColour& colour)
{
    if (colour.Alpha() == 255) {
        colour = wxColour(colour.Red(), colour.Green(), colour.Blue(), 254);
    }
}

} // namespace Slic3r
