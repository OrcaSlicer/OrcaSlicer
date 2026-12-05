#include "ElegooPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <exception>
#include <string>
#include <utility>
#include <vector>

using json = nlohmann::json;

namespace Slic3r {

namespace {

constexpr const char* ElegooPrinterAgent_VERSION = "0.1.0";
constexpr int         TRAYS_PER_CANVAS           = 4;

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

} // namespace Slic3r
