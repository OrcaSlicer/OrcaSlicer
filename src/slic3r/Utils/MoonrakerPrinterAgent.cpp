#include "MoonrakerPrinterAgent.hpp"
#include "DeviceJson.hpp"
#include "MoonrakerFilamentSources.hpp"
#include "AsioUtils.hpp"
#include "CrealityCfs.hpp"
#include "Http.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/ActivePrinterSession.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "../GUI/DeviceCore/DevStorage.h"
#include "../GUI/DeviceCore/DevFirmware.h"
#include "nlohmann/json.hpp"
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/asio/ssl/verify_mode.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/core/string_type.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/beast/websocket/stream_base.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/error.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <miniz.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/tls1.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <iomanip>
#include <ios>
#include <functional>
#include <future>
#include <exception>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <mutex>
#include <memory>
#include <sstream>
#include <regex>
#include <set>
#include <thread>
#include <vector>
#include <type_traits>
#include <utility>
#include <cstddef>
#include <cstdio>

namespace {

namespace beast     = boost::beast;
namespace http      = beast::http;
namespace websocket = beast::websocket;
namespace net       = boost::asio;
namespace ssl       = net::ssl;
using tcp           = net::ip::tcp;

struct WsEndpoint
{
    std::string host;
    std::string port;
    std::string target;
    bool        secure = false;
};

bool parse_ws_endpoint(const std::string& base_url, WsEndpoint& endpoint)
{
    if (base_url.empty()) {
        return false;
    }

    std::string url = base_url;
    if (boost::istarts_with(url, "https://")) {
        endpoint.secure = true;
        url             = url.substr(8);
    } else if (boost::istarts_with(url, "http://")) {
        url = url.substr(7);
    }

    auto slash = url.find('/');
    if (slash != std::string::npos) {
        url = url.substr(0, slash);
    }
    if (url.empty()) {
        return false;
    }

    endpoint.host = url;
    endpoint.port = endpoint.secure ? "443" : "80";
    if (auto colon = url.rfind(':'); colon != std::string::npos && url.find(']') == std::string::npos) {
        endpoint.host = url.substr(0, colon);
        endpoint.port = url.substr(colon + 1);
    }

    endpoint.target = "/websocket";
    return !endpoint.host.empty() && !endpoint.port.empty();
}

std::string map_moonraker_state(std::string state)
{
    boost::algorithm::to_lower(state);
    if (state == "printing") {
        return "RUNNING";
    }
    if (state == "paused") {
        return "PAUSE";
    }
    if (state == "complete") {
        return "FINISH";
    }
    if (state == "error" || state == "cancelled") {
        return "FAILED";
    }
    return "IDLE";
}

Slic3r::Http::ProgressFn cancel_when(std::function<bool()> cancelled)
{
    if (!cancelled) {
        return {};
    }
    return [cancelled = std::move(cancelled)](Slic3r::Http::Progress, bool& cancel) { cancel = cancelled(); };
}

uint64_t steady_now_ms()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool extract_plate_gcode(const std::string& archive_path, int plate_index, const boost::filesystem::path& gcode_path)
{
    static const std::regex plate_gcode(R"(Metadata/plate_\d+\.gcode)");

    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!Slic3r::open_zip_reader(&archive, archive_path))
        return false;

    int index = mz_zip_reader_locate_file(&archive, (boost::format(GCODE_FILE_FORMAT) % plate_index).str().c_str(), nullptr, 0);
    if (index < 0) {
        int plates = 0;
        for (mz_uint i = 0, n = mz_zip_reader_get_num_files(&archive); i < n; ++i) {
            mz_zip_archive_file_stat stat;
            if (mz_zip_reader_file_stat(&archive, i, &stat) && std::regex_match(stat.m_filename, plate_gcode)) {
                index = int(i);
                ++plates;
            }
        }
        // Another plate's G-code would print the wrong part
        if (plates != 1)
            index = -1;
    }
    const bool extracted = index >= 0 && Slic3r::extract_zip_entry_to_file(&archive, mz_uint(index), gcode_path);
    Slic3r::close_zip_reader(&archive);
    return extracted;
}

// Klipper reads any uploaded file as G-code, so unless the printer prints 3MF, a .gcode.3mf bundle is uploaded as the
// plate's G-code inside it.
class UploadFile
{
public:
    UploadFile(const std::string& path, const Slic3r::PrintParams& params, bool printer_accepts_3mf) : m_source(path), m_path(path)
    {
        if (!boost::iends_with(path, ".3mf"))
            return;
        if (printer_accepts_3mf) {
            m_sends_bundle = true;
            return;
        }
        m_path.clear();
        m_failed = true;
        boost::system::error_code ec;
        const boost::filesystem::path temp_dir = boost::filesystem::temp_directory_path(ec);
        const boost::filesystem::path name     = ec ? boost::filesystem::path() :
                                                      boost::filesystem::unique_path("orca-upload-%%%%-%%%%-%%%%.gcode", ec);
        if (ec) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: no temp file to extract the plate G-code to: " << ec.message();
            return;
        }
        m_extracted = temp_dir / name;
        // plate_index is read only for a bundle, because the verify uploads leave it unset
        if (!extract_plate_gcode(path, params.plate_index, m_extracted)) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: no G-code for plate " << params.plate_index << " in " << path;
            return;
        }
        m_path   = m_extracted.string();
        m_failed = false;
    }
    ~UploadFile()
    {
        if (!m_extracted.empty()) {
            boost::system::error_code ec;
            boost::filesystem::remove(m_extracted, ec);
        }
    }
    UploadFile(const UploadFile&)            = delete;
    UploadFile& operator=(const UploadFile&) = delete;

    // ok() is false when a bundle's plate G-code could not be extracted.
    bool               ok() const { return !m_failed; }
    const std::string& path() const { return m_path; }

    std::string upload_name(std::string name) const
    {
        if (name.empty())
            name = boost::filesystem::path(m_source).filename().string();
        for (const char* extension : {".3mf", ".gcode"})
            if (boost::iends_with(name, extension))
                name.erase(name.size() - std::strlen(extension));
        // Klipper's print start can't take # ; * or control characters, newer curl uploads " as %22, and / \ would make
        // the name a path
        std::replace_if(name.begin(), name.end(), [](char c) {
            const auto byte = static_cast<unsigned char>(c);
            return byte < 0x20 || byte == 0x7F || std::string_view("\"#;*/\\").find(c) != std::string_view::npos;
        }, '_');
        // A leading dot hides the file in Fluidd and Mainsail, and a leading space may be trimmed from the stored name
        name.erase(0, name.find_first_not_of(". "));
        // Printer file systems allow 255 bytes per name
        const std::size_t max_stem = 255 - std::strlen(".gcode.3mf");
        if (name.size() > max_stem) {
            std::size_t cut = max_stem;
            while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80)
                --cut;
            name.resize(cut);
        }
        if (name.empty())
            name = "print";
        // A bundle is named .gcode.3mf, as the print host upload names it
        return name + (m_sends_bundle ? ".gcode.3mf" : ".gcode");
    }

private:
    std::string             m_source;
    std::string             m_path;
    boost::filesystem::path m_extracted;
    bool                    m_sends_bundle = false;
    bool                    m_failed       = false;
};

} // namespace

namespace Slic3r {

namespace MoonrakerFilamentDialect {

bool dialect_supports_push(Dialect dialect)
{
    return dialect == Dialect::afc_lane_data || dialect == Dialect::happy_hare;
}

std::string dialect_name(Dialect dialect)
{
    switch (dialect) {
    case Dialect::afc_lane_data: return "afc";
    case Dialect::happy_hare: return "happy_hare";
    case Dialect::none: break;
    }
    return {};
}

// RRGGBB from the dialog's RRGGBBAA (or #RRGGBB); both dialects store colour without alpha.
static std::string rgb_of(const std::string& color_rgba)
{
    std::string hex;
    for (char c : color_rgba)
        if (std::isxdigit(static_cast<unsigned char>(c)))
            hex.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return hex.size() >= 6 ? hex.substr(0, 6) : "FFFFFF";
}

std::vector<std::string> afc_push_scripts(const IPrinterAgent::FilamentSlotInfo& info)
{
    return {"SET_COLOR LANE=" + info.name + " COLOR=" + rgb_of(info.color_rgba),
            "SET_MATERIAL LANE=" + info.name + " MATERIAL=" + info.type};
}

std::string happy_hare_push_script(const IPrinterAgent::FilamentSlotInfo& info)
{
    return "MMU_GATE_MAP GATE=" + std::to_string(info.slot) + " MATERIAL=" + info.type + " COLOR=" + rgb_of(info.color_rgba);
}

static std::string sd_print_start(const std::string& filename)
{
    return "SDCARD_PRINT_FILE FILENAME=\"" + filename + "\"";
}

std::string afc_mapping_script(const std::vector<int>& tool_to_slot_1based, const std::vector<std::string>& slot_names)
{
    // SET_MAP swaps the lane that held T<n> with the one taking it, so assigning in ascending
    // tool order after a reset settles to exactly the requested map.
    std::string script = "RESET_AFC_MAPPING";
    for (size_t tool = 0; tool < tool_to_slot_1based.size(); ++tool) {
        const int slot = tool_to_slot_1based[tool];
        if (slot <= 0)
            continue;
        if (size_t(slot) > slot_names.size() || slot_names[slot - 1].empty())
            return {};
        script += "\nSET_MAP LANE=" + slot_names[slot - 1] + " MAP=T" + std::to_string(tool);
    }
    return script;
}

std::string afc_mapping_start_script(const std::string& filename, const std::vector<int>& tool_to_slot_1based,
                                     const std::vector<std::string>& slot_names)
{
    const std::string map = afc_mapping_script(tool_to_slot_1based, slot_names);
    return map.empty() ? std::string() : map + "\n" + sd_print_start(filename);
}

std::string openace_mapping_start_script(const std::string& filename, const std::vector<int>& tool_to_slot_1based)
{
    std::string pairs;
    for (size_t tool = 0; tool < tool_to_slot_1based.size(); ++tool) {
        const int slot = tool_to_slot_1based[tool];
        if (slot <= 0)
            continue;
        pairs += (pairs.empty() ? "" : ",") + std::string("[") + std::to_string(tool) + "," + std::to_string(slot - 1) + "]";
    }
    return sd_print_start(filename) + " OPENACE_MAP=\"[" + pairs + "]\"";
}

std::string happy_hare_mapping_script(const std::vector<int>& tool_to_slot_1based)
{
    std::string script = "MMU_TTG_MAP RESET=1";
    for (size_t tool = 0; tool < tool_to_slot_1based.size(); ++tool) {
        const int slot = tool_to_slot_1based[tool];
        if (slot <= 0)
            continue;
        script += "\nMMU_TTG_MAP TOOL=" + std::to_string(tool) + " GATE=" + std::to_string(slot - 1);
    }
    return script;
}

std::string happy_hare_mapping_start_script(const std::string& filename, const std::vector<int>& tool_to_slot_1based)
{
    return happy_hare_mapping_script(tool_to_slot_1based) + "\n" + sd_print_start(filename);
}

int tool_count_from_gcode_help(const nlohmann::json& help)
{
    int highest = -1;
    if (help.is_object()) {
        for (auto it = help.begin(); it != help.end(); ++it) {
            const std::string& key = it.key();
            if (key.size() < 2 || key[0] != 'T' ||
                !std::all_of(key.begin() + 1, key.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                continue;
            highest = std::max(highest, std::stoi(key.substr(1)));
        }
    }
    return highest + 1;
}

int extruder_index_from_name(const std::string& name)
{
    static const std::string prefix = "extruder";
    if (name == prefix)
        return 0;
    if (name.rfind(prefix, 0) != 0 || name.size() == prefix.size())
        return -1;
    const std::string digits = name.substr(prefix.size());
    return std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }) ? std::stoi(digits) : -1;
}

bool lane_data_has_topology(const nlohmann::json& lanes)
{
    if (!lanes.is_object() || lanes.empty())
        return false;
    return std::all_of(lanes.begin(), lanes.end(), [](const nlohmann::json& lane) {
        int slot = 0;
        return !lane.is_object() || (!json_string_or(lane, "unit", std::string()).empty() && json_int(lane, "slot", slot));
    });
}

void complete_lane_data(nlohmann::json& lanes, const nlohmann::json& status)
{
    if (!lanes.is_object() || !status.is_object())
        return;
    const auto blank = [](const nlohmann::json& object, const char* key) {
        const auto it = object.find(key);
        return it == object.end() || it->is_null() || (it->is_string() && it->get_ref<const std::string&>().empty());
    };
    for (auto& [name, lane] : lanes.items()) {
        const auto stepper = status.find("AFC_stepper " + name);
        if (!lane.is_object() || stepper == status.end() || !stepper->is_object())
            continue;
        // The stepper's "lane" is the lane's position in its unit; lane_data's is the virtual tool.
        for (const auto& [key, source] : {std::pair("unit", "unit"), std::pair("slot", "lane"), std::pair("extruder", "extruder")})
            if (blank(lane, key) && !blank(*stepper, source))
                lane[key] = (*stepper)[source];
    }
}

bool read_lane_data_entry(const std::string& key, const nlohmann::json& lane, MoonrakerAmsTrayData& tray)
{
    if (!lane.is_object() || !json_int(lane, "lane", tray.virtual_tool) || tray.virtual_tool < 0)
        return false;
    tray.slot_index = tray.virtual_tool;
    tray.slot_name  = key; // AFC addresses lanes by this name (SET_MAP / SET_COLOR / ...)
    // Group by the stable id; unit_name is a label only, so renaming a unit doesn't regroup lanes.
    tray.unit       = json_string_or(lane, "unit", std::string());
    tray.unit_label = json_string_or(lane, "unit_name", std::string());
    if (tray.unit_label.empty())
        tray.unit_label = tray.unit;
    // A lane outside any unit is numbered by its virtual tool.
    if (!json_int(lane, "slot", tray.slot) && tray.unit.empty())
        tray.slot = tray.virtual_tool;
    tray.head = json_string_or(lane, "extruder", std::string());
    if (!json_int(lane, "extruder_index", tray.extruder_index) || tray.extruder_index < 0)
        tray.extruder_index = extruder_index_from_name(tray.head);
    if (tray.head.empty() && tray.extruder_index >= 0)
        tray.head = tray.extruder_index > 0 ? "extruder" + std::to_string(tray.extruder_index) : "extruder";
    tray.tray_color   = json_string_or(lane, "color", std::string());
    tray.tray_type    = json_string_or(lane, "material", std::string());
    tray.bed_temp     = json_number_or(lane, "bed_temp", 0);
    tray.nozzle_temp  = json_number_or(lane, "nozzle_temp", 0);
    tray.has_filament = !tray.tray_type.empty();
    // A lane's filament_id goes to AMS sync as the tray id, which matches it like a Bambu tray's
    // and falls back to the material type when no compatible preset carries it. Only a string
    // counts: Happy Hare writes Spoolman's numeric filament record id under the same key.
    tray.tray_info_idx = json_string_or(lane, "filament_id", std::string());
    return true;
}

std::vector<std::pair<std::string, std::string>> duplicate_unit_slots(const std::vector<MoonrakerAmsTrayData>& trays)
{
    std::vector<std::pair<std::string, std::string>> duplicates;
    std::map<std::pair<std::string, int>, std::string> first_lane;
    for (const MoonrakerAmsTrayData& tray : trays) {
        if (tray.unit.empty())
            continue;
        const auto [it, inserted] = first_lane.emplace(std::make_pair(tray.unit, tray.slot), tray.slot_name);
        if (!inserted)
            duplicates.emplace_back(it->second, tray.slot_name);
    }
    return duplicates;
}
} // namespace MoonrakerFilamentDialect

const std::string MoonrakerPrinterAgent_VERSION = "1.0.0";

MoonrakerPrinterAgent::MoonrakerPrinterAgent(std::string log_dir) : m_cloud_agent(nullptr) { (void) log_dir; }

MoonrakerPrinterAgent::~MoonrakerPrinterAgent()
{
    {
        std::lock_guard<std::mutex> lock(callback_guard->mutex);
        callback_guard->alive = false;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        device_info = MoonrakerDeviceInfo{};
        ++connect_generation;
    }
    if (connect_thread.joinable()) {
        connect_thread.join();
    }
    stop_status_stream();
}

AgentInfo MoonrakerPrinterAgent::get_agent_info_static()
{
    return AgentInfo{MOONRAKER_PRINTER_AGENT_ID, "Moonraker", MoonrakerPrinterAgent_VERSION, "Klipper/Moonraker printer agent"};
}

void MoonrakerPrinterAgent::set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    m_cloud_agent = cloud;
}

int MoonrakerPrinterAgent::send_message(std::string dev_id, std::string json_str, int qos, int flag)
{
    (void) qos;
    (void) flag;
    return handle_request(dev_id, json_str);
}

int MoonrakerPrinterAgent::send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag)
{
    (void) qos;
    (void) flag;
    return handle_request(dev_id, json_str);
}

int MoonrakerPrinterAgent::connect_printer(const PrinterConnectionParams& params)
{
    if (params.dev_id.empty() || params.host.empty()) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: connect_printer missing dev_id or dev_ip";
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    std::string base_url;
    std::string api_key;
    uint64_t gen;
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        init_device_info(params.dev_id, params.host, params.username, params.password, params.use_ssl, params.port);
        gen = ++connect_generation;
        base_url = device_info.base_url;
        api_key  = device_info.api_key;
    }

    wait_for_running_callback();
    tool_select_tracker.reset();

    // Stop existing status stream and clear state
    stop_status_stream();
    clear_job_thumbnail();
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        status_cache = nlohmann::json::object();
    }
    has_storage.store(false);
    reports_filament_level.store(false);
    ws_last_emit_ms.store(0);
    ws_last_dispatch_ms.store(0);
    last_print_state.clear();

    // Launch connection in background thread (capture by value to avoid data races)
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        // Each connection thread joins the one it supersedes, so the destructor's join waits for all of them
        // Shared, so a failed thread start does not destroy the superseded thread while it is still joinable
        auto superseded = std::make_shared<std::thread>(std::move(connect_thread));
        try {
            connect_thread = std::thread([this, dev_id = params.dev_id, base_url, api_key, gen, superseded]() {
                perform_connection_async(dev_id, base_url, api_key, gen);
                if (superseded->joinable()) {
                    superseded->join();
                }
            });
        } catch (...) {
            connect_thread = std::move(*superseded);
            throw;
        }
    }

    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::disconnect_printer()
{
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        device_info = MoonrakerDeviceInfo{};
        ++connect_generation;  // Invalidate any in-flight connection
    }
    wait_for_running_callback();
    tool_select_tracker.reset();
    {
        std::lock_guard<std::mutex> lock(camera_mutex);
        cameras.clear();
        selected_camera_index = 0;
    }

    stop_status_stream();
    clear_job_thumbnail();
    return BAMBU_NETWORK_SUCCESS;
}

void MoonrakerPrinterAgent::wait_for_running_callback() const
{
    std::lock_guard<std::mutex> lock(callback_guard->mutex);
}

bool MoonrakerPrinterAgent::start_discovery(bool start, bool sending)
{
    (void) sending;
    if (start) {
        announce_printhost_device();
    }
    return true;
}

int MoonrakerPrinterAgent::bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect)
{
    (void) sec_link;

    // The binding target is the address the user entered. device_info may still describe the
    // printer the agent was connected to before, so its identity must not be used for another
    // address. Split it the way the input dialog stores the print host and port, then derive
    // the dev_id the same way GUI_App::select_machine does.
    std::string port;
    std::string host = Http::get_host_from_url(dev_ip, &port);
    const std::string dev_id = MachineObject::dev_id_from_address(host, port);

    detect.dev_id       = dev_id;
    detect.dev_name     = dev_id;
    detect.model_id.clear();
    detect.version.clear();
    detect.connect_type = "lan";
    detect.bind_state   = "free";

    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_server_callback(OnServerErrFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_server_err_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

std::string MoonrakerPrinterAgent::get_user_selected_machine()
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    return selected_machine;
}

int MoonrakerPrinterAgent::set_user_selected_machine(std::string dev_id)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    selected_machine = dev_id;
    return BAMBU_NETWORK_SUCCESS;
}

std::string MoonrakerPrinterAgent::get_printer_web_url(const std::string& dev_id) const
{
    std::lock_guard<std::recursive_mutex> lock(connect_mutex);
    if (device_info.dev_id.empty() || dev_id != device_info.dev_id || device_info.dev_ip.empty())
        return {};

    // IPv6 literals need brackets; a host that already has them is left alone.
    std::string host = device_info.dev_ip;
    if (host.front() != '[' && host.find(':') != std::string::npos)
        host = "[" + host + "]";

    return (device_info.use_ssl ? "https://" : "http://") + host +
           (device_info.port.empty() ? "" : ":" + device_info.port);
}

int MoonrakerPrinterAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    (void) params;
    (void) update_fn;
    (void) cancel_fn;
    (void) wait_fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::start_local_print_with_record(PrintParams      params,
                                                         OnUpdateStatusFn update_fn,
                                                         WasCancelledFn   cancel_fn,
                                                         OnWaitFn         wait_fn)
{
    (void) params;
    (void) update_fn;
    (void) cancel_fn;
    (void) wait_fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::start_send_gcode_to_sdcard(PrintParams      params,
                                                      OnUpdateStatusFn update_fn,
                                                      WasCancelledFn   cancel_fn,
                                                      OnWaitFn         wait_fn)
{
    (void) wait_fn;

    if (update_fn)
        update_fn(PrintingStageCreate, 0, _u8L("Preparing..."));

    UploadFile file(params.filename, params, accepts_3mf());
    if (!file.ok()) {
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    // Upload only, don't start print
    const std::string directory = supports_upload_directories() ? params.ftp_folder : std::string{};
    if (!upload_gcode(file.path(), file.upload_name(params.project_name), directory,
                      device_info.base_url, device_info.api_key, update_fn, cancel_fn)) {
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, _u8L("File uploaded"));
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    if (update_fn)
        update_fn(PrintingStageCreate, 0, _u8L("Preparing..."));

    // Check cancellation
    if (cancel_fn && cancel_fn()) {
        return BAMBU_NETWORK_ERR_CANCELED;
    }
    // Determine the G-code file to upload
    // params.filename may be .3mf, params.dst_file contains actual G-code
    std::string gcode_path = params.filename;
    if (!params.dst_file.empty()) {
        gcode_path = params.dst_file;
    }

    namespace fs = boost::filesystem;
    fs::path source_path(gcode_path);
    if (!fs::exists(source_path)) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: G-code file does not exist: " << gcode_path;
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    UploadFile file(gcode_path, params, accepts_3mf());
    if (!file.ok()) {
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    const std::string upload_filename = file.upload_name(params.project_name);
    const std::string directory = supports_upload_directories() ? params.ftp_folder : std::string{};

    // Upload file
    if (update_fn)
        update_fn(PrintingStageUpload, 0, _u8L("Uploading G-code..."));
    if (!upload_gcode(file.path(), upload_filename, directory, device_info.base_url, device_info.api_key, update_fn, cancel_fn)) {
        return BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED;
    }

    // Check cancellation
    if (cancel_fn && cancel_fn()) {
        return BAMBU_NETWORK_ERR_CANCELED;
    }

    if (update_fn)
        update_fn(PrintingStageSending, 0, _u8L("Starting print..."));
    const std::string remote_path = directory.empty() ? upload_filename : directory + '/' + upload_filename;
    if (!print_uploaded_file(params, remote_path)) {
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, _u8L("Print started"));
    return BAMBU_NETWORK_SUCCESS;
}

bool MoonrakerPrinterAgent::print_uploaded_file(const PrintParams& /*params*/, const std::string& filename)
{
    if (!send_changer_map())
        return false;
    // Let Moonraker handle print startup, including printer-specific preparation.
    std::string response;
    return send_jsonrpc_command(device_info.base_url, device_info.api_key,
                                nlohmann::json{{"filename", filename}}, response);
}

bool MoonrakerPrinterAgent::accepts_3mf() const
{
    const PresetBundle*     bundle  = GUI::wxGetApp().preset_bundle;
    const ConfigOptionBool* use_3mf = bundle ? bundle->printers.get_edited_preset().config.option<ConfigOptionBool>("use_3mf") : nullptr;
    return use_3mf != nullptr && use_3mf->value;
}

bool MoonrakerPrinterAgent::supports_print_time_mapping() const
{
    return afc_active() || m_filament_dialect == MoonrakerFilamentDialect::Dialect::happy_hare;
}

// One agent instance addresses one bound device, so the stash is not keyed by dev_id.
bool MoonrakerPrinterAgent::send_filament_mapping(const std::string& /*dev_id*/, const std::vector<int>& tool_to_slot)
{
    m_pending_filament_map = tool_to_slot;
    return true;
}

bool MoonrakerPrinterAgent::send_changer_map()
{
    if (m_pending_filament_map.empty())
        return true;
    const std::vector<int> map    = std::exchange(m_pending_filament_map, {});
    const std::string      script = afc_active() ? MoonrakerFilamentDialect::afc_mapping_script(map, m_lane_names)
                                                 : MoonrakerFilamentDialect::happy_hare_mapping_script(map);
    if (script.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::send_changer_map: a mapped slot has no lane name; print not started";
        return false;
    }
    return send_gcode_sync(device_info.dev_id, script);
}

int MoonrakerPrinterAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    (void) params;
    (void) update_fn;
    (void) cancel_fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_ssdp_msg_fn(OnMsgArrivedFn fn)
{
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        on_ssdp_msg_fn = fn;
    }
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_printer_connected_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_subscribe_failure_fn(GetSubscribeFailureFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_subscribe_failure_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_message_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_user_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_user_message_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_local_connect_fn(OnLocalConnectedFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_local_connect_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_local_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_local_message_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_queue_on_main_fn(QueueOnMainFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    queue_on_main_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

void MoonrakerPrinterAgent::build_ams_payload(int ams_count, int max_lane_index, const std::vector<AmsTrayData>& trays,
                                              const AmsTrayData* external_spool, DevAmsType ams_type)
{

    // Look up MachineObject via DeviceManager
    auto* dev_manager = GUI::wxGetApp().getDeviceManager();
    if (!dev_manager) {
        return;
    }
    MachineObject* obj = dev_manager->get_my_machine(device_info.dev_id);
    if (!obj) {
        return;
    }

    // Build BBL-format JSON for DevFilaSystemParser::ParseV1_0
    nlohmann::json ams_json = nlohmann::json::object();
    nlohmann::json ams_array = nlohmann::json::array();

    // Calculate ams_exist_bits and tray_exist_bits. The parser reads a toolchanger's units and slots
    // without them, so a slot past the last bit is left out.
    unsigned long long ams_exist_bits = 0;
    unsigned long long tray_exist_bits = 0;
    bool          has_level       = false;

    // The filament fields of a tray, or of the external spool, that holds a spool
    const auto add_loaded_tray = [](nlohmann::json& tray_json, const AmsTrayData& tray) {
        tray_json["tray_info_idx"] = tray.tray_info_idx;
        tray_json["tray_type"] = tray.tray_type;
        tray_json["tray_color"] = normalize_color_value(tray.tray_color);
        // "ctype" uses the filament_colour_type values (0 = gradient, 1 = solid or segments).
        const bool     multi = tray.tray_colors.size() > 1;
        nlohmann::json cols  = nlohmann::json::array();
        if (multi) {
            for (const std::string& color : tray.tray_colors)
                cols.push_back(normalize_color_value(color));
        } else {
            cols.push_back(tray_json["tray_color"]);
        }
        tray_json["cols"]  = cols;
        tray_json["ctype"] = multi && tray.colors_gradient ? 0 : 1;

        // Add temperature data if provided
        if (tray.bed_temp > 0) {
            tray_json["bed_temp"] = std::to_string(tray.bed_temp);
        }
        if (tray.nozzle_temp > 0) {
            tray_json["nozzle_temp_max"] = std::to_string(tray.nozzle_temp);
        }
    };
    const bool toolchanger = ams_type == DevAmsType::TOOLCHANGER;
    const auto exist_bit   = [](int index) { return index >= 0 && index < 63 ? 1ULL << index : 0ULL; };

    for (int ams_id = 0; ams_id < ams_count; ++ams_id) {
        ams_exist_bits |= exist_bit(ams_id);

        nlohmann::json ams_unit = nlohmann::json::object();
        ams_unit["id"] = std::to_string(ams_id);
        std::ostringstream info; // hex, low nibble: AMS model, extruder 0
        info << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(ams_type);
        ams_unit["info"] = info.str();
        // An AMS draws its humidity level, which otherwise defaults to the driest one with no reading behind it
        if (ams_type == DevAmsType::AMS) {
            ams_unit["humidity"] = "-1";
        }
        if (const std::string name = ams_unit_name(ams_id); !name.empty()) {
            ams_unit["display_name"] = name;
        }

        nlohmann::json tray_array = nlohmann::json::array();

        // Orca: toolchanger tool n is unit n slot 0, global tray index n (DevFilaSystem::GetTrayIndexMap).
        const int first_slot = toolchanger ? ams_id : ams_id * 4;
        const int last_slot  = toolchanger ? ams_id : first_slot + std::min(3, max_lane_index - first_slot);

        for (int slot_index = first_slot; slot_index <= last_slot; ++slot_index) {
            const int slot_id = slot_index - first_slot;

            // Find tray with matching slot_index
            const AmsTrayData* tray = nullptr;
            for (const auto& t : trays) {
                if (t.slot_index == slot_index) {
                    tray = &t;
                    break;
                }
            }

            nlohmann::json tray_json = nlohmann::json::object();
            tray_json["id"] = std::to_string(slot_id);
            tray_json["tag_uid"] = (tray && !tray->tag_uid.empty()) ? tray->tag_uid : "0000000000000000";
            // Empty slots keep their position so the grid draws them where the printer has them.
            tray_json["slot_name"]    = tray ? tray->slot_name : std::string();
            tray_json["unit"]         = tray ? tray->unit : std::string();
            tray_json["unit_label"]   = tray ? tray->unit_label : std::string();
            tray_json["head"]         = tray ? tray->head : std::string();
            tray_json["slot"]         = tray ? tray->slot : slot_index;
            tray_json["extruder"]     = tray ? tray->extruder_index : -1;
            tray_json["virtual_tool"] = tray ? tray->virtual_tool : -1;

            if (tray && tray->has_filament) {
                tray_exist_bits |= exist_bit(slot_index);

                add_loaded_tray(tray_json, *tray);
                // A spool that resolved to no preset (the printer cannot name it, or no preset
                // of its type is installed) gives the project no filament, so the sync keeps
                // the project filament in that position as it does for an empty slot. The
                // tray still exists, so the mapping dialog shows it in its colour.
                if (tray->tray_info_idx.empty()) {
                    tray_json["tray_slot_placeholder"] = "1";
                }

                // Leaving the key out makes the parser store -1, which the AMS views
                // read as "level unknown". Writing 0 would claim an empty spool.
                if (tray->remain >= 0 && tray->remain <= 100) {
                    tray_json["remain"] = tray->remain;
                    tray_json["remain_measured"] = true;
                    has_level = true;
                }
            } else {
                tray_json["tray_info_idx"] = "";
                tray_json["tray_type"] = "";
                tray_json["tray_color"] = "00000000";
                tray_json["tray_slot_placeholder"] = "1";
            }

            tray_array.push_back(tray_json);
        }
        ams_unit["tray"] = tray_array;
        ams_array.push_back(ams_unit);
    }

    // Format as hex strings (matching BBL protocol)
    std::ostringstream ams_exist_ss;
    ams_exist_ss << std::hex << std::uppercase << ams_exist_bits;
    std::ostringstream tray_exist_ss;
    tray_exist_ss << std::hex << std::uppercase << tray_exist_bits;

    ams_json["ams"] = ams_array;
    ams_json["changer_dialect"] = MoonrakerFilamentDialect::dialect_name(m_filament_dialect);
    ams_json["device_tool_count"] = m_tool_count;
    ams_json["ams_exist_bits"] = ams_exist_ss.str();
    ams_json["tray_exist_bits"] = tray_exist_ss.str();

    // Gates every remaining-filament display in the AMS views. Only claim the printer
    // measures a level when at least one slot sent above reported one.
    ams_json["calibrate_remain_flag"] = has_level;
    reports_filament_level.store(has_level);

    // Wrap in the expected structure for ParseV1_0
    nlohmann::json print_json = nlohmann::json::object();
    print_json["ams"] = ams_json;

    // Call the parser to populate DevFilaSystem
    DevFilaSystemParser::ParseV1_0(print_json, obj, obj->GetFilaSystem().get(), false);
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::build_ams_payload: Parsed " << trays.size() << " trays";

    // MachineObject always holds the main external spool, so it is replaced rather than added.
    // An empty one keeps no filament, which the mapping dialog shows as an unknown spool.
    if (external_spool && !obj->vt_slot.empty()) {
        nlohmann::json vt_json = nlohmann::json::object();
        vt_json["id"] = std::to_string(VIRTUAL_TRAY_MAIN_ID);
        if (external_spool->has_filament)
            add_loaded_tray(vt_json, *external_spool);
        obj->vt_slot[0] = obj->parse_vt_tray(vt_json);
    }

    // Set printer_type so update_sync_status() can match it against the preset's printer type.
    // Without this, the comparison fails and all sync badges are cleared.
    obj->printer_type = device_info.model_id;

    // Set push counters so is_info_ready() returns true for pull-mode agents.
    if (obj->m_push_count == 0) {
        obj->m_push_count = 1;
    }
    if (obj->m_full_msg_count == 0) {
        obj->m_full_msg_count = 1;
    }
    obj->last_push_time = std::chrono::system_clock::now();

    // SelectMachineDialog blocks printing with "No SD card" unless the storage state is normal.
    // A printer that cannot answer the free-space query is assumed to have usable storage.
    obj->GetStorage()->set_sdcard_state(has_storage.load() || !queries_free_space() ? DevStorage::HAS_SDCARD_NORMAL : DevStorage::NO_SDCARD);
    // Every Moonraker-family agent uploads into the printer's own storage, so the send
    // dialog's is_support_send_to_sdcard gate is always satisfied here.
    obj->is_support_send_to_sdcard = true;

    // Populate module_vers so is_info_ready() passes the version check.
    // Moonraker printers don't have BBL-style version info, but we need a non-empty map.
    if (obj->module_vers.empty()) {
        DevFirmwareVersionInfo ota_info;
        ota_info.name = "ota";
        ota_info.sw_ver = "1.0.0";  // Placeholder version for Moonraker printers
        obj->module_vers.emplace("ota", ota_info);
    }
}

bool MoonrakerPrinterAgent::bind_device_connection(const std::string& dev_id, const std::string& address,
                                                   const std::string& access_code, bool use_ssl)
{
    if (dev_id.empty() || address.empty())
        return false;
    // Compare the full URL, not just dev_id: a stale binding may have the wrong scheme
    // (MachineObject::local_use_ssl defaults to true). The address carries any port itself.
    const std::string expected_base_url = normalize_base_url(use_ssl, address, std::string());
    if (device_info.base_url == expected_base_url && device_info.dev_id == dev_id)
        return true;

    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::bind_device_connection: device_info for dev_id=" << dev_id
                            << " bound to address=" << address << " ssl=" << use_ssl;
    return init_device_info(dev_id, address, std::string(), access_code, use_ssl, std::string());
}

bool MoonrakerPrinterAgent::ensure_device_info(const std::string& dev_id)
{
    if (dev_id.empty())
        return false;
    if (!device_info.base_url.empty() && device_info.dev_id == dev_id)
        return true;

    // Last resort: MachineObject::dev_ip may be stale, restored from a previous session's AppConfig
    // and never refreshed for an existing dev_id.
    auto* dev_manager = GUI::wxGetApp().getDeviceManager();
    if (!dev_manager) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::ensure_device_info: no DeviceManager, dev_id=" << dev_id;
        return false;
    }
    MachineObject* obj = dev_manager->get_my_machine(dev_id);
    if (!obj || obj->get_dev_ip().empty()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::ensure_device_info: no known IP for dev_id=" << dev_id;
        return false;
    }

    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::ensure_device_info: rebuilding device_info for dev_id=" << dev_id
                             << " from MachineObject::get_dev_ip()=" << obj->get_dev_ip()
                             << " (this dev_id was never bound from a printer profile)";
    return init_device_info(dev_id, obj->get_dev_ip(), std::string(), obj->get_access_code(), obj->local_use_ssl, std::string());
}

bool MoonrakerPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    if (!ensure_device_info(dev_id))
        return false;

    std::vector<AmsTrayData> trays;
    int max_lane_index = 0;
    // Kept because lanes without filament are dropped from trays.
    std::vector<AmsTrayData> lanes;
    const auto source = select_moonraker_filament_data(trays, max_lane_index,
        [this, &lanes](auto& out, int& index) {
            const bool has_lanes = fetch_moonraker_filament_data(out, index);
            lanes = out;
            return has_lanes;
        },
        [this](auto& out, int& index) { return fetch_hh_filament_info(out, index); },
        [this](auto& out, int& index) { return fetch_creality_cfs_data(out, index); });

    if (source != MoonrakerFilamentSource::Lanes && source != MoonrakerFilamentSource::EmptyLanes) {
        store_lane_extruders({});
        probe_tool_count();
    }

    switch (source) {
    case MoonrakerFilamentSource::Lanes:
    case MoonrakerFilamentSource::EmptyLanes:
        // Lanes without filament keep their unit and position.
        publish_afc_lanes(lanes, max_lane_index);
        return true;
    case MoonrakerFilamentSource::HappyHare:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Happy Hare MMU with "
                                << trays.size() << " loaded gates and " << (max_lane_index + 1) << " slots";
        m_filament_dialect = MoonrakerFilamentDialect::Dialect::happy_hare;
        build_ams_payload(max_lane_index + 1, max_lane_index, trays, nullptr, DevAmsType::TOOLCHANGER);
        return true;
    case MoonrakerFilamentSource::CrealityCfs:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Creality CFS with "
                                << (max_lane_index + 1) << " slots";
        m_filament_dialect = MoonrakerFilamentDialect::Dialect::none;
        build_ams_payload((max_lane_index + 4) / 4, max_lane_index, trays);
        return true;
    case MoonrakerFilamentSource::None: break;
    }

    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: No MMU system detected";
    m_filament_dialect = MoonrakerFilamentDialect::Dialect::none;
    // Still build an empty AMS payload so the push counters, is_support_send_to_sdcard
    // and module_vers are set for a printer with no filament system; otherwise a printer
    // without a status stream times out in the send dialogs.
    build_ams_payload(0, 0, {});
    return false;
}

bool MoonrakerPrinterAgent::lane_filament_trays(const nlohmann::json&     lane_data,
                                                const PresetCollection*   filaments,
                                                std::vector<AmsTrayData>& lanes,
                                                int&                      max_lane_index)
{
    return parse_lane_data(lane_data, filaments, lanes, max_lane_index) &&
           std::any_of(lanes.begin(), lanes.end(), [](const AmsTrayData& lane) { return lane.has_filament; });
}

bool MoonrakerPrinterAgent::apply_lane_filament_info(const nlohmann::json& lane_data)
{
    const auto*              bundle = GUI::wxGetApp().preset_bundle;
    std::vector<AmsTrayData> lanes;
    int                      max_lane_index = 0;
    if (!lane_filament_trays(lane_data, bundle ? &bundle->filaments : nullptr, lanes, max_lane_index)) {
        store_lane_extruders({});
        m_filament_dialect = MoonrakerFilamentDialect::Dialect::none;
        return false;
    }

    publish_afc_lanes(lanes, max_lane_index);
    return true;
}

void MoonrakerPrinterAgent::probe_tool_count()
{
    // A failed probe reports 0 ("unknown"), which never overwrites a cached count.
    std::string probe_error;
    if (!fetch_tool_count(device_info.base_url, device_info.api_key, m_tool_count, probe_error)) {
        m_tool_count = 0;
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: tool count probe failed: " << probe_error;
    }
}

bool MoonrakerPrinterAgent::fetch_afc_filament_info()
{
    nlohmann::json lane_data;
    fetch_lane_data(device_info.base_url, device_info.api_key, {}, lane_data);
    return apply_lane_filament_info(lane_data);
}

void MoonrakerPrinterAgent::publish_afc_lanes(const std::vector<AmsTrayData>& lanes, int max_lane_index)
{
    probe_tool_count();
    m_lane_names.assign(size_t(max_lane_index + 1), std::string());
    for (const AmsTrayData& tray : lanes)
        if (tray.slot_index >= 0 && tray.slot_index <= max_lane_index)
            m_lane_names[size_t(tray.slot_index)] = tray.slot_name;
    // Both lanes are kept: the printer still addresses each by name.
    for (const auto& [first, second] : MoonrakerFilamentDialect::duplicate_unit_slots(lanes))
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::publish_afc_lanes: lanes " << first << " and " << second
                                   << " report the same unit and slot";
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::publish_afc_lanes: Detected Moonraker filament system with "
                            << (max_lane_index + 1) << " lanes";
    store_lane_extruders(lanes);
    m_filament_dialect = MoonrakerFilamentDialect::Dialect::afc_lane_data;
    build_ams_payload(max_lane_index + 1, max_lane_index, lanes, nullptr, DevAmsType::TOOLCHANGER);
}

void MoonrakerPrinterAgent::store_lane_extruders(const std::vector<AmsTrayData>& lanes)
{
    std::vector<int> extruder_index_of_lane;
    for (const AmsTrayData& lane : lanes) {
        const size_t lane_index = size_t(lane.slot_index);
        if (lane_index >= extruder_index_of_lane.size())
            extruder_index_of_lane.resize(lane_index + 1, -1);
        extruder_index_of_lane[lane_index] = lane.extruder_index;
    }
    std::lock_guard<std::mutex> lock(lane_extruder_indices_mutex);
    lane_extruder_indices = std::move(extruder_index_of_lane);
}

std::vector<MachineTopology::MaterialUnit> MoonrakerPrinterAgent::material_units() const
{
    std::lock_guard<std::mutex> lock(lane_extruder_indices_mutex);
    if (lane_extruder_indices.empty())
        return {};
    // AFC's lanes form one unit whose lanes go to different tools.
    return {lane_fed_unit(lane_extruder_indices)};
}

bool MoonrakerPrinterAgent::supports_filament_push() const
{
    return MoonrakerFilamentDialect::dialect_supports_push(m_filament_dialect);
}

bool MoonrakerPrinterAgent::push_filament_info(std::string dev_id, const FilamentSlotInfo& info)
{
    using namespace MoonrakerFilamentDialect;
    if (!ensure_device_info(dev_id))
        return false;

    // Re-read first: the changer may have been reconfigured or removed since the dialog opened.
    const Dialect expected = m_filament_dialect;
    if (!fetch_filament_info(dev_id) || m_filament_dialect != expected) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::push_filament_info: changer no longer reports the "
                                   << dialect_name(expected) << " dialect; nothing written";
        return false;
    }

    std::vector<std::string> scripts;
    if (m_filament_dialect == Dialect::afc_lane_data) {
        if (info.name.empty()) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::push_filament_info: slot " << info.slot << " has no AFC lane name";
            return false;
        }
        scripts = afc_push_scripts(info);
    } else if (m_filament_dialect == Dialect::happy_hare) {
        scripts = {happy_hare_push_script(info)};
    } else {
        return false;
    }

    for (const std::string& script : scripts) {
        if (!send_gcode_sync(dev_id, script)) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::push_filament_info failed: " << script;
            return false;
        }
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::push_filament_info ok: " << script;
    }
    return true;
}

std::string MoonrakerPrinterAgent::trim_and_upper(const std::string& input)
{
    std::string result = input;
    boost::trim(result);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return result;
}

std::string MoonrakerPrinterAgent::map_filament_type_to_generic_id(const std::string& filament_type)
{
    const std::string upper = trim_and_upper(filament_type);

    // Normalize reported material names (trimmed, uppercased) to an OrcaFilamentLibrary
    // generic family. The family's filament_id is resolved from the loaded system presets
    // below rather than hardcoded, so profile id re-mints never require touching this table.
    // scripts/test_moonraker_lane_data.py parses this initializer; keep the {"A", "B"} format.
    static const std::map<std::string, std::string> type_to_ofl_family = {
        // PLA variants
        {"PLA", "PLA"},
        {"PLA+", "PLA"},
        {"PLA PRO", "PLA"},
        {"PLA-CF", "PLA-CF"},
        {"PLA MATTE", "PLA Matte"},
        {"PLA-MATTE", "PLA Matte"},
        {"PLA SILK", "PLA Silk"},
        {"PLA-SILK", "PLA Silk"},
        {"PLA HIGH SPEED", "PLA High Speed"},
        {"PLA-HS", "PLA High Speed"},
        {"PLA HS", "PLA High Speed"},

        // ABS/ASA variants
        {"ABS", "ABS"},
        {"ABS+", "ABS"},
        {"ASA", "ASA"},

        // PETG/PET variants
        {"PETG", "PETG"},
        {"PETG+", "PETG"},
        {"PET", "PETG"},
        {"PETG HF", "PETG HF"},
        {"PETG-HF", "PETG HF"},
        {"PETG-CF", "PETG-CF"},
        {"PCTG", "PCTG"},

        // PA/Nylon variants
        {"PA", "PA"},
        {"NYLON", "PA"},
        {"PA-CF", "PA-CF"},
        {"PPA", "PPA-CF"},
        {"PPA-CF", "PPA-CF"},
        {"PPA-GF", "PPA-GF"},

        // PC variants
        {"PC", "PC"},

        // PP/PE variants
        {"PE", "PE"},
        {"PE-CF", "PE-CF"},
        {"PP", "PP"},
        {"PP-CF", "PP-CF"},
        {"PP-GF", "PP-GF"},

        // Support materials
        {"PVA", "PVA"},
        {"HIPS", "HIPS"},
        {"BVOH", "BVOH"},

        // TPU variants
        {"TPU", "TPU"},

        // Other materials
        {"EVA", "EVA"},
        {"PHA", "PHA"},
        {"COPE", "CoPE"},
        {"SBS", "SBS"},
    };

    auto it = type_to_ofl_family.find(upper);
    if (it == type_to_ofl_family.end())
        return UNKNOWN_FILAMENT_ID;

    if (auto* bundle = GUI::wxGetApp().preset_bundle) {
        const Preset* preset = bundle->filaments.find_preset("Generic " + it->second + " @System");
        if (preset != nullptr && preset->is_system && !preset->filament_id.empty())
            return preset->filament_id;
    }

    // Unknown material, or no loaded preset data to resolve against
    return UNKNOWN_FILAMENT_ID;
}

bool MoonrakerPrinterAgent::fetch_creality_cfs_data(std::vector<AmsTrayData>& trays, int& max_lane_index)
{
    const std::string url = join_url(device_info.base_url, "/printer/objects/query?box");
    std::string response_body;
    auto http = Http::get(url);
    if (!device_info.api_key.empty())
        http.header("X-Api-Key", device_info.api_key);
    http.timeout_connect(5).timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200)
                response_body = std::move(body);
        })
        .perform_sync();

    std::vector<CrealityCfsSlot> slots;
    if (response_body.empty() || !parse_creality_cfs_response(response_body, slots) || slots.empty())
        return false;

    trays.clear();
    max_lane_index = 0;
    auto* bundle = GUI::wxGetApp().preset_bundle;
    for (const auto& slot : slots) {
        AmsTrayData data;
        data.slot_index = slot.slot_index;
        data.tray_type = slot.material_type;
        data.tray_color = slot.color;
        data.has_filament = true;
        data.tray_info_idx = bundle ? bundle->filaments.filament_id_by_type(data.tray_type) : std::string();
        if (data.tray_info_idx.empty())
            data.tray_info_idx = map_filament_type_to_generic_id(data.tray_type);
        max_lane_index = std::max(max_lane_index, data.slot_index);
        trays.push_back(std::move(data));
    }
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_creality_cfs_data: Detected " << trays.size() << " CFS slots";
    return true;
}

// JSON helper methods - null-safe accessors
std::string MoonrakerPrinterAgent::safe_json_string(const nlohmann::json& obj, const char* key)
{
    auto it = obj.find(key);
    if (it != obj.end() && it->is_string())
        return it->get<std::string>();
    return "";
}

int MoonrakerPrinterAgent::safe_json_int(const nlohmann::json& obj, const char* key)
{
    auto it = obj.find(key);
    if (it != obj.end() && it->is_number())
        return it->get<int>();
    return 0;
}

std::string MoonrakerPrinterAgent::safe_array_string(const nlohmann::json& arr, int idx)
{
    if (arr.is_array() && idx >= 0 && idx < static_cast<int>(arr.size()) && arr[idx].is_string())
        return arr[idx].get<std::string>();
    return "";
}

int MoonrakerPrinterAgent::safe_array_int(const nlohmann::json& arr, int idx)
{
    if (arr.is_array() && idx >= 0 && idx < static_cast<int>(arr.size()) && arr[idx].is_number())
        return arr[idx].get<int>();
    return 0;
}

std::string MoonrakerPrinterAgent::normalize_color_value(const std::string& color)
{
    std::string value = color;
    boost::trim(value);

    // Remove 0x or 0X prefix if present
    if (value.size() >= 2 && (value.rfind("0x", 0) == 0 || value.rfind("0X", 0) == 0)) {
        value = value.substr(2);
    }
    // Remove # prefix if present
    if (!value.empty() && value[0] == '#') {
        value = value.substr(1);
    }

    // Extract only hex digits
    std::string normalized;
    for (char c : value) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            normalized.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }

    // If 6 hex digits, add FF alpha
    if (normalized.size() == 6) {
        normalized += "FF";
    }

    // Validate length - return default if invalid
    if (normalized.size() != 8) {
        return "00000000";
    }

    return normalized;
}

bool MoonrakerPrinterAgent::fetch_lane_data(const std::string&           base_url,
                                            const std::string&           api_key,
                                            const std::function<bool()>& cancelled,
                                            nlohmann::json&              lane_data) const
{
    std::string error;
    unsigned    http_status = 0;
    if (get_json(join_url(base_url, "/server/database/item?namespace=lane_data"), api_key, cancelled, lane_data, error, &http_status)) {
        complete_afc_lane_data(base_url, api_key, cancelled, lane_data);
        return true;
    }
    lane_data = nullptr;
    // Moonraker's answer when nothing has written lanes
    if (http_status == 404) {
        return true;
    }
    BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_lane_data: Failed to fetch lane data: " << error;
    return false;
}

// Fetch filament info from moonraker database
bool MoonrakerPrinterAgent::fetch_moonraker_filament_data(std::vector<AmsTrayData>& trays, int& max_lane_index)
{
    nlohmann::json json;
    if (!fetch_lane_data(device_info.base_url, device_info.api_key, {}, json) || json.is_null()) {
        return false;
    }
    const auto* bundle = GUI::wxGetApp().preset_bundle;
    return parse_lane_data(json, bundle ? &bundle->filaments : nullptr, trays, max_lane_index);
}

bool MoonrakerPrinterAgent::parse_lane_data(const nlohmann::json&     json,
                                            const PresetCollection*   filaments,
                                            std::vector<AmsTrayData>& trays,
                                            int&                      max_lane_index)
{
    // Expected structure: { "result": { "namespace": "lane_data", "value": { "T0": {...}, ... } } }
    if (!json.contains("result") || !json["result"].contains("value") || !json["result"]["value"].is_object()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: Unexpected JSON structure or no lane_data found";
        return false;
    }

    // Parse response into AmsTrayData
    const auto& value = json["result"]["value"];
    trays.clear();
    max_lane_index = 0;

    for (const auto& [lane_key, lane_obj] : value.items()) {
        AmsTrayData tray;
        if (!MoonrakerFilamentDialect::read_lane_data_entry(lane_key, lane_obj, tray)) {
            continue;
        }
        const int lane_index = tray.slot_index;
        if (tray.tray_info_idx.empty() && filaments)
            tray.tray_info_idx = filaments->filament_id_by_type(tray.tray_type);
        if (tray.tray_info_idx.empty())
            tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);

        max_lane_index = std::max(max_lane_index, lane_index);
        trays.push_back(tray);
    }

    if (trays.empty()) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: No lanes found";
        return false;
    }

    return true;
}

// Fetch filament info from Happy Hare MMU
bool MoonrakerPrinterAgent::fetch_hh_filament_info(std::vector<AmsTrayData>& trays, int& max_lane_index)
{
    // Query Happy Hare MMU status
    std::string url = join_url(device_info.base_url, "/printer/objects/query?mmu");

    std::string response_body;
    bool success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!device_info.api_key.empty()) {
        http.header("X-Api-Key", device_info.api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Failed to fetch HH data: " << http_error;
        return false;
    }

    auto json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Invalid JSON response";
        return false;
    }

    // Expected structure: { "result": { "status": { "mmu": { ... } } } }
    if (!json.contains("result") || !json["result"].contains("status") ||
        !json["result"]["status"].contains("mmu") || !json["result"]["status"]["mmu"].is_object()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: No mmu object in response";
        return false;
    }

    const auto& mmu = json["result"]["status"]["mmu"];

    // Check if HH is installed (empty mmu object means HH not installed)
    if (mmu.empty()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Empty mmu object (HH not installed)";
        return false;
    }

    // Get num_gates
    if (!mmu.contains("num_gates") || !mmu["num_gates"].is_number()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: No num_gates field";
        return false;
    }

    int num_gates = mmu["num_gates"].get<int>();
    if (num_gates <= 0) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Invalid num_gates: " << num_gates;
        return false;
    }

    // Get arrays
    const auto& gate_status = mmu.contains("gate_status") ? mmu["gate_status"] : nlohmann::json::array();
    const auto& gate_material = mmu.contains("gate_material") ? mmu["gate_material"] : nlohmann::json::array();
    const auto& gate_color = mmu.contains("gate_color") ? mmu["gate_color"] : nlohmann::json::array();
    const auto& gate_temperature = mmu.contains("gate_temperature") ? mmu["gate_temperature"] : nlohmann::json::array();

    if (!gate_status.is_array() || !gate_material.is_array() ||
        !gate_color.is_array() || !gate_temperature.is_array()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_hh_filament_info: HH arrays not found or invalid type";
        return false;
    }

    // Parse gate data
    trays.clear();
    max_lane_index = 0;

    for (int gate_idx = 0; gate_idx < num_gates; ++gate_idx) {
        // Check gate_status: -1 = unknown, 0 = empty, 1 or 2 = available
        int status = safe_array_int(gate_status, gate_idx);
        if (status <= 0) {
            continue;  // Skip unknown or empty gates
        }

        // Extract gate data
        std::string material = safe_array_string(gate_material, gate_idx);
        std::string color = safe_array_string(gate_color, gate_idx);
        int nozzle_temp = safe_array_int(gate_temperature, gate_idx);

        // Skip if no material type (empty gate)
        if (material.empty()) {
            continue;
        }

        AmsTrayData tray;
        tray.slot_index = gate_idx;
        tray.slot         = gate_idx;
        tray.extruder_index = 0; // one nozzle behind every gate
        tray.virtual_tool = gate_idx;
        tray.tray_type = material;
        tray.tray_color = color;
        tray.nozzle_temp = nozzle_temp;
        tray.bed_temp = 0;  // HH doesn't provide bed temp in gate arrays
        tray.has_filament = true;

        auto* bundle = GUI::wxGetApp().preset_bundle;
        tray.tray_info_idx = bundle ? bundle->filaments.filament_id_by_type(tray.tray_type) : std::string();
        if (tray.tray_info_idx.empty())
            tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);

        max_lane_index = std::max(max_lane_index, gate_idx);
        trays.push_back(tray);
    }

    if (trays.empty()) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_hh_filament_info: No valid HH gates found";
        return false;
    }

    return true;
}

int MoonrakerPrinterAgent::handle_request(const std::string& dev_id, const std::string& json_str)
{
    auto json = nlohmann::json::parse(json_str, nullptr, false);
    if (json.is_discarded()) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Invalid JSON request";
        return BAMBU_NETWORK_ERR_INVALID_RESULT;
    }

    // Handle info commands
    if (json.contains("info") && json["info"].contains("command")) {
        const auto& command = json["info"]["command"];
        if (command.is_string() && command.get<std::string>() == "get_version") {
            return send_version_info(dev_id);
        }
    }

    // Handle system commands
    if (json.contains("system") && json["system"].contains("command")) {
        const auto& system  = json["system"];
        const auto& command = system["command"];
        if (command.is_string() && command.get<std::string>() == "get_access_code") {
            return send_access_code(dev_id);
        }
        // The Device tab switches chamber_light and then chamber_light2; only the first is a light here
        const auto text = [&](const char* key) {
            return system.contains(key) && system[key].is_string() ? system[key].get<std::string>() : std::string();
        };
        if (command.is_string() && command.get<std::string>() == "ledctrl" && text("led_node") == "chamber_light") {
            const std::string light = chamber_light();
            const std::string mode  = text("led_mode");
            const auto        space = light.find(' ');
            if (space == std::string::npos || (mode != "on" && mode != "off")) {
                return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
            }
            {
                std::lock_guard<std::recursive_mutex> lock(payload_mutex);
                if (!available_objects.empty() && available_objects.count(light) == 0) {
                    return ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE;
                }
            }
            const std::string name  = light.substr(space + 1);
            const std::string level = mode == "on" ? "1" : "0";
            if (light.compare(0, space, "output_pin") == 0) {
                send_gcode_async(dev_id, "SET_PIN PIN=" + name + " VALUE=" + level);
            } else {
                // Every channel, so an RGB LED lights too and the report, on while any channel is lit, matches
                send_gcode_async(dev_id, "SET_LED LED=" + name + " RED=" + level + " GREEN=" + level + " BLUE=" + level + " WHITE=" + level);
            }
            return BAMBU_NETWORK_SUCCESS;
        }
    }

    // Handle print commands
    if (json.contains("print") && json["print"].contains("command")) {
        const auto& command = json["print"]["command"];
        if (!command.is_string()) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: print command is not a string";
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        }

        const std::string cmd = command.get<std::string>();

        // Handle gcode_line command - this is how G-code commands are sent from OrcaSlicer
        if (cmd == "gcode_line") {
            if (!json["print"].contains("param") || !json["print"]["param"].is_string()) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: gcode_line missing param value, full json: " << json_str;
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }
            std::string gcode = json["print"]["param"].get<std::string>();

            // Extract sequence_id from request if present
            std::string sequence_id;
            if (json["print"].contains("sequence_id") && json["print"]["sequence_id"].is_string()) {
                sequence_id = json["print"]["sequence_id"].get<std::string>();
            }

            nlohmann::json response;
            response["print"]["command"] = "gcode_line";
            if (!sequence_id.empty()) {
                response["print"]["sequence_id"] = sequence_id;
            }
            response["print"]["param"] = gcode;

            send_gcode_async(dev_id, gcode, [this, dev_id, response](bool success) mutable {
                response["print"]["result"] = success ? "success" : "failed";
                dispatch_message(dev_id, response.dump());
            });
            return BAMBU_NETWORK_SUCCESS;
        }

        // Print control commands
        if (cmd == "pause") {
            return pause_print(dev_id);
        }
        if (cmd == "resume") {
            return resume_print(dev_id);
        }
        if (cmd == "stop") {
            return cancel_print(dev_id);
        }

        // Bed temperature - UI sends "temp" field
        if (cmd == "set_bed_temp") {
            if (json["print"].contains("temp") && json["print"]["temp"].is_number()) {
                int         temp  = json["print"]["temp"].get<int>();
                std::string gcode = "SET_HEATER_TEMPERATURE HEATER=heater_bed TARGET=" + std::to_string(temp);
                send_gcode_async(dev_id, gcode);
                return BAMBU_NETWORK_SUCCESS;
            }
        }

        // Filament box temperature - UI sends the "id" of the reported heater and "temp" fields
        if (cmd == "set_filament_box_temp") {
            const std::vector<DeviceHeater> heaters = filament_box_heaters();
            if (heaters.empty()) {
                return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
            }
            const auto& id = json["print"]["id"];
            if (!id.is_number_integer() || id.get<long long>() < 0 || id.get<long long>() >= static_cast<long long>(heaters.size())) {
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }
            return set_device_heater(dev_id, heaters[id.get<size_t>()], json["print"]["temp"]);
        }

        // Chamber temperature - UI sends "ctt_val" field
        if (cmd == "set_ctt") {
            return set_device_heater(dev_id, connected_chamber_heater(), json["print"]["ctt_val"]);
        }

        // Nozzle temperature - UI sends "target_temp" and "extruder_index" fields
        if (cmd == "set_nozzle_temp") {
            if (json["print"].contains("target_temp") && json["print"]["target_temp"].is_number()) {
                int temp         = json["print"]["target_temp"].get<int>();
                int extruder_idx = 0; // Default to main extruder
                if (json["print"].contains("extruder_index") && json["print"]["extruder_index"].is_number()) {
                    extruder_idx = json["print"]["extruder_index"].get<int>();
                }
                std::string heater = (extruder_idx == 0) ? "extruder" : "extruder" + std::to_string(extruder_idx);
                std::string gcode  = "SET_HEATER_TEMPERATURE HEATER=" + heater + " TARGET=" + std::to_string(temp);
                send_gcode_async(dev_id, gcode);
                return BAMBU_NETWORK_SUCCESS;
            }
        }

        // The toolhead selector: T<n> picks up the toolhead, which can take a toolchanger a while
        if (cmd == "select_extruder") {
            const auto& index = json["print"]["extruder_index"];
            if (!index.is_number_integer() || index.get<long long>() < 0 || index.get<long long>() >= MAX_TOOLHEADS) {
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }
            const int      toolhead = index.get<int>();
            const uint64_t request  = tool_select_tracker.start();
            // Reported as switching before the G-code can end, so the Device tab sees the switch start and end
            dispatch_status(dev_id);
            send_gcode_async(
                dev_id, "T" + std::to_string(toolhead),
                [this, dev_id, request](bool success) {
                    tool_select_tracker.finish(request, success);
                    dispatch_status(dev_id);
                },
                300);
            return BAMBU_NETWORK_SUCCESS;
        }

        if (cmd == "home") {
            send_gcode_async(dev_id, "G28");
            return BAMBU_NETWORK_SUCCESS;
        }

        // Speed level 1-4 as the Device tab sends it
        if (cmd == "print_speed" && json["print"].contains("param") && json["print"]["param"].is_string()) {
            const std::string param = json["print"]["param"].get<std::string>();
            int               level = 0;
            const auto        read  = std::from_chars(param.data(), param.data() + param.size(), level);
            const int percent = read.ec == std::errc() && read.ptr == param.data() + param.size() ? speed_percent_for_level(level) : 0;
            if (percent == 0) {
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }
            send_gcode_async(dev_id, "M220 S" + std::to_string(percent));
            return BAMBU_NETWORK_SUCCESS;
        }
    }

    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_device_heater(const std::string& dev_id, const DeviceHeater& heater, const nlohmann::json& temp)
{
    const auto space = heater.object.find(' ');
    if (space == std::string::npos) {
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    if (!temp.is_number_integer()) {
        return BAMBU_NETWORK_ERR_INVALID_RESULT;
    }
    if (const auto target = temp.get<long long>(); target != 0 && (target < std::max(heater.min_temp, 0) || target > heater.max_temp)) {
        return BAMBU_NETWORK_ERR_INVALID_RESULT;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        if (!available_objects.empty() && available_objects.count(heater.object) == 0) {
            return ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE;
        }
    }
    const std::string command = !heater.gcode.empty() ? heater.gcode : "SET_HEATER_TEMPERATURE HEATER=" + heater.object.substr(space + 1) + " TARGET=";
    send_gcode_async(dev_id, command + std::to_string(temp.get<int>()));
    return BAMBU_NETWORK_SUCCESS;
}

bool MoonrakerPrinterAgent::init_device_info(const std::string& dev_id, const std::string& dev_ip, const std::string& username, const std::string& password, bool use_ssl, const std::string& port)
{
    device_info         = MoonrakerDeviceInfo{};
    auto* preset_bundle = GUI::wxGetApp().preset_bundle;
    if (!preset_bundle) {
        return false;
    }

    device_info.dev_ip     = dev_ip;
    device_info.port       = port;
    device_info.api_key    = password;
    device_info.base_url   = normalize_base_url(use_ssl, dev_ip, port);
    device_info.use_ssl    = use_ssl;
    device_info.dev_id     = dev_id;
    device_info.version    = "";
    device_info.dev_name   = device_info.dev_id;

    init_device_model(dev_id, GUI::wxGetApp().app_config, *preset_bundle);
    return true;
}

void MoonrakerPrinterAgent::init_device_model(const std::string& dev_id, const AppConfig* app_config, PresetBundle& preset_bundle)
{
    auto& preset = preset_bundle.printers.get_edited_preset();
    device_info.model_name = preset.config.opt_string("printer_model");
    device_info.model_id = preset.get_printer_type(&preset_bundle);

    // A saved connection must not inherit an unrelated edited preset's identity.
    if (!app_config)
        return;
    const auto& machines = app_config->get_local_machines();
    const auto saved = machines.find(dev_id);
    if (saved == machines.end() || saved->second.printer_agent_id != get_agent_info().id)
        return;

    device_info.model_code = saved->second.model_code;
    const auto& printer_type = saved->second.printer_type;
    device_info.model_id = printer_type;
    device_info.model_name = printer_type;
    for (const auto& vendor : preset_bundle.vendors)
        for (const auto& model : vendor.second.models)
            if (!printer_type.empty() && (model.model_id == printer_type || model.name == printer_type)) {
                device_info.model_name = model.name;
                if (!model.model_id.empty()) device_info.model_id = model.model_id;
                return;
            }
}

bool MoonrakerPrinterAgent::get_json(const std::string&           url,
                                     const std::string&           api_key,
                                     const std::function<bool()>& cancelled,
                                     nlohmann::json&              json,
                                     std::string&                 error,
                                     unsigned*                    http_status) const
{
    std::string response_body;
    if (!fetch_body(url, api_key, response_body, error, cancelled, http_status)) {
        return false;
    }

    json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        error = "Invalid JSON response";
        return false;
    }
    return true;
}

bool MoonrakerPrinterAgent::fetch_device_info(const std::string&           base_url,
                                              const std::string&           api_key,
                                              MoonrakerDeviceInfo&         info,
                                              std::string&                 error,
                                              const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    if (!get_json(join_url(base_url, "/server/info"), api_key, cancelled, json, error)) {
        return false;
    }

    nlohmann::json result = json.contains("result") ? json["result"] : json;
    info.dev_name         = result.value("machine_name", result.value("hostname", ""));
    info.version          = result.value("moonraker_version", "");
    info.klippy_state     = result.value("klippy_state", "");

    return true;
}

bool MoonrakerPrinterAgent::query_printer_status(const std::string&           base_url,
                                                 const std::string&           api_key,
                                                 nlohmann::json&              status,
                                                 std::string&                 error,
                                                 const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    if (!get_json(join_url(base_url, "/printer/objects/query?print_stats&virtual_sdcard&extruder&heater_bed&fan"), api_key, cancelled, json,
                  error)) {
        return false;
    }

    if (!json.contains("result") || !json["result"].contains("status")) {
        error = "Unexpected JSON structure";
        return false;
    }

    status = json["result"]["status"];
    return true;
}

void MoonrakerPrinterAgent::send_gcode_async(const std::string& dev_id, const std::string& gcode,
                                             std::function<void(bool)> on_result, long timeout_max_s) const
{
    (void) dev_id;
    const std::string base_url = device_info.base_url;
    const std::string api_key  = device_info.api_key;
    if (on_result) {
        on_result = [this, guard = callback_guard, generation = connect_generation.load(), on_result = std::move(on_result)](bool success) {
            std::lock_guard<std::mutex> lock(guard->mutex);
            if (guard->alive && connect_generation.load() == generation) {
                on_result(success);
            }
        };
    }
    auto http = Http::post(join_url(base_url, "/printer/gcode/script"));
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(nlohmann::json{{"script", gcode}}.dump())
        .timeout_connect(5)
        .timeout_max(timeout_max_s)
        .on_complete([on_result](std::string body, unsigned status_code) {
            (void) body;
            const bool success = status_code == 200;
            if (!success) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: send_gcode failed: HTTP error " << status_code;
            }
            if (on_result) {
                on_result(success);
            }
        })
        .on_error([on_result](std::string body, std::string err, unsigned status_code) {
            (void) body;
            std::string error = err;
            if (status_code > 0) {
                error += " (HTTP " + std::to_string(status_code) + ")";
            }
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: send_gcode failed: " << error;
            if (on_result) {
                on_result(false);
            }
        })
        .perform();
}

bool MoonrakerPrinterAgent::send_gcode_sync(const std::string& dev_id, const std::string& gcode) const
{
    nlohmann::json payload;
    payload["script"]       = gcode;
    std::string payload_str = payload.dump();

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::post(join_url(device_info.base_url, "/printer/gcode/script"));
    if (!device_info.api_key.empty()) {
        http.header("X-Api-Key", device_info.api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(payload_str)
        .timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status_code) {
            if (status_code == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status_code);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status_code) {
            http_error = err;
            if (status_code > 0) {
                http_error += " (HTTP " + std::to_string(status_code) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: send_gcode failed: " << http_error;
        return false;
    }

    return true;
}

bool MoonrakerPrinterAgent::fetch_body(const std::string&           url,
                                       const std::string&           api_key,
                                       std::string&                 response_body,
                                       std::string&                 error,
                                       const std::function<bool()>& cancelled,
                                       unsigned*                    http_status) const
{
    bool        success = false;
    std::string http_error;
    unsigned    answer_status = 0;

    auto http = Http::get(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_progress(cancel_when(cancelled))
        .on_complete([&](std::string body, unsigned status) {
            answer_status = status;
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            answer_status = status;
            http_error    = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (http_status != nullptr)
        *http_status = answer_status;
    if (!success)
        error = http_error.empty() ? "Connection failed" : http_error;
    return success;
}

bool MoonrakerPrinterAgent::fetch_object_list(const std::string&     base_url,
                                              const std::string&     api_key,
                                              std::set<std::string>& objects,
                                              std::string&           error) const
{
    nlohmann::json json;
    // Gives up once the status stream, the only caller, stops
    if (!get_json(join_url(base_url, "/printer/objects/list"), api_key, [this] { return ws_stop.load(); }, json, error)) {
        return false;
    }

    nlohmann::json result = json.contains("result") ? json["result"] : json;
    if (!result.contains("objects") || !result["objects"].is_array()) {
        error = "Unexpected JSON structure";
        return false;
    }

    objects.clear();
    for (const auto& entry : result["objects"]) {
        if (entry.is_string()) {
            objects.insert(entry.get<std::string>());
        }
    }

    return !objects.empty();
}

int MoonrakerPrinterAgent::heater_min_target(const nlohmann::json& settings, const std::string& object)
{
    double lowest = 0;
    if (settings.is_object() && settings.contains(object) && settings[object].is_object()) {
        for (const char* option : {"min_temp", "target_min_temp"}) {
            if (settings[object].contains(option) && settings[object][option].is_number()) {
                lowest = std::max(lowest, settings[object][option].get<double>());
            }
        }
    }
    return static_cast<int>(std::ceil(lowest));
}

void MoonrakerPrinterAgent::refresh_chamber_min_temp(const std::string& base_url, const std::string& api_key)
{
    const std::string object   = chamber_heater().object;
    int               min_temp = 0;
    if (available_objects.count(object) != 0) {
        nlohmann::json json;
        std::string    error;
        // Gives up once the status stream, the only caller, stops
        if (get_json(join_url(base_url, "/printer/objects/query?configfile=settings"), api_key, [this] { return ws_stop.load(); }, json, error)) {
            const nlohmann::json::json_pointer settings("/result/status/configfile/settings");
            if (json.contains(settings)) {
                min_temp = heater_min_target(json[settings], object);
            }
        } else {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: the chamber heater's limits could not be read: " << error;
        }
    }
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    chamber_min_temp = min_temp;
}

MoonrakerPrinterAgent::DeviceHeater MoonrakerPrinterAgent::connected_chamber_heater() const
{
    DeviceHeater                          heater = chamber_heater();
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    heater.min_temp = chamber_min_temp;
    return heater;
}

bool MoonrakerPrinterAgent::fetch_has_free_storage(const std::string&           base_url,
                                                   const std::string&           api_key,
                                                   bool&                        has_free,
                                                   std::string&                 error,
                                                   const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    if (!get_json(join_url(base_url, "/server/files/directory?path=gcodes"), api_key, cancelled, json, error)) {
        return false;
    }

    const nlohmann::json& result = json.contains("result") ? json["result"] : json;
    if (!result.contains("disk_usage") || !result["disk_usage"].is_object() || !result["disk_usage"].contains("free") ||
        !result["disk_usage"]["free"].is_number()) {
        error = "No disk usage in the directory listing";
        return false;
    }

    has_free = result["disk_usage"]["free"].get<double>() > 0;
    return true;
}

void MoonrakerPrinterAgent::complete_afc_lane_data(const std::string&           base_url,
                                                   const std::string&           api_key,
                                                   const std::function<bool()>& cancelled,
                                                   nlohmann::json&              lane_data) const
{
    if (!lane_data.is_object() || !lane_data.contains("result") || !lane_data["result"].is_object() ||
        !lane_data["result"].contains("value"))
        return;
    nlohmann::json& lanes = lane_data["result"]["value"];
    if (!lanes.is_object() || lanes.empty() || MoonrakerFilamentDialect::lane_data_has_topology(lanes))
        return;
    std::string query;
    for (const auto& [name, lane] : lanes.items())
        query += (query.empty() ? "" : "&") + Http::url_encode("AFC_stepper " + name);
    nlohmann::json json;
    std::string    error;
    if (!get_json(join_url(base_url, "/printer/objects/query?" + query), api_key, cancelled, json, error)) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::complete_afc_lane_data: " << error;
        return;
    }
    if (json.contains("result") && json["result"].is_object() && json["result"].contains("status"))
        MoonrakerFilamentDialect::complete_lane_data(lanes, json["result"]["status"]);
}

bool MoonrakerPrinterAgent::fetch_tool_count(const std::string& base_url, const std::string& api_key, int& tool_count, std::string& error) const
{
    nlohmann::json json;
    if (!get_json(join_url(base_url, "/printer/gcode/help"), api_key, {}, json, error))
        return false;
    tool_count = MoonrakerFilamentDialect::tool_count_from_gcode_help(json.contains("result") ? json["result"] : json);
    return true;
}

int MoonrakerPrinterAgent::send_version_info(const std::string& dev_id)
{
    nlohmann::json payload;
    payload["info"]["command"] = "get_version";
    payload["info"]["result"]  = "success";
    payload["info"]["module"]  = nlohmann::json::array();

    nlohmann::json module;
    module["name"]         = "ota";
    module["sw_ver"]       = device_info.version;
    module["product_name"] = "Moonraker";
    payload["info"]["module"].push_back(module);

    dispatch_message(dev_id, payload.dump());
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::send_access_code(const std::string& dev_id)
{
    nlohmann::json payload;
    payload["system"]["command"]     = "get_access_code";
    payload["system"]["access_code"] = device_info.api_key;
    dispatch_message(dev_id, payload.dump());
    return BAMBU_NETWORK_SUCCESS;
}

void MoonrakerPrinterAgent::announce_printhost_device()
{
    OnMsgArrivedFn ssdp_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        ssdp_fn = on_ssdp_msg_fn;
        if (!ssdp_fn || device_info.dev_id.empty() || device_info.dev_ip.empty() || device_info.base_url.empty()) {
            return;
        }
        if (ssdp_announced_host == device_info.base_url && !ssdp_announced_id.empty()) {
            return;
        }
    }

    // Never asks the printer, since discovery runs on the GUI thread and an unreachable printer would freeze it
    const std::string dev_name = device_info.model_name.empty() ? "Moonraker Printer" : device_info.model_name;

    const std::string model_id = device_info.model_id;

    nlohmann::json payload;
    payload["dev_name"]     = dev_name;
    payload["dev_id"]       = device_info.dev_id;
    // With its port: the saved device record takes its dev_ip from here and the next connection
    // reads the port back from it, so a bare IP would mean port 80.
    payload["dev_ip"]       = Http::get_host_header_value(device_info.base_url);
    payload["dev_type"]     = model_id.empty() ? dev_name : model_id;
    payload["dev_signal"]   = "0";
    payload["connect_type"] = "lan";
    payload["bind_state"]   = "free";
    payload["sec_link"]     = "secure";
    payload["ssdp_version"] = "v1";

    ssdp_fn(payload.dump());

    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        ssdp_announced_host = device_info.base_url;
        ssdp_announced_id   = device_info.dev_id;

        // Set this as the selected machine if nothing is currently selected
        if (selected_machine.empty()) {
            selected_machine = device_info.dev_id;
        }
    }
}

void MoonrakerPrinterAgent::dispatch_local_connect(int state, const std::string& dev_id, const std::string& msg)
{
    OnLocalConnectedFn local_fn;
    QueueOnMainFn      queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        local_fn = on_local_connect_fn;
        queue_fn = queue_on_main_fn;
    }
    if (!local_fn) {
        return;
    }

    auto dispatch = [state, dev_id, msg, local_fn]() { local_fn(state, dev_id, msg); };
    if (queue_fn) {
        queue_fn(dispatch);
    } else {
        dispatch();
    }
}

void MoonrakerPrinterAgent::dispatch_printer_connected(const std::string& dev_id)
{
    OnPrinterConnectedFn connected_fn;
    QueueOnMainFn        queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        connected_fn = on_printer_connected_fn;
        queue_fn     = queue_on_main_fn;
    }
    if (!connected_fn) {
        return;
    }

    auto dispatch = [dev_id, connected_fn]() { connected_fn(dev_id); };
    if (queue_fn) {
        queue_fn(dispatch);
    } else {
        dispatch();
    }
}

void MoonrakerPrinterAgent::start_status_stream(const std::string& dev_id, const std::string& base_url, const std::string& api_key)
{
    stop_status_stream();
    if (base_url.empty()) {
        return;
    }

    std::lock_guard<std::mutex> lock(ws_abort_mutex);
    ws_stop.store(false);
    ws_thread = std::thread(
        [this, dev_id, base_url, api_key, timings = ws_timings]() { run_status_stream(dev_id, base_url, api_key, timings); });
}

void MoonrakerPrinterAgent::stop_status_stream()
{
    std::thread stopped;
    {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        ws_stop.store(true);
        if (ws_abort) {
            ws_abort();
        }
        // A callback on the stream thread can stop the stream, which then ends on its own and is joined later, outside connect_mutex
        if (ws_thread.get_id() != std::this_thread::get_id()) {
            stopped = std::move(ws_thread);
        }
    }
    if (stopped.joinable()) {
        stopped.join();
    }
}

void MoonrakerPrinterAgent::join_stopped_status_stream()
{
    std::thread stopped;
    {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        // A running stream belongs to a newer connection, so only one that is already stopping is joined
        if (ws_stop.load() && ws_thread.get_id() != std::this_thread::get_id()) {
            stopped = std::move(ws_thread);
        }
    }
    if (stopped.joinable()) {
        stopped.join();
    }
}

void MoonrakerPrinterAgent::run_status_stream(std::string dev_id, std::string base_url, std::string api_key, StatusStreamTimings timings)
{
    WsEndpoint endpoint;
    if (!parse_ws_endpoint(base_url, endpoint)) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: websocket endpoint invalid for base_url=" << base_url;
        return;
    }
    net::io_context       ioc;
    net::steady_timer     backoff{ioc};
    std::function<void()> abort_connection; // Set while a connection attempt runs
    const auto            run = [&](auto&& initiate) { return run_until_done(ioc, ws_stop, initiate); };

    // Registered under the lock stop_status_stream() takes, so a stop either finds this abort or has already set ws_stop
    {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        if (ws_stop.load()) {
            return;
        }
        ws_abort = [&] {
            net::post(ioc, [&] {
                backoff.cancel();
                if (abort_connection) {
                    abort_connection();
                }
            });
        };
    }
    const ScopeGuard clear_abort([this] {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        ws_abort = nullptr;
    });
    // Waited for here, so the thumbnail read never outlives the agent; it gives up once ws_stop is set
    const ScopeGuard wait_thumbnail([this] {
        if (job_thumbnail_task.valid()) {
            job_thumbnail_task.wait();
        }
    });

    // Reconnection logic
    ws_reconnect_requested.store(false); // Reset reconnect flag
    filaments_changed = false;           // A change left from the printer connected before
    int retry_count = 0;

    // Runs one connection over a plain or TLS stream, and returns whether it was lost rather than closed cleanly
    const auto run_connection = [&](auto& ws) {
        constexpr bool secure = !std::is_same_v<std::decay_t<decltype(ws.next_layer())>, beast::tcp_stream>;
        bool connection_lost = false; // Flag to distinguish clean shutdown from unexpected disconnect

        tcp::resolver                        resolver{ioc};
        beast::tcp_stream&                   stream = beast::get_lowest_layer(ws);
        net::steady_timer                    close_deadline{ioc};
        bool                                 closing          = false;
        bool                                 deadline_pending = false;
        auto                                 last_message     = std::chrono::steady_clock::now();
        // Sends a close frame if the websocket is open, and drops the socket when the printer has not answered within timings.close
        const auto close_politely = [&](websocket::close_code code) {
            if (!ws.is_open() || closing) {
                return;
            }
            closing          = true;
            deadline_pending = true;
            close_deadline.expires_after(timings.close);
            close_deadline.async_wait([&](beast::error_code ec) {
                deadline_pending = false;
                if (!ec) {
                    beast::error_code ignored;
                    stream.socket().close(ignored);
                }
            });
            ws.async_close(code, [&](beast::error_code) {
                closing = false;
                close_deadline.cancel();
            });
        };
        abort_connection = [&] {
            // Beast reports a closing websocket as not open, and dropping its socket would cut off the close frame
            if (closing) {
                return;
            }
            if (ws.is_open()) {
                close_politely(websocket::close_code::going_away);
            } else {
                beast::error_code ignored;
                stream.socket().close(ignored);
            }
        };
        const ScopeGuard clear_connection_abort([&] { abort_connection = nullptr; });

        try {
            const beast::error_code connect_ec =
                connect_until_done(ioc, stream, resolver.resolve(endpoint.host, endpoint.port), std::chrono::seconds(5), ws_stop);
            if (connect_ec) {
                throw beast::system_error{connect_ec};
            }
            // Clears the connect deadline, which would otherwise close the socket 5 s after connecting
            stream.expires_never();
            if constexpr (secure) {
                // Server name indication carries a host name only, never an address
                beast::error_code not_address;
                net::ip::make_address(endpoint.host, not_address);
                if (not_address && !SSL_set_tlsext_host_name(ws.next_layer().native_handle(), endpoint.host.c_str())) {
                    throw beast::system_error{beast::error_code(static_cast<int>(::ERR_get_error()), net::error::get_ssl_category())};
                }
                stream.expires_after(timings.handshake);
                if (const auto ec = run([&](auto&& handler) { ws.next_layer().async_handshake(ssl::stream_base::client, handler); })) {
                    throw beast::system_error{ec};
                }
                stream.expires_never();
            }

            websocket::stream_base::timeout timeouts{};
            timeouts.handshake_timeout = timings.handshake;
            timeouts.idle_timeout      = timings.idle;
            timeouts.keep_alive_pings  = true;
            ws.set_option(timeouts);
            // Beast pings on a fixed schedule, so the heartbeat also checks how long the printer has sent no message
            ws.control_callback([&](websocket::frame_type kind, beast::string_view) {
                if (kind == websocket::frame_type::pong && !closing &&
                    std::chrono::steady_clock::now() - last_message >= timings.heartbeat) {
                    send_heartbeat_if_due(dev_id, timings.heartbeat);
                }
            });
            ws.set_option(websocket::stream_base::decorator([&](websocket::request_type& req) {
                req.set(http::field::user_agent, "OrcaSlicer");
                if (!api_key.empty()) {
                    req.set("X-Api-Key", api_key);
                }
            }));

            std::string host_header = endpoint.host;
            if (!endpoint.port.empty() && endpoint.port != (secure ? "443" : "80")) {
                host_header += ":" + endpoint.port;
            }
            if (const auto ec = run([&](auto&& handler) { ws.async_handshake(host_header, endpoint.target, handler); })) {
                throw beast::system_error{ec};
            }
            ws.text(true);
            on_status_stream_connected();

            // Send client identification
            nlohmann::json identify;
            identify["jsonrpc"]               = "2.0";
            identify["method"]                = "server.connection.identify";
            identify["params"]["client_name"] = "OrcaSlicer";
            identify["params"]["version"]     = MoonrakerPrinterAgent_VERSION;
            identify["params"]["type"]        = "agent";
            identify["params"]["url"]         = "https://github.com/SoftFever/OrcaSlicer";
            identify["id"]                    = 0;
            const std::string identify_payload = identify.dump();
            if (const auto ec = run([&](auto&& handler) { ws.async_write(net::buffer(identify_payload), handler); })) {
                throw beast::system_error{ec};
            }

            std::set<std::string> subscribe_objects = {"print_stats", "virtual_sdcard"};
            std::set<std::string> available_objects;
            std::string           list_error;
            if (fetch_object_list(base_url, api_key, available_objects, list_error)) {
                {
                    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
                    this->available_objects = std::move(available_objects);
                }

                if (this->available_objects.count("heater_bed") != 0) {
                    subscribe_objects.insert("heater_bed");
                }
                if (this->available_objects.count("fan") != 0) {
                    subscribe_objects.insert("fan");
                }

                // Add toolhead for homing status
                if (this->available_objects.count("toolhead") != 0) {
                    subscribe_objects.insert("toolhead");
                }

                // Speed factor for the Device tab's speed level
                if (this->available_objects.count("gcode_move") != 0) {
                    subscribe_objects.insert("gcode_move");
                }
                if (const std::string light = chamber_light(); this->available_objects.count(light) != 0) {
                    subscribe_objects.insert(light);
                }
                if (const std::string sensor = find_chamber_sensor(this->available_objects, chamber_sensor()); !sensor.empty()) {
                    subscribe_objects.insert(sensor);
                }
                for (const std::string& name : filament_objects()) {
                    if (this->available_objects.count(name) != 0) {
                        subscribe_objects.insert(name);
                    }
                }
                std::vector<DeviceHeater> heaters = filament_box_heaters();
                heaters.push_back(chamber_heater());
                for (const DeviceHeater& heater : heaters) {
                    if (this->available_objects.count(heater.object) != 0) {
                        subscribe_objects.insert(heater.object);
                    }
                }

                // Add display_status for layer info (if available)
                if (this->available_objects.count("display_status") != 0) {
                    subscribe_objects.insert("display_status");
                }

                // Every extruder, so the report can follow the active one on a printer with several
                for (const auto& name : this->available_objects) {
                    if (name.rfind("extruder", 0) == 0) {
                        subscribe_objects.insert(name);
                    }
                }
            } else {
                subscribe_objects.insert("extruder");
                subscribe_objects.insert("heater_bed");
                subscribe_objects.insert("toolhead"); // Add toolhead as fallback
                subscribe_objects.insert("fan");      // Try to subscribe to fan as fallback
                // Klipper leaves out the objects it does not have
                const std::set<std::string> filaments = filament_objects();
                subscribe_objects.insert(filaments.begin(), filaments.end());
            }

            // Queried before the subscription, so the first status push already carries the storage state and the chamber's range
            if (!ws_stop.load()) {
                refresh_storage(base_url, api_key);
            }
            if (!ws_stop.load()) {
                refresh_chamber_min_temp(base_url, api_key);
            }
            auto last_storage_check = std::chrono::steady_clock::now();
            std::chrono::steady_clock::time_point next_filament_read{};

            nlohmann::json subscribe;
            subscribe["jsonrpc"]   = "2.0";
            subscribe["method"]    = "printer.objects.subscribe";
            nlohmann::json objects = nlohmann::json::object();
            for (const auto& name : subscribe_objects) {
                objects[name] = nullptr;
            }
            subscribe["params"]["objects"] = std::move(objects);
            subscribe["id"]                = 1;
            const std::string subscribe_payload = subscribe.dump();
            if (const auto ec = run([&](auto&& handler) { ws.async_write(net::buffer(subscribe_payload), handler); })) {
                throw beast::system_error{ec};
            }

            // Read loop
            while (!ws_stop.load()) {
                beast::flat_buffer buffer;
                const auto         ec = run([&](auto&& handler) { ws.async_read(buffer, handler); });
                if (ws_stop.load()) {
                    break;
                }
                if (ec == websocket::error::closed) {
                    connection_lost = true;
                    break;
                }
                if (ec) {
                    BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: websocket read error: " << ec.message();
                    connection_lost = true;
                    break;
                }
                last_message = std::chrono::steady_clock::now();
                // A message shows the printer is answering, so the next drop starts the backoff from reconnect_delay
                retry_count = 0;
                handle_ws_message(dev_id, beast::buffers_to_string(buffer.data()));
                follow_job_thumbnail(base_url, api_key);
                // A failed read is tried again with a later message, so the change is not lost
                if (filaments_changed && last_message >= next_filament_read) {
                    filaments_changed = !refresh_filaments_on_main(dev_id, base_url, api_key);
                    if (filaments_changed) {
                        next_filament_read = std::chrono::steady_clock::now() + timings.filament_retry;
                    }
                }
                for (nlohmann::json& request : take_ws_requests()) {
                    request["jsonrpc"]        = "2.0";
                    request["id"]             = next_jsonrpc_id++;
                    const std::string payload = request.dump();
                    if (const auto write_ec = run([&](auto&& handler) { ws.async_write(net::buffer(payload), handler); })) {
                        throw beast::system_error{write_ec};
                    }
                }
                // Check if handle_ws_message triggered reconnection request
                if (ws_reconnect_requested.exchange(false)) {
                    connection_lost = true;
                    break;
                }
                // Moonraker sends no free space updates, so they are re-read here; its proc stats arrive every second
                if (last_message - last_storage_check >= timings.storage_check && !ws_stop.load()) {
                    last_storage_check = last_message;
                    // Only a status the printer has reported is re-sent
                    if (refresh_storage(base_url, api_key) && ws_last_emit_ms.load() != 0) {
                        dispatch_status(dev_id);
                    }
                }
            }
        } catch (const std::exception& e) {
            if (!ws_stop.load()) {
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: websocket disconnected: " << e.what();
            }
            connection_lost = true;
        }

        close_politely(ws_stop.load() ? websocket::close_code::going_away : websocket::close_code::normal);
        ioc.restart();
        // Both handlers refer to this connection, so neither may be left queued for the next one
        while ((closing || deadline_pending) && ioc.run_one() != 0) {}
        return connection_lost;
    };

    while (!ws_stop.load()) {
        bool connection_lost = false;
        if (endpoint.secure) {
            // Unverified, like the agent's HTTP requests, so a printer's self-signed certificate is accepted
            ssl::context ctx{ssl::context::tls_client};
            ctx.set_verify_mode(ssl::verify_none);
            websocket::stream<beast::ssl_stream<beast::tcp_stream>> ws{ioc, ctx};
            connection_lost = run_connection(ws);
        } else {
            websocket::stream<beast::tcp_stream> ws{ioc};
            connection_lost = run_connection(ws);
        }

        // Exit loop on clean shutdown
        if (!connection_lost) {
            break;
        }

        // Check if we should stop reconnection attempts
        if (ws_stop.load()) {
            break;
        }

        // Exponential backoff before reconnection, capped at 32 times reconnect_delay so a printer that comes back is found again
        const auto delay = timings.reconnect_delay * (1 << std::min(retry_count, 5));
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: Reconnecting in " << delay.count() << "ms (attempt " << (retry_count + 1) << ")";
        backoff.expires_after(delay);
        run([&](auto&& handler) { backoff.async_wait(handler); });
        retry_count++;
    }
}

void MoonrakerPrinterAgent::handle_ws_message(const std::string& dev_id, const std::string& payload)
{
    auto json = nlohmann::json::parse(payload, nullptr, false);
    if (json.is_discarded()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Invalid WebSocket message JSON";
        return;
    }

    bool updated     = false;
    bool is_critical = false; // Track if this is a critical update that bypasses throttle
    // The subscription answer and every change of the filament objects re-read the trays, once the message is handled
    const auto apply_status = [&](const nlohmann::json& status) {
        update_status_cache(status);
        const std::set<std::string> filaments = filament_objects();
        if (std::any_of(filaments.begin(), filaments.end(), [&](const std::string& name) { return status.contains(name); })) {
            filaments_changed = true;
        }
    };

    // Check for subscription response (has "result.status") - initial subscription is critical
    if (json.contains("result") && json["result"].contains("status") && json["result"]["status"].is_object()) {
        apply_status(json["result"]["status"]);
        updated     = true;
        is_critical = true; // Initial subscription response - dispatch immediately
    }

    // Check for status update notifications
    if (json.contains("method") && json["method"].is_string()) {
        const std::string method = json["method"].get<std::string>();
        if (method == "notify_status_update" && json.contains("params") && json["params"].is_array() && !json["params"].empty() &&
            json["params"][0].is_object()) {
            apply_status(json["params"][0]);
            updated = true;
            // Note: is_critical stays false for regular status updates (telemetry)
        } else if (method == "notify_klippy_ready") {
            nlohmann::json updates;
            updates["print_stats"]["state"] = "standby";
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
        } else if (method == "notify_klippy_shutdown") {
            nlohmann::json updates;
            updates["print_stats"]["state"] = "error";
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
        }
        // Handle Klippy disconnect - update status and trigger reconnection
        else if (method == "notify_klippy_disconnected") {
            // Klippy disconnected - update status to reflect disconnect state
            nlohmann::json updates;
            updates["print_stats"]["state"] = "error";
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
            // Set flag to trigger reconnection after dispatching the status update
            ws_reconnect_requested.store(true);
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Klippy disconnected, triggering reconnection";
        }
    }

    // Check for print state changes (critical - always dispatch immediately)
    if (updated && !is_critical) {
        std::string current_state;
        {
            std::lock_guard<std::recursive_mutex> lock(payload_mutex);
            if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("state") &&
                status_cache["print_stats"]["state"].is_string()) {
                current_state = status_cache["print_stats"]["state"].get<std::string>();
            }
        }

        if (!current_state.empty() && current_state != last_print_state) {
            is_critical      = true;
            last_print_state = current_state;
        }
    }

    if (updated) {
        const auto now_ms           = steady_now_ms();
        const auto last_dispatch_ms = ws_last_dispatch_ms.load();

        // Dispatch if: critical change OR throttle interval elapsed
        const bool should_dispatch = is_critical || last_dispatch_ms == 0 || now_ms - last_dispatch_ms >= STATUS_UPDATE_INTERVAL_MS;

        if (should_dispatch) {
            nlohmann::json message;
            {
                std::lock_guard<std::recursive_mutex> lock(payload_mutex);
                message = build_print_payload_locked();
            }

            dispatch_message(dev_id, message.dump());
            ws_last_dispatch_ms.store(now_ms);
            ws_last_emit_ms.store(now_ms); // Also update heartbeat timer
        }
        // else: skip dispatch, cache is updated for next dispatch cycle
    }
}

void MoonrakerPrinterAgent::send_heartbeat_if_due(const std::string& dev_id, std::chrono::milliseconds interval)
{
    const auto now_ms  = steady_now_ms();
    const auto last_ms = ws_last_emit_ms.load();
    // Re-sends only a status the printer has reported at least once
    if (last_ms == 0 || now_ms - last_ms < static_cast<uint64_t>(interval.count())) {
        return;
    }
    dispatch_status(dev_id);
}

void MoonrakerPrinterAgent::dispatch_status(const std::string& dev_id)
{
    nlohmann::json message;
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        message = build_print_payload_locked();
    }
    dispatch_message(dev_id, message.dump());
    ws_last_emit_ms.store(steady_now_ms());
}

bool MoonrakerPrinterAgent::refresh_storage(const std::string& base_url, const std::string& api_key)
{
    // Printers that upload without answering the files API would log a 404 on every check
    if (!queries_free_space())
        return false;

    bool        has_free = false;
    std::string error;
    // Storage that could not be checked counts as unavailable
    // Gives up once the status stream, the caller, stops
    if (!fetch_has_free_storage(base_url, api_key, has_free, error, [this] { return ws_stop.load(); })) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: storage query failed: " << error;
    }
    return has_storage.exchange(has_free) != has_free;
}

void MoonrakerPrinterAgent::update_status_cache(const nlohmann::json& updates)
{
    if (!updates.is_object()) {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    if (!status_cache.is_object()) {
        status_cache = nlohmann::json::object();
    }

    for (const auto& item : updates.items()) {
        if (item.value().is_object()) {
            nlohmann::json& target = status_cache[item.key()];
            if (!target.is_object()) {
                target = nlohmann::json::object();
            }
            for (const auto& field : item.value().items()) {
                target[field.key()] = field.value();
            }
        } else {
            status_cache[item.key()] = item.value();
        }
    }
}

nlohmann::json MoonrakerPrinterAgent::build_print_payload_locked() const
{
    nlohmann::json payload = build_print_payload(status_cache, available_objects, has_storage.load() || !queries_free_space(), chamber_light(),
                                                 find_chamber_sensor(available_objects, chamber_sensor()), &tool_select_tracker,
                                                 job_estimated_time);
    payload["print"]["thumbnail_url"] = job_thumbnail_url;
    if (auto boxes = filament_box_report(status_cache, available_objects, filament_box_heaters()); !boxes.empty()) {
        payload["print"]["filament_box_heaters"] = std::move(boxes);
    }
    payload["print"].update(chamber_heater_report(status_cache, available_objects, connected_chamber_heater()));
    // Every push also sets the filament level display from home_flag bit 7, so it has to stay on here.
    if (reports_filament_level.load()) {
        payload["print"]["home_flag"] = payload["print"]["home_flag"].get<int>() | (1 << 7);
    }
    return payload;
}

// A temperature field of a cached Klipper heater in whole degrees, or empty while the printer does not have or report it
static std::optional<int> heater_degrees(const nlohmann::json&        status,
                                         const std::set<std::string>& objects,
                                         const std::string&           object,
                                         const char*                  field)
{
    if (!objects.empty() && objects.count(object) == 0) {
        return std::nullopt;
    }
    if (!status.contains(object) || !status[object].contains(field) || !status[object][field].is_number()) {
        return std::nullopt;
    }
    return static_cast<int>(std::lround(status[object][field].get<double>()));
}

nlohmann::json MoonrakerPrinterAgent::filament_box_report(const nlohmann::json&            status,
                                                          const std::set<std::string>&     objects,
                                                          const std::vector<DeviceHeater>& heaters)
{
    nlohmann::json report = nlohmann::json::array();
    for (size_t id = 0; id < heaters.size(); ++id) {
        const std::optional<int> temp   = heater_degrees(status, objects, heaters[id].object, "temperature");
        const std::optional<int> target = heater_degrees(status, objects, heaters[id].object, "target");
        if (temp && target) {
            report.push_back({{"id", id}, {"temp", *temp}, {"target", *target}, {"max", heaters[id].max_temp}});
        }
    }
    return report;
}

nlohmann::json MoonrakerPrinterAgent::chamber_heater_report(const nlohmann::json& status, const std::set<std::string>& objects, const DeviceHeater& heater)
{
    if (heater.object.empty()) {
        return nlohmann::json::object();
    }
    const std::optional<int> target = heater_degrees(status, objects, heater.object, "target");
    if (!target) {
        // Said, not left out: the Device tab keeps the last value of a capability that is not reported
        return {{"support_chamber_temp_edit", false}};
    }
    return {{"ctt", *target},
            {"support_chamber_temp_edit", true},
            {"support_chamber_temp_edit_range", nlohmann::json::array({heater.min_temp, heater.max_temp})}};
}

std::string MoonrakerPrinterAgent::thumbnail_url(const nlohmann::json& metadata, const std::string& base_url, const std::string& filename)
{
    const nlohmann::json& result = metadata.contains("result") ? metadata["result"] : metadata;
    if (!result.is_object() || !result.contains("thumbnails") || !result["thumbnails"].is_array()) {
        return {};
    }
    std::string best;
    long long   best_area = -1;
    for (const auto& thumb : result["thumbnails"]) {
        if (!thumb.is_object() || !thumb.contains("relative_path") || !thumb["relative_path"].is_string()) {
            continue;
        }
        const auto      size = [&](const char* key) { return thumb.contains(key) && thumb[key].is_number_integer() ? thumb[key].get<long long>() : 0LL; };
        const long long area = size("width") * size("height");
        if (area > best_area) {
            best_area = area;
            best      = thumb["relative_path"].get<std::string>();
        }
    }
    if (best.empty()) {
        return {};
    }
    // relative_path is relative to the folder of the file, inside the gcodes root
    const auto        slash  = filename.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string() : filename.substr(0, slash + 1);
    std::string       path   = "/server/files/gcodes/" + folder + best;
    std::string       encoded;
    for (const unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded += static_cast<char>(c);
        } else {
            encoded += (boost::format("%%%02X") % static_cast<int>(c)).str();
        }
    }
    const std::string base = !base_url.empty() && base_url.back() == '/' ? base_url.substr(0, base_url.size() - 1) : base_url;
    // The file's modification time, so a reprinted file of the same name does not show the cached thumbnail of the one before.
    // dump() writes the number in the C locale without losing precision.
    if (result.contains("modified") && result["modified"].is_number() && std::isfinite(result["modified"].get<double>())) {
        encoded += "?t=" + result["modified"].dump();
    }
    return base + encoded;
}

void MoonrakerPrinterAgent::follow_job_thumbnail(const std::string& base_url, const std::string& api_key)
{
    const auto  now = std::chrono::steady_clock::now();
    std::string filename;
    std::string state;
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        if (status_cache.contains("print_stats") && status_cache["print_stats"].is_object()) {
            const auto& stats = status_cache["print_stats"];
            if (stats.contains("filename") && stats["filename"].is_string()) {
                filename = stats["filename"].get<std::string>();
            }
            if (stats.contains("state") && stats["state"].is_string()) {
                state = stats["state"].get<std::string>();
            }
        }
    }
    // A new job can print a file sliced again under the same name, so its thumbnail is read again
    if (state == "printing" && job_thumbnail_state != "printing" && job_thumbnail_state != "paused") {
        job_thumbnail_new_job = true;
    }
    job_thumbnail_state = state;
    if (job_thumbnail_task.valid()) {
        if (job_thumbnail_task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        if (job_thumbnail_task.get()) {
            job_thumbnail_file = job_thumbnail_pending;
        } else {
            // Tried again a little later, not on every message the stream reads
            job_thumbnail_failed = job_thumbnail_pending;
            job_thumbnail_retry  = now + std::chrono::seconds(30);
        }
    }
    if (job_thumbnail_new_job) {
        job_thumbnail_new_job = false;
        job_thumbnail_file.clear();
        job_thumbnail_failed.clear();
        // The new job's file is read again; until then it has no estimate, not the one of the file before
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        job_estimated_time.reset();
    }
    if (filename == job_thumbnail_file || (filename == job_thumbnail_failed && now < job_thumbnail_retry)) {
        return;
    }
    if (filename.empty()) {
        job_thumbnail_file = filename;
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        job_thumbnail_url.clear();
        job_estimated_time.reset();
        return;
    }
    job_thumbnail_pending = filename;
    job_thumbnail_task    = std::async(std::launch::async,
                                       [this, base_url, filename, api_key] { return fetch_job_thumbnail(base_url, filename, api_key); });
}

void MoonrakerPrinterAgent::clear_job_thumbnail()
{
    job_thumbnail_task = {}; // the stream waited for it as it stopped
    job_thumbnail_pending.clear();
    job_thumbnail_state.clear();
    job_thumbnail_new_job = false;
    job_thumbnail_file.clear();
    job_thumbnail_failed.clear();
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    job_thumbnail_url.clear();
    job_estimated_time.reset();
}

bool MoonrakerPrinterAgent::fetch_job_thumbnail(const std::string& base_url, const std::string& filename, const std::string& api_key)
{
    // print_stats.filename is relative to the gcodes root, where the metadata and thumbnails are looked up
    std::string query;
    for (const unsigned char c : filename) {
        query += std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/' ? std::string(1, static_cast<char>(c)) :
                                                                                          (boost::format("%%%02X") % static_cast<int>(c)).str();
    }
    const std::string url  = join_url(base_url, "/server/files/metadata?filename=" + query);
    const auto        stop = [this] { return ws_stop.load(); };
    nlohmann::json    metadata;
    std::string       error;
    // Asked first without the API key: a printer that does not require one ignores whatever key is set, even a placeholder.
    // The Device tab loads the thumbnail without the key, so a printer that requires it shows none, but still has the estimate.
    const bool open = get_json(url, {}, stop, metadata, error);
    const bool read = open || (!api_key.empty() && get_json(url, api_key, stop, metadata, error));
    if (!read) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: no metadata for the printed file: " << error;
    }
    std::optional<double> estimated_time;
    if (read) {
        const nlohmann::json& result = metadata.contains("result") ? metadata["result"] : metadata;
        if (result.is_object() && result.contains("estimated_time") && result["estimated_time"].is_number()) {
            const double seconds = result["estimated_time"].get<double>();
            if (std::isfinite(seconds) && seconds > 0.0) {
                estimated_time = seconds;
            }
        }
    }
    const std::string thumbnail = open ? thumbnail_url(metadata, base_url, filename) : std::string();
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    job_thumbnail_url  = thumbnail;
    job_estimated_time = estimated_time;
    return read;
}

nlohmann::json MoonrakerPrinterAgent::pick_objects(const nlohmann::json&        status,
                                                   const std::set<std::string>& available,
                                                   const std::set<std::string>& names)
{
    nlohmann::json objects = nlohmann::json::object();
    for (const std::string& name : names) {
        if (status.is_object() && status.contains(name)) {
            objects[name] = status[name];
        } else if (available.count(name) != 0) {
            return nullptr;
        }
    }
    return objects.empty() ? nlohmann::json() : objects;
}

nlohmann::json MoonrakerPrinterAgent::cached_objects(const std::set<std::string>& names) const
{
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    return pick_objects(status_cache, available_objects, names);
}

bool MoonrakerPrinterAgent::refresh_filaments_on_main(const std::string& dev_id, const std::string& base_url, const std::string& api_key)
{
    QueueOnMainFn queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        queue_fn = queue_on_main_fn;
    }
    if (!queue_fn) {
        return true;
    }
    // Read here, so the UI thread never waits for the printer. A printer fed by AFC lists its lanes in lane_data, so
    // without an answer its toolheads' own trays must not replace them.
    nlohmann::json lane_data;
    if (!fetch_lane_data(base_url, api_key, [this] { return ws_stop.load(); }, lane_data) || ws_stop.load()) {
        return false;
    }
    // Only compared, never used: this agent may be gone when the task runs
    const IPrinterAgent* self = this;
    queue_fn([self, dev_id, lane_data = std::move(lane_data)] {
        NetworkAgent* agent   = GUI::wxGetApp().getAgent();
        const auto    printer = agent ? agent->get_printer_agent() : nullptr;
        if (printer && printer.get() == self) {
            // The agent may have connected to another printer since, which these lanes do not describe
            if (auto* moonraker = dynamic_cast<MoonrakerPrinterAgent*>(printer.get()); moonraker && moonraker->device_info.dev_id == dev_id) {
                moonraker->refresh_filament_info(lane_data);
            }
        }
    });
    return true;
}

int MoonrakerPrinterAgent::speed_percent_for_level(int level)
{
    // As Bambu printers: silent, standard, sport, ludicrous
    switch (level) {
    case 1: return 50;
    case 2: return 100;
    case 3: return 124;
    case 4: return 166;
    default: return 0;
    }
}

int MoonrakerPrinterAgent::speed_level_for_factor(double speed_factor)
{
    // The level whose percent is nearest the printer's factor; a tie goes to the level nearer standard
    const long percent = std::lround(speed_factor * 100.0);
    int        best    = 2;
    for (int level = 1; level <= 4; ++level) {
        if (std::labs(percent - speed_percent_for_level(level)) < std::labs(percent - speed_percent_for_level(best))) {
            best = level;
        }
    }
    return best;
}

uint64_t MoonrakerToolSelectTracker::start()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = true;
    m_failed  = false;
    return ++m_latest;
}

void MoonrakerToolSelectTracker::finish(uint64_t request, bool success)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (request != m_latest) {
        return;
    }
    m_running = false;
    m_failed  = !success;
}

DevExtderSwitchState MoonrakerToolSelectTracker::next_state()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running) {
        return ES_SWITCHING;
    }
    if (m_failed) {
        m_failed = false;
        return ES_SWITCHING_FAILED;
    }
    return ES_IDLE;
}

void MoonrakerToolSelectTracker::reset()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = false;
    m_failed  = false;
    ++m_latest;
}

std::vector<std::pair<int, const nlohmann::json*>> MoonrakerPrinterAgent::collect_extruder_status(const nlohmann::json& status)
{
    std::vector<std::pair<int, const nlohmann::json*>> found;
    if (!status.is_object()) {
        return found;
    }
    for (const auto& item : status.items()) {
        const std::string& name = item.key();
        if (!item.value().is_object() || name.rfind("extruder", 0) != 0) {
            continue;
        }
        const std::string digits = name.substr(8);
        // "extruder" is the first; "extruder_stepper ..." and the like are no toolheads
        if (!digits.empty() && (digits.size() > 2 || digits.front() == '0' ||
                                !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))) {
            continue;
        }
        const int index = digits.empty() ? 0 : std::stoi(digits);
        if (index < MAX_TOOLHEADS) {
            found.emplace_back(index, &item.value());
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return found;
}

nlohmann::json MoonrakerPrinterAgent::build_print_payload(const nlohmann::json&        status_cache,
                                                         const std::set<std::string>& available_objects,
                                                         bool                         storage,
                                                         const std::string&           chamber_light,
                                                         const std::string&           chamber_sensor,
                                                         MoonrakerToolSelectTracker*  tool_select,
                                                         std::optional<double>        estimated_time)
{
    nlohmann::json payload;
    payload["print"]["command"]            = "push_status";
    payload["print"]["msg"]                = 0;
    payload["print"]["support_mqtt_alive"] = true;

    std::string state = "IDLE";
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("state") &&
        status_cache["print_stats"]["state"].is_string()) {
        state = map_moonraker_state(status_cache["print_stats"]["state"].get<std::string>());
    }
    payload["print"]["gcode_state"] = state;

    // Map Moonraker state to Bambu stage numbers
    int mc_print_stage = 0;
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("state")) {
        std::string mr_state = status_cache["print_stats"]["state"].get<std::string>();
        if (mr_state == "printing")
            mc_print_stage = 1;
        else if (mr_state == "paused")
            mc_print_stage = 2;
        else if (mr_state == "complete")
            mc_print_stage = 3;
        else if (mr_state == "error")
            mc_print_stage = 4;
    }
    payload["print"]["mc_print_stage"] = mc_print_stage;

    // Leave mc_print_error_code and print_error at 0
    // UI expects numeric HMS codes - setting to 1 shows generic error dialog
    // Only set if real mapping from Moonraker error strings to HMS codes is defined
    payload["print"]["mc_print_error_code"] = 0;
    payload["print"]["print_error"]         = 0;

    // Map homed axes to bit field: X=bit0, Y=bit1, Z=bit2
    // WARNING: Apart from the storage state (and the filament level, set by build_print_payload_locked), this clears the support flags (bit 3+)
    // Bit 3 = 220V voltage, bit 4 = auto recovery, etc.
    // This is acceptable for Moonraker (no AMS, different feature set)
    // Every push sets the storage state twice, from "sdcard" and then from home_flag bits 8-9,
    // so both must report it or the send dialog blocks.
    payload["print"]["sdcard"] = storage;
    int home_flag = (storage ? DevStorage::HAS_SDCARD_NORMAL : DevStorage::NO_SDCARD) << 8;
    if (status_cache.contains("toolhead") && status_cache["toolhead"].contains("homed_axes")) {
        std::string homed = status_cache["toolhead"]["homed_axes"].get<std::string>();
        if (homed.find('X') != std::string::npos)
            home_flag |= 1; // bit 0
        if (homed.find('Y') != std::string::npos)
            home_flag |= 2; // bit 1
        if (homed.find('Z') != std::string::npos)
            home_flag |= 4; // bit 2
    }
    payload["print"]["home_flag"] = home_flag;

    // Moonraker doesn't provide temperature ranges via API - use hardcoded defaults
    payload["print"]["nozzle_temp_range"] = {100, 370}; // Typical Klipper range
    payload["print"]["bed_temp_range"]    = {0, 120};   // Typical bed range

    payload["print"]["support_send_to_sd"] = true;
    // Detect bed_leveling support from available objects (bed_mesh or probe)
    // Default to 0 (not supported) if neither object exists
    bool has_bed_leveling                    = (available_objects.count("bed_mesh") != 0 || available_objects.count("probe") != 0);
    payload["print"]["support_bed_leveling"] = has_bed_leveling ? 1 : 0;

    const nlohmann::json* extruder = nullptr;
    // The active extruder of a printer with several, else the first one
    std::string active_extruder = "extruder";
    if (status_cache.contains("toolhead") && status_cache["toolhead"].is_object() && status_cache["toolhead"].contains("extruder") &&
        status_cache["toolhead"]["extruder"].is_string() && !status_cache["toolhead"]["extruder"].get<std::string>().empty()) {
        active_extruder = status_cache["toolhead"]["extruder"].get<std::string>();
    }
    if (status_cache.contains(active_extruder) && status_cache[active_extruder].is_object()) {
        extruder = &status_cache[active_extruder];
    } else if (status_cache.contains("extruder") && status_cache["extruder"].is_object()) {
        extruder = &status_cache["extruder"];
    } else {
        for (const auto& item : status_cache.items()) {
            if (item.value().is_object() && item.key().rfind("extruder", 0) == 0) {
                extruder = &item.value();
                break;
            }
        }
    }

    if (extruder) {
        if (extruder->contains("temperature") && (*extruder)["temperature"].is_number()) {
            payload["print"]["nozzle_temper"] = (*extruder)["temperature"].get<float>();
        }
        if (extruder->contains("target") && (*extruder)["target"].is_number()) {
            payload["print"]["nozzle_target_temper"] = (*extruder)["target"].get<float>();
        }
    }

    // Every toolhead of a printer with several, for the Device tab's toolhead list and selector. The extruder system
    // keeps one extruder for these printers, so the send dialog maps filaments to a single pool as before.
    if (const auto toolheads = collect_extruder_status(status_cache); toolheads.size() >= 2) {
        const auto degrees = [](const nlohmann::json& object, const char* key) {
            return object.contains(key) && object[key].is_number() ? std::max(0L, std::lround(object[key].get<double>())) : 0L;
        };
        int            active = toolheads.front().first;
        nlohmann::json list   = nlohmann::json::array();
        for (const auto& [index, object] : toolheads) {
            if ((index == 0 ? std::string("extruder") : "extruder" + std::to_string(index)) == active_extruder) {
                active = index;
            }
            list.push_back({{"id", index}, {"temp", degrees(*object, "temperature")}, {"target", degrees(*object, "target")}});
        }
        auto& report = payload["print"]["toolheads"];
        report["list"]   = std::move(list);
        report["active"] = active;
        report["switch_state"] = tool_select ? static_cast<int>(tool_select->next_state()) : static_cast<int>(ES_IDLE);
    }

    if (status_cache.contains("heater_bed") && status_cache["heater_bed"].is_object()) {
        const auto& bed = status_cache["heater_bed"];
        if (bed.contains("temperature") && bed["temperature"].is_number()) {
            payload["print"]["bed_temper"] = bed["temperature"].get<float>();
        }
        if (bed.contains("target") && bed["target"].is_number()) {
            payload["print"]["bed_target_temper"] = bed["target"].get<float>();
        }
    }

    // Handle fan speed - only if Moonraker provides "fan" object (standard API)
    if (status_cache.contains("fan") && status_cache["fan"].is_object() && !status_cache["fan"].empty()) {
        const auto& fan = status_cache["fan"];
        if (fan.contains("speed") && fan["speed"].is_number()) {
            double speed = fan["speed"].get<double>();
            int    pwm   = 0;
            if (speed <= 1.0) {
                pwm = static_cast<int>(speed * 255.0 + 0.5);
            } else {
                pwm = static_cast<int>(speed + 0.5);
            }
            pwm                          = std::clamp(pwm, 0, 255);
            payload["print"]["fan_gear"] = pwm;
        } else if (fan.contains("power") && fan["power"].is_number()) {
            double power                 = fan["power"].get<double>();
            int    pwm                   = static_cast<int>(power * 255.0 + 0.5);
            pwm                          = std::clamp(pwm, 0, 255);
            payload["print"]["fan_gear"] = pwm;
        }
    }
    // If "fan" object doesn't exist, don't include fan_gear in payload

    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("filename") &&
        status_cache["print_stats"]["filename"].is_string()) {
        payload["print"]["subtask_name"] = status_cache["print_stats"]["filename"].get<std::string>();
    }

    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("filename")) {
        payload["print"]["gcode_file"] = status_cache["print_stats"]["filename"];
    }

    int mc_percent = -1;
    if (status_cache.contains("virtual_sdcard") && status_cache["virtual_sdcard"].contains("progress") &&
        status_cache["virtual_sdcard"]["progress"].is_number()) {
        const double progress = status_cache["virtual_sdcard"]["progress"].get<double>();
        if (progress >= 0.0) {
            mc_percent = std::clamp(static_cast<int>(progress * 100.0 + 0.5), 0, 100);
        }
    }
    if (mc_percent >= 0) {
        payload["print"]["mc_percent"] = mc_percent;
    }

    // Estimated from the slicer's estimate and display_status.progress, which M73 sets, when both are known; else from
    // the time spent printing and the file progress, as the web frontends do. total_duration less print_duration is
    // the time spent paused or preparing, not the time left. A purge counts as time spent printing while the file
    // progress stands still, which would make the time left climb, so the estimate is preferred.
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("print_duration") &&
        status_cache["print_stats"]["print_duration"].is_number() && status_cache.contains("virtual_sdcard") &&
        status_cache["virtual_sdcard"].contains("progress") && status_cache["virtual_sdcard"]["progress"].is_number()) {
        const double elapsed  = status_cache["print_stats"]["print_duration"].get<double>();
        const double progress = status_cache["virtual_sdcard"]["progress"].get<double>();
        // Not yet known, as while a new job heats up, is sent as -1: the Device tab shows N/A rather than the time
        // left of the job before, or "Almost complete"
        int remaining = -1;
        if (progress >= 1.0) {
            remaining = 0;
        } else if (elapsed > 0.0) {
            const nlohmann::json* display = status_cache.contains("display_status") && status_cache["display_status"].is_object() &&
                                                    status_cache["display_status"].contains("progress") &&
                                                    status_cache["display_status"]["progress"].is_number() ?
                                                &status_cache["display_status"]["progress"] :
                                                nullptr;
            const double disp_progress = display != nullptr ? display->get<double>() : -1.0;
            if (estimated_time && std::isfinite(*estimated_time) && *estimated_time > 0.0 && std::isfinite(disp_progress) &&
                disp_progress >= 0.0) {
                remaining = std::max(0, static_cast<int>(*estimated_time * (1.0 - std::clamp(disp_progress, 0.0, 1.0)) / 60.0));
            } else if (progress > 0.0) {
                remaining = std::max(0, static_cast<int>(elapsed * (1.0 - progress) / progress / 60.0));
            }
        }
        payload["print"]["mc_remaining_time"] = remaining;
    }

    // Layers as the slicer's SET_PRINT_STATS_INFO reports them; without a total the Device tab hides the layer count
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("info") && status_cache["print_stats"]["info"].is_object()) {
        const auto& info = status_cache["print_stats"]["info"];
        if (info.contains("total_layer") && info["total_layer"].is_number_integer()) {
            payload["print"]["total_layer_num"] = info["total_layer"].get<int>();
            payload["print"]["layer_num"] = info.contains("current_layer") && info["current_layer"].is_number_integer() ?
                                                info["current_layer"].get<int>() : 0;
        }
    }

    // Shown only for a printer that reports it
    if (!chamber_sensor.empty() && status_cache.contains(chamber_sensor) && status_cache[chamber_sensor].contains("temperature") &&
        status_cache[chamber_sensor]["temperature"].is_number()) {
        payload["print"]["chamber_temper"]               = status_cache[chamber_sensor]["temperature"].get<float>();
        payload["print"]["support_chamber_temp_display"] = true;
    }

    if (status_cache.contains("gcode_move") && status_cache["gcode_move"].contains("speed_factor") &&
        status_cache["gcode_move"]["speed_factor"].is_number()) {
        payload["print"]["spd_lvl"] = speed_level_for_factor(status_cache["gcode_move"]["speed_factor"].get<double>());
    }

    // Klipper reports an output pin's value, and an LED's colour per chain element as [r, g, b, w], each 0..1: on when any is lit
    if (!chamber_light.empty() && status_cache.contains(chamber_light)) {
        const auto& light = status_cache[chamber_light];
        bool        lit   = light.contains("value") && light["value"].is_number() && light["value"].get<double>() > 0.0;
        if (light.contains("color_data") && light["color_data"].is_array()) {
            for (const auto& element : light["color_data"]) {
                for (const auto& channel : element.is_array() ? element : nlohmann::json::array()) {
                    lit = lit || (channel.is_number() && channel.get<double>() > 0.0);
                }
            }
        }
        payload["print"]["lights_report"] = nlohmann::json::array({{{"node", "chamber_light"}, {"mode", lit ? "on" : "off"}}});
    }

    const auto now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    payload["t_utc"] = now_ms;

    return payload;
}

void MoonrakerPrinterAgent::dispatch_message(const std::string& dev_id, const std::string& payload)
{
    OnMessageFn   local_fn;
    OnMessageFn   cloud_fn;
    QueueOnMainFn queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        local_fn = on_local_message_fn;
        cloud_fn = on_message_fn;
        queue_fn = queue_on_main_fn;
    }

    if (!local_fn && !cloud_fn) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: dispatch_message - no message callback registered!";
        return;
    }

    auto dispatch = [dev_id, payload, local_fn, cloud_fn]() {
        if (local_fn) {
            local_fn(dev_id, payload);
            return;
        }
        if (cloud_fn) {
            cloud_fn(dev_id, payload);
        }
    };

    if (queue_fn) {
        queue_fn(dispatch);
    } else {
        dispatch();
    }
}

bool MoonrakerPrinterAgent::upload_gcode(const std::string& local_path,
                                         const std::string& filename,
                                         const std::string& directory,
                                         const std::string& base_url,
                                         const std::string& api_key,
                                         OnUpdateStatusFn   update_fn,
                                         WasCancelledFn     cancel_fn)
{
    namespace fs = boost::filesystem;

    // Validate file exists
    fs::path source_path(local_path);
    if (!fs::exists(source_path)) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: File does not exist: " << local_path;
        return false;
    }

    // Check file size
    std::uintmax_t file_size = fs::file_size(source_path);
    if (file_size > 1024 * 1024 * 1024) { // 1GB limit
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: File too large: " << file_size << " bytes";
        return false;
    }

    if (!valid_upload_directory(directory)) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Invalid upload directory";
        return false;
    }

    // Sanitize filename to prevent path traversal attacks
    std::string safe_filename = sanitize_filename(filename);

    bool        result = true;
    std::string http_error;

    // Use Http::form_add and Http::form_add_file
    auto http = Http::post(join_url(base_url, "/server/files/upload"));
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    if (!directory.empty())
        http.form_add("path", directory);
    http.form_add("root", "gcodes") // Upload to gcodes directory
        .form_add("print", "false") // Don't auto-start print
        .form_add_file("file", source_path.string(), safe_filename)
        .timeout_connect(5)
        .timeout_max(300) // 5 minutes for large files
        .on_complete([&](std::string body, unsigned status) {
            (void) status;
            // Do not start a possibly older file in the requested directory if the server ignored it.
            if (!directory.empty()) {
                const auto response = nlohmann::json::parse(body, nullptr, false);
                if (!response.contains("item") || !response["item"].contains("path") ||
                    response["item"]["path"] != directory + '/' + safe_filename) {
                    http_error = "Server did not confirm the requested upload path";
                    result = false;
                }
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Upload error: " << err << " HTTP " << status;
            http_error = err;
            result     = false;
        })
        .on_progress([&](Http::Progress progress, bool& cancel) {
            // Check for cancellation via WasCancelledFn
            if (cancel_fn && cancel_fn()) {
                cancel = true;
                result = false;
                return;
            }
            // Report progress via OnUpdateStatusFn
            if (update_fn && progress.ultotal > 0) {
                int percent = static_cast<int>((progress.ulnow * 100) / progress.ultotal);
                update_fn(PrintingStageUpload, percent, _u8L("Uploading..."));
            }
        })
        .perform_sync();

    if (!result) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Upload failed: " << http_error;
        return false;
    }

    return true;
}

int MoonrakerPrinterAgent::pause_print(const std::string& dev_id)
{
    send_gcode_async(dev_id, "PAUSE");
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::resume_print(const std::string& dev_id)
{
    send_gcode_async(dev_id, "RESUME");
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::cancel_print(const std::string& dev_id)
{
    send_gcode_async(dev_id, "CANCEL_PRINT");
    return BAMBU_NETWORK_SUCCESS;
}

bool MoonrakerPrinterAgent::send_jsonrpc_command(const std::string&    base_url,
                                                 const std::string&    api_key,
                                                 const nlohmann::json& request,
                                                 std::string&          response) const
{
    std::string request_str = request.dump();
    std::string url         = join_url(base_url, "/printer/print/start");

    bool        success = false;
    std::string http_error;

    auto http = Http::post(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(request_str)
        .timeout_connect(5)
        // Some firmware, like Qidi's, copies the file before starting the print and only answers afterwards
        .timeout_max(60)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response = body;
                success  = true;
            } else {
                http_error = "HTTP " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) { http_error = err; })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: JSON-RPC command failed: " << http_error;
    }

    return success;
}

void MoonrakerPrinterAgent::perform_connection_async(const std::string& dev_id, const std::string& base_url, const std::string& api_key, uint64_t generation)
{
    auto is_stale = [&]() { return generation != connect_generation.load(); };

    int         result = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
    std::string error_msg;

    // Early exit if a newer connection was started before we begin
    if (is_stale()) {
        return;
    }

    try {
        // Nothing else retries the connection, so retry with the status stream's backoff until superseded: the printer
        // may still be starting, and on macOS the first attempt has been seen refused while the app's Local Network
        // access is checked
        MoonrakerDeviceInfo fetched_info;
        for (int attempt = 0; !fetch_device_info(base_url, api_key, fetched_info, error_msg, is_stale); ++attempt) {
            if (is_stale()) {
                return;
            }
            const auto delay = ws_timings.reconnect_delay * (1 << std::min(attempt, 5));
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Failed to fetch server info: " << error_msg << ", retrying in "
                                       << delay.count() << "ms";
            // Short steps, so a disconnect or the destructor does not wait out the delay
            const auto step = std::chrono::milliseconds(50);
            for (auto waited = std::chrono::milliseconds(0); waited < delay && !is_stale(); waited += step) {
                std::this_thread::sleep_for(step);
            }
            if (is_stale()) {
                return;
            }
        }

        // Commit fetched info back to device_info under lock, only if still current
        {
            std::lock_guard<std::recursive_mutex> lock(connect_mutex);
            if (is_stale()) {
                return;
            }
            device_info.dev_name     = fetched_info.dev_name.empty() ? dev_id : fetched_info.dev_name;
            device_info.version      = fetched_info.version;
            device_info.klippy_state = fetched_info.klippy_state;
        }

// Orca todo: disable websocket for now, as we don't use MonitorPanel for Moonraker printers yet
#if 1
        // Query initial status
        nlohmann::json initial_status;
        if (query_printer_status(base_url, api_key, initial_status, error_msg, is_stale)) {
            // Under connect_mutex, so a superseded connection never writes into the next connection's cache
            std::lock_guard<std::recursive_mutex> lock(connect_mutex);
            if (is_stale()) {
                return;
            }
            update_status_cache(initial_status);
            BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: Initial status queried successfully";
        } else if (!is_stale()) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Initial status query failed: " << error_msg;
        }
        if (is_stale()) {
            return;
        }

        // Checks storage before the first report, so the Device tab does not show the storage as missing until the stream
        // checks it. ws_stop is still set here, so the query gives up on staleness instead.
        if (queries_free_space()) {
            bool        has_free = false;
            std::string storage_error;
            if (!fetch_has_free_storage(base_url, api_key, has_free, storage_error, is_stale) && !is_stale()) {
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: storage query failed: " << storage_error;
            }
            std::lock_guard<std::recursive_mutex> lock(connect_mutex);
            if (is_stale()) {
                return;
            }
            has_storage.store(has_free);
        }

        join_stopped_status_stream();
        // Holds connect_mutex across the staleness check and the start, so a disconnect during the queries above prevents the start
        {
            std::lock_guard<std::recursive_mutex> lock(connect_mutex);
            if (is_stale()) {
                return;
            }
            start_status_stream(dev_id, base_url, api_key);
        }
#endif

        // Success!
        result = BAMBU_NETWORK_SUCCESS;

    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Connection exception: " << e.what();
        error_msg = std::string("exception: ") + e.what();
        result    = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
    }

    if (result == BAMBU_NETWORK_SUCCESS) {
        {
            // Under connect_mutex, so a superseded connection never reports itself connected
            std::lock_guard<std::recursive_mutex> lock(connect_mutex);
            if (is_stale()) {
                return;
            }
            dispatch_local_connect(ConnectStatusOk, dev_id, "0");
            dispatch_printer_connected(dev_id);
            // The status queried above, so the Device tab leaves "Connecting" before the stream's first report
            bool has_status = false;
            {
                std::lock_guard<std::recursive_mutex> payload_lock(payload_mutex);
                has_status = status_cache.is_object() && !status_cache.empty();
            }
            if (has_status) {
                dispatch_status(dev_id);
            }
            BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: connect_printer completed - dev_id=" << dev_id;
        }
        // Read once connected, so a slow webcam list does not hold that up; the Device tab finds the camera with the next report
        std::vector<CameraInfo> found_cameras = fetch_cameras(base_url, api_key, is_stale);
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        if (!is_stale()) {
            set_cameras(std::move(found_cameras));
        }
    } else if (result != BAMBU_NETWORK_ERR_CANCELED) {
        // Orca todo: revist here, for now don't send error, this is set current MachineObject to null
        // dispatch_local_connect(ConnectStatusFailed, dev_id, error_msg);
    }
}

void MoonrakerPrinterAgent::set_cameras(std::vector<CameraInfo> found)
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    cameras               = std::move(found);
    selected_camera_index = 0;
    for (size_t i = 0; i < cameras.size(); ++i) {
        if (!selected_camera_uid.empty() && cameras[i].uid == selected_camera_uid) {
            selected_camera_index = static_cast<int>(i);
            break;
        }
    }
}

CameraStreamMode MoonrakerPrinterAgent::get_camera_stream_mode() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras.empty() ? CameraStreamMode::none : cameras[selected_camera_index].mode;
}

std::string MoonrakerPrinterAgent::get_camera_url() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras.empty() ? std::string() : cameras[selected_camera_index].url;
}

CameraOrientation MoonrakerPrinterAgent::get_camera_orientation() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras.empty() ? CameraOrientation{} : cameras[selected_camera_index].orientation;
}

std::vector<CameraInfo> MoonrakerPrinterAgent::get_cameras() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras;
}

int MoonrakerPrinterAgent::get_selected_camera_index() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return selected_camera_index;
}

bool MoonrakerPrinterAgent::select_camera(int index)
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    if (index < 0 || index >= static_cast<int>(cameras.size())) {
        return false;
    }
    const bool changed    = index != selected_camera_index;
    selected_camera_index = index;
    selected_camera_uid   = cameras[index].uid;
    return changed;
}

std::vector<CameraInfo> MoonrakerPrinterAgent::fetch_cameras(const std::string&           base_url,
                                                             const std::string&           api_key,
                                                             const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    std::string    error;
    if (!get_json(join_url(base_url, "/server/webcams/list"), api_key, cancelled, json, error)) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: no webcam list: " << error;
        return {};
    }
    return parse_webcams(json.contains("result") ? json["result"] : json, base_url);
}

std::vector<CameraInfo> MoonrakerPrinterAgent::parse_webcams(const nlohmann::json& webcams, const std::string& base_url)
{
    std::vector<CameraInfo> found;
    if (!webcams.is_object() || !webcams.contains("webcams") || !webcams["webcams"].is_array()) {
        return found;
    }
    // scheme://host[:port] of the base URL. Moonraker's own port serves no webcam: a relative URL is the web
    // frontend's, which nginx serves on the default port of the same scheme
    const auto        scheme_end = base_url.find("://");
    const auto        path_start = scheme_end == std::string::npos ? std::string::npos : base_url.find('/', scheme_end + 3);
    std::string       origin     = path_start == std::string::npos ? base_url : base_url.substr(0, path_start);
    if (boost::algorithm::ends_with(origin, ":7125")) {
        origin.erase(origin.size() - 5);
    }
    // The scheme of an absolute URL (RFC 3986: a letter, then letters, digits, "+", "-" or "."), else empty
    const auto scheme_of = [](const std::string& url) {
        const auto colon = url.find(':');
        if (colon == std::string::npos || colon == 0 || std::isalpha(static_cast<unsigned char>(url.front())) == 0 ||
            !std::all_of(url.begin(), url.begin() + colon,
                         [](unsigned char c) { return std::isalnum(c) != 0 || c == '+' || c == '-' || c == '.'; })) {
            return std::string();
        }
        return boost::algorithm::to_lower_copy(url.substr(0, colon));
    };
    // Absolute, or empty when the player cannot open its scheme, so a printer cannot hand it a file:// or similar URL
    const auto absolute = [&](std::string url) {
        boost::algorithm::trim(url);
        if (url.empty()) {
            return url;
        }
        if (const std::string scheme = scheme_of(url); !scheme.empty()) {
            return scheme == "http" || scheme == "https" || scheme == "rtsp" || scheme == "rtsps" ? url : std::string();
        }
        if (boost::algorithm::starts_with(url, "//")) {
            return scheme_end == std::string::npos ? std::string() : base_url.substr(0, scheme_end + 1) + url;
        }
        return url.front() == '/' ? origin + url : origin + "/" + url;
    };
    const auto text = [](const nlohmann::json& cam, const char* key) {
        return cam.contains(key) && cam[key].is_string() ? cam[key].get<std::string>() : std::string();
    };

    for (const auto& cam : webcams["webcams"]) {
        if (!cam.is_object() || (cam.contains("enabled") && cam["enabled"].is_boolean() && !cam["enabled"].get<bool>())) {
            continue;
        }
        const std::string service = boost::algorithm::to_lower_copy(text(cam, "service"));
        const std::string stream  = absolute(text(cam, "stream_url"));
        CameraOrientation orientation;
        orientation.flip_horizontal = cam.contains("flip_horizontal") && cam["flip_horizontal"].is_boolean() && cam["flip_horizontal"].get<bool>();
        orientation.flip_vertical   = cam.contains("flip_vertical") && cam["flip_vertical"].is_boolean() && cam["flip_vertical"].get<bool>();
        if (const int rotation = cam.contains("rotation") && cam["rotation"].is_number_integer() ? cam["rotation"].get<int>() : 0;
            rotation == 90 || rotation == 180 || rotation == 270) {
            orientation.rotation = rotation;
        }
        CameraInfo info;
        info.orientation = orientation;
        // The player opens MJPEG over HTTP and RTSP; WebRTC, HLS and the like fall back to the snapshot
        if (boost::algorithm::istarts_with(stream, "rtsp://") || boost::algorithm::istarts_with(stream, "rtsps://")) {
            info.mode = CameraStreamMode::rtsp;
            info.url  = stream;
        } else if (!stream.empty() && (service.empty() || boost::algorithm::starts_with(service, "mjpegstreamer"))) {
            info.mode = boost::algorithm::istarts_with(stream, "https://") ? CameraStreamMode::https : CameraStreamMode::http;
            info.url  = stream;
        } else if (const std::string snapshot = absolute(text(cam, "snapshot_url"));
                   boost::algorithm::istarts_with(snapshot, "http://") || boost::algorithm::istarts_with(snapshot, "https://")) {
            info.mode = CameraStreamMode::http_snapshot;
            info.url  = snapshot;
        } else {
            continue;
        }
        info.name = boost::algorithm::trim_copy(text(cam, "name"));
        info.uid  = boost::algorithm::trim_copy(text(cam, "uid"));
        if (info.uid.empty()) {
            info.uid = info.name.empty() ? "webcam-" + std::to_string(found.size() + 1) : info.name;
        }
        found.push_back(std::move(info));
    }
    return found;
}

std::string MoonrakerPrinterAgent::find_chamber_sensor(const std::set<std::string>& objects, const std::string& preferred)
{
    if (preferred.empty() || objects.count(preferred) != 0) {
        return preferred;
    }
    for (const std::string& object : objects) {
        const auto space = object.find(' ');
        if (space == std::string::npos) {
            continue;
        }
        const std::string type = object.substr(0, space);
        if ((type == "temperature_sensor" || type == "temperature_fan" || type == "heater_generic") &&
            boost::algorithm::icontains(object.substr(space + 1), "chamber")) {
            return object;
        }
    }
    return {};
}

bool MoonrakerPrinterAgent::is_numeric(const std::string& value)
{
    return !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string MoonrakerPrinterAgent::normalize_base_url(bool use_ssl, const std::string& host, const std::string& port)
{
    std::string value = use_ssl ? "https://" : "http://";
    value += host;
    value += port.empty() ? "" : (":" + port);
    return value;
}

std::string MoonrakerPrinterAgent::join_url(const std::string& base_url, const std::string& path) const
{
    if (base_url.empty()) {
        return "";
    }
    if (path.empty()) {
        return base_url;
    }
    if (base_url.back() == '/' && path.front() == '/') {
        return base_url.substr(0, base_url.size() - 1) + path;
    }
    if (base_url.back() != '/' && path.front() != '/') {
        return base_url + "/" + path;
    }
    return base_url + path;
}

// Sanitize filename to prevent path traversal attacks
// Extracts only the basename, removing any path components
std::string MoonrakerPrinterAgent::sanitize_filename(const std::string& filename)
{
    if (filename.empty()) {
        return "print.gcode";
    }
    // boost's Windows path parsing would also split at ':', which printer file names may contain
    const std::string basename = filename.substr(filename.find_last_of("/\\") + 1);
    if (basename.empty() || basename == "." || basename == "..") {
        return "print.gcode";
    }
    return basename;
}

} // namespace Slic3r
