#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterFileOperations.hpp"
#include "MoonrakerOpcp.hpp"
#include "MoonrakerWebsocket.hpp"
#include "MoonrakerFilamentSources.hpp"
#include "AsioUtils.hpp"
#include "AsyncWebsocket.hpp"
#include "CrealityCfs.hpp"
#include "Http.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "PrinterAgentErrors.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include <cmath>
#include <deque>
#include <wx/app.h>
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include "nlohmann/json.hpp"
#include <atomic>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/string_type.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/beast/websocket/stream_base.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/error.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <miniz.h>
#include <openssl/ssl.h>
#include <openssl/tls1.h>

#include <algorithm>
#include <cstddef>
#include <chrono>
#include <cstdint>
#include <charconv>
#include <cstdlib>
#include <iomanip>
#include <system_error>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <ios>
#include <functional>
#include <future>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <string>
#include <string_view>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <vector>

namespace {

namespace beast     = boost::beast;
namespace websocket = beast::websocket;
namespace net       = boost::asio;
using tcp           = net::ip::tcp;

// Moonraker's default ports. Plaintext is 7125; secure connections default to 7130
// (not 7125) so enabling TLS does not silently reuse the plaintext port. Overridable
// via the connection port, which flows through normalize_base_url().
constexpr const char* MOONRAKER_DEFAULT_PORT     = "7125";
constexpr const char* MOONRAKER_DEFAULT_TLS_PORT = "7130";

// The JSON-RPC id of the status subscription, which its answer carries.
constexpr int SUBSCRIPTION_ID = 1;

// The results of OPCP replies.
constexpr int OPCP_UNAVAILABLE   = -1;
constexpr int OPCP_REJECTED      = -19;
constexpr int OPCP_NOT_CONNECTED = -6020;

// The reason in the reply to a command that did not reach the printer.
constexpr const char* NOT_REACHED = "cannot reach the printer";

constexpr const char* GCODE_SCRIPT_PATH = "/printer/gcode/script";

// How often the stream doubles reconnect_delay between its tries.
constexpr int MAX_DELAY_DOUBLINGS = 5;

// The refused subscription of a connection at which Klipper is no longer taken to be restarting: after about 8 s, with
// the delays of retry_subscription().
constexpr int REFUSALS_UNTIL_UNREACHABLE = 4;

// Decimal value of a string that is nothing but digits, or -1 when it is empty or not a number.
int decimal_number(const std::string& digits)
{
    if (digits.empty() || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        return -1;
    try {
        return std::stoi(digits);
    } catch (...) {
        return -1;
    }
}

// Lane database keys address a lane either as "T<N>" (0-based tool index) or as "lane<N>"
// (1-based, the AFC/Happy Hare style). Returns -1 when the key carries no usable lane number.
int lane_index_from_key(const std::string& lane_key)
{
    if (lane_key.size() > 1 && (lane_key[0] == 'T' || lane_key[0] == 't'))
        return decimal_number(lane_key.substr(1));
    if (lane_key.size() > 4 && lane_key.compare(0, 4, "lane") == 0) {
        const int lane_number = decimal_number(lane_key.substr(4));
        return lane_number > 0 ? lane_number - 1 : -1;
    }
    return -1;
}

// AFC names toolheads "extruder", "extruder1", ... and derives the toolhead index from the name
// itself (AFC_lane.lane_extruder_index): no suffix is 0, otherwise the suffix is the index.
int extruder_index_from_name(const std::string& toolhead)
{
    if (toolhead == "extruder")
        return 0;
    if (toolhead.size() > 8 && toolhead.compare(0, 8, "extruder") == 0)
        return decimal_number(toolhead.substr(8));
    return -1;
}

struct WsEndpoint
{
    std::string host;
    std::string port;
    std::string target;
    bool        secure = false;
};

// Wrap a bare IPv6 literal in brackets for use as a host / authority (Host header, logs).
std::string bracket_host_for_header(const std::string& host)
{
    return host.find(':') != std::string::npos ? "[" + host + "]" : host;
}

bool parse_ws_endpoint(const std::string& base_url, WsEndpoint& endpoint)
{
    if (base_url.empty()) {
        return false;
    }

    std::string url = base_url;
    if (boost::istarts_with(url, "https://")) {
        endpoint.secure = true;
        url             = url.substr(8);
    } else if (boost::istarts_with(url, "http://")) {
        url = url.substr(7);
    }

    auto slash = url.find('/');
    if (slash != std::string::npos) {
        url = url.substr(0, slash);
    }
    if (url.empty()) {
        return false;
    }

    endpoint.host = url;
    endpoint.port = endpoint.secure ? MOONRAKER_DEFAULT_TLS_PORT : MOONRAKER_DEFAULT_PORT;
    if (url.rfind('[', 0) == 0) {
        // Bracketed IPv6 literal, e.g. [fe80::1] or [fe80::1]:7125. Keep the bare address for the
        // resolver/host-name verification; the Host header re-brackets it via bracket_host_for_header.
        const auto close = url.find(']');
        if (close == std::string::npos) {
            return false;
        }
        endpoint.host = url.substr(1, close - 1);
        if (close + 1 < url.size()) {
            if (url[close + 1] != ':') {
                return false;
            }
            endpoint.port = url.substr(close + 2);
        }
    } else if (auto colon = url.rfind(':'); colon != std::string::npos) {
        endpoint.host = url.substr(0, colon);
        endpoint.port = url.substr(colon + 1);
    }

    endpoint.target = "/websocket";
    return !endpoint.host.empty() && !endpoint.port.empty();
}

Slic3r::Http::ProgressFn cancel_when(std::function<bool()> cancelled)
{
    if (!cancelled) {
        return {};
    }
    return [cancelled = std::move(cancelled)](Slic3r::Http::Progress, bool& cancel) { cancel = cancelled(); };
}

uint64_t steady_now_ms()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// Result of a background subscription filament read, handed back to the status stream safely.
struct FilamentRefreshOutcome
{
    uint64_t          generation = 0;
    uint64_t          change_seq = 0;
    std::atomic<bool> done{false};
    std::atomic<bool> success{false};
};

bool extract_plate_gcode(const std::string& archive_path, int plate_index, const boost::filesystem::path& gcode_path)
{
    static const std::regex plate_gcode(R"(Metadata/plate_\d+\.gcode)");

    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!Slic3r::open_zip_reader(&archive, archive_path))
        return false;

    int index = mz_zip_reader_locate_file(&archive, (boost::format(GCODE_FILE_FORMAT) % plate_index).str().c_str(), nullptr, 0);
    if (index < 0) {
        int plates = 0;
        for (mz_uint i = 0, n = mz_zip_reader_get_num_files(&archive); i < n; ++i) {
            mz_zip_archive_file_stat stat;
            if (mz_zip_reader_file_stat(&archive, i, &stat) && std::regex_match(stat.m_filename, plate_gcode)) {
                index = int(i);
                ++plates;
            }
        }
        // Another plate's G-code would print the wrong part
        if (plates != 1)
            index = -1;
    }
    const bool extracted = index >= 0 && Slic3r::extract_zip_entry_to_file(&archive, mz_uint(index), gcode_path);
    Slic3r::close_zip_reader(&archive);
    return extracted;
}

// Klipper reads any uploaded file as G-code, so unless the printer prints 3MF, a .gcode.3mf bundle is uploaded as the
// plate's G-code inside it.
class UploadFile
{
public:
    UploadFile(const std::string& path, const Slic3r::PrintParams& params, bool printer_accepts_3mf) : m_source(path), m_path(path)
    {
        if (!boost::iends_with(path, ".3mf"))
            return;
        if (printer_accepts_3mf) {
            m_sends_bundle = true;
            return;
        }
        m_path.clear();
        m_failed = true;
        boost::system::error_code ec;
        const boost::filesystem::path temp_dir = boost::filesystem::temp_directory_path(ec);
        const boost::filesystem::path name     = ec ? boost::filesystem::path() :
                                                      boost::filesystem::unique_path("orca-upload-%%%%-%%%%-%%%%.gcode", ec);
        if (ec) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: no temp file to extract the plate G-code to: " << ec.message();
            return;
        }
        m_extracted = temp_dir / name;
        // plate_index is read only for a bundle, because the verify uploads leave it unset
        if (!extract_plate_gcode(path, params.plate_index, m_extracted)) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: no G-code for plate " << params.plate_index << " in " << path;
            return;
        }
        m_path   = m_extracted.string();
        m_failed = false;
    }
    ~UploadFile()
    {
        if (!m_extracted.empty()) {
            boost::system::error_code ec;
            boost::filesystem::remove(m_extracted, ec);
        }
    }
    UploadFile(const UploadFile&)            = delete;
    UploadFile& operator=(const UploadFile&) = delete;

    // ok() is false when a bundle's plate G-code could not be extracted.
    bool               ok() const { return !m_failed; }
    const std::string& path() const { return m_path; }

    std::string upload_name(std::string name) const
    {
        if (name.empty())
            name = boost::filesystem::path(m_source).filename().string();
        for (const char* extension : {".3mf", ".gcode"})
            if (boost::iends_with(name, extension))
                name.erase(name.size() - std::strlen(extension));
        // Klipper's print start can't take # ; * or control characters, newer curl uploads " as %22, and / \ would make
        // the name a path
        std::replace_if(name.begin(), name.end(), [](char c) {
            const auto byte = static_cast<unsigned char>(c);
            return byte < 0x20 || byte == 0x7F || std::string_view("\"#;*/\\").find(c) != std::string_view::npos;
        }, '_');
        // A leading dot hides the file in Fluidd and Mainsail, and a leading space may be trimmed from the stored name
        name.erase(0, name.find_first_not_of(". "));
        // Printer file systems allow 255 bytes per name
        const std::size_t max_stem = 255 - std::strlen(".gcode.3mf");
        if (name.size() > max_stem) {
            std::size_t cut = max_stem;
            while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80)
                --cut;
            name.resize(cut);
        }
        if (name.empty())
            name = "print";
        // A bundle is named .gcode.3mf, as the print host upload names it
        return name + (m_sends_bundle ? ".gcode.3mf" : ".gcode");
    }

private:
    std::string             m_source;
    std::string             m_path;
    boost::filesystem::path m_extracted;
    bool                    m_sends_bundle = false;
    bool                    m_failed       = false;
};

} // namespace

namespace Slic3r {

const std::string MoonrakerPrinterAgent_VERSION = "1.0.0";

namespace {

// Releases the agent's in-flight filament fetch slot on every exit path.
struct FilamentFetchSlotGuard
{
    MoonrakerPrinterAgent* owner;
    explicit FilamentFetchSlotGuard(MoonrakerPrinterAgent& agent) noexcept : owner(&agent) {}
    FilamentFetchSlotGuard(FilamentFetchSlotGuard&& other) noexcept : owner(other.owner) { other.owner = nullptr; }
    FilamentFetchSlotGuard(const FilamentFetchSlotGuard&)            = delete;
    FilamentFetchSlotGuard& operator=(const FilamentFetchSlotGuard&) = delete;
    FilamentFetchSlotGuard& operator=(FilamentFetchSlotGuard&&)      = delete;
    ~FilamentFetchSlotGuard() { if (owner) owner->release_fetch_slot(); }
};

// Releases the agent's in-flight file-operation slot on every exit path.
struct FileOperationSlotGuard
{
    MoonrakerPrinterAgent* owner;
    explicit FileOperationSlotGuard(MoonrakerPrinterAgent& agent) noexcept : owner(&agent) {}
    FileOperationSlotGuard(FileOperationSlotGuard&& other) noexcept : owner(other.owner) { other.owner = nullptr; }
    FileOperationSlotGuard(const FileOperationSlotGuard&)            = delete;
    FileOperationSlotGuard& operator=(const FileOperationSlotGuard&) = delete;
    FileOperationSlotGuard& operator=(FileOperationSlotGuard&&)      = delete;
    ~FileOperationSlotGuard() { if (owner) owner->release_file_operation_slot(); }
};

// nlohmann::json::value() returns the default only when the key is absent; a present but
// null/wrong-typed value throws. Firmware JSON is untrusted, so read defensively.
int read_int_or(const nlohmann::json& obj, const char* key, int fallback)
{
    auto it = obj.find(key);
    if (it == obj.end()) {
        return fallback;
    }
    if (it->is_number_integer()) {
        return it->get<int>();
    }
    // Firmware may report an integral field as a JSON float (e.g. 2.0). Accept it only when it
    // has no fractional part, so a genuinely fractional value falls back instead of truncating.
    if (it->is_number_float()) {
        const double value = it->get<double>();
        if (value == std::floor(value)) {
            return static_cast<int>(value);
        }
    }
    return fallback;
}

// Ranks a candidate that declares no usable colour behind every candidate that does, while
// still leaving it ahead of no match at all. The largest real distance is 3 * 255^2 = 195075.
constexpr unsigned int UNRANKED_COLOR_DISTANCE = 0xfffffffeu;

// filament_vendor of the presets Orca ships in OrcaFilamentLibrary, set in that library's own
// filament/base/fdm_filament_common.json, so every "Generic ..." preset inherits it.
constexpr const char* GENERIC_FILAMENT_VENDOR = "Generic";

// Safely access a parallel array by index, returning a fallback if out of bounds.
template<typename T>
T safe_at(const std::vector<T>& vec, int index, const T& fallback)
{
    return (index >= 0 && index < static_cast<int>(vec.size())) ? vec[index] : fallback;
}

// Parse the RRGGBB part of a colour into 0xRRGGBB, skipping a leading '#' and
// dropping any alpha channel. Returns false rather than letting std::stoul throw
// on an empty or malformed value.
bool parse_rgb(const std::string& value, unsigned int& out)
{
    const size_t hash_pos = value.find('#');
    std::string  digits   = value.substr(hash_pos != std::string::npos ? hash_pos + 1 : 0);
    if (digits.size() > 6)
        digits.resize(6);
    if (digits.size() != 6)
        return false;
    for (char c : digits) {
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            return false;
    }
    out = static_cast<unsigned int>(std::stoul(digits, nullptr, 16));
    return true;
}

// Case-insensitive whole-word search. The needle must not be flanked by alphanumeric
// characters, so "CF" matches "PETG-CF" and "PLA CF" but not "Scaffold" or "CF10". When
// trailing_digits is set, a digit run after the needle belongs to the same word, so "CF"
// also matches "PA12-CF10" while "CFX" stays a different product.
bool contains_word_ci(const std::string& haystack, const std::string& needle, bool trailing_digits = false)
{
    if (needle.empty() || needle.size() > haystack.size())
        return false;

    const auto equal_ci = [](unsigned char a, unsigned char b) { return std::toupper(a) == std::toupper(b); };
    const auto is_word  = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };

    for (auto it = haystack.begin(); it != haystack.end(); ++it) {
        it = std::search(it, haystack.end(), needle.begin(), needle.end(), equal_ci);
        if (it == haystack.end())
            return false;

        auto after = it + static_cast<std::string::difference_type>(needle.size());
        if (trailing_digits)
            while (after != haystack.end() && std::isdigit(static_cast<unsigned char>(*after)) != 0)
                ++after;

        const bool left_ok  = it == haystack.begin() || !is_word(*(it - 1));
        const bool right_ok = after == haystack.end() || !is_word(*after);
        if (left_ok && right_ok)
            return true;
    }
    return false;
}

// A tag reports the fibre loading in its sub type ("CF10", "GF30"), while the material types in
// MaterialType::all() and the profile names only ever say CF or GF. Expects upper case input.
std::string normalize_fibre_sub_type(const std::string& sub)
{
    for (const char* fibre : {"CF", "GF"}) {
        const std::string prefix = fibre;
        if (sub.size() >= prefix.size() && sub.compare(0, prefix.size(), prefix) == 0 &&
            std::all_of(sub.begin() + static_cast<std::string::difference_type>(prefix.size()), sub.end(),
                        [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
            return prefix;
    }
    return sub;
}

// Like contains_word_ci, but a trailing digit run belongs to the same word, so a CF sub type
// matches a "PA12-CF10" preset as well as "PA12-CF".
bool contains_sub_type_ci(const std::string& haystack, const std::string& needle)
{
    return contains_word_ci(haystack, needle, true);
}

// Tags written by older tools (or as a workaround) carry the full product name in the vendor
// field, e.g. vendor "Anycubic PLA Basic" with an empty sub type, while profiles may use either
// "Anycubic" or "Anycubic PLA Basic". Treat the vendors as matching when they are equal or when
// either contains the other as whole words, ignoring case.
bool vendor_matches(const std::string& tag_vendor, const std::string& profile_vendor)
{
    if (tag_vendor.empty() || profile_vendor.empty())
        return false;
    return contains_word_ci(tag_vendor, profile_vendor) || contains_word_ci(profile_vendor, tag_vendor);
}
// Rank the visible, compatible base presets of one filament type by colour distance, preferring a
// name that carries the spool's sub type. Candidates are limited to vendor_filter, which nothing
// matches when it is empty; tag_vendor is the tag's own vendor field, which a legacy tag uses to
// name the variant.
std::string closest_preset_by_colour(const PresetCollection& filaments, const std::string& vendor_filter,
                                     const std::string& tag_vendor, const std::string& filament_type,
                                     const std::string& sub_wanted, unsigned int target_color_value)
{
    std::string  best_match_id       = "";
    unsigned int best_color_distance = 0xffffffffu;
    bool         best_matches_sub    = false;

    for (const auto& p : filaments.get_presets()) {
        // Only a base preset can be loaded: sync_ams_list() resolves a filament_id to the first
        // base preset carrying it, so a derived copy never loads and could outrank its parent.
        if (p.is_visible && p.is_compatible && filaments.get_preset_base(p) == &p && !p.filament_id.empty() &&
            vendor_matches(vendor_filter, p.config.opt_string("filament_vendor", 0u)) &&
            p.config.opt_string("filament_type", 0u) == filament_type) {
            // A profile that specifies no colour, or one that cannot be parsed, is unranked: it
            // is kept as a last resort rather than scored as black, which would otherwise let a
            // colourless profile win every dark spool and beat profiles that do declare a colour.
            std::string  p_color       = p.config.opt_string("default_filament_colour", 0u);
            unsigned int p_color_value = 0;
            unsigned int distance      = UNRANKED_COLOR_DISTANCE;
            if (parse_rgb(p_color, p_color_value)) {
                // Euclidean colour distance in RGB space
                const int dr = ((target_color_value & 0xff) - (p_color_value & 0xff));
                const int dg = (((target_color_value >> 8) & 0xff) - ((p_color_value >> 8) & 0xff));
                const int db = (((target_color_value >> 16) & 0xff) - ((p_color_value >> 16) & 0xff));
                distance      = static_cast<unsigned int>(dr * dr + dg * dg + db * db);
            }

            // Variants (Matte, Silk, Basic, Eco, ...) are not filament_type values -- the
            // profiles carry them in the preset name, so "Snapmaker PLA Matte" and
            // "Snapmaker PLA Basic" are both vendor Snapmaker, type PLA. Prefer a candidate
            // whose name mentions the spool's sub type, and rank by colour within that
            // preference, so a matte spool stops resolving to whichever variant happens to
            // sit nearest in colour.
            // A profile's own filament_subtype counts too. When the tag has no sub type, a
            // legacy tag may still name the variant in its vendor field ("Anycubic PLA Silk"),
            // so look for the profile's subtype, or the whole tag vendor, there instead.
            const std::string p_sub = p.config.has("filament_subtype") ? p.config.opt_string("filament_subtype", 0u) : std::string();
            const bool matches_sub  = !sub_wanted.empty() ?
                                          (contains_sub_type_ci(p.name, sub_wanted) || contains_sub_type_ci(p_sub, sub_wanted)) :
                                          (contains_word_ci(tag_vendor, p_sub) || contains_word_ci(p.name, tag_vendor) ||
                                           contains_word_ci(tag_vendor, p.name));
            if (best_matches_sub && !matches_sub)
                continue;

            if ((matches_sub && !best_matches_sub) || distance < best_color_distance) {
                best_color_distance = distance;
                best_match_id       = p.filament_id;
                best_matches_sub    = matches_sub;
            }
        }
    }
    return best_match_id;
}


// Klipper's state as webhooks and Moonraker's klippy_state name it; none for a word of another kind.
std::optional<MoonrakerOpcp::Klippy> klippy_from_text(const std::string& state)
{
    using MoonrakerOpcp::Klippy;
    static const std::map<std::string, Klippy> states = {{"ready", Klippy::ready},
                                                         {"startup", Klippy::startup},
                                                         {"shutdown", Klippy::shutdown},
                                                         {"error", Klippy::error},
                                                         {"disconnected", Klippy::disconnected}};
    const auto found = states.find(state);
    return found != states.end() ? std::make_optional(found->second) : std::nullopt;
}

// Has the device read these messages now, for a caller that cannot wait for them to arrive the usual way. On the main
// thread, and with no lock of the agent held: the app may ask the agent something while it reads.
void hand_over(MachineObject& device, const std::vector<std::string>& messages)
{
    // A manifest names a model, which is looked up among the installed ones; these may have been loaded only lately
    auto* app = dynamic_cast<GUI::GUI_App*>(wxTheApp);
    if (app != nullptr && app->preset_bundle != nullptr)
        DevPrinterConfigUtil::set_installed_printer_models(*app->preset_bundle);
    for (const std::string& message : messages)
        device.parse_json("lan", message);
}

// The command a request names, "print.set_fan", for the log.
std::string command_name(const nlohmann::json& request)
{
    for (const auto& category : request.items()) {
        if (const std::string name = MoonrakerPrinterAgent::safe_json_string(category.value(), "command"); !name.empty()) {
            return category.key() + "." + name;
        }
    }
    return "a request without a command";
}

std::string map_moonraker_state(std::string state)
{
    boost::algorithm::to_lower(state);
    if (state == "printing") {
        return "RUNNING";
    }
    if (state == "paused") {
        return "PAUSE";
    }
    if (state == "complete") {
        return "FINISH";
    }
    if (state == "error" || state == "cancelled") {
        return "FAILED";
    }
    return "IDLE";
}

// An index of a lane_data entry: AFC writes "lane" as a numeric string and "extruder_index" as a number, and documents
// both as strings. -1 when it is missing or not a number.
int lane_data_index(const nlohmann::json& lane, const char* key)
{
    const auto index = lane.find(key);
    if (index == lane.end())
        return -1;
    try {
        return std::max(-1, std::stoi(index->is_string() ? index->get<std::string>() : index->dump()));
    } catch (const std::exception&) {
        return -1;
    }
}

// Moonraker's file API names a root ("gcodes", "timelapse") and takes paths relative to it.
std::string moonraker_file_root(PrinterFileRoot root)
{
    return root == PrinterFileRoot::Timelapse ? "timelapse" : "gcodes";
}

std::string strip_file_path(std::string path)
{
    const std::size_t first = path.find_first_not_of('/');
    if (first == std::string::npos)
        return {};
    path.erase(0, first);
    while (!path.empty() && path.back() == '/')
        path.pop_back();
    return path;
}

std::string moonraker_rooted_path(PrinterFileRoot root, const std::string& path)
{
    const std::string relative = strip_file_path(path);
    return relative.empty() ? moonraker_file_root(root) : moonraker_file_root(root) + "/" + relative;
}

// Percent-encodes each path segment as UTF-8, keeping the separators that Moonraker's
// file paths use. A '+' is encoded, so a query value never reads as a space.
std::string encode_file_path(const std::string& path)
{
    std::string encoded;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::string segment = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        encoded += Http::url_encode(segment);
        if (slash == std::string::npos)
            break;
        encoded += '/';
        start = slash + 1;
    }
    return encoded;
}

bool file_connection_ready(const std::string& base_url, const std::string& connected_dev_id, const std::string& dev_id)
{
    return !base_url.empty() && (connected_dev_id.empty() || dev_id.empty() || connected_dev_id == dev_id);
}

std::uint64_t json_file_size(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
        return 0;
    if (it->is_number_unsigned())
        return it->get<std::uint64_t>();
    if (it->is_number_integer()) {
        const std::int64_t value = it->get<std::int64_t>();
        return value > 0 ? static_cast<std::uint64_t>(value) : 0;
    }
    if (it->is_number_float()) {
        const double value = it->get<double>();
        return std::isfinite(value) && value > 0.0 ? static_cast<std::uint64_t>(value) : 0;
    }
    return 0;
}

std::int64_t json_file_modified(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number())
        return 0;
    const double value = it->get<double>();
    return std::isfinite(value) && value >= 0.0 ? static_cast<std::int64_t>(value) : 0;
}

// Unwraps Moonraker's {"result": {...}} to the result object. Older endpoints answer
// with the object itself.
bool parse_moonraker_file_json(const std::string& body, nlohmann::json& result)
{
    result = nlohmann::json::parse(body, nullptr, false, true);
    if (result.is_discarded() || !result.is_object())
        return false;
    if (const auto wrapped = result.find("result"); wrapped != result.end()) {
        if (!wrapped->is_object())
            return false;
        result = *wrapped;
    }
    return true;
}

bool parse_moonraker_directory_json(const nlohmann::json& result, const std::string& relative_dir,
                                    std::vector<PrinterFileEntry>& entries)
{
    entries.clear();
    if (!result.is_object() || (!result.contains("dirs") && !result.contains("files")))
        return false;
    const auto add = [&](const char* array_key, const char* name_key, bool is_dir) {
        const auto array = result.find(array_key);
        if (array == result.end())
            return true;
        if (!array->is_array())
            return false;
        for (const nlohmann::json& item : *array) {
            if (!item.is_object())
                continue;
            const auto name_it = item.find(name_key);
            if (name_it == item.end() || !name_it->is_string())
                continue;
            const std::string name = name_it->get<std::string>();
            if (name.empty())
                continue;
            PrinterFileEntry entry;
            entry.name     = name;
            entry.path     = relative_dir.empty() ? name : relative_dir + "/" + name;
            entry.size     = json_file_size(item, "size");
            entry.modified = json_file_modified(item, "modified");
            entry.is_dir   = is_dir;
            entries.push_back(std::move(entry));
        }
        return true;
    };
    return add("dirs", "dirname", true) && add("files", "filename", false);
}

bool parse_moonraker_metadata_json(const nlohmann::json& result, PrinterFileMetadata& meta)
{
    meta = PrinterFileMetadata{};
    if (!result.is_object())
        return false;
    double value = 0.0;
    const auto read_number = [&](const char* key, double& out) {
        const auto it = result.find(key);
        if (it == result.end() || !it->is_number())
            return false;
        out = it->get<double>();
        return std::isfinite(out);
    };
    if (read_number("estimated_time", value) && value >= 0.0 && value <= static_cast<double>(std::numeric_limits<int>::max()))
        meta.estimated_time = static_cast<int>(value);
    if (read_number("filament_total", value))
        meta.filament_total = value;
    if (read_number("filament_weight_total", value))
        meta.filament_weight = value;
    if (const auto plates = result.find("plates"); plates != result.end() && plates->is_array()) {
        for (const nlohmann::json& plate : *plates) {
            if (plate.is_number_unsigned()) {
                const std::uint64_t n = plate.get<std::uint64_t>();
                if (n >= 1 && n <= static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
                    meta.plates.push_back(static_cast<int>(n));
            } else if (plate.is_number_integer()) {
                const std::int64_t n = plate.get<std::int64_t>();
                if (n >= 1 && n <= std::numeric_limits<int>::max())
                    meta.plates.push_back(static_cast<int>(n));
            }
        }
    }
    return true;
}

} // namespace

MoonrakerPrinterAgent::MoonrakerPrinterAgent(std::string log_dir) : m_cloud_agent(nullptr) { (void) log_dir; }

MoonrakerPrinterAgent::~MoonrakerPrinterAgent() { shutdown(); }

void MoonrakerPrinterAgent::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(fetch_lifecycle_mutex);
        if (shutting_down.exchange(true)) {
            return;
        }
    }
    {
        std::lock_guard<std::mutex> lock(callback_guard->mutex);
        callback_guard->alive = false;
    }
    {
        std::shared_ptr<FileDispatcher> dispatcher;
        {
            std::lock_guard<std::recursive_mutex> lock(state_mutex);
            dispatcher = std::move(file_dispatcher);
        }
        if (dispatcher)
            dispatcher->clear();
    }
    tool_select_tracker.reset();
    {
        std::lock_guard<std::mutex> lock(m_report_gate->mutex);
        m_report_gate->agent = nullptr;
    }

    // Stop the producers before waiting on in-flight fetches.
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        const uint64_t generation = ++connect_generation;
        file_generation->store(generation, std::memory_order_release);
    }
    if (connect_thread.joinable()) {
        connect_thread.join();
    }
    stop_status_stream();
    if (job_thumbnail_task.valid())
        job_thumbnail_task.wait();
    {
        std::lock_guard<std::mutex> lock(cmd_mutex);
        cmd_stop = true; // The worker then sends nothing more, and only answers what is still queued
    }
    cmd_cv.notify_one();
    if (cmd_thread.joinable()) {
        cmd_thread.join();
    }

    {
        std::unique_lock<std::mutex> lock(fetch_lifecycle_mutex);
        fetch_done_cv.wait(lock, [this] {
            return filament_fetch_in_flight.load() == 0 && file_operations_in_flight.load() == 0;
        });
    }

    // Fetches read device_info without the lock; clear it once none can run.
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        device_info = MoonrakerDeviceInfo{};
    }
}

void MoonrakerPrinterAgent::enqueue_command(std::function<void()> fn, std::function<void()> on_shutdown)
{
    {
        std::lock_guard<std::mutex> lock(cmd_mutex);
        if (cmd_stop) {
            return;
        }
        if (!cmd_thread.joinable()) {
            cmd_thread = std::thread(&MoonrakerPrinterAgent::run_command_worker, this);
        }
        cmd_queue.push_back({std::move(fn), std::move(on_shutdown)});
    }
    cmd_cv.notify_one();
}

void MoonrakerPrinterAgent::drop_queued_commands()
{
    std::lock_guard<std::mutex> lock(cmd_mutex);
    cmd_queue.erase(std::remove_if(cmd_queue.begin(), cmd_queue.end(),
                                   [](const QueuedCommand& command) { return !command.on_shutdown; }),
                    cmd_queue.end());
}

void MoonrakerPrinterAgent::run_command_worker()
{
    for (;;) {
        std::function<void()> command;
        {
            std::unique_lock<std::mutex> lock(cmd_mutex);
            cmd_cv.wait(lock, [this] { return cmd_stop || !cmd_queue.empty(); });
            if (cmd_stop && cmd_queue.empty()) {
                return;
            }
            command = std::move(cmd_stop ? cmd_queue.front().on_shutdown : cmd_queue.front().run);
            cmd_queue.pop_front();
        }
        if (!command) {
            continue;
        }
        // why: an exception escaping a worker thread is std::terminate; the old synchronous
        // path at least ran under wx's unhandled-exception hook. nlohmann dump() can throw
        // on invalid UTF-8 smuggled in via custom g-code.
        try {
            command();
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: queued command failed: " << e.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: queued command failed: unknown exception";
        }
    }
}

AgentInfo MoonrakerPrinterAgent::get_agent_info_static()
{
    return AgentInfo{MOONRAKER_PRINTER_AGENT_ID, "Moonraker", MoonrakerPrinterAgent_VERSION, "Klipper/Moonraker printer agent"};
}

void MoonrakerPrinterAgent::set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    m_cloud_agent = cloud;
}

int MoonrakerPrinterAgent::send_message(std::string dev_id, std::string json_str, int qos, int flag)
{
    (void) qos;
    (void) flag;
    return handle_request(dev_id, json_str);
}

int MoonrakerPrinterAgent::send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag)
{
    (void) qos;
    (void) flag;
    return handle_request(dev_id, json_str);
}

int MoonrakerPrinterAgent::connect_printer(const PrinterConnectionParams& params)
{
    if (params.dev_id.empty() || params.host.empty()) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: connect_printer missing dev_id or dev_ip";
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    ConnectionSettings connection;
    uint64_t gen;
    std::thread previous_connect_thread;
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        sync_subscription.store(wxTheApp != nullptr && GUI::wxGetApp().app_config != nullptr &&
                                    GUI::wxGetApp().app_config->get_bool("use_printer_agents"),
                                std::memory_order_relaxed);
        init_device_info(params);
        gen = ++connect_generation;
        file_generation->store(gen, std::memory_order_release);
        connection.dev_id   = device_info.dev_id;
        connection.base_url = device_info.base_url;
        connection.api_key  = device_info.api_key;
        connection.use_ssl  = device_info.use_ssl;
        connection.ca_file  = device_info.ca_file;
        if (connect_thread.joinable()) {
            previous_connect_thread = std::move(connect_thread);
        }
    }

    // Join the previous connection worker before stopping the stream: it may be
    // just about to start that stream after completing its HTTP setup.
    if (previous_connect_thread.joinable()) {
        previous_connect_thread.join();
    }
    wait_for_running_callback();
    tool_select_tracker.reset();
    stop_status_stream();
    clear_job_thumbnail();
    drop_queued_commands();
    reports_filament_level.store(false);
    {
        // Both at once, and only now that the old connection's threads have ended: what they queued belongs to the
        // old generation, and nothing of the old printer is left for the new one.
        std::lock_guard<std::mutex>           gate_lock(m_report_gate->mutex);
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        ++m_report_gate->generation;
        m_printer           = MoonrakerOpcp::PrinterState{};
        m_settings          = nullptr;
        m_sent_capabilities = nullptr;
        m_printer_there     = false;
        m_identified_device.clear();
    }
    ws_last_emit_ms.store(0);
    ws_last_dispatch_ms.store(0);
    ams_last_fetch_ms.store(0);
    last_print_state.clear();

    // Launch connection in background thread (capture by value to avoid data races)
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        connect_thread = std::thread([this, dev_id = params.dev_id, connection = std::move(connection), gen]() mutable {
            perform_connection_async(dev_id, std::move(connection), gen);
        });
    }

    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::disconnect_printer()
{
    std::thread previous_connect_thread;
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        device_info = MoonrakerDeviceInfo{};
        const uint64_t generation = ++connect_generation;  // Invalidate any in-flight connection
        file_generation->store(generation, std::memory_order_release);
        if (connect_thread.joinable()) {
            previous_connect_thread = std::move(connect_thread);
        }
    }

    // The connection worker may have started a stream immediately before it was
    // invalidated, so join it before the final stream shutdown.
    if (previous_connect_thread.joinable()) {
        previous_connect_thread.join();
    }
    wait_for_running_callback();
    tool_select_tracker.reset();
    {
        std::lock_guard<std::mutex> lock(camera_mutex);
        cameras.clear();
        selected_camera_index = 0;
    }
    stop_status_stream();
    clear_job_thumbnail();
    {
        // After the stream has ended, so that its last report counts as an old one
        std::lock_guard<std::mutex>           gate_lock(m_report_gate->mutex);
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        ++m_report_gate->generation;
        m_printer_there = false;
        m_identified_device.clear();
    }
    drop_queued_commands();
    return BAMBU_NETWORK_SUCCESS;
}

void MoonrakerPrinterAgent::wait_for_running_callback() const
{
    std::lock_guard<std::mutex> lock(callback_guard->mutex);
}

bool MoonrakerPrinterAgent::start_discovery(bool start, bool sending)
{
    (void) sending;
    if (start) {
        announce_printhost_device();
    }
    return true;
}

int MoonrakerPrinterAgent::bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect)
{
    (void) sec_link;

    // The binding target is the address the user entered. device_info may still describe the
    // printer the agent was connected to before, so its identity must not be used for another
    // address. Split it the way the input dialog stores the print host and port, then derive
    // the dev_id the same way GUI_App::select_machine does.
    std::string port;
    std::string host = Http::get_host_from_url(dev_ip, &port);
    const std::string dev_id = MachineObject::dev_id_from_address(host, port);

    detect.dev_id       = dev_id;
    detect.dev_name     = dev_id;
    detect.model_id.clear();
    detect.version.clear();
    detect.connect_type = "lan";
    detect.bind_state   = "free";

    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_server_callback(OnServerErrFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_server_err_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

std::string MoonrakerPrinterAgent::get_user_selected_machine()
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    return selected_machine;
}

int MoonrakerPrinterAgent::set_user_selected_machine(std::string dev_id)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    selected_machine = dev_id;
    return BAMBU_NETWORK_SUCCESS;
}

std::string MoonrakerPrinterAgent::get_printer_web_url(const std::string& dev_id) const
{
    std::lock_guard<std::recursive_mutex> lock(connect_mutex);
    if (device_info.dev_id.empty() || dev_id != device_info.dev_id || device_info.dev_ip.empty())
        return {};

    // IPv6 literals need brackets; a host that already has them is left alone.
    std::string host = device_info.dev_ip;
    if (host.front() != '[' && host.find(':') != std::string::npos)
        host = "[" + host + "]";

    return (device_info.use_ssl ? "https://" : "http://") + host +
           (device_info.port.empty() ? "" : ":" + device_info.port);
}

int MoonrakerPrinterAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    // Moonraker has no cloud print path; report honestly instead of a false success
    // (the LAN path goes through start_local_print).
    (void) params;
    (void) update_fn;
    (void) cancel_fn;
    (void) wait_fn;
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int MoonrakerPrinterAgent::start_local_print_with_record(PrintParams      params,
                                                         OnUpdateStatusFn update_fn,
                                                         WasCancelledFn   cancel_fn,
                                                         OnWaitFn         wait_fn)
{
    // No record/cloud variant for Moonraker; the LAN path goes through start_local_print.
    (void) params;
    (void) update_fn;
    (void) cancel_fn;
    (void) wait_fn;
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int MoonrakerPrinterAgent::start_send_gcode_to_sdcard(PrintParams      params,
                                                      OnUpdateStatusFn update_fn,
                                                      WasCancelledFn   cancel_fn,
                                                      OnWaitFn         wait_fn)
{
    (void) wait_fn;
    const ConnectionSettings connection = get_connection_settings();

    if (update_fn)
        update_fn(PrintingStageCreate, 0, _u8L("Preparing..."));

    UploadFile file(params.filename, params, accepts_3mf());
    if (!file.ok()) {
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    // Upload only, don't start print
    const std::string directory = supports_upload_directories() ? params.ftp_folder : std::string{};
    if (!upload_gcode(file.path(), file.upload_name(params.project_name), directory,
                      connection.base_url, connection.api_key, update_fn, cancel_fn)) {
        return BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, _u8L("File uploaded"));
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    const ConnectionSettings connection = get_connection_settings();
    if (update_fn)
        update_fn(PrintingStageCreate, 0, _u8L("Preparing..."));

    // Check cancellation
    if (cancel_fn && cancel_fn()) {
        return BAMBU_NETWORK_ERR_CANCELED;
    }
    // Determine the G-code file to upload
    // params.filename may be .3mf, params.dst_file contains actual G-code
    std::string gcode_path = params.filename;
    if (!params.dst_file.empty()) {
        gcode_path = params.dst_file;
    }

    namespace fs = boost::filesystem;
    fs::path source_path(gcode_path);
    if (!fs::exists(source_path)) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: G-code file does not exist: " << gcode_path;
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    UploadFile file(gcode_path, params, accepts_3mf());
    if (!file.ok()) {
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    }

    const std::string upload_filename = file.upload_name(params.project_name);
    const std::string directory = supports_upload_directories() ? params.ftp_folder : std::string{};

    // Upload file
    if (update_fn)
        update_fn(PrintingStageUpload, 0, _u8L("Uploading G-code..."));
    if (!upload_gcode(file.path(), upload_filename, directory, connection.base_url, connection.api_key, update_fn, cancel_fn)) {
        return BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED;
    }

    // Check cancellation
    if (cancel_fn && cancel_fn()) {
        return BAMBU_NETWORK_ERR_CANCELED;
    }

    if (update_fn)
        update_fn(PrintingStageSending, 0, _u8L("Starting print..."));
    const std::string remote_path = directory.empty() ? upload_filename : directory + '/' + upload_filename;
    if (!print_uploaded_file(params, remote_path)) {
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, _u8L("Print started"));
    return BAMBU_NETWORK_SUCCESS;
}

bool MoonrakerPrinterAgent::print_uploaded_file(const PrintParams& /*params*/, const std::string& filename)
{
    // Let Moonraker handle print startup, including printer-specific preparation.
    const ConnectionSettings connection = get_connection_settings();
    std::string response;
    return send_jsonrpc_command(connection, nlohmann::json{{"filename", filename}}, response);
}

bool MoonrakerPrinterAgent::accepts_3mf() const
{
    const PresetBundle*     bundle  = GUI::wxGetApp().preset_bundle;
    const ConfigOptionBool* use_3mf = bundle ? bundle->printers.get_edited_preset().config.option<ConfigOptionBool>("use_3mf") : nullptr;
    return use_3mf != nullptr && use_3mf->value;
}

int MoonrakerPrinterAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    // Printing a file straight from the printer's storage is not implemented; say so
    // instead of reporting success for a no-op.
    (void) params;
    (void) update_fn;
    (void) cancel_fn;
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

PrinterFileCapabilities MoonrakerPrinterAgent::file_capabilities(const std::string& /*dev_id*/) const
{
    // Moonraker's HTTP file manager lists directories, serves files and thumbnails, reads G-code
    // metadata, deletes files, and supports move/mkdir/rmdir on the gcodes root. It has no
    // current-project file endpoint and no batch metadata or delete.
    PrinterFileCapabilities capabilities;
    capabilities.list         = true;
    capabilities.thumbnail    = true;
    capabilities.read         = true;
    capabilities.remove       = true;
    capabilities.metadata     = true;
    capabilities.read_project = false;
    capabilities.move         = true;
    capabilities.mkdir        = true;
    capabilities.rmdir        = true;
    capabilities.directories  = true;
    return capabilities;
}

PrinterStorageActions MoonrakerPrinterAgent::storage_actions(const std::string& /*dev_id*/) const
{
    // A stored-path print needs start_sdcard_print(), which this agent does not implement, and
    // Moonraker has no OPCP print-history or timelapse-space command behind these actions.
    return {};
}

MoonrakerPrinterAgent::FileApiReply MoonrakerPrinterAgent::file_api_request(
    const ConnectionSettings& connection, const std::string& method, const std::string& url, const std::string& json_body,
    long timeout_max, std::size_t max_bytes, const std::string& range, const std::function<bool()>& cancelled)
{
    FileApiReply reply;
    if (cancelled && cancelled()) {
        reply.cancelled = true;
        return reply;
    }
    Http http = method == "POST" ? Http::post(url) : method == "DELETE" ? Http::del(url) : Http::get(url);
    configure_http(http, connection);
    if (!connection.api_key.empty())
        http.header("X-Api-Key", connection.api_key);
    // A file request carries the API key; do not follow a redirect that could pass it to another host.
    http.follow_redirects(false);
    http.timeout_connect(5).timeout_max(timeout_max);
    if (max_bytes > 0)
        http.size_limit(max_bytes);
    if (!range.empty())
        http.set_range(range);
    if (method == "POST") {
        http.header("Content-Type", "application/json");
        http.set_post_body(json_body);
    }
    if (cancelled) {
        http.on_progress([&](Http::Progress, bool& cancel) {
            if (cancelled()) {
                reply.cancelled = true;
                cancel          = true;
            }
        });
    }
    http.on_complete([&](std::string body, unsigned status) {
            reply.status = status;
            reply.body   = std::move(body);
        })
        .on_error([&](std::string body, std::string error, unsigned status) {
            reply.status          = status;
            reply.body            = std::move(body);
            reply.error           = std::move(error);
            reply.transport_error = status == 0;
        })
        .perform_sync();
    if (reply.status == 0)
        reply.transport_error = true;
    if (cancelled && cancelled())
        reply.cancelled = true;
    return reply;
}

int MoonrakerPrinterAgent::file_api_result(const FileApiReply& reply)
{
    if (reply.cancelled)
        return BAMBU_NETWORK_ERR_CANCELED;
    if (reply.status >= 200 && reply.status < 300)
        return BAMBU_NETWORK_SUCCESS;
    if (reply.status == 404)
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    if (reply.transport_error || reply.status == 0)
        return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    if (reply.status >= 300)
        return ORCA_NETWORK_ERR_REQUEST_FAILED;
    return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

std::string MoonrakerPrinterAgent::file_api_reason(const FileApiReply& reply)
{
    if (reply.cancelled)
        return "Cancelled";
    if (!reply.body.empty()) {
        const nlohmann::json parsed = nlohmann::json::parse(reply.body, nullptr, false, true);
        if (!parsed.is_discarded() && parsed.is_object()) {
            if (const auto error_it = parsed.find("error"); error_it != parsed.end()) {
                if (error_it->is_object()) {
                    const auto message_it = error_it->find("message");
                    if (message_it != error_it->end() && message_it->is_string() && !message_it->get<std::string>().empty())
                        return message_it->get<std::string>();
                } else if (error_it->is_string() && !error_it->get<std::string>().empty()) {
                    return error_it->get<std::string>();
                }
            }
            for (const char* key : {"reason", "message"}) {
                const auto it = parsed.find(key);
                if (it != parsed.end() && it->is_string() && !it->get<std::string>().empty())
                    return it->get<std::string>();
            }
        }
    }
    if (!reply.error.empty())
        return reply.error;
    if (reply.transport_error || reply.status == 0)
        return "Connection failed";
    return "HTTP " + std::to_string(reply.status);
}

MoonrakerPrinterAgent::FileCallbackRoute MoonrakerPrinterAgent::file_callback_route() const
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    FileCallbackRoute route;
    route.had_dispatcher = file_dispatcher != nullptr;
    route.dispatcher     = file_dispatcher;
    return route;
}

void MoonrakerPrinterAgent::deliver_file_callback(const FileCallbackRoute& route, std::function<void()> fn)
{
    if (!fn)
        return;
    if (!route.had_dispatcher) {
        fn();
        return;
    }
    const std::shared_ptr<FileDispatcher> dispatcher = route.dispatcher.lock();
    if (!dispatcher)
        return; // The dispatcher was cleared after this work began.
    QueueOnMainFn queue;
    if (!dispatcher->take(queue))
        return;
    // Check the dispatcher again when the queued task runs: clearing it after the task was
    // queued must still revoke the callback.
    queue([route, fn = std::move(fn)]() mutable {
        {
            const std::shared_ptr<FileDispatcher> current = route.dispatcher.lock();
            if (!current || !current->active())
                return;
        }
        fn();
    });
}

int MoonrakerPrinterAgent::dispatch_file_change(const std::string& dev_id, const std::string& method, const std::string& path,
                                                const nlohmann::json& body, PrinterFileChangeFn callback)
{
    uint64_t                     generation = 0;
    const ConnectionSettings     connection = connection_snapshot(generation);
    if (!file_connection_ready(connection.base_url, connection.dev_id, dev_id)) {
        PrinterFileChange change;
        change.answered = false;
        change.result   = BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
        change.reason   = "printer is not connected";
        if (callback)
            callback(change);
        return change.result;
    }
    const FileCallbackRoute route = file_callback_route();
    const auto             epoch = file_generation;
    const std::string      url = join_url(connection.base_url, path);
    const std::string      payload = method == "POST" ? body.dump() : std::string();
    const bool started = start_file_operation(generation,
        [connection, method, url, payload, route, epoch, generation, callback = std::move(callback)](
            const std::function<bool()>& cancelled) mutable {
            FileApiReply reply = file_api_request(connection, method, url, payload, 10, 0, {}, cancelled);
            if (cancelled())
                return;
            PrinterFileChange change;
            const int result = file_api_result(reply);
            change.answered = !reply.transport_error && reply.status != 0;
            if (result == BAMBU_NETWORK_SUCCESS) {
                change.result = BAMBU_NETWORK_SUCCESS;
            } else {
                change.result = result;
                change.reason = file_api_reason(reply);
                if (change.answered)
                    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: file change refused: " << change.reason;
                else
                    BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: file change failed: " << change.reason;
            }
            if (cancelled())
                return;
            deliver_file_callback(route, [callback, change, epoch, generation]() {
                if (epoch->load(std::memory_order_acquire) != generation)
                    return;
                if (callback)
                    callback(change);
            });
        });
    return started ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

int MoonrakerPrinterAgent::list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                              std::size_t offset, PrinterFileListFn callback)
{
    uint64_t                 generation = 0;
    const ConnectionSettings connection = connection_snapshot(generation);
    if (!file_connection_ready(connection.base_url, connection.dev_id, dev_id)) {
        if (callback)
            callback(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, {}, false);
        return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    }
    const FileCallbackRoute route = file_callback_route();
    const auto             epoch = file_generation;
    const std::string      relative_path = strip_file_path(path);
    const std::string      url = join_url(connection.base_url, "/server/files/directory?path=" +
                                                               encode_file_path(moonraker_rooted_path(root, relative_path)));
    const bool started = start_file_operation(generation,
        [connection, url, relative_path, offset, route, epoch, generation, callback = std::move(callback)](
            const std::function<bool()>& cancelled) mutable {
            FileApiReply reply = file_api_request(connection, "GET", url, {}, 10, 0, {}, cancelled);
            if (cancelled())
                return;
            int result = file_api_result(reply);
            std::vector<PrinterFileEntry> entries;
            if (result == BAMBU_NETWORK_SUCCESS) {
                nlohmann::json json;
                if (!parse_moonraker_file_json(reply.body, json) || !parse_moonraker_directory_json(json, relative_path, entries))
                    result = BAMBU_NETWORK_ERR_INVALID_RESULT;
            }
            if (result != BAMBU_NETWORK_SUCCESS) {
                entries.clear();
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: file list failed (" << result << "): "
                                           << (result == BAMBU_NETWORK_ERR_INVALID_RESULT ? "invalid response" : file_api_reason(reply));
            } else {
                std::sort(entries.begin(), entries.end(), [](const PrinterFileEntry& a, const PrinterFileEntry& b) {
                    if (a.modified != b.modified)
                        return a.modified > b.modified;
                    if (a.is_dir != b.is_dir)
                        return a.is_dir;
                    return a.path < b.path;
                });
                if (offset >= entries.size())
                    entries.clear();
                else if (offset > 0)
                    entries.erase(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(offset));
            }
            if (cancelled())
                return;
            deliver_file_callback(route, [callback, result, entries = std::move(entries), epoch, generation]() mutable {
                if (epoch->load(std::memory_order_acquire) != generation)
                    return;
                if (callback)
                    callback(result, std::move(entries), false);
            });
        });
    return started ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

int MoonrakerPrinterAgent::get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                                      PrinterFileThumbnailFn callback)
{
    uint64_t                 generation = 0;
    const ConnectionSettings connection = connection_snapshot(generation);
    if (!file_connection_ready(connection.base_url, connection.dev_id, dev_id)) {
        if (callback)
            callback(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, {});
        return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    }
    if (root != PrinterFileRoot::GCodes) {
        // Moonraker's thumbnails come from G-code metadata; a timelapse root has no picture endpoint.
        if (callback)
            callback(BAMBU_NETWORK_SUCCESS, {});
        return BAMBU_NETWORK_SUCCESS;
    }
    const FileCallbackRoute route = file_callback_route();
    const auto             epoch = file_generation;
    const std::string      relative_path = strip_file_path(path);
    const std::string      metadata_url = join_url(connection.base_url, "/server/files/metadata?filename=" + encode_file_path(relative_path));
    const bool started = start_file_operation(generation,
        [connection, metadata_url, relative_path, route, epoch, generation, callback = std::move(callback)](
            const std::function<bool()>& cancelled) mutable {
            FileApiReply reply = file_api_request(connection, "GET", metadata_url, {}, 10, 0, {}, cancelled);
            if (cancelled())
                return;
            int result = file_api_result(reply);
            std::string image;
            bool        image_failed = false;
            if (result == BAMBU_NETWORK_SUCCESS) {
                nlohmann::json metadata;
                if (!parse_moonraker_file_json(reply.body, metadata)) {
                    result = BAMBU_NETWORK_ERR_INVALID_RESULT;
                } else if (const std::string thumbnail = thumbnail_url(metadata, connection.base_url, relative_path); !thumbnail.empty()) {
                    FileApiReply image_reply = file_api_request(connection, "GET", thumbnail, {}, 30, 16 * 1024 * 1024, {}, cancelled);
                    if (cancelled())
                        return;
                    result = file_api_result(image_reply);
                    if (result == BAMBU_NETWORK_SUCCESS) {
                        image = std::move(image_reply.body);
                    } else {
                        image_failed = true;
                        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: thumbnail fetch failed (" << result << "): "
                                                   << file_api_reason(image_reply);
                    }
                }
            }
            if (!image_failed && result != BAMBU_NETWORK_SUCCESS && result != BAMBU_NETWORK_ERR_INVALID_RESULT)
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: thumbnail metadata failed (" << result << "): "
                                           << file_api_reason(reply);
            if (cancelled())
                return;
            deliver_file_callback(route, [callback, result, image = std::move(image), epoch, generation]() mutable {
                if (epoch->load(std::memory_order_acquire) != generation)
                    return;
                if (callback)
                    callback(result, std::move(image));
            });
        });
    return started ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

int MoonrakerPrinterAgent::read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                             std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    uint64_t                 generation = 0;
    const ConnectionSettings connection = connection_snapshot(generation);
    if (!file_connection_ready(connection.base_url, connection.dev_id, dev_id))
        return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    const std::string relative_path = strip_file_path(path);
    if (relative_path.empty())
        return ORCA_NETWORK_ERR_REQUEST_FAILED;
    const std::string url = join_url(connection.base_url, "/server/files/" + moonraker_file_root(root) + "/" +
                                                           encode_file_path(relative_path));
    const auto epoch = file_generation;
    const bool started = start_file_operation(generation,
        [this, connection, url, size, epoch, generation, chunk = std::move(chunk), done = std::move(done)](
            const std::function<bool()>& cancelled) mutable {
            const auto stale = [&] { return cancelled() || epoch->load(std::memory_order_acquire) != generation; };
            // A shutdown drains the worker without calling consumer code; a reconnect cancels the
            // interrupted download so its caller can recover on the new connection.
            const auto finish = [&](int result) {
                if (done && !shutting_down.load())
                    done(result);
            };
            if (stale()) {
                finish(BAMBU_NETWORK_ERR_CANCELED);
                return;
            }
            bool          obsolete           = false;
            bool          consumer_cancelled = false;
            bool          oversized          = false;
            bool          completed          = false;
            unsigned      status             = 0;
            std::string   error_body;
            std::string   error_text;
            std::uint64_t offset = 0;
            Http          http = Http::get(url);
            configure_http(http, connection);
            if (!connection.api_key.empty())
                http.header("X-Api-Key", connection.api_key);
            http.follow_redirects(false);
            // A streamed read has no fixed whole-file timeout; large videos can take arbitrarily long.
            http.timeout_connect(5).timeout_max(0);
            http.on_body_chunk([&](std::string_view data) {
                if (stale()) {
                    obsolete = true;
                    return false;
                }
                const std::size_t count = data.size();
                if (count > size - offset) {
                    oversized = true;
                    return false;
                }
                if (chunk && !chunk(offset, std::string(data))) {
                    consumer_cancelled = true;
                    return false;
                }
                offset += count;
                return true;
            });
            http.on_progress([&](Http::Progress, bool& cancel) {
                if (stale()) {
                    obsolete = true;
                    cancel   = true;
                }
            });
            if (stale()) {
                obsolete = true;
            } else {
                http.on_complete([&](std::string, unsigned http_status) {
                        status    = http_status;
                        completed = http_status >= 200 && http_status < 300;
                    })
                    .on_error([&](std::string body, std::string error, unsigned http_status) {
                        status     = http_status;
                        error_body = std::move(body);
                        error_text = std::move(error);
                    })
                    .perform_sync();
            }
            if (obsolete || stale()) {
                finish(BAMBU_NETWORK_ERR_CANCELED);
                return;
            }
            if (consumer_cancelled || oversized) {
                finish(consumer_cancelled ? BAMBU_NETWORK_ERR_CANCELED : BAMBU_NETWORK_ERR_INVALID_RESULT);
                return;
            }
            int result = BAMBU_NETWORK_SUCCESS;
            if (!completed) {
                FileApiReply reply;
                reply.status          = status;
                reply.body            = std::move(error_body);
                reply.error           = std::move(error_text);
                reply.transport_error = status == 0;
                result                = file_api_result(reply);
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: file read failed (" << result << "): " << file_api_reason(reply);
            } else if (offset < size) {
                result = BAMBU_NETWORK_ERR_INVALID_RESULT;
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: file read failed (" << result << "): short body";
            } else if (size == 0 && chunk) {
                if (stale())
                    result = BAMBU_NETWORK_ERR_CANCELED;
                else if (!chunk(0, std::string()))
                    result = BAMBU_NETWORK_ERR_CANCELED;
            }
            if (stale())
                result = BAMBU_NETWORK_ERR_CANCELED;
            finish(result);
        });
    return started ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

int MoonrakerPrinterAgent::delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                               PrinterFileDeleteFn callback)
{
    uint64_t                 generation = 0;
    const ConnectionSettings connection = connection_snapshot(generation);
    if (!file_connection_ready(connection.base_url, connection.dev_id, dev_id)) {
        if (callback)
            callback(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
        return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    }
    const std::string relative_path = strip_file_path(path);
    if (relative_path.empty()) {
        if (callback)
            callback(ORCA_NETWORK_ERR_REQUEST_FAILED);
        return ORCA_NETWORK_ERR_REQUEST_FAILED;
    }
    const FileCallbackRoute route = file_callback_route();
    const auto             epoch = file_generation;
    const std::string      url = join_url(connection.base_url, "/server/files/" + moonraker_file_root(root) + "/" +
                                                               encode_file_path(relative_path));
    const bool started = start_file_operation(generation,
        [connection, url, route, epoch, generation, callback = std::move(callback)](const std::function<bool()>& cancelled) mutable {
            FileApiReply reply = file_api_request(connection, "DELETE", url, {}, 10, 0, {}, cancelled);
            if (cancelled())
                return;
            const int result = file_api_result(reply);
            if (result != BAMBU_NETWORK_SUCCESS && result != BAMBU_NETWORK_ERR_CANCELED)
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: file delete failed (" << result << "): "
                                           << file_api_reason(reply);
            if (cancelled())
                return;
            deliver_file_callback(route, [callback, result, epoch, generation]() {
                if (epoch->load(std::memory_order_acquire) != generation)
                    return;
                if (callback)
                    callback(result);
            });
        });
    return started ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

int MoonrakerPrinterAgent::get_printer_file_metadata(const std::string& dev_id, const std::string& path,
                                                     PrinterFileMetadataFn callback)
{
    uint64_t                 generation = 0;
    const ConnectionSettings connection = connection_snapshot(generation);
    if (!file_connection_ready(connection.base_url, connection.dev_id, dev_id)) {
        if (callback)
            callback(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, {});
        return BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    }
    const FileCallbackRoute route = file_callback_route();
    const auto             epoch = file_generation;
    const std::string      relative_path = strip_file_path(path);
    const std::string      url = join_url(connection.base_url, "/server/files/metadata?filename=" + encode_file_path(relative_path));
    const bool started = start_file_operation(generation,
        [connection, url, route, epoch, generation, callback = std::move(callback)](const std::function<bool()>& cancelled) mutable {
            FileApiReply reply = file_api_request(connection, "GET", url, {}, 10, 0, {}, cancelled);
            if (cancelled())
                return;
            int result = file_api_result(reply);
            PrinterFileMetadata meta;
            if (result == BAMBU_NETWORK_SUCCESS) {
                nlohmann::json json;
                if (!parse_moonraker_file_json(reply.body, json) || !parse_moonraker_metadata_json(json, meta))
                    result = BAMBU_NETWORK_ERR_INVALID_RESULT;
            } else if (result != BAMBU_NETWORK_ERR_CANCELED) {
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: file metadata failed (" << result << "): "
                                           << file_api_reason(reply);
            }
            if (cancelled())
                return;
            deliver_file_callback(route, [callback, result, meta, epoch, generation]() {
                if (epoch->load(std::memory_order_acquire) != generation)
                    return;
                if (callback)
                    callback(result, meta);
            });
        });
    return started ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
}

int MoonrakerPrinterAgent::move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to,
                                             PrinterFileChangeFn callback)
{
    return dispatch_file_change(dev_id, "POST", "/server/files/move",
                                nlohmann::json{{"source", moonraker_rooted_path(PrinterFileRoot::GCodes, path)},
                                               {"dest", moonraker_rooted_path(PrinterFileRoot::GCodes, to)}},
                                std::move(callback));
}

int MoonrakerPrinterAgent::make_printer_directory(const std::string& dev_id, const std::string& path,
                                                  PrinterFileChangeFn callback)
{
    return dispatch_file_change(dev_id, "POST", "/server/files/directory",
                                nlohmann::json{{"path", moonraker_rooted_path(PrinterFileRoot::GCodes, path)}},
                                std::move(callback));
}

int MoonrakerPrinterAgent::remove_printer_directory(const std::string& dev_id, const std::string& path,
                                                    PrinterFileChangeFn callback)
{
    const std::string url = "/server/files/directory?path=" +
                            encode_file_path(moonraker_rooted_path(PrinterFileRoot::GCodes, path)) + "&force=false";
    return dispatch_file_change(dev_id, "DELETE", url, nlohmann::json::object(), std::move(callback));
}

int MoonrakerPrinterAgent::set_on_ssdp_msg_fn(OnMsgArrivedFn fn)
{
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        on_ssdp_msg_fn = fn;
    }
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_printer_connected_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_subscribe_failure_fn(GetSubscribeFailureFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_subscribe_failure_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_message_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_user_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_user_message_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_local_connect_fn(OnLocalConnectedFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_local_connect_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_on_local_message_fn(OnMessageFn fn)
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    on_local_message_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::set_queue_on_main_fn(QueueOnMainFn fn)
{
    QueueOnMainFn                   old_queue;
    std::shared_ptr<FileDispatcher> old_dispatcher;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        old_queue = std::move(queue_on_main_fn);
        queue_on_main_fn = fn;
        old_dispatcher = std::move(file_dispatcher);
        if (fn)
            file_dispatcher = std::make_shared<FileDispatcher>(fn);
    }
    // Cleared dispatchers are revoked outside the lock: workers keep only a weak reference and see
    // its callable taken away, and no consumer code runs with state_mutex held.
    if (old_dispatcher)
        old_dispatcher->clear();
    old_queue = nullptr;
    return BAMBU_NETWORK_SUCCESS;
}

void MoonrakerPrinterAgent::commit_slots(bool apply_inline, std::vector<AmsTrayData> trays, std::optional<AmsTrayData> external_spool,
                                         ResolveAmsTrayIdsFn resolve_tray_ids, ArrangeSlotsFn arrange)
{
    const uint64_t generation = apply_inline ? m_pull_generation : m_fetch_generation;
    // It may run after the agent is gone, so it reaches the agent through the gate only.
    auto commit = [gate = m_report_gate, generation, trays = std::move(trays), external_spool = std::move(external_spool),
                   resolve_tray_ids = std::move(resolve_tray_ids), arrange = std::move(arrange)]() mutable {
        if (resolve_tray_ids)
            resolve_tray_ids(trays, external_spool ? &*external_spool : nullptr);
        MoonrakerOpcp::Slots slots = arrange(std::move(trays));
        // The app shows an unnamed box by its model, which does not tell several of them apart. Without one it numbers them.
        for (size_t i = 0; slots.units.size() > 1 && i < slots.units.size(); ++i) {
            if (MoonrakerOpcp::SlotUnit& unit = slots.units[i]; unit.name.empty() && !unit.model.empty())
                unit.name = unit.model + " " + std::to_string(i + 1);
        }
        if (external_spool)
            slots.holders.push_back(std::move(*external_spool));
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: the filament read found " << slots.units.size() << " boxes and "
                                << slots.holders.size() << " spool holders";

        std::lock_guard<std::mutex> gate_lock(gate->mutex);
        if (!gate->lets_in(generation))
            return;
        std::lock_guard<std::recursive_mutex> lock(gate->agent->payload_mutex);
        const auto has_reported_level = [](const MoonrakerOpcp::AmsTrayData& tray) {
            return tray.has_filament && tray.remain >= 0 && tray.remain <= 100;
        };
        bool has_level = std::any_of(slots.holders.begin(), slots.holders.end(), has_reported_level) ||
                         std::any_of(slots.units.begin(), slots.units.end(), [&](const MoonrakerOpcp::SlotUnit& unit) {
                             return std::any_of(unit.trays.begin(), unit.trays.end(), has_reported_level);
                         });
        gate->agent->m_printer.slots = std::move(slots);
        gate->agent->reports_filament_level.store(has_level);
    };
    if (apply_inline) {
        commit();
        return;
    }

    QueueOnMainFn queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        queue_fn = queue_on_main_fn;
    }
    // Without a queue (during GUI shutdown) nothing may ask the presets for the ids
    if (!queue_fn)
        return;
    queue_fn(std::move(commit));
    dispatch_status(get_connection_settings().dev_id, generation);
}

void MoonrakerPrinterAgent::build_ams_payload(const std::string& model, int ams_count, int max_lane_index,
                                             const std::vector<AmsTrayData>& trays, bool apply_inline,
                                             ResolveAmsTrayIdsFn resolve_tray_ids, const AmsTrayData* external_spool)
{
    // Unit names come from a virtual, so they are read here rather than once the agent may be gone
    std::vector<std::string> unit_names;
    for (int ams_id = 0; ams_id < ams_count; ++ams_id) {
        unit_names.push_back(ams_unit_name(ams_id));
    }
    commit_slots(apply_inline, trays, external_spool ? std::optional<AmsTrayData>(*external_spool) : std::nullopt,
                 std::move(resolve_tray_ids), [model, ams_count, max_lane_index, unit_names](std::vector<AmsTrayData> resolved) {
                     return MoonrakerOpcp::units_of_four(ams_count, max_lane_index, resolved, unit_names, model);
                 });
}

void MoonrakerPrinterAgent::build_ams_payload_grouped(const std::string& model, const std::vector<AmsTrayData>& trays, bool apply_inline,
                                                     ResolveAmsTrayIdsFn resolve_tray_ids)
{
    // Lane-data changers (AFC, recent Happy Hare) report an extruder per lane but no physical box layout, so a box
    // here is a logical feed group, not a discovered unit.
    commit_slots(apply_inline, trays, std::nullopt, std::move(resolve_tray_ids), [model](std::vector<AmsTrayData> resolved) {
        return MoonrakerOpcp::units_by_extruder(std::move(resolved), model);
    });
}

void MoonrakerPrinterAgent::build_external_payload(const std::vector<AmsTrayData>& trays, bool apply_inline,
                                                   ResolveAmsTrayIdsFn resolve_tray_ids)
{
    commit_slots(apply_inline, trays, std::nullopt, std::move(resolve_tray_ids), [](std::vector<AmsTrayData> resolved) {
        MoonrakerOpcp::Slots slots   = MoonrakerOpcp::direct_spools(std::move(resolved));
        slots.tells_filament_present = true;
        return slots;
    });
}

MachineObject* MoonrakerPrinterAgent::find_device(const std::string& dev_id) const
{
    auto* app     = dynamic_cast<GUI::GUI_App*>(wxTheApp);
    auto* manager = app != nullptr ? app->getDeviceManager() : nullptr;
    return manager != nullptr ? manager->get_my_machine(dev_id) : nullptr;
}

bool MoonrakerPrinterAgent::finish_pull(bool found)
{
    // A report marks the printer connected, so none is made up for one that is switched off
    if (!found && !m_answered.load()) {
        return found;
    }

    // What the app does while it reads the messages may turn the agent to another printer, and pull from that one
    const uint64_t           generation = m_pull_generation;
    const ConnectionSettings connection = get_connection_settings();
    const auto               has_status = [this] {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        return m_printer.objects.contains("print_stats");
    };
    nlohmann::json status;
    std::string    error;
    if (!has_status() && query_printer_status(connection, status, error, {})) {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        if (!has_status()) { // The stream may have been faster, and then has the newer one
            update_status_cache(status);
        }
    }

    MachineObject* device = find_device(connection.dev_id);
    if (device == nullptr) {
        return found;
    }
    std::vector<std::string> messages;
    {
        std::lock_guard<std::mutex> gate_lock(m_report_gate->mutex);
        if (!m_report_gate->lets_in(generation)) {
            return found;
        }
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        if (device->module_vers.empty()) {
            messages.push_back(MoonrakerOpcp::version(m_printer).dump());
        }
        m_sent_capabilities = nullptr; // So that the report has the manifest
        for (std::string& message : build_report()) {
            messages.push_back(std::move(message));
        }
    }
    hand_over(*device, messages);

    // Reports from before may still be queued, so a whole one follows them
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        m_sent_capabilities = nullptr;
    }
    dispatch_status(connection.dev_id, generation);
    return found;
}

FilamentSyncMode MoonrakerPrinterAgent::get_filament_sync_mode() const
{
    return sync_subscription.load(std::memory_order_relaxed) ? FilamentSyncMode::subscription : FilamentSyncMode::pull;
}

bool MoonrakerPrinterAgent::dispatch_filament_fetch(FilamentSyncMode sync_mode, std::function<bool(bool)> work, bool* started)
{
    if (started != nullptr)
        *started = false;
    if (sync_mode != get_filament_sync_mode())
        return false;
    if (sync_mode == FilamentSyncMode::pull) {
        m_pull_generation = m_report_gate->generation.load();
        m_answered.store(false);
        if (started != nullptr)
            *started = true;
        return finish_pull(work(/*apply_inline=*/true));
    }

    // Subscription: fire-and-forget, so the status loop does not block on HTTP. Reserve under the
    // same mutex shutdown() waits on.
    {
        std::lock_guard<std::mutex> lock(fetch_lifecycle_mutex);
        if (shutting_down.load())
            return false;
        if (filament_fetch_in_flight.load() > 0)
            return true; // a fetch is already running; don't pile on
        filament_fetch_in_flight.fetch_add(1, std::memory_order_relaxed);
    }
    if (started != nullptr)
        *started = true;

    FilamentFetchSlotGuard guard{*this};
    m_fetch_generation = m_report_gate->generation.load();
    m_answered.store(false);
    std::thread([work = std::move(work), guard = std::move(guard)]() mutable {
        try {
            work(/*apply_inline=*/false);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent::fetch_filament_info: unhandled exception: " << e.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent::fetch_filament_info: unhandled exception";
        }
    }).detach();
    return true;
}

void MoonrakerPrinterAgent::resolve_preset_tray_ids(std::vector<AmsTrayData>& resolved, AmsTrayData* external_spool)
{
    auto* app    = dynamic_cast<GUI::GUI_App*>(wxTheApp);
    auto* bundle = app != nullptr ? app->preset_bundle : nullptr;
    const auto unnamed = [](const AmsTrayData& tray) {
        const std::string type = trim_and_upper(tray.tray_type);
        return type.empty() || type == "NONE";
    };
    for (AmsTrayData& tray : resolved) {
        if (!tray.has_filament || unnamed(tray))
            continue;
        if (tray.tray_info_idx.empty() && bundle != nullptr) {
            std::string sub_type = tray.filament_sub_type;
            if (trim_and_upper(sub_type) == "NONE")
                sub_type.clear();
            tray.tray_info_idx = find_closest_color_preset_by_vendor_and_type(
                bundle->filaments, tray.filament_vendor, tray.tray_type, sub_type, tray.tray_color);
        }
        if (tray.tray_info_idx.empty() && bundle != nullptr)
            tray.tray_info_idx = bundle->filaments.filament_id_by_type(tray.tray_type);
        if (tray.tray_info_idx.empty())
            tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);
    }
    if (external_spool && external_spool->has_filament && !unnamed(*external_spool)) {
        if (external_spool->tray_info_idx.empty() && bundle != nullptr) {
            std::string sub_type = external_spool->filament_sub_type;
            if (trim_and_upper(sub_type) == "NONE")
                sub_type.clear();
            external_spool->tray_info_idx = find_closest_color_preset_by_vendor_and_type(
                bundle->filaments, external_spool->filament_vendor, external_spool->tray_type, sub_type, external_spool->tray_color);
        }
        if (external_spool->tray_info_idx.empty() && bundle != nullptr)
            external_spool->tray_info_idx = bundle->filaments.filament_id_by_type(external_spool->tray_type);
        if (external_spool->tray_info_idx.empty())
            external_spool->tray_info_idx = map_filament_type_to_generic_id(external_spool->tray_type);
    }
}

bool MoonrakerPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode)
{
    return dispatch_filament_fetch(sync_mode, [this](bool apply_inline) { return read_filament_systems(apply_inline); });
}

std::string MoonrakerPrinterAgent::lane_system() const
{
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    if (m_printer.available.count("AFC") != 0) {
        return "AFC";
    }
    return m_printer.available.count("mmu") != 0 ? "Happy Hare" : std::string();
}

bool MoonrakerPrinterAgent::read_filament_systems(bool apply_inline, const std::function<bool()>& cancelled)
{
    const ConnectionSettings connection = get_connection_settings();

    // Preset ids are resolved on the main thread as the slots are stored; the fetch itself only
    // reads printer data so subscription mode can run it on a worker thread safely.
    const ResolveAmsTrayIdsFn resolve_tray_ids = &MoonrakerPrinterAgent::resolve_preset_tray_ids;

    std::vector<AmsTrayData> trays;
    int max_lane_index = 0;

    // A U1/Snapmaker-style agent declares the objects that describe its filament. Loaded lane data wins; otherwise the
    // stock print_task_config holds one direct spool per toolhead. A failed lane_data read leaves the current slots.
    if (!filament_objects().empty()) {
        std::vector<AmsTrayData> lanes;
        int                      lanes_max = 0;
        bool                     read_failed = false;
        const bool               lanes_read = fetch_moonraker_filament_data(connection, lanes, lanes_max, cancelled, &read_failed);
        if (read_failed)
            return false;
        if (lanes_read && std::any_of(lanes.begin(), lanes.end(), [](const AmsTrayData& lane) { return lane.has_filament; })) {
            store_lane_extruders(lanes);
            BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Moonraker filament system with "
                                    << (lanes_max + 1) << " lanes";
            build_ams_payload_grouped(lane_system(), lanes, apply_inline, resolve_tray_ids);
            return true;
        }
        store_lane_extruders({});
        if (apply_inline) {
            if (fetch_print_task_config_data(connection, trays, max_lane_index)) {
                BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected print_task_config with "
                                        << trays.size() << " external spools";
                build_external_payload(trays, apply_inline, resolve_tray_ids);
                return true;
            }
        } else {
            const nlohmann::json status = cached_objects(filament_objects());
            if (!status.is_null() && print_task_config_trays(status, trays, max_lane_index)) {
                BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected print_task_config with "
                                        << trays.size() << " external spools";
                build_external_payload(trays, apply_inline, resolve_tray_ids);
                return true;
            }
        }
        return false;
    }

    // Lane data with no filament loaded may be an unpopulated Happy Hare skeleton, so the other
    // sources are asked first. When none of them reports filament the empty lanes are still shown,
    // grouped by extruder like populated lane data, so the lane read is kept for that case.
    std::vector<AmsTrayData> lane_trays;
    const auto source = select_moonraker_filament_data(trays, max_lane_index,
        [this, &connection, &lane_trays](auto& out, int& index) {
            const bool found = fetch_moonraker_filament_data(connection, out, index);
            if (found)
                lane_trays = out;
            return found;
        },
        [this, &connection](auto& out, int& index) { return fetch_hh_filament_info(connection, out, index); },
        [this, &connection](auto& out, int& index) { return fetch_creality_cfs_data(connection, out, index); });

    const bool lanes_describe_printer = source == MoonrakerFilamentSource::Lanes || source == MoonrakerFilamentSource::EmptyLanes;
    store_lane_extruders(lanes_describe_printer ? lane_trays : std::vector<AmsTrayData>{});

    switch (source) {
    case MoonrakerFilamentSource::Lanes:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Moonraker filament system with "
                                << (max_lane_index + 1) << " lanes";
        build_ams_payload_grouped(lane_system(), trays, apply_inline, resolve_tray_ids);
        return true;
    case MoonrakerFilamentSource::HappyHare:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Happy Hare MMU with "
                                << trays.size() << " gates";
        build_ams_payload_grouped("Happy Hare", trays, apply_inline, resolve_tray_ids);
        return true;
    case MoonrakerFilamentSource::CrealityCfs:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Creality CFS with "
                                << (max_lane_index + 1) << " slots";
        build_ams_payload("CFS", (max_lane_index + 4) / 4, max_lane_index, trays, apply_inline, resolve_tray_ids);
        return true;
    case MoonrakerFilamentSource::EmptyLanes:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Preserving empty lane_data topology with "
                                << (max_lane_index + 1) << " lanes";
        build_ams_payload_grouped(lane_system(), lane_trays, apply_inline, resolve_tray_ids);
        return true;
    case MoonrakerFilamentSource::None:
        break;
    }

    if (fetch_print_task_config_data(connection, trays, max_lane_index)) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected print_task_config with "
                                << trays.size() << " external spools";
        build_external_payload(trays, apply_inline, resolve_tray_ids);
        return true;
    }

    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: No MMU system detected";
    // A box that was there before is gone, unless there is no knowing because the printer did not answer
    if (m_answered.load()) {
        build_ams_payload({}, 0, 0, {}, apply_inline);
    }
    return false;
}

bool MoonrakerPrinterAgent::supports_feature(const std::string& dev_id, const std::string& feature) const
{
    if (feature != "printer_identity") {
        return IPrinterAgent::supports_feature(dev_id, feature);
    }
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    return !dev_id.empty() && dev_id == m_identified_device;
}

CameraStreamMode MoonrakerPrinterAgent::get_camera_stream_mode() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras.empty() ? CameraStreamMode::none : cameras[selected_camera_index].mode;
}

std::string MoonrakerPrinterAgent::get_camera_url() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras.empty() ? std::string() : cameras[selected_camera_index].url;
}

CameraOrientation MoonrakerPrinterAgent::get_camera_orientation() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras.empty() ? CameraOrientation{} : cameras[selected_camera_index].orientation;
}

std::vector<CameraInfo> MoonrakerPrinterAgent::get_cameras() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return cameras;
}

int MoonrakerPrinterAgent::get_selected_camera_index() const
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    return selected_camera_index;
}

bool MoonrakerPrinterAgent::select_camera(int index)
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    if (index < 0 || index >= static_cast<int>(cameras.size())) {
        return false;
    }
    const bool changed    = index != selected_camera_index;
    selected_camera_index = index;
    selected_camera_uid   = cameras[index].uid;
    return changed;
}

void MoonrakerPrinterAgent::set_cameras(std::vector<CameraInfo> found)
{
    std::lock_guard<std::mutex> lock(camera_mutex);
    cameras               = std::move(found);
    selected_camera_index = 0;
    for (size_t i = 0; i < cameras.size(); ++i) {
        if (!selected_camera_uid.empty() && cameras[i].uid == selected_camera_uid) {
            selected_camera_index = static_cast<int>(i);
            break;
        }
    }
}

std::vector<CameraInfo> MoonrakerPrinterAgent::fetch_cameras(const std::string&           base_url,
                                                             const std::string&           api_key,
                                                             const std::function<bool()>& cancelled) const
{
    ConnectionSettings connection;
    connection.base_url = base_url;
    connection.api_key  = api_key;
    nlohmann::json json;
    std::string    error;
    if (!get_json(connection, join_url(base_url, "/server/webcams/list"), cancelled, json, error)) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: no webcam list: " << error;
        return {};
    }
    return parse_webcams(json.contains("result") ? json["result"] : json, base_url);
}

std::vector<CameraInfo> MoonrakerPrinterAgent::parse_webcams(const nlohmann::json& webcams, const std::string& base_url)
{
    std::vector<CameraInfo> found;
    if (!webcams.is_object() || !webcams.contains("webcams") || !webcams["webcams"].is_array()) {
        return found;
    }
    // scheme://host[:port] of the base URL. Moonraker's own port serves no webcam: a relative URL is the web
    // frontend's, which nginx serves on the default port of the same scheme
    const auto        scheme_end = base_url.find("://");
    const auto        path_start = scheme_end == std::string::npos ? std::string::npos : base_url.find('/', scheme_end + 3);
    std::string       origin     = path_start == std::string::npos ? base_url : base_url.substr(0, path_start);
    if (boost::algorithm::ends_with(origin, ":7125")) {
        origin.erase(origin.size() - 5);
    }
    // The scheme of an absolute URL (RFC 3986: a letter, then letters, digits, "+", "-" or "."), else empty
    const auto scheme_of = [](const std::string& url) {
        const auto colon = url.find(':');
        if (colon == std::string::npos || colon == 0 || std::isalpha(static_cast<unsigned char>(url.front())) == 0 ||
            !std::all_of(url.begin(), url.begin() + colon,
                         [](unsigned char c) { return std::isalnum(c) != 0 || c == '+' || c == '-' || c == '.'; })) {
            return std::string();
        }
        return boost::algorithm::to_lower_copy(url.substr(0, colon));
    };
    // Absolute, or empty when the player cannot open its scheme, so a printer cannot hand it a file:// or similar URL
    const auto absolute = [&](std::string url) {
        boost::algorithm::trim(url);
        if (url.empty()) {
            return url;
        }
        if (const std::string scheme = scheme_of(url); !scheme.empty()) {
            return scheme == "http" || scheme == "https" || scheme == "rtsp" || scheme == "rtsps" ? url : std::string();
        }
        if (boost::algorithm::starts_with(url, "//")) {
            return scheme_end == std::string::npos ? std::string() : base_url.substr(0, scheme_end + 1) + url;
        }
        return url.front() == '/' ? origin + url : origin + "/" + url;
    };
    const auto text = [](const nlohmann::json& cam, const char* key) {
        return cam.contains(key) && cam[key].is_string() ? cam[key].get<std::string>() : std::string();
    };

    for (const auto& cam : webcams["webcams"]) {
        if (!cam.is_object() || (cam.contains("enabled") && cam["enabled"].is_boolean() && !cam["enabled"].get<bool>())) {
            continue;
        }
        const std::string service = boost::algorithm::to_lower_copy(text(cam, "service"));
        const std::string stream  = absolute(text(cam, "stream_url"));
        CameraOrientation orientation;
        orientation.flip_horizontal = cam.contains("flip_horizontal") && cam["flip_horizontal"].is_boolean() && cam["flip_horizontal"].get<bool>();
        orientation.flip_vertical   = cam.contains("flip_vertical") && cam["flip_vertical"].is_boolean() && cam["flip_vertical"].get<bool>();
        if (const int rotation = cam.contains("rotation") && cam["rotation"].is_number_integer() ? cam["rotation"].get<int>() : 0;
            rotation == 90 || rotation == 180 || rotation == 270) {
            orientation.rotation = rotation;
        }
        CameraInfo info;
        info.orientation = orientation;
        // The player opens MJPEG over HTTP and RTSP; WebRTC, HLS and the like fall back to the snapshot
        if (boost::algorithm::istarts_with(stream, "rtsp://") || boost::algorithm::istarts_with(stream, "rtsps://")) {
            info.mode = CameraStreamMode::rtsp;
            info.url  = stream;
        } else if (!stream.empty() && (service.empty() || boost::algorithm::starts_with(service, "mjpegstreamer"))) {
            info.mode = boost::algorithm::istarts_with(stream, "https://") ? CameraStreamMode::https : CameraStreamMode::http;
            info.url  = stream;
        } else if (const std::string snapshot = absolute(text(cam, "snapshot_url"));
                   boost::algorithm::istarts_with(snapshot, "http://") || boost::algorithm::istarts_with(snapshot, "https://")) {
            info.mode = CameraStreamMode::http_snapshot;
            info.url  = snapshot;
        } else {
            continue;
        }
        info.name = boost::algorithm::trim_copy(text(cam, "name"));
        info.uid  = boost::algorithm::trim_copy(text(cam, "uid"));
        if (info.uid.empty()) {
            info.uid = info.name.empty() ? "webcam-" + std::to_string(found.size() + 1) : info.name;
        }
        found.push_back(std::move(info));
    }
    return found;
}

std::string MoonrakerPrinterAgent::find_chamber_sensor(const std::set<std::string>& objects, const std::string& preferred)
{
    if (preferred.empty() || objects.count(preferred) != 0) {
        return preferred;
    }
    for (const std::string& object : objects) {
        const auto space = object.find(' ');
        if (space == std::string::npos) {
            continue;
        }
        const std::string type = object.substr(0, space);
        if ((type == "temperature_sensor" || type == "temperature_fan" || type == "heater_generic") &&
            boost::algorithm::icontains(object.substr(space + 1), "chamber")) {
            return object;
        }
    }
    return {};
}


void MoonrakerPrinterAgent::refresh_webcam_info()
{
    // Called every status-loop iteration; the gate below keeps the HTTP lookup rare.
    // Only the ws thread calls this, so scheduling needs no extra locking.
    const uint64_t now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if (now_ms < webcam_info_next_attempt_ms.load(std::memory_order_relaxed)) {
        return;
    }

    const ConnectionSettings connection = get_connection_settings();
    if (connection.base_url.empty()) {
        set_cameras({});
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        m_printer.webcam_url.clear();
        m_printer.webcam_mode = CameraStreamMode::none;
        webcam_info_next_attempt_ms.store(now_ms + WEBCAM_INFO_FAILURE_BACKOFF_MS);
        return;
    }

    const uint64_t generation = connect_generation.load();
    std::vector<CameraInfo> found = fetch_cameras(connection.base_url, connection.api_key,
                                                  [this, generation] { return connect_generation.load() != generation; });
    set_cameras(found);
    bool has_camera = false;
    CameraStreamMode mode = CameraStreamMode::none;
    std::string url;
    std::string name;
    {
        std::lock_guard<std::mutex> lock(camera_mutex);
        if (!cameras.empty() && selected_camera_index >= 0 && selected_camera_index < static_cast<int>(cameras.size())) {
            has_camera = true;
            mode = cameras[selected_camera_index].mode;
            url = cameras[selected_camera_index].url;
            name = cameras[selected_camera_index].name;
        }
    }
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        m_printer.webcam_url = url;
        m_printer.webcam_mode = mode;
    }
    webcam_info_next_attempt_ms.store(now_ms + (has_camera ? WEBCAM_INFO_REFRESH_INTERVAL_MS : WEBCAM_INFO_FAILURE_BACKOFF_MS));
    if (has_camera)
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: selected webcam '" << name << "' with camera URL " << url;
}

bool MoonrakerPrinterAgent::lane_filament_trays(const nlohmann::json&     lane_data,
                                                const PresetCollection*   filaments,
                                                std::vector<AmsTrayData>& lanes,
                                                int&                      max_lane_index)
{
    return parse_lane_data(lane_data, filaments, lanes, max_lane_index) &&
           std::any_of(lanes.begin(), lanes.end(), [](const AmsTrayData& lane) { return lane.has_filament; });
}

bool MoonrakerPrinterAgent::parse_lane_data(const nlohmann::json&     json,
                                            const PresetCollection*   filaments,
                                            std::vector<AmsTrayData>& trays,
                                            int&                      max_lane_index)
{
    // Expected structure: { "result": { "namespace": "lane_data", "value": { "T0": {...}, ... } } }
    if (!json.contains("result") || !json["result"].contains("value") || !json["result"]["value"].is_object()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: Unexpected JSON structure or no lane_data found";
        return false;
    }

    const auto& value = json["result"]["value"];
    trays.clear();
    max_lane_index = 0;

    for (const auto& [lane_key, lane_obj] : value.items()) {
        if (!lane_obj.is_object()) {
            continue;
        }
        const int lane_index = lane_data_index(lane_obj, "lane");
        if (lane_index < 0) {
            continue;
        }
        AmsTrayData tray;
        tray.slot_index = lane_index;
        tray.tray_color = safe_json_string(lane_obj, "color");
        tray.tray_type = safe_json_string(lane_obj, "material");
        tray.bed_temp = safe_json_int(lane_obj, "bed_temp");
        tray.nozzle_temp = safe_json_int(lane_obj, "nozzle_temp");
        tray.has_filament = !tray.tray_type.empty();
        tray.extruder_id = lane_data_index(lane_obj, "extruder_index");
        tray.tray_info_idx = safe_json_string(lane_obj, "filament_id");
        if (tray.tray_info_idx.empty() && filaments)
            tray.tray_info_idx = filaments->filament_id_by_type(tray.tray_type);
        if (tray.tray_info_idx.empty())
            tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);
        max_lane_index = std::max(max_lane_index, lane_index);
        trays.push_back(tray);
    }

    if (trays.empty()) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: No lanes found";
        return false;
    }
    return true;
}

void MoonrakerPrinterAgent::store_lane_extruders(const std::vector<AmsTrayData>& lanes)
{
    std::vector<int> extruder_index_of_lane;
    for (const AmsTrayData& lane : lanes) {
        const size_t lane_index = size_t(lane.slot_index);
        if (lane_index >= extruder_index_of_lane.size())
            extruder_index_of_lane.resize(lane_index + 1, -1);
        extruder_index_of_lane[lane_index] = lane.extruder_id;
    }
    std::lock_guard<std::mutex> lock(lane_extruder_indices_mutex);
    lane_extruder_indices = std::move(extruder_index_of_lane);
}

std::vector<MachineTopology::MaterialUnit> MoonrakerPrinterAgent::material_units() const
{
    std::lock_guard<std::mutex> lock(lane_extruder_indices_mutex);
    if (lane_extruder_indices.empty())
        return {};
    // AFC's lanes form one unit whose lanes go to different tools.
    return {lane_fed_unit(lane_extruder_indices)};
}

std::string MoonrakerPrinterAgent::trim_and_upper(const std::string& input)
{
    std::string result = input;
    boost::trim(result);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return result;
}

std::string MoonrakerPrinterAgent::map_filament_type_to_generic_id(const std::string& filament_type)
{
    const std::string upper = trim_and_upper(filament_type);

    // Normalize reported material names (trimmed, uppercased) to an OrcaFilamentLibrary
    // generic family. The family's filament_id is resolved from the loaded system presets
    // below rather than hardcoded, so profile id re-mints never require touching this table.
    // scripts/test_moonraker_lane_data.py parses this initializer; keep the {"A", "B"} format.
    static const std::map<std::string, std::string> type_to_ofl_family = {
        // PLA variants
        {"PLA", "PLA"},
        {"PLA+", "PLA"},
        {"PLA PRO", "PLA"},
        {"PLA-CF", "PLA-CF"},
        {"PLA MATTE", "PLA Matte"},
        {"PLA-MATTE", "PLA Matte"},
        {"PLA SILK", "PLA Silk"},
        {"PLA-SILK", "PLA Silk"},
        {"PLA HIGH SPEED", "PLA High Speed"},
        {"PLA-HS", "PLA High Speed"},
        {"PLA HS", "PLA High Speed"},

        // ABS/ASA variants
        {"ABS", "ABS"},
        {"ABS+", "ABS"},
        {"ASA", "ASA"},

        // PETG/PET variants
        {"PETG", "PETG"},
        {"PETG+", "PETG"},
        {"PET", "PETG"},
        {"PETG HF", "PETG HF"},
        {"PETG-HF", "PETG HF"},
        {"PETG-CF", "PETG-CF"},
        {"PCTG", "PCTG"},

        // PA/Nylon variants
        {"PA", "PA"},
        {"NYLON", "PA"},
        {"PA-CF", "PA-CF"},
        {"PPA", "PPA-CF"},
        {"PPA-CF", "PPA-CF"},
        {"PPA-GF", "PPA-GF"},

        // PC variants
        {"PC", "PC"},

        // PP/PE variants
        {"PE", "PE"},
        {"PE-CF", "PE-CF"},
        {"PP", "PP"},
        {"PP-CF", "PP-CF"},
        {"PP-GF", "PP-GF"},

        // Support materials
        {"PVA", "PVA"},
        {"HIPS", "HIPS"},
        {"BVOH", "BVOH"},

        // TPU variants
        {"TPU", "TPU"},

        // Other materials
        {"EVA", "EVA"},
        {"PHA", "PHA"},
        {"COPE", "CoPE"},
        {"SBS", "SBS"},
    };

    auto it = type_to_ofl_family.find(upper);
    if (it == type_to_ofl_family.end())
        return UNKNOWN_FILAMENT_ID;

    if (auto* app = dynamic_cast<GUI::GUI_App*>(wxTheApp); auto* bundle = app != nullptr ? app->preset_bundle : nullptr) {
        const Preset* preset = bundle->filaments.find_preset("Generic " + it->second + " @System");
        if (preset != nullptr && preset->is_system && !preset->filament_id.empty())
            return preset->filament_id;
    }

    // Unknown material, or no loaded preset data to resolve against
    return UNKNOWN_FILAMENT_ID;
}

std::string MoonrakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(const PresetCollection& filaments,
                                                                                const std::string&      vendor_name,
                                                                                const std::string&      filament_type,
                                                                                const std::string&      sub_type,
                                                                                const std::string&      color_rgba)
{
    // The printer returns RGBA in the format RRGGBBAA, but profiles store color as #RRGGBB,
    // so we must remove # and ignore alpha channel for distance calculation.
    // An unusable colour cannot rank candidates; leave the match to the type-only lookup.
    unsigned int target_color_value = 0;
    if (!parse_rgb(color_rgba, target_color_value))
        return {};

    const std::string sub_wanted = normalize_fibre_sub_type(trim_and_upper(sub_type));

    // The spool's own vendor first, with the sub type as a preference. A tag that reports no
    // vendor matches no profile's filament_vendor, so such a spool finds nothing in this pass.
    const std::string vendor_match = closest_preset_by_colour(filaments, vendor_name, vendor_name, filament_type,
                                                              sub_wanted, target_color_value);
    if (!vendor_match.empty())
        return vendor_match;

    // Orca ships no preset for this spool's vendor, so fall back to its own Generic presets: they
    // cover the sub types the U1 sees (Generic PLA Silk @U1, Generic PLA High Speed @U1,
    // Generic PETG HF @U1) and carry no other brand's temperatures or flow. That beats another
    // brand's preset of the same finish, and it beats the caller's fallback,
    // filament_id_by_type(), which takes the first visible preset of the type whatever its vendor
    // and finish.
    return closest_preset_by_colour(filaments, GENERIC_FILAMENT_VENDOR, vendor_name, filament_type, sub_wanted,
                                    target_color_value);
}

std::string MoonrakerPrinterAgent::combine_filament_type(const std::string& type, const std::string& sub_type)
{
    const std::string base = trim_and_upper(type);
    const std::string sub  = trim_and_upper(sub_type);

    if (base.empty())
        return "PLA";

    if (sub.empty() || sub == "NONE")
        return base;

    // Only CF and GF are material types, whatever fibre loading the tag reports ("CF10"); skip
    // the suffix when the base already carries it.
    const std::string fibre = normalize_fibre_sub_type(sub);
    if (fibre == "CF" || fibre == "GF") {
        const std::string suffix     = "-" + fibre;
        const bool        has_suffix = base.size() >= suffix.size() &&
                                base.compare(base.size() - suffix.size(), suffix.size(), suffix) == 0;
        return has_suffix ? base : base + suffix;
    }

    // Every other sub type is a finish or a brand name, not a material type.
    return base;
}

bool MoonrakerPrinterAgent::fetch_creality_cfs_data(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays, int& max_lane_index)
{
    const std::string url = join_url(connection.base_url, "/printer/objects/query?box");
    std::string response_body;
    auto http = Http::get(url);
    configure_http(http, connection);
    if (!connection.api_key.empty())
        http.header("X-Api-Key", connection.api_key);
    http.timeout_connect(5).timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            note_answer(status != 0);
            if (status == 200)
                response_body = std::move(body);
        })
        .on_error([&](std::string, std::string, unsigned status) { note_answer(status != 0); })
        .perform_sync();

    std::vector<CrealityCfsSlot> slots;
    if (response_body.empty() || !parse_creality_cfs_response(response_body, slots) || slots.empty())
        return false;

    trays.clear();
    max_lane_index = 0;
    for (const auto& slot : slots) {
        AmsTrayData data;
        data.slot_index = slot.slot_index;
        data.tray_type = slot.material_type;
        data.tray_color = slot.color;
        data.has_filament = true;
        max_lane_index = std::max(max_lane_index, data.slot_index);
        trays.push_back(std::move(data));
    }
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_creality_cfs_data: Detected " << trays.size() << " CFS slots";
    return true;
}

bool MoonrakerPrinterAgent::fetch_print_task_config_data(const ConnectionSettings& connection, std::vector<AmsTrayData>& trays,
                                                         int& max_lane_index)
{
    nlohmann::json json;
    if (!http_get_json(connection, "/printer/objects/query?print_task_config&filament_detect", json) || !json.contains("result") ||
        !json["result"].is_object() || !json["result"].contains("status") || !json["result"]["status"].is_object() ||
        !json["result"]["status"].contains("print_task_config") || !json["result"]["status"]["print_task_config"].is_object())
        return false;
    return print_task_config_trays(json["result"]["status"], trays, max_lane_index);
}

bool MoonrakerPrinterAgent::print_task_config_trays(const nlohmann::json& status, std::vector<AmsTrayData>& trays, int& max_lane_index)
{
    trays.clear();
    max_lane_index = 0;
    if (!status.is_object() || !status.contains("print_task_config") || !status["print_task_config"].is_object())
        return false;
    const auto& ptc = status["print_task_config"];
    // value() throws when a field holds the wrong type; a printer that reports one must not
    // abort the sync with an exception.
    try {
        const auto filament_exist    = ptc.value("filament_exist", std::vector<bool>{});
        const auto filament_type     = ptc.value("filament_type", std::vector<std::string>{});
        const auto filament_sub_type = ptc.value("filament_sub_type", std::vector<std::string>{});
        const auto filament_color    = ptc.value("filament_color_rgba", std::vector<std::string>{});
        const auto filament_vendor   = ptc.value("filament_vendor", std::vector<std::string>{});
        const int  slot_count        = static_cast<int>(filament_exist.size());
        if (slot_count == 0)
            return false;

        const nlohmann::json color_multi = ptc.value("filament_color_multi", nlohmann::json::array());
        nlohmann::json       nfc_info;
        if (status.contains("filament_detect") && status["filament_detect"].is_object() &&
            status["filament_detect"].contains("info") && status["filament_detect"]["info"].is_array())
            nfc_info = status["filament_detect"]["info"];

        static const std::string empty_str;
        static const std::string default_color = "FFFFFFFF";

        for (int i = 0; i < slot_count; ++i) {
            AmsTrayData tray;
            tray.slot_index   = i;
            tray.extruder_id  = i; // one direct spool per physical extruder
            tray.has_filament = filament_exist[i];
            if (tray.has_filament) {
                const std::string raw_sub_type = safe_at(filament_sub_type, i, empty_str);
                tray.tray_color     = safe_at(filament_color, i, empty_str);
                if (tray.tray_color.empty())
                    tray.tray_color = default_color;
                tray.filament_vendor   = safe_at(filament_vendor, i, empty_str);
                tray.filament_sub_type = raw_sub_type;

                // A loaded head that reports NONE or no type names neither a material nor a preset, so the sync
                // keeps the project filament in that position.
                const std::string raw_type = safe_at(filament_type, i, empty_str);
                const std::string upper    = trim_and_upper(raw_type);
                if (!upper.empty() && upper != "NONE")
                    tray.tray_type = combine_filament_type(raw_type, raw_sub_type);

                if (color_multi.is_array() && i < static_cast<int>(color_multi.size()) && color_multi[i].is_object()) {
                    try {
                        const auto& multi = color_multi[i];
                        if (multi.contains("colors") && multi["colors"].is_array()) {
                            const auto& colors = multi["colors"];
                            size_t count = colors.size();
                            if (multi.contains("nums") && multi["nums"].is_number_integer())
                                count = std::min(count, static_cast<size_t>(std::max(multi["nums"].get<int>(), 0)));
                            const int alpha = multi.contains("alpha") && multi["alpha"].is_number()
                                                  ? static_cast<int>(std::clamp(multi["alpha"].get<double>(), 0.0, 255.0))
                                                  : 255;
                            char alpha_hex[3];
                            std::snprintf(alpha_hex, sizeof(alpha_hex), "%02X", static_cast<unsigned>(alpha));
                            std::vector<std::string> tray_colors;
                            for (size_t c = 0; c < count; ++c) {
                                if (!colors[c].is_string())
                                    continue;
                                std::string value = colors[c].get<std::string>();
                                tray_colors.push_back(value.size() == 6 ? value + alpha_hex : value);
                            }
                            if (tray_colors.size() > 1) {
                                tray.tray_colors     = std::move(tray_colors);
                                tray.colors_gradient = safe_json_int(multi, "mode") != 0;
                            }
                        }
                    } catch (const nlohmann::json::exception& e) {
                        tray.tray_colors.clear();
                        tray.colors_gradient = false;
                        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_print_task_config_data: Ignoring malformed "
                                                      "filament_color_multi for slot " << i << ": " << e.what();
                    }
                }

                if (nfc_info.is_array() && i < static_cast<int>(nfc_info.size()) && nfc_info[i].is_object()) {
                    tray.bed_temp    = read_int_or(nfc_info[i], "BED_TEMP", 0);
                    tray.nozzle_temp = read_int_or(nfc_info[i], "HOTEND_MAX_TEMP", 0);
                }
            }
            max_lane_index = std::max(max_lane_index, tray.slot_index);
            trays.push_back(std::move(tray));
        }
        return !trays.empty();
    } catch (const nlohmann::json::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_print_task_config_data: Malformed print_task_config: " << e.what();
        trays.clear();
        max_lane_index = 0;
        return false;
    }
}

// JSON helper methods - null-safe accessors
std::string MoonrakerPrinterAgent::safe_json_string(const nlohmann::json& obj, const char* key)
{
    auto it = obj.find(key);
    if (it != obj.end() && it->is_string())
        return it->get<std::string>();
    return "";
}

int MoonrakerPrinterAgent::safe_json_int(const nlohmann::json& obj, const char* key)
{
    auto it = obj.find(key);
    if (it != obj.end() && it->is_number())
        return it->get<int>();
    return 0;
}

int MoonrakerPrinterAgent::safe_json_int_flexible(const nlohmann::json& obj, const char* key, int default_value)
{
    auto it = obj.find(key);
    if (it == obj.end())
        return default_value;
    if (it->is_number_integer())
        return it->get<int>();
    if (it->is_string()) {
        const std::string s = it->get<std::string>();
        if (s.empty())
            return default_value;
        try {
            std::size_t consumed = 0;
            const int   value    = std::stoi(s, &consumed);
            if (consumed != s.size()) // reject partial parses such as "2oops"
                return default_value;
            return value;
        } catch (...) {
            return default_value;
        }
    }
    return default_value;
}

std::string MoonrakerPrinterAgent::safe_array_string(const nlohmann::json& arr, int idx)
{
    if (arr.is_array() && idx >= 0 && idx < static_cast<int>(arr.size()) && arr[idx].is_string())
        return arr[idx].get<std::string>();
    return "";
}

int MoonrakerPrinterAgent::safe_array_int(const nlohmann::json& arr, int idx)
{
    if (arr.is_array() && idx >= 0 && idx < static_cast<int>(arr.size()) && arr[idx].is_number())
        return arr[idx].get<int>();
    return 0;
}

bool MoonrakerPrinterAgent::fetch_lane_data(const ConnectionSettings&    connection,
                                            const std::function<bool()>& cancelled,
                                            nlohmann::json&              lane_data) const
{
    std::string error;
    unsigned    http_status = 0;
    if (get_json(connection, join_url(connection.base_url, "/server/database/item?namespace=lane_data"), cancelled, lane_data, error,
                 &http_status)) {
        return true;
    }
    lane_data = nullptr;
    // Moonraker's answer when nothing has written lanes
    if (http_status == 404) {
        return true;
    }
    BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_lane_data: Failed to fetch lane data: " << error;
    return false;
}
// Fetch filament info from moonraker database
bool MoonrakerPrinterAgent::fetch_moonraker_filament_data(const ConnectionSettings& connection,
                                                          std::vector<AmsTrayData>& trays, int& max_lane_index,
                                                          const std::function<bool()>& cancelled, bool* read_failed)
{
    nlohmann::json json;
    const bool     answered = fetch_lane_data(connection, cancelled, json);
    if (read_failed != nullptr)
        *read_failed = !answered;
    if (!answered || json.is_null()) {
        return false;
    }
    if (!json.contains("result") || !json["result"].contains("value") || !json["result"]["value"].is_object()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: Unexpected JSON structure or no lane_data found";
        return false;
    }

    // Parse response into AmsTrayData
    const auto& value = json["result"]["value"];
    trays.clear();
    max_lane_index = 0;
    size_t skipped_records = 0;

    // The lane_data namespace carries no extruder field; read the lane -> toolhead binding from the
    // AFC printer objects so lanes on different toolheads end up in different AMS boxes.
    std::map<std::string, int> lane_extruder;
    fetch_afc_lane_extruders(connection, lane_extruder);

    // Happy Hare also writes lane_data, where the lane number is the gate index. Its mmu_machine
    // status maps gates to units, and each unit's config maps to an extruder. Probe that mapping
    // only when a lane has no AFC/extruder field, preserving the existing AFC/generic behavior.
    std::map<int, int> hh_gate_extruder;
    bool               hh_probed = false;
    auto               hh_extruder_for_lane = [&](int lane) {
        if (!hh_probed) {
            hh_probed = true;
            fetch_hh_gate_extruders(connection, hh_gate_extruder);
        }
        const auto it = hh_gate_extruder.find(lane);
        return it != hh_gate_extruder.end() ? it->second : 0;
    };

    for (const auto& [lane_key, lane_obj] : value.items()) {
        if (!lane_obj.is_object()) {
            ++skipped_records;
            continue;
        }

        // Lane tool number (0-based). AFC reports it as a string in the documented sample but it
        // can also be a number; accept either and skip lanes without a usable index. Databases
        // written without a "lane" field fall back to the key, which names the lane either as
        // "T<N>" (0-based) or as "lane<N>" (1-based).
        int lane_index = safe_json_int_flexible(lane_obj, "lane", -1);
        if (lane_index < 0) {
            lane_index = lane_index_from_key(lane_key);
            if (lane_index < 0) {
                ++skipped_records;
                continue;
            }
        }

        AmsTrayData tray;
        tray.slot_index = lane_index;
        // AFC exposes the lane's extruder/toolhead as "extruder_index"; tolerate "extruder_id" as
        // an alias. lane_data has neither, so fall back to the AFC lane objects, then to the Happy
        // Hare unit layout, and only then to the main extruder (best effort).
        const int source_extruder = safe_json_int_flexible(lane_obj, "extruder_index",
                                        safe_json_int_flexible(lane_obj, "extruder_id", -1));
        const char* source_extruder_field = lane_obj.contains("extruder_index") ? "extruder_index"
                                           : lane_obj.contains("extruder_id") ? "extruder_id" : "none";
        tray.extruder_id = source_extruder;
        if (tray.extruder_id < 0) {
            const auto it = lane_extruder.find(lane_key);
            tray.extruder_id = it != lane_extruder.end() ? it->second : hh_extruder_for_lane(lane_index);
        }
        tray.tray_color = safe_json_string(lane_obj, "color");
        tray.tray_type = safe_json_string(lane_obj, "material");
        tray.bed_temp = safe_json_int(lane_obj, "bed_temp");
        tray.nozzle_temp = safe_json_int(lane_obj, "nozzle_temp");
        tray.has_filament = !tray.tray_type.empty();
        // A lane's filament_id goes to AMS sync as the tray id, which matches it like a Bambu tray's
        // and falls back to the material type when no compatible preset carries it. Only a string
        // counts: Happy Hare writes Spoolman's numeric filament record id under the same key.
        tray.tray_info_idx = safe_json_string(lane_obj, "filament_id");

        max_lane_index = std::max(max_lane_index, lane_index);
        trays.push_back(tray);
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: lane " << lane_index
                                << " src_extruder " << source_extruder_field << "=" << source_extruder
                                << " mapped_extruder " << tray.extruder_id
                                << " material " << tray.tray_type
                                << " color " << tray.tray_color
                                << " filament_id " << (!tray.tray_info_idx.empty());
    }

    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: lane_data records " << value.size()
                            << " parsed " << trays.size() << " skipped " << skipped_records
                            << " max_lane_index " << max_lane_index;

    if (trays.empty()) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: No lanes found";
        return false;
    }

    return true;
}

// Fetch filament info from Happy Hare MMU
bool MoonrakerPrinterAgent::fetch_hh_filament_info(const ConnectionSettings& connection,
                                                   std::vector<AmsTrayData>& trays, int& max_lane_index)
{
    // Query Happy Hare MMU status
    std::string url = join_url(connection.base_url, "/printer/objects/query?mmu");

    std::string response_body;
    bool success = false;
    std::string http_error;

    auto http = Http::get(url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            note_answer(status != 0);
            if (status == 200) {
                response_body = body;
                success = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            note_answer(status != 0);
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Failed to fetch HH data: " << http_error;
        return false;
    }

    auto json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Invalid JSON response";
        return false;
    }

    // Expected structure: { "result": { "status": { "mmu": { ... } } } }
    if (!json.contains("result") || !json["result"].contains("status") ||
        !json["result"]["status"].contains("mmu") || !json["result"]["status"]["mmu"].is_object()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: No mmu object in response";
        return false;
    }

    const auto& mmu = json["result"]["status"]["mmu"];

    // Check if HH is installed (empty mmu object means HH not installed)
    if (mmu.empty()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Empty mmu object (HH not installed)";
        return false;
    }

    // Get num_gates
    if (!mmu.contains("num_gates") || !mmu["num_gates"].is_number()) {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_filament_info: No num_gates field";
        return false;
    }

    int num_gates = mmu["num_gates"].get<int>();
    if (num_gates <= 0) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_hh_filament_info: Invalid num_gates: " << num_gates;
        return false;
    }

    // Get arrays
    const auto& gate_status = mmu.contains("gate_status") ? mmu["gate_status"] : nlohmann::json::array();
    const auto& gate_material = mmu.contains("gate_material") ? mmu["gate_material"] : nlohmann::json::array();
    const auto& gate_color = mmu.contains("gate_color") ? mmu["gate_color"] : nlohmann::json::array();
    const auto& gate_temperature = mmu.contains("gate_temperature") ? mmu["gate_temperature"] : nlohmann::json::array();

    if (!gate_status.is_array() || !gate_material.is_array() ||
        !gate_color.is_array() || !gate_temperature.is_array()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_hh_filament_info: HH arrays not found or invalid type";
        return false;
    }

    // Parse gate data. Every gate becomes a lane so empty/unknown gates surface
    // as empty AMS slots rather than vanishing. Each gate is grouped by the toolhead its
    // mmu_machine unit feeds; when the unit layout is unavailable every gate keeps the previous
    // fallback of feed group 0.
    std::map<int, int> gate_extruder;
    fetch_hh_gate_extruders(connection, gate_extruder);

    trays.clear();

    for (int gate_idx = 0; gate_idx < num_gates; ++gate_idx) {
        // Check gate_status: -1 = unknown, 0 = empty, 1 or 2 = available
        int status = safe_array_int(gate_status, gate_idx);
        std::string material = safe_array_string(gate_material, gate_idx);
        std::string color = safe_array_string(gate_color, gate_idx);
        int nozzle_temp = safe_array_int(gate_temperature, gate_idx);

        AmsTrayData tray;
        tray.slot_index = gate_idx;
        const auto extruder_it = gate_extruder.find(gate_idx);
        tray.extruder_id = extruder_it != gate_extruder.end() ? extruder_it->second : 0;

        if (status > 0 && !material.empty()) {
            tray.tray_type = material;
            tray.tray_color = color;
            tray.nozzle_temp = nozzle_temp;
            tray.bed_temp = 0;  // HH doesn't provide bed temp in gate arrays
            tray.has_filament = true;
        } else {
            tray.has_filament = false;
        }

        trays.push_back(tray);
    }

    max_lane_index = num_gates - 1;

    return true;
}

// GET a Moonraker path (relative to the connection's base URL) with the connection's API key and
// parse the response body. Returns false on a non-200 status or a body that is not valid JSON.
bool MoonrakerPrinterAgent::http_get_json(const ConnectionSettings& connection, const std::string& path, nlohmann::json& out) const
{
    auto http = Http::get(join_url(connection.base_url, path));
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    std::string body;
    unsigned    status_code = 0;
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string response, unsigned status) {
            note_answer(status != 0);
            body        = std::move(response);
            status_code = status;
        })
        .on_error([&](std::string, std::string, unsigned status) { note_answer(status != 0); })
        .perform_sync();
    if (status_code != 200) {
        return false;
    }
    out = nlohmann::json::parse(body, nullptr, false, true);
    return !out.is_discarded();
}

// AFC writes its filament data into the lane_data database namespace, and the records of the
// fixture/agent write path carry no extruder field, so the lane -> toolhead binding has to be read
// from the printer objects: each AFC_lane <name>.extruder names the toolhead its lane feeds, and
// the toolhead's name carries its own index. Best effort: on failure every lane keeps the fallback
// of the main extruder.
bool MoonrakerPrinterAgent::fetch_afc_lane_extruders(const ConnectionSettings& connection, std::map<std::string, int>& lane_extruder)
{
    nlohmann::json afc_json;
    if (!http_get_json(connection, "/printer/objects/query?AFC", afc_json) || !afc_json.contains("result") ||
        !afc_json["result"].contains("status") || !afc_json["result"]["status"].contains("AFC")) {
        return false;
    }

    const auto& afc   = afc_json["result"]["status"]["AFC"];
    const auto& lanes = afc.contains("lanes") ? afc["lanes"] : nlohmann::json::array();
    if (!lanes.is_array() || lanes.empty()) {
        return false;
    }

    // Query every lane object in one request; the object names are "AFC_lane <lane name>".
    std::string query_string;
    for (const auto& lane : lanes) {
        if (!lane.is_string()) {
            return false;
        }
        if (!query_string.empty()) {
            query_string += "&";
        }
        query_string += "AFC_lane%20" + lane.get<std::string>();
    }

    nlohmann::json lanes_json;
    if (!http_get_json(connection, "/printer/objects/query?" + query_string, lanes_json) || !lanes_json.contains("result") ||
        !lanes_json["result"].contains("status")) {
        return false;
    }

    const auto& status = lanes_json["result"]["status"];
    for (const auto& lane : lanes) {
        const std::string name = lane.get<std::string>();
        const std::string key  = "AFC_lane " + name;
        if (!status.contains(key) || !status[key].is_object() || !status[key].contains("extruder") ||
            !status[key]["extruder"].is_string()) {
            continue;
        }
        const std::string toolhead = status[key]["extruder"].get<std::string>();
        const int toolhead_index   = extruder_index_from_name(toolhead);
        if (toolhead_index >= 0) {
            lane_extruder[name] = toolhead_index;
        }
    }

    return !lane_extruder.empty();
}

// Happy Hare maps its gates to toolheads through mmu_machine units: each unit entry carries
// {name, first_gate, num_gates}, and the matching [mmu_unit <name>] config section names the
// extruder the unit is attached to. Only Happy Hare publishes mmu_machine, so a generic
// lane_data / AFC printer is never reassigned from here. Best effort: returns false and leaves the
// map empty when Happy Hare or its unit data is not available.
bool MoonrakerPrinterAgent::fetch_hh_gate_extruders(const ConnectionSettings& connection, std::map<int, int>& gate_extruder)
{
    gate_extruder.clear();

    nlohmann::json machine_json;
    if (!http_get_json(connection, "/printer/objects/query?mmu_machine", machine_json) ||
        !machine_json.contains("result") || !machine_json["result"].contains("status") ||
        !machine_json["result"]["status"].contains("mmu_machine") ||
        !machine_json["result"]["status"]["mmu_machine"].is_object()) {
        return false;
    }

    const auto& machine = machine_json["result"]["status"]["mmu_machine"];
    if (machine.empty()) {
        return false;
    }

    // Happy Hare publishes its config through the configfile object; read every unit's section from
    // one fetch. An absent or unreadable configfile leaves every unit at the main extruder.
    nlohmann::json sections;
    nlohmann::json config_json;
    if (http_get_json(connection, "/printer/objects/query?configfile", config_json) &&
        config_json.contains("result") && config_json["result"].contains("status") &&
        config_json["result"]["status"].contains("configfile") &&
        config_json["result"]["status"]["configfile"].is_object()) {
        const auto& configfile = config_json["result"]["status"]["configfile"];
        if (configfile.contains("config") && configfile["config"].is_object()) {
            sections = configfile["config"];
        }
    }

    // One gate range -> extruder resolution per unit, reused for every gate the unit carries.
    std::map<std::string, int> unit_extruder;

    for (const auto& [unit_key, unit_obj] : machine.items()) {
        // A unit entry is the one carrying a gate range; skip scalars such as num_units.
        if (!unit_obj.is_object() || !unit_obj.contains("first_gate") || !unit_obj.contains("num_gates")) {
            continue;
        }
        const int first_gate = safe_json_int_flexible(unit_obj, "first_gate", -1);
        const int num_gates  = safe_json_int_flexible(unit_obj, "num_gates", -1);
        if (first_gate < 0 || num_gates <= 0) {
            continue;
        }

        // If status omits the unit name, use the unit key as a best-effort config section suffix.
        std::string unit_name = safe_json_string(unit_obj, "name");
        if (unit_name.empty() && unit_key.rfind("unit_", 0) == 0) {
            unit_name = unit_key;
        }
        if (unit_name.empty()) {
            continue;
        }

        auto it = unit_extruder.find(unit_name);
        if (it == unit_extruder.end()) {
            it = unit_extruder.emplace(unit_name, hh_unit_extruder_from_config(sections, unit_name)).first;
        }
        for (int gate = first_gate; gate < first_gate + num_gates; ++gate) {
            gate_extruder[gate] = it->second;
        }
    }

    if (gate_extruder.empty()) {
        return false;
    }

    BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent::fetch_hh_gate_extruders: Mapped "
                             << gate_extruder.size() << " Happy Hare gate(s) across "
                             << unit_extruder.size() << " unit(s)";
    return true;
}

// Read the [mmu_unit <name>] section of a configfile.config map and map its extruder_name to a
// toolhead index ("extruder" -> 0, "extruderN" -> N). Happy Hare v4 defaults a missing
// extruder_name to the main extruder, so an absent setting and an absent section both fall back to
// 0 rather than dropping the unit.
int MoonrakerPrinterAgent::hh_unit_extruder_from_config(const nlohmann::json& sections, const std::string& unit_name)
{
    constexpr int default_extruder = 0;

    if (!sections.is_object()) {
        return default_extruder;
    }

    // Happy Hare names its unit sections "mmu_unit <name>" (e.g. "mmu_unit unit0").
    const auto it = sections.find("mmu_unit " + unit_name);
    if (it == sections.end() || !it->is_object()) {
        return default_extruder;
    }

    const std::string extruder_name = safe_json_string(*it, "extruder_name");
    if (extruder_name.empty()) {
        return default_extruder;
    }

    const int extruder_index = extruder_index_from_name(extruder_name);
    return extruder_index >= 0 ? extruder_index : default_extruder;
}

int MoonrakerPrinterAgent::handle_request(const std::string& dev_id, const std::string& json_str)
{
    using Action = MoonrakerOpcp::Action;
    using Kind   = Action::Kind;

    const auto request = nlohmann::json::parse(json_str, nullptr, false);
    if (request.is_discarded()) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Invalid JSON request";
        return BAMBU_NETWORK_ERR_INVALID_RESULT;
    }

    // Storage mutations use Moonraker's HTTP file API directly, but an OPCP files.* request for
    // one is answered over the same path. The OPCP table offers these commands for command gating.
    if (const auto files_it = request.find("files"); files_it != request.end() && files_it->is_object()) {
        const nlohmann::json& files   = *files_it;
        const std::string     command = safe_json_string(files, "command");
        if (command == "mkdir" || command == "rmdir" || command == "move") {
            const MessageRouter router = make_message_router(dev_id);
            const std::string   root   = safe_json_string(files, "root");
            const std::string   path   = strip_file_path(safe_json_string(files, "path"));
            const std::string   to     = command == "move" ? strip_file_path(safe_json_string(files, "to")) : std::string();
            if (!root.empty() && root != "gcodes") {
                router.deliver(MoonrakerOpcp::reply(request, OPCP_REJECTED, "only the gcodes root is writable").dump());
                return BAMBU_NETWORK_SUCCESS;
            }
            if (path.empty() || (command == "move" && to.empty())) {
                const char* reason = command == "move" ? "path and to are required" : "path is required";
                router.deliver(MoonrakerOpcp::reply(request, OPCP_REJECTED, reason).dump());
                return BAMBU_NETWORK_SUCCESS;
            }
            auto respond = [router, request, command, path, to](PrinterFileChange change) {
                const int result = !change.answered ? OPCP_UNAVAILABLE :
                                   change.result == BAMBU_NETWORK_SUCCESS ? BAMBU_NETWORK_SUCCESS : OPCP_REJECTED;
                nlohmann::json answer = MoonrakerOpcp::reply(request, result, result == BAMBU_NETWORK_SUCCESS ? std::string() : change.reason);
                if (result == BAMBU_NETWORK_SUCCESS && answer.contains("files") && answer["files"].is_object()) {
                    answer["files"]["path"] = path;
                    if (command == "move")
                        answer["files"]["to"] = to;
                }
                router.deliver(answer.dump());
            };
            const int sent = command == "mkdir" ? make_printer_directory(dev_id, path, respond) :
                             command == "rmdir" ? remove_printer_directory(dev_id, path, respond) :
                                                  move_printer_file(dev_id, path, to, respond);
            return sent == BAMBU_NETWORK_SUCCESS ? BAMBU_NETWORK_SUCCESS : sent;
        }
    }

    const ConnectionSettings action_connection = get_connection_settings();
    const bool              no_state          = m_printer.available.empty() && m_printer.config.tools.empty();
    // The Device tab's chamber light and toolhead commands may come before any status, or for a light the
    // agent knows by name rather than from Klipper's objects.
    if (request.contains("system") && request["system"].contains("command") &&
        request["system"]["command"].is_string() && request["system"]["command"].get<std::string>() == "ledctrl") {
        const auto& system = request["system"];
        const auto text = [&](const char* key) {
            return system.contains(key) && system[key].is_string() ? system[key].get<std::string>() : std::string();
        };
        const std::string node = text("led_node");
        const std::string light = chamber_light();
        if (node == "chamber_light" && !light.empty()) {
            const std::string mode  = text("led_mode");
            const auto        space = light.find(' ');
            if (space == std::string::npos || (mode != "on" && mode != "off"))
                return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
            const std::string name  = light.substr(space + 1);
            const std::string level = mode == "on" ? "1" : "0";
            if (light.compare(0, space, "output_pin") == 0)
                send_gcode_async(action_connection, "SET_PIN PIN=" + name + " VALUE=" + level, {});
            else
                send_gcode_async(action_connection, "SET_LED LED=" + name + " RED=" + level + " GREEN=" + level + " BLUE=" + level + " WHITE=" + level, {});
            return BAMBU_NETWORK_SUCCESS;
        }
        if (no_state) {
            if (node == "chamber_light")
                return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
            return BAMBU_NETWORK_SUCCESS;
        }
    }
    if (no_state && request.contains("print") && request["print"].contains("command") &&
        request["print"]["command"].is_string()) {
        const std::string cmd = request["print"]["command"].get<std::string>();
        if (cmd == "set_nozzle_temp" && request["print"].contains("target_temp") && request["print"]["target_temp"].is_number()) {
            const int         temp         = request["print"]["target_temp"].get<int>();
            const int         extruder_idx = request["print"].contains("extruder_index") && request["print"]["extruder_index"].is_number()
                                                 ? request["print"]["extruder_index"].get<int>()
                                                 : 0;
            const std::string heater = extruder_idx == 0 ? "extruder" : "extruder" + std::to_string(extruder_idx);
            send_gcode_async(action_connection, "SET_HEATER_TEMPERATURE HEATER=" + heater + " TARGET=" + std::to_string(temp), {});
            return BAMBU_NETWORK_SUCCESS;
        }
        if (cmd == "select_extruder") {
            const auto& print = request.at("print");
            const auto  index = print.find("extruder_index");
            if (index == print.end() || !index->is_number_integer() ||
                index->get<long long>() < 0 ||
                index->get<long long>() >= MAX_TOOLHEADS)
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            const int      toolhead = index->get<int>();
            const uint64_t selected = tool_select_tracker.start();
            dispatch_status(dev_id);
            send_gcode_async(action_connection, "T" + std::to_string(toolhead),
                             [this, guard = callback_guard, dev_id, selected, generation = connect_generation.load()](const Outcome& outcome) {
                                 std::lock_guard<std::mutex> lock(guard->mutex);
                                 if (!guard->alive || connect_generation.load() != generation)
                                     return;
                                 tool_select_tracker.finish(selected, outcome.kind == Outcome::accepted);
                                 dispatch_status(dev_id);
                             });
            return BAMBU_NETWORK_SUCCESS;
        }
    }

    MoonrakerOpcp::Action action;
    uint64_t              generation = 0; // What the command changes later belongs to the printer it is sent to
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        const auto             print_it = request.find("print");
        const bool             has_print = print_it != request.end() && print_it->is_object();
        const std::string      cmd = has_print ? safe_json_string(*print_it, "command") : std::string();
        bool                   custom_action = false;
        const auto             make_heater_action = [&](const DeviceHeater& heater, const nlohmann::json& body, const char* field,
                                                        bool chamber) {
            Action             result;
            const auto         space = heater.object.find(' ');
            if (heater.object.empty() || space == std::string::npos) {
                result.kind = Kind::unsupported;
                return std::pair<Action, int>{std::move(result), 0};
            }
            const auto temp_it = body.find(field);
            if (temp_it == body.end() || !temp_it->is_number_integer()) {
                result.kind = Kind::invalid;
                return std::pair<Action, int>{std::move(result), 0};
            }
            const long long target = temp_it->get<long long>();
            if (target != 0 && (target < std::max(heater.min_temp, 0) || target > heater.max_temp)) {
                result.kind = Kind::invalid;
                return std::pair<Action, int>{std::move(result), 0};
            }
            if (!m_printer.available.empty() && m_printer.available.count(heater.object) == 0) {
                return std::pair<Action, int>{std::move(result), ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE};
            }
            result.kind   = Kind::gcode;
            result.script = !heater.gcode.empty() ? heater.gcode + std::to_string(target) :
                                                    "SET_HEATER_TEMPERATURE HEATER=" + heater.object.substr(space + 1) + " TARGET=" +
                                                        std::to_string(target);
            if (chamber)
                result.refused_result = -1;
            return std::pair<Action, int>{std::move(result), 0};
        };
        if (has_print && cmd == "set_filament_box_temp") {
            const std::vector<DeviceHeater> heaters = filament_box_heaters();
            custom_action                           = true;
            const auto id_it                        = print_it->find("id");
            if (heaters.empty()) {
                action.kind = Kind::unsupported;
            } else if (id_it == print_it->end() || !id_it->is_number_integer() || id_it->get<long long>() < 0 ||
                       id_it->get<long long>() >= static_cast<long long>(heaters.size())) {
                action.kind = Kind::invalid;
            } else {
                auto [built, error] = make_heater_action(heaters[id_it->get<size_t>()], *print_it, "temp", false);
                if (error != 0)
                    return error;
                action = std::move(built);
            }
        } else if (has_print && cmd == "set_ctt" && !chamber_heater().object.empty()) {
            auto [built, error] = make_heater_action(connected_chamber_heater(), *print_it, "ctt_val", true);
            if (error != 0)
                return error;
            action        = std::move(built);
            custom_action = true;
        }
        if (!custom_action)
            action = MoonrakerOpcp::command(m_printer, request);
        generation = m_report_gate->generation.load();
        if (action.kind == Kind::dismiss_error) {
            m_printer.dismissed = MoonrakerOpcp::fault(m_printer);
        }
    }

    const MessageRouter router      = make_message_router(dev_id);
    const int           unreachable = action.kind == Kind::emergency_stop ? OPCP_NOT_CONNECTED : OPCP_UNAVAILABLE;
    const auto          respond     = [router, request, refused = action.refused_result, unreachable](const Outcome& outcome) {
        const int result = outcome.kind == Outcome::accepted ? 0 : outcome.kind == Outcome::refused ? refused : unreachable;
        router.deliver(MoonrakerOpcp::reply(request, result, outcome.reason).dump());
    };

    switch (action.kind) {
    case Kind::unsupported:
        // The caller shows this code as "not supported on this printer", so success would make a control look like it worked
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: no translation for " << command_name(request) << ", dropping";
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    case Kind::invalid:
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: missing or wrong field in " << command_name(request);
        return BAMBU_NETWORK_ERR_INVALID_RESULT;
    case Kind::done: break;
    case Kind::refuse: router.deliver(MoonrakerOpcp::reply(request, OPCP_REJECTED, action.reason).dump()); break;
    case Kind::gcode: {
        const ConnectionSettings connection = get_connection_settings();
        const bool               tool_select = command_name(request) == "print.select_extruder";
        const uint64_t           selection   = tool_select ? tool_select_tracker.start() : 0;
        if (tool_select)
            dispatch_status(dev_id);
        send_gcode_async(connection, action.script,
                         [respond, router, action, generation, gate = m_report_gate, connection,
                          timings = command_timings, tool_select, selection, dev_id, this,
                          guard = callback_guard, connect_gen = connect_generation.load()](const Outcome& outcome) {
                             if (outcome.kind == Outcome::refused && !action.recover.empty()) {
                                 command_request(connection, timings, GCODE_SCRIPT_PATH, {{"script", action.recover}}, {}).perform();
                             }
                             respond(outcome);
                             if (tool_select) {
                                 std::lock_guard<std::mutex> lock(guard->mutex);
                                 if (guard->alive && connect_generation.load() == connect_gen) {
                                     tool_select_tracker.finish(selection, outcome.kind == Outcome::accepted);
                                     dispatch_status(dev_id);
                                 }
                             }
                             if (outcome.kind == Outcome::accepted && action.light_on) {
                                 queue_messages(router, gate, generation, [light_on = *action.light_on](MoonrakerPrinterAgent& agent) {
                                     std::lock_guard<std::recursive_mutex> lock(agent.payload_mutex);
                                     agent.m_printer.light_on = light_on;
                                     return agent.build_report();
                                 });
                             }
                         });
        break;
    }
    case Kind::print_action:
        // The app was told that it is accepted, so it goes to this printer also once the agent has turned to another one
        enqueue_command([this, respond, script = action.script,
                         connection = get_connection_settings()] { respond(post_print_action(script, connection)); },
                        [respond] { respond({Outcome::unreachable, NOT_REACHED}); });
        break;
    case Kind::emergency_stop:
        // Not in the queue, where it would wait for the command that is running
        command_request(get_connection_settings(), command_timings, "/printer/emergency_stop", nlohmann::json::object(), respond).perform();
        break;
    case Kind::dismiss_error: respond({Outcome::accepted, {}}); [[fallthrough]];
    case Kind::report:
        queue_messages(router, m_report_gate, generation, [](MoonrakerPrinterAgent& agent) -> std::vector<std::string> {
            std::lock_guard<std::recursive_mutex> lock(agent.payload_mutex);
            // A report marks the printer connected, and the app keeps asking for one
            if (!agent.m_printer_there) {
                return {};
            }
            agent.m_sent_capabilities = nullptr; // So that the report has the manifest
            return agent.build_report();
        });
        break;
    case Kind::version:
    case Kind::capabilities:
        // Built like a report, so that an older manifest never follows a newer one
        queue_messages(router, m_report_gate, generation, [request, kind = action.kind](MoonrakerPrinterAgent& agent) {
            std::lock_guard<std::recursive_mutex> lock(agent.payload_mutex);
            nlohmann::json answer = MoonrakerOpcp::reply(request, 0);
            answer["info"].update((kind == Kind::version ? MoonrakerOpcp::version(agent.m_printer) :
                                                           MoonrakerOpcp::manifest(agent.build_capabilities_locked()))
                                      .at("info"));
            return std::vector<std::string>{answer.dump()};
        });
        break;
    }
    return BAMBU_NETWORK_SUCCESS;
}

bool MoonrakerPrinterAgent::init_device_info(const PrinterConnectionParams& params)
{
    device_info         = MoonrakerDeviceInfo{};
    auto* preset_bundle = GUI::wxGetApp().preset_bundle;
    if (!preset_bundle) {
        return false;
    }

    device_info.dev_ip     = params.host;
    device_info.port       = params.port;
    device_info.api_key    = params.password;
    device_info.use_ssl    = params.use_ssl;
    device_info.base_url   = normalize_base_url(params.use_ssl, params.host, params.port);
    device_info.dev_id     = params.dev_id;
    device_info.version    = "";
    device_info.dev_name   = device_info.dev_id;
    device_info.ca_file    = params.ca_file;
    // With printer agents on, the preset may be another agent's, whose model must not name this printer.
    const DeviceManager* dev  = GUI::wxGetApp().getDeviceManager();
    device_info.preset_host   = !dev || !dev->cross_agent_selection() || GUI::wxGetApp().preset_printer_agent_id() == get_agent_info().id;

    init_device_model(params.dev_id, GUI::wxGetApp().app_config, *preset_bundle);
    return true;
}

void MoonrakerPrinterAgent::init_device_model(const std::string& dev_id, const AppConfig* app_config, PresetBundle& preset_bundle)
{
    auto& preset = preset_bundle.printers.get_edited_preset();
    device_info.model_name = preset.config.opt_string("printer_model");
    device_info.model_id = preset.get_printer_type(&preset_bundle);

    // A saved connection must not inherit an unrelated edited preset's identity.
    if (!app_config)
        return;
    const auto& machines = app_config->get_local_machines();
    const auto saved = machines.find(dev_id);
    if (saved == machines.end() || saved->second.printer_agent_id != get_agent_info().id)
        return;

    const auto& printer_type = saved->second.printer_type;
    device_info.model_code = saved->second.model_code;
    device_info.model_id = printer_type;
    device_info.model_name = printer_type;
    for (const auto& vendor : preset_bundle.vendors)
        for (const auto& model : vendor.second.models)
            if (!printer_type.empty() && (model.model_id == printer_type || model.name == printer_type)) {
                device_info.model_name = model.name;
                if (!model.model_id.empty()) device_info.model_id = model.model_id;
                return;
            }
}

MoonrakerPrinterAgent::ConnectionSettings MoonrakerPrinterAgent::get_connection_settings() const
{
    std::lock_guard<std::recursive_mutex> lock(connect_mutex);
    ConnectionSettings connection;
    connection.dev_id   = device_info.dev_id;
    connection.base_url = device_info.base_url;
    connection.api_key  = device_info.api_key;
    connection.use_ssl  = device_info.use_ssl;
    connection.ca_file  = device_info.ca_file;
    return connection;
}

MoonrakerPrinterAgent::MoonrakerDeviceInfo MoonrakerPrinterAgent::snapshot_device_info() const
{
    std::lock_guard<std::recursive_mutex> lock(connect_mutex);
    return device_info;
}

void MoonrakerPrinterAgent::release_fetch_slot() noexcept
{
    // Notified with the lock held, because shutdown() may end the agent as soon as it sees the 0
    std::lock_guard<std::mutex> lock(fetch_lifecycle_mutex);
    filament_fetch_in_flight.fetch_sub(1, std::memory_order_relaxed);
    fetch_done_cv.notify_all();
}

void MoonrakerPrinterAgent::release_file_operation_slot() noexcept
{
    std::lock_guard<std::mutex> lock(fetch_lifecycle_mutex);
    file_operations_in_flight.fetch_sub(1, std::memory_order_relaxed);
    fetch_done_cv.notify_all();
}

MoonrakerPrinterAgent::ConnectionSettings MoonrakerPrinterAgent::connection_snapshot(std::uint64_t& generation) const
{
    std::lock_guard<std::recursive_mutex> lock(connect_mutex);
    generation = file_generation->load(std::memory_order_acquire);
    return get_connection_settings();
}

bool MoonrakerPrinterAgent::start_file_operation(std::uint64_t generation, std::function<void(const std::function<bool()>&)> work)
{
    const auto epoch = file_generation;
    {
        std::lock_guard<std::mutex> lock(fetch_lifecycle_mutex);
        if (shutting_down.load() || epoch->load(std::memory_order_acquire) != generation)
            return false;
        file_operations_in_flight.fetch_add(1, std::memory_order_relaxed);
    }
    FileOperationSlotGuard guard{*this};
    const auto cancelled = [this, epoch, generation] {
        return shutting_down.load() || epoch->load(std::memory_order_acquire) != generation;
    };
    try {
        std::thread([work = std::move(work), guard = std::move(guard), cancelled]() mutable {
            try {
                work(cancelled);
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: file operation failed: " << e.what();
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: file operation failed: unknown exception";
            }
        }).detach();
    } catch (...) {
        return false;
    }
    return true;
}

void MoonrakerPrinterAgent::configure_http(Http& http, const ConnectionSettings& connection)
{
    // The printer's certificate is verified only against a CA file the user configured, so a
    // self-signed certificate works without one
    http.tls_verify(!connection.ca_file.empty());
    if (!connection.ca_file.empty()) {
        http.ca_file(connection.ca_file);
    }
}

bool MoonrakerPrinterAgent::get_json(const ConnectionSettings&    connection,
                                     const std::string&           url,
                                     const std::function<bool()>& cancelled,
                                     nlohmann::json&              json,
                                     std::string&                 error,
                                     unsigned*                    http_status) const
{
    std::string response_body;
    bool        success = false;
    std::string http_error;
    unsigned    answer_status = 0;

    auto http = Http::get(url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_progress(cancel_when(cancelled))
        .on_complete([&](std::string body, unsigned status) {
            note_answer(status != 0);
            answer_status = status;
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            note_answer(status != 0);
            answer_status = status;
            http_error    = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (http_status != nullptr) {
        *http_status = answer_status;
    }
    if (!success) {
        error = http_error.empty() ? "Connection failed" : http_error;
        return false;
    }

    json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        error = "Invalid JSON response";
        return false;
    }
    return true;
}

bool MoonrakerPrinterAgent::fetch_device_info(const ConnectionSettings&    connection,
                                              MoonrakerDeviceInfo&         info,
                                              std::string&                 error,
                                              const std::function<bool()>& cancelled) const
{
    // A failed query must not leave a previous advertisement in the caller's copy.
    info.advertised_model.clear();
    info.identity_fetched = false;

    nlohmann::json json;
    if (!get_json(connection, join_url(connection.base_url, "/server/info"), cancelled, json, error)) {
        return false;
    }

    nlohmann::json result = json.contains("result") ? json["result"] : json;
    info.dev_name         = result.value("machine_name", result.value("hostname", ""));
    info.version          = result.value("moonraker_version", "");
    info.klippy_state     = result.value("klippy_state", "");

    // Vendor forks (Qidi among them) may report the printer model here. It is a report from the
    // printer, unlike model_id/model_name, which come from the selected Orca preset.
    const auto model_it = result.find("model");
    if (model_it != result.end() && model_it->is_string()) {
        std::string advertised_model = model_it->get<std::string>();
        boost::trim(advertised_model);
        info.advertised_model = std::move(advertised_model);
    }
    info.identity_fetched = true;
    return true;
}

bool MoonrakerPrinterAgent::query_printer_status(const ConnectionSettings&    connection,
                                                 nlohmann::json&              status,
                                                 std::string&                 error,
                                                 const std::function<bool()>& cancelled) const
{
    std::string query;
    for (const std::string& object : selected_status_objects())
        query += (query.empty() ? '?' : '&') + Http::url_encode(object);
    nlohmann::json json;
    if (!get_json(connection, join_url(connection.base_url, "/printer/objects/query" + query), cancelled, json, error)) {
        return false;
    }

    if (!json.contains("result") || !json["result"].contains("status")) {
        error = "Unexpected JSON structure";
        return false;
    }

    status = json["result"]["status"];
    return true;
}

bool MoonrakerPrinterAgent::send_ws_rpc(const std::string& method, const nlohmann::json& params)
{
    const ConnectionSettings connection = get_connection_settings();

    WsEndpoint endpoint;
    if (!parse_ws_endpoint(connection.base_url, endpoint)) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: send_ws_rpc has no usable websocket for base_url="
                                   << connection.base_url;
        return false;
    }

    nlohmann::json request;
    request["jsonrpc"] = "2.0";
    request["method"]  = method;
    if (!params.is_null()) {
        request["params"] = params;
    }
    request["id"] = next_jsonrpc_id++;
    const std::string body = request.dump();

    std::vector<std::string> ports{endpoint.port};
    const std::string default_port = endpoint.secure ? MOONRAKER_DEFAULT_TLS_PORT : MOONRAKER_DEFAULT_PORT;
    if (endpoint.port != default_port) {
        ports.emplace_back(default_port);
    }

    for (const auto& port : ports) {
        try {
            MoonrakerWebsocket ws{endpoint.secure, connection.api_key, connection.ca_file};
            ws.connect(endpoint.host, port, std::chrono::seconds(5));
            ws.tls_handshake(endpoint.host);

            std::string host_header = bracket_host_for_header(endpoint.host);
            if (!port.empty() && port != default_port) {
                host_header += ":" + port;
            }
            ws.handshake(host_header, endpoint.target);
            ws.text(true);
            ws.write(body);

            ws.expires_after(std::chrono::seconds(2));
            std::string response;
            std::string read_error;
            ws.read(response, read_error);

            ws.close();
            BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: sent " << method << " over "
                                    << (endpoint.secure ? "wss" : "ws") << " to "
                                    << endpoint.host << ":" << port;
            return true;
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: " << method << " over ws to " << endpoint.host
                                       << ":" << port << " failed: " << e.what();
        }
    }
    return false;
}

bool moonraker_parse_webcam_list(const nlohmann::json& response, const std::string& base_url,
                                 MoonrakerWebcamSelection& out)
{
    const auto result = response.contains("result") ? response["result"] : response;
    if (!result.contains("webcams") || !result["webcams"].is_array()) {
        out.error = "Unexpected JSON structure";
        return false;
    }

    for (const auto& webcam : result["webcams"]) {
        if (!webcam.is_object()) {
            continue;
        }
        // /server/webcams/list returns disabled webcams too; skip them.
        if (webcam.contains("enabled") && webcam["enabled"].is_boolean() && !webcam["enabled"].get<bool>()) {
            continue;
        }
        if (webcam.contains("stream_url") && webcam["stream_url"].is_string() &&
            !webcam["stream_url"].get<std::string>().empty()) {
            out.url  = webcam["stream_url"].get<std::string>();
            out.mode = CameraStreamMode::http;
        } else if (webcam.contains("snapshot_url") && webcam["snapshot_url"].is_string() &&
                   !webcam["snapshot_url"].get<std::string>().empty()) {
            out.url  = webcam["snapshot_url"].get<std::string>();
            out.mode = CameraStreamMode::http_snapshot;
        }
        if (webcam.contains("name") && webcam["name"].is_string()) {
            out.name = webcam["name"].get<std::string>();
        }
        if (!out.url.empty()) {
            break;
        }
    }

    if (out.url.empty()) {
        out.error = "No enabled webcam";
        return false;
    }

    if (out.url.rfind("rtsp://", 0) == 0 || out.url.rfind("rtsps://", 0) == 0) {
        out.mode = CameraStreamMode::rtsp;
    } else if (out.url.rfind("http", 0) != 0 && out.url.front() == '/') {
        // why: Moonraker's API port serves a JSON 404 for /webcam; relative camera URLs use the printer web root.
        const size_t scheme_end      = base_url.find("://");
        const size_t authority_start = scheme_end == std::string::npos ? 0 : scheme_end + 3;
        const size_t authority_end   = base_url.find('/', authority_start);
        const std::string scheme     = scheme_end == std::string::npos ? "" : base_url.substr(0, scheme_end + 3);
        std::string authority        = base_url.substr(authority_start, authority_end - authority_start);
        const size_t port_start      = authority.rfind(':');
        if (port_start != std::string::npos && port_start + 1 < authority.size() &&
            std::all_of(authority.begin() + port_start + 1, authority.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            authority.erase(port_start);
        }
        out.url = scheme + authority + out.url;
    } else if (out.url.rfind("http", 0) != 0) {
        out.error = "Unsupported webcam URL";
        return false;
    }

    return true;
}

bool MoonrakerPrinterAgent::fetch_webcam_info(const ConnectionSettings& connection, uint64_t generation)
{
    std::string camera_url;
    std::string webcam_name;
    CameraStreamMode stream_mode = CameraStreamMode::none;
    std::string error;
    try {
        std::string response_body;
        bool        success = false;
        std::string http_error;

        auto http = Http::get(join_url(connection.base_url, "/server/webcams/list"));
        configure_http(http, connection);
        if (!connection.api_key.empty()) {
            http.header("X-Api-Key", connection.api_key);
        }
        http.timeout_connect(5)
            .timeout_max(10)
            .on_complete([&](std::string body, unsigned status_code) {
                if (status_code == 200) {
                    response_body = body;
                    success       = true;
                } else {
                    http_error = "HTTP error: " + std::to_string(status_code);
                }
            })
            .on_error([&](std::string body, std::string err, unsigned status_code) {
                http_error = err;
                if (status_code > 0) {
                    http_error += " (HTTP " + std::to_string(status_code) + ")";
                }
            })
            .on_progress([this](Http::Progress, bool& cancel) { cancel = ws_stop.load(); })
            .perform_sync();

        if (!success) {
            error = http_error.empty() ? "Connection failed" : http_error;
        } else {
            BOOST_LOG_TRIVIAL(debug) << "[Moonraker Diagnostic] " << connection.base_url
                                     << " webcams list: " << response_body.size() << " bytes";
            auto json = nlohmann::json::parse(response_body, nullptr, false, true);
            if (json.is_discarded()) {
                error = "Invalid JSON response";
            } else {
                MoonrakerWebcamSelection selection;
                if (moonraker_parse_webcam_list(json, connection.base_url, selection)) {
                    camera_url  = selection.url;
                    stream_mode = selection.mode;
                    webcam_name = selection.name;
                } else {
                    error = selection.error;
                }
            }
        }
    } catch (const std::exception& e) {
        error = e.what();
    } catch (...) {
        error = "Unknown webcam discovery error";
    }

    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        if (generation == connect_generation.load()) {
            m_printer.webcam_url  = error.empty() ? camera_url : "";
            m_printer.webcam_mode = error.empty() ? stream_mode : CameraStreamMode::none;
        }
    }
    if (!error.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: webcam discovery failed: " << error;
        return false;
    }
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: selected webcam '" << webcam_name << "' with camera URL " << camera_url;
    return true;
}

Http MoonrakerPrinterAgent::command_request(const ConnectionSettings& connection, const CommandTimings& timings, const std::string& path,
                                            const nlohmann::json& body, OnOutcomeFn on_outcome)
{
    // Http reports the bytes of the body that were sent, also of a request that fails. Every command has a body, at least "{}".
    const std::string payload = body.dump();
    const auto        sent    = std::make_shared<std::size_t>(0);

    auto http = Http::post(join_url(connection.base_url, path));
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(payload)
        .timeout_connect(static_cast<long>(timings.connect.count()))
        .timeout_max(static_cast<long>(timings.total.count()))
        .on_progress([sent](Http::Progress progress, bool&) { *sent = progress.ulnow; })
        .on_complete([on_outcome](std::string, unsigned) {
            if (on_outcome) {
                on_outcome({Outcome::accepted, {}});
            }
        })
        .on_error([on_outcome, path, sent, size = payload.size()](std::string answer, std::string error, unsigned status_code) {
            Outcome outcome;
            if (status_code == 0) {
                // The printer may be running what was sent as a whole, and a second try would run it twice
                if (*sent >= size) {
                    outcome.kind = Outcome::accepted;
                } else {
                    outcome.reason = NOT_REACHED;
                }
            } else {
                const nlohmann::json                parsed = nlohmann::json::parse(answer, nullptr, false);
                const nlohmann::json::json_pointer message("/error/message");
                if (parsed.contains(message) && parsed.at(message).is_string()) {
                    outcome.reason = parsed.at(message).get<std::string>();
                }
                if (outcome.reason.empty()) {
                    outcome.reason = "HTTP " + std::to_string(status_code);
                }
                // Moonraker answers 503 for Klipper: it is not there, or it went away over the command, as a restart does
                if (status_code != 503) {
                    outcome.kind = Outcome::refused;
                } else if (outcome.reason == "Klippy Disconnected") {
                    outcome = {Outcome::accepted, {}};
                }
            }
            if (outcome.kind != Outcome::accepted) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: " << path << " failed: " << outcome.reason << " " << error;
            }
            if (on_outcome) {
                on_outcome(outcome);
            }
        });
    return http;
}

MoonrakerPrinterAgent::Outcome MoonrakerPrinterAgent::post_print_action(const std::string&        action,
                                                                        const ConnectionSettings& connection) const
{
    // why: /printer/print/{pause,resume,cancel} map to Klipper's pause_resume
    // webhook (a direct interrupt). A raw PAUSE/RESUME/CANCEL_PRINT queued through
    // /printer/gcode/script waits behind the gcode queue and can no-op while the
    // printer is busy (long move, heating, inside a macro).
    Outcome result;
    command_request(connection, command_timings, "/printer/print/" + action, nlohmann::json::object(),
                    [&result](const Outcome& outcome) { result = outcome; })
        .perform_sync();
    return result;
}

void MoonrakerPrinterAgent::send_gcode_async(const ConnectionSettings& connection, const std::string& gcode, OnOutcomeFn on_outcome) const
{
    command_request(connection, command_timings, GCODE_SCRIPT_PATH, {{"script", gcode}}, std::move(on_outcome)).perform();
}

bool MoonrakerPrinterAgent::send_gcode(const std::string& dev_id, const std::string& gcode) const
{
    return send_gcode_sync(dev_id, gcode);
}

bool MoonrakerPrinterAgent::send_gcode_sync(const std::string& dev_id, const std::string& gcode) const
{
    // why: snapshot then release - holding connect_mutex across the blocking HTTP call
    // would stall any UI-thread handle_request waiting to take its own snapshot.
    return send_gcode(dev_id, gcode, get_connection_settings());
}

bool MoonrakerPrinterAgent::send_gcode(const std::string& dev_id, const std::string& gcode,
                                       const ConnectionSettings& connection) const
{
    nlohmann::json payload;
    payload["script"]       = gcode;
    std::string payload_str = payload.dump();

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto full_url = join_url(connection.base_url, GCODE_SCRIPT_PATH);
    auto http = Http::post(full_url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(payload_str)
        .timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status_code) {
            if (status_code == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status_code);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status_code) {
            http_error = err;
            if (status_code > 0) {
                http_error += " (HTTP " + std::to_string(status_code) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: send_gcode failed: " << http_error;
        return false;
    }

    return true;
}

bool MoonrakerPrinterAgent::fetch_object_list(const ConnectionSettings&    connection,
                                              std::set<std::string>&       objects,
                                              std::string&                 error,
                                              const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    if (!get_json(connection, join_url(connection.base_url, "/printer/objects/list"), cancelled, json, error)) {
        return false;
    }

    nlohmann::json result = json.contains("result") ? json["result"] : json;
    if (!result.contains("objects") || !result["objects"].is_array()) {
        error = "Unexpected JSON structure";
        return false;
    }

    objects.clear();
    for (const auto& entry : result["objects"]) {
        if (entry.is_string()) {
            objects.insert(entry.get<std::string>());
        }
    }

    return !objects.empty();
}

int MoonrakerPrinterAgent::heater_min_target(const nlohmann::json& settings, const std::string& object)
{
    double lowest = 0;
    if (settings.is_object() && settings.contains(object) && settings[object].is_object()) {
        for (const char* option : {"min_temp", "target_min_temp"}) {
            if (settings[object].contains(option) && settings[object][option].is_number()) {
                lowest = std::max(lowest, settings[object][option].get<double>());
            }
        }
    }
    return static_cast<int>(std::ceil(lowest));
}

MoonrakerPrinterAgent::DeviceHeater MoonrakerPrinterAgent::connected_chamber_heater() const
{
    DeviceHeater heater = chamber_heater();
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    if (!heater.object.empty())
        heater.min_temp = heater_min_target(m_settings, heater.object);
    return heater;
}

bool MoonrakerPrinterAgent::fetch_config(const ConnectionSettings&    connection,
                                         nlohmann::json&              settings,
                                         std::string&                 error,
                                         const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    if (!get_json(connection, join_url(connection.base_url, "/printer/objects/query?configfile"), cancelled, json, error)) {
        return false;
    }

    // Only an old Klipper has no settings, not even empty ones: they stay empty while Klipper starts and when it finds an
    // error in the config, although it has already read the file then
    const nlohmann::json::json_pointer checked("/result/status/configfile/settings");
    const nlohmann::json::json_pointer sections = json.contains(checked) ?
                                                      checked :
                                                      nlohmann::json::json_pointer("/result/status/configfile/config");
    if (!json.contains(sections) || !json[sections].is_object() || json[sections].empty()) {
        error = "Klipper has no config to tell";
        return false;
    }
    settings = std::move(json[sections]);
    return true;
}

bool MoonrakerPrinterAgent::refresh_config(const ConnectionSettings& connection, const std::function<bool()>& cancelled)
{
    std::set<std::string> objects;
    nlohmann::json        settings;
    std::string           error;
    const bool            has_objects = fetch_object_list(connection, objects, error, cancelled);
    if (!has_objects && !cancelled()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: object list unavailable: " << error;
    }
    const bool has_settings = !cancelled() && fetch_config(connection, settings, error, cancelled);
    if (!has_settings && !cancelled()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: printer configuration unavailable: " << error;
    }

    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    // Under the lock connect_printer replaces the state under, so a superseded connection never writes into the next one's
    if (cancelled()) {
        return false;
    }
    // A Klipper that cannot load its config lists next to nothing, so its list does not replace a complete one
    if (has_objects && (has_settings || m_settings.is_null())) {
        m_printer.available = std::move(objects);
    }
    if (has_settings) {
        m_settings = std::move(settings);
    }
    m_printer.config = MoonrakerOpcp::read_config(m_settings, m_printer.available);
    return has_objects && has_settings;
}

std::set<std::string> MoonrakerPrinterAgent::status_objects(const std::set<std::string>&        available,
                                                            const MoonrakerOpcp::PrinterConfig& config)
{
    std::set<std::string> objects = {"print_stats", "virtual_sdcard", "webhooks"};
    for (const MoonrakerOpcp::Tool& tool : config.tools) {
        objects.insert(tool.extruder);
        objects.insert(tool.part_fan);
    }
    objects.insert({config.aux_fan, config.chamber_fan, config.chamber_heater, config.chamber_sensor});
    objects.erase(std::string()); // What the printer does not have

    if (!available.empty()) {
        if (available.count("heater_bed") != 0) {
            objects.insert("heater_bed");
        }
        if (available.count("fan") != 0) {
            objects.insert("fan");
        }

        // Add toolhead for homing status
        if (available.count("toolhead") != 0) {
            objects.insert("toolhead");
        }

        // Add gcode_move for the print speed
        if (available.count("gcode_move") != 0) {
            objects.insert("gcode_move");
        }

        // Add display_status for layer info (if available)
        if (available.count("display_status") != 0) {
            objects.insert("display_status");
        }
    } else {
        objects.insert("extruder");
        objects.insert("heater_bed");
        objects.insert("toolhead"); // Add toolhead as fallback
        objects.insert("fan");      // Try to subscribe to fan as fallback
        objects.insert("gcode_move");
    }
    return objects;
}

std::set<std::string> MoonrakerPrinterAgent::selected_status_objects() const
{
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    std::set<std::string> objects = status_objects(m_printer.available, m_printer.config);
    const std::string     light   = chamber_light();
    if (!light.empty() && m_printer.available.count(light) != 0)
        objects.insert(light);
    if (const std::string sensor = find_chamber_sensor(m_printer.available, chamber_sensor());
        !sensor.empty() && sensor.find("protection") == std::string::npos)
        objects.insert(sensor);
    const std::set<std::string> filaments = filament_objects();
    if (m_printer.available.empty()) {
        objects.insert(filaments.begin(), filaments.end());
    } else {
        for (const std::string& name : filaments)
            if (m_printer.available.count(name) != 0)
                objects.insert(name);
    }
    std::vector<DeviceHeater> heaters = filament_box_heaters();
    if (DeviceHeater chamber = chamber_heater(); !chamber.object.empty())
        heaters.push_back(std::move(chamber));
    if (!m_printer.available.empty()) {
        for (const DeviceHeater& heater : heaters)
            if (!heater.object.empty() && m_printer.available.count(heater.object) != 0)
                objects.insert(heater.object);
    }
    objects.erase(std::string());
    return objects;
}

nlohmann::json MoonrakerPrinterAgent::build_capabilities_locked() const
{
    nlohmann::json capabilities = MoonrakerOpcp::capabilities(m_printer);
    const DeviceHeater heater   = connected_chamber_heater();
    if (!heater.object.empty()) {
        if (m_printer.available.empty() || m_printer.available.count(heater.object) != 0)
            capabilities["flags"]["support_chamber_temp_edit"] = {{"min", heater.min_temp}, {"max", heater.max_temp}};
        else
            capabilities["flags"]["support_chamber_temp_edit"] = false;
    }
    return capabilities;
}

bool MoonrakerPrinterAgent::fetch_has_free_storage(const ConnectionSettings& connection, bool& has_free, std::string& error,
                                                   const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    if (!get_json(connection, join_url(connection.base_url, "/server/files/directory?path=gcodes"), cancelled, json, error)) {
        return false;
    }

    const nlohmann::json& result = json.contains("result") ? json["result"] : json;
    if (!result.contains("disk_usage") || !result["disk_usage"].is_object() || !result["disk_usage"].contains("free") ||
        !result["disk_usage"]["free"].is_number()) {
        error = "No disk usage in the directory listing";
        return false;
    }

    has_free = result["disk_usage"]["free"].get<double>() > 0;
    return true;
}

void MoonrakerPrinterAgent::announce_printhost_device()
{
    MoonrakerDeviceInfo info;
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        info = device_info;
    }

    OnMsgArrivedFn ssdp_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        ssdp_fn = on_ssdp_msg_fn;
        if (!ssdp_fn || !info.preset_host || info.dev_id.empty() || info.dev_ip.empty() || info.base_url.empty()) {
            return;
        }
        if (ssdp_announced_host == info.base_url && !ssdp_announced_id.empty()) {
            return;
        }
    }

    // Never asks the printer, since discovery runs on the GUI thread and an unreachable printer would freeze it
    const std::string dev_name = info.model_name.empty() ? "Moonraker Printer" : info.model_name;

    // Discovery is generated by this agent, so it claims no model. The connection applies a model
    // only after /server/info actually reports one; a preset-derived id or display name must not
    // become the device's model through this path. DevManager must leave printer_type and
    // printer_model_advertised untouched for Moonraker-derived agents when it consumes this report.
    nlohmann::json payload;
    payload["dev_name"]     = dev_name;
    payload["dev_id"]       = info.dev_id;
    // With its port: the saved device record takes its dev_ip from here and the next connection
    // reads the port back from it, so a bare IP would mean port 80.
    payload["dev_ip"]       = Http::get_host_header_value(info.base_url);
    payload["dev_type"]     = "";
    payload["dev_signal"]   = "0";
    payload["connect_type"] = "lan";
    payload["bind_state"]   = "free";
    payload["sec_link"]     = "secure";
    payload["ssdp_version"] = "v1";

    ssdp_fn(payload.dump());

    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        ssdp_announced_host = info.base_url;
        ssdp_announced_id   = info.dev_id;

        // Set this as the selected machine if nothing is currently selected
        if (selected_machine.empty()) {
            selected_machine = info.dev_id;
        }
    }
}

void MoonrakerPrinterAgent::dispatch_local_connect(int state, const std::string& dev_id, const std::string& msg)
{
    OnLocalConnectedFn local_fn;
    QueueOnMainFn      queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        local_fn = on_local_connect_fn;
        queue_fn = queue_on_main_fn;
    }
    if (!local_fn) {
        return;
    }

    auto dispatch = [state, dev_id, msg, local_fn]() { local_fn(state, dev_id, msg); };
    if (queue_fn) {
        queue_fn(dispatch);
    } else {
        dispatch();
    }
}

void MoonrakerPrinterAgent::dispatch_printer_connected(const std::string& dev_id)
{
    OnPrinterConnectedFn connected_fn;
    QueueOnMainFn        queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        connected_fn = on_printer_connected_fn;
        queue_fn     = queue_on_main_fn;
    }
    if (!connected_fn) {
        return;
    }

    auto dispatch = [dev_id, connected_fn]() { connected_fn(dev_id); };
    if (queue_fn) {
        queue_fn(dispatch);
    } else {
        dispatch();
    }
}

void MoonrakerPrinterAgent::start_status_stream(const std::string& dev_id, ConnectionSettings connection)
{
    stop_status_stream();
    if (connection.base_url.empty()) {
        return;
    }

    std::lock_guard<std::mutex> lock(ws_abort_mutex);
    ws_stop.store(false);
    webcam_info_next_attempt_ms.store(0);  // new connection: refresh the webcam promptly
    ws_thread = std::thread([this, dev_id, connection = std::move(connection), timings = ws_timings]() mutable {
        run_status_stream(dev_id, std::move(connection), timings);
    });
}

void MoonrakerPrinterAgent::stop_status_stream()
{
    std::thread stopped;
    {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        ws_stop.store(true);
        if (ws_abort) {
            ws_abort();
        }
        // A callback on the stream thread can stop the stream, which then ends on its own and is joined later, outside connect_mutex
        if (ws_thread.get_id() != std::this_thread::get_id()) {
            stopped = std::move(ws_thread);
        }
    }
    if (stopped.joinable()) {
        stopped.join();
    }
}

void MoonrakerPrinterAgent::join_stopped_status_stream()
{
    std::thread stopped;
    {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        // A running stream belongs to a newer connection, so only one that is already stopping is joined
        if (ws_stop.load() && ws_thread.get_id() != std::this_thread::get_id()) {
            stopped = std::move(ws_thread);
        }
    }
    if (stopped.joinable()) {
        stopped.join();
    }
}

void MoonrakerPrinterAgent::run_status_stream(std::string dev_id, ConnectionSettings connection, StatusStreamTimings timings)
{
    WsEndpoint endpoint;
    if (!parse_ws_endpoint(connection.base_url, endpoint)) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: websocket endpoint invalid for base_url=" << connection.base_url;
        return;
    }
    net::io_context       ioc;
    net::steady_timer     backoff{ioc};
    std::function<void()> abort_connection; // Set while a connection attempt runs
    const auto            run = [&](auto&& initiate) { return run_until_done(ioc, ws_stop, initiate); };

    // Registered under the lock stop_status_stream() takes, so a stop either finds this abort or has already set ws_stop
    {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        if (ws_stop.load()) {
            return;
        }
        ws_abort = [&] {
            net::post(ioc, [&] {
                backoff.cancel();
                if (abort_connection) {
                    abort_connection();
                }
            });
        };
    }
    const ScopeGuard clear_abort([this] {
        std::lock_guard<std::mutex> lock(ws_abort_mutex);
        ws_abort = nullptr;
    });
    // Waited for here, so the thumbnail read never outlives the agent; it gives up once ws_stop is set
    const ScopeGuard wait_thumbnail([this] {
        if (job_thumbnail_task.valid()) {
            job_thumbnail_task.wait();
        }
    });

    // Reconnection logic
    ws_reconnect_requested.store(false); // Reset reconnect flag
    filaments_changed = false;           // A change left from the printer connected before
    filaments_changed_seq = 0;
    int retry_count = 0;

    while (!ws_stop.load()) {
        bool connection_lost = false; // Flag to distinguish clean shutdown from unexpected disconnect

        tcp::resolver                     resolver{ioc};
        std::unique_ptr<AsyncWebsocket>   ws;  // Created inside the try so a TLS context failure is caught and retried
        net::steady_timer                 close_deadline{ioc};
        bool                              closing          = false;
        bool                              deadline_pending = false;
        auto                              last_message     = std::chrono::steady_clock::now();
        std::string                       subscription; // The request, which has to outlive its write
        bool                              subscribing      = false;
        net::steady_timer                 subscribe_timer{ioc};
        int                               subscribe_waits  = 0;
        // Writes are serialized: both the resubscription request and the agent's auxiliary JSON-RPC requests go
        // through this queue, and each body stays alive until its write completes.
        struct PendingWrite
        {
            std::shared_ptr<std::string> body;
            std::function<void()>        done;
        };
        std::deque<PendingWrite>            write_queue;
        bool                                write_in_flight = false;
        std::function<void()>               pump_writes;
        pump_writes = [&] {
            if (write_in_flight || write_queue.empty() || !ws || !ws->is_open()) {
                return;
            }
            write_in_flight = true;
            PendingWrite item = std::move(write_queue.front());
            write_queue.pop_front();
            ws->async_write(*item.body, [&, body = item.body, done = std::move(item.done)](beast::error_code ec, std::size_t) mutable {
                write_in_flight = false;
                if (ec) {
                    for (PendingWrite& pending : write_queue) {
                        if (pending.done)
                            pending.done();
                    }
                    write_queue.clear();
                    if (ws)
                        ws->close_socket();
                    if (done)
                        done();
                    return;
                }
                if (done)
                    done();
                pump_writes();
            });
        };
        // Sends a close frame if the websocket is open, and drops the socket when the printer has not answered within timings.close
        const auto close_politely = [&](websocket::close_code code) {
            if (!ws || !ws->is_open() || closing) {
                return;
            }
            closing          = true;
            deadline_pending = true;
            close_deadline.expires_after(timings.close);
            close_deadline.async_wait([&](beast::error_code ec) {
                deadline_pending = false;
                if (!ec) {
                    ws->close_socket();
                }
            });
            ws->async_close(code, [&](beast::error_code) {
                closing = false;
                close_deadline.cancel();
            });
        };
        abort_connection = [&] {
            // Beast reports a closing websocket as not open, and dropping its socket would cut off the close frame
            if (!ws || closing) {
                return;
            }
            if (ws->is_open()) {
                close_politely(websocket::close_code::going_away);
            } else {
                ws->close_socket();
            }
        };
        const ScopeGuard clear_connection_abort([&] { abort_connection = nullptr; });

        // Reads the config, which a restart of Klipper may have changed, and makes the request that fits it
        const auto prepare_subscription = [&] {
            m_config_unread = !refresh_config(connection, [this] { return ws_stop.load(); });
            nlohmann::json objects = nlohmann::json::object();
            for (const std::string& name : selected_status_objects()) {
                objects[name] = nullptr;
            }
            nlohmann::json subscribe;
            subscribe["jsonrpc"]           = "2.0";
            subscribe["method"]            = "printer.objects.subscribe";
            subscribe["params"]["objects"] = std::move(objects);
            subscribe["id"]                = SUBSCRIPTION_ID;
            subscription                   = subscribe.dump();
        };
        // On the same websocket, which goes on receiving meanwhile: Moonraker says there when Klipper gets ready, and
        // replaces the subscription by the new one
        const auto subscribe_again_in = [&](std::chrono::milliseconds delay) {
            ++subscribe_waits;
            subscribe_timer.expires_after(delay); // Ends the wait under way
            subscribe_timer.async_wait([&](beast::error_code ec) {
                --subscribe_waits;
                if (ec || subscribing || !ws->is_open()) {
                    return;
                }
                prepare_subscription();
                if (ws_stop.load()) {
                    return;
                }
                subscribing = true;
                write_queue.push_back({std::make_shared<std::string>(subscription), [&] { subscribing = false; }});
                pump_writes();
            });
        };

        try {
            ws = std::make_unique<AsyncWebsocket>(ioc, endpoint.secure, connection.api_key, TlsTrust::ca_file_or_none(connection.ca_file));

            beast::error_code connect_ec = net::error::host_not_found;
            for (const auto& entry : resolver.resolve(endpoint.host, endpoint.port)) {
                ws->close_socket(); // A failed attempt leaves the socket open
                ws->expires_after(std::chrono::seconds(5));
                connect_ec = run([&](auto&& handler) { ws->async_connect(entry.endpoint(), handler); });
                if (!connect_ec || ws_stop.load()) {
                    break;
                }
            }
            if (connect_ec) {
                throw beast::system_error{connect_ec};
            }
            // Clears the connect deadline, which would otherwise close the socket 5 s after connecting
            ws->expires_never();

            // The TLS handshake has no websocket-level timeout, so bound it like the TCP connect
            ws->expires_after(timings.handshake);
            if (const auto ec = run([&](auto&& handler) { ws->async_tls_handshake(endpoint.host, handler); })) {
                throw beast::system_error{ec};
            }
            ws->expires_never();

            websocket::stream_base::timeout timeouts{};
            timeouts.handshake_timeout = timings.handshake;
            timeouts.idle_timeout      = timings.idle;
            timeouts.keep_alive_pings  = true;
            ws->set_timeout(timeouts);
            // Beast pings on a fixed schedule, so the heartbeat also checks how long the printer has sent no message
            ws->control_callback([&](websocket::frame_type kind, beast::string_view) {
                if (kind == websocket::frame_type::pong && !closing &&
                    std::chrono::steady_clock::now() - last_message >= timings.heartbeat) {
                    send_heartbeat_if_due(dev_id, timings.heartbeat);
                }
            });

            std::string host_header = bracket_host_for_header(endpoint.host);
            if (!endpoint.port.empty() && endpoint.port != (endpoint.secure ? MOONRAKER_DEFAULT_TLS_PORT : MOONRAKER_DEFAULT_PORT)) {
                host_header += ":" + endpoint.port;
            }
            if (const auto ec = run([&](auto&& handler) { ws->async_handshake(host_header, endpoint.target, handler); })) {
                throw beast::system_error{ec};
            }
            ws->text(true);
            on_status_stream_connected();

            // Send client identification
            nlohmann::json identify;
            identify["jsonrpc"]               = "2.0";
            identify["method"]                = "server.connection.identify";
            identify["params"]["client_name"] = "OrcaSlicer";
            identify["params"]["version"]     = MoonrakerPrinterAgent_VERSION;
            identify["params"]["type"]        = "agent";
            identify["params"]["url"]         = "https://github.com/SoftFever/OrcaSlicer";
            identify["id"]                    = 0;
            const std::string identify_payload = identify.dump();
            if (const auto ec = run([&](auto&& handler) { ws->async_write(identify_payload, handler); })) {
                throw beast::system_error{ec};
            }

            m_refused_subscriptions = 0;
            m_subscribe_retries     = 0;
            m_subscribe_in.reset();
            prepare_subscription();

            // Queried before the subscription, so the first status push already carries the storage state and the chamber's range
            if (!ws_stop.load()) {
                refresh_storage(connection);
            }
            auto last_storage_check = std::chrono::steady_clock::now();
            std::chrono::steady_clock::time_point next_filament_read{};
            std::shared_ptr<FilamentRefreshOutcome> filament_refresh;
            const bool event_driven_filament = !filament_objects().empty();

            if (const auto ec = run([&](auto&& handler) { ws->async_write(subscription, handler); })) {
                throw beast::system_error{ec};
            }

            // Eager fetch so AMS data is available immediately after connecting,
            // without waiting on the loop's own refresh clock below.
            if (!event_driven_filament) {
                fetch_filament_info(dev_id, FilamentSyncMode::subscription);
                ams_last_fetch_ms.store(steady_now_ms());
            }

            // Read loop
            while (!ws_stop.load()) {
                on_status_loop_tick(dev_id);
                // Webcam discovery is self-gated (WEBCAM_INFO_REFRESH_INTERVAL_MS) and runs
                // here so the GUI-thread getters stay non-blocking.
                refresh_webcam_info();

                beast::flat_buffer buffer;
                const auto         ec = run([&](auto&& handler) { ws->async_read(buffer, handler); });
                if (ws_stop.load()) {
                    break;
                }
                if (ec == websocket::error::closed) {
                    connection_lost = true;
                    break;
                }
                if (ec) {
                    BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: websocket read error: " << ec.message();
                    connection_lost = true;
                    break;
                }

                // AMS/filament refresh on its own clock: gated independently of
                // ws_last_emit_ms so a steady telemetry stream can't starve it.
                if (!event_driven_filament) {
                    const auto now_ms      = steady_now_ms();
                    const auto last_ams_ms = ams_last_fetch_ms.load();
                    if (last_ams_ms == 0 || now_ms - last_ams_ms >= AMS_REFRESH_INTERVAL_MS) {
                        fetch_filament_info(dev_id, FilamentSyncMode::subscription);
                        ams_last_fetch_ms.store(now_ms);
                    }
                }
                last_message = std::chrono::steady_clock::now();
                // A message shows the printer is answering, so the next drop starts the backoff from reconnect_delay
                retry_count = 0;
                handle_ws_message(dev_id, beast::buffers_to_string(buffer.data()), connection);
                if (event_driven_filament) {
                    const auto now = std::chrono::steady_clock::now();
                    if (filament_refresh && filament_refresh->done.load()) {
                        const bool     ok              = filament_refresh->success.load();
                        const bool     same_generation = filament_refresh->generation == connect_generation.load();
                        const uint64_t seq             = filament_refresh->change_seq;
                        filament_refresh.reset();
                        if (same_generation && !ws_stop.load()) {
                            if (ok) {
                                if (seq == filaments_changed_seq)
                                    filaments_changed = false;
                            } else {
                                filaments_changed = true;
                                next_filament_read = now + timings.filament_retry;
                            }
                        }
                    }
                    if (!filament_refresh && filaments_changed && now >= next_filament_read && !ws_stop.load()) {
                        auto outcome         = std::make_shared<FilamentRefreshOutcome>();
                        outcome->generation  = connect_generation.load();
                        outcome->change_seq  = filaments_changed_seq;
                        const uint64_t generation = outcome->generation;
                        const auto     cancelled  = [this, generation] {
                            return ws_stop.load() || shutting_down.load() || connect_generation.load() != generation;
                        };
                        bool started = false;
                        dispatch_filament_fetch(
                            FilamentSyncMode::subscription,
                            [this, outcome, cancelled](bool apply_inline) {
                                if (apply_inline)
                                    return false;
                                const bool ok = read_filament_systems(false, cancelled);
                                outcome->success.store(ok);
                                outcome->done.store(true);
                                return ok;
                            },
                            &started);
                        if (started)
                            filament_refresh = std::move(outcome);
                    }
                }
                for (nlohmann::json& request : take_ws_requests()) {
                    request["jsonrpc"] = "2.0";
                    request["id"]      = next_jsonrpc_id++;
                    write_queue.push_back({std::make_shared<std::string>(request.dump()), {}});
                }
                pump_writes();
                // Check if handle_ws_message triggered reconnection request
                if (ws_reconnect_requested.exchange(false)) {
                    connection_lost = true;
                    break;
                }
                if (const std::optional<int> delays = std::exchange(m_subscribe_in, std::nullopt)) {
                    subscribe_again_in(timings.reconnect_delay * *delays);
                }
                // Moonraker sends no free space updates, so they are re-read here; its proc stats arrive every second
                if (last_message - last_storage_check >= timings.storage_check && !ws_stop.load()) {
                    last_storage_check = last_message;
                    // Only a status the printer has reported is re-sent
                    if (refresh_storage(connection) && ws_last_emit_ms.load() != 0) {
                        dispatch_status(dev_id);
                    }
                }
            }
        } catch (const std::exception& e) {
            if (!ws_stop.load()) {
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: websocket disconnected: " << e.what();
            }
            connection_lost = true;
        }
        {
            std::lock_guard<std::recursive_mutex> lock(payload_mutex);
            m_printer_there = false; // Until it answers the next one
        }

        close_politely(ws_stop.load() ? websocket::close_code::going_away : websocket::close_code::normal);
        if (ws && !closing) {
            ws->close_socket(); // Ends a write that a broken connection left under way
        }
        for (PendingWrite& pending : write_queue) {
            if (pending.done)
                pending.done();
        }
        write_queue.clear();
        subscribe_timer.cancel();
        ioc.restart();
        // The handlers refer to this connection, so none may be left queued for the next one
        while ((closing || deadline_pending || subscribing || subscribe_waits != 0 || write_in_flight) && ioc.run_one() != 0) {}

        // Exit loop on clean shutdown
        if (!connection_lost) {
            break;
        }

        // Check if we should stop reconnection attempts
        if (ws_stop.load()) {
            break;
        }

        // Exponential backoff before reconnection, capped at 32 times reconnect_delay so a printer that comes back is found again
        const auto delay = timings.reconnect_delay * (1 << std::min(retry_count, MAX_DELAY_DOUBLINGS));
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: Reconnecting in " << delay.count() << "ms (attempt " << (retry_count + 1) << ")";
        backoff.expires_after(delay);
        run([&](auto&& handler) { backoff.async_wait(handler); });
        retry_count++;
    }
}

void MoonrakerPrinterAgent::handle_ws_message(std::string dev_id, std::string payload, ConnectionSettings connection)
{
    auto json = nlohmann::json::parse(payload, nullptr, false);
    if (json.is_discarded()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Invalid WebSocket message JSON";
        return;
    }

    bool updated     = false;
    bool is_critical = false; // Track if this is a critical update that bypasses throttle
    // The subscription answer and every change of the filament objects re-read the trays, once the message is handled
    const auto apply_status = [&](const nlohmann::json& status) {
        update_status_cache(status);
        const std::set<std::string> filaments = filament_objects();
        if (std::any_of(filaments.begin(), filaments.end(), [&](const std::string& name) { return status.contains(name); })) {
            filaments_changed = true;
            ++filaments_changed_seq;
        }
    };

    // Check for subscription response (has "result.status") - initial subscription is critical
    if (json.contains("result") && json["result"].contains("status") && json["result"]["status"].is_object()) {
        apply_status(json["result"]["status"]);
        updated     = true;
        is_critical = true; // Initial subscription response - dispatch immediately
        if (std::exchange(m_refused_subscriptions, 0) != 0) {
            m_subscribe_retries = 0;
        }
        // Once more after each delay, because some printers never tell
        if (m_config_unread && m_subscribe_retries <= MAX_DELAY_DOUBLINGS) {
            retry_subscription();
        }
    } else if (json.contains("error") && json.contains("id") && json["id"] == SUBSCRIPTION_ID) {
        // Klipper is away. Moonraker never takes the subscription up by itself, and tells only of a Klipper that comes back
        // ready, not of one with an error
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: status subscription refused: " << json["error"].dump();
        ++m_refused_subscriptions;
        retry_subscription();
        klipper_is_away(m_refused_subscriptions >= REFUSALS_UNTIL_UNREACHABLE);
        updated     = true;
        is_critical = true;
    }

    // Check for status update notifications
    if (json.contains("method") && json["method"].is_string()) {
        const std::string method = json["method"].get<std::string>();
        if (method == "notify_status_update" && json.contains("params") && json["params"].is_array() && !json["params"].empty() &&
            json["params"][0].is_object()) {
            apply_status(json["params"][0]);
            updated = true;
            // Note: is_critical stays false for regular status updates (telemetry). Klipper's own state is not one:
            // it rarely changes, and the text of an error must not wait for the next update.
            is_critical = json["params"][0].contains("webhooks");
        } else if (method == "notify_klippy_ready") {
            nlohmann::json updates;
            updates["webhooks"]["state"] = "ready";
            // Klipper answers now what it did not before. Until it has, what is known of the job is from before its restart
            if (m_config_unread || m_refused_subscriptions != 0) {
                updates["print_stats"]["state"] = "standby";
                m_subscribe_retries             = 0;
                m_subscribe_in                  = 0;
            }
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
        } else if (method == "notify_klippy_shutdown") {
            nlohmann::json updates;
            updates["webhooks"]["state"] = "shutdown";
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
        }
        // Handle Klippy disconnect - update status and trigger reconnection
        else if (method == "notify_klippy_disconnected") {
            klipper_is_away(false);
            updated     = true;
            is_critical = true; // Klippy events are critical
            // Set flag to trigger reconnection after dispatching the status update
            ws_reconnect_requested.store(true);
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Klippy disconnected, triggering reconnection";
        }
    }

    // Runs before the dispatch, so a changed job's old thumbnail and estimate leave the report with it.
    follow_job_thumbnail(connection.base_url, connection.api_key);

    // Check for print state changes (critical - always dispatch immediately)
    if (updated && !is_critical) {
        std::string current_state;
        {
            std::lock_guard<std::recursive_mutex> lock(payload_mutex);
            current_state = print_stats_text("state");
        }

        if (!current_state.empty() && current_state != last_print_state) {
            is_critical      = true;
            last_print_state = current_state;
        }
    }

    if (updated) {
        const auto now_ms           = steady_now_ms();
        const auto last_dispatch_ms = ws_last_dispatch_ms.load();

        // Dispatch if: critical change OR throttle interval elapsed
        const bool should_dispatch = is_critical || last_dispatch_ms == 0 || now_ms - last_dispatch_ms >= STATUS_UPDATE_INTERVAL_MS;

        if (should_dispatch) {
            ws_last_dispatch_ms.store(now_ms);
            dispatch_status(dev_id);
        }
        // else: skip dispatch, cache is updated for next dispatch cycle
    }
}

void MoonrakerPrinterAgent::klipper_is_away(bool stays_away)
{
    using MoonrakerOpcp::Klippy;
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    // Ready is also what a printer counts as that has told nothing yet
    const bool known = m_printer.klippy == Klippy::ready ? m_printer.objects.contains("print_stats") :
                                                           m_printer.klippy != Klippy::disconnected;
    nlohmann::json updates;
    updates["webhooks"]["state"] = known && !stays_away ? "startup" : "disconnected";
    update_status_cache(updates);
}

void MoonrakerPrinterAgent::retry_subscription() { m_subscribe_in = 1 << std::min(m_subscribe_retries++, MAX_DELAY_DOUBLINGS); }

void MoonrakerPrinterAgent::send_heartbeat_if_due(const std::string& dev_id, std::chrono::milliseconds interval)
{
    const auto now_ms  = steady_now_ms();
    const auto last_ms = ws_last_emit_ms.load();
    // Re-sends only a status the printer has reported at least once
    if (last_ms == 0 || now_ms - last_ms < static_cast<uint64_t>(interval.count())) {
        return;
    }
    dispatch_status(dev_id);
}

void MoonrakerPrinterAgent::dispatch_status(const std::string& dev_id, uint64_t generation)
{
    {
        std::lock_guard<std::mutex> lock(m_report_gate->mutex);
        if (!m_report_gate->lets_in(generation)) {
            return;
        }
        // Before the report, which may be delivered right here and then connect to another printer
        ws_last_emit_ms.store(steady_now_ms());
    }
    queue_messages(make_message_router(dev_id), m_report_gate, generation, &MoonrakerPrinterAgent::build_report);
}

void MoonrakerPrinterAgent::queue_messages(MessageRouter router, std::shared_ptr<ReportGate> gate, uint64_t generation,
                                           BuildMessagesFn build)
{
    const QueueOnMainFn queue_fn = std::exchange(router.queue_fn, nullptr);
    // A manifest counts as sent once it is built, so none is built for nobody
    if (!router.local_fn && !router.cloud_fn) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: queue_messages - no message callback registered!";
        return;
    }

    auto send = [router = std::move(router), gate = std::move(gate), generation, build = std::move(build)]() {
        std::vector<std::string> messages;
        {
            std::lock_guard<std::mutex> lock(gate->mutex);
            if (!gate->lets_in(generation)) {
                return;
            }
            messages = build(*gate->agent);
        }
        for (std::string& message : messages) {
            router.deliver(std::move(message));
        }
    };
    if (queue_fn) {
        queue_fn(std::move(send));
    } else {
        send();
    }
}

bool MoonrakerPrinterAgent::refresh_storage(const ConnectionSettings& connection)
{
    // Printers that upload without answering the files API would log a 404 on every check
    if (!queries_free_space())
        return false;

    bool        has_free = false;
    std::string error;
    // Storage that could not be checked counts as unavailable
    if (!fetch_has_free_storage(connection, has_free, error, [this] { return ws_stop.load(); })) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: storage query failed: " << error;
    }
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    return std::exchange(m_printer.has_storage, has_free) != has_free;
}

void MoonrakerPrinterAgent::update_status_cache(const nlohmann::json& updates)
{
    if (!updates.is_object()) {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    m_printer_there = true;

    // Klipper's state first, because it decides which of the readings beside it count
    if (const auto webhooks = updates.find("webhooks"); webhooks != updates.end() && webhooks->is_object()) {
        const std::optional<MoonrakerOpcp::Klippy> klippy = klippy_from_text(safe_json_string(*webhooks, "state"));
        if (klippy && *klippy != m_printer.klippy) {
            m_printer.klippy = *klippy;
            m_printer.klippy_message.clear(); // It explained the state before
        }
        if (webhooks->contains("state_message")) {
            m_printer.klippy_message = safe_json_string(*webhooks, "state_message");
        }
    }
    const bool starting = m_printer.klippy == MoonrakerOpcp::Klippy::startup;

    for (const auto& item : updates.items()) {
        nlohmann::json& target = m_printer.objects[item.key()];
        if (item.value().is_object()) {
            if (!target.is_object()) {
                target = nlohmann::json::object();
            }
            for (const auto& field : item.value().items()) {
                // Klipper reports every temperature as 0 while it starts, so the last reading stays
                if (starting && field.key() == "temperature" && field.value() == 0 && target.contains("temperature") &&
                    target["temperature"].is_number()) {
                    continue;
                }
                target[field.key()] = field.value();
            }
        } else {
            target = item.value();
        }
    }

    // A dismissal is for one error, and the same one can come back later
    if (MoonrakerOpcp::fault(m_printer) != m_printer.dismissed) {
        m_printer.dismissed = {};
    }

    // The chamber light's reported state: an output pin's value or any lit LED channel
    if (const std::string light = chamber_light(); !light.empty() && m_printer.objects.contains(light)) {
        const auto& object = m_printer.objects[light];
        bool        lit    = object.contains("value") && object["value"].is_number() && object["value"].get<double>() > 0.0;
        if (object.contains("color_data") && object["color_data"].is_array()) {
            for (const auto& element : object["color_data"]) {
                for (const auto& channel : element.is_array() ? element : nlohmann::json::array()) {
                    lit = lit || (channel.is_number() && channel.get<double>() > 0.0);
                }
            }
        }
        m_printer.light_on = lit;
    }

    // The legacy status report reads the same fields from a flat cache
    status_cache = m_printer.objects;
}

std::string MoonrakerPrinterAgent::print_stats_text(const char* key) const
{
    const auto stats = m_printer.objects.find("print_stats");
    return stats != m_printer.objects.end() && stats->is_object() ? safe_json_string(*stats, key) : std::string();
}

nlohmann::json MoonrakerPrinterAgent::build_print_payload_locked() const
{
    nlohmann::json payload = build_print_payload(status_cache, m_printer.available, m_printer.has_storage || !queries_free_space(),
                                                 chamber_light(),
                                                 find_chamber_sensor(m_printer.available, chamber_sensor()), &tool_select_tracker,
                                                 job_estimated_time);
    payload["print"]["thumbnail_url"] = job_thumbnail_url;
    if (auto boxes = filament_box_report(m_printer.objects, m_printer.available, filament_box_heaters()); !boxes.empty()) {
        payload["print"]["filament_box_heaters"] = std::move(boxes);
    }
    payload["print"].update(chamber_heater_report(m_printer.objects, m_printer.available, connected_chamber_heater()));
    // Every push also sets the filament level display from home_flag bit 7, so it has to stay on here.
    if (reports_filament_level.load()) {
        payload["print"]["home_flag"] = payload["print"]["home_flag"].get<int>() | (1 << 7);
    }
    return payload;
}

// A temperature field of a cached Klipper heater in whole degrees, or empty while the printer does not have or report it
static std::optional<int> heater_degrees(const nlohmann::json&        status,
                                         const std::set<std::string>& objects,
                                         const std::string&           object,
                                         const char*                  field)
{
    if (!objects.empty() && objects.count(object) == 0) {
        return std::nullopt;
    }
    if (!status.contains(object) || !status[object].contains(field) || !status[object][field].is_number()) {
        return std::nullopt;
    }
    return static_cast<int>(std::lround(status[object][field].get<double>()));
}

nlohmann::json MoonrakerPrinterAgent::filament_box_report(const nlohmann::json&            status,
                                                          const std::set<std::string>&     objects,
                                                          const std::vector<DeviceHeater>& heaters)
{
    nlohmann::json report = nlohmann::json::array();
    for (size_t id = 0; id < heaters.size(); ++id) {
        const std::optional<int> temp   = heater_degrees(status, objects, heaters[id].object, "temperature");
        const std::optional<int> target = heater_degrees(status, objects, heaters[id].object, "target");
        if (temp && target) {
            report.push_back({{"id", id}, {"temp", *temp}, {"target", *target}, {"max", heaters[id].max_temp}});
        }
    }
    return report;
}

nlohmann::json MoonrakerPrinterAgent::chamber_heater_report(const nlohmann::json& status, const std::set<std::string>& objects, const DeviceHeater& heater)
{
    if (heater.object.empty()) {
        return nlohmann::json::object();
    }
    const std::optional<int> target = heater_degrees(status, objects, heater.object, "target");
    if (!target) {
        // Said, not left out: the Device tab keeps the last value of a capability that is not reported
        return {{"support_chamber_temp_edit", false}};
    }
    return {{"ctt", *target},
            {"support_chamber_temp_edit", true},
            {"support_chamber_temp_edit_range", nlohmann::json::array({heater.min_temp, heater.max_temp})}};
}

std::string MoonrakerPrinterAgent::thumbnail_url(const nlohmann::json& metadata, const std::string& base_url, const std::string& filename)
{
    const nlohmann::json& result = metadata.contains("result") ? metadata["result"] : metadata;
    if (!result.is_object() || !result.contains("thumbnails") || !result["thumbnails"].is_array()) {
        return {};
    }
    std::string best;
    long long   best_area = -1;
    for (const auto& thumb : result["thumbnails"]) {
        if (!thumb.is_object() || !thumb.contains("relative_path") || !thumb["relative_path"].is_string()) {
            continue;
        }
        const auto      size = [&](const char* key) { return thumb.contains(key) && thumb[key].is_number_integer() ? thumb[key].get<long long>() : 0LL; };
        const long long area = size("width") * size("height");
        if (area > best_area) {
            best_area = area;
            best      = thumb["relative_path"].get<std::string>();
        }
    }
    if (best.empty()) {
        return {};
    }
    // relative_path is relative to the folder of the file, inside the gcodes root
    const auto        slash  = filename.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string() : filename.substr(0, slash + 1);
    std::string       path   = "/server/files/gcodes/" + folder + best;
    std::string       encoded;
    for (const unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded += static_cast<char>(c);
        } else {
            encoded += (boost::format("%%%02X") % static_cast<int>(c)).str();
        }
    }
    const std::string base = !base_url.empty() && base_url.back() == '/' ? base_url.substr(0, base_url.size() - 1) : base_url;
    // The file's modification time, so a reprinted file of the same name does not show the cached thumbnail of the one before.
    // dump() writes the number in the C locale without losing precision.
    if (result.contains("modified") && result["modified"].is_number() && std::isfinite(result["modified"].get<double>())) {
        encoded += "?t=" + result["modified"].dump();
    }
    return base + encoded;
}

void MoonrakerPrinterAgent::follow_job_thumbnail(const std::string& base_url, const std::string& api_key)
{
    const auto  now = std::chrono::steady_clock::now();
    std::string filename;
    std::string state;
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        if (status_cache.contains("print_stats") && status_cache["print_stats"].is_object()) {
            const auto& stats = status_cache["print_stats"];
            if (stats.contains("filename") && stats["filename"].is_string()) {
                filename = stats["filename"].get<std::string>();
            }
            if (stats.contains("state") && stats["state"].is_string()) {
                state = stats["state"].get<std::string>();
            }
        }
    }
    // A new job can print a file sliced again under the same name, so its thumbnail is read again.
    const bool new_job = state == "printing" && job_thumbnail_state != "printing" && job_thumbnail_state != "paused";
    const bool file_changed = filename != job_thumbnail_seen_file;
    job_thumbnail_state = state;
    job_thumbnail_seen_file = filename;
    if (new_job || file_changed) {
        ++job_thumbnail_generation;
        job_thumbnail_file.clear();
        job_thumbnail_failed.clear();
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        job_thumbnail_url.clear();
        job_estimated_time.reset();
        m_printer.thumbnail_url.clear();
        m_printer.estimated_time.reset();
    }
    if (job_thumbnail_task.valid()) {
        if (job_thumbnail_task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        const uint64_t    pending_generation = job_thumbnail_pending_generation;
        std::future<bool> task               = std::move(job_thumbnail_task);
        bool              fetched            = false;
        try {
            fetched = task.get();
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: thumbnail read failed: " << e.what();
        }
        if (pending_generation == job_thumbnail_generation.load()) {
            if (fetched) {
                job_thumbnail_file = job_thumbnail_pending;
            } else {
                // Tried again a little later, not on every message the stream reads
                job_thumbnail_failed = job_thumbnail_pending;
                job_thumbnail_retry  = now + std::chrono::seconds(30);
            }
        }
    }
    if (filename == job_thumbnail_file || (filename == job_thumbnail_failed && now < job_thumbnail_retry)) {
        return;
    }
    if (filename.empty()) {
        job_thumbnail_file = filename;
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        job_thumbnail_url.clear();
        job_estimated_time.reset();
        m_printer.thumbnail_url.clear();
        m_printer.estimated_time.reset();
        return;
    }
    const uint64_t generation = job_thumbnail_generation.load();
    job_thumbnail_pending = filename;
    job_thumbnail_pending_generation = generation;
    job_thumbnail_task    = std::async(std::launch::async,
                                       [this, base_url, filename, api_key, generation] {
                                           return fetch_job_thumbnail(base_url, filename, api_key, generation);
                                       });
}

void MoonrakerPrinterAgent::clear_job_thumbnail()
{
    job_thumbnail_task = {}; // the stream waited for it as it stopped
    job_thumbnail_pending.clear();
    job_thumbnail_pending_generation = 0;
    job_thumbnail_state.clear();
    job_thumbnail_seen_file.clear();
    job_thumbnail_file.clear();
    job_thumbnail_failed.clear();
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    job_thumbnail_url.clear();
    job_estimated_time.reset();
    m_printer.thumbnail_url.clear();
    m_printer.estimated_time.reset();
}

bool MoonrakerPrinterAgent::fetch_job_thumbnail(const std::string& base_url, const std::string& filename, const std::string& api_key,
                                                uint64_t generation)
{
    // print_stats.filename is relative to the gcodes root, where the metadata and thumbnails are looked up
    std::string query;
    for (const unsigned char c : filename) {
        query += std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/' ? std::string(1, static_cast<char>(c)) :
                                                                                          (boost::format("%%%02X") % static_cast<int>(c)).str();
    }
    const std::string url  = join_url(base_url, "/server/files/metadata?filename=" + query);
    const auto        stop = [this] { return ws_stop.load(); };
    nlohmann::json    metadata;
    std::string       error;
    // Asked first without the API key: a printer that does not require one ignores whatever key is set, even a placeholder.
    // The Device tab loads the thumbnail without the key, so a printer that requires it shows none, but still has the estimate.
    ConnectionSettings connection;
    connection.base_url = base_url;
    const auto fetch = [&](const std::string& key) {
        connection.api_key = key;
        return get_json(connection, url, stop, metadata, error);
    };
    const bool open = fetch({});
    const bool read = open || (!api_key.empty() && fetch(api_key));
    if (!read) {
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: no metadata for the printed file: " << error;
    }
    std::optional<double> estimated_time;
    if (read) {
        const nlohmann::json& result = metadata.contains("result") ? metadata["result"] : metadata;
        if (result.is_object() && result.contains("estimated_time") && result["estimated_time"].is_number()) {
            const double seconds = result["estimated_time"].get<double>();
            if (std::isfinite(seconds) && seconds > 0.0) {
                estimated_time = seconds;
            }
        }
    }
    const std::string thumbnail = open ? thumbnail_url(metadata, base_url, filename) : std::string();
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    if (job_thumbnail_generation.load() != generation) {
        return true; // The job changed while the metadata was read; its result is dropped.
    }
    job_thumbnail_url       = thumbnail;
    job_estimated_time      = estimated_time;
    m_printer.thumbnail_url = thumbnail;
    m_printer.estimated_time = estimated_time;
    return read;
}

nlohmann::json MoonrakerPrinterAgent::pick_objects(const nlohmann::json&        status,
                                                   const std::set<std::string>& available,
                                                   const std::set<std::string>& names)
{
    nlohmann::json objects = nlohmann::json::object();
    for (const std::string& name : names) {
        if (status.is_object() && status.contains(name)) {
            objects[name] = status[name];
        } else if (available.count(name) != 0) {
            return nullptr;
        }
    }
    return objects.empty() ? nlohmann::json() : objects;
}

nlohmann::json MoonrakerPrinterAgent::cached_objects(const std::set<std::string>& names) const
{
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    return pick_objects(m_printer.objects, m_printer.available, names);
}

int MoonrakerPrinterAgent::speed_percent_for_level(int level)
{
    // As Bambu printers: silent, standard, sport, ludicrous
    switch (level) {
    case 1: return 50;
    case 2: return 100;
    case 3: return 124;
    case 4: return 166;
    default: return 0;
    }
}

int MoonrakerPrinterAgent::speed_level_for_factor(double speed_factor)
{
    // The level whose percent is nearest the printer's factor; a tie goes to the level nearer standard
    const long percent = std::lround(speed_factor * 100.0);
    int        best    = 2;
    for (int level = 1; level <= 4; ++level) {
        if (std::labs(percent - speed_percent_for_level(level)) < std::labs(percent - speed_percent_for_level(best))) {
            best = level;
        }
    }
    return best;
}

uint64_t MoonrakerToolSelectTracker::start()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = true;
    m_failed  = false;
    return ++m_latest;
}

void MoonrakerToolSelectTracker::finish(uint64_t request, bool success)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (request != m_latest) {
        return;
    }
    m_running = false;
    m_failed  = !success;
}

DevExtderSwitchState MoonrakerToolSelectTracker::next_state()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running) {
        return ES_SWITCHING;
    }
    if (m_failed) {
        m_failed = false;
        return ES_SWITCHING_FAILED;
    }
    return ES_IDLE;
}

void MoonrakerToolSelectTracker::reset()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = false;
    m_failed  = false;
    ++m_latest;
}

std::vector<std::pair<int, const nlohmann::json*>> MoonrakerPrinterAgent::collect_extruder_status(const nlohmann::json& status)
{
    std::vector<std::pair<int, const nlohmann::json*>> found;
    if (!status.is_object()) {
        return found;
    }
    for (const auto& item : status.items()) {
        const std::string& name = item.key();
        if (!item.value().is_object() || name.rfind("extruder", 0) != 0) {
            continue;
        }
        const std::string digits = name.substr(8);
        // "extruder" is the first; "extruder_stepper ..." and the like are no toolheads
        if (!digits.empty() && (digits.size() > 2 || digits.front() == '0' ||
                                !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))) {
            continue;
        }
        const int index = digits.empty() ? 0 : std::stoi(digits);
        if (index < MAX_TOOLHEADS) {
            found.emplace_back(index, &item.value());
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return found;
}

nlohmann::json MoonrakerPrinterAgent::build_print_payload(const nlohmann::json&        status_cache,
                                                         const std::set<std::string>& available_objects,
                                                         bool                         storage,
                                                         const std::string&           chamber_light,
                                                         const std::string&           chamber_sensor,
                                                         MoonrakerToolSelectTracker*  tool_select,
                                                         std::optional<double>        estimated_time)
{
    nlohmann::json payload;
    payload["print"]["command"]            = "push_status";
    payload["print"]["msg"]                = 0;
    payload["print"]["support_mqtt_alive"] = true;

    std::string state = "IDLE";
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("state") &&
        status_cache["print_stats"]["state"].is_string()) {
        state = map_moonraker_state(status_cache["print_stats"]["state"].get<std::string>());
    }
    payload["print"]["gcode_state"] = state;

    // Map Moonraker state to Bambu stage numbers
    int mc_print_stage = 0;
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("state")) {
        std::string mr_state = status_cache["print_stats"]["state"].get<std::string>();
        if (mr_state == "printing")
            mc_print_stage = 1;
        else if (mr_state == "paused")
            mc_print_stage = 2;
        else if (mr_state == "complete")
            mc_print_stage = 3;
        else if (mr_state == "error")
            mc_print_stage = 4;
    }
    payload["print"]["mc_print_stage"] = mc_print_stage;

    // Leave mc_print_error_code and print_error at 0
    // UI expects numeric HMS codes - setting to 1 shows generic error dialog
    // Only set if real mapping from Moonraker error strings to HMS codes is defined
    payload["print"]["mc_print_error_code"] = 0;
    payload["print"]["print_error"]         = 0;

    // Map homed axes to bit field: X=bit0, Y=bit1, Z=bit2
    // WARNING: Apart from the storage state (and the filament level, set by build_print_payload_locked), this clears the support flags (bit 3+)
    // Bit 3 = 220V voltage, bit 4 = auto recovery, etc.
    // This is acceptable for Moonraker (no AMS, different feature set)
    // Every push sets the storage state twice, from "sdcard" and then from home_flag bits 8-9,
    // so both must report it or the send dialog blocks.
    payload["print"]["sdcard"] = storage;
    int home_flag = (storage ? DevStorage::HAS_SDCARD_NORMAL : DevStorage::NO_SDCARD) << 8;
    if (status_cache.contains("toolhead") && status_cache["toolhead"].contains("homed_axes")) {
        std::string homed = status_cache["toolhead"]["homed_axes"].get<std::string>();
        if (homed.find('X') != std::string::npos)
            home_flag |= 1; // bit 0
        if (homed.find('Y') != std::string::npos)
            home_flag |= 2; // bit 1
        if (homed.find('Z') != std::string::npos)
            home_flag |= 4; // bit 2
    }
    payload["print"]["home_flag"] = home_flag;

    // Moonraker doesn't provide temperature ranges via API - use hardcoded defaults
    payload["print"]["nozzle_temp_range"] = {100, 370}; // Typical Klipper range
    payload["print"]["bed_temp_range"]    = {0, 120};   // Typical bed range

    payload["print"]["support_send_to_sd"] = true;
    // Detect bed_leveling support from available objects (bed_mesh or probe)
    // Default to 0 (not supported) if neither object exists
    bool has_bed_leveling                    = (available_objects.count("bed_mesh") != 0 || available_objects.count("probe") != 0);
    payload["print"]["support_bed_leveling"] = has_bed_leveling ? 1 : 0;

    const nlohmann::json* extruder = nullptr;
    // The active extruder of a printer with several, else the first one
    std::string active_extruder = "extruder";
    if (status_cache.contains("toolhead") && status_cache["toolhead"].is_object() && status_cache["toolhead"].contains("extruder") &&
        status_cache["toolhead"]["extruder"].is_string() && !status_cache["toolhead"]["extruder"].get<std::string>().empty()) {
        active_extruder = status_cache["toolhead"]["extruder"].get<std::string>();
    }
    if (status_cache.contains(active_extruder) && status_cache[active_extruder].is_object()) {
        extruder = &status_cache[active_extruder];
    } else if (status_cache.contains("extruder") && status_cache["extruder"].is_object()) {
        extruder = &status_cache["extruder"];
    } else {
        for (const auto& item : status_cache.items()) {
            if (item.value().is_object() && item.key().rfind("extruder", 0) == 0) {
                extruder = &item.value();
                break;
            }
        }
    }

    if (extruder) {
        if (extruder->contains("temperature") && (*extruder)["temperature"].is_number()) {
            payload["print"]["nozzle_temper"] = (*extruder)["temperature"].get<float>();
        }
        if (extruder->contains("target") && (*extruder)["target"].is_number()) {
            payload["print"]["nozzle_target_temper"] = (*extruder)["target"].get<float>();
        }
    }

    // Every toolhead of a printer with several, for the Device tab's toolhead list and selector. The extruder system
    // keeps one extruder for these printers, so the send dialog maps filaments to a single pool as before.
    if (const auto toolheads = collect_extruder_status(status_cache); toolheads.size() >= 2) {
        const auto degrees = [](const nlohmann::json& object, const char* key) {
            return object.contains(key) && object[key].is_number() ? std::max(0L, std::lround(object[key].get<double>())) : 0L;
        };
        int            active = toolheads.front().first;
        nlohmann::json list   = nlohmann::json::array();
        for (const auto& [index, object] : toolheads) {
            if ((index == 0 ? std::string("extruder") : "extruder" + std::to_string(index)) == active_extruder) {
                active = index;
            }
            list.push_back({{"id", index}, {"temp", degrees(*object, "temperature")}, {"target", degrees(*object, "target")}});
        }
        auto& report = payload["print"]["toolheads"];
        report["list"]   = std::move(list);
        report["active"] = active;
        report["switch_state"] = tool_select ? static_cast<int>(tool_select->next_state()) : static_cast<int>(ES_IDLE);
    }

    if (status_cache.contains("heater_bed") && status_cache["heater_bed"].is_object()) {
        const auto& bed = status_cache["heater_bed"];
        if (bed.contains("temperature") && bed["temperature"].is_number()) {
            payload["print"]["bed_temper"] = bed["temperature"].get<float>();
        }
        if (bed.contains("target") && bed["target"].is_number()) {
            payload["print"]["bed_target_temper"] = bed["target"].get<float>();
        }
    }

    // Handle fan speed - only if Moonraker provides "fan" object (standard API)
    if (status_cache.contains("fan") && status_cache["fan"].is_object() && !status_cache["fan"].empty()) {
        const auto& fan = status_cache["fan"];
        if (fan.contains("speed") && fan["speed"].is_number()) {
            double speed = fan["speed"].get<double>();
            int    pwm   = 0;
            if (speed <= 1.0) {
                pwm = static_cast<int>(speed * 255.0 + 0.5);
            } else {
                pwm = static_cast<int>(speed + 0.5);
            }
            pwm                          = std::clamp(pwm, 0, 255);
            payload["print"]["fan_gear"] = pwm;
        } else if (fan.contains("power") && fan["power"].is_number()) {
            double power                 = fan["power"].get<double>();
            int    pwm                   = static_cast<int>(power * 255.0 + 0.5);
            pwm                          = std::clamp(pwm, 0, 255);
            payload["print"]["fan_gear"] = pwm;
        }
    }
    // If "fan" object doesn't exist, don't include fan_gear in payload

    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("filename") &&
        status_cache["print_stats"]["filename"].is_string()) {
        payload["print"]["subtask_name"] = status_cache["print_stats"]["filename"].get<std::string>();
    }

    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("filename")) {
        payload["print"]["gcode_file"] = status_cache["print_stats"]["filename"];
    }

    int mc_percent = -1;
    if (status_cache.contains("virtual_sdcard") && status_cache["virtual_sdcard"].contains("progress") &&
        status_cache["virtual_sdcard"]["progress"].is_number()) {
        const double progress = status_cache["virtual_sdcard"]["progress"].get<double>();
        if (progress >= 0.0) {
            mc_percent = std::clamp(static_cast<int>(progress * 100.0 + 0.5), 0, 100);
        }
    }
    if (mc_percent >= 0) {
        payload["print"]["mc_percent"] = mc_percent;
    }

    // Estimated from the slicer's estimate and display_status.progress, which M73 sets, when both are known; else from
    // the time spent printing and the file progress, as the web frontends do. total_duration less print_duration is
    // the time spent paused or preparing, not the time left. A purge counts as time spent printing while the file
    // progress stands still, which would make the time left climb, so the estimate is preferred.
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("print_duration") &&
        status_cache["print_stats"]["print_duration"].is_number() && status_cache.contains("virtual_sdcard") &&
        status_cache["virtual_sdcard"].contains("progress") && status_cache["virtual_sdcard"]["progress"].is_number()) {
        const double elapsed  = status_cache["print_stats"]["print_duration"].get<double>();
        const double progress = status_cache["virtual_sdcard"]["progress"].get<double>();
        // Not yet known, as while a new job heats up, is sent as -1: the Device tab shows N/A rather than the time
        // left of the job before, or "Almost complete"
        int remaining = -1;
        if (progress >= 1.0) {
            remaining = 0;
        } else if (elapsed > 0.0) {
            const nlohmann::json* display = status_cache.contains("display_status") && status_cache["display_status"].is_object() &&
                                                    status_cache["display_status"].contains("progress") &&
                                                    status_cache["display_status"]["progress"].is_number() ?
                                                &status_cache["display_status"]["progress"] :
                                                nullptr;
            const double disp_progress = display != nullptr ? display->get<double>() : -1.0;
            if (estimated_time && std::isfinite(*estimated_time) && *estimated_time > 0.0 && std::isfinite(disp_progress) &&
                disp_progress >= 0.0) {
                remaining = std::max(0, static_cast<int>(*estimated_time * (1.0 - std::clamp(disp_progress, 0.0, 1.0)) / 60.0));
            } else if (progress > 0.0) {
                remaining = std::max(0, static_cast<int>(elapsed * (1.0 - progress) / progress / 60.0));
            }
        }
        payload["print"]["mc_remaining_time"] = remaining;
    }

    // Layers as the slicer's SET_PRINT_STATS_INFO reports them; without a total the Device tab hides the layer count
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("info") && status_cache["print_stats"]["info"].is_object()) {
        const auto& info = status_cache["print_stats"]["info"];
        if (info.contains("total_layer") && info["total_layer"].is_number_integer()) {
            payload["print"]["total_layer_num"] = info["total_layer"].get<int>();
            payload["print"]["layer_num"] = info.contains("current_layer") && info["current_layer"].is_number_integer() ?
                                                info["current_layer"].get<int>() : 0;
        }
    }

    // Shown only for a printer that reports it
    if (!chamber_sensor.empty() && status_cache.contains(chamber_sensor) && status_cache[chamber_sensor].contains("temperature") &&
        status_cache[chamber_sensor]["temperature"].is_number()) {
        payload["print"]["chamber_temper"]               = status_cache[chamber_sensor]["temperature"].get<float>();
        payload["print"]["support_chamber_temp_display"] = true;
    }

    if (status_cache.contains("gcode_move") && status_cache["gcode_move"].contains("speed_factor") &&
        status_cache["gcode_move"]["speed_factor"].is_number()) {
        payload["print"]["spd_lvl"] = speed_level_for_factor(status_cache["gcode_move"]["speed_factor"].get<double>());
    }

    // Klipper reports an output pin's value, and an LED's colour per chain element as [r, g, b, w], each 0..1: on when any is lit
    if (!chamber_light.empty() && status_cache.contains(chamber_light)) {
        const auto& light = status_cache[chamber_light];
        bool        lit   = light.contains("value") && light["value"].is_number() && light["value"].get<double>() > 0.0;
        if (light.contains("color_data") && light["color_data"].is_array()) {
            for (const auto& element : light["color_data"]) {
                for (const auto& channel : element.is_array() ? element : nlohmann::json::array()) {
                    lit = lit || (channel.is_number() && channel.get<double>() > 0.0);
                }
            }
        }
        payload["print"]["lights_report"] = nlohmann::json::array({{{"node", "chamber_light"}, {"mode", lit ? "on" : "off"}}});
    }

    const auto now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    payload["t_utc"] = now_ms;

    return payload;
}


std::vector<std::string> MoonrakerPrinterAgent::build_report()
{
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    // A printer that cannot answer the free-space query is assumed to have usable storage.
    m_printer.has_storage = m_printer.has_storage || !queries_free_space();

    std::vector<std::string> messages;
    nlohmann::json           capabilities = build_capabilities_locked();
    if (capabilities != m_sent_capabilities) {
        messages.push_back(MoonrakerOpcp::manifest(capabilities).dump());
        m_sent_capabilities = std::move(capabilities);
    }
    nlohmann::json status = MoonrakerOpcp::status(m_printer);
    if (auto boxes = filament_box_report(m_printer.objects, m_printer.available, filament_box_heaters()); !boxes.empty())
        status["print"]["filament_box_heaters"] = std::move(boxes);
    status["print"].update(chamber_heater_report(m_printer.objects, m_printer.available, connected_chamber_heater()));
    // MachineObject reads storage and the filament level display from home_flag bits
    int home_flag = (m_printer.has_storage ? DevStorage::HAS_SDCARD_NORMAL : DevStorage::NO_SDCARD) << 8;
    if (reports_filament_level.load())
        home_flag |= 1 << 7;
    status["print"]["home_flag"] = home_flag;
    messages.push_back(status.dump());
    return messages;
}

void MoonrakerPrinterAgent::MessageRouter::deliver(std::string payload) const
{
    auto dispatch = [local = local_fn, cloud = cloud_fn, dev = dev_id, payload = std::move(payload)]() {
        if (local) {
            local(dev, payload);
            return;
        }
        if (cloud) {
            cloud(dev, payload);
        }
    };

    if (queue_fn) {
        queue_fn(dispatch);
    } else {
        dispatch();
    }
}

MoonrakerPrinterAgent::MessageRouter MoonrakerPrinterAgent::make_message_router(const std::string& dev_id) const
{
    MessageRouter router;
    router.dev_id = dev_id;
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    router.local_fn = on_local_message_fn;
    router.cloud_fn = on_message_fn;
    router.queue_fn = queue_on_main_fn;
    return router;
}

bool MoonrakerPrinterAgent::upload_gcode(const std::string& local_path,
                                         const std::string& filename,
                                         const std::string& directory,
                                         const std::string& base_url,
                                         const std::string& api_key,
                                         OnUpdateStatusFn   update_fn,
                                         WasCancelledFn     cancel_fn)
{
    namespace fs = boost::filesystem;
    ConnectionSettings connection = get_connection_settings();
    connection.base_url = base_url;
    connection.api_key  = api_key;

    // Validate file exists
    fs::path source_path(local_path);
    if (!fs::exists(source_path)) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: File does not exist: " << local_path;
        return false;
    }

    // Check file size
    std::uintmax_t file_size = fs::file_size(source_path);
    if (file_size > 1024 * 1024 * 1024) { // 1GB limit
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: File too large: " << file_size << " bytes";
        return false;
    }

    if (!valid_upload_directory(directory)) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Invalid upload directory";
        return false;
    }

    // Sanitize filename to prevent path traversal attacks
    std::string safe_filename = sanitize_filename(filename);

    bool        result = true;
    std::string http_error;

    // Use Http::form_add and Http::form_add_file
    auto http = Http::post(join_url(connection.base_url, "/server/files/upload"));
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    if (!directory.empty())
        http.form_add("path", directory);
    http.form_add("root", "gcodes") // Upload to gcodes directory
        .form_add("print", "false") // Don't auto-start print
        .form_add_file("file", source_path.string(), safe_filename)
        .timeout_connect(5)
        .timeout_max(300) // 5 minutes for large files
        .on_complete([&](std::string body, unsigned status) {
            (void) status;
            // Do not start a possibly older file in the requested directory if the server ignored it.
            if (!directory.empty()) {
                const auto response = nlohmann::json::parse(body, nullptr, false);
                if (!response.contains("item") || !response["item"].contains("path") ||
                    response["item"]["path"] != directory + '/' + safe_filename) {
                    http_error = "Server did not confirm the requested upload path";
                    result = false;
                }
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Upload error: " << err << " HTTP " << status;
            http_error = err;
            result     = false;
        })
        .on_progress([&](Http::Progress progress, bool& cancel) {
            // Check for cancellation via WasCancelledFn
            if (cancel_fn && cancel_fn()) {
                cancel = true;
                result = false;
                return;
            }
            // Report progress via OnUpdateStatusFn
            if (update_fn && progress.ultotal > 0) {
                int percent = static_cast<int>((progress.ulnow * 100) / progress.ultotal);
                update_fn(PrintingStageUpload, percent, _u8L("Uploading..."));
            }
        })
        .perform_sync();

    if (!result) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Upload failed: " << http_error;
        return false;
    }

    return true;
}

bool MoonrakerPrinterAgent::send_jsonrpc_command(const ConnectionSettings& connection,
                                                 const nlohmann::json&     request,
                                                 std::string&              response) const
{
    std::string request_str = request.dump();
    std::string url         = join_url(connection.base_url, "/printer/print/start");

    bool        success = false;
    std::string http_error;

    auto http = Http::post(url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(request_str)
        .timeout_connect(5)
        // Some firmware, like Qidi's, copies the file before starting the print and only answers afterwards
        .timeout_max(60)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response = body;
                success  = true;
            } else {
                http_error = "HTTP " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) { http_error = err; })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: JSON-RPC command failed: " << http_error;
    }

    return success;
}

void MoonrakerPrinterAgent::perform_connection_async(const std::string& dev_id,
                                                     ConnectionSettings connection,
                                                     uint64_t generation)
{
    auto is_stale = [&]() { return generation != connect_generation.load(); };

    int         result                 = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
    std::string error_msg;
    bool        initial_status_queried = false;

    // Early exit if a newer connection was started before we begin
    if (is_stale()) {
        return;
    }

    // A custom CA only takes effect where the curl backend can load one; on Schannel
    // (Windows) and DarwinSSL (macOS) it is ignored, so a private-CA printer fails
    // certificate verification with no hint as to why. Warn once per connection attempt.
    if (connection.use_ssl && !connection.ca_file.empty() && !Http::ca_file_supported()) {
        BOOST_LOG_TRIVIAL(warning)
            << "MoonrakerPrinterAgent: a custom CA file is configured but this platform cannot load CA files "
               "for HTTP requests (Schannel/DarwinSSL); HTTPS verification may fail. WebSocket (wss://) "
               "connections still use the CA via OpenSSL.";
    }

    try {
        // Nothing else retries the connection, so retry with the status stream's backoff until superseded: the printer
        // may still be starting, and on macOS the first attempt has been seen refused while the app's Local Network
        // access is checked
        MoonrakerDeviceInfo fetched_info;
        for (int attempt = 0; !fetch_device_info(connection, fetched_info, error_msg, is_stale); ++attempt) {
            if (is_stale()) {
                return;
            }
            const auto delay = ws_timings.reconnect_delay * (1 << std::min(attempt, 5));
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Failed to fetch server info: " << error_msg << ", retrying in "
                                       << delay.count() << "ms";
            // Short steps, so a disconnect or the destructor does not wait out the delay
            const auto step = std::chrono::milliseconds(50);
            for (auto waited = std::chrono::milliseconds(0); waited < delay && !is_stale(); waited += step) {
                std::this_thread::sleep_for(step);
            }
            if (is_stale()) {
                return;
            }
        }

        // Commit fetched info back to device_info under lock, only if still current
        {
            std::lock_guard<std::recursive_mutex> lock(connect_mutex);
            if (is_stale()) {
                return;
            }
            device_info.dev_name     = fetched_info.dev_name.empty() ? dev_id : fetched_info.dev_name;
            device_info.version      = fetched_info.version;
            device_info.klippy_state = fetched_info.klippy_state;
        }
        {
            // Under payload_mutex, the lock connect_printer replaces the state under, so a superseded connection never
            // writes into the next connection's. (Taking connect_mutex here would invert the lock order.)
            std::lock_guard<std::recursive_mutex> lock(payload_mutex);
            if (is_stale()) {
                return;
            }
            m_printer.model   = fetched_info.advertised_model;
            m_printer.version = fetched_info.version;
            if (fetched_info.identity_fetched) {
                m_identified_device = dev_id;
            }
            nlohmann::json server;
            server["webhooks"]["state"] = fetched_info.klippy_state;
            update_status_cache(server);
        }
        refresh_config(connection, is_stale);
        if (is_stale()) {
            return;
        }

// Orca todo: disable websocket for now, as we don't use MonitorPanel for Moonraker printers yet
#if 1
        // Query initial status
        nlohmann::json initial_status;
        if (query_printer_status(connection, initial_status, error_msg, is_stale)) {
            std::lock_guard<std::recursive_mutex> lock(payload_mutex); // As above
            if (is_stale()) {
                return;
            }
            update_status_cache(initial_status);
            initial_status_queried = true;
            BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: Initial status queried successfully";
        } else if (!is_stale()) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Initial status query failed: " << error_msg;
        }
        if (is_stale()) {
            return;
        }

        // Checks storage before the first report, so the Device tab does not show the storage as missing until the stream
        // checks it. ws_stop is still set here, so the query gives up on staleness instead.
        if (queries_free_space()) {
            bool        has_free = false;
            std::string storage_error;
            if (!fetch_has_free_storage(connection, has_free, storage_error, is_stale) && !is_stale()) {
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: storage query failed: " << storage_error;
            }
            if (is_stale()) {
                return;
            }
            std::lock_guard<std::recursive_mutex> lock(payload_mutex);
            if (is_stale()) {
                return;
            }
            m_printer.has_storage = has_free;
        }

        join_stopped_status_stream();
        // Holds connect_mutex across the staleness check and the start, so a disconnect during the queries above prevents the start
        {
            std::lock_guard<std::recursive_mutex> lock(connect_mutex);
            if (is_stale()) {
                return;
            }
            start_status_stream(dev_id, std::move(connection));
        }
#endif

        // Success!
        result = BAMBU_NETWORK_SUCCESS;

    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Connection exception: " << e.what();
        error_msg = std::string("exception: ") + e.what();
        result    = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
    }

    if (result == BAMBU_NETWORK_SUCCESS) {
        // Under connect_mutex, so a superseded connection never reports itself connected
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        if (!is_stale()) {
            // Hand over the printer's own model and tools on the GUI thread before any connected callback opens
            // a dialog that reads them. The gate makes a newer connection or a destroyed agent win.
            QueueOnMainFn queue_fn;
            {
                std::lock_guard<std::recursive_mutex> state_lock(state_mutex);
                queue_fn = queue_on_main_fn;
            }
            if (queue_fn) {
                queue_fn([dev_id, gate = m_report_gate, generation = m_report_gate->generation.load()]() {
                    MachineObject* device = nullptr;
                    std::string    manifest;
                    {
                        std::lock_guard<std::mutex> gate_lock(gate->mutex);
                        if (!gate->lets_in(generation))
                            return;
                        device = gate->agent->find_device(dev_id);
                        std::lock_guard<std::recursive_mutex> lock(gate->agent->payload_mutex);
                        manifest = MoonrakerOpcp::manifest(gate->agent->build_capabilities_locked()).dump();
                    }
                    if (device != nullptr)
                        hand_over(*device, {manifest});
                });
            }
            dispatch_local_connect(ConnectStatusOk, dev_id, "0");
            dispatch_printer_connected(dev_id);
            // The status queried above, so the Device tab leaves "Connecting" before the stream's first report
            if (initial_status_queried) {
                dispatch_status(dev_id, m_report_gate->generation.load());
            }
            BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: connect_printer completed - dev_id=" << dev_id;
        }
    } else if (result != BAMBU_NETWORK_ERR_CANCELED) {
        // Orca todo: revist here, for now don't send error, this is set current MachineObject to null
        // dispatch_local_connect(ConnectStatusFailed, dev_id, error_msg);
    }
}

bool MoonrakerPrinterAgent::is_numeric(const std::string& value)
{
    return !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string MoonrakerPrinterAgent::normalize_base_url(bool use_ssl, const std::string& host, const std::string& port)
{
    std::string value = use_ssl ? "https://" : "http://";
    value += host;
    value += ":" + (port.empty() ? (use_ssl ? MOONRAKER_DEFAULT_TLS_PORT : MOONRAKER_DEFAULT_PORT) : port);
    return value;
}

std::string MoonrakerPrinterAgent::join_url(const std::string& base_url, const std::string& path)
{
    if (base_url.empty()) {
        return "";
    }
    if (path.empty()) {
        return base_url;
    }
    if (base_url.back() == '/' && path.front() == '/') {
        return base_url.substr(0, base_url.size() - 1) + path;
    }
    if (base_url.back() != '/' && path.front() != '/') {
        return base_url + "/" + path;
    }
    return base_url + path;
}

// Sanitize filename to prevent path traversal attacks
// Extracts only the basename, removing any path components
std::string MoonrakerPrinterAgent::sanitize_filename(const std::string& filename)
{
    if (filename.empty()) {
        return "print.gcode";
    }
    // boost's Windows path parsing would also split at ':', which printer file names may contain
    const std::string basename = filename.substr(filename.find_last_of("/\\") + 1);
    if (basename.empty() || basename == "." || basename == "..") {
        return "print.gcode";
    }
    return basename;
}

} // namespace Slic3r
