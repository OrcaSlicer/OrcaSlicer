#include "ElegooCanvas.hpp"
#include "WebSocketClient.hpp"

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
#include <utility>
#include <vector>
#include <cstdint>

using json = nlohmann::json;

namespace Slic3r {

namespace {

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

} // namespace

bool ElegooCanvas::is_supported_model(const std::string& printer_model)
{
    static const std::string centauri_carbon = "Elegoo Centauri Carbon";
    if (printer_model.compare(0, centauri_carbon.size(), centauri_carbon) != 0)
        return false;
    // "Elegoo Centauri Carbon 2" is a different machine with its own protocol.
    return printer_model.find("Carbon 2") == std::string::npos;
}

std::string ElegooCanvas::slot_map_to_json(const std::vector<ElegooSlotMapItem>& items)
{
    if (items.empty())
        return {};
    json list = json::array();
    for (const ElegooSlotMapItem& item : items)
        list.push_back({{"t", item.t}, {"canvas_id", item.canvas_id}, {"tray_id", item.tray_id}});
    return list.dump();
}

std::string ElegooCanvas::build_canvas_request(const std::string& request_id, std::int64_t timestamp_ms)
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
bool ElegooCanvas::parse_canvas_status(const std::string&            response,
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

bool ElegooCanvas::query_canvas(const std::string&            ip,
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

} // namespace Slic3r
