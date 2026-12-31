#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <ios>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/core/string_type.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/DeviceCore/DevConfig.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include "slic3r/GUI/StatusPanel.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/MoonrakerPrinterAgent.hpp"
#include "slic3r/Utils/CrealityPrint.hpp"
#include "slic3r/Utils/CrealityPrintAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/QidiPrinterAgent.hpp"
#include "slic3r/Utils/SnapmakerPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "test_utils.hpp"

using namespace Slic3r;

namespace {

namespace beast     = boost::beast;
namespace http      = beast::http;
namespace websocket = beast::websocket;
namespace net       = boost::asio;
namespace ssl       = net::ssl;
using tcp           = net::ip::tcp;
using namespace std::chrono_literals;

// A self-signed certificate for 127.0.0.1, valid until 2126; the agent does not verify it.
const char* const TEST_CERTIFICATE = R"(-----BEGIN CERTIFICATE-----
MIIBfjCCASWgAwIBAgIUQ6GXkNGttqdwgzP8jnIbjZmbmsUwCgYIKoZIzj0EAwIw
FDESMBAGA1UEAwwJMTI3LjAuMC4xMCAXDTI2MTAyNTIyMzQzNloYDzIxMjYxMDAx
MjIzNDM2WjAUMRIwEAYDVQQDDAkxMjcuMC4wLjEwWTATBgcqhkjOPQIBBggqhkjO
PQMBBwNCAAQzyTk4fzS67d2QTOgff5VZdiFu6zfRKL1j1XrmZRdSNSQ+A/ecb+RA
wYLxO+ImIhC9nfFDz83gN6HMdIDhKZqvo1MwUTAdBgNVHQ4EFgQUqLCEdBHexenh
R0myp07v6RmToacwHwYDVR0jBBgwFoAUqLCEdBHexenhR0myp07v6RmToacwDwYD
VR0TAQH/BAUwAwEB/zAKBggqhkjOPQQDAgNHADBEAiBtuziYmXx6OICr8OZ/ljgW
206TTprzJEsote+V0YwmawIgCTzg5n5sn/JH8DSUh7udfljYTtgIwlfqiqLZ9Y79
Xz8=
-----END CERTIFICATE-----
)";
const char* const TEST_PRIVATE_KEY = R"(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgvrE3Z+AMBnG/JEQl
PP9feoILjFkSRm5XAYES7mSg6JWhRANCAAQzyTk4fzS67d2QTOgff5VZdiFu6zfR
KL1j1XrmZRdSNSQ+A/ecb+RAwYLxO+ImIhC9nfFDz83gN6HMdIDhKZqv
-----END PRIVATE KEY-----
)";

class DiscoveryAgent : public MoonrakerPrinterAgent
{
public:
    using MoonrakerPrinterAgent::MoonrakerPrinterAgent;
    using MoonrakerPrinterAgent::device_info;
    using MoonrakerPrinterAgent::get_printer_web_url;
    using MoonrakerPrinterAgent::init_device_model;
    mutable unsigned fetch_count = 0;

protected:
    bool fetch_device_info(
        const std::string&, const std::string&, MoonrakerDeviceInfo& info, std::string&, const std::function<bool()>&) const override
    {
        ++fetch_count;
        info.dev_name = "Test printer";
        return true;
    }
};

class LaneDataAgent : public MoonrakerPrinterAgent
{
public:
    using MoonrakerPrinterAgent::AmsTrayData;
    using MoonrakerPrinterAgent::MoonrakerPrinterAgent;

    std::vector<AmsTrayData> lanes;
    int                      max_lane_index = -1;

    // Reads the entries of the lane_data database item.
    bool read_lanes(const nlohmann::json& entries)
    {
        PresetBundle bundle;
        add_test_pla(bundle);
        const bool has_lanes = parse_lane_data(lane_data(entries), &bundle.filaments, lanes, max_lane_index);
        store_lane_extruders(lanes);
        return has_lanes;
    }
    // Whether a lane_data answer, null for none, describes the printer's filament rather than the toolheads' own trays.
    bool lanes_describe_filament(const nlohmann::json& answer)
    {
        PresetBundle bundle;
        add_test_pla(bundle);
        return lane_filament_trays(answer, &bundle.filaments, lanes, max_lane_index);
    }
    static nlohmann::json lane_data(const nlohmann::json& entries)
    {
        return {{"result", {{"namespace", "lane_data"}, {"key", nullptr}, {"value", entries}}}};
    }
    // The printer setting the sync writes for a printer with this many toolheads.
    std::string lane_feeds(int toolhead_count) const { return lane_feeds_text(material_units(), toolhead_count); }

private:
    // The preset of a PLA lane that names none.
    static void add_test_pla(PresetBundle& bundle)
    {
        DynamicPrintConfig config = bundle.filaments.default_preset().config;
        config.set_key_value("filament_type", new ConfigOptionStrings({"PLA"}));
        Preset& pla       = bundle.filaments.load_preset("", "Test PLA", config, false);
        pla.filament_id   = "TEST-PLA";
        pla.is_system     = true;
        pla.is_visible    = true;
        pla.is_compatible = true;
    }
};

// A loaded lane as AFC writes it, without the fields the agent does not read.
nlohmann::json afc_lane(const nlohmann::json& lane, const nlohmann::json& extruder_index, const std::string& material = "PLA")
{
    return {{"color", material.empty() ? "" : "#000000"},
            {"material", material},
            {"filament_id", ""},
            {"bed_temp", 60},
            {"nozzle_temp", 210},
            {"lane", lane},
            {"extruder_index", extruder_index}};
}

// Connects without the app's printer preset, and counts the device info queries that have returned.
class ConnectAgent : public MoonrakerPrinterAgent
{
public:
    using MoonrakerPrinterAgent::MoonrakerPrinterAgent;
    std::shared_ptr<std::atomic<int>> fetches_returned;

protected:
    bool init_device_info(
        const std::string& dev_id, const std::string& dev_ip, const std::string&, const std::string&, bool, const std::string& port) override
    {
        device_info          = MoonrakerDeviceInfo{};
        device_info.dev_id   = dev_id;
        device_info.base_url = "http://" + dev_ip + ":" + port;
        return true;
    }

    bool fetch_device_info(const std::string&           base_url,
                           const std::string&           api_key,
                           MoonrakerDeviceInfo&         info,
                           std::string&                 error,
                           const std::function<bool()>& cancelled) const override
    {
        // Copied first, since the base destructor that waits for this query runs after this class's members are gone
        const std::shared_ptr<std::atomic<int>> counter = fetches_returned;
        const bool fetched = MoonrakerPrinterAgent::fetch_device_info(base_url, api_key, info, error, cancelled);
        if (counter)
            ++*counter;
        return fetched;
    }
};

class StreamAgent : public ConnectAgent
{
public:
    using ConnectAgent::ConnectAgent;
    using MoonrakerPrinterAgent::reports_filament_level;
    using MoonrakerPrinterAgent::start_status_stream;
    using MoonrakerPrinterAgent::stop_status_stream;
    using MoonrakerPrinterAgent::ws_timings;

protected:
    bool fetch_device_info(
        const std::string&, const std::string&, MoonrakerDeviceInfo& info, std::string&, const std::function<bool()>&) const override
    {
        info.dev_name = "Test printer";
        return true;
    }
};

// Fails its first `refusals` device info queries, as when macOS refuses the app's first local network connections.
class RefusedAgent : public StreamAgent
{
public:
    using StreamAgent::StreamAgent;
    int refusals = 0;
    mutable std::atomic<int> fetches{0};

protected:
    bool fetch_device_info(const std::string&           base_url,
                           const std::string&           api_key,
                           MoonrakerDeviceInfo&         info,
                           std::string&                 error,
                           const std::function<bool()>& cancelled) const override
    {
        if (++fetches <= refusals) {
            error = "Couldn't connect to server";
            return false;
        }
        return StreamAgent::fetch_device_info(base_url, api_key, info, error, cancelled);
    }
};

enum class Behavior {
    SilentBeforeHandshake,     // Accepts the connection and never answers
    Silent,                    // Completes the upgrade, then never reads or sends
    AnswersPings,              // Reports a status, then answers pings and sends nothing else
    AnswersPingsWithoutStatus, // Answers pings but never reports a status
    Chatters,                  // Reports a status, then answers pings and sends notifications that carry no status
    HangsUp,                   // Reports a status, then closes the websocket
    HangsUpWithoutAnswer,      // Closes the websocket without sending anything
    IgnoresClose,              // Reports Klippy disconnected, then never answers the close
    StallsObjectList,          // Never answers the stream's object list request
    StallsHttp,                // Never answers HTTP requests until released, then hangs up on them
};

class FakePrinter
{
public:
    explicit FakePrinter(Behavior behavior, bool tls = false) : m_behavior(behavior), m_tls(tls)
    {
        m_tls_context.use_certificate_chain(net::buffer(std::string_view(TEST_CERTIFICATE)));
        m_tls_context.use_private_key(net::buffer(std::string_view(TEST_PRIVATE_KEY)), ssl::context::pem);
        m_accept_thread = std::thread([this] { accept_loop(); });
    }

    ~FakePrinter()
    {
        release();
        m_stopping = true;
        // Wakes the blocking accept.
        tcp::socket wake{m_accept_ioc};
        beast::error_code ec;
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_accept_thread.join();
        for (std::thread& connection : m_connections)
            connection.join();
    }

    std::string host() const { return "127.0.0.1"; }
    std::string port() const { return std::to_string(m_acceptor.local_endpoint().port()); }
    std::string base_url() const { return (m_tls ? "https://" : "http://") + host() + ":" + port(); }

    // A connection is ready once it reaches the state its behavior waits in.
    bool wait_for_ready_connections(int count, std::chrono::milliseconds timeout = 10s)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, timeout, [&] { return m_ready >= count; });
    }

    bool wait_for_http_requests(int count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_http_requests >= count; });
    }

    // Waits until the printer, once released, has hung up on `count` stalled HTTP requests.
    bool wait_for_http_hang_ups(int count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_http_hung_up >= count; });
    }

    // Waits for a message the agent sent over the websocket that contains `text`.
    bool wait_for_ws_message(const std::string& text)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] {
            return std::any_of(m_ws_messages.begin(), m_ws_messages.end(),
                               [&](const std::string& message) { return message.find(text) != std::string::npos; });
        });
    }

    int close_frames()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_close_frames;
    }

    // The answer to the gcodes directory listing, which reports the free space in disk_usage. Null leaves disk_usage out.
    void set_gcodes_listing(nlohmann::json disk_usage)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_disk_usage = std::move(disk_usage);
    }

    // The status the subscription answer reports.
    void set_stream_status(nlohmann::json status)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stream_status = std::move(status);
    }

    // The entries of the lane_data database item. Null, the default, answers 404, as a printer without AFC.
    void set_lane_data(const nlohmann::json& entries)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_lane_data = entries;
    }

    // Leaves the lane_data requests unanswered until released.
    void stall_lane_data()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stall_lane_data = true;
    }

    // Answers the lane_data requests with a server error while set.
    void fail_lane_data(bool fail)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_fail_lane_data = fail;
    }

    int lane_requests()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lane_requests;
    }

    bool wait_for_lane_requests(int count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_lane_requests >= count; });
    }

    // The answer to the status query made on connecting. Null, the default, leaves it unanswered.
    void set_initial_status(nlohmann::json status)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_initial_status = std::move(status);
    }

    // The Klipper objects the printer lists. Null, the default, leaves the request unanswered.
    void set_object_list(nlohmann::json objects)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_object_list = std::move(objects);
    }

    void set_upload_reply(std::string reply)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_upload_reply = std::move(reply);
    }

    // The multipart body of the last file upload.
    std::string upload()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_upload;
    }

    // The target and Authorization header of the last HTTP request.
    std::string last_path()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_last_path;
    }
    std::string last_auth()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_last_auth;
    }

    // The last G-code script sent to the printer.
    std::string script()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_script;
    }

    // Waits for the G-code script sent to the printer to be `script`.
    bool wait_for_script(const std::string& script)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_script == script; });
    }

    // The file metadata the printer was asked for, which lists one thumbnail for any file, and a modification time
    // that changes with every read
    int metadata_requests()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_metadata_requests;
    }

    // The slicer's estimated print time the file metadata lists, if any, and the API key the printer requires for it:
    // empty for none, else a request without it is refused with 401
    void set_metadata(std::optional<double> estimated_time, std::string api_key = {})
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_estimated_time = estimated_time;
        m_api_key        = std::move(api_key);
    }

    // The last print-start request, separate from ordinary G-code scripts.
    nlohmann::json print_start()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_print_start;
    }

    void reject_print_start()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reject_print_start = true;
    }

    // Hangs up every connection that is waiting.
    void release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_released = true;
        m_changed.notify_all();
    }

private:
    void accept_loop()
    {
        for (;;) {
            // Each connection gets its own io_context, so a connection that runs one never runs another's handlers.
            auto ioc = std::make_unique<net::io_context>();
            tcp::socket socket{*ioc};
            beast::error_code ec;
            m_acceptor.accept(socket, ec);
            if (ec || m_stopping)
                return;
            m_connections.emplace_back(
                [this, ioc = std::move(ioc), socket = std::move(socket)]() mutable { serve(*ioc, std::move(socket)); });
        }
    }

    void serve(net::io_context& ioc, tcp::socket socket)
    {
        if (m_behavior == Behavior::SilentBeforeHandshake) {
            mark_ready();
            wait_for_release();
            return;
        }
        if (!m_tls) {
            serve_stream(ioc, std::move(socket));
            return;
        }
        ssl::stream<tcp::socket> stream{std::move(socket), m_tls_context};
        beast::error_code ec;
        stream.handshake(ssl::stream_base::server, ec);
        if (!ec)
            serve_stream(ioc, std::move(stream));
    }

    template<class Stream> void serve_stream(net::io_context& ioc, Stream stream)
    {
        beast::flat_buffer buffer;
        http::request<http::string_body> request;
        beast::error_code ec;
        http::read(stream, buffer, request, ec);
        if (ec)
            return;
        // The agent also queries the printer's status and object list over HTTP.
        if (!websocket::is_upgrade(request)) {
            serve_http(stream, request);
            return;
        }

        websocket::stream<Stream> ws{std::move(stream)};
        ws.accept(request, ec);
        // Without its object list the stream never sends the subscribe request.
        const int requests = m_behavior == Behavior::StallsObjectList ? 1 : 2;
        for (int i = 0; i < requests && !ec; ++i) {
            beast::flat_buffer message;
            ws.read(message, ec);
            if (!ec) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_ws_messages.push_back(beast::buffers_to_string(message.data()));
                m_changed.notify_all();
            }
        }
        if (!ec && (m_behavior == Behavior::AnswersPings || m_behavior == Behavior::Chatters || m_behavior == Behavior::HangsUp)) {
            std::string status;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                status = nlohmann::json{{"jsonrpc", "2.0"}, {"id", 1}, {"result", {{"status", m_stream_status}}}}.dump();
            }
            ws.write(net::buffer(status), ec);
        }
        if (ec)
            return;

        switch (m_behavior) {
        case Behavior::AnswersPings:
        case Behavior::AnswersPingsWithoutStatus:
        case Behavior::Chatters:
            mark_ready();
            answer_pings(ioc, ws, m_behavior == Behavior::Chatters);
            break;
        case Behavior::HangsUp:
        case Behavior::HangsUpWithoutAnswer:
            ws.close(websocket::close_code::normal, ec);
            mark_ready();
            break;
        case Behavior::IgnoresClose: {
            const std::string notification = nlohmann::json{{"jsonrpc", "2.0"}, {"method", "notify_klippy_disconnected"}}.dump();
            ws.write(net::buffer(notification), ec);
            mark_ready();
            wait_for_release();
            break;
        }
        case Behavior::StallsObjectList: answer_pings(ioc, ws, false); break;
        default: mark_ready(); wait_for_release();
        }
    }

    template<class Stream> void serve_http(Stream& stream, const http::request<http::string_body>& request)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_http_requests;
            m_last_path = std::string(request.target());
            auto auth    = request.find(http::field::authorization);
            m_last_auth  = auth != request.end() ? std::string(auth->value()) : std::string();
            m_changed.notify_all();
        }
        if (m_behavior == Behavior::StallsObjectList) {
            mark_ready();
            wait_for_release();
            return;
        }
        if (request.target() == "/server/database/item?namespace=lane_data") {
            bool stall = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_lane_requests;
                stall = m_stall_lane_data;
                m_changed.notify_all();
            }
            if (stall) {
                wait_for_release();
                beast::error_code ec;
                beast::get_lowest_layer(stream).close(ec);
                return;
            }
        }
        if (m_behavior == Behavior::StallsHttp) {
            wait_for_release();
            beast::error_code ec;
            beast::get_lowest_layer(stream).close(ec);
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_http_hung_up;
            m_changed.notify_all();
            return;
        }
        http::response<http::string_body> response{http::status::not_found, request.version()};
        if (request.target() == "/server/files/directory?path=gcodes") {
            nlohmann::json result = {{"dirs", nlohmann::json::array()}, {"files", nlohmann::json::array()}};
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_disk_usage.is_null())
                    result["disk_usage"] = m_disk_usage;
            }
            response.result(http::status::ok);
            response.body() = nlohmann::json{{"result", result}}.dump();
        } else if (request.target() == "/printer/objects/list") {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_object_list.is_null()) {
                response.result(http::status::ok);
                response.body() = nlohmann::json{{"result", {{"objects", m_object_list}}}}.dump();
            }
        } else if (request.target().rfind("/printer/objects/query?", 0) == 0) {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_initial_status.is_null()) {
                response.result(http::status::ok);
                response.body() = nlohmann::json{{"result", {{"status", m_initial_status}}}}.dump();
            }
        } else if (request.target() == "/server/database/item?namespace=lane_data") {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_fail_lane_data) {
                response.result(http::status::internal_server_error);
            } else if (!m_lane_data.is_null()) {
                response.result(http::status::ok);
                response.body() = LaneDataAgent::lane_data(m_lane_data).dump();
            }
        } else if (request.target() == "/info") {
            // CrealityPrint::upload probes /info before the transfer; a CFS-capable
            // model keeps the file at the upload root.
            response.result(http::status::ok);
            response.body() = R"({"model": "F012", "version": "1.0.0"})";
        } else if (request.target().rfind("/upload/", 0) == 0) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_upload = request.body();
            response.result(http::status::created);
            response.body() = "{}";
        } else if (request.target() == "/server/files/upload") {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_upload = request.body();
            response.result(http::status::created);
            response.body() = m_upload_reply;
        } else if (request.target() == "/printer/print/start") {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_print_start = nlohmann::json::parse(request.body(), nullptr, false);
            response.result(m_reject_print_start ? http::status::internal_server_error : http::status::ok);
            response.body() = m_reject_print_start ? R"({"error":{"message":"Print rejected"}})" : R"({"result":"ok"})";
        } else if (request.target().rfind("/server/files/metadata?filename=", 0) == 0) {
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto key = request.find("X-Api-Key");
            if (!m_api_key.empty() && (key == request.end() || key->value() != m_api_key)) {
                response.result(http::status::unauthorized);
            } else {
                ++m_metadata_requests;
                m_changed.notify_all();
                nlohmann::json result = {{"modified", 1700000000.25 + m_metadata_requests},
                                         {"thumbnails", {{{"width", 300}, {"height", 300}, {"relative_path", ".thumbs/part.png"}}}}};
                if (m_estimated_time)
                    result["estimated_time"] = *m_estimated_time;
                response.result(http::status::ok);
                response.body() = nlohmann::json{{"result", result}}.dump();
            }
        } else if (request.target() == "/printer/gcode/script") {
            std::lock_guard<std::mutex> lock(m_mutex);
            const nlohmann::json body = nlohmann::json::parse(request.body(), nullptr, false);
            m_script                  = body.is_object() ? body.value("script", "") : "";
            m_changed.notify_all();
            response.result(http::status::ok);
            response.body() = R"({"result": "ok"})";
        }
        response.prepare_payload();
        beast::error_code ec;
        http::write(stream, response, ec);
    }

    // Keeps a read pending, which answers pings, until released or closed, and with `chatter` also sends a notification every 50 ms.
    template<class WebSocket> void answer_pings(net::io_context& ioc, WebSocket& ws, bool chatter)
    {
        const std::string notification = nlohmann::json{{"jsonrpc", "2.0"},
                                                        {"method", "notify_proc_stat_update"},
                                                        {"params", nlohmann::json::array({nlohmann::json::object()})}}
                                             .dump();
        beast::flat_buffer message;
        bool reading                    = true;
        bool writing                    = false;
        // Counted on arrival: the read completes only after the reply and the teardown, by which time the
        // agent's stop may have returned and the test's release closed this socket, failing the read instead.
        ws.control_callback([&](websocket::frame_type kind, beast::string_view) {
            if (kind == websocket::frame_type::close) {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_close_frames;
            }
        });
        std::function<void()> read_next = [&] {
            ws.async_read(message, [&](beast::error_code ec, std::size_t) {
                if (!ec) {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_ws_messages.push_back(beast::buffers_to_string(message.data()));
                    m_changed.notify_all();
                }
                message.clear();
                if (ec)
                    reading = false;
                else
                    read_next();
            });
        };
        read_next();

        auto next_notification = std::chrono::steady_clock::now();
        while (reading && !wait_for_release(10ms)) {
            if (chatter && !writing && std::chrono::steady_clock::now() >= next_notification) {
                writing = true;
                next_notification += 50ms;
                ws.async_write(net::buffer(notification), [&](beast::error_code, std::size_t) { writing = false; });
            }
            ioc.restart();
            ioc.run_for(20ms);
        }
        beast::error_code ignored;
        beast::get_lowest_layer(ws).close(ignored);
        while (reading || writing) {
            ioc.restart();
            ioc.run_for(20ms);
        }
    }

    void mark_ready()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_ready;
        m_changed.notify_all();
    }

    void wait_for_release()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_changed.wait(lock, [this] { return m_released; });
    }

    bool wait_for_release(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, timeout, [this] { return m_released; });
    }

    const Behavior m_behavior;
    const bool m_tls;
    ssl::context m_tls_context{ssl::context::tls_server};
    net::io_context m_accept_ioc;
    tcp::acceptor m_acceptor{m_accept_ioc, {net::ip::make_address("127.0.0.1"), 0}};
    std::atomic<bool> m_stopping{false};
    std::thread m_accept_thread;
    std::vector<std::thread> m_connections;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    int m_ready         = 0;
    int m_http_requests = 0;
    int m_metadata_requests = 0;
    std::optional<double> m_estimated_time;
    std::string m_api_key;
    int m_http_hung_up  = 0;
    int m_close_frames  = 0;
    bool m_released     = false;
    nlohmann::json m_disk_usage = {{"total", 8e9}, {"used", 2e9}, {"free", 6e9}};
    nlohmann::json m_initial_status;
    nlohmann::json m_stream_status = {{"print_stats", {{"state", "standby"}}}};
    nlohmann::json m_lane_data;
    bool m_stall_lane_data = false;
    bool m_fail_lane_data  = false;
    int m_lane_requests    = 0;
    nlohmann::json m_object_list;
    std::string m_upload;
    std::string m_upload_reply = "{}";
    std::string m_script;
    std::vector<std::string> m_ws_messages;
    std::string m_last_path;
    std::string m_last_auth;
    nlohmann::json m_print_start;
    bool m_reject_print_start = false;
};

// Records when the agent dispatches a status report.
class Reports
{
public:
    void attach(StreamAgent& agent)
    {
        agent.set_on_local_message_fn([this](std::string, std::string) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_times.push_back(std::chrono::steady_clock::now());
            m_changed.notify_all();
        });
    }

    bool wait_for(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_times.size() >= count; });
    }

    std::vector<std::chrono::steady_clock::time_point> times()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_times;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::vector<std::chrono::steady_clock::time_point> m_times;
};

// A printer and a stream agent connected to it.
struct StreamFixture
{
    explicit StreamFixture(Behavior behavior, bool tls = false) : printer(behavior, tls) {}

    // Runs before the members are destroyed, so the agent's destructor never joins a stream the printer still holds open.
    ~StreamFixture() { printer.release(); }

    void start() { agent.start_status_stream("printer", printer.base_url(), ""); }

    // Stops the stream, giving it `limit` to return before the printer hangs up on it.
    bool stops_within(std::chrono::milliseconds limit)
    {
        auto stopped       = std::async(std::launch::async, [this] { agent.stop_status_stream(); });
        const bool in_time = stopped.wait_for(limit) == std::future_status::ready;
        printer.release();
        stopped.wait();
        return in_time;
    }

    FakePrinter printer;
    StreamAgent agent{""};
};

PrinterConnectionParams connection_to(const FakePrinter& printer)
{
    PrinterConnectionParams params;
    params.dev_id = "printer";
    params.host   = printer.host();
    params.port   = printer.port();
    return params;
}

// Destroys the agent, giving it `limit` to return.
template<class Agent> bool destroys_within(std::unique_ptr<Agent>& agent, std::chrono::milliseconds limit)
{
    auto destroyed = std::async(std::launch::async, [&] { agent.reset(); });
    return destroyed.wait_for(limit) == std::future_status::ready;
}

// Uploads to a printer without connecting to it, and records the file it is told to print.
class UploadAgent : public MoonrakerPrinterAgent
{
public:
    explicit UploadAgent(const FakePrinter& printer) : MoonrakerPrinterAgent("") { device_info.base_url = printer.base_url(); }
    std::string printed;
    bool        takes_3mf = false;

protected:
    bool accepts_3mf() const override { return takes_3mf; }

    bool print_uploaded_file(const PrintParams& params, const std::string& filename) override
    {
        printed = filename;
        return MoonrakerPrinterAgent::print_uploaded_file(params, filename);
    }
};

// Writes a .gcode.3mf holding one line of G-code for each of the given plate numbers.
void write_bundle(const std::string& path, const std::vector<std::string>& plates)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    REQUIRE(open_zip_writer(&zip, path));
    for (const std::string& plate : plates) {
        const std::string gcode = "; plate " + plate + "\n";
        REQUIRE(mz_zip_writer_add_mem(&zip, ("Metadata/plate_" + plate + ".gcode").c_str(), gcode.data(), gcode.size(), MZ_DEFAULT_COMPRESSION));
    }
    REQUIRE(mz_zip_writer_finalize_archive(&zip));
    REQUIRE(close_zip_writer(&zip));
}

// Makes a fresh directory the system temp folder for its lifetime, so a test sees only what the agent leaves there.
class ScopedSystemTemp : public ScopedTemporaryDir
{
public:
    ScopedSystemTemp() : ScopedTemporaryDir("moonraker-temp")
    {
#ifdef _WIN32
        const std::string dir = boost::nowide::narrow(path().wstring());
#else
        const std::string dir = string();
#endif
        for (const char* name : {"TMP", "TEMP", "TMPDIR"}) {
            const char* value = boost::nowide::getenv(name);
            m_saved.emplace_back(name, value ? std::optional<std::string>(value) : std::nullopt);
            boost::nowide::setenv(name, dir.c_str(), 1);
        }
    }
    ~ScopedSystemTemp()
    {
        for (const auto& [name, value] : m_saved) {
            if (value)
                boost::nowide::setenv(name.c_str(), value->c_str(), 1);
            else
                boost::nowide::unsetenv(name.c_str());
        }
    }

private:
    std::vector<std::pair<std::string, std::optional<std::string>>> m_saved;
};

} // namespace

TEST_CASE("Moonraker discovery waits for a complete device identity", "[MoonrakerPrinterAgent][Discovery]")
{
    DiscoveryAgent agent("");
    unsigned announcements = 0;
    nlohmann::json announcement;
    agent.set_on_ssdp_msg_fn([&](std::string payload) {
        ++announcements;
        announcement = nlohmann::json::parse(payload);
    });

    agent.start_discovery(true, false);
    REQUIRE(announcements == 0);
    REQUIRE(agent.fetch_count == 0);

    agent.device_info.dev_id = "127.0.0.1:7125";
    agent.device_info.dev_ip = "127.0.0.1";
    agent.device_info.base_url = "http://127.0.0.1:7125";
    agent.device_info.model_name = "Test model";
    agent.start_discovery(true, false);
    REQUIRE(announcements == 1);
    REQUIRE(agent.fetch_count == 0);
    REQUIRE(announcement.at("dev_id") == agent.device_info.dev_id);
    REQUIRE(announcement.at("dev_ip") == "127.0.0.1:7125");
    REQUIRE(announcement.at("dev_name") == "Test model");
}

TEST_CASE("Binding another address does not reuse the connected printer's identity", "[MoonrakerPrinterAgent][Bind]")
{
    // The agent was last connected to .5; binding .23 must not return .5's cached identity.
    DiscoveryAgent agent("");
    agent.device_info.dev_id     = "192.168.1.5";
    agent.device_info.dev_ip     = "192.168.1.5";
    agent.device_info.base_url   = "http://192.168.1.5";
    agent.device_info.dev_name   = "Qidi Q2 at .5";
    agent.device_info.model_id   = "qidi_q2";
    agent.device_info.model_name = "Qidi Q2";
    agent.device_info.version    = "01.02.03";

    detectResult detect;
    REQUIRE(agent.bind_detect("192.168.1.23", "secure", detect) == BAMBU_NETWORK_SUCCESS);

    CHECK(detect.dev_id == "192.168.1.23");
    CHECK(detect.dev_name == "192.168.1.23");
    CHECK(detect.model_id.empty());
    CHECK(detect.version.empty());
    CHECK(detect.connect_type == "lan");
    CHECK(detect.bind_state == "free");
}

TEST_CASE("A binding address is normalized like a preset's print host", "[MoonrakerPrinterAgent][Bind]")
{
    const auto [entered, expected] = GENERATE(table<std::string, std::string>({
        {"192.168.1.23", "192.168.1.23"},
        {"192.168.1.23:7125", "192.168.1.23:7125"},
        {"http://192.168.1.23", "192.168.1.23"},
        {"https://192.168.1.23:7126", "192.168.1.23:7126"},
        {"http://192.168.1.23:7125/printer", "192.168.1.23:7125"},
    }));
    CAPTURE(entered);

    DiscoveryAgent agent("");
    detectResult detect;
    REQUIRE(agent.bind_detect(entered, "secure", detect) == BAMBU_NETWORK_SUCCESS);
    CHECK(detect.dev_id == expected);
}

TEST_CASE("Binding the connected address does not reuse cached metadata", "[MoonrakerPrinterAgent][Bind]")
{
    DiscoveryAgent agent("");
    agent.device_info.dev_id   = "192.168.1.23:7125";
    agent.device_info.dev_ip   = "192.168.1.23";
    agent.device_info.dev_name = "Qidi Q2";
    agent.device_info.model_id = "qidi_q2";
    agent.device_info.version  = "01.02.03";

    detectResult detect;
    REQUIRE(agent.bind_detect("http://192.168.1.23:7125/printer", "secure", detect) == BAMBU_NETWORK_SUCCESS);

    CHECK(detect.dev_id == "192.168.1.23:7125");
    CHECK(detect.dev_name == "192.168.1.23:7125");
    CHECK(detect.model_id.empty());
    CHECK(detect.version.empty());
    CHECK(agent.device_info.dev_name == "Qidi Q2");
    CHECK(agent.device_info.model_id == "qidi_q2");
    CHECK(agent.device_info.version == "01.02.03");
}

TEST_CASE("A Moonraker printer's web address includes its configured port", "[MoonrakerPrinterAgent][WebUrl]")
{
    DiscoveryAgent agent("");
    agent.device_info.dev_id   = "192.168.1.23:7125";
    agent.device_info.dev_ip   = "192.168.1.23";
    agent.device_info.use_ssl  = false;

    CHECK(agent.get_printer_web_url("192.168.1.23:7125") == "http://192.168.1.23");
    CHECK(agent.get_printer_web_url("192.168.1.24:7125").empty());

    agent.device_info.port = "7125";
    CHECK(agent.get_printer_web_url("192.168.1.23:7125") == "http://192.168.1.23:7125");

    agent.device_info.dev_ip  = "printer.local";
    agent.device_info.use_ssl = true;
    CHECK(agent.get_printer_web_url("192.168.1.23:7125") == "https://printer.local:7125");

    // An IPv6 literal keeps its brackets, whether the connection stored them or not.
    agent.device_info.dev_ip = "fe80::1";
    CHECK(agent.get_printer_web_url("192.168.1.23:7125") == "https://[fe80::1]:7125");
    agent.device_info.dev_ip = "[fe80::1]";
    CHECK(agent.get_printer_web_url("192.168.1.23:7125") == "https://[fe80::1]:7125");

    REQUIRE(agent.disconnect_printer() == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.get_printer_web_url("192.168.1.23:7125").empty());
}

TEST_CASE("A Moonraker web page uses its matching preset's separate web UI address",
          "[MoonrakerPrinterAgent][WebUrl][Regression]")
{
    const auto [web_ui, expected] = GENERATE(table<std::string, std::string>({
        {"http://192.168.1.23", "http://192.168.1.23"},
        {"https://fluidd.local:8443/printer/", "https://fluidd.local:8443/printer/"},
        {"192.168.1.23:8080/fluidd", "http://192.168.1.23:8080/fluidd"},
        {"", "http://192.168.1.23:7125"},
    }));
    CAPTURE(web_ui);
    PresetBundle bundle;
    auto config = bundle.printers.default_preset().config;
    config.set_key_value("printer_agent", new ConfigOptionString("moonraker"));
    config.set_key_value("print_host", new ConfigOptionString("http://192.168.1.23:7125"));
    config.set_key_value("print_host_webui", new ConfigOptionString(web_ui));
    bundle.printers.load_preset("", "Connected printer", config, true);

    DiscoveryAgent agent("");
    agent.device_info.dev_id = "192.168.1.23:7125";
    agent.device_info.dev_ip = "192.168.1.23";
    agent.device_info.port = "7125";
    agent.device_info.base_url = "http://192.168.1.23:7125";
    CHECK(agent.get_printer_web_url(agent.device_info.dev_id, &bundle) == expected);
    CHECK(agent.device_info.base_url == "http://192.168.1.23:7125");
    CHECK(agent.device_info.port == "7125");
    CHECK(agent.get_printer_web_url("192.168.1.24:7125", &bundle).empty());
    REQUIRE(agent.disconnect_printer() == BAMBU_NETWORK_SUCCESS);
    CHECK(agent.get_printer_web_url("192.168.1.23:7125", &bundle).empty());
}

TEST_CASE("A Moonraker web page does not inherit an unrelated edited preset's address",
          "[MoonrakerPrinterAgent][WebUrl][Regression]")
{
    const bool has_matching_preset = GENERATE(false, true);
    const auto [other_host, other_port, other_agent] = GENERATE(table<std::string, std::string, std::string>({
        {"http://192.168.1.24:7125", "", "moonraker"},
        {"http://192.168.1.23:7126", "", "moonraker"},
        {"http://192.168.1.23:7125", "", "orca"},
    }));
    PresetBundle bundle;
    auto config = bundle.printers.default_preset().config;
    config.set_key_value("printer_agent", new ConfigOptionString("moonraker"));
    config.set_key_value("print_host", new ConfigOptionString("http://192.168.1.23"));
    config.set_key_value("printhost_port", new ConfigOptionString("7125"));
    config.set_key_value("print_host_webui", new ConfigOptionString("http://192.168.1.23:8080"));
    if (has_matching_preset)
        bundle.printers.load_preset("", "Connected printer", config, false);
    config.set_key_value("print_host", new ConfigOptionString(other_host));
    config.set_key_value("printhost_port", new ConfigOptionString(other_port));
    config.set_key_value("printer_agent", new ConfigOptionString(other_agent));
    config.set_key_value("print_host_webui", new ConfigOptionString("https://unrelated.local/"));
    bundle.printers.load_preset("", "Other printer", config, true);

    DiscoveryAgent agent("");
    agent.device_info.dev_id = "192.168.1.23:7125";
    agent.device_info.dev_ip = "192.168.1.23";
    agent.device_info.port = "7125";
    CHECK(agent.get_printer_web_url(agent.device_info.dev_id, &bundle) ==
          (has_matching_preset ? "http://192.168.1.23:8080" : "http://192.168.1.23:7125"));
}

TEST_CASE("A matching edited web UI address takes precedence over saved presets",
          "[MoonrakerPrinterAgent][WebUrl][Regression]")
{
    PresetBundle bundle;
    auto config = bundle.printers.default_preset().config;
    config.set_key_value("printer_agent", new ConfigOptionString("moonraker"));
    config.set_key_value("print_host", new ConfigOptionString("http://192.168.1.23:7125"));
    config.set_key_value("print_host_webui", new ConfigOptionString("http://192.168.1.23"));
    bundle.printers.load_preset("", "Connected printer", config, true);
    bundle.printers.get_edited_preset().config.set_key_value("print_host_webui", new ConfigOptionString("https://fluidd.local:8443/"));

    DiscoveryAgent agent("");
    agent.device_info.dev_id = "192.168.1.23:7125";
    agent.device_info.dev_ip = "192.168.1.23";
    agent.device_info.port = "7125";
    CHECK(agent.get_printer_web_url(agent.device_info.dev_id, &bundle) == "https://fluidd.local:8443/");
    bundle.printers.get_edited_preset().config.set_key_value("print_host_webui", new ConfigOptionString(""));
    CHECK(agent.get_printer_web_url(agent.device_info.dev_id, &bundle) == "http://192.168.1.23:7125");
}

TEST_CASE("Stopping the status stream gives a silent printer no more than its timeouts", "[MoonrakerPrinterAgent][StatusStream]")
{
    // An open websocket gets the 200 ms close timeout, and a stalled object list request up to 1 s of curl progress to see the stop.
    const auto [behavior, limit] = GENERATE(table<Behavior, std::chrono::milliseconds>({
        {Behavior::SilentBeforeHandshake, 500ms},
        {Behavior::Silent, 1000ms},
        {Behavior::StallsObjectList, 2000ms},
    }));
    CAPTURE(static_cast<int>(behavior));

    StreamFixture f(behavior);
    f.agent.ws_timings.close = 200ms;
    f.start();
    REQUIRE(f.printer.wait_for_ready_connections(1));

    CHECK(f.stops_within(limit));
}

TEST_CASE("Stopping the status stream sends the printer a close frame", "[MoonrakerPrinterAgent][StatusStream]")
{
    // A stop while the stream reads, and one while it waits on the object list request.
    const Behavior behavior = GENERATE(Behavior::AnswersPings, Behavior::StallsObjectList);
    CAPTURE(static_cast<int>(behavior));

    StreamFixture f(behavior);
    f.start();
    REQUIRE(f.printer.wait_for_ready_connections(1));

    CHECK(f.stops_within(3s));
    CHECK(f.printer.close_frames() == 1);
}

TEST_CASE("Stopping the status stream does not wait out the reconnect delay", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::HangsUp);
    f.agent.ws_timings.reconnect_delay = 10s;
    f.start();
    REQUIRE(f.printer.wait_for_ready_connections(1));
    // Lets the stream reach its reconnect wait.
    std::this_thread::sleep_for(200ms);

    CHECK(f.stops_within(3s));
}

TEST_CASE("The status stream reconnects when the printer stops answering", "[MoonrakerPrinterAgent][StatusStream]")
{
    // An unanswered close ends at whichever of the handshake and close timeouts is shorter.
    const auto [behavior, handshake, close] = GENERATE(table<Behavior, std::chrono::milliseconds, std::chrono::milliseconds>({
        {Behavior::Silent, 300ms, 1000ms},
        {Behavior::IgnoresClose, 300ms, 1000ms},
        {Behavior::IgnoresClose, 1000ms, 200ms},
    }));
    CAPTURE(static_cast<int>(behavior), handshake.count(), close.count());

    StreamFixture f(behavior);
    f.agent.ws_timings.handshake       = handshake;
    f.agent.ws_timings.close           = close;
    f.agent.ws_timings.idle            = 400ms;
    f.agent.ws_timings.reconnect_delay = 20ms;
    f.start();

    CHECK(f.printer.wait_for_ready_connections(2));
    CHECK(f.stops_within(3s));
}

TEST_CASE("The status stream reconnects at the shortest delay while the printer answers", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::HangsUp);
    f.agent.ws_timings.reconnect_delay = 50ms;
    f.start();

    // Twelve 50 ms waits; a backoff that kept doubling would need over 10 s.
    CHECK(f.printer.wait_for_ready_connections(12, 3s));
    CHECK(f.stops_within(3s));
}

TEST_CASE("The status stream keeps retrying a printer that never answers", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::HangsUpWithoutAnswer);
    f.agent.ws_timings.reconnect_delay = 1ms;
    f.start();

    // The backoff stops doubling at 32 ms, so 20 attempts take well under the wait.
    CHECK(f.printer.wait_for_ready_connections(20));
    CHECK(f.stops_within(3s));
}

TEST_CASE("A callback on the stream thread can stop the status stream", "[MoonrakerPrinterAgent][StatusStream]")
{
    std::promise<void> stopped;
    std::once_flag stopped_once;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.set_on_local_message_fn([&](std::string, std::string) {
        std::call_once(stopped_once, [&] {
            f.agent.stop_status_stream();
            stopped.set_value();
        });
    });
    f.start();

    REQUIRE(stopped.get_future().wait_for(5s) == std::future_status::ready);
    CHECK(f.stops_within(3s));
}

TEST_CASE("Status reports tell the send dialog whether the gcodes storage has free space", "[MoonrakerPrinterAgent][StatusStream]")
{
    auto [disk_usage, has_storage] = GENERATE(table<nlohmann::json, bool>({
        {{{"total", 8e9}, {"used", 2e9}, {"free", 6e9}}, true},
        {{{"total", 8e9}, {"used", 8e9}, {"free", 0}}, false},
        {nullptr, false},
    }));
    CAPTURE(disk_usage.dump());

    std::promise<std::string> first_report;
    std::once_flag reported;
    StreamFixture f(Behavior::AnswersPings);
    f.printer.set_gcodes_listing(disk_usage);
    f.agent.set_on_local_message_fn([&](std::string, std::string payload) {
        std::call_once(reported, [&] { first_report.set_value(payload); });
    });
    f.start();

    auto report = first_report.get_future();
    REQUIRE(report.wait_for(5s) == std::future_status::ready);
    const nlohmann::json print = nlohmann::json::parse(report.get()).at("print");
    // MachineObject reads the storage state from "sdcard" and then again from home_flag bits 8-9.
    CHECK(print.at("sdcard") == has_storage);
    CHECK(((print.at("home_flag").get<int>() >> 8) & 0x3) == (has_storage ? DevStorage::HAS_SDCARD_NORMAL : DevStorage::NO_SDCARD));
    CHECK(f.stops_within(3s));
}

TEST_CASE("The first status report on connecting already tells whether the gcodes storage has free space",
          "[MoonrakerPrinterAgent][Connect]")
{
    std::promise<nlohmann::json> first_report;
    std::once_flag reported;
    // The websocket never reports a status, so the only report is the one made on connecting
    StreamFixture f(Behavior::AnswersPingsWithoutStatus);
    f.printer.set_initial_status({{"print_stats", {{"state", "standby"}}}});
    f.agent.set_on_local_message_fn([&](std::string, std::string payload) {
        const nlohmann::json message = nlohmann::json::parse(payload);
        if (message.contains("print"))
            std::call_once(reported, [&] { first_report.set_value(message.at("print")); });
    });
    f.agent.connect_printer(connection_to(f.printer));

    auto report = first_report.get_future();
    REQUIRE(report.wait_for(5s) == std::future_status::ready);
    const nlohmann::json print = report.get();
    CHECK(print.at("sdcard") == true);
    CHECK(((print.at("home_flag").get<int>() >> 8) & 0x3) == DevStorage::HAS_SDCARD_NORMAL);
    f.agent.disconnect_printer();
}

TEST_CASE("Status reports keep the filament level display on once a slot reported a level", "[MoonrakerPrinterAgent][StatusStream]")
{
    const bool reports_level = GENERATE(false, true);
    CAPTURE(reports_level);

    std::promise<std::string> first_report;
    std::once_flag reported;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.reports_filament_level.store(reports_level);
    f.agent.set_on_local_message_fn([&](std::string, std::string payload) {
        std::call_once(reported, [&] { first_report.set_value(payload); });
    });
    f.start();

    auto report = first_report.get_future();
    REQUIRE(report.wait_for(5s) == std::future_status::ready);
    const nlohmann::json print = nlohmann::json::parse(report.get()).at("print");
    // MachineObject sets the display from home_flag bit 7 on every report, so a clear bit hides the levels.
    CHECK((((print.at("home_flag").get<int>() >> 7) & 0x1) == 1) == reports_level);
    CHECK(f.stops_within(3s));
}

TEST_CASE("The status stream keeps re-reading the printer's free space", "[MoonrakerPrinterAgent][StatusStream]")
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<bool> storage_reports;
    // Chatters sends a message every 50 ms, which the stream re-reads the free space after
    StreamFixture f(Behavior::Chatters);
    f.agent.ws_timings.storage_check = 100ms;
    f.printer.set_gcodes_listing({{"total", 8e9}, {"used", 8e9}, {"free", 0}});
    f.agent.set_on_local_message_fn([&](std::string, std::string payload) {
        std::lock_guard<std::mutex> lock(mutex);
        storage_reports.push_back(nlohmann::json::parse(payload).at("print").at("sdcard").get<bool>());
        changed.notify_all();
    });
    const auto wait_for_storage = [&](bool has_storage) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, 5s, [&] { return !storage_reports.empty() && storage_reports.back() == has_storage; });
    };
    f.start();
    REQUIRE(wait_for_storage(false));

    f.printer.set_gcodes_listing({{"total", 8e9}, {"used", 2e9}, {"free", 6e9}});
    REQUIRE(wait_for_storage(true));

    // A listing without disk usage cannot be checked, which counts as no storage
    f.printer.set_gcodes_listing(nullptr);
    CHECK(wait_for_storage(false));
    CHECK(f.stops_within(3s));
}

TEST_CASE("A quiet printer that is still up keeps reporting its status", "[MoonrakerPrinterAgent][StatusStream]")
{
    Reports reports;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.idle      = 400ms;
    f.agent.ws_timings.heartbeat = 300ms;
    reports.attach(f.agent);
    f.start();

    // The status the printer sent, then two heartbeats.
    REQUIRE(reports.wait_for(3));
    const auto times = reports.times();
    // The steady clock is compared in whole milliseconds, so allow 1 ms of rounding.
    CHECK(times[1] - times[0] >= 299ms);
    CHECK(times[2] - times[1] >= 299ms);
    CHECK(f.stops_within(3s));
}

TEST_CASE("The status stream reports a printer's status over TLS", "[MoonrakerPrinterAgent][StatusStream]")
{
    Reports reports;
    StreamFixture f(Behavior::AnswersPings, true);
    reports.attach(f.agent);
    f.start();

    CHECK(reports.wait_for(1));
    CHECK(f.stops_within(3s));
    CHECK(f.printer.close_frames() == 1);
}

TEST_CASE("The status stream sends no heartbeat while the printer has nothing new to report", "[MoonrakerPrinterAgent][StatusStream]")
{
    const Behavior behavior = GENERATE(Behavior::Chatters, Behavior::AnswersPingsWithoutStatus);
    CAPTURE(static_cast<int>(behavior));

    Reports reports;
    StreamFixture f(behavior);
    f.agent.ws_timings.idle      = 400ms;
    f.agent.ws_timings.heartbeat = 800ms;
    reports.attach(f.agent);
    f.start();
    REQUIRE(f.printer.wait_for_ready_connections(1));

    // The chattering printer's status, and nothing from the one that never sent a status.
    const std::size_t expected = behavior == Behavior::Chatters ? 1 : 0;
    std::this_thread::sleep_for(1500ms);
    CHECK(reports.times().size() == expected);
    CHECK(f.stops_within(3s));
}

TEST_CASE("A disconnect during the connection queries keeps the status stream from starting", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::StallsHttp);
    f.agent.connect_printer(connection_to(f.printer));
    REQUIRE(f.printer.wait_for_http_requests(1));

    f.agent.disconnect_printer();
    f.printer.release();
    // The query has returned once the printer hangs up on it, and a stream would connect right after.
    REQUIRE(f.printer.wait_for_http_hang_ups(1));
    CHECK_FALSE(f.printer.wait_for_ready_connections(1, 500ms));
}

TEST_CASE("Destroying the agent waits for the connection threads it superseded", "[MoonrakerPrinterAgent][Connect]")
{
    FakePrinter printer(Behavior::StallsHttp);
    const auto fetches_returned = std::make_shared<std::atomic<int>>(0);
    auto agent                  = std::make_unique<ConnectAgent>("");
    agent->fetches_returned     = fetches_returned;

    agent->connect_printer(connection_to(printer));
    REQUIRE(printer.wait_for_http_requests(1));
    agent->connect_printer(connection_to(printer));
    REQUIRE(printer.wait_for_http_requests(2));
    agent->disconnect_printer();

    // The stalled queries see the change within 1 s of curl progress.
    CHECK(destroys_within(agent, 2s));
    CHECK(*fetches_returned == 2);
}

TEST_CASE("Destroying the agent stops a stalled status query", "[MoonrakerPrinterAgent][Connect]")
{
    FakePrinter printer(Behavior::StallsHttp);
    auto agent = std::make_unique<StreamAgent>("");
    agent->connect_printer(connection_to(printer));
    REQUIRE(printer.wait_for_http_requests(1));

    // The stalled query sees the change within 1 s of curl progress.
    CHECK(destroys_within(agent, 2s));
}

TEST_CASE("A connection the printer refuses at first is retried", "[MoonrakerPrinterAgent][Connect]")
{
    FakePrinter printer(Behavior::AnswersPings);
    RefusedAgent agent("");
    agent.refusals                   = 2;
    agent.ws_timings.reconnect_delay = 10ms;
    agent.connect_printer(connection_to(printer));

    // The status stream starts only once a device info query succeeds.
    CHECK(printer.wait_for_ready_connections(1));
    CHECK(agent.fetches == 3);
    printer.release();
}

TEST_CASE("Destroying the agent does not wait out a connection retry's delay", "[MoonrakerPrinterAgent][Connect]")
{
    FakePrinter printer(Behavior::AnswersPings);
    auto agent                        = std::make_unique<RefusedAgent>("");
    agent->refusals                   = 1;
    agent->ws_timings.reconnect_delay = 10s;
    agent->connect_printer(connection_to(printer));
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (agent->fetches == 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    REQUIRE(agent->fetches == 1);

    CHECK(destroys_within(agent, 1s));
}

TEST_CASE("A .gcode.3mf goes to the printer as the printed plate's G-code unless the printer takes 3MF", "[MoonrakerPrinterAgent][Upload]")
{
    const bool takes_3mf = GENERATE(false, true);
    const std::string directory = GENERATE("", "Models/Tests R\xC3\xA9glage");
    CAPTURE(takes_3mf, directory);
    const std::string name = takes_3mf ? "Cube.gcode.3mf" : "Cube.gcode";
    const std::string remote_path = directory.empty() ? name : directory + '/' + name;

    ScopedTemporaryDir dir("moonraker-upload");
    const std::string bundle = (dir.path() / ".1234.0.3mf").string();
    write_bundle(bundle, {"1", "2"});
    ScopedSystemTemp temp;
    REQUIRE(boost::filesystem::equivalent(boost::filesystem::temp_directory_path(), temp.path()));

    FakePrinter printer(Behavior::AnswersPings);
    printer.set_upload_reply(nlohmann::json{{"item", {{"path", remote_path}}}}.dump());
    UploadAgent agent(printer);
    agent.takes_3mf = takes_3mf;
    PrintParams params{};
    params.filename    = bundle;
    params.plate_index = 2;
    std::string job = directory.empty() ? "Cube" : directory + "/Cube";
    REQUIRE(agent.supports_upload_directories());
    if (!directory.empty())
        CHECK_FALSE(split_upload_path(job, params.ftp_folder, false));
    REQUIRE(split_upload_path(job, params.ftp_folder, true));
    CHECK(params.ftp_folder == directory);
    CHECK(job == "Cube");

    SECTION("Print plate")
    {
        params.project_name = "Cube";
        REQUIRE(agent.start_local_print(params, nullptr, nullptr) == BAMBU_NETWORK_SUCCESS);
        CHECK(agent.printed == remote_path);
        CHECK(printer.print_start() == nlohmann::json{{"filename", remote_path}});
        CHECK(printer.script().empty());
    }
    SECTION("Send to printer")
    {
        params.project_name = "Cube.gcode.3mf";
        REQUIRE(agent.start_send_gcode_to_sdcard(params, nullptr, nullptr, nullptr) == BAMBU_NETWORK_SUCCESS);
        CHECK(agent.printed.empty());
        CHECK(printer.print_start().is_null());
        CHECK(printer.script().empty());
    }

    const std::string upload = printer.upload();
    CHECK(upload.find("filename=\"" + name + "\"") != std::string::npos);
    if (directory.empty())
        CHECK(upload.find("name=\"path\"") == std::string::npos);
    else
        CHECK(upload.find("name=\"path\"\r\n\r\n" + directory + "\r\n") != std::string::npos);
    if (takes_3mf) {
        CHECK(upload.find("PK\x03\x04") != std::string::npos);
    } else {
        CHECK(upload.find("; plate 2") != std::string::npos);
        CHECK(upload.find("; plate 1") == std::string::npos);
    }
    // Neither the source folder nor the temp folder keeps an extracted copy
    CHECK(std::distance(boost::filesystem::directory_iterator(dir.path()), boost::filesystem::directory_iterator()) == 1);
    CHECK(boost::filesystem::is_empty(temp.path()));
}

TEST_CASE("Moonraker refuses invalid upload directories without contacting the printer", "[MoonrakerPrinterAgent][Upload]")
{
    const std::string directory = GENERATE("/Models", "../Models", "Models/..", "Models/./PETG", "Models//PETG",
                                           "Models/", "C:/Models", "Models\\PETG", "Models/\"PETG", "Models\nPETG", "Models/#PETG");
    CAPTURE(directory);
    std::string name = directory + "/Cube";
    std::string parsed_directory;
    CHECK_FALSE(split_upload_path(name, parsed_directory, true));
    ScopedTemporaryDir dir("moonraker-upload-directory");
    const std::string bundle = (dir.path() / "source.3mf").string();
    write_bundle(bundle, {"1"});
    FakePrinter printer(Behavior::AnswersPings);
    UploadAgent agent(printer);
    PrintParams params{};
    params.filename = bundle;
    params.plate_index = 1;
    params.project_name = "Cube";
    params.ftp_folder = directory;
    CHECK(agent.start_local_print(params, nullptr, nullptr) != BAMBU_NETWORK_SUCCESS);
    CHECK(agent.start_send_gcode_to_sdcard(params, nullptr, nullptr, nullptr) != BAMBU_NETWORK_SUCCESS);
    CHECK(printer.upload().empty());
    CHECK(printer.print_start().is_null());
    CHECK(printer.script().empty());
}

TEST_CASE("Moonraker does not start a file when the requested upload path is not confirmed", "[MoonrakerPrinterAgent][Upload]")
{
    const std::string reply = GENERATE("{}", R"({"item":{"path":"Cube.gcode"}})", R"({"item":{"path":null}})");
    ScopedTemporaryDir dir("moonraker-upload-directory");
    const std::string bundle = (dir.path() / "source.3mf").string();
    write_bundle(bundle, {"1"});
    FakePrinter printer(Behavior::AnswersPings);
    printer.set_upload_reply(reply);
    UploadAgent agent(printer);
    PrintParams params{};
    params.filename = bundle;
    params.plate_index = 1;
    params.project_name = "Cube";
    params.ftp_folder = "Models/PETG";
    CHECK(agent.start_local_print(params, nullptr, nullptr) != BAMBU_NETWORK_SUCCESS);
    CHECK(agent.start_send_gcode_to_sdcard(params, nullptr, nullptr, nullptr) != BAMBU_NETWORK_SUCCESS);
    CHECK(agent.printed.empty());
    CHECK(printer.print_start().is_null());
    CHECK(printer.script().empty());
}

TEST_CASE("A bundle without the printed plate's G-code is uploaded only when it holds a single plate", "[MoonrakerPrinterAgent][Upload]")
{
    auto [plates, uploaded] = GENERATE(table<std::vector<std::string>, bool>({
        {{"1"}, true},
        {{"1", "3"}, false},
    }));
    CAPTURE(plates.size());

    ScopedTemporaryDir dir("moonraker-upload");
    const std::string bundle = (dir.path() / ".1234.0.3mf").string();
    write_bundle(bundle, plates);

    FakePrinter printer(Behavior::AnswersPings);
    UploadAgent agent(printer);
    PrintParams params{};
    params.filename     = bundle;
    params.plate_index  = 2;
    params.project_name = "Cube";

    const int result = agent.start_local_print(params, nullptr, nullptr);
    CHECK((result == BAMBU_NETWORK_SUCCESS) == uploaded);
    CHECK((printer.upload().find("; plate 1") != std::string::npos) == uploaded);
}

TEST_CASE("The job name reaches the print start as a file name the printer can store and list", "[MoonrakerPrinterAgent][Upload]")
{
    // A long name is cut to fit 255 bytes with room for .gcode.3mf, at a whole 2-byte character
    std::string long_name;
    for (int i = 0; i < 150; ++i)
        long_name += "\xC3\xA9";
    const std::size_t max_stem      = 255 - std::strlen(".gcode.3mf");
    const std::string cut_long_name = long_name.substr(0, max_stem - max_stem % 2);

    auto [job_name, file_name] = GENERATE_COPY(table<std::string, std::string>({
        {"Cable clip #2; v\"3\"*", "Cable clip _2_ v_3__.gcode"},
        {"Bracket 1/2", "Bracket 1_2.gcode"},
        {"A: frame", "A: frame.gcode"},
        {"Bob's", "Bob's.gcode"},
        {"Bob's \"best\" frame (v2) [final] {\xC3\xA9} <x> |y| ?!&%$@=+,~`", "Bob's _best_ frame (v2) [final] {\xC3\xA9} <x> |y| ?!&%$@=+,~`.gcode"},
        {"x\nM104 S300", "x_M104 S300.gcode"},
        {" .Cube", "Cube.gcode"},
        {"", "1234.0.gcode"},
        {long_name, cut_long_name + ".gcode"},
    }));
    CAPTURE(job_name);

    ScopedTemporaryDir dir("moonraker-upload");
    const std::string bundle = (dir.path() / ".1234.0.3mf").string();
    write_bundle(bundle, {"1"});

    FakePrinter printer(Behavior::AnswersPings);
    UploadAgent agent(printer);
    PrintParams params{};
    params.filename     = bundle;
    params.plate_index  = 1;
    params.project_name = job_name;

    REQUIRE(agent.start_local_print(params, nullptr, nullptr) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.upload().find("filename=\"" + file_name + "\"") != std::string::npos);
    CHECK(printer.print_start() == nlohmann::json{{"filename", file_name}});
    CHECK(printer.script().empty());
}

TEST_CASE("A rejected Moonraker print start is reported as a failure", "[MoonrakerPrinterAgent][Upload]")
{
    ScopedTemporaryDir dir("moonraker-upload");
    const std::string bundle = (dir.path() / "source.3mf").string();
    write_bundle(bundle, {"1"});

    FakePrinter printer(Behavior::AnswersPings);
    printer.reject_print_start();
    UploadAgent agent(printer);
    PrintParams params{};
    params.filename = bundle;
    params.plate_index = 1;
    params.project_name = "Cube";

    CHECK(agent.start_local_print(params, nullptr, nullptr) == BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED);
    CHECK(printer.print_start() == nlohmann::json{{"filename", "Cube.gcode"}});
    CHECK(printer.script().empty());
}

TEST_CASE("A file that is not a 3MF is uploaded as it is, named after the job when there is one", "[MoonrakerPrinterAgent][Upload]")
{
    auto [job_name, file_name] = GENERATE(table<std::string, std::string>({
        {"Cube", "Cube.gcode"},
        {"", "part.gcode"},
    }));
    CAPTURE(job_name);

    ScopedTemporaryDir dir("moonraker-upload");
    const boost::filesystem::path gcode = dir.path() / "part.gcode";
    boost::filesystem::ofstream(gcode, std::ios::binary) << "; plain G-code\n";

    FakePrinter printer(Behavior::AnswersPings);
    UploadAgent agent(printer);
    PrintParams params{};
    params.filename     = gcode.string();
    params.project_name = job_name;

    SECTION("Print plate")
    {
        REQUIRE(agent.start_local_print(params, nullptr, nullptr) == BAMBU_NETWORK_SUCCESS);
        CHECK(agent.printed == file_name);
    }
    SECTION("Send to printer")
    {
        REQUIRE(agent.start_send_gcode_to_sdcard(params, nullptr, nullptr, nullptr) == BAMBU_NETWORK_SUCCESS);
    }

    const std::string upload = printer.upload();
    CHECK(upload.find("filename=\"" + file_name + "\"") != std::string::npos);
    CHECK(upload.find("; plain G-code") != std::string::npos);
    CHECK(std::distance(boost::filesystem::directory_iterator(dir.path()), boost::filesystem::directory_iterator()) == 1);
}

// The first camera of a /server/webcams/list answer, or none
CameraInfo first_webcam(const nlohmann::json& webcams, const std::string& base_url)
{
    const std::vector<CameraInfo> cameras = MoonrakerPrinterAgent::parse_webcams(webcams, base_url);
    return cameras.empty() ? CameraInfo{} : cameras.front();
}

TEST_CASE("The camera is the first enabled webcam the player can open", "[MoonrakerPrinterAgent][Camera]")
{
    const std::string base = "http://192.0.2.10:7125";
    const auto pick = [&](nlohmann::json webcams) { return first_webcam({{"webcams", webcams}}, base); };

    SECTION("An MJPEG stream plays as a stream, resolved against the web frontend on the printer's address")
    {
        const auto camera = pick({{{"name", "cam"}, {"service", "mjpegstreamer-adaptive"}, {"stream_url", "/webcam/?action=stream"},
                                   {"snapshot_url", "/webcam/?action=snapshot"}}});
        CHECK(camera.mode == CameraStreamMode::http);
        CHECK(camera.url == "http://192.0.2.10/webcam/?action=stream");
    }
    SECTION("A frontend port other than Moonraker's is kept")
    {
        const auto camera = first_webcam(
            {{"webcams", {{{"service", "mjpegstreamer"}, {"stream_url", "/webcam/?action=stream"}}}}}, "http://192.0.2.10:4408");
        CHECK(camera.url == "http://192.0.2.10:4408/webcam/?action=stream");
    }
    SECTION("An absolute RTSP stream is kept as it is")
    {
        const auto camera = pick({{{"service", "ipstream"}, {"stream_url", "rtsp://192.0.2.11/live"}}});
        CHECK(camera.mode == CameraStreamMode::rtsp);
        CHECK(camera.url == "rtsp://192.0.2.11/live");
    }
    SECTION("A WebRTC camera falls back to its snapshot")
    {
        const auto camera = pick({{{"service", "webrtc-camerastreamer"}, {"stream_url", "/webcam/webrtc"},
                                   {"snapshot_url", "/webcam/snapshot.jpg"}}});
        CHECK(camera.mode == CameraStreamMode::http_snapshot);
        CHECK(camera.url == "http://192.0.2.10/webcam/snapshot.jpg");
    }
    SECTION("A disabled webcam is skipped")
    {
        const auto camera = pick({{{"enabled", false}, {"service", "mjpegstreamer"}, {"stream_url", "/one"}},
                                  {{"service", "mjpegstreamer"}, {"stream_url", "https://cam.example/two"}}});
        CHECK(camera.mode == CameraStreamMode::https);
        CHECK(camera.url == "https://cam.example/two");
    }
    SECTION("A printer behind HTTPS keeps the scheme")
    {
        const auto camera = first_webcam(
            {{"webcams", {{{"service", "mjpegstreamer"}, {"stream_url", "/webcam/?action=stream"}}}}}, "https://printer.example");
        CHECK(camera.mode == CameraStreamMode::https);
        CHECK(camera.url == "https://printer.example/webcam/?action=stream");
    }
    SECTION("A relative URL that carries a URL in its query stays relative")
    {
        const auto camera = pick({{{"service", "mjpegstreamer"}, {"stream_url", "/webcam/?src=http://192.0.2.99/x"}}});
        CHECK(camera.url == "http://192.0.2.10/webcam/?src=http://192.0.2.99/x");
    }
    SECTION("A protocol-relative URL takes the printer's scheme")
    {
        const auto camera = pick({{{"service", "mjpegstreamer"}, {"stream_url", "//192.0.2.12:8080/stream"}}});
        CHECK(camera.url == "http://192.0.2.12:8080/stream");
    }
    SECTION("An RTSPS stream plays as RTSP")
    {
        const auto camera = pick({{{"service", "ipstream"}, {"stream_url", "RTSPS://192.0.2.11/live"}}});
        CHECK(camera.mode == CameraStreamMode::rtsp);
    }
    SECTION("A scheme the player cannot open is never taken")
    {
        CHECK(pick({{{"service", "mjpegstreamer"}, {"stream_url", "file:///etc/passwd"}}}).mode == CameraStreamMode::none);
        CHECK(pick({{{"service", "webrtc-camerastreamer"}, {"stream_url", "/webrtc"}, {"snapshot_url", "smb://192.0.2.13/s.jpg"}}}).mode ==
              CameraStreamMode::none);
        // Nor an RTSP URL as a snapshot
        CHECK(pick({{{"service", "webrtc-camerastreamer"}, {"stream_url", "/webrtc"}, {"snapshot_url", "rtsp://192.0.2.13/s"}}}).mode ==
              CameraStreamMode::none);
        // The next webcam is taken instead
        const auto camera = pick({{{"service", "mjpegstreamer"}, {"stream_url", "javascript:alert(1)"}},
                                  {{"service", "mjpegstreamer"}, {"stream_url", "/two"}}});
        CHECK(camera.url == "http://192.0.2.10/two");
    }
    SECTION("The webcam's flip and rotation give the camera's orientation")
    {
        const auto camera = pick({{{"service", "mjpegstreamer"}, {"stream_url", "/one"}, {"flip_horizontal", true},
                                   {"flip_vertical", true}, {"rotation", 90}}});
        CHECK(camera.orientation.flip_horizontal);
        CHECK(camera.orientation.flip_vertical);
        CHECK(camera.orientation.rotation == 90);
        CHECK(pick({{{"service", "mjpegstreamer"}, {"stream_url", "/one"}}}).orientation.is_identity());
        // A rotation other than a quarter turn, or a value of the wrong type, is none
        const auto odd = pick({{{"service", "mjpegstreamer"}, {"stream_url", "/one"}, {"flip_horizontal", "yes"}, {"rotation", 45}}});
        CHECK(odd.orientation.is_identity());
        // A snapshot camera has its orientation too
        CHECK(pick({{{"service", "webrtc-camerastreamer"}, {"snapshot_url", "/s.jpg"}, {"rotation", 270}}}).orientation.rotation == 270);
    }
    SECTION("No webcam, no camera")
    {
        CHECK(pick(nlohmann::json::array()).mode == CameraStreamMode::none);
        CHECK(first_webcam(nlohmann::json::object(), base).mode == CameraStreamMode::none);
    }
}

TEST_CASE("Status reports carry the layers and the time left", "[MoonrakerPrinterAgent][Status]")
{
    const nlohmann::json status = {
        {"print_stats", {{"state", "printing"}, {"print_duration", 600.0}, {"total_duration", 900.0},
                         {"info", {{"current_layer", 12}, {"total_layer", 48}}}}},
        {"virtual_sdcard", {{"progress", 0.25}}},
    };
    const nlohmann::json print = MoonrakerPrinterAgent::build_print_payload(status, {}, true).at("print");

    CHECK(print.at("layer_num") == 12);
    CHECK(print.at("total_layer_num") == 48);
    CHECK(print.at("mc_percent") == 25);
    // 10 minutes for the first quarter: 30 minutes for the rest
    CHECK(print.at("mc_remaining_time") == 30);
    CHECK(print.at("gcode_state") == "RUNNING");

    const nlohmann::json no_layers = MoonrakerPrinterAgent::build_print_payload({{"print_stats", {{"state", "standby"}}}}, {}, true);
    CHECK_FALSE(no_layers.at("print").contains("total_layer_num"));

    const auto remaining = [](double duration, double progress) {
        const nlohmann::json status = {{"print_stats", {{"state", "printing"}, {"print_duration", duration}}},
                                       {"virtual_sdcard", {{"progress", progress}}}};
        return MoonrakerPrinterAgent::build_print_payload(status, {}, true).at("print").at("mc_remaining_time").get<int>();
    };
    // A job that has not started printing has no time left yet (-1, shown as N/A), so the one before's time left is not kept
    for (const auto& [duration, progress] : {std::pair{0.0, 0.0}, std::pair{0.0, 0.1}, std::pair{30.0, 0.0}}) {
        CAPTURE(duration, progress);
        CHECK(remaining(duration, progress) == -1);
    }
    // A finished file has none left
    CHECK(remaining(600.0, 1.0) == 0);
    CHECK(remaining(0.0, 1.0) == 0);
}

TEST_CASE("The time left follows the slicer's estimate and M73 progress when the printer has them", "[MoonrakerPrinterAgent][Status]")
{
    const auto remaining = [](double duration, double file_progress, std::optional<double> display_progress,
                              std::optional<double> estimated_time) {
        nlohmann::json status = {{"print_stats", {{"state", "printing"}, {"print_duration", duration}}},
                                 {"virtual_sdcard", {{"progress", file_progress}}}};
        if (display_progress)
            status["display_status"] = {{"progress", *display_progress}};
        return MoonrakerPrinterAgent::build_print_payload(status, {}, true, {}, {}, nullptr, estimated_time)
            .at("print")
            .at("mc_remaining_time")
            .get<int>();
    };
    // A QIDI Q2 after its purge line: the file progress over the time spent would say 6.6 hours left, the slicer 30 minutes
    CHECK(remaining(414.0, 0.017, 0.017, 1871.0) == 30);
    CHECK(remaining(414.0, 0.017, 0.017, std::nullopt) == 398);
    // Without M73 progress, or with no usable estimate, the time left is the file progress over the time spent
    CHECK(remaining(600.0, 0.25, std::nullopt, 1871.0) == 30);
    CHECK(remaining(600.0, 0.25, 0.5, 0.0) == 30);
    CHECK(remaining(600.0, 0.25, 0.5, std::numeric_limits<double>::infinity()) == 30);
    CHECK(remaining(600.0, 0.25, -1.0, 1871.0) == 30);
    // A job that has not started printing has no time left yet, and a finished file none
    CHECK(remaining(0.0, 0.0, 0.0, 1871.0) == -1);
    CHECK(remaining(0.0, 0.1, 0.1, 1871.0) == -1);
    CHECK(remaining(600.0, 1.0, 0.5, 1871.0) == 0);
    // M73 progress past the end leaves none
    CHECK(remaining(600.0, 0.5, 1.5, 1871.0) == 0);
}

TEST_CASE("Status reports show the active extruder of a printer with several", "[MoonrakerPrinterAgent][Status]")
{
    const nlohmann::json status = {
        {"toolhead", {{"extruder", "extruder2"}}},
        {"extruder", {{"temperature", 25.0}, {"target", 0.0}}},
        {"extruder2", {{"temperature", 215.0}, {"target", 220.0}}},
    };
    const nlohmann::json print = MoonrakerPrinterAgent::build_print_payload(status, {}, true).at("print");
    CHECK(print.at("nozzle_temper") == 215.0);
    CHECK(print.at("nozzle_target_temper") == 220.0);
}

TEST_CASE("The Device tab's speed levels map to the printer's speed factor and back", "[MoonrakerPrinterAgent][Status]")
{
    CHECK(MoonrakerPrinterAgent::speed_percent_for_level(1) == 50);
    CHECK(MoonrakerPrinterAgent::speed_percent_for_level(4) == 166);
    CHECK(MoonrakerPrinterAgent::speed_percent_for_level(7) == 0);
    CHECK(MoonrakerPrinterAgent::speed_level_for_factor(1.0) == 2);
    CHECK(MoonrakerPrinterAgent::speed_level_for_factor(1.3) == 3);
    CHECK(MoonrakerPrinterAgent::speed_level_for_factor(0.4) == 1);
    // Halfway between two levels: the one nearer standard
    CHECK(MoonrakerPrinterAgent::speed_level_for_factor(0.75) == 2);
    CHECK(MoonrakerPrinterAgent::speed_level_for_factor(1.12) == 2);
    CHECK(MoonrakerPrinterAgent::speed_level_for_factor(1.45) == 3);

    const nlohmann::json status = {{"gcode_move", {{"speed_factor", 1.66}}}};
    CHECK(MoonrakerPrinterAgent::build_print_payload(status, {}, true).at("print").at("spd_lvl") == 4);
}

TEST_CASE("Status reports show the chamber LED or pin as the chamber light and the chamber sensor's temperature", "[MoonrakerPrinterAgent][Status]")
{
    const auto light = [](const nlohmann::json& color_data) {
        const nlohmann::json status = {{"led cavity_led", {{"color_data", color_data}}}};
        return MoonrakerPrinterAgent::build_print_payload(status, {}, true, "led cavity_led").at("print").at("lights_report").at(0);
    };
    CHECK(light({{0, 0, 0, 1}}).at("mode") == "on");
    CHECK(light({{0, 0, 0, 0}}).at("mode") == "off");
    CHECK(light({{0, 0, 0, 0}}).at("node") == "chamber_light");
    const auto pin = [](const nlohmann::json& value) {
        const nlohmann::json status = {{"output_pin caselight", {{"value", value}}}};
        return MoonrakerPrinterAgent::build_print_payload(status, {}, true, "output_pin caselight").at("print").at("lights_report").at(0);
    };
    CHECK(pin(1.0).at("mode") == "on");
    CHECK(pin(0.0).at("mode") == "off");
    CHECK(pin(nullptr).at("mode") == "off");
    // The chamber sensor's temperature, shown because it is reported
    const nlohmann::json chamber = MoonrakerPrinterAgent::build_print_payload(
        {{"temperature_sensor cavity", {{"temperature", 31.5}}}}, {}, true, {}, "temperature_sensor cavity").at("print");
    CHECK(chamber.at("chamber_temper") == 31.5);
    CHECK(chamber.at("support_chamber_temp_display") == true);
    // An agent without a chamber light reports none
    CHECK_FALSE(MoonrakerPrinterAgent::build_print_payload({{"led cavity_led", {{"color_data", {{1, 1, 1, 1}}}}}}, {}, true)
                    .at("print")
                    .contains("lights_report"));
}

TEST_CASE("The chamber sensor is the one named chamber, else one with chamber in its name", "[MoonrakerPrinterAgent][Status]")
{
    const std::string preferred = "temperature_sensor chamber";
    const auto        find      = [&](const std::set<std::string>& objects) { return MoonrakerPrinterAgent::find_chamber_sensor(objects, preferred); };
    CHECK(find({"temperature_sensor chamber_temp", "temperature_sensor chamber"}) == preferred);
    CHECK(find({"extruder", "temperature_sensor Chamber_Temp"}) == "temperature_sensor Chamber_Temp");
    CHECK(find({"heater_generic chamber_heater"}) == "heater_generic chamber_heater");
    CHECK(find({"temperature_fan chamber_fan"}) == "temperature_fan chamber_fan");
    // Only objects that read a temperature, and only by the name after the type
    CHECK(find({"led chamber_light", "fan_generic chamber_fan", "temperature_sensor mcu"}).empty());
    CHECK(find({}).empty());
    // An agent that has no chamber sensor gets none
    CHECK(MoonrakerPrinterAgent::find_chamber_sensor({"temperature_sensor chamber"}, "").empty());
}

TEST_CASE("The printed file's thumbnail is its largest one, in the file's folder", "[MoonrakerPrinterAgent][Status]")
{
    const nlohmann::json metadata = {{"result",
                                      {{"filename", "Toys/dragon 4.gcode"},
                                       {"thumbnails",
                                        {{{"width", 32}, {"height", 32}, {"relative_path", ".thumbs/dragon 4-32x32.png"}},
                                         {{"width", 300}, {"height", 300}, {"relative_path", ".thumbs/dragon 4-300x300.png"}}}}}}};
    CHECK(MoonrakerPrinterAgent::thumbnail_url(metadata, "http://192.0.2.10:7125", "Toys/dragon 4.gcode") ==
          "http://192.0.2.10:7125/server/files/gcodes/Toys/.thumbs/dragon%204-300x300.png");
    CHECK(MoonrakerPrinterAgent::thumbnail_url({{"result", {{"thumbnails", nlohmann::json::array()}}}}, "http://h", "a.gcode").empty());
    CHECK(MoonrakerPrinterAgent::thumbnail_url(nlohmann::json::object(), "http://h", "a.gcode").empty());
    // A size of the wrong type counts as none
    CHECK(MoonrakerPrinterAgent::thumbnail_url({{"result", {{"thumbnails", {{{"width", "big"}, {"relative_path", "a.png"}}}}}}}, "http://h",
                                               "a.gcode") == "http://h/server/files/gcodes/a.png");
}

TEST_CASE("The printed file's thumbnail URL changes with the file's modification time", "[MoonrakerPrinterAgent][Status]")
{
    const auto url = [](const nlohmann::json& modified) {
        nlohmann::json result = {{"thumbnails", {{{"width", 300}, {"height", 300}, {"relative_path", ".thumbs/a.png"}}}}};
        if (!modified.is_null())
            result["modified"] = modified;
        return MoonrakerPrinterAgent::thumbnail_url({{"result", result}}, "http://h", "a.gcode");
    };
    CHECK(url(1700000000) == "http://h/server/files/gcodes/.thumbs/a.png?t=1700000000");
    CHECK(url(1700000000.25) == "http://h/server/files/gcodes/.thumbs/a.png?t=1700000000.25");
    // Without a usable modification time the URL has no query
    for (const nlohmann::json& invalid : {nlohmann::json(), nlohmann::json("1700000000"), nlohmann::json(true),
                                          nlohmann::json(std::numeric_limits<double>::quiet_NaN()),
                                          nlohmann::json(std::numeric_limits<double>::infinity())}) {
        CAPTURE(invalid.dump());
        CHECK(url(invalid) == "http://h/server/files/gcodes/.thumbs/a.png");
    }
}

// Sends G-code to a printer without connecting to it, with the given chamber light.
class CommandAgent : public MoonrakerPrinterAgent
{
public:
    CommandAgent(const FakePrinter& printer, std::string light) : MoonrakerPrinterAgent(""), m_light(std::move(light))
    {
        device_info.base_url = printer.base_url();
    }

    using MoonrakerPrinterAgent::tool_select_tracker;

protected:
    std::string chamber_light() const override { return m_light; }

private:
    std::string m_light;
};

TEST_CASE("The Device tab's speed level reaches the printer as M220", "[MoonrakerPrinterAgent][Command]")
{
    FakePrinter  printer(Behavior::AnswersPings);
    CommandAgent agent(printer, "");
    const auto   speed = [&](const nlohmann::json& param) {
        return agent.send_message("printer", nlohmann::json{{"print", {{"command", "print_speed"}, {"param", param}}}}.dump(), 0, 0);
    };

    CHECK(speed("3") == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("M220 S124"));
    for (const char* invalid : {"0", "5", "-1", "", "abc", "2x", " 2"}) {
        CAPTURE(invalid);
        CHECK(speed(invalid) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    }
}

TEST_CASE("The Device tab switches the chamber LED with every channel, or the chamber light's pin", "[MoonrakerPrinterAgent][Command]")
{
    FakePrinter printer(Behavior::AnswersPings);
    const auto  light = [&](CommandAgent& agent, const nlohmann::json& system) {
        nlohmann::json request = {{"system", system}};
        request["system"]["command"] = "ledctrl";
        return agent.send_message("printer", request.dump(), 0, 0);
    };

    CommandAgent agent(printer, "led chamber");
    CHECK(light(agent, {{"led_node", "chamber_light"}, {"led_mode", "on"}}) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_LED LED=chamber RED=1 GREEN=1 BLUE=1 WHITE=1"));
    CHECK(light(agent, {{"led_node", "chamber_light"}, {"led_mode", "off"}}) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_LED LED=chamber RED=0 GREEN=0 BLUE=0 WHITE=0"));

    // Modes other than on and off, and values of the wrong type
    CHECK(light(agent, {{"led_node", "chamber_light"}, {"led_mode", "flashing"}}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(light(agent, {{"led_node", "chamber_light"}, {"led_mode", 1}}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(light(agent, {{"led_node", "chamber_light"}}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    // Another LED, or a node of the wrong type, is not the chamber light
    CHECK(light(agent, {{"led_node", "work_light"}, {"led_mode", "on"}}) == BAMBU_NETWORK_SUCCESS);
    CHECK(light(agent, {{"led_node", 7}, {"led_mode", "on"}}) == BAMBU_NETWORK_SUCCESS);
    // An agent without a chamber light
    CommandAgent no_light(printer, "");
    CHECK(light(no_light, {{"led_node", "chamber_light"}, {"led_mode", "on"}}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    // None of the refused requests reached the printer
    CHECK(printer.script() == "SET_LED LED=chamber RED=0 GREEN=0 BLUE=0 WHITE=0");

    CommandAgent pin(printer, "output_pin caselight");
    CHECK(light(pin, {{"led_node", "chamber_light"}, {"led_mode", "on"}}) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_PIN PIN=caselight VALUE=1"));
    CHECK(light(pin, {{"led_node", "chamber_light"}, {"led_mode", "off"}}) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_PIN PIN=caselight VALUE=0"));
}

// Sends one JSON-RPC request over the status stream, the first time it is asked.
class RequestAgent : public StreamAgent
{
public:
    using StreamAgent::StreamAgent;

protected:
    std::vector<nlohmann::json> take_ws_requests() override
    {
        if (m_sent.exchange(true))
            return {};
        return {{{"method", "camera.start_monitor"}, {"params", {{"domain", "lan"}, {"interval", 0}}}}};
    }

private:
    std::atomic<bool> m_sent{false};
};

TEST_CASE("The status stream sends an agent's requests to the printer", "[MoonrakerPrinterAgent][StatusStream]")
{
    FakePrinter printer(Behavior::Chatters);
    RequestAgent agent("");
    agent.start_status_stream("printer", printer.base_url(), "");

    // A JSON-RPC request; nlohmann::json writes the keys in order
    CHECK(printer.wait_for_ws_message("\"jsonrpc\":\"2.0\",\"method\":\"camera.start_monitor\""));
    printer.release();
    agent.stop_status_stream();
}

TEST_CASE("The filament objects are read from the status stream once it reported them", "[MoonrakerPrinterAgent][Status]")
{
    const std::set<std::string> names = {"print_task_config", "filament_detect"};
    const nlohmann::json        ptc   = {{"filament_type", {"PLA"}}};
    // A printer without filament_detect needs only print_task_config
    CHECK(MoonrakerPrinterAgent::pick_objects({{"print_task_config", ptc}}, {"print_task_config"}, names) ==
          nlohmann::json{{"print_task_config", ptc}});
    // Not reported yet
    CHECK(MoonrakerPrinterAgent::pick_objects({{"print_task_config", ptc}}, {"print_task_config", "filament_detect"}, names).is_null());
    // The object list could not be read: what the subscription answer reported
    CHECK(MoonrakerPrinterAgent::pick_objects({{"print_task_config", ptc}}, {}, names) == nlohmann::json{{"print_task_config", ptc}});
    CHECK(MoonrakerPrinterAgent::pick_objects({{"print_stats", nlohmann::json::object()}}, {}, names).is_null());
}

// Reports the Snapmaker U1's filament objects, and counts its status stream connections.
class FilamentAgent : public StreamAgent
{
public:
    using StreamAgent::StreamAgent;
    using MoonrakerPrinterAgent::cached_objects;
    std::atomic<int> connections{0};

    std::set<std::string> filament_objects() const override { return {"print_task_config", "filament_detect"}; }

protected:
    void on_status_stream_connected() override { ++connections; }
};

TEST_CASE("The status stream reads lane_data before the UI thread re-reads the trays", "[MoonrakerPrinterAgent][StatusStream]")
{
    // The fake printer lists no objects, so the stream subscribes to its fallback objects
    FakePrinter          printer(Behavior::AnswersPings);
    const nlohmann::json ptc = {{"filament_exist", {true}}, {"filament_type", {"PLA"}}};
    printer.set_stream_status({{"print_stats", {{"state", "standby"}}}, {"print_task_config", ptc}});
    printer.set_lane_data({{"lane1", afc_lane("0", 0)}});

    FilamentAgent agent("");
    // What the printer had been asked when the UI task was queued, and from which thread
    std::promise<std::pair<int, std::thread::id>> queued;
    std::atomic<bool>                             first{true};
    agent.set_queue_on_main_fn([&](std::function<void()>) {
        if (first.exchange(false))
            queued.set_value({printer.lane_requests(), std::this_thread::get_id()});
    });
    agent.start_status_stream("printer", printer.base_url(), "");

    auto task = queued.get_future();
    REQUIRE(task.wait_for(10s) == std::future_status::ready);
    const auto [lane_requests, thread] = task.get();
    CHECK(lane_requests == 1);
    CHECK(thread != std::this_thread::get_id());
    CHECK(printer.wait_for_ws_message("\"print_task_config\":null"));
    CHECK(printer.wait_for_ws_message("\"filament_detect\":null"));
    // The UI task reads the trays from the stream's copy, without the object list
    CHECK(agent.cached_objects(agent.filament_objects()) == nlohmann::json{{"print_task_config", ptc}});

    printer.release();
    agent.stop_status_stream();
}

TEST_CASE("The status stream stops while it reads lane_data", "[MoonrakerPrinterAgent][StatusStream]")
{
    FakePrinter printer(Behavior::AnswersPings);
    printer.set_stream_status({{"print_task_config", {{"filament_exist", {true}}}}});
    printer.stall_lane_data();

    FilamentAgent agent("");
    agent.set_queue_on_main_fn([](std::function<void()>) {});
    agent.start_status_stream("printer", printer.base_url(), "");
    REQUIRE(printer.wait_for_lane_requests(1));

    auto stopped = std::async(std::launch::async, [&] { agent.stop_status_stream(); });
    CHECK(stopped.wait_for(3s) == std::future_status::ready);
    printer.release();
    stopped.wait();
}

TEST_CASE("The trays are left as they are until lane_data can be read", "[MoonrakerPrinterAgent][StatusStream]")
{
    FakePrinter printer(Behavior::Chatters);
    printer.set_stream_status({{"print_task_config", {{"filament_exist", {true}}}}});
    printer.fail_lane_data(true);

    FilamentAgent agent("");
    agent.ws_timings.filament_retry = 50ms;
    std::promise<void> queued;
    std::atomic<int>   tasks{0};
    agent.set_queue_on_main_fn([&](std::function<void()>) {
        if (tasks++ == 0)
            queued.set_value();
    });
    agent.start_status_stream("printer", printer.base_url(), "");

    // The change is not lost: the read is tried again, and nothing reaches the UI thread meanwhile
    REQUIRE(printer.wait_for_lane_requests(2));
    CHECK(tasks.load() == 0);
    // A printer without lane_data answers 404, which is an answer: the trays are re-read
    printer.fail_lane_data(false);
    CHECK(queued.get_future().wait_for(10s) == std::future_status::ready);

    printer.release();
    agent.stop_status_stream();
}

TEST_CASE("Lanes describe the printer's filament only while one holds filament", "[MoonrakerPrinterAgent][LaneData]")
{
    LaneDataAgent agent("");
    // A U1 fed by AFC: its lanes, not the toolheads' own trays
    CHECK(agent.lanes_describe_filament(LaneDataAgent::lane_data({{"lane1", afc_lane("0", 0)}, {"lane2", afc_lane("1", 1, "")}})));
    CHECK(agent.lanes.size() == 2);
    CHECK(agent.max_lane_index == 1);
    // AFC with every lane empty, and the stock firmware without lane_data: the toolheads' own trays
    CHECK_FALSE(agent.lanes_describe_filament(LaneDataAgent::lane_data({{"lane1", afc_lane("0", 0, "")}})));
    CHECK_FALSE(agent.lanes_describe_filament(nullptr));
}

TEST_CASE("The status stream tells the agent of every connection", "[MoonrakerPrinterAgent][StatusStream]")
{
    // The Snapmaker agent asks for the camera picture again on each, as after a printer restart or a switch to another U1
    FakePrinter   printer(Behavior::HangsUp);
    FilamentAgent agent("");
    agent.ws_timings.reconnect_delay = 50ms;
    agent.start_status_stream("printer", printer.base_url(), "");

    CHECK(printer.wait_for_ready_connections(2));
    CHECK(agent.connections.load() >= 2);
    printer.release();
    agent.stop_status_stream();
}

TEST_CASE("The Snapmaker agent keeps the stock camera picture current only while it is shown", "[SnapmakerPrinterAgent][Camera]")
{
    using clock = std::chrono::steady_clock;
    const clock::time_point now = clock::now();
    const clock::time_point never{};

    // Shown just now and never asked: ask
    CHECK(SnapmakerPrinterAgent::camera_request_due(now, now - 1s, never));
    // Asked 20 s ago: not yet
    CHECK_FALSE(SnapmakerPrinterAgent::camera_request_due(now, now - 1s, now - 20s));
    // Asked 50 s ago: again, before the firmware stops renewing the picture
    CHECK(SnapmakerPrinterAgent::camera_request_due(now, now - 1s, now - 50s));
    // Not shown for a while: let it stop
    CHECK_FALSE(SnapmakerPrinterAgent::camera_request_due(now, now - 30s, never));
}

TEST_CASE("The Snapmaker agent lists the Extended firmware's cameras, else the stock camera picture", "[SnapmakerPrinterAgent][Camera]")
{
    const std::string base = "http://192.0.2.10:7125";

    // No webcam listed (stock firmware): the firmware's own camera picture
    const std::string             stock_url = base + SnapmakerPrinterAgent::STOCK_CAMERA_PATH;
    const std::vector<CameraInfo> stock     = SnapmakerPrinterAgent::with_stock_camera({}, stock_url);
    REQUIRE(stock.size() == 1);
    CHECK(stock[0].uid == SnapmakerPrinterAgent::STOCK_CAMERA_UID);
    CHECK(stock[0].mode == CameraStreamMode::http_snapshot);
    CHECK(stock[0].url == stock_url);

    // USB cameras listed (Extended firmware): those, in their order, without the stock picture
    const std::vector<CameraInfo> usb = {{"USB 1", "u1", CameraStreamMode::http, base + "/webcam/?action=stream", {}},
                                         {"USB 2", "u2", CameraStreamMode::http, base + "/webcam2/?action=stream", {}}};
    const std::vector<CameraInfo> listed = SnapmakerPrinterAgent::with_stock_camera(usb, stock_url);
    REQUIRE(listed.size() == 2);
    CHECK(listed[0].uid == "u1");
    CHECK(listed[1].uid == "u2");
}

TEST_CASE("The Snapmaker agent switches the U1's cavity LED as the chamber light", "[SnapmakerPrinterAgent][Command]")
{
    CHECK(std::string(SnapmakerPrinterAgent::CHAMBER_LIGHT) == "led cavity_led");

    FakePrinter  printer(Behavior::AnswersPings);
    CommandAgent agent(printer, SnapmakerPrinterAgent::CHAMBER_LIGHT);
    const nlohmann::json request = {{"system", {{"command", "ledctrl"}, {"led_node", "chamber_light"}, {"led_mode", "on"}}}};
    CHECK(agent.send_message("printer", request.dump(), 0, 0) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_LED LED=cavity_led RED=1 GREEN=1 BLUE=1 WHITE=1"));

    const nlohmann::json status = {{"led cavity_led", {{"color_data", {{0, 0, 0, 1}}}}}};
    CHECK(MoonrakerPrinterAgent::build_print_payload(status, {}, true, SnapmakerPrinterAgent::CHAMBER_LIGHT)
              .at("print")
              .at("lights_report")
              .at(0)
              .at("mode") == "on");
}

// Sends G-code to a printer without connecting to it, with a Qidi printer's heaters.
class QidiHeaterAgent : public MoonrakerPrinterAgent
{
public:
    explicit QidiHeaterAgent(const FakePrinter& printer) : MoonrakerPrinterAgent("") { device_info.base_url = printer.base_url(); }
    using MoonrakerPrinterAgent::start_status_stream;
    using MoonrakerPrinterAgent::stop_status_stream;

protected:
    DeviceHeater              chamber_heater() const override { return QidiPrinterAgent::qidi_chamber_heater(); }
    std::vector<DeviceHeater> filament_box_heaters() const override { return {QidiPrinterAgent::qidi_box_heater()}; }
};

TEST_CASE("The Device tab sets a Qidi printer's chamber and Box heaters up to 65 degrees", "[QidiPrinterAgent][Command]")
{
    // The chamber through Qidi's own macro, which does more than set the heater on some models
    struct Heater { std::string command, field, script; };
    const Heater heater = GENERATE(Heater{"set_ctt", "ctt_val", "M141 S"},
                                   Heater{"set_filament_box_temp", "temp", "SET_HEATER_TEMPERATURE HEATER=heater_box1 TARGET="});
    CAPTURE(heater.command);

    FakePrinter printer(Behavior::AnswersPings);
    const auto  set = [&](MoonrakerPrinterAgent& agent, const nlohmann::json& temp) {
        // The chamber's command has no id, and ignores this one
        return agent.send_message("printer", nlohmann::json{{"print", {{"command", heater.command}, {"id", 0}, {heater.field, temp}}}}.dump(), 0, 0);
    };
    const std::string& script = heater.script;

    QidiHeaterAgent agent(printer);
    CHECK(set(agent, 65) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script(script + "65"));
    CHECK(set(agent, 0) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script(script + "0"));

    for (const nlohmann::json& invalid : {nlohmann::json(66), nlohmann::json(-1), nlohmann::json("50"), nlohmann::json()}) {
        CAPTURE(invalid.dump());
        CHECK(set(agent, invalid) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    }
    // An agent without these heaters
    CommandAgent no_heater(printer, "");
    CHECK(set(no_heater, 50) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    // None of the refused requests reached the printer
    CHECK(printer.script() == script + "0");
}

TEST_CASE("The Device tab sets only a filament box heater the agent has", "[QidiPrinterAgent][Command]")
{
    FakePrinter     printer(Behavior::AnswersPings);
    QidiHeaterAgent agent(printer);
    nlohmann::json  request = {{"print", {{"command", "set_filament_box_temp"}, {"temp", 50}}}};
    CHECK(agent.send_message("printer", request.dump(), 0, 0) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    for (const nlohmann::json& id : {nlohmann::json(1), nlohmann::json(-1), nlohmann::json("0")}) {
        CAPTURE(id.dump());
        request["print"]["id"] = id;
        CHECK(agent.send_message("printer", request.dump(), 0, 0) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    }
    CHECK(printer.script().empty());
}

TEST_CASE("A chamber target below the printer's own minimum is refused", "[QidiPrinterAgent][Command]")
{
    // As on an X-Plus 4, whose Klipper takes 0 or 45 to 65
    const std::string chamber = "heater_generic chamber";
    FakePrinter       printer(Behavior::AnswersPings);
    printer.set_object_list(nlohmann::json::array({chamber}));
    printer.set_initial_status({{"configfile", {{"settings", {{chamber, {{"min_temp", -100.0}, {"target_min_temp", 45.0}}}}}}}});
    QidiHeaterAgent agent(printer);
    agent.start_status_stream("printer", printer.base_url(), "");
    REQUIRE(printer.wait_for_ready_connections(1));

    const auto set = [&](int temp) {
        return agent.send_message("printer", nlohmann::json{{"print", {{"command", "set_ctt"}, {"ctt_val", temp}}}}.dump(), 0, 0);
    };
    CHECK(set(44) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(set(1) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(set(45) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("M141 S45"));
    CHECK(set(0) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("M141 S0"));
    agent.stop_status_stream();
}

TEST_CASE("A heater's lowest target is read from Klipper's configuration", "[MoonrakerPrinterAgent][Status]")
{
    const auto lowest = [](const nlohmann::json& options) {
        return MoonrakerPrinterAgent::heater_min_target({{"heater_generic chamber", options}}, "heater_generic chamber");
    };
    CHECK(lowest({{"min_temp", -100.0}, {"target_min_temp", 45.0}}) == 45);
    CHECK(lowest({{"min_temp", 9.5}, {"target_min_temp", 0.0}}) == 10);
    CHECK(lowest({{"min_temp", -100.0}}) == 0);
    CHECK(lowest({{"target_min_temp", "45"}}) == 0);
    CHECK(MoonrakerPrinterAgent::heater_min_target(nlohmann::json::object(), "heater_generic chamber") == 0);
    CHECK(MoonrakerPrinterAgent::heater_min_target(nullptr, "heater_generic chamber") == 0);
}

TEST_CASE("Status reports show the Qidi Box's heater only while the printer has it", "[QidiPrinterAgent][Status]")
{
    const auto report = [](const nlohmann::json& status, const std::set<std::string>& objects) {
        return MoonrakerPrinterAgent::filament_box_report(status, objects, {QidiPrinterAgent::qidi_box_heater()});
    };
    const std::string    box      = "heater_generic heater_box1";
    const nlohmann::json status   = {{box, {{"temperature", 27.6}, {"target", 50.0}, {"power", 0.4}}}};
    const nlohmann::json expected = nlohmann::json::array({{{"id", 0}, {"temp", 28}, {"target", 50}, {"max", 65}}});
    CHECK(report(status, {"heater_bed", box}) == expected);
    // The object list could not be read
    CHECK(report(status, {}) == expected);
    // The Box was unplugged: the status keeps its last temperatures, but the printer no longer lists it
    CHECK(report(status, {"heater_bed"}).empty());

    // Not reported yet
    CHECK(report(nlohmann::json::object(), {box}).empty());
    CHECK(report({{box, {{"temperature", nullptr}, {"target", 50.0}}}}, {box}).empty());
    // An agent without a Box
    CHECK(MoonrakerPrinterAgent::filament_box_report(status, {box}, {}).empty());

    // A box keeps its id when the one before it is gone
    const nlohmann::json second = MoonrakerPrinterAgent::filament_box_report(status, {box}, {{"heater_generic other", 60}, {box, 65}});
    REQUIRE(second.size() == 1);
    CHECK(second[0].at("id") == 1);
}

TEST_CASE("A Qidi printer's chamber temperature can be set only while the printer has its heater", "[QidiPrinterAgent][Status]")
{
    const std::string    chamber = "heater_generic chamber";
    const nlohmann::json status  = {{chamber, {{"temperature", 31.2}, {"target", 55.0}}}};
    DevConfig            config(nullptr);
    const auto           apply = [&](const std::set<std::string>& objects) {
        MoonrakerPrinterAgent::DeviceHeater heater = QidiPrinterAgent::qidi_chamber_heater();
        heater.min_temp                            = 45;
        const nlohmann::json report                = MoonrakerPrinterAgent::chamber_heater_report(status, objects, heater);
        config.ParseConfig(report);
        return report;
    };
    CHECK(apply({chamber}).at("ctt") == 55);
    CHECK(config.SupportChamberEdit());
    CHECK(config.GetChamberTempEditMin() == 45);
    CHECK(config.GetChamberTempEditMax() == 65);

    // The heater is gone after a reconnect, while the status keeps its last temperatures
    CHECK_FALSE(apply({"temperature_sensor chamber"}).contains("ctt"));
    CHECK_FALSE(config.SupportChamberEdit());

    // An agent without a chamber heater says nothing about it
    CHECK(MoonrakerPrinterAgent::chamber_heater_report(status, {chamber}, {}).empty());
}

TEST_CASE("Moonraker reconnects a saved printer with its own model while another preset is edited",
          "[MoonrakerPrinterAgent][SavedIdentity][Regression]")
{
    AppConfig app_config;
    PresetBundle bundle;
    VendorProfile::PrinterModel saved_model;
    saved_model.name = "Saved printer";
    saved_model.model_id = "saved-model";
    VendorProfile::PrinterModel edited_model;
    edited_model.name = "Edited printer";
    edited_model.model_id = "edited-model";
    bundle.vendors["test"].models = {saved_model, edited_model};
    bundle.printers.get_edited_preset().config.set_key_value("printer_model", new ConfigOptionString(edited_model.name));

    BBLocalMachine machine;
    machine.dev_id = "192.0.2.10:7125";
    machine.dev_ip = machine.dev_id;
    machine.printer_type = saved_model.model_id;
    machine.printer_agent_id = MOONRAKER_PRINTER_AGENT_ID;
    const std::string scenario = GENERATE("Saved model id", "Saved model name", "Unknown saved model",
                                          "Unsaved connection", "Missing app config", "Another agent");
    CAPTURE(scenario);
    bool saved_identity = true;
    bool has_config = true;
    if (scenario == "Saved model name")
        machine.printer_type = saved_model.name;
    if (scenario == "Unknown saved model") {
        machine.printer_type = "custom-model";
        saved_model.model_id = machine.printer_type;
        saved_model.name = machine.printer_type;
    }
    if (scenario == "Unsaved connection")
        saved_identity = false;
    if (scenario == "Missing app config") {
        has_config = false;
        saved_identity = false;
    }
    if (scenario == "Another agent") {
        machine.printer_agent_id = "another-agent";
        saved_identity = false;
    }
    if (scenario != "Unsaved connection")
        app_config.update_local_machine(machine);

    DiscoveryAgent agent("");
    agent.device_info.dev_id = machine.dev_id;
    agent.device_info.dev_ip = machine.dev_ip;
    agent.device_info.base_url = "http://" + machine.dev_ip;
    agent.init_device_model(machine.dev_id, has_config ? &app_config : nullptr, bundle);
    nlohmann::json announcement;
    agent.set_on_ssdp_msg_fn([&](std::string payload) { announcement = nlohmann::json::parse(payload); });
    agent.start_discovery(true, false);
    REQUIRE_FALSE(announcement.is_null());
    CHECK(announcement.at("dev_id") == machine.dev_id);
    CHECK(announcement.at("dev_ip") == machine.dev_ip);
    CHECK(announcement.at("dev_type") == (saved_identity ? saved_model.model_id : edited_model.model_id));
    CHECK(announcement.at("dev_name") == (saved_identity ? saved_model.name : edited_model.name));
    CHECK(agent.fetch_count == 0);
}

TEST_CASE("AFC's lanes are read with their filament and the toolhead each one feeds", "[MoonrakerPrinterAgent][LaneData]")
{
    // As a Snapmaker U1 with five lanes on four toolheads answers.
    const nlohmann::json entries = nlohmann::json::parse(R"({
        "T0": {"color": "#000000", "colors": ["#000000"], "color_mode": "solid", "material": "PLA", "vendor_name": "Bambu Labs Matte PLA",
               "name": "Matte Black", "filament_id": "", "bed_temp": 60, "nozzle_temp": 210, "scan_time": "", "td": "", "lane": "0",
               "extruder_index": 0, "spool_id": 61, "weight": 901.57, "initial_weight": 1000.0},
        "T1": {"color": "#FFFFFF", "colors": ["#FFFFFF"], "color_mode": "solid", "material": "PETG", "vendor_name": "", "name": "",
               "filament_id": "GFG99", "bed_temp": 80, "nozzle_temp": 240, "scan_time": "", "td": "", "lane": "1",
               "extruder_index": 0, "spool_id": 62, "weight": 500.0, "initial_weight": 1000.0},
        "T2": {"material": "PLA", "lane": "2", "extruder_index": 1},
        "T3": {"material": "PLA", "lane": "3", "extruder_index": 2},
        "T4": {"material": "PLA", "lane": "4", "extruder_index": 3}})");
    LaneDataAgent agent("");
    REQUIRE(agent.read_lanes(entries));

    REQUIRE(agent.lanes.size() == 5);
    CHECK(agent.max_lane_index == 4);
    CHECK(agent.lanes[0].has_filament);
    CHECK(agent.lanes[0].tray_type == "PLA");
    CHECK(agent.lanes[0].tray_color == "#000000");
    CHECK(agent.lanes[0].tray_info_idx == "TEST-PLA");
    CHECK(agent.lanes[0].bed_temp == 60);
    CHECK(agent.lanes[0].nozzle_temp == 210);
    CHECK(agent.lanes[1].tray_info_idx == "GFG99");
    CHECK(agent.lane_feeds(4) == "1,1,2,3,4");
}

TEST_CASE("AFC's lane and extruder numbers are read as strings and as numbers", "[MoonrakerPrinterAgent][LaneData]")
{
    const bool lane_as_string     = GENERATE(true, false);
    const bool extruder_as_string = GENERATE(true, false);
    CAPTURE(lane_as_string, extruder_as_string);
    const auto number = [](int value, bool as_string) { return as_string ? nlohmann::json(std::to_string(value)) : nlohmann::json(value); };

    LaneDataAgent agent("");
    REQUIRE(agent.read_lanes({{"T0", afc_lane(number(0, lane_as_string), number(1, extruder_as_string))},
                              {"T1", afc_lane(number(1, lane_as_string), number(0, extruder_as_string))}}));
    CHECK(agent.lane_feeds(2) == "2,1");
}

TEST_CASE("Lanes whose toolhead AFC does not tell give no toolhead list", "[MoonrakerPrinterAgent][LaneData]")
{
    nlohmann::json older_lane = afc_lane("1", 1);
    older_lane.erase("extruder_index");
    const auto [entries, lane_feeds] = GENERATE_COPY(table<nlohmann::json, std::vector<int>>({
        {{{"T0", afc_lane("0", 0)}, {"T1", older_lane}}, {0, -1}},
        // No entry for lane 1.
        {{{"T0", afc_lane("0", 0)}, {"T2", afc_lane("2", 1)}}, {0, -1, 1}},
    }));
    LaneDataAgent agent("");
    REQUIRE(agent.read_lanes(entries));
    REQUIRE(agent.material_units().size() == 1);
    CHECK(agent.material_units().front().lane_feeds == lane_feeds);
    CHECK(agent.lane_feeds(4).empty());
}

TEST_CASE("A lane on an extruder the printer preset does not have gives no toolhead list", "[MoonrakerPrinterAgent][LaneData]")
{
    LaneDataAgent agent("");
    REQUIRE(agent.read_lanes({{"T0", afc_lane("0", 0)}, {"T1", afc_lane("1", 4)}}));
    CHECK(agent.lane_feeds(5) == "1,5");
    CHECK(agent.lane_feeds(4).empty());
}

TEST_CASE("An empty AFC lane keeps its toolhead", "[MoonrakerPrinterAgent][LaneData]")
{
    LaneDataAgent agent("");
    REQUIRE(agent.read_lanes({{"T0", afc_lane("0", 0)}, {"T1", afc_lane("1", 1, "")}}));
    REQUIRE(agent.lanes.size() == 2);
    CHECK(agent.lanes[0].has_filament);
    CHECK_FALSE(agent.lanes[1].has_filament);
    CHECK(agent.lane_feeds(2) == "1,2");
}

TEST_CASE("Lanes keyed by name are numbered by their tool", "[MoonrakerPrinterAgent][LaneData]")
{
    LaneDataAgent agent("");
    REQUIRE(agent.read_lanes({{"lane1", afc_lane("1", 1)}, {"lane2", afc_lane("0", 0)}}));
    CHECK(agent.lane_feeds(2) == "1,2");
}

TEST_CASE("Printers reached through Moonraker get no test upload before a LAN send", "[MoonrakerPrinterAgent][Upload]")
{
    CHECK_FALSE(MoonrakerPrinterAgent("").requires_upload_check());
    CHECK_FALSE(QidiPrinterAgent("").requires_upload_check());
    CHECK_FALSE(SnapmakerPrinterAgent("").requires_upload_check());
    CHECK_FALSE(CrealityPrintAgent("").requires_upload_check());
}

TEST_CASE("A Creality printer opts into the LAN send behaviours only it needs", "[MoonrakerPrinterAgent][CrealityPrintAgent]")
{
    CrealityPrintAgent   creality("");
    MoonrakerPrinterAgent moonraker("");

    // Its status only exists once the agent asks for it.
    CHECK(creality.needs_status_pull_before_ready());
    CHECK_FALSE(moonraker.needs_status_pull_before_ready());
}

TEST_CASE("A Creality CFS is shown under its own name", "[MoonrakerPrinterAgent][CrealityPrintAgent]")
{
    CrealityPrintAgent creality("");
    CHECK(creality.ams_unit_name(0) == "CFS 1");
    CHECK(creality.ams_unit_name(1) == "CFS 2");

    // An agent that has found no box it can command hides the slot refresh button, which would
    // only answer "not supported".
    CHECK(creality.command_ams_refresh_rfid("dev", 0, 0, 1, true) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK_FALSE(creality.supports_ams_slot_refresh());
    CHECK(MoonrakerPrinterAgent("").supports_ams_slot_refresh());
}

class CrealityUploadAgent : public CrealityPrintAgent
{
public:
    using CrealityPrintAgent::CrealityPrintAgent;
    using MoonrakerPrinterAgent::device_info;
};

TEST_CASE("CrealityPrint uploads G-code to /upload/<name> with the Bearer header", "[CrealityPrintAgent]")
{
    FakePrinter         printer(Behavior::AnswersPings);
    CrealityUploadAgent agent("");
    // The base URL names Moonraker's port; nothing listens there, so the upload must build its
    // host from the printer address instead.
    agent.device_info.dev_ip = printer.host() + ":" + printer.port();
    ScopedTemporaryDir  dir("creality-upload");
    const std::string   gcode = (dir.path() / "part.gcode").string();
    boost::filesystem::ofstream(gcode, std::ios::binary) << "G28\n";

    CHECK(agent.upload_gcode(gcode, "part.gcode", "", "http://127.0.0.1:1", "secret-key", nullptr, nullptr));
    CHECK(printer.last_path() == "/upload/part.gcode");
    CHECK(printer.last_auth() == "Bearer secret-key");
}

TEST_CASE("Every enabled webcam the player can open is a camera", "[MoonrakerPrinterAgent][Camera]")
{
    // As a Voron StealthChanger lists them: a down-facing camera mounted upside down, a side camera, a disabled axiscope
    const nlohmann::json webcams = {{"webcams",
                                     {{{"name", "DownCam"}, {"uid", "a1"}, {"service", "mjpegstreamer"}, {"stream_url", "/webcam/?action=stream"},
                                       {"flip_horizontal", true}, {"flip_vertical", true}},
                                      {{"name", " Side Cam "}, {"uid", "b2"}, {"service", "webrtc-camerastreamer"}, {"stream_url", "/webcam2/webrtc"},
                                       {"snapshot_url", "/webcam2/?action=snapshot"}, {"rotation", 90}},
                                      {{"name", "Axiscope"}, {"uid", "c3"}, {"enabled", false}, {"service", "mjpegstreamer"},
                                       {"stream_url", "/webcam3/?action=stream"}},
                                      {{"name", "Bad"}, {"service", "mjpegstreamer"}, {"stream_url", "file:///etc/passwd"}},
                                      {{"name", "  "}, {"service", "ipstream"}, {"stream_url", "rtsp://192.0.2.11/live"}},
                                      {{"name", "Side Cam"}, {"service", "mjpegstreamer"}, {"stream_url", "https://cam.example/x"}}}}};
    const auto cameras = MoonrakerPrinterAgent::parse_webcams(webcams, "http://192.0.2.10:7125");
    REQUIRE(cameras.size() == 4);

    CHECK(cameras[0].name == "DownCam");
    CHECK(cameras[0].uid == "a1");
    CHECK(cameras[0].mode == CameraStreamMode::http);
    CHECK(cameras[0].url == "http://192.0.2.10/webcam/?action=stream");
    CHECK(cameras[0].orientation.flip_horizontal);
    CHECK(cameras[0].orientation.flip_vertical);

    CHECK(cameras[1].name == "Side Cam");
    CHECK(cameras[1].uid == "b2");
    CHECK(cameras[1].mode == CameraStreamMode::http_snapshot);
    CHECK(cameras[1].url == "http://192.0.2.10/webcam2/?action=snapshot");
    CHECK(cameras[1].orientation.rotation == 90);

    // A webcam without a name has none, for the Device tab to number in the user's language, and is known by its place
    CHECK(cameras[2].name.empty());
    CHECK(cameras[2].uid == "webcam-3");
    CHECK(cameras[2].mode == CameraStreamMode::rtsp);

    // A repeated name is kept: the Device tab tells them apart
    CHECK(cameras[3].name == "Side Cam");
    CHECK(cameras[3].uid == "Side Cam");
    CHECK(cameras[3].mode == CameraStreamMode::https);

    // The picker numbers the unnamed camera and tells the repeated names apart
    CHECK(Slic3r::GUI::camera_labels(cameras) == std::vector<wxString>{"DownCam", "Side Cam", "Camera 3", "Side Cam (2)"});
    CHECK(MoonrakerPrinterAgent::parse_webcams(nlohmann::json::object(), "http://h").empty());
}

namespace {
class CameraAgent : public MoonrakerPrinterAgent
{
public:
    using MoonrakerPrinterAgent::MoonrakerPrinterAgent;
    using MoonrakerPrinterAgent::set_cameras;
};
} // namespace

TEST_CASE("The selected camera is the one the camera getters describe", "[MoonrakerPrinterAgent][Camera]")
{
    CameraAgent agent("");
    CHECK(agent.get_cameras().empty());
    CHECK(agent.get_camera_stream_mode() == CameraStreamMode::none);
    CHECK(agent.get_camera_url().empty());
    CHECK(agent.get_camera_orientation().is_identity());
    CHECK_FALSE(agent.select_camera(0));

    CameraOrientation flipped;
    flipped.flip_horizontal = flipped.flip_vertical = true;
    const std::vector<CameraInfo> cameras = {{"DownCam", "a1", CameraStreamMode::http, "http://p/down", flipped},
                                             {"Side Cam", "b2", CameraStreamMode::http_snapshot, "http://p/side.jpg", {}},
                                             {"Nozzle", "c3", CameraStreamMode::rtsp, "rtsp://p/nozzle", {}}};
    agent.set_cameras(cameras);
    CHECK(agent.get_cameras().size() == 3);
    CHECK(agent.get_selected_camera_index() == 0);
    CHECK(agent.get_camera_stream_mode() == CameraStreamMode::http);
    CHECK(agent.get_camera_orientation() == flipped);

    // Switching changes the mode, the URL and the orientation together
    CHECK(agent.select_camera(1));
    CHECK(agent.get_selected_camera_index() == 1);
    CHECK(agent.get_camera_stream_mode() == CameraStreamMode::http_snapshot);
    CHECK(agent.get_camera_url() == "http://p/side.jpg");
    CHECK(agent.get_camera_orientation().is_identity());
    CHECK_FALSE(agent.select_camera(1)); // already selected
    CHECK_FALSE(agent.select_camera(-1));
    CHECK_FALSE(agent.select_camera(3));
    CHECK(agent.get_selected_camera_index() == 1);

    SECTION("The choice is kept across connections, wherever the camera is listed")
    {
        agent.set_cameras({cameras[2], cameras[0], cameras[1]});
        CHECK(agent.get_selected_camera_index() == 2);
        CHECK(agent.get_camera_url() == "http://p/side.jpg");
    }
    SECTION("A connection without the chosen camera shows the first")
    {
        agent.set_cameras({cameras[2], cameras[0]});
        CHECK(agent.get_selected_camera_index() == 0);
        CHECK(agent.get_camera_url() == "rtsp://p/nozzle");
        // and the choice comes back when the camera does
        agent.set_cameras(cameras);
        CHECK(agent.get_selected_camera_index() == 1);
    }
    SECTION("Disconnecting forgets the cameras")
    {
        agent.disconnect_printer();
        CHECK(agent.get_cameras().empty());
        CHECK(agent.get_selected_camera_index() == 0);
        CHECK(agent.get_camera_stream_mode() == CameraStreamMode::none);
    }
}

TEST_CASE("The toolhead switch is reported until it ends", "[MoonrakerPrinterAgent][Toolheads]")
{
    MoonrakerToolSelectTracker tracker;
    CHECK(tracker.next_state() == ES_IDLE);

    const uint64_t first = tracker.start();
    CHECK(tracker.next_state() == ES_SWITCHING);
    CHECK(tracker.next_state() == ES_SWITCHING);
    tracker.finish(first, true);
    CHECK(tracker.next_state() == ES_IDLE);

    // A failure is reported once, so the selector unlocks and the next report is idle again
    const uint64_t failing = tracker.start();
    tracker.finish(failing, false);
    CHECK(tracker.next_state() == ES_SWITCHING_FAILED);
    CHECK(tracker.next_state() == ES_IDLE);

    // A request another one superseded changes nothing
    const uint64_t old_request = tracker.start();
    const uint64_t new_request = tracker.start();
    tracker.finish(old_request, false);
    CHECK(tracker.next_state() == ES_SWITCHING);
    tracker.finish(new_request, true);
    CHECK(tracker.next_state() == ES_IDLE);

    // A reset ends the switch, and its request finishes nothing
    const uint64_t forgotten = tracker.start();
    tracker.reset();
    CHECK(tracker.next_state() == ES_IDLE);
    tracker.finish(forgotten, false);
    CHECK(tracker.next_state() == ES_IDLE);
}

TEST_CASE("Status reports list every toolhead of a printer with several", "[MoonrakerPrinterAgent][Toolheads]")
{
    // A five-toolhead StealthChanger printing with T3 (extruder2) while the others stand by
    const nlohmann::json status = {
        {"toolhead", {{"extruder", "extruder2"}}},
        {"extruder", {{"temperature", 159.6}, {"target", 160.0}}},
        {"extruder1", {{"temperature", 24.4}, {"target", 0.0}}},
        {"extruder2", {{"temperature", 248.5}, {"target", 250.0}}},
        {"extruder3", {{"temperature", 150.2}, {"target", 150.0}}},
        {"extruder4", {{"temperature", -3.0}, {"target", 0.0}}},
        {"extruder_stepper belt", {{"pressure_advance", 0.04}}},
    };
    const nlohmann::json print = MoonrakerPrinterAgent::build_print_payload(status, {}, true).at("print");
    // The single nozzle field still shows the active toolhead
    CHECK(print.at("nozzle_temper").get<float>() == Catch::Approx(248.5));
    CHECK(print.at("nozzle_target_temper").get<float>() == Catch::Approx(250.0));

    const nlohmann::json& toolheads = print.at("toolheads");
    CHECK(toolheads.at("active") == 2);
    CHECK(toolheads.at("switch_state") == ES_IDLE);
    const nlohmann::json expected = {{{"id", 0}, {"temp", 160}, {"target", 160}},
                                     {{"id", 1}, {"temp", 24}, {"target", 0}},
                                     {{"id", 2}, {"temp", 249}, {"target", 250}},
                                     {{"id", 3}, {"temp", 150}, {"target", 150}},
                                     {{"id", 4}, {"temp", 0}, {"target", 0}}}; // a negative reading counts as 0
    CHECK(toolheads.at("list") == expected);

    // The extruder system keeps one extruder, so filament mapping is unchanged
    CHECK_FALSE(print.contains("device"));

    SECTION("An IDEX printer printing with its first toolhead")
    {
        const nlohmann::json idex = {{"toolhead", {{"extruder", "extruder"}}},
                                     {"extruder", {{"temperature", 210.0}, {"target", 210.0}}},
                                     {"extruder1", {{"temperature", 170.0}, {"target", 175.0}}}};
        const nlohmann::json report = MoonrakerPrinterAgent::build_print_payload(idex, {}, true).at("print").at("toolheads");
        CHECK(report.at("active") == 0);
        CHECK(report.at("list").size() == 2);
        CHECK(report.at("list")[1].at("target") == 175);
    }
    SECTION("Toolheads are in the order of their number, not of their name")
    {
        const nlohmann::json many = {{"extruder10", {{"temperature", 1.0}}}, {"extruder", {{"temperature", 2.0}}}, {"extruder2", {{"temperature", 3.0}}},
                                     {"extruder15", {{"temperature", 4.0}}}, {"extruder01", {{"temperature", 5.0}}}};
        const auto found = MoonrakerPrinterAgent::collect_extruder_status(many);
        std::vector<int> ids;
        for (const auto& [index, object] : found)
            ids.push_back(index);
        // extruder15 is past the 15 toolheads listed; extruder01 is no Klipper extruder name
        CHECK(ids == std::vector<int>{0, 2, 10});
    }
    SECTION("A switch in progress is reported")
    {
        MoonrakerToolSelectTracker tracker;
        tracker.start();
        const nlohmann::json report = MoonrakerPrinterAgent::build_print_payload(status, {}, true, {}, {}, &tracker).at("print").at("toolheads");
        CHECK(report.at("switch_state") == ES_SWITCHING);
    }
    SECTION("A printer with one extruder has no toolhead list")
    {
        const nlohmann::json single = {{"extruder", {{"temperature", 200.0}, {"target", 200.0}}}};
        CHECK_FALSE(MoonrakerPrinterAgent::build_print_payload(single, {}, true).at("print").contains("toolheads"));
    }
}

TEST_CASE("The toolhead selector reaches the printer as T<n>", "[MoonrakerPrinterAgent][Command][Toolheads]")
{
    FakePrinter  printer(Behavior::AnswersPings);
    CommandAgent agent(printer, "");
    const auto   select = [&](const nlohmann::json& index) {
        nlohmann::json request = {{"print", {{"command", "select_extruder"}, {"sequence_id", "1"}}}};
        if (!index.is_null())
            request["print"]["extruder_index"] = index;
        return agent.send_message("printer", request.dump(), 0, 0);
    };
    // The switch has ended once the agent reports it so, which it does after the printer answered
    const auto wait_for_switch = [&] {
        for (int i = 0; i < 200 && agent.tool_select_tracker.next_state() == ES_SWITCHING; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        // The answer's callback reports the status last; let it return before the agent goes
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    };

    CHECK(select(0) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("T0"));
    wait_for_switch();
    CHECK(select(4) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("T4"));
    wait_for_switch();

    for (const nlohmann::json& invalid : {nlohmann::json(-1), nlohmann::json(15), nlohmann::json("1"), nlohmann::json(1.5), nlohmann::json()}) {
        CAPTURE(invalid.dump());
        CHECK(select(invalid) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    }
    CHECK(printer.script() == "T4");
}

TEST_CASE("A toolhead's target temperature reaches its own heater", "[MoonrakerPrinterAgent][Command][Toolheads]")
{
    FakePrinter  printer(Behavior::AnswersPings);
    CommandAgent agent(printer, "");
    const auto   set_temp = [&](int index, int temp) {
        return agent.send_message(
            "printer", nlohmann::json{{"print", {{"command", "set_nozzle_temp"}, {"extruder_index", index}, {"target_temp", temp}}}}.dump(), 0, 0);
    };

    CHECK(set_temp(0, 210) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_HEATER_TEMPERATURE HEATER=extruder TARGET=210"));
    CHECK(set_temp(1, 175) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_HEATER_TEMPERATURE HEATER=extruder1 TARGET=175"));
    CHECK(set_temp(4, 250) == BAMBU_NETWORK_SUCCESS);
    CHECK(printer.wait_for_script("SET_HEATER_TEMPERATURE HEATER=extruder4 TARGET=250"));
}

TEST_CASE("A bare address reaches a K2's Moonraker on its stock port, and only a K2's", "[CrealityPrintAgent]")
{
    const auto& port_for = CrealityPrintAgent::moonraker_port_for;
    // The agent passes the firmware model code resolved from the saved record. A bare
    // address is parsed as port 80.
    CHECK(port_for("F021", "", false) == "4408");
    CHECK(port_for("F021", "80", false) == "4408");
    CHECK(port_for("F008", "80", false) == "4408");
    CHECK(port_for("F012", "80", false) == "4408");
    CHECK(port_for("F016", "", false) == "4408");
    // An entered port is the user's.
    CHECK(port_for("F012", "7125", false) == "7125");
    // The K2 does not serve Moonraker over TLS: https keeps the address as entered.
    CHECK(port_for("F012", "443", true) == "443");
    // Other Creality printers keep the address as entered.
    CHECK(port_for("F001", "80", false) == "80");
    CHECK(port_for("", "80", false) == "80");
    // A CFS-capable printer that is not a K2 keeps the entered port.
    CHECK(port_for("F022", "80", false) == "80");
}

TEST_CASE("A saved printer's firmware model code resolves from its preset name or model id", "[CrealityPrintAgent]")
{
    const auto& code_for = CrealityPrint::model_code_for;
    // Firmware codes from /info, also stored by older saved connections.
    CHECK(code_for("F008") == "F008");
    CHECK(code_for("F012") == "F012");
    CHECK(code_for("F016") == "F016");
    CHECK(code_for("F021") == "F021");
    // The preset model name and the model id a saved printer stores.
    CHECK(code_for("Creality K2") == "F021");
    CHECK(code_for("Creality K2 Plus") == "F008");
    CHECK(code_for("Creality K2 Pro") == "F012");
    CHECK(code_for("Creality K2 SE") == "F016");
    CHECK(code_for("creality-creality-k2") == "F021");
    CHECK(code_for("creality-creality-k2-plus") == "F008");
    CHECK(code_for("creality-creality-k2-pro") == "F012");
    CHECK(code_for("creality-creality-k2-se") == "F016");
    // Other families resolve too, so the caller decides by the code rather than by a name.
    CHECK(code_for("Creality K1C") == "K1C");
    CHECK(code_for("Creality K1 Max_CFS-C") == "K1 Max_CFS-C");
    CHECK(code_for("F022") == "F022");
    // Only a whole identifier counts.
    CHECK(code_for("Foo K2 Pro").empty());
    CHECK(code_for("Creality K2 Pro 0.4 nozzle").empty());
    CHECK(code_for("").empty());

    CHECK(CrealityPrint::is_k2_family_model_code("F012"));
    CHECK_FALSE(CrealityPrint::is_k2_family_model_code("F022"));
    CHECK_FALSE(CrealityPrint::is_k2_family_model_code("Creality K2 Pro"));
}

TEST_CASE("A toolhead switch the printer answers after the agent left it changes nothing", "[MoonrakerPrinterAgent][Command][Toolheads]")
{
    // The printer holds the T<n> request, then hangs up on it, which the agent reads as a failed switch
    FakePrinter printer(Behavior::StallsHttp);
    const nlohmann::json request = {{"print", {{"command", "select_extruder"}, {"sequence_id", "1"}, {"extruder_index", 2}}}};
    const auto           answer  = [&] {
        printer.release();
        REQUIRE(printer.wait_for_http_hang_ups(1));
        // The answer's callback runs on the request's thread after the hang-up
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    };

    SECTION("Another printer's selector is not locked by the switch, nor told the switch failed")
    {
        CommandAgent     agent(printer, "");
        std::atomic<int> reports{0};
        agent.set_on_local_message_fn([&](std::string, std::string) { ++reports; });
        CHECK(agent.send_message("printer", request.dump(), 0, 0) == BAMBU_NETWORK_SUCCESS);
        REQUIRE(printer.wait_for_http_requests(1));
        CHECK(agent.tool_select_tracker.next_state() == ES_SWITCHING);
        const int reported = reports.load();

        agent.disconnect_printer();
        CHECK(agent.tool_select_tracker.next_state() == ES_IDLE);
        answer();
        CHECK(agent.tool_select_tracker.next_state() == ES_IDLE);
        CHECK(reports.load() == reported);
    }
    SECTION("The answer can come after the agent is gone")
    {
        {
            CommandAgent agent(printer, "");
            CHECK(agent.send_message("printer", request.dump(), 0, 0) == BAMBU_NETWORK_SUCCESS);
            REQUIRE(printer.wait_for_http_requests(1));
        }
        // Without the guard the callback would use the destroyed agent; an address sanitizer build reports it
        answer();
    }
}

namespace {
// Follows the printed file's thumbnail as the status stream does, from status updates the test gives
class ThumbnailAgent : public MoonrakerPrinterAgent
{
public:
    // api_key: the key the connection is set up with, which Orca sets to 88888888 for a printer that needs none
    explicit ThumbnailAgent(const FakePrinter& printer, std::string api_key = {})
        : MoonrakerPrinterAgent(""), m_base_url(printer.base_url()), m_api_key(std::move(api_key))
    {
        // A QIDI Q2 after its purge line: 30 minutes left from the slicer's 1871 s estimate, 398 from the file progress
        update_status_cache({{"print_stats", {{"print_duration", 414.0}}},
                             {"virtual_sdcard", {{"progress", 0.017}}},
                             {"display_status", {{"progress", 0.017}}}});
    }

    void report(const std::string& filename, const std::string& state)
    {
        update_status_cache({{"print_stats", {{"filename", filename}, {"state", state}}}});
        follow_job_thumbnail(m_base_url, m_api_key);
    }

    // Sets the cached status as the stream would, without following the thumbnail
    void update(const nlohmann::json& status) { update_status_cache(status); }

    // The thumbnail the status report carries once the printer was asked for the file's metadata `reads` times
    std::string thumbnail(FakePrinter& printer, int reads)
    {
        return follow_until([&] { return printer.metadata_requests() >= reads && !reported_thumbnail().empty(); }) ? reported_thumbnail() :
                                                                                                                 std::string();
    }

    // Follows the thumbnail as the stream does until `done`, or gives up after 4 s
    bool follow_until(const std::function<bool()>& done)
    {
        for (int i = 0; i < 400; ++i) {
            follow_job_thumbnail(m_base_url, m_api_key);
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    nlohmann::json reported() const
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        return build_print_payload_locked()["print"];
    }
    std::string reported_thumbnail() const { return reported()["thumbnail_url"].get<std::string>(); }
    int         reported_remaining() const { return reported()["mc_remaining_time"].get<int>(); }

private:
    std::string m_base_url;
    std::string m_api_key;
};
} // namespace

TEST_CASE("The printed file's thumbnail is read again for a new job, and forgotten with the printer", "[MoonrakerPrinterAgent][Status]")
{
    FakePrinter       printer(Behavior::AnswersPings);
    ThumbnailAgent    agent(printer);
    const std::string first  = printer.base_url() + "/server/files/gcodes/.thumbs/part.png?t=1700000001.25";
    const std::string second = printer.base_url() + "/server/files/gcodes/.thumbs/part.png?t=1700000002.25";

    agent.report("part.gcode", "printing");
    CHECK(agent.thumbnail(printer, 1) == first);
    // The same job, paused and resumed, keeps its thumbnail
    agent.report("part.gcode", "paused");
    agent.report("part.gcode", "printing");
    CHECK(agent.thumbnail(printer, 1) == first);
    CHECK(printer.metadata_requests() == 1);

    // The file sliced again and printed under the same name is a new job, whose thumbnail is not the cached one before
    agent.report("part.gcode", "complete");
    agent.report("part.gcode", "printing");
    CHECK(agent.thumbnail(printer, 2) == second);
    CHECK(printer.metadata_requests() == 2);

    // Another printer that prints a file of the same name does not show this one's thumbnail
    agent.disconnect_printer();
    CHECK(agent.reported_thumbnail().empty());
}

TEST_CASE("A printer that needs no API key shows the thumbnail even with Orca's placeholder key", "[MoonrakerPrinterAgent][Status]")
{
    FakePrinter printer(Behavior::AnswersPings);
    printer.set_metadata(1871.0);
    ThumbnailAgent agent(printer, "88888888");

    agent.report("part.gcode", "printing");
    CHECK(agent.thumbnail(printer, 1) == printer.base_url() + "/server/files/gcodes/.thumbs/part.png?t=1700000001.25");
    CHECK(agent.follow_until([&] { return agent.reported_remaining() == 30; }));
}

TEST_CASE("A printer that requires its API key shows no thumbnail but still the slicer's estimate", "[MoonrakerPrinterAgent][Status]")
{
    FakePrinter printer(Behavior::AnswersPings);
    printer.set_metadata(1871.0, "secret");
    ThumbnailAgent agent(printer, "secret");

    agent.report("part.gcode", "printing");
    CHECK(agent.reported_remaining() == 398);
    REQUIRE(agent.follow_until([&] { return agent.reported_remaining() == 30; }));
    CHECK(printer.metadata_requests() == 1);
    // The Device tab loads the thumbnail without the key, which this printer refuses
    CHECK(agent.reported_thumbnail().empty());
}

TEST_CASE("A new job does not keep the estimate of the file before", "[MoonrakerPrinterAgent][Status]")
{
    FakePrinter printer(Behavior::AnswersPings);
    printer.set_metadata(1871.0);
    ThumbnailAgent agent(printer);

    agent.report("part.gcode", "printing");
    REQUIRE(agent.follow_until([&] { return agent.reported_remaining() == 30; }));

    // The file sliced again under the same name lists no estimate, so the time left is the file progress over the time spent
    printer.set_metadata(std::nullopt);
    agent.report("part.gcode", "complete");
    agent.report("part.gcode", "printing");
    CHECK(agent.follow_until([&] { return printer.metadata_requests() >= 2 && agent.reported_remaining() == 398; }));

    // No file printed, no estimate
    printer.set_metadata(1871.0);
    agent.report("other.gcode", "printing");
    REQUIRE(agent.follow_until([&] { return agent.reported_remaining() == 30; }));
    agent.report("", "standby");
    CHECK(agent.follow_until([&] { return agent.reported_remaining() == 398 && agent.reported_thumbnail().empty(); }));
}
