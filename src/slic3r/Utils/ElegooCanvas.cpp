#include "ElegooCanvas.hpp"
#include "ElegooFeedMapping.hpp"
#include <boost/asio.hpp>
#include <boost/uuid/string_generator.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r {
namespace {
class CanvasSocket final : public ElegooCanvasTransport {
    boost::asio::io_context context;
    boost::asio::ip::tcp::socket socket{context};
    std::function<bool()> canceled;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool committed = false;
    void check() {
        if ((!committed && canceled()) || std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error(timeout_message());
    }
    void transfer(uint8_t* data, size_t length, bool writing) {
        size_t offset = 0;
        while (offset < length) {
            check(); boost::system::error_code ec;
            const auto n = writing ? socket.write_some(boost::asio::buffer(data + offset, length - offset), ec) :
                                     socket.read_some(boost::asio::buffer(data + offset, length - offset), ec);
            if (ec == boost::asio::error::would_block || ec == boost::asio::error::try_again) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue;
            }
            if (ec || n == 0) throw std::runtime_error(L("Lost the connection to the printer. Check its LAN-only settings and address."));
            offset += n;
        }
    }
public:
    CanvasSocket(const std::string& address, std::function<bool()> cancel) : canceled(std::move(cancel)) {
        check(); boost::system::error_code ec;
        const auto ip = boost::asio::ip::make_address_v4(address, ec);
        if (ec) throw std::runtime_error(L("Enter this printer's local IPv4 address."));
        const auto n = ip.to_uint();
        // Deliberately private IPv4 only: this LAN protocol sends the access
        // code unencrypted, so never to a public, link-local or shared address.
        if (!((n >> 24) == 10 || (n >> 20) == 0xac1 || (n >> 16) == 0xc0a8))
            throw std::runtime_error(L("Enter this printer's local IPv4 address."));
        bool done = false; boost::system::error_code connection_error;
        socket.async_connect({ip, 1883}, [&](const boost::system::error_code& error) { connection_error = error; done = true; });
        const auto connect_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!done) {
            check(); context.poll();
            if (std::chrono::steady_clock::now() >= connect_deadline) throw std::runtime_error(L("The printer did not accept a connection."));
            if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (connection_error) throw std::runtime_error(L("Could not connect. Check the printer's LAN-only settings and address."));
        socket.non_blocking(true);
    }
    void close() { socket.close(); }
    void commit() override {
        check();
        // A sent command gets its own full reply window; cancel no longer applies.
        committed = true;
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    }
    void send(uint8_t header, const std::vector<uint8_t>& body) override {
        std::vector<uint8_t> packet{header}; size_t length = body.size();
        do { uint8_t part = uint8_t(length % 128); length /= 128; packet.push_back(part | (length ? 128 : 0)); } while (length);
        packet.insert(packet.end(), body.begin(), body.end());
        transfer(packet.data(), packet.size(), true); std::fill(packet.begin(), packet.end(), 0);
    }
    std::pair<uint8_t, std::vector<uint8_t>> receive() override {
        uint8_t header; transfer(&header, 1, false);
        size_t length = 0, factor = 1;
        for (int i = 0; i < 4; ++i) {
            uint8_t part; transfer(&part, 1, false); length += (part & 127) * factor;
            if (length > 262144) throw std::runtime_error(L("The printer sent an invalid reply."));
            if (!(part & 128)) { std::vector<uint8_t> body(length); transfer(body.data(), body.size(), false); return {header, std::move(body)}; }
            factor *= 128;
        }
        throw std::runtime_error(L("The printer sent an invalid reply."));
    }
};
}
std::string make_elegoo_client_id()
{
    // Match Elegoo's native desktop ID shape. Reserve consecutive IDs locally
    // so simultaneous sync/start sessions do not choose the same random suffix.
    static std::atomic<unsigned> next{std::random_device{}() % 9000};
    return "1_PC_" + std::to_string(1000 + next.fetch_add(1, std::memory_order_relaxed) % 9000);
}
ElegooCanvasResult fetch_elegoo_canvas(const std::string& address, const std::string& serial,
                                      const std::string& secret, const std::function<bool()>& canceled, bool for_print)
{
    try {
        if (canceled()) return {{}, L("Filament sync was canceled.")};
        if (!elegoo_canvas_serial_valid(serial) || secret.size() > 256)
            return {{}, L("Check this printer's serial number and LAN access code.")};
        CanvasSocket socket(address, canceled);
        if (for_print) {
            ElegooMqttSession session(socket, serial, secret, make_elegoo_client_id());
            int request_id = 2;
            return elegoo_print_source(session, request_id);
        }
        return read_elegoo_canvas(socket, serial, secret, make_elegoo_client_id());
    } catch (const std::exception& e) { return {{}, e.what()}; }
}
namespace {
std::string reported_text(const nlohmann::json& print, const char* key)
{
    const auto field = print.find(key);
    if (field == print.end() || !field->is_string()) return {};
    const auto& text = field->get_ref<const std::string&>();
    if (text.size() > 255 || std::any_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == 127; })) return {};
    return text;
}

std::string reported_job(const nlohmann::json& print)
{
    auto text = reported_text(print, "uuid");
    if (text.size() != 36) return {};
    try {
        const auto uuid = boost::uuids::string_generator()(text);
        if (!uuid.is_nil()) return boost::uuids::to_string(uuid);
    } catch (const std::runtime_error&) {}
    return {};
}
}

void observe_elegoo_print(ElegooMqttSession& session, const std::string& filename, const std::string& previous_job,
                          ElegooPrintStartResult& result, const std::function<void()>& wait)
{
    // The filename and new UUID can appear on different polls. Only a complete
    // current report identifies the job. The transport also has an absolute deadline.
    for (int id = 2; id <= 6; ++id) {
        if (id != 2) wait();
        const auto status = session.request(id, 1002)["result"];
        if (!status.contains("error_code") || !status["error_code"].is_number_integer() || status["error_code"] != 0) return;
        const auto machine = status.value("machine_status", nlohmann::json::object());
        const int sub = machine.value("sub_status", -1);
        if (!machine.contains("status") || !machine["status"].is_number_integer() || machine["status"] != 2 || sub == 2077 || sub == 1081 || sub == 1082 || sub == 1086) continue;
        const auto print = status.value("print_status", nlohmann::json::object());
        const auto file = reported_text(print, "filename");
        const auto job = reported_job(print);
        if (!file.empty() || !job.empty()) {
            result.observed_file = file;
            result.observed_job = job;
        }
        if (!file.empty() && file != filename) return;
        if (file == filename && !job.empty() && job != previous_job) {
            result.started = true;
            result.error.clear();
            return;
        }
    }
}

ElegooPrintStartResult start_elegoo_print(ElegooCanvasTransport& io, const std::string& serial, const std::string& secret,
                                          const std::string& client, const ElegooPrintJob& job, const ElegooObservePrint& observe)
{
    if (const char* problem = elegoo_print_job_problem(job)) return {false, problem};
    ElegooPrintStartResult result;
    std::string previous_job;
    try {
        ElegooMqttSession session(io, serial, secret, client);
        int request_id = 2;
        nlohmann::json before;
        const auto source = elegoo_print_source(session, request_id, &before);
        if (!source.error.empty()) return {false, source.error};
        previous_job = reported_job(before.value("print_status", nlohmann::json::object()));
        if (job.mapping.empty() && !source.slots.empty())
            return {false, L("Choose a CANVAS bay on the printer to start the uploaded file.")};
        for (const auto& mapping : job.mapping) {
            const auto& chosen = mapping.slot;
            const bool available = std::any_of(source.slots.begin(), source.slots.end(), [&](const ElegooCanvasSlot& slot) {
                return slot.canvas == chosen.canvas && slot.tray == chosen.tray && slot.spool_details == chosen.spool_details &&
                       elegoo_canvas_material_matches(slot, chosen.material) && elegoo_canvas_text_matches(slot.color, chosen.color);
            });
            if (!available) return {false, L("A selected CANVAS bay changed. Check the filament before starting the uploaded file.")};
        }
        const auto params = elegoo_print_start_params(job);
        io.commit();
        result.sent = true;
        const auto reply = session.request(request_id, 1020, params)["result"];
        if (reply.contains("error_code") && reply["error_code"].is_number_integer()) {
            const int code = reply["error_code"];
            if (code != 0) return {false, elegoo_print_refusal(code), true, code};
            result.acknowledged = true;
        }
    } catch (const std::exception& e) {
        if (!result.sent) return {false, e.what()};
    }
    result.error = result.acknowledged ?
        L("The printer accepted the start. Check which file is running before sending again.") :
        L("The printer didn't confirm the start request. Check which file is running before sending again.");
    try { observe(previous_job, result); }
    catch (const std::exception&) { /* A failed readback leaves delivery uncertain. */ }
    return result;
}

ElegooPrintStartResult send_elegoo_print_start(const std::string& address, const std::string& serial, const std::string& secret,
                                               const ElegooPrintJob& job, const std::function<bool()>& canceled)
{
    try {
        if (const char* problem = elegoo_print_job_problem(job)) return {false, problem};
        if (!elegoo_canvas_serial_valid(serial) || secret.size() > 256)
            return {false, L("Check this printer's serial number and LAN access code.")};
        CanvasSocket socket(address, canceled);
        return start_elegoo_print(socket, serial, secret, make_elegoo_client_id(), job,
            [&](const std::string& previous_job, ElegooPrintStartResult& result) {
                socket.close();
                CanvasSocket reader(address, [] { return false; });
                ElegooMqttSession session(reader, serial, secret, make_elegoo_client_id());
                observe_elegoo_print(session, job.filename, previous_job, result, [] { std::this_thread::sleep_for(std::chrono::seconds(1)); });
            });
    } catch (const std::exception& e) { return {false, e.what()}; }
}
}
