#include "OrcaPrinterAgent.hpp"

#include "CloudPrinterConnection.hpp"
#include "ICloudServiceAgent.hpp"
#include "IPrinterAgent.hpp"
#include "Http.hpp"
#include "IPrinterFileOperations.hpp"
#include "NetworkAgentFactory.hpp"
#include "OrcaCloudServiceAgent.hpp"
#include "OPCPCommands.hpp"
#include "OrcaCloudPrintError.hpp"
#include "OrcaMqttConnection.hpp"
#include "PayloadLogRedaction.hpp"
#include "PrinterAgentErrors.hpp"
#include "PrinterCommLogger.hpp"
#include "PrinterSequenceIds.hpp"
#include "bambu_networking.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/case_conv.hpp>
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
#include <boost/system/error_code.hpp>

#include <exception>
#include <functional>
#include <iterator>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <charconv>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <system_error>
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
    // The manifest flags that gate commands (OPCP 04, Command gating), false until a manifest says true.
    bool fms              = false; // support_fms
    bool filament_slots   = false; // support_filament_slots
    bool filament_mapping = false; // support_filament_mapping
    bool remote_dry       = false; // support_remote_dry
    bool air_purification = false; // support_air_purification, 1 or more
    bool tool_select      = false; // support_tool_select
    bool files_batch      = false; // support_files_batch
    bool history_delete   = false; // support_print_history_delete
    bool nozzle_rack_control = false; // support_nozzle_rack_control
    // The flags that offer a print's own options, each calibration at its level 0 to 2 (OPCP 07, Job options).
    bool timelapse                 = false; // support_timelapse
    int  bed_leveling              = 0;     // support_bed_leveling
    int  pa_calibration            = 0;     // support_pa_calibration
    int  nozzle_offset_calibration = 0;     // support_nozzle_offset_calibration
    bool pa_profile_mode           = false; // support_pa_profile_mode
    bool external_change_assist    = false; // support_external_change_assist
    bool filament_setting_while_printing = false; // support_filament_setting_while_printing
    bool filament_32_colors        = false; // support_filament_32_colors
    // Whether a usable get_capabilities reply was received.
    bool manifest_seen = false;
    // The units and tools the manifest's topology describes, by ams_id and tool index (OPCP 06,
    // Topology). Tools are checked only when the topology lists them, since tools[] is optional.
    std::set<int>                units;
    std::optional<std::set<int>> tools;
};

// A printer's manifest requests.
struct ManifestWatch
{
    std::optional<std::chrono::steady_clock::time_point> requested_at; // set while a request is in flight
    // The units and tools status named that the manifest did not describe, for which a request
    // already went out: a printer that never describes one is asked once, not on every report. A
    // manifest that describes one takes it off.
    std::set<int> asked_units;
    std::set<int> asked_tools;
};

std::mutex g_capabilities_mutex;
std::unordered_map<std::string, OrcaDeviceCapabilities> g_capabilities;
std::unordered_map<std::string, ManifestWatch>          g_manifest_watch; // guarded by g_capabilities_mutex

// Reads one printer's capabilities in place under the lock: the GUI asks several times a second.
template<typename Read> auto read_capabilities(const std::string& dev_id, Read&& read)
{
    static const OrcaDeviceCapabilities none;
    std::lock_guard<std::mutex>         lock(g_capabilities_mutex);
    const auto                          it = g_capabilities.find(dev_id);
    return read(it == g_capabilities.end() ? none : it->second);
}

// The commands a manifest gates (OPCP 05, Summary), and print.select_extruder, which goes only to
// a printer whose manifest says support_tool_select (OPCP 05, print.select_extruder). Every other
// command goes without a gate, and a printer refuses one it does not implement. The timelapse storage check is gated in the device
// layer, which also sees support_timelapse in status.
bool command_supported(const OrcaDeviceCapabilities& capabilities, const std::string& command)
{
    static const std::set<std::string> fms_commands = {
        "print.ams_change_filament",
        "print.ams_control",
        "print.ams_user_setting",
        "print.ams_get_rfid",
        "print.auto_stop_ams_dry",
    };
    if (fms_commands.count(command) != 0)
        return capabilities.fms;
    if (command == "print.ams_filament_setting")
        return capabilities.filament_slots;
    if (command == "print.ams_filament_drying")
        return capabilities.remote_dry;
    if (command == "print.close_air_filt")
        return capabilities.air_purification;
    if (command == "print.select_extruder")
        return capabilities.tool_select;
    if (command == "info.delete_print_history")
        return capabilities.history_delete;
    if (command == "print.nozzle_rack_move" || command == "print.nozzle_rack_read" || command == "print.nozzle_rack_confirm")
        return capabilities.nozzle_rack_control;
    // OPCP defines no system.get_access_code: the access code is the user-supplied MQTT password.
    if (command == "system.get_access_code")
        return false;
    return true;
}

// A stored name from the project's name, or else the local file's, ending in `ending`. A printer may
// refuse to start a name with whitespace, ';', '#', '*' or '\' (OPCP 07, The gcodes root), and '/' would
// make a folder, so each becomes '_'. Must be a pure function of params, so that an upload and its start
// agree.
std::string stored_name(const PrintParams& params, const std::string& local_path, const char* ending)
{
    std::string name = params.project_name.empty() ? fs::path(local_path).filename().string() :
                                                     fs::path(params.project_name).filename().string();
    for (const char* known : {".gcode.3mf", ".3mf", ".gcode"})
        if (boost::iends_with(name, known)) {
            name.erase(name.size() - std::strlen(known));
            break;
        }

    std::replace_if(
        name.begin(), name.end(),
        [](unsigned char c) { return std::isspace(c) != 0 || c == ';' || c == '#' || c == '*' || c == '/' || c == '\\'; }, '_');

    if (name.empty())
        name = "orca_print";
    return name + ending;
}

// The local file a job uploads: the sliced project the print dialog exported for the plate, which
// the printer and the Cloud store as a `.gcode.3mf`, or a plain G-code such as the connectivity
// check's (OPCP 07, File types). params.dst_file names a file already on the printer instead.
std::string resolve_local_job_path(const PrintParams& params) { return params.dst_file.empty() ? params.filename : params.dst_file; }

bool is_project_file(const std::string& path) { return boost::iends_with(path, ".3mf"); }

// The name a job is stored as, which its start names: `<name>.gcode.3mf` for a sliced project,
// `<name>.gcode` for plain G-code.
std::string remote_job_name(const PrintParams& params)
{
    const std::string local_path = resolve_local_job_path(params);
    return stored_name(params, local_path, is_project_file(local_path) ? ".gcode.3mf" : ".gcode");
}

// The http origin of the printer's file transfers, derived from the live LAN MQTT session
// URL ("ws://host:port/mqtt" -> "http://host:port").
std::string http_origin_from_lan_ws(const std::string& ws_url)
{
    if (ws_url.empty())
        return {};
    std::string s = ws_url;
    if (boost::istarts_with(s, "ws://"))
        s = "http://" + s.substr(5);
    const auto scheme = s.find("://");
    if (scheme != std::string::npos) {
        if (const auto slash = s.find('/', scheme + 3); slash != std::string::npos)
            s.erase(slash);
    }
    return s;
}

// Number for a request this agent numbers itself, such as print.gcode_file. These draw from the same
// process-wide counter as every other command, so the number stays in the 20000-29999 band by which
// this app knows the replies to its own; the Cloud relay drops a sequence_id that is not 1-16 digits.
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

// The OPCP device type: what the SSDP search asks for, and the type a Printer's USN names
// (OPCP 01, SSDP search).
constexpr const char* OPCP_DEVICE_TYPE = "urn:orcaslicer-org:device:orcasonar";

std::string trim_ascii(const std::string& value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

// The trimmed value of an SSDP datagram's header `name`, matched without case on LF or CRLF
// lines. The first occurrence wins, and an empty value counts as absent.
bool ssdp_header(const std::string& datagram, const std::string& name, std::string& value)
{
    std::size_t line_start = 0;
    while (line_start < datagram.size()) {
        const std::size_t line_end = datagram.find('\n', line_start);
        const std::string line = datagram.substr(line_start, line_end == std::string::npos ? std::string::npos : line_end - line_start);
        line_start             = line_end == std::string::npos ? datagram.size() : line_end + 1;

        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || !boost::iequals(trim_ascii(line.substr(0, colon)), name))
            continue;
        value = trim_ascii(line.substr(colon + 1));
        return !value.empty();
    }
    return false;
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
    // One SSDP datagram (M-SEARCH reply or ssdp:alive NOTIFY): if it names an OPCP printer,
    // emit its machine JSON once per seen_ids.
    bool handle_datagram(const std::string& datagram, const std::string& sender_ip,
                         std::set<std::string>& seen_ids)
    {
        nlohmann::json machine;
        if (!parse_ssdp_answer(datagram, sender_ip, machine))
            return false;
        if (!seen_ids.insert(machine["dev_id"].get<std::string>()).second || !m_emit)
            return false;
        m_emit(machine.dump());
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

            const std::string search_request = build_ssdp_search();
            const auto        multicast      = asio::ip::make_address_v4("239.255.255.250");
            socket.send_to(asio::buffer(search_request), udp::endpoint(multicast, 1900));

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

        // Announcements repeat; report the same printer from them at most once a minute.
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
                        if (ssdp_header(datagram, "NTS", nts) && boost::iequals(nts, "ssdp:alive") &&
                            ssdp_header(datagram, "LOCATION", location)) {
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

std::string OrcaPrinterAgent::build_ssdp_search()
{
    return std::string("M-SEARCH * HTTP/1.1\r\n"
                       "HOST: 239.255.255.250:1900\r\n"
                       "MAN: \"ssdp:discover\"\r\n"
                       "MX: 2\r\n"
                       "ST: ") +
           OPCP_DEVICE_TYPE + "\r\n\r\n";
}

bool OrcaPrinterAgent::parse_ssdp_answer(const std::string& datagram, const std::string& sender_ip, nlohmann::json& machine)
{
    std::string usn;
    std::string location;
    if (sender_ip.empty() || !ssdp_header(datagram, "USN", usn) || !ssdp_header(datagram, "LOCATION", location))
        return false;

    // USN is uuid:<device_id>::<device type>. Only the OPCP type names a printer: the search
    // asks for it, but an announcement, or a UPnP device that answers every search, carries
    // its own type.
    if (!boost::istarts_with(usn, "uuid:"))
        return false;
    const std::size_t id_end = usn.find("::", 5);
    if (id_end == std::string::npos || !boost::iequals(trim_ascii(usn.substr(id_end + 2)), OPCP_DEVICE_TYPE))
        return false;
    const std::string device_id = trim_ascii(usn.substr(5, id_end - 5));
    if (device_id.empty())
        return false;

    // Only LOCATION's port is used: its host is often an mDNS name, and the datagram's source
    // is where the printer answered from.
    const std::size_t scheme_end = location.find("://");
    if (scheme_end == std::string::npos)
        return false;
    const std::size_t authority_start = scheme_end + 3;
    const std::size_t authority_end   = location.find_first_of("/ ?#", authority_start);
    const std::string authority =
        location.substr(authority_start, authority_end == std::string::npos ? std::string::npos : authority_end - authority_start);
    std::string port = "8280";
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

    // The answer carries the name and model itself; a printer that gives none keeps the placeholder.
    std::string device_name;
    std::string model_id;
    if (!ssdp_header(datagram, "DEVICE-NAME.ORCASLICER.ORG", device_name))
        device_name = ORCASONAR_FALLBACK;
    if (!ssdp_header(datagram, "MODEL-ID.ORCASLICER.ORG", model_id))
        model_id = ORCASONAR_FALLBACK;

    machine                    = nlohmann::json::object();
    machine["dev_name"]        = device_name;
    machine["dev_id"]          = device_id;
    machine["dev_type"]        = model_id;
    machine["connection_name"] = device_id;
    machine["dev_ip"]          = sender_ip + ":" + port;
    machine["dev_signal"]      = "0";
    machine["connect_type"]    = "lan";
    machine["bind_state"]      = "free";
    machine["sec_link"]        = "secure";
    machine["ssdp_version"]    = "v1";
    return true;
}

// The replies to the files.* commands an agent sends (OPCP 07, File commands and transfers),
// matched by sequence_id. The threads that wait for them share it with the agent, so a wait
// never holds the agent, and the agent ends every wait at once when its session goes away.
class OrcaFileCommandReplies
{
public:
    // Registers a request's expected device and sequence before it is sent, so that even an
    // immediate reply finds it.
    void expect(const std::string& dev_id, const std::string& sequence_id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_replies[sequence_id] = Entry{dev_id, std::nullopt};
    }

    void forget(const std::string& sequence_id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_replies.erase(sequence_id);
    }

    // Hands the first reply matching both device and sequence to the request that waits for it;
    // false for an unmatched sequence, another device's report, or a duplicate.
    bool deliver(const std::string& dev_id, const std::string& sequence_id, const nlohmann::json& reply)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_replies.find(sequence_id);
        if (it == m_replies.end() || it->second.device_id != dev_id || it->second.reply.has_value())
            return false;
        it->second.reply = reply;
        m_changed.notify_all();
        return true;
    }

    // The reply to `sequence_id`, or nullopt when none came within `limit` or the wait was
    // abandoned. Either way the request is forgotten.
    std::optional<nlohmann::json> wait(const std::string& sequence_id, std::chrono::milliseconds limit)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_changed.wait_for(lock, limit, [&] {
            const auto it = m_replies.find(sequence_id);
            return it == m_replies.end() || it->second.reply.has_value();
        });
        const auto it = m_replies.find(sequence_id);
        if (it == m_replies.end())
            return std::nullopt;
        std::optional<nlohmann::json> reply = std::move(it->second.reply);
        m_replies.erase(it);
        return reply;
    }

    // Ends the waits for one printer's replies without one: the session they went out on is gone.
    void abandon(const std::string& dev_id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_replies.begin(); it != m_replies.end();)
            it = it->second.device_id == dev_id ? m_replies.erase(it) : std::next(it);
        m_changed.notify_all();
    }

    void abandon_all()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_replies.clear();
        m_changed.notify_all();
    }

private:
    struct Entry
    {
        std::string                   device_id;
        std::optional<nlohmann::json> reply;
    };

    std::mutex                                m_mutex;
    std::condition_variable                   m_changed;
    std::unordered_map<std::string, Entry>    m_replies;
};

// What comes on the account's session about the print jobs sent through the Cloud. Of one that a printer
// downloads: progress frames, then one reply, each a print.project_file with the sequence_id that storing
// the job returned (docs/HLSD/orca-printer-agent.md, A Cloud print). Of one that is started: the reply to
// the start. A frame can come before the Cloud has answered the request, and the Cloud repeats none, so a
// printer's frames are kept from before the request until its wait ends.
class OrcaCloudFetchFrames
{
public:
    struct Frame
    {
        std::optional<bool> stored;  // set by the reply
        int                 percent = 0;
        std::string         reason;
    };

    // Keeps a printer's frames for as long as it lives.
    class Watch
    {
    public:
        Watch(OrcaCloudFetchFrames& frames, std::string dev_id) : m_frames(frames), m_dev_id(std::move(dev_id))
        {
            std::lock_guard<std::mutex> lock(m_frames.m_mutex);
            ++m_frames.m_watched[m_dev_id].watches;
        }
        ~Watch()
        {
            std::lock_guard<std::mutex> lock(m_frames.m_mutex);
            if (const auto it = m_frames.m_watched.find(m_dev_id); --it->second.watches == 0)
                m_frames.m_watched.erase(it);
        }
        Watch(const Watch&)            = delete;
        Watch& operator=(const Watch&) = delete;

        // The next frame of the job `sequence_id`, or nullopt when none came within `limit`.
        std::optional<Frame> next(const std::string& sequence_id, std::chrono::milliseconds limit)
        {
            std::unique_lock<std::mutex> lock(m_frames.m_mutex);
            auto&                        jobs = m_frames.m_watched[m_dev_id].jobs;
            if (!m_frames.m_changed.wait_for(lock, limit, [&] { return jobs.count(sequence_id) != 0; }))
                return std::nullopt;
            Frame frame = std::move(jobs[sequence_id]);
            jobs.erase(sequence_id);
            return frame;
        }

    private:
        OrcaCloudFetchFrames& m_frames;
        std::string           m_dev_id;
    };

    // Takes a print message of `dev_id`. Only a job's latest frame is kept, and its reply is the last.
    void deliver(const std::string& dev_id, const nlohmann::json& print)
    {
        const auto command_it = print.find("command");
        if (command_it == print.end() || (*command_it != "project_file" && *command_it != "gcode_file"))
            return;
        const auto sequence_it = print.find("sequence_id");
        if (sequence_it == print.end() || !sequence_it->is_string())
            return;
        Frame frame;
        if (const auto result_it = print.find("result"); result_it != print.end())
            frame.stored = result_it->is_number_integer() ? *result_it == 0 : result_it->is_string() && *result_it == "success";
        if (const auto percent_it = print.find("percent"); percent_it != print.end() && percent_it->is_number_integer())
            frame.percent = std::clamp(percent_it->get<int>(), 0, 100);
        if (const auto reason_it = print.find("reason"); reason_it != print.end() && reason_it->is_string())
            frame.reason = reason_it->get<std::string>();
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto                  it = m_watched.find(dev_id);
        if (it == m_watched.end())
            return;
        it->second.jobs[sequence_it->get<std::string>()] = std::move(frame);
        m_changed.notify_all();
    }

private:
    struct Printer
    {
        int                                    watches = 0;
        std::unordered_map<std::string, Frame> jobs; // by sequence_id
    };

    std::mutex                               m_mutex;
    std::condition_variable                  m_changed;
    std::unordered_map<std::string, Printer> m_watched; // by device id
};

OrcaPrinterAgent::OrcaPrinterAgent(std::string log_dir)
    : log_dir(std::move(log_dir))
    , m_file_replies(std::make_shared<OrcaFileCommandReplies>())
    , m_cloud_fetches(std::make_unique<OrcaCloudFetchFrames>())
{}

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
    m_file_replies->abandon_all();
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

namespace {

// Reads a get_capabilities reply into `capabilities`. A reply with result 0 is usable; a failed one
// advertises nothing (OPCP 04, Manifest lifetime). Only JSON booleans count as flags, so an absent or
// null flag leaves its gate shut.
bool read_usable_manifest(const nlohmann::json& info, OrcaDeviceCapabilities& capabilities)
{
    if (!OPCP::reply_succeeded(info))
        return false;

    capabilities               = OrcaDeviceCapabilities{};
    capabilities.manifest_seen = true;
    auto read_bool = [](const nlohmann::json& object, const char* key, bool& output) {
        const auto it = object.find(key);
        if (it != object.end() && it->is_boolean())
            output = it->get<bool>();
    };
    const auto caps_it  = info.find("capabilities");
    const bool has_caps = caps_it != info.end() && caps_it->is_object();
    if (has_caps) {
        if (const auto flags_it = caps_it->find("flags"); flags_it != caps_it->end() && flags_it->is_object()) {
            read_bool(*flags_it, "support_fms", capabilities.fms);
            read_bool(*flags_it, "support_filament_slots", capabilities.filament_slots);
            read_bool(*flags_it, "support_filament_mapping", capabilities.filament_mapping);
            read_bool(*flags_it, "support_remote_dry", capabilities.remote_dry);
            // A level flag is 0 to 2, and an older manifest's true is level 1.
            auto read_level = [&flags_it](const char* key) {
                const auto it = flags_it->find(key);
                if (it == flags_it->end())
                    return 0;
                return it->is_number_integer() ? std::clamp(it->get<int>(), 0, 2) : it->is_boolean() && it->get<bool>() ? 1 : 0;
            };
            // Purification at 1 filters inside, at 2 also outside.
            capabilities.air_purification          = read_level("support_air_purification") >= 1;
            read_bool(*flags_it, "support_timelapse", capabilities.timelapse);
            capabilities.bed_leveling              = read_level("support_bed_leveling");
            capabilities.pa_calibration            = read_level("support_pa_calibration");
            capabilities.nozzle_offset_calibration = read_level("support_nozzle_offset_calibration");
            read_bool(*flags_it, "support_pa_profile_mode", capabilities.pa_profile_mode);
            read_bool(*flags_it, "support_external_change_assist", capabilities.external_change_assist);
            read_bool(*flags_it, "support_filament_setting_while_printing", capabilities.filament_setting_while_printing);
            read_bool(*flags_it, "support_filament_32_colors", capabilities.filament_32_colors);
            read_bool(*flags_it, "support_tool_select", capabilities.tool_select);
            read_bool(*flags_it, "support_files_batch", capabilities.files_batch);
            read_bool(*flags_it, "support_print_history_delete", capabilities.history_delete);
            read_bool(*flags_it, "support_nozzle_rack_control", capabilities.nozzle_rack_control);
        }
        if (const auto topology_it = caps_it->find("topology"); topology_it != caps_it->end() && topology_it->is_object()) {
            if (const auto units_it = topology_it->find("material_units"); units_it != topology_it->end() && units_it->is_array())
                for (const nlohmann::json& unit : *units_it)
                    if (const auto id_it = unit.find("ams_id"); id_it != unit.end() && id_it->is_number_integer())
                        capabilities.units.insert(id_it->get<int>());
            if (const auto tools_it = topology_it->find("tools"); tools_it != topology_it->end() && tools_it->is_array()) {
                capabilities.tools.emplace();
                for (const nlohmann::json& tool : *tools_it)
                    if (const auto id_it = tool.find("id"); id_it != tool.end())
                        if (const int index = OPCP::tool_index(*id_it); index >= 0)
                            capabilities.tools->insert(index);
            }
        }
    }
    return true;
}

// The units in ams.ams[] and the tools in device.extruder.info[] a status report names that the
// manifest's topology does not describe (OPCP 06, Topology changes); tools only when the topology
// lists them. A report names only the parts it carries.
void find_undescribed_parts(const nlohmann::json& print, const OrcaDeviceCapabilities& capabilities, std::set<int>& units,
                            std::set<int>& tools)
{
    if (const auto ams_it = print.find("ams"); ams_it != print.end())
        if (const auto list_it = ams_it->find("ams"); list_it != ams_it->end() && list_it->is_array())
            for (const nlohmann::json& unit : *list_it)
                if (const auto id_it = unit.find("id"); id_it != unit.end() && id_it->is_string()) {
                    const std::string id     = id_it->get<std::string>();
                    int               ams_id = -1;
                    std::from_chars(id.data(), id.data() + id.size(), ams_id);
                    if (ams_id >= 0 && capabilities.units.count(ams_id) == 0)
                        units.insert(ams_id);
                }
    if (!capabilities.tools)
        return;
    if (const auto device_it = print.find("device"); device_it != print.end())
        if (const auto extruder_it = device_it->find("extruder"); extruder_it != device_it->end())
            if (const auto info_it = extruder_it->find("info"); info_it != extruder_it->end() && info_it->is_array())
                for (const nlohmann::json& tool : *info_it)
                    if (const auto id_it = tool.find("id"); id_it != tool.end() && id_it->is_number_integer() &&
                                                            capabilities.tools->count(id_it->get<int>()) == 0)
                        tools.insert(id_it->get<int>());
}

} // namespace

// The agent keeps each printer's manifest current (OPCP 04, Manifest lifetime). It reads every inbound
// report: every usable get_capabilities replaces the printer's capabilities, a reply or a manifest the
// printer pushed because something in it changed. A push_status calls for a request while no usable
// manifest is held, and once for each unit or tool it names that the held topology does not describe.
// One request is in flight at a time: another goes only after a usable reply, or once the 10 s a
// printer has to reply have passed (OPCP 03, Ordering and timeouts), since a request goes at most once
// and its reply can be lost. A failed reply waits out the same 10 s, so a printer that cannot build its
// manifest yet is asked again at that pace rather than on every report.
bool OrcaPrinterAgent::observe_manifest(const std::string& dev_id, const nlohmann::json& envelope,
                                        std::chrono::steady_clock::time_point now)
{
    if (!envelope.is_object())
        return false;

    std::lock_guard<std::mutex> lock(g_capabilities_mutex);
    ManifestWatch& watch = g_manifest_watch[dev_id];

    const auto info_it = envelope.find("info");
    if (info_it != envelope.end() && info_it->is_object() && info_it->value("command", "") == "get_capabilities") {
        OrcaDeviceCapabilities capabilities;
        if (!read_usable_manifest(*info_it, capabilities)) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: get_capabilities reply is not a usable manifest dev_id=" << dev_id;
            return false;
        }
        // A usable reply echoes its request's sequence_id and ends it; a manifest the printer pushes
        // carries none and leaves a request in flight waiting for its reply.
        if (info_it->contains("sequence_id"))
            watch.requested_at.reset();
        for (const int unit : capabilities.units)
            watch.asked_units.erase(unit);
        if (capabilities.tools)
            for (const int tool : *capabilities.tools)
                watch.asked_tools.erase(tool);
        g_capabilities[dev_id] = std::move(capabilities);
        return false;
    }

    const auto print_it = envelope.find("print");
    if (print_it == envelope.end() || !print_it->is_object() || print_it->value("command", "") != "push_status")
        return false;

    std::set<int> units, tools;
    const auto    caps_it = g_capabilities.find(dev_id);
    const bool    usable  = caps_it != g_capabilities.end() && caps_it->second.manifest_seen;
    if (usable) {
        find_undescribed_parts(*print_it, caps_it->second, units, tools);
        const auto asked = [](const std::set<int>& named, const std::set<int>& asked_for) {
            return std::includes(asked_for.begin(), asked_for.end(), named.begin(), named.end());
        };
        if (asked(units, watch.asked_units) && asked(tools, watch.asked_tools))
            return false;
    }

    if (watch.requested_at && now - *watch.requested_at < std::chrono::seconds(10))
        return false;
    watch.requested_at = now;
    watch.asked_units.insert(units.begin(), units.end());
    watch.asked_tools.insert(tools.begin(), tools.end());
    return true;
}

void OrcaPrinterAgent::note_manifest_requested(const std::string& dev_id, std::chrono::steady_clock::time_point now)
{
    std::lock_guard<std::mutex> lock(g_capabilities_mutex);
    ManifestWatch& watch = g_manifest_watch[dev_id];
    watch.requested_at   = now;
}

void OrcaPrinterAgent::forget_device_capabilities(const std::string& dev_id)
{
    if (dev_id.empty())
        return;
    std::lock_guard<std::mutex> lock(g_capabilities_mutex);
    g_capabilities.erase(dev_id);
    g_manifest_watch.erase(dev_id);
}

namespace {

// `object[key]` when it is a string, else empty: a reply's fields are read without trusting their types.
std::string json_string(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// OPCP defines a files reply's `result` as an integer: 0 succeeds, any nonzero value rejects
// the request, and a missing or non-integer value is malformed.
enum class FilesReplyKind { success, rejection, invalid };

struct FilesReplyClassification
{
    FilesReplyKind kind = FilesReplyKind::invalid;
    int            code = 0;
};

FilesReplyClassification classify_files_reply(const nlohmann::json& reply)
{
    if (!reply.is_object())
        return {};
    const auto result_it = reply.find("result");
    if (result_it == reply.end() || !result_it->is_number_integer())
        return {};
    if (result_it->is_number_unsigned()) {
        const auto value = result_it->get<std::uint64_t>();
        if (value == 0)
            return {FilesReplyKind::success, 0};
        if (value > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
            return {FilesReplyKind::rejection, -1};
        return {FilesReplyKind::rejection, static_cast<int>(value)};
    }
    const auto value = result_it->get<std::int64_t>();
    if (value == 0)
        return {FilesReplyKind::success, 0};
    if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max())
        return {FilesReplyKind::rejection, -1};
    return {FilesReplyKind::rejection, static_cast<int>(value)};
}

// An OPCP err_code is an unsigned 32-bit catalogue code, independent of `result`.
bool read_uint32_field(const nlohmann::json& object, const char* key, std::uint32_t& out)
{
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer())
        return false;
    if (it->is_number_unsigned()) {
        const auto value = it->get<std::uint64_t>();
        if (value > std::numeric_limits<std::uint32_t>::max())
            return false;
        out = static_cast<std::uint32_t>(value);
        return true;
    }
    const auto value = it->get<std::int64_t>();
    if (value < 0 || value > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max()))
        return false;
    out = static_cast<std::uint32_t>(value);
    return true;
}

bool has_files_device_error(const nlohmann::json& reply)
{
    std::uint32_t code = 0;
    return read_uint32_field(reply, "err_code", code) && code != 0;
}

// The Cloud's own refusal of a command it did not pass to the printer, which it sends on
// the report topic when the session asked for relay replies. It echoes the command's
// namespace, command and sequence_id and adds relay_code; a printer's report never has it.
struct RelayErrorReply
{
    std::string    relay_code;
    std::string    command;     // "<namespace>.<command>", the form prepare_outgoing_request uses
    std::string    sequence_id;
    nlohmann::json body;        // the namespace's object
};

// Whether a printer's message can be placed as OPCP defines it: one known namespace (OPCP 03, Envelope),
// and in a status report a msg of 0 or 1, which says whether it is a full snapshot or a diff (OPCP 04,
// print.push_status). Any other report is dropped whole, since a client cannot tell which
// command it carries or what to merge it into. A message that is not a JSON object is left to the
// device layer, which repairs bad UTF-8 before it reads one.
bool readable_report(const nlohmann::json& envelope)
{
    if (!envelope.is_object())
        return true;
    static const std::array<const char*, 9> namespaces = {"pushing", "info", "print", "system", "camera",
                                                          "xcam",    "upgrade", "files", "event"};
    const auto count = std::count_if(namespaces.begin(), namespaces.end(),
                                     [&envelope](const char* name) { return envelope.contains(name); });
    if (count > 1)
        return false;
    const auto print_it = envelope.find("print");
    if (print_it == envelope.end() || !print_it->is_object() || json_string(*print_it, "command") != "push_status")
        return true;
    const auto msg_it = print_it->find("msg");
    return msg_it != print_it->end() && msg_it->is_number_integer() && (msg_it->get<int>() == 0 || msg_it->get<int>() == 1);
}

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
        reply.body        = namespace_body;
        return true;
    }
    return false;
}

} // namespace

void OrcaPrinterAgent::deliver_to_sink(const std::string& dev_id, const std::string& payload, bool local)
{
    // A relay reply comes from the Cloud, not from the printer: the printer never received the
    // command. Handing it to the device layer would mark an offline printer online on the next
    // parse_json, so it stops here, and the refusal is reported to the user instead.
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
            // A refused files.* command ends its wait as a refusal by the printer does.
            if (reply.command.rfind("files.", 0) == 0) {
                if (const auto result_it = reply.body.find("result"); result_it == reply.body.end() || !result_it->is_number_integer())
                    reply.body["result"] = -1;
                m_file_replies->deliver(dev_id, reply.sequence_id, reply.body);
            } else if (reply.command.rfind("print.", 0) == 0) {
                m_cloud_fetches->deliver(dev_id, reply.body);
            }
            // pushing.* is the Cloud's own liveness channel: its refusals need no notice. Nor does a
            // storage change, whose refusal the Storage tab tells with its reason, or the metadata it
            // reads for every card on screen.
            static const std::set<std::string> told_elsewhere = {"files.metadata", "files.move", "files.mkdir", "files.rmdir"};
            const bool report_to_user = reply.command.rfind("pushing.", 0) != 0 && told_elsewhere.count(reply.command) == 0;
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

    // Read once for the agent's own state: the camera and the manifest.
    const nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (!readable_report(envelope)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: dropping a report OPCP cannot place dev_id=" << dev_id
                                   << " payload=" << redact_diagnostic_text(payload);
        return;
    }

    // A files.* reply answers this agent's own storage command, and the device layer reads
    // nothing in that namespace. Only the first report matching the expected device and
    // sequence settles the pending request; others are ignored. A plain success or a
    // malformed reply is consumed here, while a rejection or a success carrying a device
    // err_code goes on to the GUI callback as a request diagnostic.
    if (const auto files_it = envelope.find("files"); files_it != envelope.end() && files_it->is_object()) {
        const nlohmann::json&          files            = *files_it;
        const std::string              sequence_id      = json_string(files, "sequence_id");
        const FilesReplyClassification classification   = classify_files_reply(files);
        const bool                     has_device_error = has_files_device_error(files);
        const bool                     accepted         = !sequence_id.empty() && m_file_replies->deliver(dev_id, sequence_id, files);
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: files." << json_string(files, "command") << " reply dev_id=" << dev_id
                                << " sequence_id=" << sequence_id << " result=" << files.value("result", nlohmann::json()).dump()
                                << " accepted=" << accepted;
        if (!accepted)
            return;
        const bool consumed = classification.kind == FilesReplyKind::invalid ||
                              (classification.kind == FilesReplyKind::success && !has_device_error);
        if (consumed) {
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_mqtt_raw(local ? "lan-mqtt" : "cloud-mqtt", dev_id, payload, true));
            return;
        }
    }

    if (!local)
        if (const auto print_it = envelope.find("print"); print_it != envelope.end() && print_it->is_object())
            m_cloud_fetches->deliver(dev_id, *print_it);

    parse_ipcam_info(dev_id, envelope);
    if (observe_manifest(dev_id, envelope)) {
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: requesting the manifest dev_id=" << dev_id;
        route_send(local, dev_id, build_get_capabilities(next_command_sequence_id()));
    }

    OnMessageFn fn;
    QueueOnMainFn q;
    {
        std::lock_guard<std::mutex> l(state_mutex);
        fn = local ? on_local_message_fn : on_message_fn;
        q  = queue_on_main_fn;
    }
    BOOST_LOG_TRIVIAL(info) << "Orca diagnostic: delivering " << (local ? "local" : "cloud") << " report payload dev_id=" << dev_id
                            << " payload=" << redact_diagnostic_text(payload)
                            << " callback=" << (fn ? "set" : "null") << " queue_on_main=" << (q ? "set" : "null");
    if (!fn) {
        BOOST_LOG_TRIVIAL(warning) << "Orca diagnostic: dropping " << (local ? "local" : "cloud") << " message because on_message_fn is not set"
                                   << " dev_id=" << dev_id;
        return;
    }
    if (q)
        q([fn, dev_id, payload] { fn(dev_id, payload); });
    else
        fn(dev_id, payload);
}

void OrcaPrinterAgent::dispatch_printer_connected(const std::string& dev_id)
{
    OnPrinterConnectedFn callback;
    QueueOnMainFn queue;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        callback = on_printer_connected_fn;
        queue    = queue_on_main_fn;
    }
    if (!callback)
        return;

    auto dispatch = [callback, dev_id] { callback(dev_id); };
    if (queue)
        queue(dispatch);
    else
        dispatch();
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

PrinterFileCapabilities OrcaPrinterAgent::file_capabilities(const std::string& /*dev_id*/) const
{
    // Orca implements every typed printer-file operation, including directory entries in listings.
    PrinterFileCapabilities capabilities;
    capabilities.list         = true;
    capabilities.thumbnail    = true;
    capabilities.read         = true;
    capabilities.remove       = true;
    capabilities.metadata     = true;
    capabilities.read_project = true;
    capabilities.move         = true;
    capabilities.mkdir        = true;
    capabilities.rmdir        = true;
    capabilities.directories  = true;
    return capabilities;
}

PrinterStorageActions OrcaPrinterAgent::storage_actions(const std::string& /*dev_id*/) const
{
    // start_sdcard_print() starts stored files, the OPCP info.get_print_history command is always
    // accepted, timelapse storage room/cleanup are part of the same protocol, and stored files stay
    // downloadable through the file API.
    PrinterStorageActions actions;
    actions.stored_print             = StoredPrintMode::StoredPath;
    actions.print_history            = true;
    actions.timelapse_space          = true;
    actions.allow_model_download     = true;
    actions.allow_all_listed_models  = false;
    actions.internal_storage_selector.clear();
    actions.placeholder_asset.clear();
    return actions;
}

bool OrcaPrinterAgent::supports_command(const std::string& dev_id, const std::string& command) const
{
    return read_capabilities(dev_id, [&command](const OrcaDeviceCapabilities& capabilities) {
        return command_supported(capabilities, command);
    });
}

bool OrcaPrinterAgent::supports_feature(const std::string& dev_id, const std::string& feature) const
{
    if (feature == "printer_files" || feature == "agent_sends_cloud_connect" ||
        feature == "whole_capability_manifest")
        return true;
    return read_capabilities(dev_id, [&feature](const OrcaDeviceCapabilities& capabilities) {
        if (feature == "fms")
            return capabilities.fms;
        if (feature == "filament_slots")
            return capabilities.filament_slots;
        if (feature == "support_filament_setting_inprinting")
            return capabilities.filament_setting_while_printing;
        if (feature == "support_filament_32_colors")
            return capabilities.filament_32_colors;
        if (feature == "filament_mapping")
            return capabilities.filament_mapping;
        if (feature == "files_batch")
            return capabilities.files_batch;
        if (feature == "print_history_delete")
            return capabilities.history_delete;
        return false;
    });
}

int OrcaPrinterAgent::prepare_outgoing_request(const std::string& dev_id, const std::string& payload,
                                               std::string& command, std::string& prepared) const
{
    command = "<unparsed>";
    prepared = payload;
    nlohmann::json envelope = nlohmann::json::parse(payload, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return BAMBU_NETWORK_SUCCESS;

    for (const char* namespace_name : {"pushing", "info", "print", "system", "camera", "xcam", "upgrade", "event", "files"}) {
        const auto namespace_it = envelope.find(namespace_name);
        if (namespace_it == envelope.end() || !namespace_it->is_object())
            continue;
        const auto command_it = namespace_it->find("command");
        if (command_it == namespace_it->end() || !command_it->is_string())
            continue;
        command = std::string(namespace_name) + "." + command_it->get<std::string>();
        break;
    }

    if (!supports_command(dev_id, command))
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;

    return BAMBU_NETWORK_SUCCESS;
}

// OPCP's print.ams_get_rfid names the slot by its pair (OPCP 06, Box control). A caller that
// passes a negative ams_id holds a flat tray index, which OPCP has no meaning for.
int OrcaPrinterAgent::command_ams_refresh_rfid(std::string dev_id, int ams_id, int tray_id, int sequence_id, bool lan_mode)
{
    if (ams_id < 0 || ams_id > 255 || tray_id < 0 || tray_id > 63) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing ams_get_rfid for ams_id=" << ams_id << " slot_id=" << tray_id;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    nlohmann::json j;
    j["print"]["command"]     = "ams_get_rfid";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    j["print"]["ams_id"]      = ams_id;
    j["print"]["slot_id"]     = tray_id;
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

// OPCP's print.home. A job allows homing X and Y only while it is paused, which is when the Device tab
// offers it; the printer refuses Z then (OPCP 05, print.home).
int OrcaPrinterAgent::command_go_home(std::string dev_id, bool is_printing, bool /*supports_mqtt_homing*/, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    j["print"]["command"]     = "home";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    j["print"]["axes"]        = is_printing ? "xy" : "xyz";
    return route_send(lan_mode, dev_id, j.dump());
}

// supports_mqtt_bed_ctrl is a Bambu fun-flags bit; every OPCP printer takes print.set_bed_temp.
int OrcaPrinterAgent::command_set_bed(std::string dev_id, int temp, bool /*supports_mqtt_bed_ctrl*/, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    j["print"]["command"]     = "set_bed_temp";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    j["print"]["temp"]        = temp;
    return route_send(lan_mode, dev_id, j.dump());
}

// The single-tool nozzle target, sent for tool 0.
int OrcaPrinterAgent::command_set_nozzle(std::string dev_id, int temp, int sequence_id, bool lan_mode)
{
    return route_send(lan_mode, dev_id, OPCP::print::set_nozzle_temp(sequence_id, 0, temp).dump());
}

int OrcaPrinterAgent::command_axis_control(std::string dev_id,
                                           std::string axis,
                                           double unit,
                                           double input_val,
                                           int /*speed*/,
                                           bool /*is_core_xy*/,
                                           bool /*supports_mqtt_axis_control*/,
                                           int sequence_id,
                                           bool lan_mode)
{
    std::transform(axis.begin(), axis.end(), axis.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    // OPCP's xyz_ctrl moves X, Y and Z; extruding is print.set_extrusion_length.
    if (axis != "X" && axis != "Y" && axis != "Z") {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: invalid axis control axis=" << axis;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    const double requested_distance = input_val * unit;
    if (!std::isfinite(requested_distance) || requested_distance == 0.0) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: invalid axis control distance input=" << input_val << " unit=" << unit;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    // dir is the sign of the move along the axis in G-code coordinates, which the printer applies as
    // given whatever its kinematics (OPCP 05, print.xyz_ctrl).
    const int direction = requested_distance > 0.0 ? 1 : -1;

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
// belongs to another one; for a bare host the session supplies the actual port of
// a matching printer, and it is never used as the host when it belongs to a
// different dev_id. OPCP has no LAN TLS, so the origin is plain http whatever
// scheme the address was typed with (OPCP 02, TLS).
bool OrcaPrinterAgent::resolve_upload_origin(const std::string& dev_ip, const std::string& session_dev_id,
                                             const std::string& session_url, const std::string& requested_dev_id,
                                             std::string& origin)
{
    const bool session_matches =
        !requested_dev_id.empty() && !session_url.empty() && session_dev_id == requested_dev_id;

    if (!dev_ip.empty()) {
        std::string host, port;
        bool        explicit_port = false;
        if (!parse_lan_endpoint(dev_ip, host, port, &explicit_port))
            return false;

        if (!explicit_port && session_matches) {
            std::string session_host, session_port;
            if (parse_lan_endpoint(http_origin_from_lan_ws(session_url), session_host, session_port) &&
                session_host == host && !session_port.empty())
                port = session_port;
        }

        origin = "http://" + host + ":" + port;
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

void OrcaPrinterAgent::parse_ipcam_info(const std::string& dev_id, const nlohmann::json& envelope)
{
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
        is_full_snapshot  = msg_it != print.end() && msg_it->is_number_integer() && msg_it->get<int>() == 0;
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
        if (const auto it = ipcam_it->find("flip_h"); it != ipcam_it->end() && it->is_boolean()) {
            flip_horizontal      = it->get<bool>();
            set_flip_horizontal  = true;
            orientation_reported = true;
        }
        if (const auto it = ipcam_it->find("flip_v"); it != ipcam_it->end() && it->is_boolean()) {
            flip_vertical        = it->get<bool>();
            set_flip_vertical    = true;
            orientation_reported = true;
        }
        if (const auto it = ipcam_it->find("rotation"); it != ipcam_it->end() && it->is_number_integer()) {
            rotation             = it->get<int>();
            set_rotation         = true;
            orientation_reported = true;
        }

        const auto streams_it = ipcam_it->find("streams");
        if (streams_it != ipcam_it->end() && streams_it->is_array()) {
            has_camera_update = true;
            for (const auto& stream : *streams_it) {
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

std::string OrcaPrinterAgent::lan_connection_target() const
{
    std::lock_guard<std::mutex> l(state_mutex);
    return m_lan_url;
}

std::string OrcaPrinterAgent::get_printer_web_url(const std::string& dev_id) const
{
    std::shared_ptr<ICloudServiceAgent> cloud_agent;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (m_current_connection == LAN) {
            if (m_lan_dev_id.empty() || dev_id != m_lan_dev_id)
                return {};
            std::string host, port;
            if (!parse_lan_endpoint(http_origin_from_lan_ws(m_lan_url), host, port))
                return {};
            return "http://" + host;
        }
        if (m_current_connection != CLOUD || dev_id.empty() || dev_id != selected_machine)
            return {};
        cloud_agent = m_cloud_agent;
    }
    // Outside the lock: the cloud agent owns the frontend base URL.
    auto* cloud = dynamic_cast<OrcaCloudServiceAgent*>(cloud_agent.get());
    if (!cloud)
        return {};
    const std::string base = cloud->get_cloud_base_url();
    if (base.empty())
        return {};
    // The cloud printer page is the printer's web interface in the cloud.
    return base + "/app/printers?printer=" + Http::url_encode(dev_id) + "&source=orcaslicer";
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
    // OPCP leaves the ids to the client; these are the ones its handshake shows, 20002 to 20004.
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
    note_manifest_requested(dev_id);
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

    // OPCP has no LAN TLS: the session is plain ws:// whatever scheme the address was typed
    // with (OPCP 02, TLS).
    OrcaMqttConnection::Config cfg;
    cfg.url               = "ws://" + host + ":" + port + "/mqtt";
    cfg.username          = params.username.empty() ? std::string("orcasonar") : params.username;
    cfg.password          = params.password;
    cfg.client_id         = make_lan_client_id(params.dev_id);
    cfg.keepalive_seconds = 60;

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
        m_lan_access_code   = normalize_access_code(params.password);
        m_camera_stream_mode = CameraStreamMode::none;
        m_camera_url.clear();
        m_camera_orientation_known = false;
        m_current_connection = LAN;
        lan_mqtt_connection  = std::make_shared<OrcaMqttConnection>();
        conn                 = lan_mqtt_connection.get();
    }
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
        m_lan_access_code.clear();
        if (m_current_connection == LAN) {
            m_current_connection = NONE;
            m_camera_stream_mode = CameraStreamMode::none;
            m_camera_url.clear();
            m_camera_orientation_known = false;
        }
        current_connection = m_current_connection;
    }
    forget_device_capabilities(prev_dev);
    // No reply to a files.* command can arrive on a session that is gone.
    m_file_replies->abandon(prev_dev);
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
    // Held for the whole send: a racing disconnect must not free the connection mid-publish,
    // and a LAN session belongs to exactly one printer. Publishing through it for another
    // dev_id would otherwise reach a different printer, so refuse that instead.
    // Only m_lan_dev_id is checked, not m_current_connection: switching printers disconnects
    // the previous LAN one, so a set id means the session is the live one.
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
    if (!previous.empty()) {
        cloud->del_subscribe({previous});
        m_file_replies->abandon(previous); // no reply of an unwatched printer arrives
    }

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
        dispatch_printer_connected(dev_id);
        on_connected(dev_id, conn, gen);
        return BAMBU_NETWORK_SUCCESS;
    }

    m_cloud_connect_thread = std::thread([this, cloud, dev_id, gen] {
        if (gen != m_cloud_generation.load())
            return; // superseded before we ran: do not raise a socket nobody owns

        if (cloud->configure_selected_printer_mqtt(dev_id, make_cloud_state_handler()) == BAMBU_NETWORK_SUCCESS &&
            gen == m_cloud_generation.load()) {
            dispatch_printer_connected(dev_id);
            on_connected(dev_id, cloud->get_mqtt_connection(), gen);
        }
    });
    return BAMBU_NETWORK_SUCCESS;
}

OrcaMqttConnection::StateHandler OrcaPrinterAgent::make_cloud_state_handler()
{
    return [this](bool connected, bool initial) {
        if (initial)
            return;
        const std::string selected = get_user_selected_machine();
        if (!connected) {
            forget_device_capabilities(selected);
            m_file_replies->abandon(selected);
            return;
        }
        auto*               cloud = get_orca_cloud_agent();
        OrcaMqttConnection* conn  = cloud ? cloud->get_mqtt_connection() : nullptr;
        if (conn && !selected.empty()) {
            dispatch_printer_connected(selected);
            on_connected(selected, conn, m_cloud_generation.load());
        }
    };
}

int OrcaPrinterAgent::unbind(std::string dev_id)
{
    forget_device_capabilities(dev_id);
    return BAMBU_NETWORK_SUCCESS;
}

// ============================================================================
// Agent Information
// ============================================================================
AgentInfo OrcaPrinterAgent::get_agent_info_static()
{ return AgentInfo{ORCA_PRINTER_AGENT_ID, "Orca", OrcaPrinterAgent_VERSION, "Orca Printing Communication Protocol Agent"}; }

// ============================================================================
// Print Job Operations
// ============================================================================

// How long a printer may take to download a job from the Cloud and store it: the 10 minutes a printer
// allows a download, with room for the Cloud and the store.
static constexpr std::chrono::minutes CLOUD_FETCH_TIMEOUT{16};
// How long a command waits for its reply: the 10 s a Printer has to answer (OPCP 03, Ordering and
// timeouts), with room for the network.
static constexpr std::chrono::seconds COMMAND_REPLY_TIMEOUT{15};

// Reports a refused Cloud print-job request through the job's own callback.
// PrintingStageERROR is also used by other agents with signed vendor codes, so the
// Cloud marks its payload and keeps the callback's `code` at zero; the full unsigned
// OPCP value travels in the marked text without narrowing it to int.
static void report_cloud_print_error(const OnUpdateStatusFn& update_fn, const CloudRequestError& error)
{
    if (!update_fn || (error.code == 0 && error.http_code == 0))
        return;
    update_fn(PrintingStageERROR, 0, OrcaCloudPrintError::encode(error.code, error.http_code, error.name));
}

// Puts the job on the printer through the Cloud, then starts it with the command a LAN print sends, so the
// plate, the filament mapping and the job options mean the same on both routes.
int OrcaPrinterAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn /*wait_fn*/)
{
    const int result = print_through_cloud(params, update_fn, cancel_fn);
    release_cloud_printer(params.dev_id);
    return result;
}

int OrcaPrinterAgent::print_through_cloud(PrintParams& params, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn)
{
    // A mapping the printer does not take would fail the start, so it is refused before the upload.
    await_cloud_manifest(params.dev_id, update_fn, cancel_fn);
    if (!build_filament_mapping(params.ams_mapping2).empty() && !supports_feature(params.dev_id, "filament_mapping")) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing mapped cloud print, the printer does not advertise filament_mapping";
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    if (const int result = store_through_cloud(params, update_fn, cancel_fn); result != BAMBU_NETWORK_SUCCESS)
        return result;

    // The user can select another printer during the upload, which forgets this one's manifest.
    await_cloud_manifest(params.dev_id, update_fn, cancel_fn);
    params.connection_type = "cloud";
    OrcaCloudFetchFrames::Watch frames(*m_cloud_fetches, params.dev_id);
    std::string                 sequence_id;
    const int                   result = start_stored_file(params, update_fn, cancel_fn, sequence_id);
    if (result != BAMBU_NETWORK_SUCCESS || get_user_selected_machine() == params.dev_id)
        return result;

    // The Device tab tells a refused start of the selected printer. Of any other printer only this job
    // hears, so it waits for the reply.
    const auto reply = frames.next(sequence_id, COMMAND_REPLY_TIMEOUT);
    if (reply && reply->stored && !*reply->stored) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: the start was refused dev_id=" << params.dev_id
                                   << " reason=" << redact_diagnostic_field(reply->reason);
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    }
    return BAMBU_NETWORK_SUCCESS;
}

// The agent keeps the manifest of the selected printer alone, so a job for another one asks for it.
void OrcaPrinterAgent::await_cloud_manifest(const std::string& dev_id, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn)
{
    const auto seen = [&dev_id] {
        return read_capabilities(dev_id, [](const OrcaDeviceCapabilities& capabilities) { return capabilities.manifest_seen; });
    };
    if (get_user_selected_machine() == dev_id || seen() || !watch_cloud_printer(dev_id, update_fn, cancel_fn))
        return;
    note_manifest_requested(dev_id);
    if (route_send(/*is_lan=*/false, dev_id, build_get_capabilities(next_command_sequence_id())) != BAMBU_NETWORK_SUCCESS)
        return;
    const auto deadline = std::chrono::steady_clock::now() + COMMAND_REPLY_TIMEOUT;
    while (!seen() && std::chrono::steady_clock::now() < deadline && !(cancel_fn && cancel_fn()))
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

void OrcaPrinterAgent::release_cloud_printer(const std::string& dev_id)
{
    if (get_user_selected_machine() == dev_id)
        return;
    if (auto* cloud = get_orca_cloud_agent())
        cloud->del_subscribe({dev_id});
    forget_device_capabilities(dev_id); // nothing keeps it current without a subscription
}

int OrcaPrinterAgent::store_through_cloud(const PrintParams& params, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn)
{
    const auto cancelled = [&cancel_fn] { return cancel_fn && cancel_fn(); };
    const auto update    = [&update_fn](int stage, int code, const char* info) {
        if (update_fn)
            update_fn(stage, code, info);
    };
    update(PrintingStageCreate, 0, "Preparing...");
    if (cancelled())
        return BAMBU_NETWORK_ERR_CANCELED;

    auto* cloud = get_orca_cloud_agent();
    if (!cloud || params.dev_id.empty())
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;

    const std::string         local_path = resolve_local_job_path(params);
    boost::system::error_code ec;
    if (!fs::is_regular_file(local_path, ec)) {
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: job file does not exist: " << local_path;
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }
    const std::uintmax_t file_size = fs::file_size(local_path, ec);

    // The printer's reply comes on the account's session, which must watch the printer before the Cloud
    // tells it to download: the Cloud repeats nothing.
    if (!watch_cloud_printer(params.dev_id, update_fn, cancel_fn)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no cloud session to send a job over dev_id=" << params.dev_id;
        return cancelled() ? BAMBU_NETWORK_ERR_CANCELED : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    }
    OrcaCloudFetchFrames::Watch frames(*m_cloud_fetches, params.dev_id);

    const std::string name   = remote_job_name(params);
    const StoredFile  before = read_stored_file(params.dev_id, name);
    if (cancelled())
        return BAMBU_NETWORK_ERR_CANCELED;

    update(PrintingStageUpload, 0, "Uploading...");
    std::string       job_id;
    CloudRequestError error;
    int result = cloud->upload_gcode_via_cloud(params.dev_id, local_path, name, &job_id, update_fn, cancel_fn, &error);
    if (result == BAMBU_NETWORK_SUCCESS && cancelled())
        return BAMBU_NETWORK_ERR_CANCELED;
    std::string sequence_id;
    if (result == BAMBU_NETWORK_SUCCESS)
        result = cloud->store_cloud_print_job(params.dev_id, job_id, name, &sequence_id, &error);
    if (result != BAMBU_NETWORK_SUCCESS) {
        report_cloud_print_error(update_fn, error);
        return result;
    }

    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: waiting for the printer to store " << name << " dev_id=" << params.dev_id
                            << " sequence_id=" << sequence_id;
    update(PrintingStageWaiting, 0, "");
    const auto started  = std::chrono::steady_clock::now();
    auto       heard_at = started;
    while (std::chrono::steady_clock::now() - started < CLOUD_FETCH_TIMEOUT) {
        if (cancelled())
            return BAMBU_NETWORK_ERR_CANCELED;
        // Selecting another printer ends the subscription that this job's reports come by.
        if (OrcaMqttConnection* conn = cloud->get_mqtt_connection())
            conn->subscribe(params.dev_id);
        if (const auto frame = frames.next(sequence_id, std::chrono::milliseconds(250))) {
            heard_at = std::chrono::steady_clock::now();
            if (!frame->stored) {
                update(PrintingStageWaiting, frame->percent, "");
                continue;
            }
            BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: the printer answered the download of " << name << " stored=" << *frame->stored
                                    << " reason=" << redact_diagnostic_field(frame->reason);
            if (*frame->stored)
                return BAMBU_NETWORK_SUCCESS;
            // The printer's own words, such as a full storage, go beside the message of the result.
            if (!frame->reason.empty())
                update(PrintingStageERROR, ORCA_NETWORK_ERR_CLOUD_FETCH_FAILED, frame->reason.c_str());
            return ORCA_NETWORK_ERR_CLOUD_FETCH_FAILED;
        }
        // The session can drop and miss the reply, so a printer that has gone quiet is asked for the file.
        if (before.known && std::chrono::steady_clock::now() - heard_at >= m_cloud_fetch_silence) {
            heard_at            = std::chrono::steady_clock::now();
            const StoredFile now = read_stored_file(params.dev_id, name);
            if (now.exists && now.size == file_size && (!before.exists || now.modified != before.modified)) {
                BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: the printer holds " << name << "; its reply was missed";
                return BAMBU_NETWORK_SUCCESS;
            }
        }
    }
    BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no reply to the download of " << name << " dev_id=" << params.dev_id;
    return ORCA_NETWORK_ERR_CLOUD_FETCH_TIMEOUT;
}

OrcaPrinterAgent::StoredFile OrcaPrinterAgent::read_stored_file(const std::string& dev_id, const std::string& name)
{
    StoredFile  file;
    std::string sequence_id;
    if (send_file_command(dev_id, /*is_lan=*/false, "metadata", {{"root", "gcodes"}, {"path", name}}, sequence_id) != BAMBU_NETWORK_SUCCESS)
        return file;
    const std::optional<nlohmann::json> answer = m_file_replies->wait(sequence_id, COMMAND_REPLY_TIMEOUT);
    if (!answer)
        return file;
    // A printer refuses the metadata of a file it does not hold with -19. Any other failure, and a refusal
    // by the Cloud, which carries a relay_code, says nothing of the file.
    const FilesReplyClassification reply = classify_files_reply(*answer);
    const bool missing = reply.kind == FilesReplyKind::rejection && reply.code == -19 && !answer->contains("relay_code");
    file.known = missing || reply.kind == FilesReplyKind::success;
    if (reply.kind != FilesReplyKind::success)
        return file;
    const auto size_it     = answer->find("size");
    const auto modified_it = answer->find("modified");
    file.exists   = true;
    file.size     = size_it != answer->end() && size_it->is_number_unsigned() ? size_it->get<std::uint64_t>() : 0;
    file.modified = modified_it != answer->end() && modified_it->is_number() ? modified_it->get<double>() : 0.;
    return file;
}

bool OrcaPrinterAgent::watch_cloud_printer(const std::string& dev_id, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn)
{
    auto* cloud = get_orca_cloud_agent();
    if (!cloud || !cloud->get_mqtt_connection())
        return false;
    // The session is opened when a Cloud printer is first selected; a job can be the first to need it.
    if (!cloud->get_mqtt_connection()->is_running())
        cloud->configure_selected_printer_mqtt(dev_id, make_cloud_state_handler());
    return wait_for_cloud_session(std::chrono::seconds(30), update_fn, cancel_fn) && cloud->get_mqtt_connection()->subscribe(dev_id);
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

// Where one file request goes: over HTTP to the printer's LAN session origin, or, for a printer selected
// through the Cloud, on the WebRTC connection to it.
struct OrcaFileApiTarget
{
    std::string base;        // LAN: "http://host:port"
    std::string access_code; // LAN: sent as X-Api-Key when set
    long        timeout_s = 15;
    std::string cloud_dev_id; // Cloud: the printer, empty on the LAN
    // Cloud only. Weak, so a request in flight never keeps the account's agent alive.
    std::weak_ptr<ICloudServiceAgent> cloud;
};

// The answer to one file API request. `status` is 0 when no answer arrived;
// `transport_error` then tells a request that failed on its way (true) from one the
// client stopped itself, such as a canceled upload or a redirect it does not follow.
struct OrcaFileApiAnswer
{
    int         not_sent        = BAMBU_NETWORK_SUCCESS; // why the request was never sent, when it was not
    unsigned    status          = 0;
    bool        transport_error = false;
    std::string body;
    std::string error;
    std::string etag;         // response ETag, for If-Range and change detection
    int         retry_after_s = 0; // response Retry-After in seconds, when it is a number
};

namespace {

// A commit stores the whole file before it answers, which can take longer than a read.
constexpr long UPLOAD_COMMIT_TIMEOUT_S = 60;
// Attempts at a commit whose answer is lost on the way.
constexpr int UPLOAD_COMMIT_ATTEMPTS = 3;

// Sets what every HTTP file request carries: the printer's access code as X-Api-Key (OPCP 07, File
// commands and transfers), and no redirects, which would carry it to wherever they point.
void prepare_file_request(Http& http, const OrcaFileApiTarget& target)
{
    http.follow_redirects(false).tls_verify(false).timeout_connect(5);
    if (!target.access_code.empty())
        http.header("X-Api-Key", target.access_code);
}

OrcaFileApiAnswer perform_file_request(Http& http)
{
    OrcaFileApiAnswer answer;
    // The callback runs once per header line with every header received so far, so only the last
    // call's headers are kept and parsed.
    std::string received_headers;
    http.on_header_callback([&received_headers](std::string headers) { received_headers = std::move(headers); })
        .on_complete([&answer](std::string body, unsigned status) {
            answer.status = status;
            answer.body   = std::move(body);
        })
        .on_error([&answer](std::string body, std::string error, unsigned status) {
            answer.status          = status;
            answer.transport_error = status == 0;
            answer.body            = std::move(body);
            answer.error           = std::move(error);
        })
        .perform_sync();

    std::size_t line_start = 0;
    while (line_start < received_headers.size()) {
        std::size_t line_end = received_headers.find('\n', line_start);
        if (line_end == std::string::npos)
            line_end = received_headers.size();
        const std::string line = received_headers.substr(line_start, line_end - line_start);
        line_start             = line_end + 1;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        std::string name  = line.substr(0, colon);
        std::string value = line.substr(colon + 1);
        boost::trim(name);
        boost::trim(value);
        if (boost::iequals(name, "etag")) {
            answer.etag = value;
        } else if (boost::iequals(name, "retry-after")) {
            // Only a delta-seconds value is used; an HTTP-date form leaves the default.
            int        seconds = 0;
            const auto parsed  = std::from_chars(value.data(), value.data() + value.size(), seconds);
            answer.retry_after_s = parsed.ec == std::errc() && seconds > 0 ? seconds : 0;
        }
    }
    return answer;
}

// Sends one GET, or with `post` a POST of the JSON `json_body`, to target.base + path_and_query
// and waits for the answer. `adjust` may change the request before it goes, as a ranged download
// does.
OrcaFileApiAnswer request_file_api(const OrcaFileApiTarget& target, bool post, const std::string& path_and_query,
                                   const std::string& json_body, const std::function<void(Http&)>& adjust = {})
{
    Http http = post ? Http::post(target.base + path_and_query) : Http::get(target.base + path_and_query);
    prepare_file_request(http, target);
    http.timeout_max(target.timeout_s);
    if (post) {
        http.header("Content-Type", "application/json");
        http.set_post_body(json_body);
    }
    if (adjust)
        adjust(http);
    return perform_file_request(http);
}

// The connection that carries the target's files through the Cloud. Null, with why in `refused`, when the
// printer's OrcaSonar does not serve files there, or the Cloud cannot say.
std::shared_ptr<CloudPrinterConnection> cloud_file_connection(const OrcaFileApiTarget& target, int& refused)
{
    const auto cloud = std::dynamic_pointer_cast<OrcaCloudServiceAgent>(target.cloud.lock());
    const std::optional<bool> serves_files = cloud ? cloud->printer_serves_files(target.cloud_dev_id) : std::nullopt;
    refused = !serves_files ? BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED :
              !*serves_files ? ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED : BAMBU_NETWORK_SUCCESS;
    return refused == BAMBU_NETWORK_SUCCESS ? cloud->get_printer_connection(target.cloud_dev_id) : nullptr;
}

// Downloads `path_and_query`, one of OPCP's download requests, whole: the same request and the same answer
// on both routes.
OrcaFileApiAnswer download_small_file(const OrcaFileApiTarget& target, const std::string& path_and_query)
{
    if (target.cloud_dev_id.empty())
        return request_file_api(target, false, path_and_query, {});
    OrcaFileApiAnswer answer;
    const auto        connection = cloud_file_connection(target, answer.not_sent);
    if (!connection)
        return answer;
    CloudPrinterConnection::FileAnswer file = connection->get_file(path_and_query);
    answer.transport_error                  = !file.complete;
    answer.status                           = file.complete ? static_cast<unsigned>(file.status) : 0;
    answer.body                             = std::move(file.body);
    answer.error                            = std::move(file.error);
    return answer;
}

void log_file_request_failure(const char* request, const OrcaFileApiAnswer& answer)
{
    BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: " << request << " failed http_status=" << answer.status
                               << " error=" << answer.error << " body=" << answer.body.substr(0, 256);
}

// What a failed upload request returns: a refusal the user can act on, by its HTTP status (OPCP 07, File
// commands and transfers), has a code of its own, anything else is a failed upload. OPCP answers 409 both
// to an upload refused while a job is loaded and to a stale one, and has no code word to tell them apart:
// a body that names PRINTER_BUSY is read as the first, any other 409 (like a 410) as the second.
int upload_failure_code(const OrcaFileApiAnswer& answer)
{
    // The printer may name the cause in {"error":{"code","message"}}; log it, never the whole body,
    // which could echo the request.
    const nlohmann::json body = nlohmann::json::parse(answer.body, nullptr, false);
    std::string          error_code;
    if (body.is_object()) {
        const auto error_it = body.find("error");
        if (error_it != body.end() && error_it->is_object()) {
            error_code = json_string(*error_it, "code");
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: upload refused http_status=" << answer.status
                                       << " code=" << error_code << " message=" << json_string(*error_it, "message").substr(0, 256);
        }
    }

    switch (answer.status) {
    case 401: return ORCA_NETWORK_ERR_UPLOAD_ACCESS_CODE;
    case 413: return ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE;
    case 507: return ORCA_NETWORK_ERR_UPLOAD_NO_ROOM;
    case 409: return error_code == "PRINTER_BUSY" ? ORCA_NETWORK_ERR_UPLOAD_PRINTER_BUSY : ORCA_NETWORK_ERR_UPLOAD_CONFLICT;
    case 410: return ORCA_NETWORK_ERR_UPLOAD_CONFLICT;
    case 429: return ORCA_NETWORK_ERR_UPLOAD_RATE_LIMITED;
    case 503: return ORCA_NETWORK_ERR_UPLOAD_TEMPORARILY_UNAVAILABLE;
    case 400:
    case 404:
    case 416: return ORCA_NETWORK_ERR_UPLOAD_REJECTED;
    default: break;
    }
    return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
}

// The wire name of a storage root (OPCP 07, File commands and transfers).
const char* root_name(PrinterFileRoot root) { return root == PrinterFileRoot::Timelapse ? "timelapse" : "gcodes"; }

// The query naming one path of a root.
std::string root_query(PrinterFileRoot root, const std::string& path)
{
    return std::string("root=") + root_name(root) + "&path=" + Http::url_encode(path);
}

// A file is read in ranges of this size, each of which may take this long; the whole file has no
// limit.
constexpr std::uint64_t READ_RANGE_BYTES     = 2ull << 20;
constexpr long          READ_RANGE_TIMEOUT_S = 120;
// A range read retries this many times when the failure looks transient (a lost connection or
// HTTP 429/502/503/504), waiting Retry-After (capped) or a short backoff.
constexpr int  READ_RANGE_RETRIES = 2;
constexpr int  RETRY_MAX_WAIT_S   = 10;

// How long a retry waits: the printer's Retry-After, capped, or one second without one.
int retry_wait_seconds(const OrcaFileApiAnswer& answer)
{
    return answer.retry_after_s > 0 ? std::min(answer.retry_after_s, RETRY_MAX_WAIT_S) : 1;
}

// Reads `path_and_query` from the file API a range of `range_bytes` at a time and hands each range to
// `chunk`, so a video of any size never sits whole in memory: a printer answers a range with 206 (OPCP
// 07, Downloading a file), and a 200 carries the whole file at once. `size` is the file's size from its
// listing; 0 asks for the whole file.
int read_file_in_ranges(const OrcaFileApiTarget& target, const std::string& path_and_query, std::uint64_t size,
                        const PrinterFileChunkFn& chunk, std::uint64_t range_bytes)
{
    // The first answer's ETag identifies the file version: If-Range keeps a later range on that
    // version, and a 206 carrying a different ETag means the file changed under us.
    std::string   etag;
    std::uint64_t offset       = 0;
    int           retries_left = READ_RANGE_RETRIES;
    while (true) {
        const std::uint64_t     last   = size > 0 ? std::min(offset + range_bytes, size) - 1 : 0;
        const OrcaFileApiAnswer answer = request_file_api(target, false, path_and_query, {}, [&](Http& http) {
            if (size > 0)
                http.set_range(std::to_string(offset) + "-" + std::to_string(last));
            if (offset > 0 && !etag.empty())
                http.header("If-Range", etag);
            http.timeout_max(READ_RANGE_TIMEOUT_S);
        });
        if (offset == 0 && etag.empty() && !answer.etag.empty())
            etag = answer.etag;

        // A 200 carries the whole file, which is in order only for the first range.
        if (answer.status == 200) {
            if (offset != 0) {
                BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: file read answered 200 at offset=" << offset
                                           << "; dropping the out-of-order body";
                return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
            }
            return chunk && !chunk(0, answer.body) ? BAMBU_NETWORK_ERR_CANCELED : BAMBU_NETWORK_SUCCESS;
        }
        if (answer.status == 206 && !etag.empty() && !answer.etag.empty() && answer.etag != etag) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: file changed during read at offset=" << offset << " (ETag "
                                       << etag << " -> " << answer.etag << ")";
            return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
        }
        if (answer.status != 206 || answer.body.empty()) {
            const bool transient = answer.transport_error || answer.status == 429 || answer.status == 502 ||
                                   answer.status == 503 || answer.status == 504;
            // A 4xx other than 429 is not transient and is not retried.
            if (transient && retries_left > 0) {
                --retries_left;
                const int wait_s = retry_wait_seconds(answer);
                log_file_request_failure("file read", answer);
                BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: retrying file read at offset=" << offset << " in " << wait_s << " s";
                std::this_thread::sleep_for(std::chrono::seconds(wait_s));
                continue;
            }
            log_file_request_failure("file read", answer);
            return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
        }
        const std::uint64_t length = answer.body.size();
        if (chunk && !chunk(offset, answer.body))
            return BAMBU_NETWORK_ERR_CANCELED;
        offset += length;
        retries_left = READ_RANGE_RETRIES; // a delivered range earns the next one its own budget
        if (offset >= size)
            return BAMBU_NETWORK_SUCCESS;
    }
}

// Bytes that came through the Cloud are handed on in pieces of this size.
constexpr std::size_t CLOUD_CHUNK_BYTES = 256 * 1024;
// How long a broken download waits before each time it is taken up again; bytes that arrive start these
// over. The later waits outlast the pause a connection takes after a failed attempt.
constexpr int CLOUD_RETRY_WAITS_S[] = {1, 6, 6};

// The connection a file comes by, or null with why in `refused`.
using FileConnectionFn = std::function<std::shared_ptr<CloudPrinterConnection>(int& refused)>;

// Reads `path_and_query` through the Cloud on one file channel and hands the bytes to `chunk` as they come.
// A channel that ends early is followed by one that asks for the rest, with the ETag that keeps it to the
// same file.
int read_file_through_cloud(const FileConnectionFn& connect, const std::string& path_and_query, const PrinterFileChunkFn& chunk)
{
    const auto stopped = [&chunk] { return chunk && !chunk(0, {}); };
    std::string   etag;
    std::string   piece;      // received, and not handed on yet
    std::uint64_t offset = 0; // of `piece`
    std::size_t   retries = 0;
    const auto    hand_on = [&] {
        const std::uint64_t at = offset;
        offset += piece.size();
        return piece.empty() || !chunk || chunk(at, std::exchange(piece, {}));
    };
    while (true) {
        int        refused    = BAMBU_NETWORK_SUCCESS;
        const auto connection = connect(refused);
        if (!connection && refused == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED)
            return refused;

        const std::uint64_t                begin = offset + piece.size();
        CloudPrinterConnection::FileAnswer answer;
        bool                               changed = false;
        if (connection) {
            std::map<std::string, std::string> headers;
            if (begin > 0) {
                headers["Range"] = "bytes=" + std::to_string(begin) + "-";
                if (!etag.empty())
                    headers["If-Range"] = etag;
            }
            answer = connection->get_file(path_and_query, headers, [&](const CloudPrinterConnection::FileAnswer& head, const char* data, std::size_t size) {
                // A 200 carries the whole file, which follows what came before only from its start.
                changed = begin > 0 && head.status != 206;
                if (changed)
                    return false;
                piece.append(data, size);
                return piece.size() < CLOUD_CHUNK_BYTES || hand_on();
            }, stopped);
        }
        if (changed) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: file changed during read at offset=" << begin;
            return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
        }
        if (answer.cancelled)
            return BAMBU_NETWORK_ERR_CANCELED;
        const bool served = answer.status == 200 || answer.status == 206;
        if (served && answer.complete)
            return hand_on() ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CANCELED;
        if (const auto it = answer.headers.find("etag"); begin == 0 && it != answer.headers.end())
            etag = it->second;
        if (offset + piece.size() > begin)
            retries = 0;

        const bool transient = served || answer.status == 0 || answer.status == 429 || answer.status >= 500;
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: file read through the Cloud stopped at offset=" << offset + piece.size()
                                   << " status=" << answer.status << " error=" << answer.error << " body=" << (served ? "" : answer.body.substr(0, 256));
        if (!transient || retries == std::size(CLOUD_RETRY_WAITS_S))
            return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
        const auto wait_end = std::chrono::steady_clock::now() + std::chrono::seconds(CLOUD_RETRY_WAITS_S[retries++]);
        while (std::chrono::steady_clock::now() < wait_end) {
            if (stopped())
                return BAMBU_NETWORK_ERR_CANCELED;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }
}

// The classified outcome of a files.* reply; the answer is kept only on success.
struct FileCommandAnswer
{
    int                           result = BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    std::optional<nlohmann::json> answer;
};

FileCommandAnswer file_command_answer(const char* what, std::optional<nlohmann::json> reply)
{
    if (!reply) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: " << what << " got no reply";
        return {};
    }
    const FilesReplyClassification classification = classify_files_reply(*reply);
    if (classification.kind == FilesReplyKind::invalid) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: " << what << " got a malformed reply result="
                                   << reply->value("result", nlohmann::json()).dump();
        return {BAMBU_NETWORK_ERR_INVALID_RESULT, std::nullopt};
    }
    if (classification.kind == FilesReplyKind::rejection) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: " << what << " failed result=" << classification.code
                                   << " reason=" << redact_diagnostic_field(json_string(*reply, "reason"));
        return {ORCA_NETWORK_ERR_REQUEST_FAILED, std::nullopt};
    }
    return {BAMBU_NETWORK_SUCCESS, std::move(reply)};
}

// True for the connectivity check's upload: every caller names it "verify_job" (the print and
// send jobs, the multi-machine send, and adding a printer by address).
bool is_connectivity_check(const PrintParams& params) { return params.project_name == "verify_job"; }

} // namespace

// Upload one G-code file to the printer's `gcodes` root. Through the Cloud the printer downloads it from
// there (store_through_cloud). On the LAN: the free-space check with files.space
// on the printer's LAN session, then the upload's create, PUT and commit over HTTP (OPCP 07,
// Uploading a file). No print is started here; the caller issues print.gcode_file over MQTT
// separately (start_sdcard_print).
int OrcaPrinterAgent::start_send_gcode_to_sdcard(PrintParams params,
                                                 OnUpdateStatusFn update_fn,
                                                 WasCancelledFn cancel_fn,
                                                 OnWaitFn /*wait_fn*/)
{
    if (params.connection_type == "cloud") {
        const int result = store_through_cloud(params, update_fn, cancel_fn);
        release_cloud_printer(params.dev_id);
        return result;
    }

    if (update_fn)
        update_fn(PrintingStageCreate, 0, "Preparing...");

    const std::string local_path = resolve_local_job_path(params);
    const fs::path source(local_path);
    boost::system::error_code ec;
    if (!fs::exists(source, ec) || !fs::is_regular_file(source, ec)) {
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: job file does not exist: " << local_path;
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    const std::uintmax_t file_size = fs::file_size(source, ec);
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: cannot stat G-code file " << local_path << ": " << ec.message();
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }
    if (file_size > 1024ull * 1024 * 1024) { // a printer need not accept more than 1 GiB
        BOOST_LOG_TRIVIAL(error) << "OrcaPrinterAgent: G-code file too large: " << file_size << " bytes";
        return ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE;
    }

    std::string session_dev_id;
    std::string session_url;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (m_current_connection == LAN) {
            session_dev_id = m_lan_dev_id;
            session_url    = m_lan_url;
        }
    }

    std::string origin;
    if (!resolve_upload_origin(params.dev_ip, session_dev_id, session_url, params.dev_id, origin)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no upload endpoint for the requested printer dev_id=" << params.dev_id
                                   << " dev_ip=" << params.dev_ip << " session_dev_id=" << session_dev_id;
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    OrcaFileApiTarget target;
    target.base        = origin;
    target.access_code = normalize_access_code(params.password);

    const std::string upload_name = remote_job_name(params);
    BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: uploading " << local_path << " -> " << origin << " as " << upload_name
                            << " (" << file_size << " bytes)";

    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    if (update_fn)
        update_fn(PrintingStageUpload, 0, "Uploading...");

    // A job needs room on the printer, and an unknown free space fails closed, as for a printer
    // without room. The 16 bytes of the connectivity check (OPCP 07, Connectivity check upload) go
    // without it, since that check also runs for a printer added by address, before any session exists.
    if (!is_connectivity_check(params)) {
        std::uint64_t free_bytes = 0;
        if (!read_free_space(params.dev_id, free_bytes, update_fn, cancel_fn)) {
            if (cancel_fn && cancel_fn())
                return BAMBU_NETWORK_ERR_CANCELED;
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: the printer's free space is unknown, not uploading dev_id=" << params.dev_id;
            return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
        }
        if (file_size > free_bytes) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: not enough storage on the printer: need " << file_size
                                       << " bytes, free " << free_bytes;
            return ORCA_NETWORK_ERR_UPLOAD_NO_ROOM;
        }
    }

    const std::string create_body =
        nlohmann::json{{"root", "gcodes"}, {"path", upload_name}, {"size", static_cast<std::uint64_t>(file_size)}}.dump();
    const OrcaFileApiAnswer created = request_file_api(target, true, "/files/uploads", create_body);
    std::string upload_id;
    std::string upload_url;
    if (created.status < 200 || created.status >= 300) {
        log_file_request_failure("upload create", created);
        return upload_failure_code(created);
    }
    if (!parse_upload_create_answer(created.body, origin, upload_id, upload_url)) {
        log_file_request_failure("upload create", created);
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }

    if (cancel_fn && cancel_fn())
        return BAMBU_NETWORK_ERR_CANCELED;

    // No total timeout: a large G-code over a slow link can take many minutes.
    bool canceled = false;
    Http put      = Http::put(upload_url);
    prepare_file_request(put, target);
    put.header("Content-Type", "application/octet-stream")
        .set_put_body(source)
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
        });
    const OrcaFileApiAnswer sent = perform_file_request(put);
    if (canceled) {
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: G-code upload canceled by user";
        return BAMBU_NETWORK_ERR_CANCELED;
    }
    if (sent.status < 200 || sent.status >= 300) {
        log_file_request_failure("upload PUT", sent);
        return upload_failure_code(sent);
    }

    // The commit is idempotent: when its answer is lost, sending it again learns the
    // upload's outcome. The bytes are never sent again for it.
    OrcaFileApiTarget commit_target = target;
    commit_target.timeout_s     = UPLOAD_COMMIT_TIMEOUT_S;
    const std::string commit_path = "/files/uploads/" + Http::url_encode(upload_id) + "/commit";
    OrcaFileApiAnswer committed;
    for (int attempt = 1; attempt <= UPLOAD_COMMIT_ATTEMPTS; ++attempt) {
        committed = request_file_api(commit_target, true, commit_path, {});
        const bool retryable = committed.transport_error || committed.status == 429 || committed.status == 503;
        if (!retryable || attempt == UPLOAD_COMMIT_ATTEMPTS || (cancel_fn && cancel_fn()))
            break;
        // Honour the printer's Retry-After, but never hold the job for long.
        const int wait_s = retry_wait_seconds(committed);
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: upload commit got no answer or a retryable status (" << committed.status << " "
                                   << committed.error << "); repeating it in " << wait_s << " s";
        std::this_thread::sleep_for(std::chrono::seconds(wait_s));
    }
    // Only 201 says the file is in place under its name.
    if (committed.status != 201) {
        log_file_request_failure("upload commit", committed);
        return upload_failure_code(committed);
    }

    if (update_fn)
        update_fn(PrintingStageUpload, 100, "File uploaded");
    return BAMBU_NETWORK_SUCCESS;
}

std::string OrcaPrinterAgent::build_files_request(const std::string& sequence_id, const std::string& command,
                                                  const nlohmann::json& fields)
{
    nlohmann::json request = fields.is_object() ? fields : nlohmann::json::object();
    request["command"]     = command;
    request["sequence_id"] = sequence_id;
    return nlohmann::json{{"files", std::move(request)}}.dump();
}

// Normalize the files.list answer {root, path, entries[], truncated}. Entries without a usable
// name are skipped; a missing path falls back to the name and size/modified default to 0.
bool OrcaPrinterAgent::parse_files_list_answer(const nlohmann::json& answer, std::vector<PrinterFileEntry>& files, bool* truncated)
{
    files.clear();
    if (truncated)
        *truncated = false;
    if (!answer.is_object())
        return false;
    const auto entries_it = answer.find("entries");
    if (entries_it == answer.end() || !entries_it->is_array())
        return false;

    for (const auto& item : *entries_it) {
        if (!item.is_object())
            continue;
        const auto name_it = item.find("name");
        if (name_it == item.end() || !name_it->is_string() || name_it->get<std::string>().empty())
            continue;

        PrinterFileEntry entry;
        entry.name = name_it->get<std::string>();
        // Type-check is_dir rather than value(): a non-boolean would throw.
        const auto is_dir_it = item.find("is_dir");
        entry.is_dir         = is_dir_it != item.end() && is_dir_it->is_boolean() && is_dir_it->get<bool>();

        const auto path_it = item.find("path");
        entry.path = (path_it != item.end() && path_it->is_string() && !path_it->get<std::string>().empty())
                         ? path_it->get<std::string>()
                         : entry.name;

        const auto size_it = item.find("size");
        if (size_it != item.end() && size_it->is_number_unsigned())
            entry.size = size_it->get<std::uint64_t>();

        const auto modified_it = item.find("modified");
        if (modified_it != item.end() && modified_it->is_number())
            entry.modified = static_cast<std::int64_t>(modified_it->get<double>());

        files.push_back(std::move(entry));
    }
    const auto truncated_it = answer.find("truncated");
    if (truncated_it != answer.end() && truncated_it->is_boolean() && truncated_it->get<bool>()) {
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: the printer left entries out of its file list";
        if (truncated)
            *truncated = true;
    }
    return true;
}

// Read the print time and filament usage of a files.metadata answer. Missing or non-numeric
// values count as 0.
bool OrcaPrinterAgent::parse_files_metadata_answer(const nlohmann::json& answer, PrinterFileMetadata& meta)
{
    meta = PrinterFileMetadata{};
    if (!answer.is_object())
        return false;

    const auto time_it = answer.find("estimated_time");
    if (time_it != answer.end() && time_it->is_number())
        meta.estimated_time = static_cast<int>(time_it->get<double>());

    const auto total_it = answer.find("filament_total");
    if (total_it != answer.end() && total_it->is_number())
        meta.filament_total = total_it->get<double>();

    const auto weight_it = answer.find("filament_weight_total");
    if (weight_it != answer.end() && weight_it->is_number())
        meta.filament_weight = weight_it->get<double>();

    if (const auto plates_it = answer.find("plates"); plates_it != answer.end() && plates_it->is_array())
        for (const auto& plate : *plates_it)
            if (plate.is_number_integer() && plate.get<int>() >= 1)
                meta.plates.push_back(plate.get<int>());
    return true;
}

namespace {

constexpr std::size_t kFilesDeleteBatchMax  = 50;
constexpr std::size_t kFilesMetadataBatchMax = 20;
constexpr std::size_t kFilesBatchPathMax     = 512;
constexpr std::size_t kFilesBatchBytesMax    = 48 * 1024;

std::size_t files_batch_json_size(const std::string& path)
{
    const nlohmann::json value(path);
    // The printer may count the string's UTF-8 bytes or its \u-escaped form; split by the larger.
    return std::max(value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).size(),
                    value.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace).size());
}

bool files_batch_path_valid(const std::string& path)
{
    return !path.empty() && OPCP::utf8_length(path) <= kFilesBatchPathMax;
}

std::optional<nlohmann::json> wait_file_reply(const std::shared_ptr<OrcaFileCommandReplies>& replies, const std::string& sequence_id)
{
    return replies->wait(sequence_id, COMMAND_REPLY_TIMEOUT);
}

void append_failed_paths(PrinterFileDeleteOutcome& outcome, const std::vector<std::string>& paths, int error)
{
    if (paths.empty())
        return;
    outcome.failed.insert(outcome.failed.end(), paths.begin(), paths.end());
    if (outcome.result == 0)
        outcome.result = error;
}

void append_failed_metadata(PrinterFileMetadataBatch& outcome, const std::vector<std::string>& paths, int error)
{
    for (const std::string& path : paths) {
        PrinterFileMetadataEntry entry;
        entry.path   = path;
        entry.result = error;
        outcome.results.push_back(std::move(entry));
    }
}

} // namespace

bool OrcaPrinterAgent::parse_files_metadata_batch_answer(const nlohmann::json& answer, PrinterFileMetadataBatch& outcome)
{
    outcome = PrinterFileMetadataBatch{};
    if (!answer.is_object())
        return false;
    const FilesReplyClassification classification = classify_files_reply(answer);
    if (classification.kind == FilesReplyKind::invalid)
        return false;
    outcome.request_result = BAMBU_NETWORK_SUCCESS;
    outcome.result         = classification.kind == FilesReplyKind::success ? 0 : classification.code;
    outcome.reason         = json_string(answer, "reason");

    const auto results_it = answer.find("results");
    if (results_it != answer.end()) {
        if (!results_it->is_array())
            return false;
        for (const nlohmann::json& item : *results_it) {
            if (!item.is_object())
                return false;
            const auto path_it = item.find("path");
            const auto res_it  = item.find("result");
            if (path_it == item.end() || !path_it->is_string() || res_it == item.end() || !res_it->is_number_integer())
                return false;
            const FilesReplyClassification entry_result = classify_files_reply(item);
            if (entry_result.kind == FilesReplyKind::invalid)
                return false;
            PrinterFileMetadataEntry entry;
            entry.path   = path_it->get<std::string>();
            entry.result = entry_result.kind == FilesReplyKind::success ? 0 : entry_result.code;
            entry.reason = json_string(item, "reason");
            if (entry.result == 0)
                parse_files_metadata_answer(item, entry.meta);
            outcome.results.push_back(std::move(entry));
        }
    }
    if (const auto deferred_it = answer.find("deferred"); deferred_it != answer.end()) {
        if (!deferred_it->is_array())
            return false;
        for (const nlohmann::json& item : *deferred_it) {
            if (!item.is_string())
                return false;
            outcome.deferred.push_back(item.get<std::string>());
        }
    }
    return true;
}

bool OrcaPrinterAgent::parse_files_delete_batch_answer(const nlohmann::json& answer, const std::vector<std::string>& sent,
                                                       PrinterFileDeleteOutcome& outcome)
{
    outcome = PrinterFileDeleteOutcome{};
    if (!answer.is_object())
        return false;
    const FilesReplyClassification classification = classify_files_reply(answer);
    if (classification.kind == FilesReplyKind::invalid)
        return false;
    outcome.answered = true;
    outcome.result   = classification.kind == FilesReplyKind::success ? 0 : classification.code;
    outcome.reason   = json_string(answer, "reason");

    if (const auto failed_it = answer.find("failed"); failed_it != answer.end()) {
        if (!failed_it->is_array())
            return false;
        for (const nlohmann::json& item : *failed_it) {
            if (!item.is_string())
                return false;
            outcome.failed.push_back(item.get<std::string>());
        }
    }
    if (!outcome.failed.empty()) {
        // failed is the authority; a contradictory success result still leaves these entries.
        if (outcome.result == 0)
            outcome.result = -19;
    } else if (classification.kind == FilesReplyKind::success) {
        outcome.result = 0;
    } else {
        // A failure reply without failed deleted nothing.
        outcome.failed = sent;
    }
    return true;
}

std::vector<std::vector<std::string>> OrcaPrinterAgent::split_files_batch(const std::vector<std::string>& paths, std::size_t max_entries)
{
    std::vector<std::vector<std::string>> batches;
    std::vector<std::string>              current;
    std::size_t                           bytes = 0;
    for (const std::string& path : paths) {
        const std::size_t size = files_batch_json_size(path);
        if (!current.empty() && (current.size() >= max_entries || bytes + size > kFilesBatchBytesMax)) {
            batches.push_back(std::move(current));
            current.clear();
            bytes = 0;
        }
        current.push_back(path);
        bytes += size;
    }
    if (!current.empty())
        batches.push_back(std::move(current));
    return batches;
}

// Read the files.space answer: {"free_bytes": <uint64>}. A malformed answer, missing field or
// negative/non-integer value is rejected so the upload fails closed rather than assuming the
// printer has room.
bool OrcaPrinterAgent::parse_files_space_answer(const nlohmann::json& answer, std::uint64_t& free_bytes)
{
    if (!answer.is_object())
        return false;

    const auto it = answer.find("free_bytes");
    if (it == answer.end() || !it->is_number_integer())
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

// Read the POST /files/uploads answer {upload_id, upload_url, expires_at}. The PUT to
// upload_url carries the access code, so the URL must name the printer's own origin: the
// same scheme, host and port, with no user info that could make one host read as another.
bool OrcaPrinterAgent::parse_upload_create_answer(const std::string& body, const std::string& origin,
                                                  std::string& upload_id, std::string& upload_url)
{
    const nlohmann::json answer = nlohmann::json::parse(body, nullptr, false);
    if (answer.is_discarded() || !answer.is_object())
        return false;
    const auto id_it  = answer.find("upload_id");
    const auto url_it = answer.find("upload_url");
    if (id_it == answer.end() || !id_it->is_string() || id_it->get<std::string>().empty() ||
        url_it == answer.end() || !url_it->is_string())
        return false;

    // An http(s) URL's lower-case scheme and host, and its port, the scheme's default when absent.
    const auto split_origin = [](const std::string& url, std::string& scheme, std::string& host, std::string& port) {
        if (std::any_of(url.begin(), url.end(), [](unsigned char c) { return c <= 0x20 || c >= 0x7f || c == '\\'; }))
            return false;
        const auto separator = url.find("://");
        if (separator == std::string::npos)
            return false;
        scheme = boost::algorithm::to_lower_copy(url.substr(0, separator));
        if (scheme != "http" && scheme != "https")
            return false;
        const auto authority_end = url.find_first_of("/?#", separator + 3);
        const std::string authority = url.substr(separator + 3, authority_end == std::string::npos ? std::string::npos
                                                                                               : authority_end - separator - 3);
        if (authority.find('@') != std::string::npos)
            return false;
        bool explicit_port = false;
        if (!parse_lan_endpoint(authority, host, port, &explicit_port))
            return false;
        if (!explicit_port)
            port = scheme == "https" ? "443" : "80";
        boost::algorithm::to_lower(host);
        return true;
    };

    const std::string url = url_it->get<std::string>();
    std::string url_scheme, url_host, url_port, origin_scheme, origin_host, origin_port;
    if (!split_origin(url, url_scheme, url_host, url_port) || !split_origin(origin, origin_scheme, origin_host, origin_port) ||
        url_scheme != origin_scheme || url_host != origin_host || url_port != origin_port) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: refusing an upload URL outside the printer's origin " << origin;
        return false;
    }
    upload_id  = id_it->get<std::string>();
    upload_url = url;
    return true;
}

int OrcaPrinterAgent::dispatch_file_request(const std::string& dev_id, const std::string& path_and_query,
                                            std::function<void(const OrcaFileApiAnswer&)> done)
{
    OrcaFileApiTarget target;
    QueueOnMainFn queue;
    if (const int result = resolve_file_target(dev_id, target, queue); result != BAMBU_NETWORK_SUCCESS)
        return result;

    std::thread([target = std::move(target), path_and_query, queue, done = std::move(done)]() {
        OrcaFileApiAnswer answer = download_small_file(target, path_and_query);
        if (queue)
            queue([done, answer = std::move(answer)]() { done(answer); });
        else
            done(answer);
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

// Where a file request for `dev_id` goes: the printer's live LAN session, or the WebRTC connection to it
// while it is selected through the Cloud.
int OrcaPrinterAgent::resolve_file_target(const std::string& dev_id, OrcaFileApiTarget& target, QueueOnMainFn& queue)
{
    CurrentConn                         transport = NONE;
    bool                                lan_live  = false;
    std::shared_ptr<ICloudServiceAgent> cloud;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        transport = m_current_connection;
        queue     = queue_on_main_fn;
        lan_live  = transport == LAN && m_lan_dev_id == dev_id;
        if (lan_live) {
            target.access_code = m_lan_access_code;
            target.base        = http_origin_from_lan_ws(m_lan_url);
        } else if (transport == CLOUD) {
            cloud = m_cloud_agent;
        }
    }

    if (transport == CLOUD) {
        if (!dynamic_cast<const OrcaCloudServiceAgent*>(cloud.get()) || dev_id.empty()) {
            BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no Cloud connection for dev_id=" << dev_id;
            return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        }
        target.cloud_dev_id = dev_id;
        target.cloud        = cloud;
    } else if (!lan_live) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no live session for a file request dev_id=" << dev_id
                                   << " transport=" << connection_type_name(transport);
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    } else if (target.base.empty()) {
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    return BAMBU_NETWORK_SUCCESS;
}

std::optional<bool> OrcaPrinterAgent::file_command_route(const std::string& dev_id)
{
    std::lock_guard<std::mutex> lock(state_mutex);
    if (m_current_connection == LAN && m_lan_dev_id == dev_id)
        return true;
    if (m_current_connection == CLOUD && selected_machine == dev_id)
        return false;
    BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no live session for a files command dev_id=" << dev_id
                               << " transport=" << connection_type_name(m_current_connection);
    return std::nullopt;
}

int OrcaPrinterAgent::send_file_command(const std::string& dev_id, bool is_lan, const std::string& command, const nlohmann::json& fields,
                                        std::string& sequence_id)
{
    sequence_id = next_command_sequence_id();
    m_file_replies->expect(dev_id, sequence_id);
    const int result = route_send(is_lan, dev_id, build_files_request(sequence_id, command, fields));
    if (result != BAMBU_NETWORK_SUCCESS)
        m_file_replies->forget(sequence_id);
    return result;
}

std::pair<int, std::optional<nlohmann::json>> OrcaPrinterAgent::run_file_command(const std::string& dev_id, bool is_lan, const char* what,
                                                                                const std::string& command, const nlohmann::json& fields)
{
    std::string sequence_id;
    if (const int result = send_file_command(dev_id, is_lan, command, fields, sequence_id); result != BAMBU_NETWORK_SUCCESS)
        return {result, std::nullopt};
    FileCommandAnswer answer = file_command_answer(what, m_file_replies->wait(sequence_id, COMMAND_REPLY_TIMEOUT));
    return {answer.result, std::move(answer.answer)};
}

int OrcaPrinterAgent::dispatch_file_command(const std::string& dev_id, const char* what, const std::string& command,
                                            const nlohmann::json& fields,
                                            std::function<void(int, std::optional<nlohmann::json>)> done)
{
    const std::optional<bool> is_lan = file_command_route(dev_id);
    if (!is_lan)
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    std::string sequence_id;
    const int   result = send_file_command(dev_id, *is_lan, command, fields, sequence_id);
    if (result != BAMBU_NETWORK_SUCCESS)
        return result;
    QueueOnMainFn queue;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        queue = queue_on_main_fn;
    }
    std::thread([replies = m_file_replies, sequence_id, what, queue, done = std::move(done)]() {
        FileCommandAnswer answer = file_command_answer(what, replies->wait(sequence_id, COMMAND_REPLY_TIMEOUT));
        if (queue)
            queue([done, result = answer.result, payload = std::move(answer.answer)]() { done(result, payload); });
        else
            done(answer.result, std::move(answer.answer));
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

bool OrcaPrinterAgent::read_free_space(const std::string& dev_id, std::uint64_t& free_bytes, OnUpdateStatusFn update_fn,
                                       WasCancelledFn cancel_fn)
{
    // 30 s, as for the print start: a reconnect in progress, the gap retry_now keeps and one more attempt.
    if (!wait_for_lan_session(dev_id, std::chrono::seconds(30), update_fn, cancel_fn)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: no LAN session to read the free space on dev_id=" << dev_id;
        return false;
    }
    const auto [result, answer] = run_file_command(dev_id, /*is_lan=*/true, "free-space check", "space", nlohmann::json::object());
    if (result != BAMBU_NETWORK_SUCCESS)
        return false;
    if (!answer || !parse_files_space_answer(*answer, free_bytes)) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: malformed free-space reply " << (answer ? answer->dump().substr(0, 256) : "<none>");
        return false;
    }
    return true;
}

int OrcaPrinterAgent::list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                                         PrinterFileListFn callback)
{
    // Newest first, so a page the printer cuts short leaves out the oldest entries (OPCP 07, Listing a
    // directory).
    nlohmann::json fields{{"root", root_name(root)}, {"path", path}, {"sort", "modified"}, {"order", "desc"}};
    if (offset > 0)
        fields["offset"] = offset;
    const int result = dispatch_file_command(dev_id, "file list", "list", fields,
                                             [callback](int result, std::optional<nlohmann::json> answer) {
                                                 std::vector<PrinterFileEntry> files;
                                                 bool                          truncated = false;
                                                 const bool parsed = result == BAMBU_NETWORK_SUCCESS && answer &&
                                                                     parse_files_list_answer(*answer, files, &truncated);
                                                 if (result == BAMBU_NETWORK_SUCCESS && answer && !parsed)
                                                     BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: malformed file list answer";
                                                 const int final_result =
                                                     parsed ? BAMBU_NETWORK_SUCCESS
                                                            : result != BAMBU_NETWORK_SUCCESS ? result : BAMBU_NETWORK_ERR_INVALID_RESULT;
                                                 if (callback)
                                                     callback(final_result, std::move(files), truncated);
                                             });
    if (result != BAMBU_NETWORK_SUCCESS && callback)
        callback(result, {}, false);
    return result;
}

int OrcaPrinterAgent::small_file_result(int not_sent, unsigned status)
{
    if (not_sent != BAMBU_NETWORK_SUCCESS)
        return not_sent;
    if (status == 200 || status == 204)
        return BAMBU_NETWORK_SUCCESS;
    const bool refused = status >= 400 && status < 500 && status != 401 && status != 429;
    return refused ? BAMBU_NETWORK_ERR_FILE_NOT_EXIST : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

// The file's picture: 200 carries it, and 204 says the file has none, which is an empty image.
int OrcaPrinterAgent::get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                                 PrinterFileThumbnailFn callback)
{
    const int result = dispatch_file_request(dev_id, "/files/download?" + root_query(root, path) + "&part=thumbnail",
                                             [callback](const OrcaFileApiAnswer& answer) {
                                                 const int result = small_file_result(answer.not_sent, answer.status);
                                                 if (result != BAMBU_NETWORK_SUCCESS)
                                                     log_file_request_failure("thumbnail fetch", answer);
                                                 if (callback)
                                                     callback(result, answer.status == 200 ? answer.body : std::string());
                                             });
    if (result != BAMBU_NETWORK_SUCCESS && callback)
        callback(result, {});
    return result;
}

// A file of the running job's project, which the printer serves from the archive the job runs from, so it
// needs neither the project's path nor the whole archive (OPCP 07, Files of the current project).
int OrcaPrinterAgent::read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback)
{
    const int result = dispatch_file_request(dev_id, "/files/project_file?file_rel_path=" + Http::url_encode(rel_path),
                                             [callback](const OrcaFileApiAnswer& answer) {
                                                 const int result = small_file_result(answer.not_sent, answer.status);
                                                 if (result != BAMBU_NETWORK_SUCCESS)
                                                     log_file_request_failure("project file read", answer);
                                                 if (callback)
                                                     callback(result, answer.status == 200 ? answer.body : std::string());
                                             });
    if (result != BAMBU_NETWORK_SUCCESS && callback)
        callback(result, {});
    return result;
}

// A file of the printer, read from the route its file list comes by (OPCP 07, Downloading a file).
int OrcaPrinterAgent::read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                                        PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    OrcaFileApiTarget target;
    QueueOnMainFn     queue;
    if (const int result = resolve_file_target(dev_id, target, queue); result != BAMBU_NETWORK_SUCCESS)
        return result;
    std::thread([target = std::move(target), query = "/files/download?" + root_query(root, path), size, chunk = std::move(chunk),
                 done = std::move(done)]() {
        const int result = target.cloud_dev_id.empty() ?
                               read_file_in_ranges(target, query, size, chunk, READ_RANGE_BYTES) :
                               read_file_through_cloud([&target](int& refused) { return cloud_file_connection(target, refused); }, query, chunk);
        if (done)
            done(result);
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::read_lan_file_in_ranges(const std::string& origin, const std::string& access_code, const std::string& path_and_query,
                                              std::uint64_t size, const PrinterFileChunkFn& chunk, std::uint64_t range_bytes)
{
    OrcaFileApiTarget target;
    target.base        = origin;
    target.access_code = access_code;
    return read_file_in_ranges(target, path_and_query, size, chunk, range_bytes);
}

int OrcaPrinterAgent::read_cloud_file(const std::shared_ptr<CloudPrinterConnection>& connection, const std::string& path_and_query,
                                      const PrinterFileChunkFn& chunk)
{
    return read_file_through_cloud([&connection](int&) { return connection; }, path_and_query, chunk);
}

int OrcaPrinterAgent::delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                          PrinterFileDeleteFn callback)
{
    const nlohmann::json fields{{"root", root_name(root)}, {"path", path}};
    const int result = dispatch_file_command(dev_id, "file delete", "delete", fields,
                                             [callback](int result, std::optional<nlohmann::json>) {
                                                 if (callback)
                                                     callback(result);
                                             });
    if (result != BAMBU_NETWORK_SUCCESS && callback)
        callback(result);
    return result;
}

int OrcaPrinterAgent::get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback)
{
    const nlohmann::json fields{{"root", "gcodes"}, {"path", path}};
    const int result = dispatch_file_command(dev_id, "file metadata", "metadata", fields,
                                             [callback](int result, std::optional<nlohmann::json> answer) {
                                                 PrinterFileMetadata meta;
                                                 const bool          parsed = result == BAMBU_NETWORK_SUCCESS && answer &&
                                                                              parse_files_metadata_answer(*answer, meta);
                                                 if (result == BAMBU_NETWORK_SUCCESS && answer && !parsed)
                                                     BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: malformed file metadata answer";
                                                 const int final_result =
                                                     parsed ? BAMBU_NETWORK_SUCCESS
                                                            : result != BAMBU_NETWORK_SUCCESS ? result : BAMBU_NETWORK_ERR_INVALID_RESULT;
                                                 if (callback)
                                                     callback(final_result, meta);
                                             });
    if (result != BAMBU_NETWORK_SUCCESS && callback)
        callback(result, {});
    return result;
}

bool OrcaPrinterAgent::supports_files_batch(const std::string& dev_id) const
{
    bool lan_live = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        lan_live = m_current_connection == LAN && m_lan_dev_id == dev_id;
    }
    return lan_live && read_capabilities(dev_id, [](const OrcaDeviceCapabilities& capabilities) { return capabilities.files_batch; });
}

int OrcaPrinterAgent::delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                           PrinterFileDeleteBatchFn callback)
{
    if (!supports_files_batch(dev_id))
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (paths.empty()) {
        if (callback)
            callback(PrinterFileDeleteOutcome{false, BAMBU_NETWORK_ERR_INVALID_HANDLE, {}, {}});
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    std::vector<std::string> valid_paths, invalid_paths;
    PrinterFileDeleteOutcome outcome;
    for (const std::string& path : paths)
        (files_batch_path_valid(path) ? valid_paths : invalid_paths).push_back(path);
    append_failed_paths(outcome, invalid_paths, -19);
    if (valid_paths.empty()) {
        if (callback)
            callback(outcome);
        return outcome.result;
    }

    QueueOnMainFn queue;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        queue = queue_on_main_fn;
    }

    struct Batch
    {
        std::vector<std::string> paths;
        std::string              sequence_id;
    };
    std::vector<Batch> sent;
    for (std::vector<std::string>& batch_paths : split_files_batch(valid_paths, kFilesDeleteBatchMax)) {
        const nlohmann::json fields{{"root", root_name(root)}, {"paths", batch_paths}};
        std::string          sequence_id;
        const int            sent_result = send_file_command(dev_id, /*is_lan=*/true, "delete", fields, sequence_id);
        if (sent_result != BAMBU_NETWORK_SUCCESS) {
            append_failed_paths(outcome, batch_paths, sent_result);
            continue;
        }
        sent.push_back({std::move(batch_paths), std::move(sequence_id)});
    }
    if (sent.empty()) {
        if (callback)
            callback(outcome);
        return outcome.result != 0 ? outcome.result : BAMBU_NETWORK_SUCCESS;
    }

    std::thread([replies = m_file_replies, sent = std::move(sent), outcome = std::move(outcome), queue,
                 callback = std::move(callback)]() mutable {
        for (const Batch& batch : sent) {
            const std::optional<nlohmann::json> reply = wait_file_reply(replies, batch.sequence_id);
            if (!reply) {
                append_failed_paths(outcome, batch.paths, BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
                continue;
            }
            PrinterFileDeleteOutcome batch_outcome;
            if (!OrcaPrinterAgent::parse_files_delete_batch_answer(*reply, batch.paths, batch_outcome)) {
                append_failed_paths(outcome, batch.paths, BAMBU_NETWORK_ERR_INVALID_RESULT);
                continue;
            }
            outcome.answered = true;
            outcome.failed.insert(outcome.failed.end(), batch_outcome.failed.begin(), batch_outcome.failed.end());
            if (batch_outcome.result < 0 && outcome.result == 0)
                outcome.result = batch_outcome.result;
            if (outcome.reason.empty() && !batch_outcome.reason.empty())
                outcome.reason = batch_outcome.reason;
        }
        if (outcome.failed.empty())
            outcome.result = 0;
        auto deliver = [callback = std::move(callback), outcome = std::move(outcome)]() mutable {
            if (callback)
                callback(outcome);
        };
        if (queue)
            queue(std::move(deliver));
        else
            deliver();
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root,
                                                      const std::vector<std::string>& paths, PrinterFileMetadataBatchFn callback)
{
    if (!supports_files_batch(dev_id))
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (paths.empty()) {
        if (callback) {
            PrinterFileMetadataBatch outcome;
            outcome.request_result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
            callback(outcome);
        }
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    PrinterFileMetadataBatch outcome;
    outcome.request_result   = BAMBU_NETWORK_SUCCESS;
    std::vector<std::string> valid_paths, invalid_paths;
    for (const std::string& path : paths)
        (files_batch_path_valid(path) ? valid_paths : invalid_paths).push_back(path);
    append_failed_metadata(outcome, invalid_paths, -19);
    if (!invalid_paths.empty() && outcome.result == 0)
        outcome.result = -19;
    if (valid_paths.empty()) {
        if (callback)
            callback(outcome);
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }

    QueueOnMainFn queue;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        queue = queue_on_main_fn;
    }

    struct Batch
    {
        std::vector<std::string> paths;
        std::string              sequence_id;
    };
    std::vector<Batch> sent;
    int                first_network_error = 0;
    for (std::vector<std::string>& batch_paths : split_files_batch(valid_paths, kFilesMetadataBatchMax)) {
        const nlohmann::json fields{{"root", root_name(root)}, {"paths", batch_paths}};
        std::string          sequence_id;
        const int            sent_result = send_file_command(dev_id, /*is_lan=*/true, "metadata", fields, sequence_id);
        if (sent_result != BAMBU_NETWORK_SUCCESS) {
            append_failed_metadata(outcome, batch_paths, sent_result);
            if (first_network_error == 0)
                first_network_error = sent_result;
            continue;
        }
        sent.push_back({std::move(batch_paths), std::move(sequence_id)});
    }
    if (sent.empty()) {
        outcome.request_result = first_network_error != 0 ? first_network_error : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
        if (callback)
            callback(outcome);
        return outcome.request_result;
    }

    std::thread([replies = m_file_replies, sent = std::move(sent), outcome = std::move(outcome), first_network_error, queue,
                 callback = std::move(callback)]() mutable {
        bool usable_reply = false;
        for (const Batch& batch : sent) {
            const std::optional<nlohmann::json> reply = wait_file_reply(replies, batch.sequence_id);
            if (!reply) {
                append_failed_metadata(outcome, batch.paths, BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
                if (first_network_error == 0)
                    first_network_error = BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
                continue;
            }
            PrinterFileMetadataBatch batch_outcome;
            if (!OrcaPrinterAgent::parse_files_metadata_batch_answer(*reply, batch_outcome)) {
                append_failed_metadata(outcome, batch.paths, BAMBU_NETWORK_ERR_INVALID_RESULT);
                if (first_network_error == 0)
                    first_network_error = BAMBU_NETWORK_ERR_INVALID_RESULT;
                continue;
            }
            usable_reply = true;
            for (PrinterFileMetadataEntry& entry : batch_outcome.results)
                outcome.results.push_back(std::move(entry));
            for (std::string& path : batch_outcome.deferred)
                outcome.deferred.push_back(std::move(path));
            if (batch_outcome.result < 0 && outcome.result == 0)
                outcome.result = batch_outcome.result;
            if (outcome.reason.empty() && !batch_outcome.reason.empty())
                outcome.reason = batch_outcome.reason;
        }
        outcome.request_result = usable_reply || first_network_error == 0 ? BAMBU_NETWORK_SUCCESS : first_network_error;
        auto deliver = [callback = std::move(callback), outcome = std::move(outcome)]() mutable {
            if (callback)
                callback(outcome);
        };
        if (queue)
            queue(std::move(deliver));
        else
            deliver();
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

PrinterFileChange OrcaPrinterAgent::read_file_change_reply(const std::optional<nlohmann::json>& reply)
{
    PrinterFileChange change;
    change.result = BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    if (!reply)
        return change;
    const FilesReplyClassification classification = classify_files_reply(*reply);
    if (classification.kind == FilesReplyKind::invalid) {
        change.result = BAMBU_NETWORK_ERR_INVALID_RESULT;
        return change;
    }
    change.answered = true;
    change.result   = classification.code;
    if (classification.kind == FilesReplyKind::rejection)
        change.reason = json_string(*reply, "reason");
    std::uint32_t err_code = 0;
    if (read_uint32_field(*reply, "err_code", err_code))
        change.err_code = err_code;
    return change;
}

int OrcaPrinterAgent::dispatch_file_change(const std::string& dev_id, const char* what, const std::string& command,
                                           const nlohmann::json& fields, PrinterFileChangeFn callback)
{
    QueueOnMainFn queue;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        queue = queue_on_main_fn;
    }
    const std::optional<bool> is_lan = file_command_route(dev_id);
    std::string               sequence_id;
    const int result = is_lan ? send_file_command(dev_id, *is_lan, command, fields, sequence_id) : ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (result != BAMBU_NETWORK_SUCCESS) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: " << what << " not sent dev_id=" << dev_id << " result=" << result;
        if (callback) {
            PrinterFileChange change;
            change.result = result;
            callback(change);
        }
        return result;
    }
    std::thread([replies = m_file_replies, sequence_id, what, queue, callback = std::move(callback)]() {
        const PrinterFileChange change = read_file_change_reply(replies->wait(sequence_id, COMMAND_REPLY_TIMEOUT));
        BOOST_LOG_TRIVIAL(info) << "OrcaPrinterAgent: " << what << " answered=" << change.answered << " result=" << change.result
                                << " reason=" << redact_diagnostic_field(change.reason);
        if (!callback)
            return;
        if (queue)
            queue([callback, change]() { callback(change); });
        else
            callback(change);
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

int OrcaPrinterAgent::move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to, PrinterFileChangeFn callback)
{
    return dispatch_file_change(dev_id, "file move", "move", {{"root", "gcodes"}, {"path", path}, {"to", to}}, std::move(callback));
}

int OrcaPrinterAgent::make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
{
    return dispatch_file_change(dev_id, "directory make", "mkdir", {{"root", "gcodes"}, {"path", path}}, std::move(callback));
}

int OrcaPrinterAgent::remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
{
    return dispatch_file_change(dev_id, "directory remove", "rmdir", {{"root", "gcodes"}, {"path", path}}, std::move(callback));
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

        nlohmann::json item = {{"filament_index", static_cast<int>(i)}, {"ams_id", ams_id}, {"slot_id", slot_id}};
        // The tool that prints the filament, which the send dialog writes for an OPCP printer; the
        // printer refuses an entry whose slot cannot reach it.
        if (const auto tool_it = entry.find("extruder_id"); tool_it != entry.end() && tool_it->is_number_integer() &&
            tool_it->get<int>() >= 0 && tool_it->get<int>() <= 14)
            item["extruder_id"] = tool_it->get<int>();
        mapping.push_back(std::move(item));
    }
    return mapping;
}

nlohmann::json OrcaPrinterAgent::build_gcode_file_payload(const std::string& sequence_id,
                                                          const std::string& target,
                                                          const nlohmann::json& filament_mapping,
                                                          const nlohmann::json& job_options)
{
    nlohmann::json j;
    j["print"]["command"]     = "gcode_file";
    j["print"]["sequence_id"] = sequence_id;
    j["print"]["param"]       = target;
    if (filament_mapping.is_array() && !filament_mapping.empty())
        j["print"]["filament_mapping"] = filament_mapping;
    if (job_options.is_object())
        j["print"].update(job_options);
    return j;
}

nlohmann::json OrcaPrinterAgent::build_project_file_payload(const std::string& sequence_id, const std::string& file, int plate,
                                                            const nlohmann::json& filament_mapping, const nlohmann::json& job_options)
{
    nlohmann::json j;
    j["print"]["command"]     = "project_file";
    j["print"]["sequence_id"] = sequence_id;
    j["print"]["param"]       = "Metadata/plate_" + std::to_string(plate) + ".gcode";
    j["print"]["file"]        = file;
    if (filament_mapping.is_array() && !filament_mapping.empty())
        j["print"]["filament_mapping"] = filament_mapping;
    if (job_options.is_object())
        j["print"].update(job_options);
    return j;
}

// A print from the send dialog carries the options the dialog showed, each while the manifest offers it at
// that value; the dialog marks a calibration it did not show -1. A print started elsewhere, such as from the
// Storage tab, has no print_type and carries none, so the printer prints by its own settings (OPCP 07, Job
// options).
nlohmann::json OrcaPrinterAgent::job_options(const std::string& dev_id, const PrintParams& params) const
{
    nlohmann::json options = nlohmann::json::object();
    if (params.print_type.empty())
        return options;
    read_capabilities(dev_id, [&params, &options](const OrcaDeviceCapabilities& capabilities) {
        if (capabilities.timelapse)
            options["timelapse"] = params.task_record_timelapse;
        auto level = [&options](const char* field, int value, int offered) {
            if (offered > 0 && value >= 0 && value <= offered)
                options[field] = value;
        };
        level("auto_bed_leveling", params.auto_bed_leveling, capabilities.bed_leveling);
        level("extrude_cali_flag", params.auto_flow_cali, capabilities.pa_calibration);
        level("nozzle_offset_cali", params.auto_offset_cali, capabilities.nozzle_offset_calibration);
        if (capabilities.pa_profile_mode) {
            if (params.extruder_cali_manual_mode == 0)
                options["pa_profile_mode"] = "shared";
            else if (params.extruder_cali_manual_mode == 1)
                options["pa_profile_mode"] = "per_nozzle";
        }
        if (capabilities.external_change_assist)
            options["external_change_assist"] = params.task_ext_change_assist;
    });
    return options;
}

bool OrcaPrinterAgent::wait_for_lan_session(const std::string& dev_id, std::chrono::seconds limit, OnUpdateStatusFn update_fn,
                                            WasCancelledFn cancel_fn)
{
    return wait_for_session(
        [this, &dev_id] {
            std::lock_guard<std::mutex> l(state_mutex);
            return m_lan_dev_id == dev_id ? lan_mqtt_connection : nullptr;
        },
        limit, update_fn, cancel_fn);
}

bool OrcaPrinterAgent::wait_for_cloud_session(std::chrono::seconds limit, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn)
{
    return wait_for_session(
        [this] {
            // The connection belongs to the cloud agent, which the pointer keeps alive.
            auto* cloud = get_orca_cloud_agent();
            return std::shared_ptr<OrcaMqttConnection>(m_cloud_agent, cloud ? cloud->get_mqtt_connection() : nullptr);
        },
        limit, update_fn, cancel_fn);
}

bool OrcaPrinterAgent::wait_for_session(const std::function<std::shared_ptr<OrcaMqttConnection>()>& live_session, std::chrono::seconds limit,
                                        const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn)
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    bool       reported = false;
    for (;;) {
        const std::shared_ptr<OrcaMqttConnection> conn = live_session();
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

std::string OrcaPrinterAgent::stored_file_name(const PrintParams& params) const
{
    return remote_job_name(params);
}

// Starts a file that lives on the printer: one plate of a sliced project with print.project_file, or a
// plain G-code with print.gcode_file (OPCP 07, Starting a print). The job's progress arrives as
// print.push_status, which the GUI already reads.

int OrcaPrinterAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    std::string sequence_id;
    return start_stored_file(params, update_fn, cancel_fn, sequence_id);
}

int OrcaPrinterAgent::start_stored_file(const PrintParams& params, const OnUpdateStatusFn& update_fn, const WasCancelledFn& cancel_fn,
                                        std::string& sequence_id)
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
    std::string target = params.dst_file.empty() ? remote_job_name(params) : params.dst_file;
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

    // A project names its plate by the plate's own number, which the exported archive keeps; a stored
    // project without one prints its first plate.
    const int            plate   = params.plate_index > 0 ? params.plate_index : 1;
    const nlohmann::json options = job_options(params.dev_id, params);
    sequence_id                  = next_command_sequence_id();
    nlohmann::json       j       = boost::iends_with(target, ".gcode.3mf") ?
                                       build_project_file_payload(sequence_id, target, plate, filament_mapping, options) :
                                       build_gcode_file_payload(sequence_id, target, filament_mapping, options);

    if (update_fn)
        update_fn(PrintingStageSending, 0, "Starting print...");

    const bool is_lan = params.connection_type == "lan";
    // A long upload over a slow link can starve the session's pings, so it may
    // be reconnecting when the upload ends. Wait for it: a start that was never
    // queued was never sent, so this cannot start the job twice. 30 s covers an
    // attempt in progress (10 s), the 1 s gap retry_now keeps and one more attempt.
    // A Cloud start without a cancel_fn comes from the Storage tab, on the main thread, and does not wait.
    const std::chrono::seconds reconnect{30};
    if (!(is_lan ? wait_for_lan_session(params.dev_id, reconnect, update_fn, cancel_fn) :
                   !cancel_fn || wait_for_cloud_session(reconnect, update_fn, cancel_fn))) {
        if (cancel_fn && cancel_fn())
            return BAMBU_NETWORK_ERR_CANCELED;
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: " << (is_lan ? "LAN" : "cloud") << " session not back in time to start " << target;
    }
    const int rc      = route_send(is_lan, params.dev_id, j.dump());
    if (rc != BAMBU_NETWORK_SUCCESS) {
        BOOST_LOG_TRIVIAL(warning) << "OrcaPrinterAgent: start_sdcard_print publish failed rc=" << rc << " dev_id=" << params.dev_id
                                   << " param=" << target;
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, "");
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
    std::shared_ptr<ICloudServiceAgent> cloud_agent;
    std::string                          cloud_dev_id;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (m_current_connection == LAN) {
            if (!m_camera_orientation_known)
                return false;
            flip_horizontal = m_camera_flip_horizontal;
            flip_vertical   = m_camera_flip_vertical;
            rotation        = m_camera_rotation;
            return true;
        }
        if (m_current_connection != CLOUD)
            return false;
        cloud_agent  = m_cloud_agent;
        cloud_dev_id = selected_machine;
    }
    auto* cloud = dynamic_cast<OrcaCloudServiceAgent*>(cloud_agent.get());
    return cloud && cloud->printer_camera_orientation(cloud_dev_id, flip_horizontal, flip_vertical, rotation);
}

CameraOrientation OrcaPrinterAgent::get_camera_orientation() const
{
    CameraOrientation orientation;
    get_camera_orientation(orientation.flip_horizontal, orientation.flip_vertical, orientation.rotation);
    return orientation;
}

} // namespace Slic3r
