#include "ElegooPrinterAgent.hpp"
#include "CrealityPrintAgent.hpp"
#include "ElegooLink.hpp"
#include "Http.hpp"
#include "NetworkAgentFactory.hpp"
#include "PrintHost.hpp"
#include "bambu_networking.hpp"
#include "WebSocketClient.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using json = nlohmann::json;

namespace Slic3r {

namespace {

constexpr const char* ElegooPrinterAgent_VERSION = "0.1.0";
constexpr int         TRAYS_PER_CANVAS           = 4;
constexpr const char* ELEGOO_SDCP_PORT           = "3030";
constexpr const char* ELEGOO_SDCP_PATH           = "/websocket";
constexpr int         SDCP_CMD_CANVAS_STATUS     = 324;
constexpr auto        CANVAS_QUERY_TIMEOUT       = std::chrono::seconds(3);

// The printer sometimes reports a single space for an unknown brand or name.
std::string trimmed_string(const json& obj, const char* key)
{
    if (!obj.contains(key) || !obj[key].is_string())
        return {};
    std::string s = obj[key].get<std::string>();
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](unsigned char c) { return !std::isspace(c); }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [](unsigned char c) { return !std::isspace(c); }).base(), s.end());
    return s;
}

int int_value(const json& obj, const char* key)
{
    if (!obj.contains(key) || !obj[key].is_number())
        return 0;
    return static_cast<int>(obj[key].get<double>());
}

// Removes the G-code taken out of a .gcode.3mf once the print has been handed over.
struct TempGcode
{
    boost::filesystem::path path;
    ~TempGcode()
    {
        if (!path.empty()) {
            boost::system::error_code ec;
            boost::filesystem::remove(path, ec);
        }
    }
};

// The printer lists files by name: keep the project name, minus what can't be part of a file name.
std::string upload_file_name(std::string name, const std::string& fallback_path)
{
    if (name.empty())
        name = boost::filesystem::path(fallback_path).filename().string();
    for (const char* extension : {".3mf", ".gcode"})
        if (boost::iends_with(name, extension))
            name.erase(name.size() - std::string_view(extension).size());
    std::replace_if(name.begin(), name.end(), [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7F || std::string_view("\"#;*/\\").find(c) != std::string_view::npos;
    }, '_');
    name.erase(0, name.find_first_not_of(". "));
    if (name.empty())
        name = "print";
    return name + ".gcode";
}

} // namespace

ElegooPrinterAgent::ElegooPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

AgentInfo ElegooPrinterAgent::get_agent_info_static()
{
    return AgentInfo{ELEGOO_PRINTER_AGENT_ID, "Elegoo", ElegooPrinterAgent_VERSION,
                     "Elegoo Centauri Carbon agent (CANVAS filament sync and mapping)"};
}

int ElegooPrinterAgent::flat_slot_index(int canvas_id, int tray_id)
{
    return canvas_id * TRAYS_PER_CANVAS + tray_id;
}

bool ElegooPrinterAgent::is_supported_model(const std::string& printer_model)
{
    static const std::string centauri_carbon = "Elegoo Centauri Carbon";
    if (printer_model.compare(0, centauri_carbon.size(), centauri_carbon) != 0)
        return false;
    // "Elegoo Centauri Carbon 2" is a different machine with its own protocol.
    return printer_model.find("Carbon 2") == std::string::npos;
}

std::vector<ElegooSlotMapItem> ElegooPrinterAgent::build_slot_map(const std::string& ams_mapping2_json)
{
    std::vector<ElegooSlotMapItem> items;
    json                           mapping;
    try {
        mapping = json::parse(ams_mapping2_json);
    } catch (const std::exception&) {
        return items;
    }
    if (!mapping.is_array())
        return items;

    for (size_t filament = 0; filament < mapping.size(); ++filament) {
        const json& entry = mapping[filament];
        if (!entry.is_object())
            continue;
        const int unit = int_value(entry, "ams_id");
        const int tray = int_value(entry, "slot_id");
        // 254 and 255 are the external spool and "not mapped", not a CANVAS tray
        if (!entry.contains("ams_id") || !entry.contains("slot_id") || unit < 0 || unit > 15 || tray < 0 || tray >= TRAYS_PER_CANVAS)
            continue;
        items.push_back({static_cast<int>(filament), unit, tray});
    }
    return items;
}

std::string ElegooPrinterAgent::slot_map_to_json(const std::vector<ElegooSlotMapItem>& items)
{
    if (items.empty())
        return {};
    json list = json::array();
    for (const ElegooSlotMapItem& item : items)
        list.push_back({{"t", item.t}, {"canvas_id", item.canvas_id}, {"tray_id", item.tray_id}});
    return list.dump();
}

int ElegooPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    if (device_info.dev_ip.empty() || !is_supported_model(device_info.model_name))
        return MoonrakerPrinterAgent::start_local_print(std::move(params), update_fn, cancel_fn);

    if (update_fn)
        update_fn(PrintingStageCreate, 0, _u8L("Preparing..."));
    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    // The printer takes G-code, and the send dialog hands over the .gcode.3mf of the plate.
    const std::string& source = params.dst_file.empty() ? params.filename : params.dst_file;
    TempGcode          extracted;
    std::string        gcode_path = source;
    if (boost::iends_with(source, ".3mf")) {
        boost::system::error_code ec;
        extracted.path = boost::filesystem::temp_directory_path(ec) / boost::filesystem::unique_path("orca-upload-%%%%-%%%%-%%%%.gcode", ec);
        if (ec || !extract_3mf_plate_gcode(source, params.plate_index, extracted.path)) {
            BOOST_LOG_TRIVIAL(error) << "ElegooPrinterAgent: no G-code for plate " << params.plate_index << " in " << source;
            extracted.path.clear();
            return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
        }
        gcode_path = extracted.path.string();
    }
    if (!boost::filesystem::exists(gcode_path)) {
        BOOST_LOG_TRIVIAL(error) << "ElegooPrinterAgent: G-code file does not exist: " << gcode_path;
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    DynamicPrintConfig cfg;
    cfg.set_key_value("print_host", new ConfigOptionString("http://" + device_info.dev_ip));
    cfg.set_key_value("print_host_webui", new ConfigOptionString(""));
    cfg.set_key_value("printhost_cafile", new ConfigOptionString(""));
    cfg.set_key_value("printhost_port", new ConfigOptionString(""));
    cfg.set_key_value("printhost_apikey", new ConfigOptionString(device_info.api_key));
    cfg.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));
    cfg.set_key_value("printer_model", new ConfigOptionString(device_info.model_name));
    ElegooLink host(&cfg);

    // The values the send dialog of the Elegoo print host gives: bed type as the BedType number, switches as 0 / 1.
    PrintHostUpload upload;
    upload.source_path = gcode_path;
    upload.upload_path = upload_file_name(params.project_name, source);
    upload.post_action = PrintHostPostUploadAction::StartPrint;
    upload.extended_info["timeLapse"]         = params.task_record_timelapse ? "1" : "0";
    upload.extended_info["heatedBedLeveling"] = params.task_bed_leveling ? "1" : "0";
    upload.extended_info["bedType"]           = std::to_string(static_cast<int>(params.task_bed_type == bed_type_to_gcode_string(BedType::btPC) ? BedType::btPC : BedType::btPTE));
    upload.extended_info["slotMap"]           = slot_map_to_json(build_slot_map(params.ams_mapping2));

    bool        cancelled = false;
    std::string failure;
    if (update_fn)
        update_fn(PrintingStageUpload, 0, _u8L("Uploading G-code..."));
    const bool started = host.upload(
        std::move(upload),
        [&](Http::Progress progress, bool& cancel) {
            if (cancel_fn && cancel_fn()) {
                cancelled = true;
                cancel    = true;
                return;
            }
            if (!update_fn || progress.ultotal == 0)
                return;
            if (progress.ulnow >= progress.ultotal)
                update_fn(PrintingStageSending, 0, _u8L("Starting print..."));
            else
                update_fn(PrintingStageUpload, static_cast<int>(100 * progress.ulnow / progress.ultotal), _u8L("Uploading G-code..."));
        },
        [&](wxString error) { failure = error.ToStdString(); }, [](wxString, wxString) {});

    if (cancelled || (cancel_fn && cancel_fn() && !started))
        return BAMBU_NETWORK_ERR_CANCELED;
    if (!started) {
        BOOST_LOG_TRIVIAL(error) << "ElegooPrinterAgent: sending the print to " << device_info.dev_ip << " failed: " << failure;
        return BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, _u8L("Print started"));
    return BAMBU_NETWORK_SUCCESS;
}

std::string ElegooPrinterAgent::build_canvas_request(const std::string& request_id, std::int64_t timestamp_ms)
{
    json request;
    request["Id"]                  = "";
    request["Data"]["Cmd"]         = SDCP_CMD_CANVAS_STATUS;
    request["Data"]["Data"]        = json::object();
    request["Data"]["RequestID"]   = request_id;
    request["Data"]["MainboardID"] = "";
    request["Data"]["TimeStamp"]   = timestamp_ms;
    request["Data"]["From"]        = 1;
    request["Topic"]               = "";
    return request.dump();
}

// Answer to SDCP command 324:
//   { "Data": { "Cmd": 324, "Data": { "Ack": 0, "active_canvas_id": int,
//       "canvas_list": [ { "canvas_id": int, "connected": int,
//         "tray_list": [ { "tray_id": int, "brand": str, "filament_type": str,
//           "filament_name": str, "filament_color": "#RRGGBB",
//           "min_nozzle_temp": int, "max_nozzle_temp": int,
//           "status": int } ] } ] } } }
// A tray status is 0 when empty, 1 when pre-loaded and 2 when loaded.
bool ElegooPrinterAgent::parse_canvas_status(const std::string&            response,
                                             std::vector<ElegooCanvasTray>& trays,
                                             int&                           canvas_count,
                                             std::string&                   error)
{
    trays.clear();
    canvas_count = 0;

    if (response.empty()) {
        error = "empty response";
        return false;
    }

    json resp;
    try {
        resp = json::parse(response);
    } catch (const std::exception& e) {
        error = std::string("JSON parse error: ") + e.what();
        return false;
    }

    if (!resp.is_object() || !resp.contains("Data") || !resp["Data"].is_object() || !resp["Data"].contains("Data") ||
        !resp["Data"]["Data"].is_object()) {
        error = "invalid schema (missing Data.Data)";
        return false;
    }

    const json& data = resp["Data"]["Data"];
    if (!data.contains("Ack") || int_value(data, "Ack") != 0) {
        error = "printer refused the request (Ack " + std::to_string(int_value(data, "Ack")) + ")";
        return false;
    }

    if (!data.contains("canvas_list") || !data["canvas_list"].is_array())
        return true; // no CANVAS reported: not an error, there is just nothing to read

    for (const json& canvas : data["canvas_list"]) {
        if (!canvas.is_object() || int_value(canvas, "connected") == 0)
            continue;
        ++canvas_count;

        const int canvas_id = int_value(canvas, "canvas_id");
        if (!canvas.contains("tray_list") || !canvas["tray_list"].is_array())
            continue;

        for (const json& tray : canvas["tray_list"]) {
            if (!tray.is_object() || int_value(tray, "status") == 0)
                continue; // empty tray

            ElegooCanvasTray t;
            t.canvas_id       = canvas_id;
            t.tray_id         = int_value(tray, "tray_id");
            t.color_hex       = trimmed_string(tray, "filament_color");
            t.filament_type   = trimmed_string(tray, "filament_type");
            t.brand           = trimmed_string(tray, "brand");
            t.filament_name   = trimmed_string(tray, "filament_name");
            t.min_nozzle_temp = int_value(tray, "min_nozzle_temp");
            t.max_nozzle_temp = int_value(tray, "max_nozzle_temp");
            trays.push_back(std::move(t));
        }
    }
    return true;
}

bool ElegooPrinterAgent::query_canvas(const std::string&            ip,
                                      std::vector<ElegooCanvasTray>& trays,
                                      int&                           canvas_count,
                                      std::string&                   error)
{
    std::string response;
    try {
        const auto deadline  = std::chrono::steady_clock::now() + CANVAS_QUERY_TIMEOUT;
        const auto remaining = [&] {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            return static_cast<int>(std::max<std::int64_t>(1, left.count()));
        };
        const std::string request_id = boost::uuids::to_string(boost::uuids::random_generator()());
        const auto        now_ms     = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());

        WebSocketClient client;
        client.connect(ip, ELEGOO_SDCP_PORT, ELEGOO_SDCP_PATH, remaining());
        client.send(build_canvas_request(request_id, now_ms.count()));
        while (std::chrono::steady_clock::now() < deadline) {
            std::string message = client.receive(remaining());
            try {
                const json parsed = json::parse(message);
                if (parsed.contains("Data") && parsed["Data"].is_object() && int_value(parsed["Data"], "Cmd") == SDCP_CMD_CANVAS_STATUS) {
                    response = std::move(message);
                    break;
                }
            } catch (const std::exception&) {
                // not a message we can use, keep waiting for ours
            }
        }
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }

    if (response.empty()) {
        error = "no answer within the time limit";
        return false;
    }
    return parse_canvas_status(response, trays, canvas_count, error);
}

bool ElegooPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    if (device_info.dev_ip.empty() || !is_supported_model(device_info.model_name)) {
        BOOST_LOG_TRIVIAL(info) << "ElegooPrinterAgent::fetch_filament_info: not a Centauri Carbon, deferring to base agent";
        return MoonrakerPrinterAgent::fetch_filament_info(std::move(dev_id));
    }

    std::vector<ElegooCanvasTray> canvas_trays;
    int                           canvas_count = 0;
    std::string                   error;
    if (!query_canvas(device_info.dev_ip, canvas_trays, canvas_count, error)) {
        BOOST_LOG_TRIVIAL(warning) << "ElegooPrinterAgent: CANVAS query to " << device_info.dev_ip << " failed (" << error << ")";
        return false;
    }
    if (canvas_count == 0) {
        BOOST_LOG_TRIVIAL(info) << "ElegooPrinterAgent: no CANVAS connected, deferring to base agent";
        return MoonrakerPrinterAgent::fetch_filament_info(std::move(dev_id));
    }

    // The panel lists units from 0, so a unit that is not connected still takes its place.
    int unit_count = canvas_count;
    for (const ElegooCanvasTray& t : canvas_trays)
        unit_count = std::max(unit_count, t.canvas_id + 1);

    const auto*              bundle = GUI::wxGetApp().preset_bundle;
    std::vector<AmsTrayData> trays;
    for (int slot = 0; slot < unit_count * TRAYS_PER_CANVAS; ++slot) {
        AmsTrayData tray;
        tray.slot_index = slot;
        for (const ElegooCanvasTray& t : canvas_trays) {
            if (flat_slot_index(t.canvas_id, t.tray_id) != slot)
                continue;
            tray.has_filament = true;
            tray.tray_type    = CrealityPrintAgent::normalize_filament_type(t.filament_type);
            tray.tray_color   = t.color_hex;
            tray.nozzle_temp  = t.max_nozzle_temp;
            if (bundle)
                tray.tray_info_idx = CrealityPrintAgent::match_filament_preset(bundle->filaments, t.brand, t.filament_name, tray.tray_type);
            break;
        }
        trays.push_back(std::move(tray));
    }

    BOOST_LOG_TRIVIAL(info) << "ElegooPrinterAgent: " << canvas_trays.size() << " CANVAS tray(s) read from " << device_info.dev_ip;
    build_ams_payload(unit_count, unit_count * TRAYS_PER_CANVAS - 1, trays);
    return true;
}

} // namespace Slic3r
