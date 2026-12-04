#include "CrealityPrintAgent.hpp"
#include "CrealityPrint.hpp"
#include "Http.hpp"
#include "bambu_networking.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <fast_float/fast_float.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace Slic3r {
using json = nlohmann::json;

// The i7 pushes telemetry deltas on its Creality LAN socket. Build a fresh
// snapshot for each connection so a reconnect cannot inherit the previous job.
static bool update_creality_status(const json& frame, json& status)
{
    if (!frame.is_object()) return false;
    bool received = false;
    auto number = [&](const char* key) -> std::optional<double> {
        const auto it = frame.find(key);
        if (it == frame.end()) return {};
        double value;
        if (it->is_number()) {
            value = it->get<double>();
        } else if (it->is_string()) {
            const auto& str = it->get_ref<const std::string&>();
            const char* end = str.data() + str.size();
            const auto parsed = fast_float::from_chars(str.data(), end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
        } else {
            return {};
        }
        return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
    };
    for (const auto& [source, target] : {std::pair{"nozzleTemp", "nozzle_temper"}, {"targetNozzleTemp", "nozzle_target_temper"},
                                        {"bedTemp0", "bed_temper"}, {"targetBedTemp0", "bed_target_temper"}}) {
        if (const auto value = number(source); value && *value >= -273.15 && *value <= 2000.) {
            status[target] = *value;
            received = true;
        }
    }
    if (const auto value = number("state")) {
        static constexpr const char* states[] = {"IDLE", "RUNNING", "FINISH", "FAILED", "FAILED", "PAUSE"};
        if (*value >= 0 && *value < std::size(states) && std::trunc(*value) == *value) {
            status["gcode_state"] = states[static_cast<unsigned>(*value)];
            received = true;
        }
    }
    if (const auto value = number("printProgress"); value && *value >= 0 && *value <= 100) {
        status["mc_percent"] = static_cast<int>(*value);
        received = true;
    }
    if (const auto value = number("printLeftTime"); value && *value >= 0 && *value <= std::numeric_limits<int>::max()) {
        status["mc_remaining_time"] = static_cast<int>(*value) / 60;
        received = true;
    }
    const auto filename = frame.find("printFileName");
    if (filename != frame.end() && filename->is_string()) {
        status["gcode_file"] = *filename;
        const auto& path = filename->get_ref<const std::string&>();
        status["subtask_name"] = path.substr(path.find_last_of('/') + 1);
    }
    return received;
}

bool CrealityPrintAgent::monitor_after_info_failure(const std::string& dev_id, const std::string& base_url,
                                                    const std::string& api_key, std::string& error, uint64_t generation,
                                                    const std::function<bool()>& cancelled)
{
    // An HTTP 404 is the stock i7's reply to /server/info. Never downgrade
    // HTTPS or bypass an authentication failure by trying the plaintext socket.
    if (error != "HTTP error: 404" || base_url.rfind("http://", 0) != 0 || cancelled()) return false;
    json identity;
    if (!fetch_json(base_url, "/info", api_key, identity, error) || !identity.is_object() ||
        !identity.contains("model") || identity["model"] != "F022" || cancelled()) return false;

    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        if (cancelled()) return true;
        device_info.monitor_only = true;
        device_info.dev_name = CrealityPrint::model_display_name("F022");
    }
    bool receiving = false;
    json status = {{"command", "push_status"}, {"msg", 0}, {"support_mqtt_alive", true}};
    read_status_stream(base_url, cancelled, [&](const json& frame) {
        if (cancelled() || !update_creality_status(frame, status)) return false;
        if (!receiving) {
            dispatch_local_connect(ConnectStatusOk, dev_id, "0", generation);
            dispatch_printer_connected(dev_id, generation);
            receiving = true;
        }
        dispatch_message(dev_id, json{{"print", status}}.dump(), generation);
        return true;
    });
    if (!cancelled())
        dispatch_local_connect(receiving ? ConnectStatusLost : ConnectStatusFailed, dev_id, "status_unavailable", generation);
    return true;
}

void CrealityPrintAgent::read_status_stream(const std::string& base_url, const std::function<bool()>& cancelled,
                                           const StatusReport& report) const
{
    namespace net = boost::asio;
    namespace beast = boost::beast;
    using tcp = net::ip::tcp;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    net::io_context ioc;
    tcp::resolver resolver(ioc);
    beast::websocket::stream<tcp::socket> ws(ioc);
    ws.read_message_max(1024 * 1024);
    // Each resolve, handshake, read and write is owned by this worker. Drain
    // its completion before returning, including after cancellation or timeout.
    auto run = [&](Clock::time_point deadline, auto initiate) {
        if (cancelled() || Clock::now() >= deadline) return false;
        bool done = false;
        beast::error_code result;
        initiate([&](beast::error_code ec, auto&&...) { result = ec; done = true; });
        ioc.restart();
        while (!done && !cancelled() && Clock::now() < deadline)
            ioc.run_one_for(200ms);
        if (done) return !result && !cancelled();
        resolver.cancel();
        beast::error_code ignored;
        ws.next_layer().close(ignored);
        while (!done) ioc.run_one();
        return false;
    };

    const std::string host = Http::get_host_from_url(base_url);
    tcp::resolver::results_type addresses;
    const auto connect_deadline = Clock::now() + 5s;
    if (!run(connect_deadline, [&](auto done) {
        resolver.async_resolve(host, "9999", [&, done](beast::error_code ec, tcp::resolver::results_type endpoints) {
            addresses = std::move(endpoints);
            done(ec);
        });
    })) return;
    if (!run(connect_deadline, [&](auto done) { net::async_connect(ws.next_layer(), addresses, done); })) return;
    if (!run(Clock::now() + 5s, [&](auto done) { ws.async_handshake(host + ":9999", "/", done); })) return;
    ws.text(true);
    auto write = [&](const std::string& text) {
        return run(Clock::now() + 3s, [&](auto done) { ws.async_write(net::buffer(text), done); });
    };
    // The same read-only exchange used by CFS sync carries status even with no CFS attached.
    if (!write(R"({"method":"get","params":{"boxsInfo":1}})")) return;
    auto deadline = Clock::now() + 15s;
    while (!cancelled()) {
        beast::flat_buffer buffer;
        if (!run(deadline, [&](auto done) { ws.async_read(buffer, done); })) return;
        const auto frame = json::parse(beast::buffers_to_string(buffer.data()), nullptr, false);
        if (!frame.is_object()) continue;
        if (frame.contains("ModeCode") && frame["ModeCode"] == "heart_beat" && !write("ok")) return;
        if (report(frame)) deadline = Clock::now() + 25s;
    }
}

} // namespace Slic3r
