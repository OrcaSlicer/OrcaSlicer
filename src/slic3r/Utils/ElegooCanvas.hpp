#pragma once

#include "ElegooFeedMapping.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <cctype>
#include <utility>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace Slic3r {
#ifndef L
// Errors keep their untranslated catalog text; the display site translates
// them. L() only marks that text for extraction, without a GUI dependency.
inline const char* L(const char* text) { return text; }
#endif
struct ElegooSyncTarget {
    int plate;
    std::string setup, connection;
    bool operator==(const ElegooSyncTarget& other) const {
        return plate == other.plate && setup == other.setup && connection == other.connection;
    }
};
inline bool elegoo_canvas_serial_valid(const std::string& serial) {
    return !serial.empty() && serial.size() <= 128 && serial.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos;
}
// One-shot session for a read-only request or the explicit print start. The
// transport owns deadlines and cancellation; protocol decisions below are also
// exercised with socket-free packet fixtures.
class ElegooCanvasTransport {
public:
    virtual ~ElegooCanvasTransport() = default;
    virtual void send(uint8_t header, const std::vector<uint8_t>& body) = 0;
    virtual std::pair<uint8_t, std::vector<uint8_t>> receive() = 0;
    // Called once, just before a printer command is sent. From then on only the
    // deadline ends the exchange, so a late cancel cannot hide its outcome.
    virtual void commit() {}
    // Change the diagnostic, never extend the transport's absolute deadline.
    void set_timeout_message(const char* message) { m_timeout_message = message; }
    const char* timeout_message() const { return m_timeout_message; }
private:
    const char* m_timeout_message = L("The printer didn't respond while confirming the connection.");
};
std::string make_elegoo_client_id();
inline bool elegoo_mqtt_number_matches(const nlohmann::json& value, int expected)
{
    return (value.is_number_integer() && value == expected) || (value.is_string() && value == std::to_string(expected));
}
inline void elegoo_mqtt_string(std::vector<uint8_t>& bytes, const std::string& value)
{
    if (value.size() > 65535) throw std::runtime_error(L("Invalid printer connection details."));
    bytes.push_back(uint8_t(value.size() >> 8)); bytes.push_back(uint8_t(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}
inline std::vector<ElegooCanvasSlot> parse_elegoo_canvas(const nlohmann::json& result, bool require_loaded = false)
{
    if (!result.is_object() || !result.contains("error_code") || !result["error_code"].is_number_integer() || result["error_code"] != 0 || !result.contains("canvas_info") ||
        !result["canvas_info"].is_object()) throw std::runtime_error(L("The printer did not report CANVAS filaments."));
    const auto& info = result["canvas_info"];
    if (!info.contains("canvas_list") || !info["canvas_list"].is_array() || info["canvas_list"].size() > 16)
        throw std::runtime_error(L("The printer sent an unsupported CANVAS reply."));
    std::vector<ElegooCanvasSlot> slots;
    std::set<std::pair<unsigned, unsigned>> seen;
    for (const auto& unit : info["canvas_list"]) {
        if (!unit.is_object() || !unit.contains("connected") || (unit["connected"] != 1 && unit["connected"] != true)) continue;
        if (!unit.contains("canvas_id") || !unit["canvas_id"].is_number_integer() || unit["canvas_id"] < 0 || unit["canvas_id"] > 255 ||
            !unit.contains("tray_list") || !unit["tray_list"].is_array() || unit["tray_list"].size() > 16)
            throw std::runtime_error(L("The printer sent an unsupported CANVAS reply."));
        const auto canvas = unit["canvas_id"].get<unsigned>();
        for (const auto& slot : unit["tray_list"]) {
            if (!slot.is_object() || !slot.contains("tray_id") || !slot["tray_id"].is_number_integer() || slot["tray_id"] < 0 || slot["tray_id"] > 255)
                throw std::runtime_error(L("The printer sent an unsupported CANVAS reply."));
            const auto tray = slot["tray_id"].get<unsigned>();
            if (!seen.insert({canvas, tray}).second) throw std::runtime_error(L("The printer reported duplicate filament slots."));
            if (require_loaded && (!slot.contains("status") || !slot["status"].is_number_integer() ||
                (slot["status"] != 1 && slot["status"] != 2) || tray >= 4)) continue;
            // Empty trays are not unknown spools and need no user decision.
            if (slot.contains("status") && slot["status"].is_number_integer() && slot["status"] == 0) continue;
            std::string material, color;
            if (slot.contains("filament_type") && slot["filament_type"].is_string()) material = slot["filament_type"].get<std::string>();
            if (material.size() > 64 || std::any_of(material.begin(), material.end(), [](unsigned char c) { return c < 32; })) material.clear();
            if (slot.contains("filament_color") && slot["filament_color"].is_string()) color = slot["filament_color"].get<std::string>();
            // Match the vendor panel's support for CANVAS 0xRRGGBB colors.
            if (color.size() >= 2 && color[0] == '0' && (color[1] == 'x' || color[1] == 'X')) color.erase(0, 2);
            else if (!color.empty() && color.front() == '#') color.erase(0, 1);
            if (color.size() != 6 || color.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) color.clear();
            else color.insert(0, "#");
            if (slot.contains("status") && (!slot["status"].is_number_integer() ||
                (slot["status"] != 1 && slot["status"] != 2))) { material.clear(); color.clear(); }
            std::string spool_details;
            if (require_loaded) {
                auto details = nlohmann::json::object();
                for (const auto* field : {"brand", "filament_code", "filament_name", "min_nozzle_temp", "max_nozzle_temp", "from", "rfid"})
                    if (slot.contains(field)) details[field] = slot[field];
                if (!details.empty()) spool_details = details.dump();
            }
            slots.push_back({canvas, tray, material, color, std::move(spool_details)});
        }
    }
    return slots;
}
// A registered request sequence for one fresh client, shared by the CANVAS read
// and the print start. The printer's identity is verified before any other
// request; only non-retained replies on this client's response topic with the
// request's id count.
class ElegooMqttSession {
public:
    ElegooMqttSession(ElegooCanvasTransport& io, const std::string& serial, const std::string& secret, const std::string& client)
        : m_io(io), m_base("elegoo/" + serial + "/"), m_request(m_base + client + "/api_request"), m_response(m_base + client + "/api_response")
    {
        if (!elegoo_canvas_serial_valid(serial) ||
            client.empty() || client.size() > 128 || secret.size() > 256)
            throw std::runtime_error(L("Check this printer's serial number and LAN access code."));
        const auto registration_id = client + "_req";
        const auto registration = m_base + registration_id + "/register_response";
        std::vector<uint8_t> connect;
        elegoo_mqtt_string(connect, "MQTT");
        connect.insert(connect.end(), {4, 194, 0, 20});
        elegoo_mqtt_string(connect, client); elegoo_mqtt_string(connect, "elegoo"); elegoo_mqtt_string(connect, secret);
        io.set_timeout_message(L("The printer didn't respond while confirming the connection."));
        io.send(16, connect); std::fill(connect.begin(), connect.end(), 0);
        auto ack = io.receive();
        if (ack.first == 32 && ack.second.size() == 2 && (ack.second[1] == 4 || ack.second[1] == 5))
            throw std::runtime_error(L("The printer rejected the LAN access code. Check its LAN-only settings."));
        if (ack.first != 32 || ack.second != std::vector<uint8_t>({0, 0})) throw std::runtime_error(L("The printer refused the connection."));
        std::vector<uint8_t> subscribe{0, 1};
        for (const auto& topic : {m_response, registration}) { elegoo_mqtt_string(subscribe, topic); subscribe.push_back(1); }
        io.set_timeout_message(L("The printer didn't respond while setting up the connection."));
        io.send(130, subscribe);
        // SUBACK may be interleaved with notifications. No retained messages are
        // accepted as a fresh registration, identity, status or material snapshot.
        bool subscribed = false;
        for (int i = 0; i < 64 && !subscribed; ++i) {
            auto packet = io.receive();
            if (packet.first == 144) {
                // A broker may grant a lower QoS than requested.
                if (packet.second.size() != 4 || packet.second[0] != 0 || packet.second[1] != 1 ||
                    packet.second[2] > 1 || packet.second[3] > 1)
                    throw std::runtime_error(L("The printer refused the connection."));
                subscribed = true;
            }
        }
        if (!subscribed) throw std::runtime_error(io.timeout_message());
        io.set_timeout_message(L("The printer didn't respond while approving the connection."));
        publish(m_base + "api_register", {{"client_id", client}, {"request_id", registration_id}});
        bool registered = false;
        while (!registered || !m_acknowledged) {
            const auto message = next();
            if (message.first != registration) continue;
            const auto error = message.second.value("error", std::string());
            if (message.second.value("client_id", std::string()) != client || (error != "ok" && error != "already registered"))
                throw std::runtime_error(L("The printer did not approve the connection. Close other printer apps and try again."));
            registered = true;
        }
        const auto result = request(1, 1001)["result"];
        if (!result.contains("error_code") || !result["error_code"].is_number_integer() || result["error_code"] != 0 || result.value("sn", std::string()) != serial ||
            (result.value("machine_model", std::string()) != "Centauri Carbon 2" &&
             result.value("machine_model", std::string()) != "Elegoo Centauri Carbon 2" &&
             result.value("machine_model", std::string()) != "Centauri Carbon 2 Combo"))
            throw std::runtime_error(L("Printer identity changed or details are unavailable. Check its address."));
    }
    // Publishes one request and returns its reply, whose "result" is an object.
    nlohmann::json request(int id, int method, const nlohmann::json& params = nlohmann::json::object())
    {
        switch (method) {
        case 1001: m_io.set_timeout_message(L("The printer didn't respond while checking its identity.")); break;
        case 1002: m_io.set_timeout_message(L("The printer didn't respond while checking its status.")); break;
        case 2005: m_io.set_timeout_message(L("The printer didn't respond while reading loaded filaments.")); break;
        default: m_io.set_timeout_message(L("The printer didn't confirm that the print started. Check the printer before sending it again.")); break;
        }
        publish(m_request, {{"id", id}, {"method", method}, {"params", params}});
        nlohmann::json reply;
        // Setup and reads wait for both replies. The terminal 1020 response
        // already proves the printer received the command, including a refusal
        // when the broker PUBACK is lost. Its effect needs a separate reading.
        while (reply.is_null() || (method != 1020 && !m_acknowledged)) {
            auto message = next();
            const auto& value = message.second;
            if (message.first == m_response && value.contains("result") && value["result"].is_object() &&
                value.contains("id") && elegoo_mqtt_number_matches(value["id"], id) &&
                (!value.contains("method") || elegoo_mqtt_number_matches(value["method"], method)) && reply.is_null())
                reply = std::move(message.second);
        }
        return reply;
    }

private:
    void publish(const std::string& topic, const nlohmann::json& value)
    {
        std::vector<uint8_t> bytes; elegoo_mqtt_string(bytes, topic);
        ++m_packet_id; // SUBSCRIBE owns packet id 1; this bounded session cannot wrap.
        bytes.push_back(uint8_t(m_packet_id >> 8)); bytes.push_back(uint8_t(m_packet_id));
        m_acknowledged = false;
        const auto text = value.dump(); bytes.insert(bytes.end(), text.begin(), text.end()); m_io.send(50, bytes);
    }
    // The next fresh JSON message within the session's packet budget. QoS 1
    // deliveries are acknowledged; retained messages are never returned.
    std::pair<std::string, nlohmann::json> next()
    {
        while (m_packets < 256) {
            ++m_packets;
            auto packet = m_io.receive(); const auto h = packet.first; const auto& bytes = packet.second;
            if (h == 64) {
                if (bytes.size() != 2) throw std::runtime_error(L("The printer sent an invalid reply."));
                if (((unsigned(bytes[0]) << 8) | bytes[1]) == m_packet_id) {
                    m_acknowledged = true;
                    return {};
                }
                continue;
            }
            if ((h >> 4) != 3) continue;
            if (bytes.size() < 2) throw std::runtime_error(L("The printer sent an invalid reply."));
            const size_t size = (size_t(bytes[0]) << 8) | bytes[1];
            if (size > bytes.size() - 2) throw std::runtime_error(L("The printer sent an invalid reply."));
            size_t offset = 2 + size;
            const unsigned qos = (h >> 1) & 3;
            if (qos == 1) {
                if (bytes.size() < offset + 2) throw std::runtime_error(L("The printer sent an invalid reply."));
                m_io.send(64, {bytes[offset], bytes[offset + 1]}); offset += 2;
            } else if (qos != 0) throw std::runtime_error(L("The printer sent an unsupported reply."));
            if (h & 1) continue;
            auto value = nlohmann::json::parse(bytes.begin() + offset, bytes.end(), nullptr, false);
            if (value.is_object()) return {std::string(bytes.begin() + 2, bytes.begin() + 2 + size), std::move(value)};
        }
        throw std::runtime_error(m_io.timeout_message());
    }
    ElegooCanvasTransport& m_io;
    const std::string m_base, m_request, m_response;
    int m_packets = 0;
    uint16_t m_packet_id = 1;
    bool m_acknowledged = false;
};
inline ElegooCanvasResult read_elegoo_canvas(ElegooCanvasTransport& io, const std::string& serial,
                                             const std::string& secret, const std::string& client)
{
    try {
        ElegooMqttSession session(io, serial, secret, client);
        return {parse_elegoo_canvas(session.request(2, 2005)["result"]), {}};
    } catch (const nlohmann::json::exception&) { return {{}, L("The printer sent an unsupported filament reply.")}; }
    catch (const std::exception& e) { return {{}, e.what()}; }
}
ElegooCanvasResult fetch_elegoo_canvas(const std::string& address, const std::string& serial,
                                      const std::string& secret, const std::function<bool()>& canceled, bool for_print = false);

// A print the user asked to start right after its upload.
struct ElegooPrintJob {
    std::string filename;     // the uploaded file's name, without a folder
    bool bed_leveling{false};
    bool smooth_plate{false}; // Side B; otherwise the textured Side A
    int filaments{0};         // used by the sliced plate; 0 when unknown
    std::vector<ElegooPrintMapping> mapping;
};
struct ElegooPrintStartResult {
    bool started{false};
    std::string error;    // catalog text, translated where it is shown
    bool sent{false};     // the start command reached the transport
    int printer_code{0};  // the printer's refusal code, when it gave one
    bool acknowledged{false};
    std::string observed_file, observed_job;
};
inline const char* elegoo_print_job_problem(const ElegooPrintJob& job)
{
    if ((!job.mapping.empty() || job.filaments > 1) && job.mapping.size() != size_t(job.filaments))
        return L("Choose a loaded bay for every filament before starting this print.");
    std::set<size_t> tools;
    for (const auto& feed : job.mapping)
        if (!tools.insert(feed.tool).second)
            return L("Review the filament choices before starting this print.");
    if (job.filaments < 1) return L("Couldn't confirm which filaments this print uses. Start it from the printer's screen.");
    if (job.filename.empty() || job.filename.size() > 255 || job.filename.find_first_of("/\\") != std::string::npos ||
        std::any_of(job.filename.begin(), job.filename.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        return L("Start this file from the printer's screen.");
    return nullptr;
}
// The vendor uses zero-based G-code tool and physical tray identifiers.
inline nlohmann::json elegoo_print_start_params(const ElegooPrintJob& job)
{
    nlohmann::json config{{"delay_video", false}, {"printer_check", job.bed_leveling}, {"print_layout", job.smooth_plate ? "B" : "A"}};
    if (!job.mapping.empty()) {
        config["bedlevel_force"] = false;
        for (const auto& mapping : job.mapping)
            config["slot_map"].push_back({{"t", mapping.tool}, {"canvas_id", mapping.slot.canvas}, {"tray_id", mapping.slot.tray}});
    }
    return {{"storage_media", "local"}, {"filename", job.filename}, {"config", std::move(config)}};
}
// Only the printer's explicit report that no CANVAS is attached counts; a missing
// or unfamiliar value is not proof that the print head feeds by itself.
inline bool elegoo_status_without_canvas(const nlohmann::json& status)
{
    if (!status.contains("external_device") || !status["external_device"].is_object() || !status["external_device"].contains("type"))
        return false;
    const auto& type = status["external_device"]["type"];
    return type.is_number_integer() ? type == 0 : type.is_string() && (type == "" || type == "0");
}
// Both the tray picker and the post-upload check use this fresh session snapshot.
inline ElegooCanvasResult elegoo_print_source(ElegooMqttSession& session, int& request_id, nlohmann::json* before_start = nullptr)
{
    const auto status = session.request(request_id++, 1002)["result"];
    if (!status.contains("error_code") || !status["error_code"].is_number_integer() || status["error_code"] != 0)
        return {{}, L("The printer did not report its status.")};
    if (before_start) {
        *before_start = status;
        const auto machine = status.value("machine_status", nlohmann::json::object());
        if (!machine.contains("status") || !machine["status"].is_number_integer() || machine["status"] != 1)
            return {{}, L("Check that the printer is idle before starting the uploaded file.")};
    }
    if (elegoo_status_without_canvas(status)) return {};
    ElegooCanvasResult source;
    source.slots = parse_elegoo_canvas(session.request(request_id++, 2005)["result"], true);
    if (source.slots.empty()) source.error = L("The printer did not confirm a loaded CANVAS tray. Check the filament on the printer.");
    return source;
}
inline const char* elegoo_print_refusal(int code)
{
    switch (code) {
    case 109: return L("Load filament, then start the print from the printer's screen.");
    case 1009: return L("The printer is busy.");
    case 1021: return L("The printer couldn't find the uploaded file.");
    case 1026: return L("The printer has no bed leveling data. Turn on bed leveling and send the print again.");
    default: return L("The printer refused to start the print.");
    }
}
// Read back on an independent, identity-checked session even if the start reply was lost.
using ElegooObservePrint = std::function<void(const std::string& previous_job, ElegooPrintStartResult&)>;
ElegooPrintStartResult start_elegoo_print(ElegooCanvasTransport& io, const std::string& serial, const std::string& secret,
                                          const std::string& client, const ElegooPrintJob& job, const ElegooObservePrint& observe);
void observe_elegoo_print(ElegooMqttSession& session, const std::string& filename, const std::string& previous_job,
                          ElegooPrintStartResult& result, const std::function<void()>& wait);
// The only route to the start command: the user's Upload and print, after the
// whole upload succeeded. Upload-only and failed uploads never reach it.
template<class Upload, class Start> bool elegoo_upload_then_start(bool print_requested, Upload&& upload, Start&& start)
{
    return upload() && (!print_requested || start());
}
ElegooPrintStartResult send_elegoo_print_start(const std::string& address, const std::string& serial, const std::string& secret,
                                               const ElegooPrintJob& job, const std::function<bool()>& canceled);
} // namespace Slic3r
