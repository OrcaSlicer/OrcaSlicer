#include "OrcaPrinterAgent.hpp"

#include "IPrinterAgent.hpp"
#include "Http.hpp"
#include "NetworkAgentFactory.hpp"
#include "OrcaCloudPrintError.hpp"
#include "OrcaCloudServiceAgent.hpp"
#include "OrcaMqttConnection.hpp"
#include "PrinterCommLogger.hpp"
#include "PrinterSequenceIds.hpp"
#include "bambu_networking.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/multicast.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <boost/system/error_code.hpp>
#include <boost/beast/core/detail/base64.hpp>

#include <exception>
#include <functional>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <memory>
#include <vector>

namespace Slic3r { class ICloudServiceAgent; }

namespace Slic3r {

const std::string OrcaPrinterAgent_VERSION = "0.0.1";

namespace {

namespace fs = boost::filesystem;

struct OrcaDeviceCapabilities
{
    bool fms = false;
    bool filament_slots = false;
    bool filament_mapping = false;
    // Cloud print jobs carry the per-print map on print.project_file. A connector
    // advertises that separately from the LAN print.gcode_file key.
    bool project_file_mapping = false;
    // Whether a get_capabilities reply was received. An empty supported_commands from a
    // printer that did answer means "advertises nothing", which is not the same as "we
    // have not asked yet", and the two take different fallbacks.
    bool manifest_seen = false;
    std::set<std::string> supported_commands;
};

std::mutex g_capabilities_mutex;
std::unordered_map<std::string, OrcaDeviceCapabilities> g_capabilities;

// Per-device TLS hint: discovery rewrites a typed https:// address to a bare host:port, so
// the address alone no longer says which scheme the printer was reached with.
std::mutex g_use_ssl_hint_mutex;
std::map<std::string, bool> g_use_ssl_hint;

bool use_ssl_hint_for(const std::string& dev_id)
{
    if (dev_id.empty())
        return false;
    std::lock_guard<std::mutex> lock(g_use_ssl_hint_mutex);
    const auto it = g_use_ssl_hint.find(dev_id);
    return it != g_use_ssl_hint.end() && it->second;
}

void set_use_ssl_hint(const std::string& dev_id, bool use_ssl)
{
    if (dev_id.empty())
        return;
    std::lock_guard<std::mutex> lock(g_use_ssl_hint_mutex);
    g_use_ssl_hint[dev_id] = use_ssl;
}

void forget_use_ssl_hint(const std::string& dev_id)
{
    if (dev_id.empty())
        return;
    std::lock_guard<std::mutex> lock(g_use_ssl_hint_mutex);
    g_use_ssl_hint.erase(dev_id);
}

OrcaDeviceCapabilities capabilities_for(const std::string& dev_id)
{
    std::lock_guard<std::mutex> lock(g_capabilities_mutex);
    const auto it = g_capabilities.find(dev_id);
    return it == g_capabilities.end() ? OrcaDeviceCapabilities{} : it->second;
}

bool command_supported(const OrcaDeviceCapabilities& capabilities, const std::string& command)
{
    if (command == "print.ams_filament_setting")
        return capabilities.filament_slots;

    static const std::set<std::string> macro_backed_commands = {
        "print.ams_change_filament",
        "print.ams_control",
        "print.ams_user_setting",
        "print.ams_get_rfid",
        "print.auto_stop_ams_dry",
    };
    if (macro_backed_commands.count(command) != 0)
        return capabilities.fms && capabilities.supported_commands.count(command) != 0;

    if (command.rfind("print.ams_", 0) == 0)
        return capabilities.supported_commands.count(command) != 0;

    return true;
}

// params.filename is normally the exported .3mf archive; the sliced G-code sits
// beside it with the same stem (".12345.0.3mf" -> ".12345.0.gcode"). params.dst_file,
// when set, already points straight at a file (the "print a file already on the
// card" flow), so it wins.
std::string resolve_local_gcode_path(const PrintParams& params)
{
    if (!params.dst_file.empty())
        return params.dst_file;

    std::string path = params.filename;
    if (boost::iends_with(path, ".3mf"))
        path.replace(path.size() - 4, 4, ".gcode");
    return path;
}

// The name the file is stored as under the printer's `gcodes` root, and the value
// passed to OrcaSonar's print.gcode_file `param`. Must be a pure function of params
// so start_local_print's upload and start_sdcard_print's start agree on it.
// OrcaSonar rejects newlines, ';', '#', '*' and NUL in the path, and Klipper's
// SDCARD_PRINT_FILE splits its argument on whitespace, so collapse anything unsafe.
std::string remote_gcode_name(const PrintParams& params)
{
    std::string name = params.project_name.empty() ? fs::path(resolve_local_gcode_path(params)).filename().string() :
                                                     fs::path(params.project_name).filename().string();

    if (boost::iends_with(name, ".3mf")) // "model.gcode.3mf" -> "model.gcode"
        name.erase(name.size() - 4);

    std::replace_if(
        name.begin(), name.end(),
        [](unsigned char c) { return std::isspace(c) != 0 || c == ';' || c == '#' || c == '*' || c == '/' || c == '\\'; }, '_');

    if (name.empty())
        name = "orca_print";
    if (!boost::iends_with(name, ".gcode"))
        name += ".gcode";
    return name;
}

// http(s) origin of OrcaSonar's native file API, derived from the live LAN MQTT
// session URL ("ws://host:port/mqtt" -> "http://host:port"). Used only when the
// upload job has no dev_ip of its own and the session is the requested printer.
std::string http_origin_from_lan_ws(const std::string& ws_url)
{
    if (ws_url.empty())
        return {};
    std::string s = ws_url;
    if (boost::istarts_with(s, "wss://"))
        s = "https://" + s.substr(6);
    else if (boost::istarts_with(s, "ws://"))
        s = "http://" + s.substr(5);
    const auto scheme = s.find("://");
    if (scheme != std::string::npos) {
        if (const auto slash = s.find('/', scheme + 3); slash != std::string::npos)
            s.erase(slash);
    }
    return s;
}

// Number for one print.gcode_file or files.* request. These draw from the same
// process-wide counter as every other command, so the number stays in the
// 20000-29999 band the protocol reserves for this app. A counter seeded from the
// clock produced 19-digit ids, and the Cloud relay drops a sequence_id that is
// not 1-16 digits, which lost the request without an error.
std::string next_command_sequence_id()
{
    return std::to_string(PrinterSequenceIds::shared().next());
}

static constexpr const char* ORCASONAR_FALLBACK = "orcasonar";

bool fetch_orcasonar_body(const std::string& url, std::string& body)
{
    bool ok = false;
    Http::get(url)
        .timeout_connect(4)
        .timeout_max(6)
        .on_complete([&](std::string b, unsigned status) {
            if (status == 200) {
                body = std::move(b);
                ok   = true;
            }
        })
        .on_error([&](std::string, std::string err, unsigned status) {
            BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: identity probe " << url << " failed status=" << status << " err=" << err;
        })
        .perform_sync();
    return ok;
}

std::string extract_line_value(const std::string& body, const std::string& key)
{
    const auto pos = body.find(key);
    if (pos == std::string::npos)
        return {};
    const auto value_start = pos + key.size();
    const auto value_end   = body.find('\n', value_start);
    std::string value      = body.substr(value_start, value_end == std::string::npos ? std::string::npos : value_end - value_start);
    boost::trim(value);
    return value;
}

// Manual binding uses the OrcaSonar landing page as its sole identity source.
// The page returns device_id and may return device_name/model_id.
bool probe_orcasonar_landing_page(
    const std::string& host, const std::string& port, std::string& device_id, std::string& device_name, std::string& model_id)
{
    device_name = ORCASONAR_FALLBACK;
    model_id    = ORCASONAR_FALLBACK;

    std::string body;
    if (fetch_orcasonar_body("http://" + host + ":" + port + "/", body)) {
        device_id               = extract_line_value(body, "device_id=");
        const std::string name  = extract_line_value(body, "device_name=");
        const std::string model = extract_line_value(body, "model_id=");
        if (!name.empty())
            device_name = name;
        if (!model.empty())
            model_id = model;
        if (!device_id.empty())
            return true;
    }

    return false;
}

// SSDP discovery uses the LOCATION URL's UPnP device description as its sole
// identity source. OrcaSonar maps device_id/device_name/model_id to UDN,
// friendlyName, and modelNumber respectively.
bool parse_orcasonar_device_xml(const std::string& body, std::string& device_id, std::string& device_name, std::string& model_id)
{
    device_name = ORCASONAR_FALLBACK;
    model_id    = ORCASONAR_FALLBACK;

    try {
        boost::property_tree::ptree tree;
        std::istringstream stream(body);
        boost::property_tree::read_xml(stream, tree, boost::property_tree::xml_parser::trim_whitespace);
        const auto device = tree.get_child_optional("root.device");
        if (!device)
            return false;

        std::string udn = device->get<std::string>("UDN", "");
        boost::trim(udn);
        if (boost::istarts_with(udn, "uuid:"))
            device_id = udn.substr(5);
        else
            device_id = device->get<std::string>("device_id", "");
        boost::trim(device_id);
        if (device_id.empty())
            return false;

        device_name = device->get<std::string>("friendlyName", "");
        if (device_name.empty())
            device_name = device->get<std::string>("device_name", ORCASONAR_FALLBACK);
        model_id = device->get<std::string>("modelNumber", "");
        if (model_id.empty())
            model_id = device->get<std::string>("model_id", ORCASONAR_FALLBACK);
        boost::trim(device_name);
        boost::trim(model_id);
        if (device_name.empty())
            device_name = ORCASONAR_FALLBACK;
        if (model_id.empty())
            model_id = ORCASONAR_FALLBACK;
        return true;
    } catch (const std::exception& error) {
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: failed to parse OrcaSonar device.xml: " << error.what();
        return false;
    }
}

bool probe_orcasonar_device_xml(const std::string& location, std::string& device_id, std::string& device_name, std::string& model_id)
{
    std::string body;
    return fetch_orcasonar_body(location, body) && parse_orcasonar_device_xml(body, device_id, device_name, model_id);
}
} // namespace

class OrcaPrinterAgent::OrcaSonarDiscovery
{
public:
    using EmitFn = std::function<void(const std::string&)>;

    explicit OrcaSonarDiscovery(EmitFn emit) : m_emit(std::move(emit)) {}
    ~OrcaSonarDiscovery() { stop(); }

    OrcaSonarDiscovery(const OrcaSonarDiscovery&)            = delete;
    OrcaSonarDiscovery& operator=(const OrcaSonarDiscovery&) = delete;

    void start()
    {
        std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
        if (m_running.exchange(true))
            return;
        m_thread = std::thread(&OrcaSonarDiscovery::browse_loop, this);
    }

    void stop()
    {
        std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
        if (!m_running.exchange(false))
            return;
        if (m_thread.joinable())
            m_thread.join();
    }

private:
    static std::string lower_ascii(std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    }

    static std::string trim_ascii(const std::string& value)
    {
        const auto first = value.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return {};
        const auto last = value.find_last_not_of(" \t\r\n");
        return value.substr(first, last - first + 1);
    }

    static bool get_header(const std::string& datagram, const std::string& header_name, std::string& value)
    {
        std::size_t line_start = 0;
        while (line_start < datagram.size()) {
            const std::size_t line_end = datagram.find('\n', line_start);
            const std::string line = datagram.substr(line_start, line_end == std::string::npos ? std::string::npos : line_end - line_start);
            line_start             = line_end == std::string::npos ? datagram.size() : line_end + 1;

            const std::size_t colon = line.find(':');
            if (colon == std::string::npos)
                continue;
            if (lower_ascii(trim_ascii(line.substr(0, colon))) != lower_ascii(header_name))
                continue;
            value = trim_ascii(line.substr(colon + 1));
            return !value.empty();
        }
        return false;
    }

    static bool make_machine_alive_json(const std::string& usn, const std::string& host, const std::string& location, std::string& json)
    {
        const std::string lower_usn          = lower_ascii(usn);
        static const std::string uuid_prefix = "uuid:";
        static const std::string device_type = "::urn:schemas-upnp-org:device:basic:1";
        if (lower_usn.rfind(uuid_prefix, 0) != 0)
            return false;

        const std::size_t type_start = lower_usn.find(device_type, uuid_prefix.size());
        if (type_start == std::string::npos)
            return false;
        if (host.empty())
            return false;

        const std::string lower_location = lower_ascii(location);
        const std::size_t scheme_end     = lower_location.find("://");
        if (scheme_end == std::string::npos)
            return false;
        const std::size_t authority_start = scheme_end + 3;
        const std::size_t authority_end   = location.find_first_of("/ ?#", authority_start);
        const std::string authority       = location.substr(authority_start, authority_end == std::string::npos ?
                                                                                 std::string::npos :
                                                                                 authority_end - authority_start);
        std::string port                  = "8280";
        if (!authority.empty()) {
            if (authority.front() == '[') {
                const std::size_t bracket = authority.find(']');
                if (bracket != std::string::npos && bracket + 1 < authority.size() && authority[bracket + 1] == ':')
                    port = authority.substr(bracket + 2);
            } else {
                const std::size_t colon = authority.rfind(':');
                if (colon != std::string::npos && colon + 1 < authority.size())
                    port = authority.substr(colon + 1);
            }
        }
        if (port.empty() || port.find_first_not_of("0123456789") != std::string::npos)
            return false;

        // SSDP LOCATION commonly advertises the device's mDNS name (for
        // example, http://orcasonar-123.local:8280/upnp/device.xml). The
        // discovery response already gives us the sender's reachable address,
        // so use that address for the HTTP probe instead of requiring the
        // platform HTTP client to resolve .local. Keep the advertised path so
        // this remains compatible with non-default device-description URLs.
        const std::string location_path = authority_end == std::string::npos ? "/" : location.substr(authority_end);
        const std::string probe_host    = host.find(':') == std::string::npos ? host : "[" + host + "]";
        const std::string probe_url     = location.substr(0, scheme_end + 3) + probe_host + ":" + port + location_path;

        std::string device_id;
        std::string device_name;
        std::string model_id;
        if (!probe_orcasonar_device_xml(probe_url, device_id, device_name, model_id))
            return false;

        nlohmann::json machine;
        machine["dev_name"]        = device_name;
        machine["dev_id"]          = device_id;
        machine["dev_type"]        = model_id;
        machine["connection_name"] = device_id;
        machine["dev_ip"]          = host + ":" + port;

        machine["dev_signal"]   = "0";
        machine["connect_type"] = "lan";
        machine["bind_state"]   = "free";
        machine["sec_link"]     = "secure";
        machine["ssdp_version"] = "v1";
        json                    = machine.dump();
        return true;
    }

    // One SSDP datagram (M-SEARCH reply or ssdp:alive NOTIFY): if it names
    // a verified OrcaSonar printer, emit its machine JSON once per seen_ids.
    // SERVER is not read: it is optional, and a printer's own product token says nothing
    // about whether it is an OrcaSonar.
    bool handle_datagram(const std::string& datagram, const std::string& sender_ip,
                         std::set<std::string>& seen_ids)
    {
        std::string usn;
        std::string location;
        if (!get_header(datagram, "USN", usn) || !get_header(datagram, "LOCATION", location))
            return false;
        std::string machine_alive;
        if (!make_machine_alive_json(usn, sender_ip, location, machine_alive))
            return false;
        const std::string device_id = nlohmann::json::parse(machine_alive)["dev_id"].get<std::string>();
        if (!seen_ids.insert(device_id).second || !m_emit)
            return false;
        m_emit(machine_alive);
        return true;
    }

    bool ssdp_round()
    {
        bool emitted = false;
        namespace asio = boost::asio;
        using asio::ip::udp;
        try {
            asio::io_context io_context;
            udp::socket socket(io_context);
            socket.open(udp::v4());
            socket.set_option(udp::socket::reuse_address(true));
            socket.bind(udp::endpoint(udp::v4(), 0));
            socket.non_blocking(true);

            static constexpr char search_request[] = "M-SEARCH * HTTP/1.1\r\n"
                                                     "HOST: 239.255.255.250:1900\r\n"
                                                     "MAN: \"ssdp:discover\"\r\n"
                                                     "MX: 2\r\n"
                                                     "ST: urn:schemas-upnp-org:device:Basic:1\r\n"
                                                     "\r\n";
            const auto multicast                   = asio::ip::make_address_v4("239.255.255.250");
            socket.send_to(asio::buffer(search_request, sizeof(search_request) - 1), udp::endpoint(multicast, 1900));

            std::array<char, 4096> buffer{};
            udp::endpoint sender;
            std::set<std::string> seen_ids;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (m_running.load() && std::chrono::steady_clock::now() < deadline) {
                boost::system::error_code error;
                const std::size_t received = socket.receive_from(asio::buffer(buffer), sender, 0, error);
                if (!error) {
                    const std::string datagram(buffer.data(), received);
                    emitted = handle_datagram(datagram, sender.address().to_string(), seen_ids) || emitted;
                } else if (error != asio::error::would_block && error != asio::error::try_again) {
                    BOOST_LOG_TRIVIAL(warning) << "OrcaSonarDiscovery: SSDP receive failed: " << error.message();
                    break;
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            }
        } catch (const std::exception& error) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaSonarDiscovery: SSDP round failed: " << error.what();
        }
        return emitted;
    }

    void browse_loop()
    {
        namespace asio = boost::asio;
        asio::io_context io_context;
        std::unique_ptr<asio::ip::udp::socket> passive;
        try {
            auto sock = std::make_unique<asio::ip::udp::socket>(io_context, asio::ip::udp::v4());
            sock->set_option(asio::ip::udp::socket::reuse_address(true));
            sock->bind(asio::ip::udp::endpoint(asio::ip::udp::v4(), 1900));
            sock->set_option(asio::ip::multicast::join_group(asio::ip::make_address_v4("239.255.255.250")));
            sock->non_blocking(true);
            passive = std::move(sock);
        } catch (const std::exception& error) {
            // Best-effort: another SSDP app may own port 1900. Active rounds continue.
            BOOST_LOG_TRIVIAL(warning) << "OrcaSonarDiscovery: passive listen unavailable: " << error.what();
        }

        // Announcements repeat; suppress re-probing the same printer for a minute.
        std::map<std::string, std::chrono::steady_clock::time_point> passive_seen;
        auto announce_wait = [&](std::chrono::seconds wait) {
            const auto deadline = std::chrono::steady_clock::now() + wait;
            std::array<char, 4096> buffer{};
            asio::ip::udp::endpoint sender;
            while (m_running.load() && std::chrono::steady_clock::now() < deadline) {
                if (passive) {
                    boost::system::error_code error;
                    const std::size_t received =
                        passive->receive_from(asio::buffer(buffer), sender, 0, error);
                    if (!error) {
                        const std::string datagram(buffer.data(), received);
                        std::string nts;
                        std::string location;
                        if (get_header(datagram, "NTS", nts) && lower_ascii(nts) == "ssdp:alive" &&
                            get_header(datagram, "LOCATION", location)) {
                            const std::string sender_ip = sender.address().to_string();
                            const std::string key       = sender_ip + "|" + location;
                            const auto now              = std::chrono::steady_clock::now();
                            for (auto it = passive_seen.begin(); it != passive_seen.end();) {
                                if (now - it->second >= std::chrono::seconds(60))
                                    it = passive_seen.erase(it);
                                else
                                    ++it;
                            }
                            auto it = passive_seen.find(key);
                            if (it == passive_seen.end()) {
                                passive_seen[key] = now;
                                std::set<std::string> seen_ids;
                                handle_datagram(datagram, sender_ip, seen_ids);
                            }
                        }
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        };

        // Idle rounds back off to avoid a permanent 8s M-SEARCH when no OrcaSonar is present.
        // The waits listen for ssdp:alive announcements, which still arrive on networks
        // that drop this station's outbound M-SEARCH.
        std::chrono::seconds interval(5);
        while (m_running.load()) {
            const bool found = ssdp_round();
            announce_wait(found ? std::chrono::seconds(5) : interval);
            interval = found ? std::chrono::seconds(5)
                             : std::chrono::seconds(std::min<long long>(interval.count() * 2, 60));
        }
    }

    EmitFn m_emit;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
    std::mutex m_lifecycle_mutex;
};

OrcaPrinterAgent::OrcaPrinterAgent(std::string log_dir) : log_dir(std::move(log_dir)) {}

const char* OrcaPrinterAgent::connection_type_name(CurrentConn connection)
{
    switch (connection) {
    case LAN: return "LAN";
    case CLOUD: return "cloud";
    case NONE: return "none";
    }
    return "unknown";
}

OrcaPrinterAgent::~OrcaPrinterAgent()
{
    start_discovery(false, false);
    ++m_lan_generation; // fence any late worker callback
    ++m_cloud_generation;

    std::string lan_dev_id;
    std::string cloud_dev_id;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        lan_dev_id = m_lan_dev_id;
        cloud_dev_id = selected_machine;
    }

    // Drop the cloud status callback before anything else: it holds `this`, and the
    // cloud agent outlives the printer agent (NetworkAgent::set_printer_agent swaps
    // the printer agent while m_cloud_agents persist).
    if (auto* cloud = get_orca_cloud_agent())
        cloud->set_printer_status_callback(nullptr);

    // Stop the LAN connection so the connect thread's start() returns, but keep the
    // object alive until that thread is joined (the thread holds a raw conn pointer).
    OrcaMqttConnection* live_lan = nullptr;
    {
        std::lock_guard<std::mutex> l(state_mutex);
        live_lan = lan_mqtt_connection.get();
    }
    if (live_lan)
        live_lan->stop();

    // Same for the cloud per-printer connection the cloud connect thread may hold.
    if (auto* cloud = get_orca_cloud_agent())
        cloud->teardown_selected_printer_mqtt();

    if (m_lan_connect_thread.joinable())
        m_lan_connect_thread.join();
    if (m_cloud_connect_thread.joinable())
        m_cloud_connect_thread.join();

    // stop() is not sticky: a connect thread that had not yet reached start() when the
    // teardown above ran could have raised a fresh socket in between. Tear down once
    // more now that both threads are joined, so no live socket survives *this.
    if (auto* cloud = get_orca_cloud_agent())
        cloud->teardown_selected_printer_mqtt();

    {
        std::lock_guard<std::mutex> l(state_mutex);
        lan_mqtt_connection.reset();
    }
    forget_device_capabilities(lan_dev_id);
    forget_device_capabilities(cloud_dev_id);
    forget_use_ssl_hint(lan_dev_id); // the LAN session is gone with this agent
}

OrcaCloudServiceAgent* OrcaPrinterAgent::get_orca_cloud_agent()
{
    if (!m_cloud_agent)
        return nullptr;

    return dynamic_cast<OrcaCloudServiceAgent*>(m_cloud_agent.get());
}

OrcaMqttConnection* OrcaPrinterAgent::get_appropriate_mqtt_connection(bool is_lan)
{
    if (is_lan) {
        std::lock_guard<std::mutex> l(state_mutex);
        return lan_mqtt_connection.get();
    }
    auto* cloud = get_orca_cloud_agent();
    return cloud ? cloud->get_mqtt_connection() : nullptr;
}

// ============================================================================
// Orca-dialect -> Bambu-dialect compatibility shim for inbound printer reports.
//
// OrcaSonar and the bridge adapter speak the "Orca Protocol" JSON dialect.
// MachineObject::parse_json (DeviceManager.cpp) only understands the Bambu
// dialect. Until the Orca Protocol is formally specified, this function is the
// ONE place where an inbound Orca-dialect report is rewritten into the Bambu
// shape parse_json already handles.
//
// Rules of this seam:
//   1. parse_json and the rest of DeviceManager are NOT modified to accommodate
//      the Orca dialect - every such accommodation is a rule inside this
//      function.
//   2. Each rule documents its Orca-dialect source, the Bambu-dialect target
//      parse_json expects, and the rewrite between them. Rules are independent
//      and can be removed one at a time as parse_json gains native support.
//   3. When parse_json reads the Orca dialect directly, this function and the
//      single call in deliver_to_sink can be deleted, state included. Nothing
//      else should need to change.
//
// It runs on every inbound report, so it stays cheap for payloads it does not
// touch (substring pre-check, no re-serialize unless something changed) and
// never throws (non-throwing parse, every field access guarded).
// ============================================================================
std::string OrcaPrinterAgent::merge_capabilities(const std::string& dev_id, const std::string& payload)
{
    if (payload.find("get_capabilities") == std::string::npos && payload.find("push_status") == std::string::npos)
        return payload;

    nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (!envelope.is_object())
        return payload;

    // Shim-local state, kept here (not on the class) so deleting this function
    // removes its storage too. Process-wide and keyed by the globally-unique
    // dev_id, with its own mutex; C++11 makes the one-time init thread-safe.
    static std::unordered_map<std::string, double> nozzle_diameter_cache;
    static std::mutex                              nozzle_diameter_cache_mutex;

    bool modified = false;

    // ---- Rule: nozzle geometry ---------------------------------------------
    // Orca dialect : info.capabilities.topology.tools[i].nozzle.diameter_mm,
    //                delivered once in the get_capabilities reply; push_status
    //                frames carry no nozzle geometry at all.
    // Bambu dialect: parse_json runs DevNozzleSystemParser::ParseV1_0 only for a
    //                push_status frame that holds BOTH print.nozzle_diameter and
    //                print.nozzle_type.
    // Rewrite      : cache the diameter from the capabilities reply per device,
    //                then stamp print.nozzle_diameter + a neutral print.nozzle_type
    //                ("N/A" -> NozzleType::ntUndefine, as MoonrakerPrinterAgent
    //                does; Klipper has no Bambu nozzle type) onto later push_status
    //                frames that carry no real nozzle data.
    const auto info_it = envelope.find("info");
    const bool is_capabilities_reply = info_it != envelope.end() && info_it->is_object() &&
                                       info_it->value("command", "") == "get_capabilities";

    if (is_capabilities_reply) {
        double nozzle_dia  = 0.0;
        const auto caps_it = info_it->find("capabilities");
        if (caps_it != info_it->end() && caps_it->is_object()) {
            const auto topology_it = caps_it->find("topology");
            if (topology_it != caps_it->end() && topology_it->is_object()) {
                const auto tools_it = topology_it->find("tools");
                if (tools_it != topology_it->end() && tools_it->is_array()) {
                    // First tool with a usable diameter wins: ParseV1_0 keeps a
                    // single nozzle (id 0).
                    for (const auto& tool : *tools_it) {
                        if (!tool.is_object())
                            continue;
                        const auto nozzle_it = tool.find("nozzle");
                        if (nozzle_it == tool.end() || !nozzle_it->is_object())
                            continue;
                        const auto dia_it = nozzle_it->find("diameter_mm");
                        if (dia_it != nozzle_it->end() && dia_it->is_number() && dia_it->get<double>() > 0.0) {
                            nozzle_dia = dia_it->get<double>();
                            break;
                        }
                    }
                }
            }
        }
        if (nozzle_dia > 0.0) {
            std::lock_guard<std::mutex> l(nozzle_diameter_cache_mutex);
            nozzle_diameter_cache[dev_id] = nozzle_dia;
        }

        // Connector capabilities are retained per device for command dispatch
        // and GUI capability queries. A fresh reply replaces stale support.
        OrcaDeviceCapabilities device_capabilities;
        device_capabilities.manifest_seen = true;
        auto parse_features = [&device_capabilities](const nlohmann::json& features) {
            if (!features.is_object())
                return;
            auto read_bool = [&features](const char* key, bool& output) {
                const auto it = features.find(key);
                if (it != features.end() && it->is_boolean())
                    output = it->get<bool>();
            };
            read_bool("fms", device_capabilities.fms);
            read_bool("filament_slots", device_capabilities.filament_slots);
            read_bool("filament_mapping", device_capabilities.filament_mapping);
            read_bool("project_file_mapping", device_capabilities.project_file_mapping);
        };
        auto parse_commands = [&device_capabilities](const nlohmann::json& commands) {
            if (!commands.is_array())
                return;
            for (const auto& item : commands) {
                if (item.is_string())
                    device_capabilities.supported_commands.insert(item.get<std::string>());
            }
        };

        const auto top_features = info_it->find("supported_features");
        if (top_features != info_it->end())
            parse_features(*top_features);
        const auto top_commands = info_it->find("supported_commands");
        if (top_commands != info_it->end())
            parse_commands(*top_commands);
        if (caps_it != info_it->end() && caps_it->is_object()) {
            const auto protocol_it = caps_it->find("protocol");
            if (protocol_it != caps_it->end() && protocol_it->is_object()) {
                const auto protocol_features = protocol_it->find("features");
                if (protocol_features != protocol_it->end())
                    parse_features(*protocol_features);
                const auto protocol_commands = protocol_it->find("supported_commands");
                if (protocol_commands != protocol_it->end())
                    parse_commands(*protocol_commands);
            }
        }
        {
            std::lock_guard<std::mutex> lock(g_capabilities_mutex);
            g_capabilities[dev_id] = std::move(device_capabilities);
        }
        // The capabilities reply itself is forwarded unchanged.
    }
    else {
        const auto print_it = envelope.find("print");
        if (print_it != envelope.end() && print_it->is_object() &&
            print_it->value("command", "") == "push_status" && !print_it->contains("nozzle_diameter")) {

            double nozzle_dia = 0.0;
            {
                std::lock_guard<std::mutex> l(nozzle_diameter_cache_mutex);
                const auto it = nozzle_diameter_cache.find(dev_id);
                if (it != nozzle_diameter_cache.end())
                    nozzle_dia = it->second;
            }
            if (nozzle_dia > 0.0) {
                (*print_it)["nozzle_diameter"] = nozzle_dia;
                (*print_it)["nozzle_type"]     = "N/A";
                modified = true;
            }
        }
    }
    // ----------------------------------------------------------------------

    return modified ? envelope.dump() : payload;
}

void OrcaPrinterAgent::forget_device_capabilities(const std::string& dev_id)
{
    if (dev_id.empty())
        return;
    std::lock_guard<std::mutex> lock(g_capabilities_mutex);
    g_capabilities.erase(dev_id);
}

namespace {

// The Cloud's own refusal of a command it did not pass to the printer, which it sends on
// the report topic when the session asked for relay replies. It echoes the command's
// namespace, command and sequence_id and adds relay_code; a printer's report never has it.
struct RelayErrorReply
{
    std::string relay_code;
    std::string command;     // "<namespace>.<command>", the form prepare_outgoing_request uses
    std::string sequence_id;
};

bool parse_relay_error_reply(const std::string& payload, RelayErrorReply& reply)
{
    // Runs on every inbound cloud report, so reject the common case before parsing.
    if (payload.find("relay_code") == std::string::npos)
        return false;

    const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return false;

    for (auto namespace_it = envelope.begin(); namespace_it != envelope.end(); ++namespace_it) {
        const nlohmann::json& namespace_body = namespace_it.value();
        if (!namespace_body.is_object())
            continue;
        const auto code_it = namespace_body.find("relay_code");
        if (code_it == namespace_body.end() || !code_it->is_string())
            continue;
        const std::string relay_code = code_it->get<std::string>();
        if (relay_code.empty())
            continue;

        reply.relay_code = relay_code;
        const auto command_it = namespace_body.find("command");
        reply.command = command_it != namespace_body.end() && command_it->is_string()
                            ? namespace_it.key() + "." + command_it->get<std::string>()
                            : namespace_it.key();
        const auto sequence_it = namespace_body.find("sequence_id");
        reply.sequence_id = sequence_it != namespace_body.end() && sequence_it->is_string() ? sequence_it->get<std::string>()
                                                                                          : std::string();
        return true;
    }
    return false;
}

} // namespace

void OrcaPrinterAgent::deliver_to_sink(const std::string& dev_id, const std::string& payload, bool local)
{
    // A relay reply comes from the Cloud, not from the printer: the printer never received the
    // command. Handing it to the device layer would mark an offline printer online on the next
    // parse_json, so it stops here. A cloud files.* refusal is reported to the user at once,
    // through the same relay_code mapping as every other namespace, while the pending request
    // itself still ends as failed through its existing 10 s watchdog.
    if (!local) {
        RelayErrorReply reply;
        if (parse_relay_error_reply(payload, reply)) {
            OnRelayErrorFn relay_fn;
            QueueOnMainFn q;
            {
                std::lock_guard<std::mutex> l(state_mutex);
                relay_fn = on_relay_error_fn;
                q        = queue_on_main_fn;
            }
            // pushing.* is the Cloud's own liveness channel: its refusals need no notice.
            const bool report_to_user = reply.command.rfind("pushing.", 0) != 0;
            if (report_to_user)
                BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: cloud relay refused a command dev_id=" << dev_id
                                           << " relay_code=" << reply.relay_code << " command=" << reply.command
                                           << " sequence_id=" << reply.sequence_id << " callback=" << (relay_fn ? "set" : "null");
            else
                BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: cloud relay refused a command dev_id=" << dev_id
                                         << " relay_code=" << reply.relay_code << " command=" << reply.command
                                         << " sequence_id=" << reply.sequence_id;
            if (report_to_user && relay_fn) {
                auto dispatch = [relay_fn, relay_code = reply.relay_code, command = reply.command] { relay_fn(relay_code, command); };
                if (q)
                    q(dispatch);
                else
                    dispatch();
            }
            return;
        }
    }

    // A files.* reply answers a pending request and is not printer state. It never reaches the
    // message callbacks, which record every other inbound message, so the capture records it here.
    if (PRINTER_COMM_RESULT(try_consume_files_reply(dev_id, payload),
                            if (rc) PrinterCommLogger::instance().log_mqtt_raw(local ? "lan-mqtt" : "cloud-mqtt", dev_id, payload, true)))
        return;

    parse_ipcam_info(dev_id, payload);
    std::string merged_payload = merge_capabilities(dev_id, payload);

    OnMessageFn fn;
    QueueOnMainFn q;
    {
        std::lock_guard<std::mutex> l(state_mutex);
        fn = local ? on_local_message_fn : on_message_fn;
        q  = queue_on_main_fn;
    }
    BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: delivering " << (local ? "local" : "cloud") << " report payload dev_id=" << dev_id
                            << " payload=" << merged_payload
                            << " callback=" << (fn ? "set" : "null") << " queue_on_main=" << (q ? "set" : "null");
    if (!fn) {
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: dropping " << (local ? "local" : "cloud") << " message because on_message_fn is not set"
                                   << " dev_id=" << dev_id;
        return;
    }
    if (q)
        q([fn, dev_id, merged_payload] { fn(dev_id, merged_payload); });
    else
        fn(dev_id, merged_payload);
}

void OrcaPrinterAgent::dispatch_local_connect(int state, const std::string& dev_id, const std::string& message)
{
    OnLocalConnectedFn callback;
    QueueOnMainFn queue;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        callback = on_local_connect_fn;
        queue    = queue_on_main_fn;
    }

    BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN connection callback state=" << state << " dev_id=" << dev_id << " message=" << message
                            << " callback=" << (callback ? "set" : "null") << " queue_on_main=" << (queue ? "set" : "null");
    if (!callback)
        return;

    auto dispatch = [callback, state, dev_id, message] { callback(state, dev_id, message); };
    if (queue)
        queue(dispatch);
    else
        dispatch();
}

std::function<void(const std::string&, const std::string&)> OrcaPrinterAgent::make_lan_message_handler(uint64_t generation)
{
    return [this, generation](const std::string& id, const std::string& payload) {
        if (generation == m_lan_generation.load())
            deliver_to_sink(id, payload, true);
        else
            BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: dropping stale LAN message generation=" << generation
                                    << " current_generation=" << m_lan_generation.load() << " dev_id=" << id;
    };
}

void OrcaPrinterAgent::set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud)
{
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_cloud_agent: cloud=" << (cloud ? cloud->get_id() : "<null>");
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        m_cloud_agent = cloud;
    }
    if (!get_orca_cloud_agent()) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent::set_cloud_agent: cloud is not OrcaCloudServiceAgent";
        return; // BBL provider active - nothing to bridge
    }

    // OrcaCloudServiceAgent owns the aggregate MQTT socket; it already strips the
    // device/<id>/report topic and hands us (dev_id, raw_json). Forward to the
    // standard sink. message_arrive_fn self-marshals to the UI thread via CallAfter,
    // so being called from the MQTT worker thread is fine.
    const int callback_result = get_orca_cloud_agent()->set_printer_status_callback(
        [this](std::string dev_id, std::string payload) { deliver_to_sink(dev_id, payload, false); });
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_cloud_agent: status callback result=" << callback_result;
}

// ============================================================================
// Communication
// ============================================================================

int OrcaPrinterAgent::send_message(std::string dev_id, std::string json_str, int /*qos*/, int /*flag*/)
{ return route_send(/*is_lan=*/false, dev_id, json_str); }

bool OrcaPrinterAgent::supports_command(const std::string& dev_id, const std::string& command) const
{
    return command_supported(capabilities_for(dev_id), command);
}

bool OrcaPrinterAgent::supports_feature(const std::string& dev_id, const std::string& feature) const
{
    const OrcaDeviceCapabilities capabilities = capabilities_for(dev_id);
    if (feature == "fms")
        return capabilities.fms;
    if (feature == "filament_slots")
        return capabilities.filament_slots;
    if (feature == "filament_mapping")
        return capabilities.filament_mapping;
    if (feature == "project_file_mapping")
        return capabilities.project_file_mapping;
    if (feature == "printer_files")
        return true;
    return false;
}

int OrcaPrinterAgent::prepare_outgoing_request(const std::string& dev_id, const std::string& payload,
                                               std::string& command, std::string& prepared) const
{
    command = "<unparsed>";
    prepared = payload;
    nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return BAMBU_NETWORK_SUCCESS;

    nlohmann::json* print = nullptr;
    for (const char* namespace_name : {"pushing", "info", "print", "system", "camera", "xcam", "upgrade", "event", "files"}) {
        const auto namespace_it = envelope.find(namespace_name);
        if (namespace_it == envelope.end() || !namespace_it->is_object())
            continue;
        const auto command_it = namespace_it->find("command");
        if (command_it == namespace_it->end() || !command_it->is_string())
            continue;
        command = std::string(namespace_name) + "." + command_it->get<std::string>();
        if (std::string(namespace_name) == "print")
            print = &*namespace_it;
        break;
    }

    if (!supports_command(dev_id, command))
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;

    if (command == "print.ams_filament_setting" && print && print->contains("setting_id")) {
        print->erase("setting_id");
        prepared = envelope.dump();
    }
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::command_ams_refresh_rfid(std::string dev_id, int ams_id, int tray_id, int sequence_id, bool lan_mode)
{
    // The wire field is one flat index, 4 * ams_id + slot_id, not the pair. The caller
    // passes a negative ams_id when it has already computed the flat index itself.
    // A negative slot must be refused even then: 4 * ams_id + (small negative) can land
    // on a real tray, and the daemon only checks the result for being non-negative.
    int64_t flat_index = tray_id;
    if (ams_id >= 0) {
        if (tray_id < 0) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing ams_get_rfid, negative slot id ams_id=" << ams_id
                                       << " slot_id=" << tray_id;
            return BAMBU_NETWORK_ERR_INVALID_HANDLE;
        }
        flat_index = static_cast<int64_t>(ams_id) * 4 + tray_id;
    }
    if (flat_index < 0) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing ams_get_rfid, negative tray index ams_id=" << ams_id
                                   << " slot_id=" << tray_id;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    nlohmann::json j;
    j["print"]["command"]     = "ams_get_rfid";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    j["print"]["tray_id"]     = flat_index;
    return route_send(lan_mode, dev_id, j.dump());
}

int OrcaPrinterAgent::command_ams_calibrate(std::string /*dev_id*/, int /*ams_id*/, int /*sequence_id*/, bool /*lan_mode*/)
{
    // OrcaSonar has no ams_calibrate command. Do not send the Bambu M620 C
    // dialect through the vendor-neutral OrcaSonar gcode_line command.
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: AMS calibration is not part of the OrcaSonar API";
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int OrcaPrinterAgent::command_ams_select_tray(std::string dev_id, std::string tray_id, int sequence_id, bool lan_mode)
{
    int tray_number = 0;
    if (!parse_nonnegative_command_id(tray_id, tray_number)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: invalid AMS target tray id=" << tray_id;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    nlohmann::json j;
    j["print"]["command"]     = "ams_change_filament";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    j["print"]["target"]      = tray_number;
    return route_send(lan_mode, dev_id, j.dump());
}

int OrcaPrinterAgent::command_start_camera(std::string /*dev_id*/)
{
    // OrcaSonar exposes camera.ipcam_* controls, not the legacy start_camera
    // operation used by the Bambu agent.
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: camera start is not part of the OrcaSonar API";
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int OrcaPrinterAgent::command_xyz_abs(std::string dev_id, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    j["print"]["command"]     = "gcode_line";
    j["print"]["param"]       = "G90\n";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    return route_send(lan_mode, dev_id, j.dump());
}

int OrcaPrinterAgent::command_auto_leveling(std::string dev_id, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    j["print"]["command"]     = "gcode_line";
    j["print"]["param"]       = "G29\n";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    return route_send(lan_mode, dev_id, j.dump());
}

int OrcaPrinterAgent::command_go_home(std::string dev_id, bool is_printing, bool supports_mqtt_homing, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    if (supports_mqtt_homing) {
        j["print"]["command"] = "back_to_center";
    } else {
        // Preserve the existing safety behavior: never home Z/Y during a print.
        j["print"]["command"] = "gcode_line";
        j["print"]["param"]   = is_printing ? "G28 X\n" : "G28\n";
    }
    return route_send(lan_mode, dev_id, j.dump());
}

int OrcaPrinterAgent::command_set_bed(std::string dev_id, int temp, bool /*supports_mqtt_bed_ctrl*/, int sequence_id, bool lan_mode)
{
    // supports_mqtt_bed_ctrl is a Bambu fun-flags bit, and an Orca printer never sets it,
    // so it cannot decide this. Use what the connector advertises instead: send
    // set_bed_temp when the manifest lists it, and the M140 fallback when a manifest was
    // received and does not. Before any manifest, keep set_bed_temp, which every
    // OrcaSonar build accepts.
    const OrcaDeviceCapabilities caps = capabilities_for(dev_id);
    const bool use_bed_command = !caps.manifest_seen || caps.supported_commands.count("print.set_bed_temp") != 0;

    nlohmann::json j;
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    if (use_bed_command) {
        j["print"]["command"] = "set_bed_temp";
        j["print"]["temp"]    = temp;
    } else {
        j["print"]["command"] = "gcode_line";
        j["print"]["param"]   = (boost::format("M140 S%1%\n") % temp).str();
    }
    return route_send(lan_mode, dev_id, j.dump());
}

int OrcaPrinterAgent::command_axis_control(std::string dev_id,
                                           std::string axis,
                                           double unit,
                                           double input_val,
                                           int /*speed*/,
                                           bool is_core_xy,
                                           bool /*supports_mqtt_axis_control*/,
                                           int sequence_id,
                                           bool lan_mode)
{
    std::transform(axis.begin(), axis.end(), axis.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (axis != "X" && axis != "Y" && axis != "Z" && axis != "E") {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: invalid axis control axis=" << axis;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    const double requested_distance = input_val * unit;
    if (!std::isfinite(requested_distance) || requested_distance == 0.0) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: invalid axis control distance input=" << input_val << " unit=" << unit;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    int direction = requested_distance > 0.0 ? 1 : -1;
    if (!is_core_xy && (axis == "Y" || axis == "Z"))
        direction = -direction;

    nlohmann::json j;
    j["print"]["command"]     = "xyz_ctrl";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    j["print"]["axis"]        = axis;
    j["print"]["dir"]         = direction;
    j["print"]["distance"]    = requested_distance < 0.0 ? -requested_distance : requested_distance;
    return route_send(lan_mode, dev_id, j.dump());
}

bool OrcaPrinterAgent::parse_lan_endpoint(const std::string& dev_ip, std::string& host, std::string& port,
                                          bool* explicit_port)
{
    if (explicit_port)
        *explicit_port = false;
    std::string s = dev_ip;
    if (s.rfind("http://", 0) == 0)
        s.erase(0, 7);
    else if (s.rfind("https://", 0) == 0)
        s.erase(0, 8);
    if (const auto slash = s.find('/'); slash != std::string::npos)
        s.erase(slash);
    if (s.empty())
        return false;
    port = "8280";
    if (s.front() == '[') {
        // Bracketed IPv6 literal, with an optional :port after the closing bracket.
        const auto close = s.find(']');
        if (close == std::string::npos || close == 1)
            return false;
        host = s.substr(0, close + 1);
        if (close + 1 < s.size()) {
            if (s[close + 1] != ':')
                return false;
            port = s.substr(close + 2);
            if (explicit_port)
                *explicit_port = true;
        }
    } else {
        // Plain host:port; bracketed IPv6 literals were handled above.
        if (const auto colon = s.rfind(':'); colon != std::string::npos) {
            port = s.substr(colon + 1);
            s.erase(colon);
            if (explicit_port)
                *explicit_port = true;
        }
        host = s;
    }
    if (host.empty() || port.empty())
        return false;
    return true;
}

// Resolve the origin the native upload calls target. A dev_ip supplied with the
// job names the printer the user asked for, even when the live session still
// belongs to another one; the session supplies the port and the scheme for a
// matching printer, and is never used as the host when it belongs to a different
// dev_id.
bool OrcaPrinterAgent::resolve_upload_origin(const std::string& dev_ip, bool pre_connect_use_ssl,
                                             const std::string& session_dev_id, const std::string& session_url,
                                             const std::string& requested_dev_id, std::string& origin)
{
    const bool session_matches =
        !requested_dev_id.empty() && !session_url.empty() && session_dev_id == requested_dev_id;

    if (!dev_ip.empty()) {
        std::string host, port;
        if (!parse_lan_endpoint(dev_ip, host, port))
            return false;

        // The file API is served on the session's port (OPCP 07), which after a fallback
        // switch is not the discovery port, so a matching session wins over an explicit one.
        if (session_matches) {
            std::string session_host, session_port;
            if (parse_lan_endpoint(http_origin_from_lan_ws(session_url), session_host, session_port) &&
                session_host == host && !session_port.empty())
                port = session_port;
        }

        // Scheme policy: an explicit target may upgrade a plain session, but it
        // must never downgrade a TLS session and send the access code in clear.
        // A pre-connect target has no session to learn from, so it uses the MQTT
        // TLS flag rather than the FTP/file-transfer one. The connect-time hint covers a
        // target whose scheme discovery rewrote away, never an explicit http://.
        const bool explicit_plain = boost::istarts_with(dev_ip, "http://");
        const bool explicit_tls   = boost::istarts_with(dev_ip, "https://") || (!explicit_plain && use_ssl_hint_for(requested_dev_id));
        const bool session_is_tls = session_matches && boost::istarts_with(session_url, "wss://");

        if (session_is_tls && explicit_plain)
            return false;

        bool tls = false;
        if (explicit_tls)
            tls = true;
        else if (explicit_plain)
            tls = false;
        else if (session_matches)
            tls = session_is_tls;
        else
            tls = pre_connect_use_ssl;

        origin = (tls ? "https://" : "http://") + host + ":" + port;
        return true;
    }

    if (session_matches) {
        origin = http_origin_from_lan_ws(session_url);
        return !origin.empty();
    }

    return false;
}

std::string OrcaPrinterAgent::make_lan_client_id(const std::string& dev_id)
{
    static const std::string suffix = [] {
        std::random_device rd;
        char buf[9];
        std::snprintf(buf, sizeof(buf), "%08x", static_cast<unsigned>(rd()));
        return std::string(buf);
    }();
    return "orcaslicer-lan-" + dev_id + "-" + suffix;
}

bool OrcaPrinterAgent::parse_nonnegative_command_id(const std::string& value, int& result)
{
    if (value.empty())
        return false;
    try {
        std::size_t consumed   = 0;
        const long long parsed = std::stoll(value, &consumed);
        if (consumed != value.size() || parsed < 0 || parsed > std::numeric_limits<int>::max())
            return false;
        result = static_cast<int>(parsed);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void OrcaPrinterAgent::parse_ipcam_info(const std::string& dev_id, const std::string& payload)
{
    const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (!envelope.is_object())
        return;

    const auto print_it = envelope.find("print");
    if (print_it == envelope.end() || !print_it->is_object())
        return;

    const nlohmann::json& print = *print_it;
    const auto command_it       = print.find("command");
    const bool is_push_status   = command_it != print.end() && command_it->is_string() && command_it->get<std::string>() == "push_status";
    bool is_full_snapshot       = false;
    if (is_push_status) {
        const auto msg_it = print.find("msg");
        is_full_snapshot  = msg_it == print.end() || (msg_it->is_number_integer() && msg_it->get<int>() == 0);
    }

    CameraStreamMode stream_mode = CameraStreamMode::none;
    std::string stream_url;
    bool has_camera_update = false;
    // Orientation: a full snapshot replaces all three, so a key it omits is the default; a diff
    // applies only the keys it carries and leaves the other two standing.
    bool flip_horizontal     = false;
    bool flip_vertical       = false;
    int  rotation            = 0;
    bool set_flip_horizontal = is_full_snapshot;
    bool set_flip_vertical   = is_full_snapshot;
    bool set_rotation        = is_full_snapshot;
    const auto ipcam_it      = print.find("ipcam");
    const bool has_ipcam     = ipcam_it != print.end() && ipcam_it->is_object();
    // A full snapshot with ipcam, or any key a diff carries, says the orientation is known:
    // a full snapshot with no ipcam at all leaves it unknown.
    bool orientation_reported = is_full_snapshot && has_ipcam;
    if (has_ipcam) {
        if (const auto it = ipcam_it->find("flip_horizontal"); it != ipcam_it->end() && it->is_boolean()) {
            flip_horizontal      = it->get<bool>();
            set_flip_horizontal  = true;
            orientation_reported = true;
        }
        if (const auto it = ipcam_it->find("flip_vertical"); it != ipcam_it->end() && it->is_boolean()) {
            flip_vertical        = it->get<bool>();
            set_flip_vertical    = true;
            orientation_reported = true;
        }
        if (const auto it = ipcam_it->find("rotation"); it != ipcam_it->end() && it->is_number_integer()) {
            rotation             = it->get<int>();
            set_rotation         = true;
            orientation_reported = true;
        }

        const auto stream_modes_it = ipcam_it->find("stream_mode");
        if (stream_modes_it != ipcam_it->end() && stream_modes_it->is_array()) {
            has_camera_update = true;
            for (const auto& stream : *stream_modes_it) {
                if (!stream.is_object())
                    continue;
                const auto mode_it = stream.find("mode");
                const auto url_it  = stream.find("url");
                if (mode_it == stream.end() || url_it == stream.end() || !mode_it->is_string() || !url_it->is_string())
                    continue;

                const std::string mode = mode_it->get<std::string>();
                if (mode == "rtsp")
                    stream_mode = CameraStreamMode::rtsp;
                else if (mode == "http")
                    stream_mode = CameraStreamMode::http;
                else if (mode == "http_snapshot")
                    stream_mode = CameraStreamMode::http_snapshot;
                else
                    continue;

                stream_url = url_it->get<std::string>();
                break; // OrcaSonar orders entries by preference.
            }
        } else if (is_full_snapshot) {
            has_camera_update = true;
        }
    } else if (is_full_snapshot) {
        // A full push_status without ipcam means the printer has no camera
        // stream information. Diff reports omit unchanged domains.
        has_camera_update = true;
    }

    const bool has_orientation_update = set_flip_horizontal || set_flip_vertical || set_rotation;
    if (!has_camera_update && !has_orientation_update)
        return;

    std::lock_guard<std::mutex> lock(state_mutex);
    if (m_current_connection != LAN || m_lan_dev_id != dev_id) {
        BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: ignoring camera update for inactive LAN printer dev_id=" << dev_id;
        return;
    }

    if (has_camera_update) {
        m_camera_stream_mode = stream_mode;
        m_camera_url         = std::move(stream_url);
    }
    if (set_flip_horizontal)
        m_camera_flip_horizontal = flip_horizontal;
    if (set_flip_vertical)
        m_camera_flip_vertical = flip_vertical;
    if (set_rotation)
        m_camera_rotation = rotation;
    if (has_orientation_update)
        m_camera_orientation_known = orientation_reported;
    BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: updated camera state dev_id=" << dev_id << " transport=LAN"
                            << " mode=" << static_cast<int>(m_camera_stream_mode) << " url=" << m_camera_url
                            << " flip_horizontal=" << m_camera_flip_horizontal << " flip_vertical=" << m_camera_flip_vertical
                            << " rotation=" << m_camera_rotation;
}

std::string OrcaPrinterAgent::live_lan_url() const
{
    std::shared_ptr<OrcaMqttConnection> conn;
    std::string cached;
    {
        std::lock_guard<std::mutex> l(state_mutex);
        conn   = lan_mqtt_connection;
        cached = m_lan_url;
    }
    // Outside state_mutex: the connection takes its own lock, and keep the stored URL while
    // there is no session yet (effective_url() is empty until start()).
    const std::string effective = conn ? conn->effective_url() : std::string();
    return effective.empty() ? cached : effective;
}

// The target answers "what did we dial"; live_lan_url() answers "where does this printer's
// HTTP live now".
std::string OrcaPrinterAgent::lan_connection_target() const
{
    std::lock_guard<std::mutex> l(state_mutex);
    return m_lan_url;
}

std::string OrcaPrinterAgent::get_printer_web_url(const std::string& dev_id) const
{
    std::shared_ptr<ICloudServiceAgent> cloud_agent;
    bool                                lan_selected = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (m_current_connection == LAN) {
            if (m_lan_dev_id.empty() || dev_id != m_lan_dev_id)
                return {};
            lan_selected = true;
        } else if (m_current_connection != CLOUD || dev_id.empty() || dev_id != selected_machine) {
            return {};
        } else {
            cloud_agent = m_cloud_agent;
        }
    }
    if (lan_selected) {
        // Outside state_mutex; the session may have moved to the fallback port.
        std::string host, port;
        if (!parse_lan_endpoint(http_origin_from_lan_ws(live_lan_url()), host, port))
            return {};
        return "http://" + host;
    }
    // Outside the lock: the cloud agent owns the frontend base URL.
    auto* cloud = dynamic_cast<OrcaCloudServiceAgent*>(cloud_agent.get());
    if (!cloud)
        return {};
    const std::string base = cloud->get_cloud_base_url();
    if (base.empty())
        return {};
    // The cloud printer page is the printer's web interface in the cloud.
    return base + "/app/printers?printer=" + Http::url_encode(dev_id);
}

std::string OrcaPrinterAgent::seq(int n) { return std::to_string(20000 + (n % 10000)); }

std::string OrcaPrinterAgent::build_pushall(const std::string& sid)
{ return R"({"pushing":{"command":"pushall","sequence_id":")" + sid + R"(","version":1,"push_target":1}})"; }
std::string OrcaPrinterAgent::build_get_version(const std::string& sid)
{ return R"({"info":{"command":"get_version","sequence_id":")" + sid + R"("}})"; }
std::string OrcaPrinterAgent::build_get_capabilities(const std::string& sid)
{ return R"({"info":{"command":"get_capabilities","sequence_id":")" + sid + R"("}})"; }

void OrcaPrinterAgent::emit_connect_sequence(const std::string& dev_id,
                                             std::function<void(const std::string&)> subscribe,
                                             std::function<void(const std::string&)> request)
{
    subscribe(dev_id);
    // The ids are the ones OPCP's handshake gives these three requests: 20002 to 20004.
    // Neither pushing.start nor pushing.stop is sent: a printer reports to every
    // subscriber by itself, and through the Cloud the two are reserved for the Cloud.
    request(build_pushall(seq(2)));
    request(build_get_version(seq(3)));
    request(build_get_capabilities(seq(4)));
}

void OrcaPrinterAgent::on_connected(const std::string& dev_id, OrcaMqttConnection* conn, uint64_t generation)
{
    // Called from both connect paths with whichever epoch that path captured; the two
    // counters are independent, so matching either one means the caller is still live.
    if (!conn || (generation != m_lan_generation.load() && generation != m_cloud_generation.load()))
        return;
    emit_connect_sequence(
        dev_id, [conn](const std::string& id) { conn->subscribe(id); },
        [conn, dev_id](const std::string& body) { conn->send_request(dev_id, body); }); // dev_id captured BY VALUE
}

int OrcaPrinterAgent::connect_printer(const PrinterConnectionParams& params)
{
    BOOST_LOG_TRIVIAL(trace) << "Orca diagnostic: connect_printer requested dev_id=" << params.dev_id << " dev_ip=" << params.host
                            << " username=" << (params.username.empty() ? "<default>" : params.username) << " password_present=" << (!params.password.empty())
                            << " use_ssl=" << params.use_ssl;
    if (params.dev_id.empty() || params.host.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: connect_printer rejected missing dev_id or dev_ip";
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    std::string host, port;
    if (!parse_lan_endpoint(params.host, host, port)) {
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: connect_printer rejected unparsable LAN endpoint dev_ip=" << params.host;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    // DeviceManager strips the port out of dev_ip and passes it separately; a call
    // that still embeds one in host is supported by parse_lan_endpoint.
    if (!params.port.empty())
        port = params.port;
    forget_device_capabilities(params.dev_id);
    disconnect_printer();
    const uint64_t gen = ++m_lan_generation;

    OrcaMqttConnection::Config cfg;
    cfg.url               = (params.use_ssl ? "wss://" : "ws://") + host + ":" + port + "/mqtt";
    cfg.use_tls           = params.use_ssl;
    cfg.ca_file           = params.ca_file;
    cfg.username          = params.username.empty() ? std::string("orcasonar") : params.username;
    cfg.password          = params.password;
    cfg.client_id         = make_lan_client_id(params.dev_id);
    cfg.keepalive_seconds = 60;
    // OPCP serves /mqtt on 8280; another port here is the discovery LOCATION port, which
    // need not serve it, so an attempt that reaches no broker retries on 8280.
    if (port != "8280")
        cfg.fallback_url = (params.use_ssl ? "wss://" : "ws://") + host + ":8280/mqtt";

    BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN connection prepared generation=" << gen << " host=" << host << " port=" << port
                            << " url=" << cfg.url << " mqtt_username=" << cfg.username << " password_present=" << (!cfg.password.empty())
                            << " client_id=" << cfg.client_id;

    OrcaMqttConnection* conn = nullptr;
    CurrentConn previous_connection;
    {
        std::lock_guard<std::mutex> l(state_mutex);
        previous_connection  = m_current_connection;
        m_lan_dev_id         = params.dev_id;
        m_lan_url            = cfg.url;
        m_lan_use_ssl       = params.use_ssl;
        m_lan_ca_file       = params.ca_file;
        m_camera_stream_mode = CameraStreamMode::none;
        m_camera_url.clear();
        m_camera_orientation_known = false;
        m_current_connection = LAN;
        lan_mqtt_connection  = std::make_shared<OrcaMqttConnection>();
        conn                 = lan_mqtt_connection.get();
    }
    // After disconnect_printer() cleared the old hint, so a reconnect keeps it; an upload
    // whose dev_ip was rewritten to a bare host:port still learns the scheme.
    set_use_ssl_hint(params.dev_id, params.use_ssl);
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: selected LAN printer dev_id=" << params.dev_id
                            << " transport=" << connection_type_name(previous_connection) << "->LAN";

    if (m_lan_connect_thread.joinable())
        m_lan_connect_thread.join(); // disconnect_printer() above already stopped the old conn, so this is fast
    m_lan_connect_thread = std::thread([this, conn, cfg, params, gen] {
        BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN connect worker started generation=" << gen << " dev_id=" << params.dev_id
                                << " url=" << cfg.url;
        if (gen != m_lan_generation.load()) {
            BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN connect worker abandoned before start generation=" << gen
                                    << " current_generation=" << m_lan_generation.load();
            return; // superseded before we ran: never raise a socket nobody will tear down
        }
        // A drop is reported once. The worker's retries that fail after it belong to the same
        // outage, which ends when a session is established again.
        const auto lost_reported = std::make_shared<bool>(false);
        const bool ok = conn->start(cfg, make_lan_message_handler(gen), [this, gen, params, conn, lost_reported](bool connected, bool initial) {
            BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN MQTT state callback connected=" << connected << " initial=" << initial
                                    << " generation=" << gen << " current_generation=" << m_lan_generation.load()
                                    << " connack_rc=" << conn->last_connack_rc();
            if (gen != m_lan_generation.load()) {
                BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: ignoring stale LAN MQTT state callback generation=" << gen;
                return;
            }
            if (connected && !initial) {
                *lost_reported = false;
                on_connected(params.dev_id, conn, gen);
                dispatch_local_connect(ConnectStatusOk, params.dev_id, "0");
            } else if (!connected && !initial) {
                forget_device_capabilities(params.dev_id);
                // A refusal with rc 4/5 on a later attempt ends the transport for good: report it as
                // the failure it is, as the first attempt does, rather than as a drop it recovers from.
                const int rc = conn->last_connack_rc();
                if (!conn->is_running() && (rc == 4 || rc == 5))
                    dispatch_local_connect(ConnectStatusFailed, params.dev_id, std::to_string(rc));
                else if (!std::exchange(*lost_reported, true))
                    dispatch_local_connect(ConnectStatusLost, params.dev_id, "connection_lost");
            }
        });
        BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN MQTT start returned ok=" << ok << " generation=" << gen
                                << " current_generation=" << m_lan_generation.load() << " connected=" << conn->is_connected()
                                << " running=" << conn->is_running() << " connack_rc=" << conn->last_connack_rc();
        if (ok && gen == m_lan_generation.load()) {
            on_connected(params.dev_id, conn, gen);
            dispatch_local_connect(ConnectStatusOk, params.dev_id, "0");
        } else if (!ok && gen == m_lan_generation.load() && !conn->is_running()) {
            // A refusal with rc 4/5 terminates the transport. Network errors keep
            // retrying in OrcaMqttConnection, so leave the UI in its connecting state.
            const int rc             = conn->last_connack_rc();
            const std::string reason = rc >= 0 ? std::to_string(rc) : "initial_connect_failed";
            BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: LAN MQTT connection terminated before readiness"
                                       << " generation=" << gen << " connack_rc=" << rc << " reason=" << reason;
            dispatch_local_connect(ConnectStatusFailed, params.dev_id, reason);
        } else if (!ok && gen == m_lan_generation.load()) {
            BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: LAN MQTT initial attempt failed but worker is retrying"
                                       << " generation=" << gen << " connack_rc=" << conn->last_connack_rc();
        }
        BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN connect worker exiting generation=" << gen
                                << " current_generation=" << m_lan_generation.load();
    });

    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::disconnect_printer()
{
    BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: disconnect_printer requested";
    ++m_lan_generation; // fence stale worker callbacks
    std::shared_ptr<OrcaMqttConnection> doomed;
    std::string prev_dev;
    CurrentConn previous_connection;
    CurrentConn current_connection;
    {
        std::lock_guard<std::mutex> l(state_mutex);
        previous_connection = m_current_connection;
        doomed              = std::move(lan_mqtt_connection);
        prev_dev            = m_lan_dev_id;
        m_lan_dev_id.clear();
        m_lan_use_ssl       = false;
        m_lan_ca_file.clear();
        if (m_current_connection == LAN) {
            m_current_connection = NONE;
            m_camera_stream_mode = CameraStreamMode::none;
            m_camera_url.clear();
            m_camera_orientation_known = false;
        }
        current_connection = m_current_connection;
    }
    forget_device_capabilities(prev_dev);
    // The hint describes the LAN session that just ended, so it goes with it.
    forget_use_ssl_hint(prev_dev);
    BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: LAN disconnect generation=" << m_lan_generation.load() << " previous_dev_id=" << prev_dev
                            << " had_connection=" << (doomed ? "yes" : "no")
                            << " connected=" << (doomed && doomed->is_connected() ? "yes" : "no")
                            << " transport=" << connection_type_name(previous_connection) << "->"
                            << connection_type_name(current_connection);
    // Drop the report topic before the socket goes away. No command tells the printer
    // to stop: its reports to this client end with the session.
    if (doomed && !prev_dev.empty() && doomed->is_connected())
        doomed->unsubscribe(prev_dev);
    if (doomed)
        doomed->stop(); // joins the OrcaMqttConnection worker; OUTSIDE state_mutex
    if (m_lan_connect_thread.joinable())
        m_lan_connect_thread.join(); // start() has returned (doomed->stop above); the thread's raw conn ptr
                                     // is still valid here because `doomed` is not destroyed until we return
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::send_message_to_printer(std::string dev_id, std::string json_str, int /*qos*/, int /*flag*/)
{ return route_send(/*is_lan=*/true, dev_id, json_str); }

int OrcaPrinterAgent::route_send(bool is_lan, const std::string& dev_id, const std::string& json_str)
{
    std::string command;
    std::string prepared;
    const int prepare_rc = prepare_outgoing_request(dev_id, json_str, command, prepared);
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::route_send is_lan=" << is_lan << " dev_id=" << dev_id << " command=" << command
                            << " payload_bytes=" << json_str.size();
    if (dev_id.empty())
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    if (prepare_rc != BAMBU_NETWORK_SUCCESS) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing unsupported command " << command << " for dev_id=" << dev_id;
        return prepare_rc;
    }
    // The device layer's silence probe asks the printer to start reporting. The Cloud reserves
    // the pushing commands for itself and counts such a publish as a policy strike, so the cloud
    // leg drops it here, as a success: it is not a command the printer failed to take. The LAN
    // leg still sends it.
    if (!is_lan && command == "pushing.start") {
        BOOST_LOG_TRIVIAL(trace) << "OrcaPrinterAgent::route_send dropping the pushing.start probe on the cloud leg dev_id=" << dev_id;
        return BAMBU_NETWORK_SUCCESS;
    }
    // Held for the whole send: a racing disconnect must not free the connection mid-publish,
    // and a LAN session belongs to exactly one printer. Publishing through it for another
    // dev_id would otherwise reach a different printer, so refuse that instead.
    // Only m_lan_dev_id is checked, not m_current_connection: switching printers disconnects
    // the previous LAN one, so a set id means the session is the live one. send_files_request
    // also checks the flag; this path does not need to.
    std::shared_ptr<OrcaMqttConnection> lan_conn;
    OrcaMqttConnection*                 conn = nullptr;
    {
        std::lock_guard<std::mutex> l(state_mutex);
        if (is_lan) {
            if (m_lan_dev_id != dev_id) {
                BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent::route_send refusing LAN send: session belongs to dev_id="
                                           << m_lan_dev_id << ", request is for dev_id=" << dev_id;
                return BAMBU_NETWORK_ERR_INVALID_HANDLE;
            }
            lan_conn = lan_mqtt_connection;
            conn     = lan_conn.get();
        }
    }
    if (!is_lan)
        conn = get_appropriate_mqtt_connection(/*is_lan=*/false);
    if (!conn)
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    const bool queued = conn->send_request(dev_id, prepared);
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::route_send command=" << command << " queued=" << queued << " is_lan=" << is_lan
                            << " dev_id=" << dev_id;
    return queued ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

// ============================================================================
// Discovery
// ============================================================================

bool OrcaPrinterAgent::start_discovery(bool start, bool /*sending*/)
{
    if (start) {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (!m_discovery) {
            m_discovery = std::make_unique<OrcaSonarDiscovery>([this](const std::string& machine_alive) {
                OnMsgArrivedFn ssdp_fn;
                QueueOnMainFn queue_fn;
                {
                    std::lock_guard<std::mutex> callback_lock(state_mutex);
                    ssdp_fn  = on_ssdp_msg_fn;
                    queue_fn = queue_on_main_fn;
                }
                if (!ssdp_fn)
                    return;
                if (queue_fn)
                    queue_fn([ssdp_fn, machine_alive] { ssdp_fn(machine_alive); });
                else
                    ssdp_fn(machine_alive);
            });
        }
        m_discovery->start();
        return true;
    }

    // The discovery thread invokes the callback, which takes state_mutex. Move the
    // owner out first, then join without holding that mutex.
    std::unique_ptr<OrcaSonarDiscovery> discovery;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        discovery = std::move(m_discovery);
    }
    if (discovery)
        discovery->stop();
    return true;
}

// Runs on the "Input IP address" dialog worker thread, before any MachineObject
// exists. Probe the address for a live OrcaSonar and hand its real device id back
// so DeviceManager::insert_local_device keys the machine correctly; connect_type
// and bind_state must be set for is_lan_mode_printer()/is_avaliable() to hold, or
// set_selected_machine never routes to the LAN connect path.
int OrcaPrinterAgent::bind_detect(std::string dev_ip, std::string /*sec_link*/, detectResult& detect)
{
    std::string host, port;
    if (!parse_lan_endpoint(dev_ip, host, port)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent::bind_detect: unparsable dev_ip=" << dev_ip;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE; // -1: dialog shows "Failed to connect to printer."
    }

    std::string device_id;
    std::string device_name;
    std::string model_id;
    if (!probe_orcasonar_landing_page(host, port, device_id, device_name, model_id) || device_id.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent::bind_detect: no OrcaSonar reachable at " << host << ":" << port;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    detect.dev_id       = device_id;
    detect.dev_name     = device_name;
    detect.model_id     = model_id;
    detect.version      = "";
    detect.connect_type = "lan";  // required by MachineObject::is_lan_mode_printer()
    detect.bind_state   = "free"; // required by MachineObject::is_avaliable()
    detect.result_msg   = "";
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::bind_detect: found OrcaSonar dev_id=" << device_id << " at " << host << ":" << port;
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::bind(std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link,
                            std::string timezone, bool improved, OnUpdateStatusFn update_fn)
{
    (void) dev_ip; (void) dev_model; (void) sec_link; (void) timezone; (void) improved; (void) update_fn;
    // Pairing happens on the printer itself, so there is nothing for this dialog to do.
    // The interface default answers success, which made the caller report a binding that
    // never happened. The dialog shows its generic failure text for this code.
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: bind is not part of OrcaSonar; pair the printer on the device"
                            << " dev_id=" << dev_id;
    return BAMBU_NETWORK_ERR_BIND_FAILED;
}

int OrcaPrinterAgent::request_bind_ticket(std::string* ticket)
{
    // OrcaCloud signs in with a browser flow, so it has no bind ticket to hand out. The
    // interface default returned success with an empty ticket and the caller built a
    // sign-in URL ending in "&ticket=".
    if (ticket)
        ticket->clear();
    return -1;
}

int OrcaPrinterAgent::set_server_callback(OnServerErrFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_server_err_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

// ============================================================================
// Machine Selection
// ============================================================================

std::string OrcaPrinterAgent::get_user_selected_machine()
{
    std::lock_guard<std::mutex> lock(state_mutex);
    return selected_machine;
}

int OrcaPrinterAgent::set_user_selected_machine(std::string dev_id)
{
    auto* cloud = get_orca_cloud_agent();
    std::string previous;
    CurrentConn previous_connection;
    CurrentConn current_connection;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        previous_connection = m_current_connection;
        // An empty cloud selection must not clear an independently active LAN
        // selection. Conversely, selecting a cloud machine with the same id
        // while LAN is active is still a transport switch and must proceed.
        const bool same_selection = dev_id == selected_machine;
        const bool same_transport = dev_id.empty() ? m_current_connection != CLOUD : m_current_connection == CLOUD;
        if (same_selection && same_transport) {
            BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_user_selected_machine: unchanged dev_id=" << dev_id
                                    << " transport=" << connection_type_name(m_current_connection);
            return BAMBU_NETWORK_SUCCESS;
        }
        previous         = selected_machine;
        selected_machine = dev_id;
        if (dev_id.empty()) {
            if (m_current_connection == CLOUD) {
                m_current_connection = NONE;
                m_camera_stream_mode = CameraStreamMode::none;
                m_camera_url.clear();
            }
        } else {
            m_current_connection = CLOUD;
            m_camera_stream_mode = CameraStreamMode::none;
            m_camera_url.clear();
        }
        current_connection = m_current_connection;
    }
    // Fence in-flight cloud callbacks before discarding their capability state.
    const uint64_t gen = ++m_cloud_generation;
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_user_selected_machine: previous=" << previous << " new=" << dev_id
                            << " cloud=" << (cloud ? "set" : "<null>") << " transport=" << connection_type_name(previous_connection) << "->"
                            << connection_type_name(current_connection);
    if (previous != dev_id || previous_connection != current_connection) {
        forget_device_capabilities(previous);
        forget_device_capabilities(dev_id);
    }
    if (!cloud) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent::set_user_selected_machine: no Orca cloud agent";
        return BAMBU_NETWORK_SUCCESS;
    }

    auto* conn = cloud->get_mqtt_connection();
    // Unsubscribing is what tells the Cloud that this client stopped watching the
    // printer; the Cloud alone switches the printer's status stream.
    if (!previous.empty())
        cloud->del_subscribe({previous});

    // A previous initial-connect worker may still be blocking in start(). Stop it
    // only when no fleet connection has reached CONNACK; an established fleet
    // socket survives printer selection changes.
    if (m_cloud_connect_thread.joinable()) {
        if (conn && !conn->is_connected())
            conn->stop();
        m_cloud_connect_thread.join();
    }

    if (dev_id.empty())
        return BAMBU_NETWORK_SUCCESS;

    if (conn && conn->is_running()) {
        on_connected(dev_id, conn, gen);
        return BAMBU_NETWORK_SUCCESS;
    }

    m_cloud_connect_thread = std::thread([this, cloud, dev_id, gen] {
        if (gen != m_cloud_generation.load())
            return; // superseded before we ran: do not raise a socket nobody owns

        auto state_handler = [this](bool connected, bool initial) {
            if (initial)
                return;
            if (!connected) {
                forget_device_capabilities(get_user_selected_machine());
                return;
            }
            auto* current_cloud = get_orca_cloud_agent();
            OrcaMqttConnection* current_conn = current_cloud ? current_cloud->get_mqtt_connection() : nullptr;
            const std::string selected = get_user_selected_machine();
            if (current_conn && !selected.empty())
                on_connected(selected, current_conn, m_cloud_generation.load());
        };

        if (cloud->configure_selected_printer_mqtt(dev_id, std::move(state_handler)) == BAMBU_NETWORK_SUCCESS &&
            gen == m_cloud_generation.load()) {
            on_connected(dev_id, cloud->get_mqtt_connection(), gen);
        }
    });
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::unbind(std::string dev_id)
{
    forget_device_capabilities(dev_id);
    // Nothing may keep using the scheme of a printer that is no longer bound.
    forget_use_ssl_hint(dev_id);
    return BAMBU_NETWORK_SUCCESS;
}

// ============================================================================
// Agent Information
// ============================================================================
AgentInfo OrcaPrinterAgent::get_agent_info_static()
{ return AgentInfo{ORCA_PRINTER_AGENT_ID, "Orca", OrcaPrinterAgent_VERSION, "Orca Printing Communication Protocol Agent"}; }

// ============================================================================
// Print Job Operations - All Stubs
// ============================================================================

// Reports a refused Cloud print-job request through the job's own callback.
// PrintingStageERROR is also used by other agents with signed vendor codes, so the
// Cloud marks its payload and keeps the callback's `code` at zero; the full unsigned
// OPCP value travels in the marked text without narrowing it to int.
static void report_cloud_print_error(const OnUpdateStatusFn& update_fn, const CloudRequestError& error)
{
    if (!update_fn || (error.code == 0 && error.http_code == 0))
        return;
    update_fn(PrintingStageERROR, 0, OrcaCloudPrintError::encode(error.code, error.http_code));
}

// Uploads the G-code through the Cloud and asks the Cloud to hand it to the printer, starting the
// print or only storing the file. A successful /start means the command was accepted, not that the
// printer has downloaded it.
int OrcaPrinterAgent::run_cloud_job(PrintParams params, bool start, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    if (update_fn)
        update_fn(PrintingStageCreate, 0, "Preparing...");

    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    auto* cloud = get_orca_cloud_agent();
    if (!cloud || params.dev_id.empty())
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;

    const std::string local_path = resolve_local_gcode_path(params);
    boost::system::error_code ec;
    if (!fs::exists(local_path, ec) || !fs::is_regular_file(local_path, ec)) {
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: G-code file does not exist: " << local_path;
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    // Per-print mapping for a Cloud print. /start forwards it into print.project_file, and a printer
    // advertises that separately from the LAN print.gcode_file key in
    // supported_features.project_file_mapping. Refuse rather than let the Cloud start an unmapped
    // print with an explicitly selected map dropped. A store-only send starts nothing, so it
    // carries no map.
    const nlohmann::json filament_mapping = start ? build_filament_mapping(params.ams_mapping2) : nlohmann::json();
    if (!filament_mapping.empty() && !supports_feature(params.dev_id, "project_file_mapping")) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing mapped cloud print, connector does not advertise project_file_mapping";
        // 85004004: filament mapping is unavailable or invalid.
        CloudRequestError mapping_error;
        mapping_error.code = 0x85004004u;
        report_cloud_print_error(update_fn, mapping_error);
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    if (update_fn)
        update_fn(PrintingStageUpload, 0, "Uploading G-code...");

    // Both the pre-signed PUT and the single-request fallback return the job id the
    // Cloud's /start route dispatches. The fallback's stored name is not the name the
    // printer shows; /start supplies remote_gcode_name() for that.
    std::string       job_id;
    CloudRequestError upload_error;
    int result = cloud->upload_gcode_via_cloud(params.dev_id, local_path, &job_id, update_fn, cancel_fn, &upload_error);
    if (result != BAMBU_NETWORK_SUCCESS) {
        report_cloud_print_error(update_fn, upload_error);
        return result;
    }

    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    if (update_fn)
        update_fn(PrintingStageSending, 0, start ? "Starting print..." : "Sending to printer storage...");

    CloudRequestError start_error;
    result = cloud->start_cloud_print_job(params.dev_id, job_id, remote_gcode_name(params), start, &start_error,
                                          filament_mapping);
    if (result != BAMBU_NETWORK_SUCCESS) {
        report_cloud_print_error(update_fn, start_error);
        return result;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, "");

    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    (void) wait_fn;
    return run_cloud_job(std::move(params), /*start=*/true, update_fn, cancel_fn);
}

// Stores the job's G-code on the printer without starting it. This is the only route a printer
// reached through the Cloud has: the protocol defines no REST store-only call, and the LAN upload
// needs local credentials the Cloud does not hand over.
int OrcaPrinterAgent::send_gcode_to_storage(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    return run_cloud_job(std::move(params), /*start=*/false, update_fn, cancel_fn);
}

int OrcaPrinterAgent::start_local_print_with_record(PrintParams /*params*/,
                                                    OnUpdateStatusFn /*update_fn*/,
                                                    WasCancelledFn /*cancel_fn*/,
                                                    OnWaitFn /*wait_fn*/)
{
    // OrcaSonar has no FTP "send with record" path. Report a non-success result so
    // PrintJob falls back to start_print() (cloud upload + /start) instead of treating a
    // print that was never sent as successful.
    BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: start_local_print_with_record is unimplemented; deferring to start_print";
    return BAMBU_NETWORK_ERR_FTP_UPLOAD_FAILED;
}

// Upload one G-code file to the printer's `gcodes` root over OrcaSonar's native
// file API (GET /files/space, then POST /files/upload). No print is started here;
// the caller issues print.gcode_file over MQTT separately (start_sdcard_print).
int OrcaPrinterAgent::start_send_gcode_to_sdcard(PrintParams params,
                                                 OnUpdateStatusFn update_fn,
                                                 WasCancelledFn cancel_fn,
                                                 OnWaitFn /*wait_fn*/)
{
    if (update_fn)
        update_fn(PrintingStageCreate, 0, "Preparing...");

    const std::string local_path = resolve_local_gcode_path(params);
    const fs::path source(local_path);
    boost::system::error_code ec;
    if (!fs::exists(source, ec) || !fs::is_regular_file(source, ec)) {
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: G-code file does not exist: " << local_path;
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    const std::uintmax_t file_size = fs::file_size(source, ec);
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: cannot stat G-code file " << local_path << ": " << ec.message();
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }
    if (file_size > 1024ull * 1024 * 1024) { // OrcaSonar caps a single upload at 1 GiB
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: G-code file too large: " << file_size << " bytes";
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }

    std::string session_dev_id;
    std::string session_url;
    std::string session_ca_file;
    bool        lan_session = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (m_current_connection == LAN) {
            lan_session     = true;
            session_dev_id  = m_lan_dev_id;
            session_ca_file = m_lan_ca_file;
        }
    }
    // Outside state_mutex: the session may have moved to the fallback port since it was set up,
    // and the file API is served there, not on the discovery port.
    if (lan_session)
        session_url = live_lan_url();

    std::string origin;
    const bool  session_matches_requested =
        !params.dev_id.empty() && !session_url.empty() && session_dev_id == params.dev_id;
    const bool target_has_scheme = boost::istarts_with(params.dev_ip, "http://") ||
                                   boost::istarts_with(params.dev_ip, "https://");
    // Pre-connect verification has no matching session and no explicit target scheme
    // to learn the scheme from; the MQTT TLS flag describes the same printer
    // transport. Never use the FTP flag here: it can differ and would change the
    // HTTP(S) scheme.
    const bool pre_connect_use_ssl =
        !params.dev_ip.empty() && !session_matches_requested && !target_has_scheme && params.use_ssl_for_mqtt;
    if (!resolve_upload_origin(params.dev_ip, pre_connect_use_ssl, session_dev_id, session_url, params.dev_id, origin)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no upload endpoint for the requested printer dev_id=" << params.dev_id
                                   << " dev_ip=" << params.dev_ip << " session_dev_id=" << session_dev_id;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    const bool origin_is_tls = boost::istarts_with(origin, "https://");

    // The CA belongs to the live session only when that session is the requested
    // printer; a verify against another printer must not borrow it.
    const std::string ca_file = session_matches_requested ? session_ca_file : std::string();
    const std::string access_code = normalize_access_code(params.password);

    const std::string upload_name = remote_gcode_name(params);
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: uploading G-code " << local_path << " -> " << origin << "/files/upload as "
                            << upload_name << " (" << file_size << " bytes)";

    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    if (update_fn)
        update_fn(PrintingStageUpload, 0, "Uploading...");

    bool        canceled    = false;
    long        http_status = 0;
    std::string http_error;

    // Native space check: GET /files/space -> {"free_bytes": <uint64>}. Fail closed
    // on an unreachable printer or a body that does not carry a usable 64-bit value.
    long        space_status = 0;
    std::string space_error;
    std::string space_body;
    auto space_http = Http::get(origin + "/files/space");
    space_http.follow_redirects(false)
        .tls_verify(origin_is_tls)
        .size_limit(8 * 1024)
        .timeout_connect(5)
        .timeout_max(15);
    if (!ca_file.empty())
        space_http.ca_file(ca_file);
    if (!access_code.empty())
        space_http.header("X-Api-Key", access_code);
    space_http
        .on_complete([&](std::string body, unsigned status) {
            space_status = status;
            space_body   = std::move(body);
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            space_status = status;
            space_error  = std::move(err);
            space_body   = std::move(body);
        })
        .perform_sync();

    std::uint64_t free_bytes = 0;
    if (space_status != 200 || !parse_files_space_reply(space_body, free_bytes)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: /files/space failed http_status=" << space_status
                                   << " error=" << space_error;
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }
    if (file_size > free_bytes) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: not enough storage on the printer: need " << file_size
                                   << " bytes, free " << free_bytes;
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }

    // Native upload: exactly one multipart "file" part, no Moonraker root/print
    // fields. Redirects are disabled because the request carries the access code.
    auto http = Http::post(origin + "/files/upload");
    // No total timeout: a large G-code over a slow link can take many minutes.
    http.follow_redirects(false)
        .tls_verify(origin_is_tls)
        .size_limit(8 * 1024)
        .timeout_connect(5);
    if (!ca_file.empty())
        http.ca_file(ca_file);
    if (!access_code.empty())
        http.header("X-Api-Key", access_code);
    http.form_add_file("file", source, upload_name)
        .on_complete([&](std::string /*body*/, unsigned status) {
            http_status   = status;
        })
        .on_error([&](std::string /*body*/, std::string err, unsigned status) {
            http_status   = status;
            http_error    = std::move(err);
        })
        .on_progress([&](Http::Progress progress, bool& cancel) {
            if (cancel_fn && cancel_fn()) {
                cancel   = true;
                canceled = true;
                return;
            }
            if (update_fn && progress.ultotal > 0) {
                const int percent = static_cast<int>((progress.ulnow * 100) / progress.ultotal);
                update_fn(PrintingStageUpload, percent, "Uploading...");
            }
        })
        .perform_sync();

    if (canceled) {
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: G-code upload canceled by user";
        return BAMBU_NETWORK_ERR_CANCELED;
    }

    // The native upload contract reports success with 201 Created only.
    if (http_status != 201) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: G-code upload failed http_status=" << http_status << " error=" << http_error;
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageUpload, 100, "File uploaded");
    return BAMBU_NETWORK_SUCCESS;
}

// Pure normalization of the files.list MQTT reply:
// {"files":{...,"entries":[{name,path,is_dir,size,modified}]}}. Directory entries
// and entries without a usable name are skipped; a missing path falls back to the
// name and size/modified default to 0.
std::vector<PrinterFileEntry> OrcaPrinterAgent::parse_files_list_reply(const std::string& payload)
{
    std::vector<PrinterFileEntry> files;

    const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return files;

    const auto files_it = envelope.find("files");
    if (files_it == envelope.end() || !files_it->is_object())
        return files;

    const auto entries_it = files_it->find("entries");
    if (entries_it == files_it->end() || !entries_it->is_array())
        return files;

    for (const auto& item : *entries_it) {
        if (!item.is_object())
            continue;
        // Type-check is_dir rather than value(): a non-boolean would throw.
        const auto is_dir_it = item.find("is_dir");
        if (is_dir_it != item.end() && is_dir_it->is_boolean() && is_dir_it->get<bool>())
            continue;

        const auto name_it = item.find("name");
        if (name_it == item.end() || !name_it->is_string())
            continue;
        const std::string name = name_it->get<std::string>();
        if (name.empty())
            continue;

        PrinterFileEntry entry;
        entry.name = name;

        const auto path_it = item.find("path");
        entry.path = (path_it != item.end() && path_it->is_string() && !path_it->get<std::string>().empty())
                         ? path_it->get<std::string>()
                         : name;

        const auto size_it = item.find("size");
        if (size_it != item.end() && size_it->is_number())
            entry.size = size_it->get<std::uint64_t>();

        const auto modified_it = item.find("modified");
        if (modified_it != item.end() && modified_it->is_number())
            entry.modified = static_cast<std::int64_t>(modified_it->get<double>());

        files.push_back(std::move(entry));
    }
    return files;
}

// Dispatch one files.* command over the LAN MQTT connection and route its reply to
// `complete`, matched by sequence_id. The UI-thread marshalling and the timing-out
// watchdog capture only values and the heap-owned registry, never `this`.
int OrcaPrinterAgent::send_files_request(const std::string& dev_id, const std::string& command, nlohmann::json fields,
                                         std::function<void(int result, const std::string& payload)> complete)
{
    if (!complete)
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;

    std::shared_ptr<OrcaMqttConnection> conn;      // LAN: held so a racing disconnect cannot free it mid-send
    OrcaMqttConnection*                 conn_ptr = nullptr;
    QueueOnMainFn                       queue;
    CurrentConn                         transport = NONE;
    std::string                         lan_dev;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        transport = m_current_connection;
        lan_dev   = m_lan_dev_id;
        if (m_current_connection == LAN && m_lan_dev_id == dev_id) {
            conn     = lan_mqtt_connection;
            conn_ptr = conn.get();
        }
        queue = queue_on_main_fn;
    }
    if (!conn_ptr && transport == CLOUD) {
        if (auto* cloud = get_orca_cloud_agent())
            conn_ptr = cloud->get_mqtt_connection(); // owned by the cloud agent; no shared hold needed
    }
    if (!conn_ptr) {
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: files." << command << " not sent: no live session for dev_id=" << dev_id
                                   << " transport=" << connection_type_name(transport) << " m_lan_dev_id=" << lan_dev;
        complete(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    fields["command"]             = command;
    fields["sequence_id"]         = next_command_sequence_id();
    const std::string sequence_id = fields["sequence_id"].get<std::string>();
    const std::string payload     = nlohmann::json{{"files", std::move(fields)}}.dump();

    auto registry = m_files_replies;
    auto fired    = std::make_shared<std::atomic<bool>>(false);
    auto finish   = [queue, complete = std::move(complete), fired](int result, const std::string& reply) {
        if (fired->exchange(true))
            return;
        if (queue)
            queue([complete, result, reply]() { complete(result, reply); });
        else
            complete(result, reply);
    };

    {
        std::lock_guard<std::mutex> lock(registry->mutex);
        registry->entries[sequence_id] = FilesReply{dev_id, finish, fired};
    }

    if (!conn_ptr->send_request(dev_id, payload)) {
        {
            std::lock_guard<std::mutex> lock(registry->mutex);
            registry->entries.erase(sequence_id);
        }
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: files." << command << " send_request failed dev_id=" << dev_id
                                   << " sequence_id=" << sequence_id << " mqtt_connected=" << conn_ptr->is_connected();
        finish(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, {});
        return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    }

    // Watchdog: the connector answers promptly on a healthy link; fail the request
    // if nothing arrives so the UI does not wait on a dropped report.
    std::thread([registry, sequence_id, command, fired, finish]() {
        for (int waited = 0; waited < 100 && !fired->load(); ++waited)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (fired->load())
            return;
        {
            std::lock_guard<std::mutex> lock(registry->mutex);
            if (registry->entries.erase(sequence_id) == 0)
                return; // consumed concurrently
        }
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: files." << command << " timed out waiting for reply sequence_id=" << sequence_id;
        finish(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, {});
    }).detach();

    return BAMBU_NETWORK_SUCCESS;
}

bool OrcaPrinterAgent::try_consume_files_reply(const std::string& dev_id, const std::string& payload)
{
    if (payload.find("\"files\"") == std::string::npos)
        return false;

    const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return false;

    const auto files_it = envelope.find("files");
    if (files_it == envelope.end() || !files_it->is_object())
        return false;

    const auto sequence_it = files_it->find("sequence_id");
    if (sequence_it == files_it->end() || !sequence_it->is_string()) {
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: files frame without string sequence_id dev_id=" << dev_id;
        return false;
    }
    const std::string sequence_id = sequence_it->get<std::string>();

    std::function<void(int, const std::string&)> complete;
    {
        std::lock_guard<std::mutex> lock(m_files_replies->mutex);
        const auto it = m_files_replies->entries.find(sequence_id);
        if (it == m_files_replies->entries.end()) {
            BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: files reply sequence_id=" << sequence_id
                                       << " has no pending request dev_id=" << dev_id;
            return false;
        }
        if (it->second.device_id != dev_id) {
            BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: files reply sequence_id=" << sequence_id << " device mismatch: pending="
                                       << it->second.device_id << " reply=" << dev_id;
            return false;
        }
        complete = it->second.complete;
        m_files_replies->entries.erase(it);
    }

    // A non-string result (e.g. null) is a failure, never a throw.
    const auto result_it = files_it->find("result");
    const bool ok        = result_it != files_it->end() && result_it->is_string() && result_it->get<std::string>() == "success";
    if (!ok) {
        const auto reason_it = files_it->find("reason");
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: files reply result=fail sequence_id=" << sequence_id
                                   << " reason=" << (reason_it != files_it->end() && reason_it->is_string() ? reason_it->get<std::string>() : std::string());
    }
    complete(ok ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, ok ? payload : std::string());
    return true;
}

// List the printer's G-code files over the LAN MQTT files.list command — the same
// transport OrcaCloud uses, so the list works whether or not OrcaSonar's Moonraker
// façade is enabled.
int OrcaPrinterAgent::list_printer_files(const std::string& dev_id, PrinterFileListFn callback)
{
    return send_files_request(
        dev_id, "list", nlohmann::json{{"root", "gcodes"}, {"path", ""}},
        [callback = std::move(callback)](int result, const std::string& payload) mutable {
            if (!callback)
                return;
            callback(result, result == BAMBU_NETWORK_SUCCESS ? parse_files_list_reply(payload)
                                                            : std::vector<PrinterFileEntry>{});
        });
}

// Pure normalization of the files.metadata MQTT reply: the `files` object's
// estimated_time (seconds), filament_total (mm) and filament_weight_total (grams;
// OrcaSonar currently reports only filament_total). A malformed reply or any
// non-numeric field defaults to 0.
PrinterFileMetadata OrcaPrinterAgent::parse_files_metadata_reply(const std::string& payload)
{
    PrinterFileMetadata meta;

    const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return meta;

    const auto files_it = envelope.find("files");
    if (files_it == envelope.end() || !files_it->is_object())
        return meta;

    const auto time_it = files_it->find("estimated_time");
    if (time_it != files_it->end() && time_it->is_number())
        meta.estimated_time = static_cast<int>(time_it->get<double>());

    const auto total_it = files_it->find("filament_total");
    if (total_it != files_it->end() && total_it->is_number())
        meta.filament_total = total_it->get<double>();

    const auto weight_it = files_it->find("filament_weight_total");
    if (weight_it != files_it->end() && weight_it->is_number())
        meta.filament_weight = weight_it->get<double>();

    return meta;
}

// Pure parser for GET /files/space: {"free_bytes": <uint64>}. A malformed body,
// missing field or negative/non-integer value is rejected so the upload fails
// closed rather than assuming the printer has room.
bool OrcaPrinterAgent::parse_files_space_reply(const std::string& payload, std::uint64_t& free_bytes)
{
    const nlohmann::json root = nlohmann::json::parse(payload, nullptr, false);
    if (root.is_discarded() || !root.is_object())
        return false;

    const auto it = root.find("free_bytes");
    if (it == root.end() || !it->is_number_integer())
        return false;

    if (it->is_number_unsigned()) {
        free_bytes = it->get<std::uint64_t>();
        return true;
    }

    const std::int64_t signed_free = it->get<std::int64_t>();
    if (signed_free < 0)
        return false;
    free_bytes = static_cast<std::uint64_t>(signed_free);
    return true;
}

// Standard (RFC 4648) base64 -> bytes. OrcaSonar sends StdEncoding (+ / alphabet, padded).
static std::string decode_base64_standard(const std::string& input)
{
    const std::size_t out_size = boost::beast::detail::base64::decoded_size(input.size());
    std::string       out(out_size, '\0');
    const auto        written = boost::beast::detail::base64::decode(out.data(), input.data(), input.size());
    out.resize(written.first);
    return out;
}

std::string OrcaPrinterAgent::parse_files_thumbnail_reply(const std::string& payload, const std::string& path)
{
    const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return {};
    const auto files_it = envelope.find("files");
    if (files_it == envelope.end() || !files_it->is_object())
        return {};
    const auto items_it = files_it->find("items");
    if (items_it == files_it->end() || !items_it->is_array())
        return {};
    for (const auto& item : *items_it) {
        if (!item.is_object())
            continue;
        const auto path_it = item.find("path");
        if (path_it == item.end() || !path_it->is_string() || path_it->get<std::string>() != path)
            continue;
        // A state (none/too_large/not_found/invalid_path/error) or a missing "data"
        // field means no image for this path; an empty image is a normal outcome.
        const auto data_it = item.find("data");
        if (data_it == item.end() || !data_it->is_string())
            return {};
        return decode_base64_standard(data_it->get<std::string>());
    }
    return {};
}

// Fetch one file's thumbnail over HTTP; the worker captures no `this`.
int OrcaPrinterAgent::get_printer_file_thumbnail(const std::string& dev_id, const std::string& path, PrinterFileThumbnailFn callback)
{
    std::string   origin;
    bool          use_ssl = false;
    std::string   ca_file;
    QueueOnMainFn queue;
    bool          live  = false;
    bool          cloud = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        live  = m_current_connection == LAN && m_lan_dev_id == dev_id;
        cloud = m_current_connection == CLOUD;
        queue = queue_on_main_fn;
        if (live) {
            use_ssl = m_lan_use_ssl;
            ca_file = m_lan_ca_file;
        }
    }
    // Outside state_mutex: the live session may be on the fallback port, where the file API is.
    if (live)
        origin = http_origin_from_lan_ws(live_lan_url());
    if (cloud) {
        // No inbound HTTP path to a cloud printer: fetch the thumbnail as an OPCP
        // files.thumbnails command and decode the inline base64 image from its reply.
        return send_files_request(
            dev_id, "thumbnails",
            nlohmann::json{{"root", "gcodes"}, {"paths", nlohmann::json::array({path})}, {"max_width", 64}, {"max_bytes", 40960}},
            [path, callback = std::move(callback)](int result, const std::string& payload) mutable {
                if (!callback)
                    return;
                if (result == BAMBU_NETWORK_SUCCESS)
                    callback(result, parse_files_thumbnail_reply(payload, path));
                else
                    callback(result, {});
            });
    }
    if (!live) {
        if (callback)
            callback(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    if (origin.empty()) {
        if (callback)
            callback(BAMBU_NETWORK_ERR_INVALID_HANDLE, {});
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    std::thread([path, origin, use_ssl, ca_file, queue, callback = std::move(callback)]() mutable {
        std::string image;
        int         result = BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;

        std::string url = origin + "/files/thumbnail?root=gcodes&path=" + Http::url_encode(path);
        auto              http = Http::get(url);
        http.tls_verify(use_ssl);
        if (!ca_file.empty())
            http.ca_file(ca_file);
        http.timeout_connect(5)
            .timeout_max(15)
            .on_complete([&](std::string b, unsigned status) {
                if (status == 200) {
                    image = std::move(b);
                }
                result = BAMBU_NETWORK_SUCCESS;
            })
            .on_error([&](std::string, std::string err, unsigned status) {
                if (status == 404) {
                    result = BAMBU_NETWORK_SUCCESS;
                    return;
                }
                BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: thumbnail fetch failed status=" << status << " err=" << err;
            })
            .perform_sync();

        if (!callback)
            return;
        if (queue)
            queue([callback, result, image = std::move(image)]() mutable { callback(result, std::move(image)); });
        else
            callback(result, std::move(image));
    }).detach();

    return BAMBU_NETWORK_SUCCESS;
}

// Delete one G-code file over the LAN MQTT files.delete command.
int OrcaPrinterAgent::delete_printer_file(const std::string& dev_id, const std::string& path, PrinterFileDeleteFn callback)
{
    return send_files_request(dev_id, "delete", nlohmann::json{{"root", "gcodes"}, {"path", path}},
                              [callback = std::move(callback)](int result, const std::string&) mutable {
                                  if (callback)
                                      callback(result);
                              });
}

// Fetch one file's metadata (print time and filament usage) over the LAN MQTT
// files.metadata command.
int OrcaPrinterAgent::get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback)
{
    return send_files_request(
        dev_id, "metadata", nlohmann::json{{"root", "gcodes"}, {"path", path}},
        [callback = std::move(callback)](int result, const std::string& payload) mutable {
            if (!callback)
                return;
            callback(result, result == BAMBU_NETWORK_SUCCESS ? parse_files_metadata_reply(payload) : PrinterFileMetadata{});
        });
}

// Upload the sliced G-code, then start it: the LAN "print now" path.
int OrcaPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    const int upload_rc = start_send_gcode_to_sdcard(params, update_fn, cancel_fn, nullptr);
    if (upload_rc != BAMBU_NETWORK_SUCCESS)
        return upload_rc;

    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    return start_sdcard_print(params, update_fn, cancel_fn);
}

// Serialize PrintParams::ams_mapping2 (the dialog's mapping_v1_json, one entry per logical
// filament in preset order) into the print.gcode_file `filament_mapping` array. The array
// position becomes `filament_index`; {255,255} (unmatched/unused) is dropped. Returns an
// empty array when nothing usable remains so the caller can omit the field entirely.
nlohmann::json OrcaPrinterAgent::build_filament_mapping(const std::string& ams_mapping2)
{
    nlohmann::json mapping = nlohmann::json::array();
    if (ams_mapping2.empty())
        return mapping;

    const nlohmann::json parsed = nlohmann::json::parse(ams_mapping2, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_array()) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: ams_mapping2 is not a JSON array; not sending filament_mapping";
        return mapping;
    }

    for (std::size_t i = 0; i < parsed.size(); ++i) {
        const nlohmann::json& entry = parsed[i];
        if (!entry.is_object())
            continue;
        const auto ams_id_it  = entry.find("ams_id");
        const auto slot_id_it = entry.find("slot_id");
        if (ams_id_it == entry.end() || slot_id_it == entry.end())
            continue;
        if (!ams_id_it->is_number_integer() || !slot_id_it->is_number_integer())
            continue;

        const int ams_id  = ams_id_it->get<int>();
        const int slot_id = slot_id_it->get<int>();
        if (ams_id == 255 && slot_id == 255)
            continue;

        mapping.push_back({{"filament_index", static_cast<int>(i)}, {"ams_id", ams_id}, {"slot_id", slot_id}});
    }
    return mapping;
}

// Pure builder for the print.gcode_file payload: the base command plus, only
// when non-empty, the filament_mapping array. An empty mapping leaves the
// payload byte-identical to today's unmapped command.
nlohmann::json OrcaPrinterAgent::build_gcode_file_payload(const std::string& sequence_id,
                                                          const std::string& target,
                                                          const nlohmann::json& filament_mapping)
{
    nlohmann::json j;
    j["print"]["command"]     = "gcode_file";
    j["print"]["sequence_id"] = sequence_id;
    j["print"]["param"]       = target;
    if (filament_mapping.is_array() && !filament_mapping.empty())
        j["print"]["filament_mapping"] = filament_mapping;
    return j;
}

bool OrcaPrinterAgent::wait_for_lan_session(const std::string& dev_id, std::chrono::seconds limit, OnUpdateStatusFn update_fn,
                                            WasCancelledFn cancel_fn)
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    bool       reported = false;
    for (;;) {
        std::shared_ptr<OrcaMqttConnection> conn;
        {
            std::lock_guard<std::mutex> l(state_mutex);
            if (m_lan_dev_id != dev_id)
                return false;
            conn = lan_mqtt_connection;
        }
        if (!conn || !conn->is_running())
            return false;
        // Connected is enough: send_request holds the start until the report subscription is granted.
        if (conn->is_connected())
            return true;
        if ((cancel_fn && cancel_fn()) || std::chrono::steady_clock::now() >= deadline)
            return false;
        conn->retry_now(); // skip the rest of a reconnect backoff
        if (!reported && update_fn) {
            update_fn(PrintingStageWaitPrinter, 0, "Waiting for the printer connection...");
            reported = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

// Start a file that already lives on the printer by publishing the canonical
// OPCP print.gcode_file command to device/<dev_id>/request. The acknowledgement
// and lifecycle progress arrive asynchronously as print.push_status on the
// report topic, which the GUI already consumes.
int OrcaPrinterAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    if (params.dev_id.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: start_sdcard_print rejected missing dev_id";
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    // dst_file, when set, names a file already on the printer (print-from-SD flow);
    // otherwise start what start_send_gcode_to_sdcard just uploaded to `gcodes`.
    // Keep the gcodes-relative path with subfolders preserved, minus a leading '/'.
    std::string target = params.dst_file.empty() ? remote_gcode_name(params) : params.dst_file;
    if (!target.empty() && target.front() == '/')
        target.erase(target.begin());

    // Per-print mapping. A mapped print is refused when the connector did not
    // advertise filament_mapping: the GUI send gates make this visible first, and
    // this is the defensive gate for callers that bypass them (calibration,
    // plugin). Never start a mapped print with the map silently dropped.
    const nlohmann::json filament_mapping = build_filament_mapping(params.ams_mapping2);
    if (!filament_mapping.empty()) {
        if (!supports_feature(params.dev_id, "filament_mapping")) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing mapped print, connector does not advertise filament_mapping";
            return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        }
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: start_sdcard_print emitting filament_mapping entries=" << filament_mapping.size();
    }

    nlohmann::json j = build_gcode_file_payload(next_command_sequence_id(), target, filament_mapping);

    if (update_fn)
        update_fn(PrintingStageSending, 0, "Starting print...");

    const bool is_lan = params.connection_type == "lan";
    // A long upload over a slow link can starve the LAN session's pings, so it may
    // be reconnecting when the upload ends. Wait for it: a start that was never
    // queued was never sent, so this cannot start the job twice. 30 s covers an
    // attempt in progress (10 s), the 1 s gap retry_now keeps and one more attempt.
    if (is_lan && !wait_for_lan_session(params.dev_id, std::chrono::seconds(30), update_fn, cancel_fn)) {
        if (cancel_fn && cancel_fn())
            return BAMBU_NETWORK_ERR_CANCELED;
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: LAN session not back in time to start " << target;
    }
    const int rc      = route_send(is_lan, params.dev_id, j.dump());
    if (rc != BAMBU_NETWORK_SUCCESS) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: start_sdcard_print publish failed rc=" << rc << " dev_id=" << params.dev_id
                                   << " param=" << target;
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, "Print started");
    return BAMBU_NETWORK_SUCCESS;
}

// ============================================================================
// Callback Registration
// ============================================================================

int OrcaPrinterAgent::set_on_ssdp_msg_fn(OnMsgArrivedFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_ssdp_msg_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_printer_connected_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_on_subscribe_failure_fn(GetSubscribeFailureFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_subscribe_failure_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_on_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_message_fn = fn;
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_on_message_fn: callback=" << (fn ? "set" : "clear");
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_on_user_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_user_message_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_on_local_connect_fn(OnLocalConnectedFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_local_connect_fn = fn;
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_on_local_connect_fn: callback=" << (fn ? "set" : "clear");
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_on_local_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_local_message_fn = fn;
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_on_local_message_fn: callback=" << (fn ? "set" : "clear");
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_on_relay_error_fn(OnRelayErrorFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    on_relay_error_fn = fn;
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent::set_on_relay_error_fn: callback=" << (fn ? "set" : "clear");
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::set_queue_on_main_fn(QueueOnMainFn fn)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    queue_on_main_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

CameraStreamMode OrcaPrinterAgent::get_camera_stream_mode() const
{
    std::lock_guard<std::mutex> lock(state_mutex);
    if (m_current_connection == CLOUD)
        return CameraStreamMode::webrtc;
    return m_camera_stream_mode;
}

std::string OrcaPrinterAgent::get_camera_url() const
{
    std::lock_guard<std::mutex> lock(state_mutex);
    if (m_current_connection != LAN)
        return {};
    return m_camera_url;
}

bool OrcaPrinterAgent::get_camera_orientation(bool& flip_horizontal, bool& flip_vertical, int& rotation) const
{
    std::lock_guard<std::mutex> lock(state_mutex);
    if (m_current_connection != LAN || !m_camera_orientation_known)
        return false;
    flip_horizontal = m_camera_flip_horizontal;
    flip_vertical   = m_camera_flip_vertical;
    rotation        = m_camera_rotation;
    return true;
}

} // namespace Slic3r
