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
#include <deque>
#include <functional>
#include <future>
#include <ios>
#include <iterator>
#include <map>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <slic3r/Utils/IPrinterFileOperations.hpp>
#include <slic3r/Utils/PrinterAgentErrors.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/socket_base.hpp>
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
#include "libslic3r/ProjectTask.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevConfig.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevMapping.h"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/StatusPanel.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/MoonrakerOpcp.hpp"
#include "slic3r/Utils/MoonrakerPrinterAgent.hpp"
#include "slic3r/Utils/CrealityPrint.hpp"
#include "slic3r/Utils/CrealityPrintAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/QidiPrinterAgent.hpp"
#include "slic3r/Utils/SnapmakerPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "moonraker_agent_access.hpp"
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

// A self-signed certificate for the IP address 127.0.0.1, valid until 2126. The agent verifies it only against a
// configured CA file.
const char* const TEST_CERTIFICATE = R"(-----BEGIN CERTIFICATE-----
MIIBkDCCATagAwIBAgIUNBsiBs6jFo0EpvlmtkfeQS61SuEwCgYIKoZIzj0EAwIw
FDESMBAGA1UEAwwJMTI3LjAuMC4xMCAXDTI2MTExMDA5NDE1MFoYDzIxMjYxMDE3
MDk0MTUwWjAUMRIwEAYDVQQDDAkxMjcuMC4wLjEwWTATBgcqhkjOPQIBBggqhkjO
PQMBBwNCAATE+xP+W5IMnVnXRLDZ7waSG8K/mrX7C5ag0wK0/RnQtuDI1DrH8BtN
G3pYefP1LyLHvY6eRo+idPJfdYZLRnMMo2QwYjAdBgNVHQ4EFgQUpS54cY4Tts7j
LPybtg/pMEkuT1UwHwYDVR0jBBgwFoAUpS54cY4Tts7jLPybtg/pMEkuT1UwDwYD
VR0RBAgwBocEfwAAATAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0gAMEUC
IDBLkpS0DeU/dKzTb4znxv84rGABrQAPJhgalc5gSfgYAiEAzfAubIe5TfCeFrjC
oRWZJcP9UJlO2lVLsBZ1L2KUeC0=
-----END CERTIFICATE-----
)";
const char* const TEST_PRIVATE_KEY = R"(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgB91ojZEjc9V7/8BD
gdxLN7Eoy/72IpxOwZ2kKY9KCO6hRANCAATE+xP+W5IMnVnXRLDZ7waSG8K/mrX7
C5ag0wK0/RnQtuDI1DrH8BtNG3pYefP1LyLHvY6eRo+idPJfdYZLRnMM
-----END PRIVATE KEY-----
)";
// A CA that did not sign TEST_CERTIFICATE.
const char* const OTHER_CA_CERTIFICATE = R"(-----BEGIN CERTIFICATE-----
MIIBfjCCASOgAwIBAgIUSYKsTDY8WgVvylcwcdjL+ihbvaswCgYIKoZIzj0EAwIw
EzERMA8GA1UEAwwIT3RoZXIgQ0EwIBcNMjYxMTEwMDk0MTUwWhgPMjEyNjEwMTcw
OTQxNTBaMBMxETAPBgNVBAMMCE90aGVyIENBMFkwEwYHKoZIzj0CAQYIKoZIzj0D
AQcDQgAEjJAsmZ+N5ToGh+h0OcFHx2x4UEyMh83D3H4UY/0ppnLYYHQula5BuUAM
mVFbWioCcEMBFruXdzfGiL0BZMeIhqNTMFEwHQYDVR0OBBYEFCgsL2wl3BU0BAFQ
Kgp7dtBHLMtpMB8GA1UdIwQYMBaAFCgsL2wl3BU0BAFQKgp7dtBHLMtpMA8GA1Ud
EwEB/wQFMAMBAf8wCgYIKoZIzj0EAwIDSQAwRgIhAMM1lNuHC8twhyBOU4t8yw8y
XHC1sk0CwzYizVRAABJqAiEA15w9kqqGc6jeTOkkukrizM/krNOaR0r3OxIGaayQ
shg=
-----END CERTIFICATE-----
)";

class DiscoveryAgent : public MoonrakerPrinterAgent
{
public:
    using MoonrakerPrinterAgent::MoonrakerPrinterAgent;
    using MoonrakerPrinterAgent::device_info;
    using MoonrakerPrinterAgent::init_device_model;
    mutable unsigned fetch_count = 0;

protected:
    bool fetch_device_info(const ConnectionSettings&, MoonrakerDeviceInfo& info, std::string&, const std::function<bool()>&) const override
    {
        ++fetch_count;
        info.dev_name = "Test printer";
        return true;
    }
};

// Exposes the protected device-info query and the advertised model it returns.
class ServerInfoAgent : public MoonrakerPrinterAgent
{
public:
    using MoonrakerPrinterAgent::MoonrakerPrinterAgent;

    struct Info
    {
        std::string advertised_model;
        bool        identity_fetched{false};
    };

    bool fetch_info(const std::string& base_url, Info& out)
    {
        ConnectionSettings connection;
        connection.base_url = base_url;
        MoonrakerDeviceInfo info;
        std::string         error;
        if (!MoonrakerPrinterAgent::fetch_device_info(connection, info, error, {}))
            return false;
        out.advertised_model = info.advertised_model;
        out.identity_fetched = info.identity_fetched;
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
    bool init_device_info(const PrinterConnectionParams& params) override
    {
        device_info          = MoonrakerDeviceInfo{};
        device_info.dev_id   = params.dev_id;
        device_info.dev_ip   = params.host;
        device_info.base_url = std::string(params.use_ssl ? "https://" : "http://") + params.host + ":" + params.port;
        return true;
    }

    bool fetch_device_info(const ConnectionSettings&    connection,
                           MoonrakerDeviceInfo&         info,
                           std::string&                 error,
                           const std::function<bool()>& cancelled) const override
    {
        // Copied first, since the base destructor that waits for this query runs after this class's members are gone
        const std::shared_ptr<std::atomic<int>> counter = fetches_returned;
        const bool fetched = MoonrakerPrinterAgent::fetch_device_info(connection, info, error, cancelled);
        if (counter)
            ++*counter;
        return fetched;
    }
};

class StreamAgent : public ConnectAgent
{
public:
    using ConnectAgent::ConnectAgent;
    using MoonrakerPrinterAgent::dispatch_status;
    using MoonrakerPrinterAgent::reports_filament_level;
    using MoonrakerPrinterAgent::start_status_stream;
    using MoonrakerPrinterAgent::stop_status_stream;
    using MoonrakerPrinterAgent::ws_timings;
    ~StreamAgent() override { shutdown(); } // While its overrides can still be called

    // Starts the stream the way a connection does, from a snapshot of the connection settings.
    void start_stream(const std::string& base_url, bool use_ssl = false, const std::string& ca_file = {})
    {
        const std::string dev_id = "printer";
        ConnectionSettings connection;
        connection.dev_id   = dev_id;
        connection.base_url = base_url;
        connection.use_ssl  = use_ssl;
        connection.ca_file  = ca_file;
        start_status_stream(dev_id, std::move(connection));
    }

    void stop_stream() { stop_status_stream(); }

protected:
    bool fetch_device_info(const ConnectionSettings&, MoonrakerDeviceInfo& info, std::string&, const std::function<bool()>&) const override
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
    bool fetch_device_info(const ConnectionSettings&    connection,
                           MoonrakerDeviceInfo&         info,
                           std::string&                 error,
                           const std::function<bool()>& cancelled) const override
    {
        if (++fetches <= refusals) {
            error = "Couldn't connect to server";
            return false;
        }
        return StreamAgent::fetch_device_info(connection, info, error, cancelled);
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
    RejectsTls,                // Records the first byte of the stream, which a TLS client sends as a handshake
};

const char* const CONFIG_QUERY = "/printer/objects/query?configfile";
const char* const OBJECT_LIST  = "/printer/objects/list";
const char* const SUBSCRIBE    = "printer.objects.subscribe";
const char* const RUN_SCRIPT   = "/printer/gcode/script";

class FakePrinter
{
public:
    explicit FakePrinter(Behavior behavior, bool tls = false) : m_behavior(behavior), m_tls(tls)
    {
        m_tls_context.use_certificate_chain(net::buffer(std::string_view(TEST_CERTIFICATE)));
        m_tls_context.use_private_key(net::buffer(std::string_view(TEST_PRIVATE_KEY)), ssl::context::pem);
        beast::error_code ec;
        m_acceptor.set_option(net::socket_base::receive_buffer_size(RECEIVE_BUFFER_SIZE), ec);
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

    // First byte the stream sent, or -1 until it has sent one.
    bool wait_for_first_byte()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_first_byte >= 0; });
    }

    int first_byte()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_first_byte;
    }

    // The answer to the gcodes directory listing, which reports the free space in disk_usage. Null leaves disk_usage out.
    void set_gcodes_listing(nlohmann::json disk_usage)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_disk_usage = std::move(disk_usage);
    }

    // The model /server/info advertises; empty means the printer reports none.
    void set_server_model(std::string model)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_server_model = std::move(model);
    }

    // The status the subscription answer reports.
    void set_stream_status(nlohmann::json status)
    {
        answer_subscription({{"result", {{"status", std::move(status)}}}});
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

    // The G-code scripts sent to the printer, also those it refused or did not answer.
    std::vector<std::string> scripts()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_scripts;
    }

    // The last of them.
    std::string script()
    {
        const std::vector<std::string> all = scripts();
        return all.empty() ? std::string() : all.back();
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

    // Answers HTTP requests for this target so from now on, in place of what the printer answers by itself.
    void answer(const std::string& target, unsigned status, const nlohmann::json& body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_script_answers[target] = Answer{status, body.dump()};
    }

    // Answers HTTP requests for this target so from now on, with a raw body.
    void answer_raw(const std::string& target, unsigned status, std::string body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_script_answers[target] = Answer{status, std::move(body)};
    }

    // Takes HTTP requests for this target from now on, and answers them with a raw body once released.
    void answer_on_release_raw(const std::string& target, unsigned status, std::string body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_script_answers[target] = Answer{status, std::move(body), true};
    }

    // Answers only the next request for this target so.
    void answer_next(const std::string& target, unsigned status, const nlohmann::json& body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_next_answers[target].push_back(Answer{status, body.dump()});
    }

    // Takes HTTP requests for this target from now on, and answers them so once released.
    void answer_on_release(const std::string& target, unsigned status, const nlohmann::json& body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_script_answers[target] = Answer{status, body.dump(), true};
    }

    // Takes HTTP requests for this target from now on, and closes or resets the connection instead of answering.
    void hang_up_on(const std::string& target, bool reset)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_script_answers[target] = Answer{reset ? RESET : HANG_UP};
    }

    // Takes HTTP requests for this target from now on, and answers none until released.
    void stall(const std::string& target)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_script_answers[target] = std::nullopt;
    }

    // Serves a file body at this target. A Range header gets that slice as 206, and each further
    // request sees the next replacement body, so a client that stitches separate range requests
    // would mix versions while one streamed GET sees only the first.
    void set_file(const std::string& target, std::string body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_files[target]      = {std::move(body)};
        m_file_reads[target] = 0;
    }

    void replace_file_after_request(const std::string& target, std::string body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_files[target].push_back(std::move(body));
    }

    bool wait_for_stalled_request()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_stalled; });
    }

    // While Klipper is away, Moonraker refuses every request that is for Klipper.
    void set_klipper_away(bool away) { refuse_klipper_requests(away ? 503 : 0); }

    // Refuses every request that is for Klipper with this status, or with 0 answers them again.
    void refuse_klipper_requests(unsigned status)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_klipper_refusal = status;
    }

    // Answers only HTTP requests for this target, and hangs up on every other.
    void answer_only(const std::string& target, unsigned status)
    {
        answer(target, status, nlohmann::json::object());
        std::lock_guard<std::mutex> lock(m_mutex);
        m_only_target = target;
    }

    // The "result" or "error" with which the subscription is answered from now on.
    void answer_subscription(nlohmann::json reply)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_subscription_reply = std::move(reply);
    }

    // Refuses the next `count` subscriptions, as while Klipper is away.
    void refuse_subscriptions(int count)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_refusals = count;
    }

    // Sends a message to the open websocket, or to the next one when none is open.
    void notify(const nlohmann::json& message)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_notices.push_back(message.dump());
    }

    // The target of each HTTP request and the method of each websocket request, in the order they arrived.
    std::vector<std::string> requests()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<std::string> names;
        for (const Request& request : m_requests)
            names.push_back(request.name);
        return names;
    }

    // When each request of this name arrived.
    std::vector<std::chrono::steady_clock::time_point> request_times(const std::string& name)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return times_of(name);
    }

    bool wait_for_requests(const std::string& name, std::size_t count, std::chrono::milliseconds timeout = 10s)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, timeout, [&] { return times_of(name).size() >= count; });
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
            socket.set_option(net::socket_base::receive_buffer_size(RECEIVE_BUFFER_SIZE), ec);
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
        if (m_behavior == Behavior::RejectsTls) {
            char              first = 0;
            beast::error_code ec;
            socket.read_some(net::buffer(&first, 1), ec);
            if (!ec) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_first_byte = static_cast<unsigned char>(first);
                m_changed.notify_all();
            }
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
            if (ec)
                break;
            if (const std::optional<std::string> reply = take_websocket_request(message))
                ws.write(net::buffer(*reply), ec);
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
        if (request.target() == RUN_SCRIPT) {
            const nlohmann::json body = nlohmann::json::parse(request.body(), nullptr, false);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_scripts.push_back(body.is_object() ? body.value("script", "") : "");
        }
        record_request(std::string(request.target()));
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
        std::optional<std::optional<Answer>> scripted;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            const std::string           target(request.target());
            if (m_only_target && target != *m_only_target) {
                return;
            }
            if (m_klipper_refusal != 0 && target.rfind("/printer/", 0) == 0) {
                scripted = Answer{m_klipper_refusal, nlohmann::json{{"error", KLIPPER_AWAY}}.dump()};
            } else if (std::deque<Answer>& next = m_next_answers[target]; !next.empty()) {
                scripted = std::move(next.front());
                next.pop_front();
            } else if (const auto found = m_script_answers.find(target); found != m_script_answers.end()) {
                scripted  = found->second;
                m_stalled = m_stalled || !found->second || found->second->on_release;
                m_changed.notify_all();
            }
        }
        if (scripted && (!*scripted || (*scripted)->on_release))
            wait_for_release();
        if (scripted && (!*scripted || (*scripted)->status == HANG_UP))
            return;
        if (scripted && (*scripted)->status == RESET) {
            beast::error_code ec;
            beast::get_lowest_layer(stream).set_option(net::socket_base::linger(true, 0), ec);
            beast::get_lowest_layer(stream).close(ec);
            return;
        }
        if (scripted) {
            response.result((*scripted)->status);
            response.body() = (*scripted)->body;
        } else if (serve_file(request, response)) {
        } else if (request.target() == "/server/files/directory?path=gcodes") {
            nlohmann::json result = {{"dirs", nlohmann::json::array()}, {"files", nlohmann::json::array()}};
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_disk_usage.is_null())
                    result["disk_usage"] = m_disk_usage;
            }
            response.result(http::status::ok);
            response.body() = nlohmann::json{{"result", result}}.dump();
        } else if (request.target() == "/server/info") {
            nlohmann::json result{{"machine_name", "Test printer"}, {"moonraker_version", "v0.9.0"}, {"klippy_state", "ready"}};
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_server_model.empty())
                    result["model"] = m_server_model;
            }
            response.result(http::status::ok);
            response.body() = nlohmann::json{{"result", result}}.dump();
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
        } else if (request.target() == RUN_SCRIPT || request.target() == "/printer/emergency_stop") {
            if (request.target() == RUN_SCRIPT) {
                std::lock_guard<std::mutex> lock(m_mutex);
                const nlohmann::json body = nlohmann::json::parse(request.body(), nullptr, false);
                m_script                  = body.is_object() ? body.value("script", "") : "";
                m_changed.notify_all();
            }
            response.result(http::status::ok);
            response.body() = R"({"result": "ok"})";
        }
        response.prepare_payload();
        beast::error_code ec;
        http::write(stream, response, ec);
    }

    bool serve_file(const http::request<http::string_body>& request, http::response<http::string_body>& response)
    {
        std::string body;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            const std::string           target(request.target());
            const auto                  found = m_files.find(target);
            if (found == m_files.end())
                return false;
            std::size_t& reads = m_file_reads[target];
            body = found->second[std::min(reads, found->second.size() - 1)];
            ++reads;
        }
        if (const auto range = request.find(http::field::range); range != request.end()) {
            const std::string value(range->value());
            if (value.rfind("bytes=", 0) == 0) {
                const std::size_t dash = value.find('-', 6);
                if (dash != std::string::npos && dash > 6) {
                    const std::size_t first = static_cast<std::size_t>(std::stoull(value.substr(6, dash - 6)));
                    const std::size_t last  = dash + 1 < value.size() && value[dash + 1] != ','
                                                  ? static_cast<std::size_t>(std::stoull(value.substr(dash + 1)))
                                                  : (body.empty() ? 0 : body.size() - 1);
                    if (first <= last && first < body.size()) {
                        const std::size_t end = std::min(last + 1, body.size());
                        response.result(http::status::partial_content);
                        response.set(http::field::content_range,
                                     "bytes " + std::to_string(first) + "-" + std::to_string(end - 1) + "/" +
                                         std::to_string(body.size()));
                        response.body() = body.substr(first, end - first);
                        return true;
                    }
                }
            }
        }
        response.result(http::status::ok);
        response.body() = std::move(body);
        return true;
    }

    void record_request(std::string name)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_requests.push_back({std::move(name), std::chrono::steady_clock::now()});
        m_changed.notify_all();
    }

    // With m_mutex held.
    std::vector<std::chrono::steady_clock::time_point> times_of(const std::string& name) const
    {
        std::vector<std::chrono::steady_clock::time_point> times;
        for (const Request& request : m_requests)
            if (request.name == name)
                times.push_back(request.time);
        return times;
    }

    // Notes a request that came over a websocket, and returns the answer when it is a subscription the printer answers.
    std::optional<std::string> take_websocket_request(const beast::flat_buffer& message)
    {
        const std::string raw = beast::buffers_to_string(message.data());
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_ws_messages.push_back(raw);
            m_changed.notify_all();
        }
        const nlohmann::json request = nlohmann::json::parse(raw);
        const std::string    method  = request.at("method").get<std::string>();
        record_request(method);
        const bool answers = m_behavior == Behavior::AnswersPings || m_behavior == Behavior::Chatters || m_behavior == Behavior::HangsUp;
        if (method != SUBSCRIBE || !answers)
            return std::nullopt;
        nlohmann::json reply = {{"jsonrpc", "2.0"}, {"id", request.at("id")}};
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool refused = m_klipper_refusal != 0 || m_refusals > 0;
        m_refusals         = std::max(m_refusals - 1, 0);
        reply.update(refused ? nlohmann::json{{"error", KLIPPER_AWAY}} : m_subscription_reply);
        return reply.dump();
    }

    // The next message notify() left, for the websocket opened last.
    std::optional<std::string> next_notice(int websocket)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (websocket != m_websockets || m_notices.empty())
            return std::nullopt;
        std::string notice = std::move(m_notices.front());
        m_notices.pop_front();
        return notice;
    }

    // Keeps a read pending, which answers pings, until released or closed, answers further subscriptions, sends what notify()
    // leaves, and with `chatter` also a notification every 50 ms.
    template<class WebSocket> void answer_pings(net::io_context& ioc, WebSocket& ws, bool chatter)
    {
        const std::string notification = nlohmann::json{{"jsonrpc", "2.0"},
                                                        {"method", "notify_proc_stat_update"},
                                                        {"params", nlohmann::json::array({nlohmann::json::object()})}}
                                             .dump();
        int websocket = 0;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            websocket = ++m_websockets;
        }
        std::deque<std::string> replies;
        std::string sending;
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
                if (ec) {
                    reading = false;
                    return;
                }
                if (std::optional<std::string> reply = take_websocket_request(message))
                    replies.push_back(std::move(*reply));
                message.clear();
                read_next();
            });
        };
        read_next();

        auto next_notification = std::chrono::steady_clock::now();
        while (reading && !wait_for_release(10ms)) {
            if (!writing && replies.empty())
                if (std::optional<std::string> notice = next_notice(websocket))
                    replies.push_back(std::move(*notice));
            if (!writing && !replies.empty()) {
                writing = true;
                sending = std::move(replies.front());
                replies.pop_front();
                ws.async_write(net::buffer(sending), [&](beast::error_code, std::size_t) { writing = false; });
            }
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

    // In place of an HTTP status
    static constexpr unsigned HANG_UP = 0;
    static constexpr unsigned RESET   = 1;

    struct Answer
    {
        unsigned    status = 200;
        std::string body;
        bool        on_release = false;
    };
    struct Request
    {
        std::string                           name;
        std::chrono::steady_clock::time_point time;
    };

    static constexpr int RECEIVE_BUFFER_SIZE = 4096;

    const nlohmann::json KLIPPER_AWAY = {{"code", 503}, {"message", "Klippy Host not connected"}};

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
    int m_first_byte    = -1;
    bool m_released     = false;
    nlohmann::json m_disk_usage = {{"total", 8e9}, {"used", 2e9}, {"free", 6e9}};
    std::string m_server_model = "Qidi-Q2";
    nlohmann::json m_initial_status;
    nlohmann::json m_lane_data;
    bool m_stall_lane_data = false;
    bool m_fail_lane_data  = false;
    int m_lane_requests    = 0;
    std::string m_upload;
    std::string m_upload_reply = "{}";
    std::vector<std::string> m_scripts;
    std::string m_script;
    std::vector<std::string> m_ws_messages;
    std::map<std::string, std::vector<std::string>> m_files;
    std::map<std::string, std::size_t>               m_file_reads;
    std::string m_last_path;
    std::string m_last_auth;
    nlohmann::json m_print_start;
    bool m_reject_print_start = false;
    // By target; no answer stalls the request. A stream that can read neither of these asks for them again.
    std::map<std::string, std::optional<Answer>> m_script_answers =
        {{OBJECT_LIST, Answer{200, R"({"result": {"objects": ["print_stats", "webhooks"]}})"}},
         {CONFIG_QUERY, Answer{200, R"({"result": {"status": {"configfile": {"settings": {"printer": {}}}}}})"}}};
    std::map<std::string, std::deque<Answer>> m_next_answers;      // By target, for one request each
    bool m_stalled             = false;
    unsigned m_klipper_refusal = 0;
    int m_refusals             = 0; // Of subscriptions, still to come
    std::optional<std::string> m_only_target;
    nlohmann::json m_subscription_reply = {{"result", {{"status", {{"print_stats", {{"state", "standby"}}}}}}}};
    std::deque<std::string> m_notices;
    std::vector<Request> m_requests;
    int m_websockets = 0;
};

bool is_status(const nlohmann::json& message)
{
    return message.contains("print") && message.at("print").value("command", "") == "push_status";
}

bool is_manifest(const nlohmann::json& message)
{
    return message.contains("info") && message.at("info").value("command", "") == "get_capabilities";
}

// Records when the agent dispatches a status report.
class Reports
{
public:
    void attach(StreamAgent& agent)
    {
        agent.set_on_local_message_fn([this](std::string, std::string payload) {
            if (!is_status(nlohmann::json::parse(payload)))
                return;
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

// Keeps every message the agent delivers.
class Messages
{
public:
    void attach(MoonrakerPrinterAgent& agent)
    {
        agent.set_on_local_message_fn([this](std::string, std::string payload) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_messages.push_back(nlohmann::json::parse(payload));
            m_changed.notify_all();
        });
    }

    std::vector<nlohmann::json> all()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_messages;
    }

    bool wait_for_count(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_messages.size() >= count; });
    }

    // The index of the first message after index `after` that `matches`, waiting for one to arrive; -1 when none does.
    int wait_for(const std::function<bool(const nlohmann::json&)>& matches, int after = -1)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        const auto find = [&] {
            const auto first = std::min(m_messages.size(), static_cast<std::size_t>(after + 1));
            return std::find_if(m_messages.begin() + static_cast<std::ptrdiff_t>(first), m_messages.end(), matches);
        };
        if (!m_changed.wait_for(lock, 10s, [&] { return find() != m_messages.end(); }))
            return -1;
        return static_cast<int>(find() - m_messages.begin());
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::vector<nlohmann::json> m_messages;
};

// Stands for the main thread: holds what the agent queues for it until the test runs it.
class HeldQueue
{
public:
    void attach(MoonrakerPrinterAgent& agent)
    {
        agent.set_queue_on_main_fn([this](std::function<void()> fn) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pending.push_back(std::move(fn));
            m_changed.notify_all();
        });
    }

    bool wait_for_pending(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 10s, [&] { return m_pending.size() >= count; });
    }

    void run_pending()
    {
        std::vector<std::function<void()>> pending;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            pending.swap(m_pending);
        }
        for (const auto& fn : pending)
            fn();
    }

    // Runs what is queued, as it comes, until the test has seen what it waits for.
    bool run_until(const std::function<bool()>& done)
    {
        while (!done()) {
            if (!wait_for_pending(1))
                return false;
            run_pending();
        }
        return true;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::vector<std::function<void()>> m_pending;
};

// A printer and a stream agent connected to it.
struct StreamFixture
{
    explicit StreamFixture(Behavior behavior, bool tls = false) : printer(behavior, tls) {}

    // Runs before the members are destroyed, so the agent's destructor never joins a stream the printer still holds open.
    ~StreamFixture() { printer.release(); }

    void start() { agent.start_stream(printer.base_url()); }

    // Runs the stream as a wss client; the printer must be served on the same port.
    void start_secure() { agent.start_stream("https://" + printer.host() + ":" + printer.port(), true); }

    // Runs the stream against a TLS printer, verifying its certificate against the CA certificate `ca_pem`.
    void start_with_ca(const std::string& ca_pem)
    {
        const boost::filesystem::path ca_file = ca_dir.path() / "ca.pem";
        boost::filesystem::ofstream(ca_file, std::ios::binary) << ca_pem;
        agent.start_stream(printer.base_url(), true, ca_file.string());
    }

    // Stops the stream, giving it `limit` to return before the printer hangs up on it.
    bool stops_within(std::chrono::milliseconds limit)
    {
        auto stopped       = std::async(std::launch::async, [this] { agent.stop_stream(); });
        const bool in_time = stopped.wait_for(limit) == std::future_status::ready;
        printer.release();
        stopped.wait();
        return in_time;
    }

    ScopedTemporaryDir ca_dir{"moonraker-ca"};
    FakePrinter printer;
    HeldQueue queue; // Used once a test attaches it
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

TEST_CASE("Moonraker announces no device for a printer connected under another agent's preset", "[MoonrakerPrinterAgent][Discovery]")
{
    DiscoveryAgent agent("");
    unsigned announcements = 0;
    agent.set_on_ssdp_msg_fn([&](std::string) { ++announcements; });

    agent.device_info.dev_id      = "127.0.0.1:7125";
    agent.device_info.dev_ip      = "127.0.0.1";
    agent.device_info.base_url    = "http://127.0.0.1:7125";
    agent.device_info.model_name  = "Another agent's preset model";
    agent.device_info.preset_host = false;
    agent.start_discovery(true, false);
    CHECK(announcements == 0);
}

TEST_CASE("Moonraker reads the model the printer advertises in server info", "[MoonrakerPrinterAgent][Discovery]")
{
    FakePrinter printer{Behavior::Silent};
    ServerInfoAgent agent("");
    ServerInfoAgent::Info info;

    REQUIRE(agent.fetch_info(printer.base_url(), info));
    CHECK(info.identity_fetched);
    CHECK(info.advertised_model == "Qidi-Q2");

    // A printer that reports no model marks the identity as queried but unknown.
    printer.set_server_model("");
    REQUIRE(agent.fetch_info(printer.base_url(), info));
    CHECK(info.identity_fetched);
    CHECK(info.advertised_model.empty());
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

TEST_CASE("A secure status stream opens with a TLS handshake", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::RejectsTls);
    f.start_secure();
    REQUIRE(f.printer.wait_for_first_byte());
    // 0x16 is a TLS handshake record; a plaintext client would send "GET".
    CHECK(f.printer.first_byte() == 0x16);
    CHECK(f.stops_within(3s));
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
            f.agent.stop_stream();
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

    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.printer.set_gcodes_listing(disk_usage);
    messages.attach(f.agent);
    f.start();

    const int report = messages.wait_for(is_status);
    REQUIRE(report >= 0);
    CHECK(messages.all()[report].at("print").at("sdcard") == has_storage);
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

    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.reports_filament_level.store(reports_level);
    messages.attach(f.agent);
    f.start();

    const int report = messages.wait_for(is_status);
    REQUIRE(report >= 0);
    const nlohmann::json print = messages.all()[report].at("print");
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
        const nlohmann::json message = nlohmann::json::parse(payload);
        if (!is_status(message))
            return;
        std::lock_guard<std::mutex> lock(mutex);
        storage_reports.push_back(message.at("print").at("sdcard").get<bool>());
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

TEST_CASE("A configured CA file makes the status stream verify the printer's certificate", "[MoonrakerPrinterAgent][StatusStream]")
{
    Reports reports;
    StreamFixture f(Behavior::AnswersPings, true);
    reports.attach(f.agent);

    SECTION("The CA signed the printer's certificate")
    {
        f.start_with_ca(TEST_CERTIFICATE);
        CHECK(reports.wait_for(1));
    }
    SECTION("Another CA did")
    {
        f.agent.ws_timings.reconnect_delay = 50ms;
        f.start_with_ca(OTHER_CA_CERTIFICATE);
        // The printer completes no websocket upgrade, however often the stream retries
        CHECK_FALSE(f.printer.wait_for_ready_connections(1, 1500ms));
        CHECK(reports.times().empty());
    }
    CHECK(f.stops_within(3s));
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

TEST_CASE("Work for the printer before starts no heartbeat for the next", "[MoonrakerPrinterAgent][StatusStream]")
{
    Reports reports;
    StreamFixture f(Behavior::AnswersPingsWithoutStatus);
    f.agent.ws_timings.idle      = 200ms;
    f.agent.ws_timings.heartbeat = 200ms;
    reports.attach(f.agent);
    f.agent.connect_printer(connection_to(f.printer));
    REQUIRE(f.printer.wait_for_ready_connections(1));

    f.agent.dispatch_status("printer", 0); // The generation before the connection
    std::this_thread::sleep_for(800ms);
    CHECK(reports.times().empty());
    CHECK(f.stops_within(3s));
}

namespace {

nlohmann::json tool_settings(int extruders)
{
    nlohmann::json settings = {{"printer", {{"kinematics", "corexy"}}}};
    for (int i = 0; i < extruders; ++i)
        settings[i == 0 ? "extruder" : "extruder" + std::to_string(i)] = {{"nozzle_diameter", 0.4}, {"max_temp", 270}};
    return settings;
}

void answer_configfile(FakePrinter& printer, const nlohmann::json& configfile)
{
    printer.answer(CONFIG_QUERY, 200, {{"result", {{"status", {{"configfile", configfile}}}}}});
}

void answer_config(FakePrinter& printer, const nlohmann::json& settings) { answer_configfile(printer, {{"settings", settings}}); }

void answer_objects(FakePrinter& printer, const std::set<std::string>& objects)
{
    printer.answer(OBJECT_LIST, 200, {{"result", {{"objects", objects}}}});
}

// A Klipper that cannot load its config: it has read the file, loaded next to nothing and checked nothing.
void describe_config_error(FakePrinter& printer, const char* text)
{
    const nlohmann::json webhooks = {{"state", "error"}, {"state_message", text}};
    answer_objects(printer, {"webhooks", "configfile"});
    answer_configfile(printer, {{"config", {{"extruder", {{"nozzle_diameter", "0.4"}}}}}, {"settings", nlohmann::json::object()}});
    printer.answer_subscription({{"result", {{"status", {{"webhooks", webhooks}}}}}});
}

// An idle printer with this many extruders: its objects, its config and its readings.
void describe_printer(FakePrinter& printer, int extruders)
{
    std::set<std::string> objects = {"print_stats", "toolhead", "webhooks"};
    nlohmann::json        status  = {{"print_stats", {{"state", "standby"}}},
                                     {"toolhead", {{"extruder", "extruder"}}},
                                     {"webhooks", {{"state", "ready"}, {"state_message", "Printer is ready"}}}};
    for (int i = 0; i < extruders; ++i) {
        const std::string name = i == 0 ? "extruder" : "extruder" + std::to_string(i);
        objects.insert(name);
        status[name] = {{"temperature", 25.0 + i}, {"target", 0.0}};
    }
    answer_objects(printer, objects);
    answer_config(printer, tool_settings(extruders));
    printer.answer_subscription({{"result", {{"status", status}}}});
}

nlohmann::json notice(const char* method) { return {{"jsonrpc", "2.0"}, {"method", method}}; }

nlohmann::json update(nlohmann::json objects)
{
    nlohmann::json message = notice("notify_status_update");
    message["params"]      = nlohmann::json::array({std::move(objects), 1.0});
    return message;
}

nlohmann::json job(const char* state) { return update({{"print_stats", {{"state", state}}}}); }

// A status report with this in its `print`.
std::function<bool(const nlohmann::json&)> status_with(const std::string& pointer, nlohmann::json value)
{
    return [pointer = nlohmann::json::json_pointer("/print" + pointer), value = std::move(value)](const nlohmann::json& message) {
        return is_status(message) && message.contains(pointer) && message.at(pointer) == value;
    };
}

// A manifest that lists these tools.
std::function<bool(const nlohmann::json&)> manifest_with_tools(std::vector<std::string> tools)
{
    return [tools = std::move(tools)](const nlohmann::json& message) {
        const nlohmann::json::json_pointer listed("/info/capabilities/topology/tools");
        std::vector<std::string>           ids;
        if (is_manifest(message) && message.contains(listed))
            for (const nlohmann::json& tool : message.at(listed))
                ids.push_back(tool.at("id").get<std::string>());
        return is_manifest(message) && ids == tools;
    };
}

std::ptrdiff_t count_of(const std::vector<std::string>& requests, const std::string& name)
{
    return std::count(requests.begin(), requests.end(), name);
}

constexpr int KLIPPER_UNREACHABLE = 0x03004801;

// The status reports after message `after`.
std::vector<nlohmann::json> reports_after(Messages& messages, int after)
{
    std::vector<nlohmann::json> prints;
    const std::vector<nlohmann::json> all = messages.all();
    for (std::size_t i = static_cast<std::size_t>(after + 1); i < all.size(); ++i)
        if (is_status(all[i]))
            prints.push_back(all[i].at("print"));
    return prints;
}

} // namespace

TEST_CASE("The manifest comes before the first status, and again only when it changes", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 20ms;
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.start();
    REQUIRE(f.printer.wait_for_ready_connections(1));
    // Each changes the job's state, so each is reported at once.
    for (const char* state : {"printing", "paused", "printing"})
        f.printer.notify(job(state));

    REQUIRE(messages.wait_for_count(5));
    std::vector<nlohmann::json> all = messages.all();
    CHECK(is_manifest(all[0]));
    CHECK_FALSE(all[0].at("info").contains("sequence_id"));
    CHECK(all[0].at("info").at("result") == 0);
    CHECK(std::all_of(all.begin() + 1, all.begin() + 5, is_status));

    answer_objects(f.printer, {"print_stats", "toolhead", "webhooks", "extruder", "fan_generic aux_fan"});
    f.printer.notify(notice("notify_klippy_disconnected"));
    const int changed = messages.wait_for([](const nlohmann::json& message) {
        return is_manifest(message) && message.at("info").at("capabilities").at("flags").at("support_aux_fan") == true;
    });
    // The fifth message is followed by the report of the lost Klipper, then by the new connection's.
    CHECK(changed == 6);
    REQUIRE(messages.wait_for_count(8));
    all = messages.all();
    CHECK(is_status(all[5]));
    CHECK(is_status(all[7]));
    CHECK(f.stops_within(3s));
}

TEST_CASE("A restart of Klipper brings the new config", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 20ms;
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.start();
    REQUIRE(messages.wait_for(manifest_with_tools({"T0"})) == 0);
    REQUIRE(f.printer.wait_for_ready_connections(1));

    SECTION("with another tool")
    {
        describe_printer(f.printer, 2);
        f.printer.notify(notice("notify_klippy_disconnected"));
        const int manifest = messages.wait_for(manifest_with_tools({"T0", "T1"}));
        const int status   = messages.wait_for(status_with("/device/extruder/info/1/id", 1));
        REQUIRE(manifest > 0);
        CHECK(status == manifest + 1);
        CHECK(messages.all()[status].at("print").at("device").at("extruder").at("info").size() == 2);
    }
    SECTION("that Klipper cannot load, so the tools stay as they were")
    {
        describe_config_error(f.printer, "Option 'x' is not valid");
        f.printer.notify(notice("notify_klippy_disconnected"));
        const int status = messages.wait_for(status_with("/message", "Option 'x' is not valid"));
        REQUIRE(status > 0);
        const nlohmann::json print = messages.all()[status].at("print");
        CHECK(print.at("print_error") == 0x03004803);
        CHECK(print.at("nozzle_temp_range") == nlohmann::json({0, 270}));
        CHECK(print.at("device").at("extruder").at("info").size() == 1);
        const std::vector<nlohmann::json> all = messages.all();
        CHECK(std::count_if(all.begin(), all.end(), is_manifest) == 1);
    }
    CHECK(f.stops_within(3s));
}

TEST_CASE("A stream asks at once for what it missed when Klipper gets ready", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 1h; // So that nothing but the notice makes it ask again
    describe_printer(f.printer, 1);
    messages.attach(f.agent);

    SECTION("the config")
    {
        const unsigned status = GENERATE(200u, 503u); // Klipper has no settings yet, or is away
        f.printer.answer_next(CONFIG_QUERY, status, {{"result", {{"status", {{"configfile", {{"settings", nlohmann::json::object()}}}}}}}});
        f.start();
        REQUIRE(messages.wait_for(is_status) == 1);
        CHECK_FALSE(manifest_with_tools({"T0"})(messages.all()[0]));

        f.printer.notify(notice("notify_klippy_ready"));
        CHECK(messages.wait_for(manifest_with_tools({"T0"})) > 1);
    }
    SECTION("the subscription")
    {
        f.printer.set_klipper_away(true);
        f.start();
        REQUIRE(messages.wait_for(status_with("/print_error", 50350081)) > 0);

        f.printer.set_klipper_away(false);
        f.printer.notify(notice("notify_klippy_ready"));
        CHECK(messages.wait_for(status_with("/nozzle_temper", 25.0)) > 0);
    }
    // On the same connection, so no notice can be missed between two
    const std::vector<std::string> requests = f.printer.requests();
    CHECK(count_of(requests, "server.connection.identify") == 1);
    CHECK(count_of(requests, SUBSCRIBE) == 2);
    CHECK(f.stops_within(3s));
}

TEST_CASE("A stream that missed nothing goes on as it was when Klipper gets ready", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.start();
    f.printer.notify(job("printing"));
    const int printing = messages.wait_for(status_with("/gcode_state", "RUNNING"));
    REQUIRE(printing > 0);

    f.printer.notify(notice("notify_klippy_ready"));
    const int ready = messages.wait_for(is_status, printing);
    REQUIRE(ready > printing);
    CHECK(messages.all()[ready].at("print").at("gcode_state") == "RUNNING");
    f.printer.notify(job("paused"));
    CHECK(messages.wait_for(status_with("/gcode_state", "PAUSE"), ready) > ready);
    CHECK(count_of(f.printer.requests(), SUBSCRIBE) == 1);
    CHECK(f.stops_within(3s));
}

TEST_CASE("A stream asks again until Klipper is back, less and less often", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    const bool tls = GENERATE(false, true);
    StreamFixture f(Behavior::AnswersPings, tls);
    f.agent.ws_timings.reconnect_delay = 1ms;
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.printer.set_klipper_away(true);
    f.start();
    CHECK(messages.wait_for(status_with("/print_error", 50350081)) > 0);
    // Had the delay no limit, the last of these would come after minutes
    REQUIRE(f.printer.wait_for_requests(SUBSCRIBE, 20));
    const auto times = f.printer.request_times(SUBSCRIBE);
    for (std::size_t i = 1; i < times.size(); ++i) {
        CAPTURE(i);
        CHECK(times[i] - times[i - 1] >= std::chrono::milliseconds(1 << std::min<std::size_t>(i - 1, 5)));
    }

    // No notice tells it
    SECTION("ready")
    {
        f.printer.set_klipper_away(false);
        CHECK(messages.wait_for(manifest_with_tools({"T0"})) > 0);
        CHECK(messages.wait_for(status_with("/nozzle_temper", 25.0)) > 0);
    }
    SECTION("with an error, which Moonraker announces to nobody")
    {
        describe_config_error(f.printer, "Option 'x' is not valid");
        f.printer.set_klipper_away(false);
        const int status = messages.wait_for(status_with("/message", "Option 'x' is not valid"));
        REQUIRE(status > 0);
        CHECK(messages.all()[status].at("print").at("print_error") == 50350083);
    }
    CHECK(count_of(f.printer.requests(), "server.connection.identify") == 1);
    CHECK(f.stops_within(3s));
}

TEST_CASE("A restart of Moonraker alone is no failure", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::HangsUp);
    f.agent.ws_timings.reconnect_delay = 1ms;
    describe_printer(f.printer, 1);
    f.printer.answer_subscription({{"result", {{"status", {{"print_stats", {{"state", "printing"}}}}}}}});
    messages.attach(f.agent);
    f.start();
    const int printing = messages.wait_for(status_with("/gcode_state", "RUNNING"));
    REQUIRE(printing > 0);
    // It refuses the first subscription, until it has found Klipper again.
    f.printer.set_klipper_away(true);
    const int away = messages.wait_for(status_with("/homed_axes", ""), printing);
    REQUIRE(away > printing);
    CHECK(messages.all()[away].at("print").at("print_error") == 0);
    CHECK(messages.all()[away].at("print").at("gcode_state") == "RUNNING");
    CHECK(f.stops_within(3s));
}

TEST_CASE("A restart of Klipper is no failure unless it stays away", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 1ms;
    f.agent.ws_timings.heartbeat       = 1min; // So that only what changed is sent
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.start();
    f.printer.notify(job("printing"));
    const int printing = messages.wait_for(status_with("/gcode_state", "RUNNING"));
    REQUIRE(printing > 0);

    SECTION("it is back before the fourth refusal")
    {
        f.printer.refuse_subscriptions(3);
        f.printer.notify(notice("notify_klippy_disconnected"));
        const int back = messages.wait_for(status_with("/gcode_state", "IDLE"), printing);
        REQUIRE(back > printing);
        const std::vector<nlohmann::json> reports = reports_after(messages, printing);
        REQUIRE(reports.size() == 5); // Of the notice, the three refusals and the answer
        for (std::size_t i = 0; i < 4; ++i) {
            CAPTURE(i);
            CHECK(reports[i].at("print_error") == 0);
            CHECK(reports[i].at("gcode_state") == "RUNNING");
            CHECK(reports[i].at("homed_axes") == "");
            CHECK(reports[i].at("nozzle_temper") == 25.0);
        }
        CHECK(reports[4].at("print_error") == 0);
    }
    SECTION("it is still away at the fourth")
    {
        f.printer.set_klipper_away(true);
        f.printer.notify(notice("notify_klippy_disconnected"));
        const int away = messages.wait_for(status_with("/print_error", KLIPPER_UNREACHABLE), printing);
        REQUIRE(away > printing);
        CHECK(messages.all()[away].at("print").at("gcode_state") == "FAILED");
        CHECK(away == printing + 5);
        for (int i = printing + 1; i < away; ++i)
            CHECK(status_with("/print_error", 0)(messages.all()[i]));

        // Klipper answers no later connection either, whose first refusals are no news.
        f.printer.notify(notice("notify_klippy_disconnected"));
        REQUIRE(f.printer.wait_for_ready_connections(3));
        REQUIRE(f.printer.wait_for_requests(SUBSCRIBE, f.printer.request_times(SUBSCRIBE).size() + 2));
        for (const nlohmann::json& print : reports_after(messages, away))
            CHECK(print.at("print_error") == KLIPPER_UNREACHABLE);

        f.printer.set_klipper_away(false);
        const int back = messages.wait_for(status_with("/print_error", 0), away);
        REQUIRE(back > away);
        CHECK(messages.all()[back].at("print").at("gcode_state") == "IDLE");
    }
    CHECK(f.stops_within(3s));
}

TEST_CASE("A printer without Klipper is reported so at the first refusal", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    FakePrinter next(Behavior::AnswersPings); // Outlives the agent, which may be connected to it at the end
    StreamFixture f(Behavior::AnswersPings);
    const ScopeGuard release_next([&next] { next.release(); });
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.agent.ws_timings.reconnect_delay = 1h;
    int before = -1;
    if (GENERATE(false, true)) { // What the agent knew of another printer says nothing of this one
        f.agent.connect_printer(connection_to(f.printer));
        before = messages.wait_for(is_status);
        REQUIRE(before > 0);
        f.printer.release();
    }
    next.set_klipper_away(true);
    f.agent.connect_printer(connection_to(next));
    const int first = messages.wait_for(is_status, before);
    REQUIRE(first > before);
    CHECK(messages.all()[first].at("print").at("print_error") == KLIPPER_UNREACHABLE);
    CHECK(messages.all()[first].at("print").at("gcode_state") == "FAILED");
}

TEST_CASE("A stream asks again for an object list or a config it could not read", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 1ms;
    describe_printer(f.printer, 1);
    answer_objects(f.printer, {"print_stats", "toolhead", "webhooks", "extruder", "fan_generic aux_fan"});
    f.printer.answer_next(GENERATE(CONFIG_QUERY, OBJECT_LIST), 503, nullptr);
    messages.attach(f.agent);
    f.start();
    CHECK(messages.wait_for([](const nlohmann::json& message) {
        return manifest_with_tools({"T0"})(message) && message.at("info").at("capabilities").at("flags").value("support_aux_fan", false);
    }) > 0);
    // Then it has everything
    CHECK_FALSE(f.printer.wait_for_requests(SUBSCRIBE, 3, 300ms));
    CHECK(f.stops_within(3s));
}

TEST_CASE("The config of an old Klipper, which tells no settings, is the one it read", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    describe_printer(f.printer, 1);
    answer_configfile(f.printer, {{"config", {{"extruder", {{"nozzle_diameter", "0.6"}, {"max_temp", "285"}}}}}});
    messages.attach(f.agent);
    f.start();
    REQUIRE(messages.wait_for(is_status) == 1);
    const nlohmann::json print = messages.all()[1].at("print");
    CHECK(print.at("nozzle_temp_range") == nlohmann::json({0, 285}));
    CHECK(print.at("device").at("nozzle").at("info").at(0).at("diameter").get<float>() == 0.6f);
    CHECK(f.stops_within(3s));
}

TEST_CASE("A printer that never tells its config is not asked without end", "[MoonrakerPrinterAgent][Report]")
{
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 1ms;
    f.agent.set_on_local_message_fn([](std::string, std::string) {});
    f.printer.answer(CONFIG_QUERY, 404, nullptr);
    f.start();
    // Once more after each delay up to the longest
    CHECK(f.printer.wait_for_requests(SUBSCRIBE, 7));
    CHECK_FALSE(f.printer.wait_for_requests(SUBSCRIBE, 8, 300ms));
    // Klipper has started again, so it may tell now
    f.printer.notify(notice("notify_klippy_ready"));
    CHECK(f.printer.wait_for_requests(SUBSCRIBE, 14));
    CHECK_FALSE(f.printer.wait_for_requests(SUBSCRIBE, 15, 300ms));
    CHECK(f.stops_within(3s));
}

TEST_CASE("Klipper's shutdown reaches the report with its text", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 20ms;
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.agent.ws_timings.heartbeat = 1min; // So that only what changed is sent
    f.start();
    f.printer.notify(job("printing"));
    REQUIRE(messages.wait_for(status_with("/gcode_state", "RUNNING")) > 0);

    const bool notice_first = GENERATE(false, true);
    CAPTURE(notice_first);
    const nlohmann::json shutdown = update({{"webhooks", {{"state", "shutdown"}, {"state_message", "MCU 'mcu' shutdown"}}}});
    if (notice_first)
        f.printer.notify(notice("notify_klippy_shutdown"));
    f.printer.notify(shutdown);
    if (!notice_first)
        f.printer.notify(notice("notify_klippy_shutdown"));
    const int down = messages.wait_for(status_with("/message", "MCU 'mcu' shutdown"));
    REQUIRE(down > 0);
    CHECK(messages.all()[down].at("print").at("print_error") == 50350083);
    CHECK(messages.all()[down].at("print").at("gcode_state") == "FAILED");
    // The text of the state before is never shown for the shutdown.
    CHECK(messages.wait_for(status_with("/print_error", 50350083)) <= down);
    for (const nlohmann::json& message : messages.all())
        CHECK(message.value("/print/message"_json_pointer, "") != "Printer is ready");

    // Both come from Moonraker, which goes on without Klipper. The error goes with the Klipper that had it.
    f.printer.set_klipper_away(true);
    f.printer.notify(notice("notify_klippy_disconnected"));
    const int away = messages.wait_for(status_with("/homed_axes", ""), down);
    REQUIRE(away > down);
    CHECK(messages.all()[away].at("print").at("print_error") == 0);
    CHECK_FALSE(messages.all()[away].at("print").contains("message"));

    REQUIRE(f.printer.wait_for_ready_connections(2));
    f.printer.notify(notice("notify_klippy_ready"));
    const int back = messages.wait_for(status_with("/gcode_state", "IDLE"), away);
    REQUIRE(back > away);
    CHECK(messages.all()[back].at("print").at("print_error") == 0);
    CHECK(f.stops_within(3s));
}

TEST_CASE("The last readings stay while Klipper starts", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 20ms;
    describe_printer(f.printer, 1);
    const auto readings = [](const char* state, double temperature, double target) {
        return nlohmann::json{{"webhooks", {{"state", state}, {"state_message", state}}},
                              {"print_stats", {{"state", "standby"}}},
                              {"toolhead", {{"homed_axes", "xyz"}, {"extruder", "extruder"}}},
                              {"extruder", {{"temperature", temperature}, {"target", target}}}};
    };
    f.printer.answer_subscription({{"result", {{"status", readings("ready", 210.5, 215.0)}}}});
    messages.attach(f.agent);
    f.start();
    REQUIRE(messages.wait_for(status_with("/nozzle_temper", 210.5)) == 1);
    REQUIRE(f.printer.wait_for_ready_connections(1));

    f.printer.answer_subscription({{"result", {{"status", readings("startup", 0.0, 0.0)}}}});
    f.printer.notify(notice("notify_klippy_disconnected"));
    REQUIRE(messages.wait_for(status_with("/nozzle_target_temper", 0.0)) == 3);
    const nlohmann::json starting = messages.all()[3].at("print");
    CHECK(starting.at("nozzle_temper") == 210.5);
    CHECK(starting.at("homed_axes") == "");
    CHECK(starting.at("print_error") == 0);

    // Once Klipper is ready a 0 counts, also one in the message that says so.
    REQUIRE(f.printer.wait_for_ready_connections(2));
    f.printer.notify(update(readings("ready", 0.0, 0.0)));
    f.printer.notify(job("printing")); // Sent at once, whatever became of the update before it
    const int printing = messages.wait_for(status_with("/gcode_state", "RUNNING"));
    REQUIRE(printing > 3);
    CHECK(messages.all()[printing].at("print").at("nozzle_temper") == 0.0);
    CHECK(f.stops_within(3s));
}

TEST_CASE("Stopping the status stream does not wait for Klipper", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::AnswersPings);
    f.agent.ws_timings.reconnect_delay = 1h;
    f.printer.set_klipper_away(true);
    f.start();
    REQUIRE(f.printer.wait_for_ready_connections(1));
    CHECK(f.stops_within(3s));
}

TEST_CASE("Stopping the status stream does not wait for the printer's config", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::AnswersPings);
    f.printer.stall(CONFIG_QUERY);
    if (GENERATE(false, true)) { // When it opens, or when it asks again
        f.agent.ws_timings.reconnect_delay = 1ms;
        f.printer.answer_next(CONFIG_QUERY, 503, nullptr);
    }
    f.start();
    REQUIRE(f.printer.wait_for_stalled_request());
    // The request sees the stop within 1 s of curl progress, and closing the websocket may take another.
    CHECK(f.stops_within(5s));
}

TEST_CASE("A connection reads the printer's description before its status", "[MoonrakerPrinterAgent][Connect]")
{
    Messages messages;
    StreamFixture f(Behavior::AnswersPings);
    describe_printer(f.printer, 1);
    messages.attach(f.agent);
    f.agent.connect_printer(connection_to(f.printer));
    REQUIRE(messages.wait_for(manifest_with_tools({"T0"})) == 0);

    const std::vector<std::string> requests = f.printer.requests();
    const auto status = std::find_if(requests.begin(), requests.end(), [](const std::string& request) {
        return request.find("webhooks") != std::string::npos;
    });
    REQUIRE(status != requests.end());
    CHECK(count_of({requests.begin(), status}, CONFIG_QUERY) == 1);
    // The stream reads the config again, which a restart of Klipper may have changed meanwhile.
    CHECK(count_of(requests, CONFIG_QUERY) == 2);
}

TEST_CASE("Work queued by an agent that is gone does nothing", "[MoonrakerPrinterAgent][Report]")
{
    int delivered = 0;
    HeldQueue queue;
    FakePrinter printer(Behavior::AnswersPings);
    auto agent = std::make_unique<StreamAgent>("");
    queue.attach(*agent);
    agent->set_on_local_message_fn([&](std::string, std::string) { ++delivered; });
    agent->start_stream(printer.base_url());
    REQUIRE(queue.wait_for_pending(1));

    SECTION("the agent is gone")
    {
        agent.reset();
        queue.run_pending();
        CHECK(delivered == 0);
    }
    SECTION("the agent is still there")
    {
        queue.run_pending();
        CHECK(delivered == 2); // The manifest and the status
    }
    printer.release();
}

TEST_CASE("A report queued for one printer is not sent once another is connected", "[MoonrakerPrinterAgent][Report]")
{
    Messages messages;
    FakePrinter next(Behavior::AnswersPingsWithoutStatus);
    StreamFixture f(Behavior::AnswersPings);
    describe_printer(f.printer, 2);
    messages.attach(f.agent);
    f.queue.attach(f.agent);
    f.agent.connect_printer(connection_to(f.printer));
    REQUIRE(f.queue.wait_for_pending(1));

    SECTION("another printer")
    {
        f.agent.connect_printer(connection_to(next));
        REQUIRE(next.wait_for_ready_connections(1));
        f.queue.run_pending();
        CHECK(messages.all().empty());
        // Nor does what it asks for later hold anything of the printer before.
        next.notify(job("printing"));
        REQUIRE(f.queue.wait_for_pending(1));
        f.queue.run_pending();
        REQUIRE(messages.all().size() == 2);
        CHECK(manifest_with_tools({})(messages.all()[0]));
        CHECK_FALSE(messages.all()[1].at("print").contains("nozzle_temper"));
    }
    SECTION("no printer")
    {
        f.agent.disconnect_printer();
        f.queue.run_pending();
        CHECK(messages.all().empty());
    }
    next.release();
}

TEST_CASE("A disconnect during the connection queries keeps the status stream from starting", "[MoonrakerPrinterAgent][StatusStream]")
{
    StreamFixture f(Behavior::StallsHttp);
    f.agent.connect_printer(connection_to(f.printer));
    REQUIRE(f.printer.wait_for_http_requests(1));

    // disconnect_printer joins the worker running the stalled query, so it is called aside and the
    // printer is released to let that query return.
    auto disconnecting = std::async(std::launch::async, [&] { f.agent.disconnect_printer(); });
    f.printer.release();
    // The query has returned once the printer hangs up on it, and a stream would connect right after.
    REQUIRE(f.printer.wait_for_http_hang_ups(1));
    CHECK_FALSE(f.printer.wait_for_ready_connections(1, 500ms));
    disconnecting.wait();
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

namespace {

const char* const LANE_DATA   = "/server/database/item?namespace=lane_data";
const char* const HAPPY_HARE  = "/printer/objects/query?mmu";
const char* const CFS_BOX     = "/printer/objects/query?box";
const char* const TOOL_SPOOLS = "/printer/objects/query?print_task_config&filament_detect";
const char* const QIDI_LIST   = "/server/files/config/officiall_filas_list.cfg";

std::string qidi_slots_query()
{
    std::string target = "/printer/objects/query?save_variables=variables&multi_color_controller=box,extra";
    for (int slot = 0; slot < 16; ++slot)
        target += "&box_stepper%20slot" + std::to_string(slot) + "=runout_button";
    return target;
}

// What Moonraker answers to a query for printer objects.
nlohmann::json objects_answer(nlohmann::json objects) { return {{"result", {{"status", std::move(objects)}}}}; }

// Two loaded lanes, as AFC and others leave them in Moonraker's database.
void answer_lanes(FakePrinter& printer)
{
    const nlohmann::json lanes = {{"lane1", {{"lane", "0"}, {"material", "PLA"}, {"color", "#FF0000"}}},
                                  {"lane2", {{"lane", "1"}, {"material", "PETG"}, {"color", "#00FF00"}}}};
    printer.answer(LANE_DATA, 200, {{"result", {{"namespace", "lane_data"}, {"value", lanes}}}});
}

// An agent that a test points at a printer and at the devices the app would have.
template<class Agent> class DeviceAgent : public Agent
{
public:
    DeviceAgent() : Agent("") {}
    ~DeviceAgent() override { this->shutdown(); }

    using MoonrakerPrinterAgent::command_timings;
    using MoonrakerPrinterAgent::dispatch_status;
    using MoonrakerPrinterAgent::enqueue_command;
    using MoonrakerPrinterAgent::ws_timings;

    std::function<MachineObject*(const std::string&)> devices;
    std::function<void(const std::string&)> on_feature_asked; // By the app, with the device's id

    bool supports_feature(const std::string& dev_id, const std::string& feature) const override
    {
        if (on_feature_asked)
            on_feature_asked(dev_id);
        return Agent::supports_feature(dev_id, feature);
    }

    // As when a connection begins, before the printer was asked anything.
    void set_printer(const std::string& base_url, const std::string& address = {})
    {
        std::lock_guard<std::recursive_mutex> lock(this->connect_mutex);
        this->device_info.dev_id   = "printer";
        this->device_info.dev_ip   = address;
        this->device_info.base_url = base_url;
    }

    void set_access_code(const std::string& code)
    {
        std::lock_guard<std::recursive_mutex> lock(this->connect_mutex);
        this->device_info.api_key = code;
    }

    // Waits until no filament read is under way, so that what the last one found is queued.
    bool reads_filament() const { return this->filament_fetch_in_flight.load() != 0; }

    bool wait_for_filament_read()
    {
        const auto give_up = std::chrono::steady_clock::now() + 10s;
        while (reads_filament() && std::chrono::steady_clock::now() < give_up)
            std::this_thread::sleep_for(1ms);
        return !reads_filament();
    }

protected:
    bool init_device_info(const PrinterConnectionParams& params) override
    {
        set_printer("http://" + params.host + ":" + params.port, params.host);
        this->device_info.dev_id = params.dev_id;
        return true;
    }

    MachineObject* find_device(const std::string& dev_id) const override { return devices ? devices(dev_id) : nullptr; }
};

// Reads the filament in the background, as with "Use printer agents" on.
class SubscribedAgent : public DeviceAgent<MoonrakerPrinterAgent>
{
public:
    ~SubscribedAgent() override { shutdown(); }
    FilamentSyncMode get_filament_sync_mode() const override { return FilamentSyncMode::subscription; }
};

// A printer, its agent, and the app's side of them: a device in a device manager, the main thread's queue, and the
// messages the agent has delivered, which the app applies when it gets to them.
template<class Agent = DeviceAgent<MoonrakerPrinterAgent>> struct DeviceFixture
{
    DeviceFixture()
    {
        agent->devices = [this](const std::string& dev_id) { return manager.get_my_machine(dev_id); };
        agent->set_on_local_message_fn([this](std::string dev_id, std::string payload) { inbox.emplace_back(dev_id, payload); });
        queue.attach(*agent);
        device = add_device("printer");
    }

    // Runs before the members are destroyed, so the agent never joins a stream the printer still holds open.
    ~DeviceFixture() { printer.release(); }

    MachineObject* add_device(const std::string& dev_id)
    {
        BBLocalMachine machine;
        machine.dev_id       = dev_id;
        machine.dev_name     = dev_id;
        machine.dev_ip       = "192.0.2.60";
        MachineObject* added = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(added != nullptr);
        REQUIRE(manager.get_my_machine(dev_id) == added);
        return added;
    }

    // Connects, and runs the main thread until the app hears of it. The agent has read the printer's config by then.
    void connect_to(const FakePrinter& to, const std::string& dev_id = "printer")
    {
        bool connected = false;
        agent->set_on_local_connect_fn([&connected](int, std::string, std::string) { connected = true; });
        PrinterConnectionParams params = connection_to(to);
        params.dev_id                  = dev_id;
        agent->connect_printer(params);
        REQUIRE(queue.run_until([&connected] { return connected; }));
        agent->set_on_local_connect_fn(nullptr);
    }

    bool pull() { return agent->fetch_filament_info("printer", FilamentSyncMode::pull); }

    // Applies the messages delivered so far.
    void read_inbox()
    {
        for (const auto& [dev_id, payload] : std::exchange(inbox, {}))
            if (MachineObject* addressed = manager.get_my_machine(dev_id))
                CHECK(addressed->parse_json("lan", payload) == 0);
    }

    FakePrinter printer{Behavior::AnswersPings};
    HeldQueue queue;
    std::vector<std::pair<std::string, std::string>> inbox; // The device's id and the message
    AppConfig config;
    std::shared_ptr<Agent> agent = std::make_shared<Agent>();
    NetworkAgent network{nullptr, agent};
    DeviceManager manager{&network, false, &config};
    MachineObject* device = nullptr;
};

// A printer with two tools that also answers a query of its status, for the second tool is reported once it was read.
void describe_two_tools(FakePrinter& printer)
{
    describe_printer(printer, 2);
    printer.answer("/printer/objects/query?extruder&extruder1&print_stats&toolhead&virtual_sdcard&webhooks", 200,
                   objects_answer({{"print_stats", {{"state", "standby"}}},
                                   {"toolhead", {{"extruder", "extruder"}}},
                                   {"webhooks", {{"state", "ready"}, {"state_message", "Printer is ready"}}},
                                   {"extruder", {{"temperature", 25.0}, {"target", 0.0}}},
                                   {"extruder1", {{"temperature", 26.0}, {"target", 0.0}}}}));
}

// The device's boxes: the name shown, the tools fed, and the material of each slot, empty for an empty one.
nlohmann::json boxes_of(const MachineObject& device)
{
    nlohmann::json boxes = nlohmann::json::array();
    for (const auto& [id, box] : device.GetFilaSystem()->GetAmsList()) {
        nlohmann::json slots = nlohmann::json::array();
        for (const auto& [slot, tray] : box->GetTrays())
            slots.push_back(tray->m_fila_type);
        boxes.push_back({box->GetDisplayName().ToStdString(), box->GetBindedExtruderSet(), slots});
    }
    return boxes;
}

// The material on each of the device's spool holders.
std::vector<std::string> holders_of(const MachineObject& device)
{
    std::vector<std::string> spools;
    for (const DevAmsTray& tray : device.vt_slot)
        spools.push_back(tray.m_fila_type);
    return spools;
}

std::string version_of(const MachineObject& device)
{
    const auto ota = device.module_vers.find("ota");
    return ota != device.module_vers.end() ? ota->second.sw_ver : std::string();
}

// The address of a port nothing listens on.
std::string closed_address()
{
    net::io_context ioc;
    tcp::acceptor   acceptor{ioc, {net::ip::make_address("127.0.0.1"), 0}};
    return "http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port());
}

const nlohmann::json LANE_BOX = {{"AMS-1", {0}, {"PLA", "PETG"}}};

// Only the request for `target` is answered, and that with a refusal.
template<class Agent> void check_ready_after_one_answer(const std::string& target)
{
    CAPTURE(target);
    DeviceFixture<DeviceAgent<Agent>> f;
    f.printer.answer_only(target, 501);
    f.agent->set_printer(f.printer.base_url());
    CHECK_FALSE(f.pull());
    CHECK(f.device->is_info_ready(true));
}

} // namespace

TEST_CASE("A pull has the slots in the device model when it returns", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<> f;
    describe_printer(f.printer, 1);
    answer_lanes(f.printer);
    f.connect_to(f.printer);
    // The stream reads whether there is room for a file before its first report.
    REQUIRE(f.queue.run_until([&f] {
        return std::any_of(f.inbox.begin(), f.inbox.end(),
                           [](const auto& message) { return status_with("/sdcard", true)(nlohmann::json::parse(message.second)); });
    }));
    REQUIRE_FALSE(f.device->is_info_ready(true));

    CHECK(f.pull());
    CHECK(boxes_of(*f.device) == LANE_BOX);
    CHECK(f.device->is_info_ready(true));
    CHECK(f.device->is_online());
    CHECK(f.device->is_support_send_to_sdcard);
    CHECK(f.device->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL);
    CHECK(version_of(*f.device) == "v0.9.0");
}

TEST_CASE("A pull makes a printer ready that answers without a Moonraker status", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<> f;
    f.printer.refuse_klipper_requests(501);
    f.agent->set_printer(f.printer.base_url());
    const float temperature = f.device->GetExtderSystem()->GetNozzleTempCurrent(0);

    CHECK_FALSE(f.pull());
    CHECK(f.device->is_info_ready(true));
    CHECK(version_of(*f.device) == "1.0.0");
    CHECK(f.device->is_support_send_to_sdcard);
    CHECK(f.device->GetExtderSystem()->GetNozzleTempCurrent(0) == temperature);
    CHECK(boxes_of(*f.device).empty());
}

TEST_CASE("Any answer during a pull shows that the printer is there", "[MoonrakerPrinterAgent][Pull]")
{
    for (const char* target : {LANE_DATA, HAPPY_HARE, CFS_BOX, TOOL_SPOOLS})
        check_ready_after_one_answer<MoonrakerPrinterAgent>(target);
    for (const std::string& target : {std::string("/server/info"), std::string(QIDI_LIST), qidi_slots_query()})
        check_ready_after_one_answer<QidiPrinterAgent>(target);
}

TEST_CASE("A pull from a printer that does not answer changes nothing", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<> f;
    f.device->set_online_state(false);
    f.agent->set_printer(closed_address());
    CHECK_FALSE(f.pull());
    CHECK_FALSE(f.device->is_info_ready(false));
    CHECK(f.device->module_vers.empty());
    CHECK(f.device->m_push_count == 0);
    CHECK_FALSE(f.device->is_online());
    f.queue.run_pending();
    CHECK(f.inbox.empty());

    SECTION("nor does it empty the boxes of one that was there")
    {
        answer_lanes(f.printer);
        f.agent->set_printer(f.printer.base_url());
        REQUIRE(f.pull());
        f.agent->set_printer(closed_address());
        CHECK_FALSE(f.pull());
        CHECK(boxes_of(*f.device) == LANE_BOX);
        f.queue.run_pending();
        f.read_inbox();
        CHECK(boxes_of(*f.device) == LANE_BOX);
    }
}

TEST_CASE("A stock Creality printer is ready through its own ports", "[MoonrakerPrinterAgent][CrealityPrintAgent][Pull]")
{
    DeviceFixture<DeviceAgent<CrealityPrintAgent>> f;
    f.printer.answer("/info", 200, {{"model", "A printer without a CFS"}});
    f.agent->set_printer(closed_address(), f.printer.host() + ":" + f.printer.port());
    CHECK_FALSE(f.pull());
    CHECK(f.device->is_info_ready(true));
    CHECK(version_of(*f.device) == "1.0.0");
    CHECK(f.device->is_support_send_to_sdcard);
    CHECK(f.device->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL);

    SECTION("and not when it answers there no more")
    {
        DeviceFixture<DeviceAgent<CrealityPrintAgent>> gone;
        gone.agent->set_printer(closed_address(), closed_address().substr(7));
        CHECK_FALSE(gone.pull());
        CHECK_FALSE(gone.device->is_info_ready(false));
    }
}

TEST_CASE("Each filament system arrives as its own box", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<> f;
    describe_two_tools(f.printer);

    SECTION("AFC's lanes, on the tool its objects name")
    {
        answer_objects(f.printer, {"print_stats", "toolhead", "webhooks", "extruder", "extruder1", "AFC", "AFC_lane lane1"});
        answer_lanes(f.printer);
        f.printer.answer("/printer/objects/query?AFC", 200, objects_answer({{"AFC", {{"lanes", {"lane1", "lane2"}}}}}));
        f.printer.answer("/printer/objects/query?AFC_lane%20lane1&AFC_lane%20lane2", 200,
                         objects_answer({{"AFC_lane lane1", {{"extruder", "extruder1"}}}, {"AFC_lane lane2", {{"extruder", "extruder1"}}}}));
        f.connect_to(f.printer);
        CHECK(f.pull());
        CHECK(boxes_of(*f.device) == nlohmann::json{{"AFC", {1}, {"PLA", "PETG"}}});
        CHECK(holders_of(*f.device) == std::vector<std::string>{"", ""});
    }
    SECTION("Happy Hare's gates, on the tool its config names")
    {
        f.printer.answer(HAPPY_HARE, 200,
                         objects_answer({{"mmu", {{"num_gates", 3}, {"gate_status", {1, 0, 2}}, {"gate_material", {"PLA", "", "ABS"}},
                                                  {"gate_color", {"ff0000", "", "00ff00"}}, {"gate_temperature", {210, 0, 250}}}}}));
        f.printer.answer("/printer/objects/query?mmu_machine", 200,
                         objects_answer({{"mmu_machine", {{"unit_0", {{"name", "box"}, {"first_gate", 0}, {"num_gates", 3}}}}}}));
        answer_configfile(f.printer, {{"settings", tool_settings(2)}, {"config", {{"mmu_unit box", {{"extruder_name", "extruder1"}}}}}});
        f.connect_to(f.printer);
        CHECK(f.pull());
        CHECK(boxes_of(*f.device) == nlohmann::json{{"Happy Hare", {1}, {"PLA", "", "ABS"}}});
    }
    SECTION("the slots of a CFS")
    {
        const nlohmann::json tray = {{"state", "connect"}, {"material_type", {"000001", "-1", "000003", "-1"}},
                                     {"color_value", {"0ff0000", "-1", "000ff00", "-1"}}};
        f.printer.answer(CFS_BOX, 200, objects_answer({{"box", {{"T1", tray}}}}));
        f.connect_to(f.printer);
        CHECK(f.pull());
        CHECK(boxes_of(*f.device) == nlohmann::json{{"CFS", {0}, {"PLA", "", "PETG"}}});

        // Several boxes are told apart by their names.
        f.printer.answer(CFS_BOX, 200, objects_answer({{"box", {{"T1", tray}, {"T2", tray}}}}));
        CHECK(f.pull());
        CHECK(boxes_of(*f.device) == nlohmann::json{{"CFS 1", {0}, {"PLA", "", "PETG", ""}}, {"CFS 2", {0}, {"PLA", "", "PETG"}}});
    }
    SECTION("a spool on each tool, which is no box")
    {
        f.printer.answer(TOOL_SPOOLS, 200,
                         objects_answer({{"print_task_config", {{"filament_exist", {false, true}}, {"filament_type", {"PLA", "PETG"}},
                                                                {"filament_color_rgba", {"FF0000FF", "00FF00FF"}}}}}));
        f.connect_to(f.printer);
        CHECK(f.pull());
        CHECK(boxes_of(*f.device).empty());
        CHECK(holders_of(*f.device) == std::vector<std::string>{"", "PETG"});
    }
}

TEST_CASE("A pull reports a holder without a named spool as unknown", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<> f;
    describe_two_tools(f.printer);
    f.printer.answer(TOOL_SPOOLS, 200,
                     objects_answer({{"print_task_config", {{"filament_exist", {true}}, {"filament_type", {"PLA"}}}}}));
    f.connect_to(f.printer);

    // Only tool 0 names a spool. What is on tool 1's holder is unknown.
    REQUIRE(f.pull());
    REQUIRE(f.device->vt_slot.size() == 2);
    CHECK(f.device->vt_slot[0].id == "255");
    CHECK(f.device->vt_slot[0].m_fila_type == "PLA");
    CHECK_FALSE(f.device->vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(f.device->vt_slot[0].is_empty);
    CHECK(f.device->vt_slot[1].id == "254");
    CHECK_FALSE(f.device->vt_slot[1].is_slot_placeholder);
    CHECK_FALSE(f.device->vt_slot[1].is_empty);

    // Loaded lane data takes precedence over print_task_config and reports
    // no direct spools, so the contents of both holders are unknown.
    answer_lanes(f.printer);
    REQUIRE(f.pull());
    CHECK_FALSE(boxes_of(*f.device).empty());
    REQUIRE(f.device->vt_slot.size() == 2);
    CHECK(f.device->vt_slot[0].id == "255");
    CHECK(f.device->vt_slot[1].id == "254");
    for (const auto& tray : f.device->vt_slot) {
        CHECK_FALSE(tray.is_slot_placeholder);
        CHECK_FALSE(tray.is_empty);
        CHECK(tray.m_fila_type.empty());
    }
}

TEST_CASE("A print maps to the holder of a tool whose spool the printer does not name", "[MoonrakerPrinterAgent][Pull][DevMapping]")
{
    DeviceFixture<> f;
    const int       tools = GENERATE(1, 2);
    CAPTURE(tools);
    if (tools == 1)
        describe_printer(f.printer, 1);
    else
        describe_two_tools(f.printer);
    f.connect_to(f.printer);
    f.pull(); // Finds no filament system to read.
    f.read_inbox();
    REQUIRE(f.device->vt_slot.size() == static_cast<size_t>(tools));

    FilamentInfo filament;
    filament.id    = 0;
    filament.type  = "PLA";
    filament.color = "#FF0000FF";
    // Each tool prints from its own holder.
    for (int tool = 0; tool < tools; ++tool) {
        CAPTURE(tool);
        std::vector<FilamentInfo> result;
        DevMappingUtil::ams_filament_mapping(f.device, {filament}, result, {true, true, true, true}, {}, false, tool);
        REQUIRE(result.size() == 1);
        CHECK(result[0].ams_id == std::to_string(VIRTUAL_TRAY_MAIN_ID - tool));
        CHECK(DevMappingUtil::is_valid_mapping_result(f.device, result, true));
    }
}

TEST_CASE("Lanes are named after the system that reports them", "[MoonrakerPrinterAgent][Pull]")
{
    struct System
    {
        std::set<std::string> objects;
        std::string           first, second; // The titles of its boxes
    };
    const System system = GENERATE(System{{"AFC", "AFC_lane lane1", "AFC_lane lane2"}, "AFC 1", "AFC 2"},
                                   System{{"mmu", "mmu_machine"}, "Happy Hare 1", "Happy Hare 2"}, System{{}, "AMS-1", "AMS-2"});
    const std::string material = GENERATE("PLA", ""); // Empty lanes are read as another source
    CAPTURE(system.first, material);

    DeviceFixture<> f;
    describe_two_tools(f.printer);
    f.printer.answer(LANE_DATA, 200,
                     {{"result", {{"namespace", "lane_data"},
                                  {"value", {{"lane1", {{"lane", "0"}, {"extruder_index", 0}, {"material", material}}},
                                             {"lane2", {{"lane", "1"}, {"extruder_index", 1}, {"material", material}}}}}}}});
    std::set<std::string> objects = {"print_stats", "toolhead", "webhooks", "extruder", "extruder1"};
    objects.insert(system.objects.begin(), system.objects.end());
    answer_objects(f.printer, objects);
    f.connect_to(f.printer);
    CHECK(f.pull());
    CHECK(boxes_of(*f.device) == nlohmann::json{{system.first, {0}, {material}}, {system.second, {1}, {material}}});
}

TEST_CASE("A Qidi Box and the spool beside it arrive together", "[MoonrakerPrinterAgent][QidiPrinterAgent][Pull]")
{
    DeviceFixture<DeviceAgent<QidiPrinterAgent>> f;
    nlohmann::json objects = {{"save_variables", {{"variables", {{"box_count", 1}}}}},
                              {"multi_color_controller", {{"extra", {{"filament_info", {{"filament_type", "ABS"}}}}}}}};
    for (int slot = 0; slot < 4; ++slot)
        objects["box_stepper slot" + std::to_string(slot)] = {{"runout_button", slot == 2 ? 1 : 0}};
    f.printer.answer(qidi_slots_query(), 200, objects_answer(objects));
    f.agent->set_printer(f.printer.base_url());

    CHECK(f.pull());
    CHECK(boxes_of(*f.device) == nlohmann::json{{"Qidi Box 1", {0}, {"PLA", "PLA", "", "PLA"}}});
    CHECK(holders_of(*f.device) == std::vector<std::string>{"ABS"});

    // Its slots cannot be read now, which is not to say that the Box is gone.
    f.printer.answer(qidi_slots_query(), 503, nlohmann::json::object());
    CHECK_FALSE(f.pull());
    CHECK(boxes_of(*f.device).size() == 1);
}

TEST_CASE("In subscription mode the filament read ends in a report", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<SubscribedAgent> f;
    f.printer.answer(CFS_BOX, 200, objects_answer({{"box", {{"T1", {{"state", "connect"}, {"material_type", {"000001"}}}}}}}));
    f.agent->set_printer(f.printer.base_url());

    // It returns although the printer keeps the read waiting.
    f.printer.stall(HAPPY_HARE);
    REQUIRE(f.agent->fetch_filament_info("printer", FilamentSyncMode::subscription));
    REQUIRE(f.printer.wait_for_stalled_request());
    f.printer.release();
    REQUIRE(f.agent->wait_for_filament_read());
    CHECK(f.inbox.empty());
    CHECK(boxes_of(*f.device).empty());

    f.queue.run_pending();
    REQUIRE_FALSE(f.inbox.empty());
    const nlohmann::json report = nlohmann::json::parse(f.inbox.back().second);
    REQUIRE(is_status(report));
    CHECK(report.at("/print/ams/ams/0/tray/0/tray_type"_json_pointer) == "PLA");
    f.read_inbox();
    CHECK(boxes_of(*f.device) == nlohmann::json{{"CFS", {0}, {"PLA"}}});
}

TEST_CASE("An older report in the queue does not win over a pull", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<> f;
    f.agent->set_printer(f.printer.base_url());
    f.agent->dispatch_status("printer");
    f.queue.run_pending();
    REQUIRE(f.inbox.size() == 2); // Delivered, and the app has yet to apply them

    answer_lanes(f.printer);
    REQUIRE(f.pull());
    REQUIRE(boxes_of(*f.device) == LANE_BOX);
    f.read_inbox();
    f.queue.run_pending();
    f.read_inbox();
    CHECK(boxes_of(*f.device) == LANE_BOX);
}

TEST_CASE("A pull during which the app turns to another printer sends nothing of that one as its own", "[MoonrakerPrinterAgent][Pull]")
{
    FakePrinter next(Behavior::AnswersPings); // Outlives the agent, which is connected to it at the end
    DeviceFixture<> f;
    const ScopeGuard release_next([&next] { next.release(); });
    MachineObject* next_device = f.add_device("next");
    describe_printer(next, 1);
    next.set_server_model("Model of the next");
    f.agent->set_printer(f.printer.base_url());

    // As a dialog does that the app opens in the middle of the pull.
    bool switched            = false;
    const auto switch_printer = [&](const std::string& dev_id) {
        if (dev_id != "printer" || std::exchange(switched, true))
            return;
        f.connect_to(next, "next");
        f.agent->fetch_filament_info("next", FilamentSyncMode::pull);
    };
    // Before the messages are built, and while the device reads the manifest.
    const bool at_look_up = GENERATE(true, false);
    CAPTURE(at_look_up);
    if (at_look_up)
        f.agent->devices = [&, find = f.agent->devices](const std::string& dev_id) {
            switch_printer(dev_id);
            return find(dev_id);
        };
    else
        f.agent->on_feature_asked = switch_printer;

    f.pull();
    REQUIRE(switched);
    f.queue.run_pending();
    REQUIRE_FALSE(f.inbox.empty());
    for (const auto& [dev_id, payload] : f.inbox) {
        CAPTURE(payload);
        CHECK(dev_id == "next");
    }
    CHECK(f.device->reported_printer_model.empty());
    CHECK(next_device->reported_printer_model == "Model of the next");
}

TEST_CASE("A box that is gone disappears", "[MoonrakerPrinterAgent][Pull]")
{
    DeviceFixture<> f;
    describe_two_tools(f.printer);
    answer_lanes(f.printer);
    f.connect_to(f.printer);
    REQUIRE(f.pull());
    REQUIRE(boxes_of(*f.device) == LANE_BOX);

    f.printer.answer(LANE_DATA, 404, nlohmann::json::object());
    CHECK_FALSE(f.pull());
    CHECK(boxes_of(*f.device).empty());
    CHECK(f.device->vt_slot.size() == 2);
    f.queue.run_pending();
    f.read_inbox();
    CHECK(boxes_of(*f.device).empty());
    CHECK(f.device->vt_slot.size() == 2);
}

TEST_CASE("Nothing of the previous printer reaches the next", "[MoonrakerPrinterAgent][Pull]")
{
    FakePrinter next(Behavior::AnswersPings); // Outlives the agent, which is connected to it at the end
    DeviceFixture<SubscribedAgent> f;
    const ScopeGuard release_next([&next] { next.release(); });
    // Its own filament never arrives, or it would cover up what the first one left.
    next.stall(LANE_DATA);
    MachineObject* next_device = f.add_device("next");
    describe_printer(f.printer, 1);
    describe_printer(next, 1);
    f.printer.set_server_model("Model of the first");
    next.set_server_model("");
    answer_lanes(f.printer);

    bool connected = false;
    const auto connect = [&f, &connected](const FakePrinter& to, const std::string& dev_id) {
        connected                      = false;
        PrinterConnectionParams params = connection_to(to);
        params.dev_id                  = dev_id;
        f.agent->connect_printer(params);
    };
    f.agent->set_on_local_connect_fn([&connected](int, std::string dev_id, std::string) { connected = connected || dev_id == "next"; });

    SECTION("what it had queued")
    {
        connect(f.printer, "printer");
        REQUIRE(f.printer.wait_for_requests(LANE_DATA, 1));
        REQUIRE(f.agent->wait_for_filament_read());
        connect(next, "next");
    }
    SECTION("what was still being read")
    {
        f.printer.stall(CFS_BOX);
        f.printer.answer(LANE_DATA, 404, nlohmann::json::object());
        f.printer.answer(TOOL_SPOOLS, 200, objects_answer({{"print_task_config", {{"filament_exist", {true}}, {"filament_type", {"PLA"}}}}}));
        connect(f.printer, "printer");
        REQUIRE(f.printer.wait_for_stalled_request());
        connect(next, "next");
        f.printer.release();
    }

    REQUIRE(f.queue.run_until([&connected] { return connected; }));
    // One read runs at a time, so once the next printer is asked, the first one's has ended.
    const auto first_read_ended = [&] { return !f.agent->reads_filament() || count_of(next.requests(), LANE_DATA) != 0; };
    const auto give_up          = std::chrono::steady_clock::now() + 10s;
    while (!first_read_ended() && std::chrono::steady_clock::now() < give_up)
        std::this_thread::sleep_for(1ms);
    REQUIRE(first_read_ended());
    f.agent->dispatch_status("next"); // After all that the first one's read has queued
    f.queue.run_pending();
    REQUIRE_FALSE(f.inbox.empty());
    REQUIRE(is_status(nlohmann::json::parse(f.inbox.back().second)));
    for (const auto& [dev_id, payload] : f.inbox) {
        CAPTURE(payload);
        CHECK(dev_id == "next");
        const nlohmann::json message = nlohmann::json::parse(payload);
        if (!is_status(message))
            continue;
        CHECK(message.at("/print/ams/ams"_json_pointer).empty());
        CHECK(message.at("/print/vir_slot"_json_pointer) ==
              nlohmann::json::parse(R"([{"id": "255"}])"));
    }
    f.read_inbox();
    CHECK(boxes_of(*next_device).empty());
    CHECK(holders_of(*next_device) == std::vector<std::string>{""});
    CHECK(next_device->reported_printer_model.empty());
    CHECK(boxes_of(*f.device).empty());
    CHECK(f.device->reported_printer_model.empty());
}

TEST_CASE("The model is in place before the connected callback", "[MoonrakerPrinterAgent][Connect]")
{
    using Models = std::vector<DevPrinterConfigUtil::PrinterModelIdentity>;
    DevPrinterConfigUtil::set_installed_printer_models(Models{{"Installed model", {"Reported model"}, "Vendor"}});
    const ScopeGuard forget_models([] { DevPrinterConfigUtil::set_installed_printer_models(Models{}); });

    DeviceFixture<> f;
    MachineObject*  other              = f.add_device("other");
    f.device->printer_type             = "Model of the preset";
    f.device->printer_model_advertised = true;
    f.device->reported_printer_model   = "Model before";
    other->printer_type                = "Model of the preset";
    CHECK_FALSE(f.agent->supports_feature("printer", "printer_identity"));

    const bool reports_model = GENERATE(true, false);
    CAPTURE(reports_model);
    f.printer.set_server_model(reports_model ? "Reported model" : "");

    struct Model
    {
        std::string type, reported;
        bool        advertised;
    };
    std::optional<Model> at_connect;
    f.agent->set_on_local_connect_fn([&](int, std::string, std::string) {
        at_connect = Model{f.device->printer_type, f.device->reported_printer_model, f.device->printer_model_advertised};
    });
    f.agent->connect_printer(connection_to(f.printer));
    REQUIRE(f.queue.run_until([&at_connect] { return at_connect.has_value(); }));
    CHECK(at_connect->type == (reports_model ? "Installed model" : ""));
    CHECK(at_connect->reported == (reports_model ? "Reported model" : ""));
    CHECK(at_connect->advertised == reports_model);

    CHECK(f.agent->supports_feature("printer", "printer_identity"));
    CHECK_FALSE(f.agent->supports_feature("other", "printer_identity"));
    CHECK_FALSE(f.agent->supports_feature("printer", "another feature"));
    CHECK(other->printer_type == "Model of the preset");
    f.agent->set_on_local_connect_fn(nullptr);
    f.printer.release();
    f.agent->disconnect_printer();
    CHECK_FALSE(f.agent->supports_feature("printer", "printer_identity"));
}

namespace {

const char* const PAUSE_PRINT    = "/printer/print/pause";
const char* const CANCEL_PRINT   = "/printer/print/cancel";
const char* const EMERGENCY_STOP = "/printer/emergency_stop";

const nlohmann::json SET_FAN  = {{"command", "set_fan"}, {"fan_index", 1}, {"speed", 50}};
const nlohmann::json SET_CTT  = {{"command", "set_ctt"}, {"ctt_val", 45}};
const nlohmann::json EXTRUDE  = {{"command", "set_extrusion_length"}, {"extruder_index", 0}, {"length", 10}};
const nlohmann::json LIGHT_ON = {{"command", "ledctrl"}, {"led_node", "chamber_light"}, {"led_mode", "on"}};

const std::set<std::string> COMMANDED_OBJECTS = {"print_stats", "toolhead", "webhooks", "extruder", "fan", "heater_generic chamber",
                                                 "output_pin caselight"};

nlohmann::json commanded_settings()
{
    nlohmann::json settings            = tool_settings(1);
    settings["heater_generic chamber"] = {{"max_temp", 60}};
    return settings;
}

// An idle printer with a part fan, a chamber heater and a light, which is off.
void describe_commanded_printer(FakePrinter& printer)
{
    describe_printer(printer, 1);
    answer_objects(printer, COMMANDED_OBJECTS);
    answer_config(printer, commanded_settings());
}

nlohmann::json klipper_error(int code, const char* message) { return {{"error", {{"code", code}, {"message", message}}}}; }

nlohmann::json failed_job(const char* message) { return update({{"print_stats", {{"state", "error"}, {"message", message}}}}); }

// The app sending commands to such a printer once the agent has reported it.
struct CommandFixture : DeviceFixture<>
{
    CommandFixture()
    {
        describe_commanded_printer(printer);
        agent->ws_timings.heartbeat = 1min; // So that a report is sent only for a reason
        connect_to(printer);
        wait_for(status_with("/lights_report/0/mode", "off"));
    }

    // Returns what the agent does. The request has the next sequence_id.
    int send(const char* category, nlohmann::json body, const std::string& dev_id = "printer")
    {
        body["sequence_id"] = std::to_string(++sequence_id);
        return agent->send_message_to_printer(dev_id, nlohmann::json{{category, body}}.dump(), 0, 0);
    }

    // What answered the request with this sequence_id, so far.
    std::vector<nlohmann::json> replies(int to) const
    {
        std::vector<nlohmann::json> found;
        for (const auto& [dev_id, payload] : inbox) {
            const nlohmann::json message = nlohmann::json::parse(payload);
            if (std::any_of(message.begin(), message.end(), [to](const nlohmann::json& body) {
                    return body.is_object() && body.value("sequence_id", "") == std::to_string(to);
                }))
                found.push_back(message);
        }
        return found;
    }

    nlohmann::json wait_for_reply(int to)
    {
        // The stream may keep the main thread busy without end
        const auto give_up = std::chrono::steady_clock::now() + 10s;
        queue.run_until([&] { return !replies(to).empty() || std::chrono::steady_clock::now() >= give_up; });
        const std::vector<nlohmann::json> found = replies(to);
        REQUIRE_FALSE(found.empty());
        return found.front();
    }

    // Sends a request that the agent takes, and returns the reply.
    nlohmann::json ask(const char* category, nlohmann::json body)
    {
        REQUIRE(send(category, std::move(body)) == BAMBU_NETWORK_SUCCESS);
        return wait_for_reply(sequence_id);
    }

    // Runs the main thread until the app has such a message beyond the first `after`, and returns the messages up to it.
    std::size_t wait_for(const std::function<bool(const nlohmann::json&)>& matches, std::size_t after = 0)
    {
        const auto find = [&] {
            for (std::size_t i = after; i < inbox.size(); ++i)
                if (matches(nlohmann::json::parse(inbox[i].second)))
                    return i + 1;
            return std::size_t(0);
        };
        REQUIRE(queue.run_until([&find] { return find() != 0; }));
        return find();
    }

    int sequence_id = 0; // Of the request sent last
};

nlohmann::json reply_to(int sequence_id, const char* category, const char* command, int result)
{
    return {{category, {{"command", command}, {"sequence_id", std::to_string(sequence_id)}, {"result", result}}}};
}

nlohmann::json refusal_of(int sequence_id, const char* category, const char* command, int result, const char* reason)
{
    nlohmann::json reply         = reply_to(sequence_id, category, command, result);
    reply.at(category)["reason"] = reason;
    return reply;
}

} // namespace

TEST_CASE("A command is answered once, with its sequence_id", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    CHECK(f.ask("print", SET_FAN) == reply_to(1, "print", "set_fan", 0));
    CHECK(f.printer.scripts() == std::vector<std::string>{"M106 S128"});

    f.printer.answer(RUN_SCRIPT, 400, klipper_error(400, "Must home axis first"));
    CHECK(f.ask("print", SET_FAN) == refusal_of(2, "print", "set_fan", -4, "Must home axis first"));
    CHECK(f.ask("print", SET_CTT) == refusal_of(3, "print", "set_ctt", -1, "Must home axis first"));
    f.printer.answer(PAUSE_PRINT, 400, klipper_error(400, "Not printing"));
    CHECK(f.ask("print", {{"command", "pause"}}) == refusal_of(4, "print", "pause", -4, "Not printing"));

    f.agent->set_printer(closed_address());
    CHECK(f.ask("print", SET_FAN).at("print").at("result") == -1);
    CHECK(f.ask("print", SET_CTT).at("print").at("result") == -1);
    CHECK(f.ask("print", {{"command", "pause"}}).at("print").at("result") == -1);
    CHECK(f.ask("system", LIGHT_ON).at("system").at("result") == -1);
    CHECK(f.ask("print", {{"command", "emergency_stop"}}).at("print").at("result") == -6020);

    f.queue.run_pending();
    for (int request = 1; request <= f.sequence_id; ++request) {
        CAPTURE(request);
        CHECK(f.replies(request).size() == 1);
    }
}

TEST_CASE("A command that Moonraker cannot pass on did not reach the printer", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    f.printer.answer(RUN_SCRIPT, 503, klipper_error(503, "Klippy Host not connected"));
    f.printer.answer(EMERGENCY_STOP, 503, klipper_error(503, "Klippy Host not connected"));
    CHECK(f.ask("print", SET_FAN) == refusal_of(1, "print", "set_fan", -1, "Klippy Host not connected"));
    CHECK(f.ask("print", {{"command", "emergency_stop"}}) ==
          refusal_of(2, "print", "emergency_stop", -6020, "Klippy Host not connected"));

    // Klipper took this one, and is restarting.
    f.printer.answer(RUN_SCRIPT, 503, klipper_error(503, "Klippy Disconnected"));
    CHECK(f.ask("print", {{"command", "gcode_line"}, {"param", "FIRMWARE_RESTART"}}) == reply_to(3, "print", "gcode_line", 0));

    // No Moonraker, but a web server in front of it
    f.printer.answer(RUN_SCRIPT, 502, "Bad gateway");
    CHECK(f.ask("print", SET_FAN) == refusal_of(4, "print", "set_fan", -4, "HTTP 502"));
}

TEST_CASE("A script that is still running is no refusal", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    f.agent->command_timings = {1s, 1s};
    f.printer.stall(RUN_SCRIPT);
    f.printer.stall(PAUSE_PRINT);
    REQUIRE(f.send("print", SET_FAN) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(f.send("print", {{"command", "pause"}}) == BAMBU_NETWORK_SUCCESS);
    CHECK(f.wait_for_reply(1) == reply_to(1, "print", "set_fan", 0));
    CHECK(f.wait_for_reply(2) == reply_to(2, "print", "pause", 0));
}

// Klipper runs it, and a second try would move or extrude twice.
TEST_CASE("A command the printer has read counts as taken when the connection breaks", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    const bool reset = GENERATE(false, true);
    CAPTURE(reset);
    for (const char* target : {RUN_SCRIPT, PAUSE_PRINT, EMERGENCY_STOP})
        f.printer.hang_up_on(target, reset);
    CHECK(f.ask("print", EXTRUDE) == reply_to(1, "print", "set_extrusion_length", 0));
    CHECK(f.ask("print", {{"command", "pause"}}) == reply_to(2, "print", "pause", 0));
    CHECK(f.ask("print", {{"command", "emergency_stop"}}) == reply_to(3, "print", "emergency_stop", 0));
    CHECK(f.printer.scripts().size() == 1);
}

TEST_CASE("A command that was not sent as a whole did not reach the printer", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    // The fake printer reads no body over 1 MiB: it hangs up once it has seen the size. This one does not fit into the fake printer's receive buffer.
    const nlohmann::json reply = f.ask("print", {{"command", "gcode_line"}, {"param", std::string(std::size_t(16) << 20, ' ')}});
    CHECK(reply == refusal_of(1, "print", "gcode_line", -1, "cannot reach the printer"));
    CHECK(f.printer.scripts().empty());
}

TEST_CASE("A queued print action outlives the connection it was accepted on", "[MoonrakerPrinterAgent][Command]")
{
    FakePrinter next(Behavior::AnswersPings); // Outlives the agent, which may be connected to it at the end
    CommandFixture f;
    const ScopeGuard release_next([&next] { next.release(); });
    f.add_device("next");
    describe_commanded_printer(next);
    f.printer.answer_on_release(PAUSE_PRINT, 200, {{"result", "ok"}});
    f.printer.answer(CANCEL_PRINT, 200, {{"result", "ok"}});

    REQUIRE(f.send("print", {{"command", "pause"}}) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(f.printer.wait_for_stalled_request());
    std::atomic<bool> other_work_ran{false};
    f.agent->enqueue_command([&other_work_ran] { other_work_ran = true; });
    REQUIRE(f.send("print", {{"command", "stop"}}) == BAMBU_NETWORK_SUCCESS);

    // As the app does when the user picks a printer, be it the same one.
    const bool same_printer = GENERATE(true, false);
    CAPTURE(same_printer);
    f.agent->disconnect_printer();
    f.connect_to(same_printer ? f.printer : next, same_printer ? "printer" : "next");
    const std::size_t connected = f.inbox.size();
    f.printer.release();
    CHECK(f.wait_for_reply(2) == reply_to(2, "print", "stop", 0));

    CHECK(f.replies(1) == std::vector<nlohmann::json>{reply_to(1, "print", "pause", 0)});
    CHECK(f.replies(2).size() == 1);
    CHECK(count_of(f.printer.requests(), PAUSE_PRINT) == 1);
    CHECK(count_of(f.printer.requests(), CANCEL_PRINT) == 1);
    CHECK(count_of(next.requests(), CANCEL_PRINT) == 0);
    CHECK_FALSE(other_work_ran); // It would have run before the stop
    for (std::size_t i = connected; i < f.inbox.size(); ++i) {
        CAPTURE(f.inbox[i].second);
        const bool replies = f.inbox[i].first == "printer" && !is_status(nlohmann::json::parse(f.inbox[i].second));
        CHECK((same_printer || f.inbox[i].first == "next" || replies));
    }
}

TEST_CASE("A refusal is a reply, an unknown command a return code", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    f.printer.notify(job("printing"));
    f.wait_for(status_with("/gcode_state", "RUNNING"));
    CHECK(f.ask("print", EXTRUDE) == refusal_of(1, "print", "set_extrusion_length", -19, "cannot extrude while printing"));

    CHECK(f.send("print", {{"command", "ams_change_filament"}}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(f.send("print", {{"command", "set_fan"}, {"fan_index", 1}}) == BAMBU_NETWORK_ERR_INVALID_RESULT); // No speed
    CHECK(f.agent->supports_command("printer", "print.set_fan"));
    CHECK_FALSE(f.agent->supports_command("printer", "print.ams_change_filament"));

    // Whatever the others sent or answered would be there by now.
    CHECK(f.ask("print", SET_FAN) == reply_to(4, "print", "set_fan", 0));
    CHECK(f.printer.scripts() == std::vector<std::string>{"M106 S128"});
    CHECK(f.replies(1).size() == 1);
    CHECK(f.replies(2).empty());
    CHECK(f.replies(3).empty());
}

TEST_CASE("Emergency stop overtakes queued commands", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    f.printer.stall(PAUSE_PRINT);
    REQUIRE(f.send("print", {{"command", "pause"}}) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(f.printer.wait_for_stalled_request());

    CHECK(f.ask("print", {{"command", "emergency_stop"}}) == reply_to(2, "print", "emergency_stop", 0));
    CHECK(count_of(f.printer.requests(), EMERGENCY_STOP) == 1);
    CHECK(f.replies(1).empty()); // The pause is still under way
}

TEST_CASE("A dismissed error does not come back", "[MoonrakerPrinterAgent][Command]")
{
    constexpr int job_failed   = 0x03004802;
    constexpr int klipper_down = 0x03004803;

    CommandFixture f;
    f.printer.notify(failed_job("Extruder not heating"));
    std::size_t seen = f.wait_for(status_with("/print_error", job_failed));

    const bool by_dialog = GENERATE(false, true);
    CAPTURE(by_dialog);
    const char* const command  = by_dialog ? "uiop" : "clean_print_error";
    const char* const category = by_dialog ? "system" : "print";
    CHECK(f.ask(category, {{"command", command}, {"name", "print_error"}, {"action", "close"}}) == reply_to(1, category, command, 0));
    seen = f.wait_for(status_with("/print_error", 0), seen);
    // Nor with a later report of the same failure.
    REQUIRE(f.send("pushing", {{"command", "pushall"}}) == BAMBU_NETWORK_SUCCESS);
    seen = f.wait_for(is_status, seen);
    CHECK(status_with("/print_error", 0)(nlohmann::json::parse(f.inbox[seen - 1].second)));
    CHECK(status_with("/gcode_state", "FAILED")(nlohmann::json::parse(f.inbox[seen - 1].second)));

    if (GENERATE(false, true)) { // It fails for another reason
        f.printer.notify(update({{"webhooks", {{"state", "shutdown"}, {"state_message", "MCU 'mcu' shutdown"}}}}));
        f.wait_for(status_with("/print_error", klipper_down), seen);
    } else { // The next job fails for the same one
        f.printer.notify(job("printing"));
        seen = f.wait_for(status_with("/gcode_state", "RUNNING"), seen);
        f.printer.notify(failed_job("Extruder not heating"));
        f.wait_for(status_with("/print_error", job_failed), seen);
    }
}

TEST_CASE("Pushall, version and capabilities are answered", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    const std::size_t before = f.inbox.size();

    // A stream that reports by itself, and the manifest had not changed.
    REQUIRE(f.send("pushing", {{"command", "pushall"}}) == BAMBU_NETWORK_SUCCESS);
    const std::size_t manifest = f.wait_for(is_manifest, before);
    const std::size_t status   = f.wait_for(is_status, manifest);
    CHECK(manifest_with_tools({"T0"})(nlohmann::json::parse(f.inbox[manifest - 1].second)));
    CHECK(status_with("/nozzle_temper", 25.0)(nlohmann::json::parse(f.inbox[status - 1].second)));

    const nlohmann::json version = f.ask("info", {{"command", "get_version"}}).at("info");
    CHECK(version.at("command") == "get_version");
    CHECK(version.at("result") == 0);
    CHECK(version.at("module").at(0).at("name") == "ota");
    CHECK(version.at("module").at(0).at("sw_ver") == "v0.9.0");

    const nlohmann::json capabilities = f.ask("info", {{"command", "get_capabilities"}});
    CHECK(manifest_with_tools({"T0"})(capabilities));
    CHECK(capabilities.at("info").at("result") == 0);

    const auto unasked = std::count_if(f.inbox.begin() + static_cast<std::ptrdiff_t>(before), f.inbox.end(), [](const auto& message) {
        const nlohmann::json parsed = nlohmann::json::parse(message.second);
        return is_manifest(parsed) && !parsed.at("info").contains("sequence_id");
    });
    CHECK(unasked == 1);
}

TEST_CASE("The printer's version is known as soon as it is connected", "[MoonrakerPrinterAgent][Command]")
{
    DeviceFixture<> f;
    const auto version = [&f] {
        f.inbox.clear();
        f.agent->send_message_to_printer("printer", R"({"info": {"command": "get_version", "sequence_id": "1"}})", 0, 0);
        const auto answered = [&f] {
            return !f.inbox.empty() && nlohmann::json::parse(f.inbox.back().second).contains("/info/module"_json_pointer);
        };
        REQUIRE(f.queue.run_until(answered));
        return nlohmann::json::parse(f.inbox.back().second).at("/info/module/0/sw_ver"_json_pointer);
    };
    CHECK(version() == "1.0.0"); // Never empty, or the app would keep asking

    std::optional<nlohmann::json> at_connect;
    f.agent->set_on_local_connect_fn([&](int, std::string, std::string) { at_connect = version(); });
    f.agent->connect_printer(connection_to(f.printer));
    REQUIRE(f.queue.run_until([&at_connect] { return at_connect.has_value(); }));
    CHECK(*at_connect == "v0.9.0");
    f.agent->set_on_local_connect_fn(nullptr);
}

// The app keeps asking, and a report would show the printer as connected.
TEST_CASE("Pushall gets no report of a printer that is not there", "[MoonrakerPrinterAgent][Command]")
{
    std::optional<FakePrinter> gone; // Outlives the agent, which is connected to it
    DeviceFixture<> f;
    const auto is_reported = [&f] {
        f.queue.run_pending();
        f.inbox.clear();
        CHECK(f.agent->send_message_to_printer("printer", R"({"pushing": {"command": "pushall", "sequence_id": "1"}})", 0, 0) ==
              BAMBU_NETWORK_SUCCESS);
        f.queue.run_pending();
        return !f.inbox.empty();
    };

    f.agent->set_printer(closed_address());
    CHECK_FALSE(is_reported()); // It has not answered yet

    gone.emplace(Behavior::AnswersPings);
    f.connect_to(*gone);
    CHECK(is_reported());
    if (GENERATE(false, true)) {
        gone->release();
        f.agent->disconnect_printer();
    } else {
        gone.reset(); // It is switched off, which the stream notices
        const auto give_up = std::chrono::steady_clock::now() + 10s;
        while (is_reported() && std::chrono::steady_clock::now() < give_up)
            std::this_thread::sleep_for(10ms);
    }
    CHECK_FALSE(is_reported());
}

TEST_CASE("The light is on once the printer took it", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    f.printer.answer_next(RUN_SCRIPT, 400, klipper_error(400, "Unknown pin"));
    CHECK(f.ask("system", LIGHT_ON) == refusal_of(1, "system", "ledctrl", -4, "Unknown pin"));
    std::size_t seen = f.inbox.size();
    REQUIRE(f.send("pushing", {{"command", "pushall"}}) == BAMBU_NETWORK_SUCCESS);
    seen = f.wait_for(is_status, seen);
    CHECK(status_with("/lights_report/0/mode", "off")(nlohmann::json::parse(f.inbox[seen - 1].second)));

    CHECK(f.ask("system", LIGHT_ON) == reply_to(3, "system", "ledctrl", 0));
    f.wait_for(status_with("/lights_report/0/mode", "on"), seen);
    CHECK(f.printer.scripts() == std::vector<std::string>(2, "SET_PIN PIN=caselight VALUE=1"));
}

TEST_CASE("A refused extrusion restores the G-code state", "[MoonrakerPrinterAgent][Command]")
{
    CommandFixture f;
    REQUIRE(f.ask("print", EXTRUDE) == reply_to(1, "print", "set_extrusion_length", 0));
    REQUIRE(f.printer.scripts().size() == 1);

    f.printer.answer_next(RUN_SCRIPT, 400, klipper_error(400, "Extrude below minimum temp"));
    CHECK(f.ask("print", EXTRUDE) == refusal_of(2, "print", "set_extrusion_length", -4, "Extrude below minimum temp"));
    REQUIRE(f.printer.wait_for_requests(RUN_SCRIPT, 3));
    const std::vector<std::string> scripts = f.printer.scripts();
    CHECK(scripts[1] == scripts[0]);
    CHECK(scripts[2] == "RESTORE_GCODE_STATE NAME=orca_extrude");
}

TEST_CASE("A command for the printer before changes nothing of the next", "[MoonrakerPrinterAgent][Command]")
{
    FakePrinter next(Behavior::AnswersPings); // Outlives the agent, which is connected to it at the end
    CommandFixture f;
    const ScopeGuard release_next([&next] { next.release(); });
    f.add_device("next");
    describe_commanded_printer(next);
    f.printer.answer_on_release(RUN_SCRIPT, 200, {{"result", "ok"}});
    REQUIRE(f.send("system", LIGHT_ON) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(f.printer.wait_for_stalled_request());

    f.connect_to(next, "next");
    const std::size_t connected = f.wait_for(status_with("/lights_report/0/mode", "off"), f.inbox.size());
    f.printer.release();
    CHECK(f.wait_for_reply(1) == reply_to(1, "system", "ledctrl", 0));

    // The next printer's light is still off, so it is switched on there.
    REQUIRE(f.send("system", LIGHT_ON, "next") == BAMBU_NETWORK_SUCCESS);
    CHECK(f.wait_for_reply(2) == reply_to(2, "system", "ledctrl", 0));
    CHECK(next.scripts() == std::vector<std::string>{"SET_PIN PIN=caselight VALUE=1"});
    for (std::size_t i = connected; i < f.inbox.size(); ++i) {
        CAPTURE(f.inbox[i].second);
        CHECK((f.inbox[i].first == "next" || !is_status(nlohmann::json::parse(f.inbox[i].second))));
    }
}

TEST_CASE("A command is answered although its agent is gone", "[MoonrakerPrinterAgent][Command]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue queue;
    std::vector<nlohmann::json> delivered;
    auto agent = std::make_unique<DeviceAgent<MoonrakerPrinterAgent>>();
    queue.attach(*agent);
    agent->set_on_local_message_fn([&delivered](std::string, std::string payload) { delivered.push_back(nlohmann::json::parse(payload)); });
    agent->set_printer(printer.base_url());
    MoonrakerPrinterAgentTestAccess::describe(*agent, COMMANDED_OBJECTS, commanded_settings());

    printer.answer_on_release(RUN_SCRIPT, 200, {{"result", "ok"}});
    nlohmann::json request       = LIGHT_ON;
    request["sequence_id"]       = "1";
    const nlohmann::json message = {{"system", request}};
    REQUIRE(agent->send_message_to_printer("printer", message.dump(), 0, 0) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(printer.wait_for_stalled_request());
    agent.reset();
    printer.release();
    REQUIRE(queue.run_until([&delivered] { return !delivered.empty(); }));
    CHECK(delivered == std::vector<nlohmann::json>{reply_to(1, "system", "ledctrl", 0)});
}

TEST_CASE("A print action the agent has no time left for is answered as not sent", "[MoonrakerPrinterAgent][Command]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue queue;
    std::vector<nlohmann::json> delivered;
    auto agent             = std::make_unique<DeviceAgent<MoonrakerPrinterAgent>>();
    agent->command_timings = {1s, 1s};
    queue.attach(*agent);
    agent->set_on_local_message_fn([&delivered](std::string, std::string payload) { delivered.push_back(nlohmann::json::parse(payload)); });
    agent->set_printer(printer.base_url());
    const auto send = [&agent](int sequence_id, const char* command) {
        const nlohmann::json request = {{"print", {{"command", command}, {"sequence_id", std::to_string(sequence_id)}}}};
        return agent->send_message_to_printer("printer", request.dump(), 0, 0);
    };

    printer.stall(PAUSE_PRINT);
    REQUIRE(send(1, "pause") == BAMBU_NETWORK_SUCCESS);
    REQUIRE(printer.wait_for_stalled_request());
    REQUIRE(send(2, "stop") == BAMBU_NETWORK_SUCCESS);
    std::atomic<bool> other_work_ran{false};
    agent->enqueue_command([&other_work_ran] { other_work_ran = true; });
    agent.reset();

    queue.run_pending();
    CHECK(delivered == std::vector<nlohmann::json>{reply_to(1, "print", "pause", 0),
                                                   refusal_of(2, "print", "stop", -1, "cannot reach the printer")});
    CHECK(count_of(printer.requests(), CANCEL_PRINT) == 0);
    CHECK_FALSE(other_work_ran);
    printer.release();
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
    CommandFixture f;
    CHECK(f.ask("print", {{"command", "print_speed"}, {"param", "3"}})
          == reply_to(1, "print", "print_speed", 0));

    for (const char* invalid : {"0", "5", "-1", "", "abc", "2x", " 2"}) {
        CAPTURE(invalid);
        const auto reply = f.ask("print", {
            {"command", "print_speed"}, {"param", invalid}
        });
        CHECK(reply == refusal_of(f.sequence_id, "print", "print_speed",
                                  -19, "unknown speed level"));
        CHECK(f.replies(f.sequence_id).size() == 1);
    }
    CHECK(f.printer.scripts() == std::vector<std::string>{"M220 S124"});
    // Missing or wrongly typed fields are invalid requests, refused by return code without a reply.
    CHECK(f.send("print", {{"command", "print_speed"}})
          == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(f.replies(f.sequence_id).empty());
    CHECK(f.send("print", {{"command", "print_speed"}, {"param", 3}})
          == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(f.replies(f.sequence_id).empty());
    CHECK(f.send("print", {{"command", "print_speed"}, {"param", nullptr}})
          == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(f.replies(f.sequence_id).empty());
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
    agent.start_stream(printer.base_url());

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
    explicit FilamentAgent(const FakePrinter& printer) : StreamAgent("")
    {
        device_info.dev_id   = "printer";
        device_info.base_url = printer.base_url();
    }
    using MoonrakerPrinterAgent::cached_objects;
    std::atomic<int> connections{0};

    FilamentSyncMode get_filament_sync_mode() const override { return FilamentSyncMode::subscription; }
    std::set<std::string> filament_objects() const override { return {"print_task_config", "filament_detect"}; }

protected:
    void on_status_stream_connected() override { ++connections; }
};

TEST_CASE("The status stream reads lane_data before the UI thread re-reads the trays", "[MoonrakerPrinterAgent][StatusStream]")
{
    // The fake printer lists no objects, so the stream subscribes to its fallback objects
    FakePrinter          printer(Behavior::AnswersPings);
    const nlohmann::json ptc = {{"filament_exist", {true}}, {"filament_type", {"PLA"}}};
    printer.answer(OBJECT_LIST, 404, nlohmann::json::object());
    printer.set_stream_status({{"print_stats", {{"state", "standby"}}}, {"print_task_config", ptc}});
    printer.set_lane_data({{"lane1", afc_lane("0", 0)}});

    FilamentAgent agent(printer);
    // What the printer had been asked when the UI task was queued, and from which thread
    std::promise<std::pair<int, std::thread::id>> queued;
    std::atomic<bool>                             first{true};
    agent.set_queue_on_main_fn([&](std::function<void()>) {
        if (first.exchange(false))
            queued.set_value({printer.lane_requests(), std::this_thread::get_id()});
    });
    agent.start_stream(printer.base_url());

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

    FilamentAgent agent(printer);
    agent.set_queue_on_main_fn([](std::function<void()>) {});
    agent.start_stream(printer.base_url());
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

    FilamentAgent agent(printer);
    agent.ws_timings.filament_retry = 50ms;
    std::promise<void> queued;
    std::atomic<int>   tasks{0};
    agent.set_queue_on_main_fn([&](std::function<void()>) {
        if (tasks++ == 0)
            queued.set_value();
    });
    agent.start_stream(printer.base_url());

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
    FilamentAgent agent(printer);
    agent.ws_timings.reconnect_delay = 50ms;
    agent.start_stream(printer.base_url());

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
class QidiHeaterAgent : public StreamAgent
{
public:
    explicit QidiHeaterAgent(const FakePrinter& printer) : StreamAgent("")
    {
        device_info.dev_id   = "printer";
        device_info.base_url = printer.base_url();
    }
    ~QidiHeaterAgent() override { shutdown(); }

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
    CommandAgent      no_heater(printer, "");
    std::optional<nlohmann::json> no_heater_reply;
    no_heater.set_on_local_message_fn([&](std::string, std::string payload) { no_heater_reply = nlohmann::json::parse(payload); });
    if (heater.command == "set_ctt") {
        // The generic chamber command still handles it, and refuses there being no heater
        CHECK(set(no_heater, 50) == BAMBU_NETWORK_SUCCESS);
        REQUIRE(no_heater_reply.has_value());
        CHECK(no_heater_reply->at("print").at("result") == BAMBU_NETWORK_ERR_INVALID_RESULT);
    } else {
        CHECK(set(no_heater, 50) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
        CHECK_FALSE(no_heater_reply.has_value());
    }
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
    answer_objects(printer, {chamber});
    nlohmann::json settings = tool_settings(1);
    settings[chamber]       = {{"min_temp", -100.0}, {"target_min_temp", 45.0}, {"max_temp", 65}};
    answer_config(printer, settings);
    QidiHeaterAgent agent(printer);
    agent.start_stream(printer.base_url());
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

TEST_CASE("A Qidi printer reports its chamber range and Box heater only while it has them", "[QidiPrinterAgent][Report]")
{
    const std::string chamber = "heater_generic chamber";
    const std::string box     = "heater_generic heater_box1";
    FakePrinter       printer(Behavior::AnswersPings);
    answer_objects(printer, {chamber, box, "print_stats", "toolhead", "webhooks", "extruder"});
    nlohmann::json settings  = tool_settings(1);
    settings[chamber]        = {{"min_temp", -100.0}, {"target_min_temp", 45.0}, {"max_temp", 65}};
    settings[box]            = {{"max_temp", 65}};
    answer_config(printer, settings);
    printer.set_stream_status({{"print_stats", {{"state", "standby"}}},
                               {chamber, {{"temperature", 31.2}, {"target", 55.0}}},
                               {box, {{"temperature", 27.6}, {"target", 50.0}, {"power", 0.4}}}});

    Messages messages;
    QidiHeaterAgent agent(printer);
    agent.ws_timings.reconnect_delay = 20ms;
    messages.attach(agent);
    agent.start_stream(printer.base_url());

    REQUIRE(messages.wait_for(is_manifest) == 0);
    CHECK(messages.all()[0].at("info").at("capabilities").at("flags").at("support_chamber_temp_edit") ==
          nlohmann::json{{"min", 45}, {"max", 65}});
    const int status = messages.wait_for(is_status);
    REQUIRE(status > 0);
    const nlohmann::json print = messages.all()[status].at("print");
    CHECK(print.at("ctt") == 55);
    CHECK(print.at("support_chamber_temp_edit") == true);
    CHECK(print.at("support_chamber_temp_edit_range") == nlohmann::json({45, 65}));
    CHECK(print.at("filament_box_heaters") ==
          nlohmann::json::array({{{"id", 0}, {"temp", 28}, {"target", 50}, {"max", 65}}}));

    // Klipper restarts without the heaters, which the next connection finds gone
    answer_objects(printer, {"print_stats", "toolhead", "webhooks", "extruder"});
    answer_config(printer, tool_settings(1));
    printer.notify(notice("notify_klippy_disconnected"));
    const int gone = messages.wait_for([](const nlohmann::json& message) {
        return is_status(message) && message.at("print").value("support_chamber_temp_edit", true) == false;
    }, status);
    REQUIRE(gone > status);
    const nlohmann::json gone_print = messages.all()[gone].at("print");
    CHECK_FALSE(gone_print.contains("ctt"));
    CHECK_FALSE(gone_print.contains("filament_box_heaters"));
    int changed_manifest = -1;
    const std::vector<nlohmann::json> all = messages.all();
    for (int i = gone - 1; i >= 0; --i)
        if (is_manifest(all[static_cast<std::size_t>(i)])) {
            changed_manifest = i;
            break;
        }
    REQUIRE(changed_manifest > 0);
    CHECK(all[static_cast<std::size_t>(changed_manifest)].at("info").at("capabilities").at("flags").at("support_chamber_temp_edit") ==
          false);
    agent.stop_stream();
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
    CHECK(agent.device_info.model_id == (saved_identity ? saved_model.model_id : edited_model.model_id));
    // Discovery makes no model claim (see "Printer model identity" in docs/HLSD/printer-agent.md),
    // so the model the agent holds shows only in the announced name.
    CHECK(announcement.at("dev_type") == "");
    CHECK(announcement.at("dev_name") == (saved_identity ? saved_model.name : edited_model.name));
    CHECK(agent.fetch_count == 0);
}

TEST_CASE("The status objects follow what the printer lists", "[MoonrakerPrinterAgent][StatusStream]")
{
    struct Agent : MoonrakerPrinterAgent
    {
        using MoonrakerPrinterAgent::status_objects;
    };

    const auto picked = [](const std::set<std::string>& available, const nlohmann::json& settings) {
        return Agent::status_objects(available, MoonrakerOpcp::read_config(settings, available));
    };

    CHECK(picked({"extruder", "extruder1", "extruder_stepper x", "fan", "toolhead", "heater_bed", "display_status", "gcode_move",
                  "configfile", "output_pin x"},
                 nullptr) == std::set<std::string>{"print_stats", "virtual_sdcard", "webhooks", "extruder", "extruder1", "fan", "toolhead",
                                                   "heater_bed", "display_status", "gcode_move"});
    // The fans, the chamber heater and the sensor its config gives a part to play
    CHECK(picked({"extruder", "fan_generic aux_fan", "fan_generic chamber_fan", "fan_generic x", "heater_generic chamber_heater",
                  "temperature_sensor chamber", "temperature_sensor x"},
                 {{"extruder", {{"nozzle_diameter", 0.4}}}, {"heater_generic chamber_heater", {{"max_temp", 60}}}}) ==
          std::set<std::string>{"print_stats", "virtual_sdcard", "webhooks", "extruder", "fan_generic aux_fan", "fan_generic chamber_fan",
                                "heater_generic chamber_heater", "temperature_sensor chamber"});
    // Klipper does not have what it does not list
    CHECK(picked({"extruder"}, nullptr) == std::set<std::string>{"print_stats", "virtual_sdcard", "webhooks", "extruder"});
    // No list to go by, so the objects most printers have
    CHECK(picked({}, nullptr) == std::set<std::string>{"print_stats", "virtual_sdcard", "webhooks", "extruder", "heater_bed", "toolhead",
                                                       "fan", "gcode_move"});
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
    nlohmann::json reported_status() const { return MoonrakerPrinterAgentTestAccess::opcp_status(*this); }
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
    CHECK(agent.reported_status()["thumbnail_url"] == first);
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
    const std::string expected = printer.base_url() + "/server/files/gcodes/.thumbs/part.png?t=1700000001.25";
    CHECK(agent.thumbnail(printer, 1) == expected);
    CHECK(agent.follow_until([&] { return agent.reported_remaining() == 30; }));
    CHECK(agent.reported_status()["thumbnail_url"] == expected);
    CHECK(agent.reported_status()["print_remain_time"] == 30);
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
    CHECK(agent.reported_status()["print_remain_time"] == 30);
    CHECK(agent.reported_status()["thumbnail_url"].get<std::string>().empty());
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

    // No file printed, no estimate. The new metadata is held back until the immediate invalidation is checked.
    printer.answer_on_release("/server/files/metadata?filename=other.gcode", 200,
                              {{"result",
                                {{"modified", 1700000003.25},
                                 {"thumbnails", {{{"width", 300}, {"height", 300}, {"relative_path", ".thumbs/part.png"}}}},
                                 {"estimated_time", 1871.0}}}});
    agent.report("other.gcode", "printing");
    REQUIRE(printer.wait_for_stalled_request());
    // The report loses the previous job's estimate and thumbnail immediately, before the new metadata arrives.
    // Below 2 % file progress no fallback time is shown until the metadata gives the estimate.
    CHECK(agent.reported_status()["print_remain_time"] == 0);
    CHECK(agent.reported_status()["thumbnail_url"].get<std::string>().empty());
    printer.release();
    REQUIRE(agent.follow_until([&] { return agent.reported_remaining() == 30; }));
    agent.report("", "standby");
    CHECK(agent.follow_until([&] { return agent.reported_remaining() == 398 && agent.reported_thumbnail().empty(); }));
    CHECK(agent.reported_status()["thumbnail_url"].get<std::string>().empty());
}

namespace {
struct QueuedListResult
{
    int             sent   = -1;
    int             result = -1;
    bool            called = false;
    std::thread::id thread;
};

bool list_queued(MoonrakerPrinterAgent& agent, HeldQueue& queue, PrinterFileRoot root, const std::string& path,
                 QueuedListResult& out)
{
    out.sent = agent.list_printer_files("printer", root, path, 0, [&out](int result, std::vector<PrinterFileEntry>, bool) {
        out.result = result;
        out.called = true;
        out.thread = std::this_thread::get_id();
    });
    return out.sent == BAMBU_NETWORK_SUCCESS && queue.run_until([&out] { return out.called; });
}

struct ReadResult
{
    std::mutex              mutex;
    std::condition_variable changed;
    bool                    done   = false;
    int                     result = -1;
    std::string             bytes;
    std::size_t             chunks = 0;

    bool add(std::uint64_t /*offset*/, std::string chunk)
    {
        std::lock_guard<std::mutex> lock(mutex);
        bytes += chunk;
        ++chunks;
        return true;
    }

    void finish(int result_code)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            result = result_code;
            done   = true;
        }
        changed.notify_all();
    }

    bool wait(std::chrono::milliseconds timeout = 10s)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, timeout, [&] { return done; });
    }
};
} // namespace

TEST_CASE("Moonraker file listings report a missing timelapse root", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue queue;
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    queue.attach(agent);

    QueuedListResult listed;
    REQUIRE(list_queued(agent, queue, PrinterFileRoot::Timelapse, "", listed));
    CHECK(listed.result == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK(listed.thread == std::this_thread::get_id());
}

TEST_CASE("Moonraker file listings separate malformed replies and refusals from a missing connection", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue queue;
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    queue.attach(agent);
    const std::string target = "/server/files/directory?path=gcodes";
    QueuedListResult listed;

    SECTION("A malformed reply is an invalid result, not a connection failure")
    {
        printer.answer(target, 200, nlohmann::json("not a directory"));
        REQUIRE(list_queued(agent, queue, PrinterFileRoot::GCodes, "", listed));
        CHECK(listed.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    }
    SECTION("An authentication refusal is a refusal, not a disconnect")
    {
        printer.answer(target, 401, nlohmann::json{{"error", {{"message", "Unauthorized"}}}});
        REQUIRE(list_queued(agent, queue, PrinterFileRoot::GCodes, "", listed));
        CHECK(listed.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
    }
    SECTION("A server error is a refusal, not a disconnect")
    {
        printer.answer(target, 503, nlohmann::json{{"error", {{"message", "Unavailable"}}}});
        REQUIRE(list_queued(agent, queue, PrinterFileRoot::GCodes, "", listed));
        CHECK(listed.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
    }
    SECTION("A redirect is a refusal, not a disconnect")
    {
        printer.answer_raw(target, 302, "moved");
        REQUIRE(list_queued(agent, queue, PrinterFileRoot::GCodes, "", listed));
        CHECK(listed.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
    }
    SECTION("A 304 for a listing is not a successful listing")
    {
        printer.answer_raw(target, 304, "");
        REQUIRE(list_queued(agent, queue, PrinterFileRoot::GCodes, "", listed));
        CHECK(listed.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
    }
    SECTION("A dropped transfer is a connection failure")
    {
        printer.hang_up_on(target, false);
        REQUIRE(list_queued(agent, queue, PrinterFileRoot::GCodes, "", listed));
        CHECK(listed.result == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
    }
    SECTION("A reset transfer is a connection failure")
    {
        printer.hang_up_on(target, true);
        REQUIRE(list_queued(agent, queue, PrinterFileRoot::GCodes, "", listed));
        CHECK(listed.result == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
    }
}

TEST_CASE("Moonraker reads a large file in one streamed request even if it changes between would-be ranges", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());

    const std::string target = "/server/files/gcodes/movie.gcode";
    const std::string first(3 * 1024 * 1024, 'A');
    printer.set_file(target, first);
    printer.replace_file_after_request(target, std::string(first.size(), 'B'));

    ReadResult read;
    const int sent = agent.read_printer_file("printer", PrinterFileRoot::GCodes, "movie.gcode", first.size(),
        [&read](std::uint64_t offset, std::string chunk) { return read.add(offset, std::move(chunk)); },
        [&read](int result) { read.finish(result); });
    CHECK(sent == BAMBU_NETWORK_SUCCESS);
    REQUIRE(read.wait());
    CHECK(read.result == BAMBU_NETWORK_SUCCESS);
    CHECK(read.bytes == first);

    const std::vector<std::string> requests = printer.requests();
    CHECK(std::count(requests.begin(), requests.end(), target) == 1);
}

TEST_CASE("Moonraker reads an empty file", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    printer.set_file("/server/files/gcodes/empty.gcode", "");

    ReadResult read;
    const int sent = agent.read_printer_file("printer", PrinterFileRoot::GCodes, "empty.gcode", 0,
        [&read](std::uint64_t offset, std::string chunk) { return read.add(offset, std::move(chunk)); },
        [&read](int result) { read.finish(result); });
    CHECK(sent == BAMBU_NETWORK_SUCCESS);
    REQUIRE(read.wait());
    CHECK(read.result == BAMBU_NETWORK_SUCCESS);
    CHECK(read.bytes.empty());
    CHECK(read.chunks == 1);
}

TEST_CASE("Moonraker reads only a 2xx response as file content", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());

    SECTION("An empty 304 is not a successful download")
    {
        printer.answer_raw("/server/files/gcodes/unchanged.gcode", 304, "");
        ReadResult read;
        CHECK(agent.read_printer_file("printer", PrinterFileRoot::GCodes, "unchanged.gcode", 0,
                  [&read](std::uint64_t offset, std::string chunk) { return read.add(offset, std::move(chunk)); },
                  [&read](int result) { read.finish(result); }) == BAMBU_NETWORK_SUCCESS);
        REQUIRE(read.wait());
        CHECK(read.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
        CHECK(read.bytes.empty());
    }
    SECTION("A redirect is a refusal, not a connection failure")
    {
        printer.answer_raw("/server/files/gcodes/moved.gcode", 302, "moved");
        ReadResult read;
        CHECK(agent.read_printer_file("printer", PrinterFileRoot::GCodes, "moved.gcode", 5,
                  [&read](std::uint64_t offset, std::string chunk) { return read.add(offset, std::move(chunk)); },
                  [&read](int result) { read.finish(result); }) == BAMBU_NETWORK_SUCCESS);
        REQUIRE(read.wait());
        CHECK(read.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
        CHECK(read.bytes.empty());
    }
}

TEST_CASE("Moonraker rejects a file body that does not match its listed size", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());

    SECTION("A short body fails")
    {
        printer.set_file("/server/files/gcodes/short.gcode", "abc");
        ReadResult read;
        CHECK(agent.read_printer_file("printer", PrinterFileRoot::GCodes, "short.gcode", 5,
                  [&read](std::uint64_t offset, std::string chunk) { return read.add(offset, std::move(chunk)); },
                  [&read](int result) { read.finish(result); }) == BAMBU_NETWORK_SUCCESS);
        REQUIRE(read.wait());
        CHECK(read.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(read.bytes == "abc");
    }
    SECTION("An oversized body fails without passing bytes beyond the listed size")
    {
        printer.set_file("/server/files/gcodes/long.gcode", "abcdef");
        ReadResult read;
        CHECK(agent.read_printer_file("printer", PrinterFileRoot::GCodes, "long.gcode", 4,
                  [&read](std::uint64_t offset, std::string chunk) { return read.add(offset, std::move(chunk)); },
                  [&read](int result) { read.finish(result); }) == BAMBU_NETWORK_SUCCESS);
        REQUIRE(read.wait());
        CHECK(read.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(read.bytes.size() <= 4);
    }
}

TEST_CASE("Moonraker stops a file read when its chunk consumer cancels", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    printer.set_file("/server/files/gcodes/large.gcode", std::string(4 * 1024 * 1024, 'C'));

    ReadResult read;
    std::atomic<int> chunks{0};
    CHECK(agent.read_printer_file("printer", PrinterFileRoot::GCodes, "large.gcode", 4 * 1024 * 1024,
              [&](std::uint64_t, std::string) {
                  ++chunks;
                  return false;
              },
              [&read](int result) { read.finish(result); }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(read.wait());
    CHECK(read.result == BAMBU_NETWORK_ERR_CANCELED);
    CHECK(chunks.load() == 1);
}

TEST_CASE("Moonraker cancels a blocked file operation when the connection is replaced", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue queue;
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    queue.attach(agent);
    const std::string target = "/server/files/directory?path=gcodes";
    printer.stall(target);

    QueuedListResult listed;
    CHECK(agent.list_printer_files("printer", PrinterFileRoot::GCodes, "", 0,
              [&listed](int result, std::vector<PrinterFileEntry>, bool) {
                  listed.result = result;
                  listed.called = true;
              }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(printer.wait_for_stalled_request());

    MoonrakerPrinterAgentTestAccess::invalidate_file_connection(agent);
    printer.release();
    CHECK(MoonrakerPrinterAgentTestAccess::wait_for_file_operations(agent, 5s));
    queue.run_pending();
    CHECK_FALSE(listed.called);
}

TEST_CASE("Moonraker revokes file callbacks when the main dispatcher is cleared while HTTP is blocked", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue queue;
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    queue.attach(agent);
    const std::string target = "/server/files/directory?path=gcodes";
    printer.stall(target);

    bool called = false;
    CHECK(agent.list_printer_files("printer", PrinterFileRoot::GCodes, "", 0,
              [&called](int, std::vector<PrinterFileEntry>, bool) { called = true; }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(printer.wait_for_stalled_request());

    agent.set_queue_on_main_fn(nullptr);
    printer.release();
    CHECK(MoonrakerPrinterAgentTestAccess::wait_for_file_operations(agent, 5s));
    queue.run_pending();
    CHECK_FALSE(called);
}

TEST_CASE("Moonraker shutdown drains a file worker blocked in HTTP without running its callback", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue   queue;
    auto        agent = std::make_unique<MoonrakerPrinterAgent>("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(*agent, printer.base_url());
    queue.attach(*agent);
    const std::string target = "/server/files/directory?path=gcodes";
    printer.stall(target);

    std::atomic<int> calls{0};
    CHECK(agent->list_printer_files("printer", PrinterFileRoot::GCodes, "", 0,
              [&](int, std::vector<PrinterFileEntry>, bool) { ++calls; }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(printer.wait_for_stalled_request());

    CHECK(destroys_within(agent, 5s));
    printer.release();
    queue.run_pending();
    CHECK(calls.load() == 0);
}

TEST_CASE("Moonraker revokes file callbacks already queued for the main thread", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue   queue;
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    queue.attach(agent);

    bool called = false;
    CHECK(agent.list_printer_files("printer", PrinterFileRoot::GCodes, "", 0,
              [&called](int, std::vector<PrinterFileEntry>, bool) { called = true; }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(queue.wait_for_pending(1));
    CHECK(MoonrakerPrinterAgentTestAccess::wait_for_file_operations(agent, 5s));

    agent.set_queue_on_main_fn(nullptr);
    queue.run_pending();
    CHECK_FALSE(called);
}

TEST_CASE("Moonraker drops a queued file callback after a same-device reconnect", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    HeldQueue   queue;
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    queue.attach(agent);

    bool called = false;
    CHECK(agent.list_printer_files("printer", PrinterFileRoot::GCodes, "", 0,
              [&called](int, std::vector<PrinterFileEntry>, bool) { called = true; }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(queue.wait_for_pending(1));
    CHECK(MoonrakerPrinterAgentTestAccess::wait_for_file_operations(agent, 5s));

    MoonrakerPrinterAgentTestAccess::invalidate_file_connection(agent);
    queue.run_pending();
    CHECK_FALSE(called);
}

TEST_CASE("Moonraker recovers an interrupted download after a same-device reconnect", "[MoonrakerPrinterAgent][Files]")
{
    FakePrinter printer(Behavior::AnswersPings);
    MoonrakerPrinterAgent agent("");
    MoonrakerPrinterAgentTestAccess::set_file_connection(agent, printer.base_url());
    const std::string old_body = "old file contents";
    printer.answer_on_release_raw("/server/files/gcodes/old.gcode", 200, old_body);

    ReadResult read;
    CHECK(agent.read_printer_file("printer", PrinterFileRoot::GCodes, "old.gcode", old_body.size(),
              [&read](std::uint64_t offset, std::string chunk) { return read.add(offset, std::move(chunk)); },
              [&read](int result) { read.finish(result); }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(printer.wait_for_stalled_request());

    // The same device reconnects while its download is waiting for the body.
    MoonrakerPrinterAgentTestAccess::invalidate_file_connection(agent);
    printer.release();
    REQUIRE(read.wait());
    CHECK(read.result == BAMBU_NETWORK_ERR_CANCELED);
    CHECK(read.bytes.empty());

    // The reconnected device can be read again.
    printer.set_file("/server/files/gcodes/new.gcode", "new file");
    ReadResult next;
    CHECK(agent.read_printer_file("printer", PrinterFileRoot::GCodes, "new.gcode", 8,
              [&next](std::uint64_t offset, std::string chunk) { return next.add(offset, std::move(chunk)); },
              [&next](int result) { next.finish(result); }) == BAMBU_NETWORK_SUCCESS);
    REQUIRE(next.wait());
    CHECK(next.result == BAMBU_NETWORK_SUCCESS);
    CHECK(next.bytes == "new file");
}
