#include "FlashforgeDeviceServer.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <functional>
#include <ios>
#include <istream>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <cmath>
#include <future>
#include <map>

#include <wx/app.h>
#include <wx/datetime.h>
#include <wx/dirdlg.h>
#include <wx/event.h>
#include <wx/filedlg.h>
#include <wx/string.h>
#include <wx/toplevel.h>
#include <wx/utils.h>

#include "Flashforge.hpp"
#include "FlashforgeMedia.hpp"
#include "PrintHost.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;
using json   = nlohmann::json;
using tcp    = boost::asio::ip::tcp;

namespace Slic3r {
namespace {

constexpr const char *kControlCmd  = "~M601 S1\r\n";
constexpr const char *kReleaseCmd  = "~M602\r\n";
constexpr const char *kInfoCmd     = "~M115\r\n";
constexpr const char *kStatusCmd   = "~M119\r\n";
constexpr const char *kTempCmd     = "~M105\r\n";
constexpr const char *kProgressCmd = "~M27\r\n";
constexpr const char *kFilesCmd    = "~M661\r\n";
constexpr const char *kPauseCmd    = "~M25\r\n";
constexpr const char *kResumeCmd   = "~M24\r\n";
constexpr const char *kStopCmd     = "~M26\r\n";
constexpr const char *kLedOnCmd    = "~M146 r255 g255 b255 F0\r\n";
constexpr const char *kLedOffCmd   = "~M146 r0 g0 b0 F0\r\n";

// Flashforge consoles accept one client at a time. Opening M601/cmd/M602 as three
// separate TCP sockets (and doing that four times per snapshot) overwhelms Adventurer
// firmware — especially right after pause — and shows up as connection refused (10061).
// Timed so short Device requests (thumbnails, polls, commands) queue for a moment
// instead of failing with "busy" whenever two of them overlap.
std::timed_mutex &printer_io_mutex()
{
    static std::timed_mutex mutex;
    return mutex;
}

constexpr int kConsoleWaitMs = 3000;

// Set while Flashforge::upload / start_print holds PrinterIoLock (or any exclusive holder).
// Device View reads this without blocking on the mutex so the WebView stays responsive.
std::atomic<bool> &printer_host_busy_flag()
{
    static std::atomic<bool> busy{false};
    return busy;
}

struct PrinterBusy : public std::runtime_error
{
    PrinterBusy()
        : std::runtime_error("printer console busy (upload or exclusive command in progress)")
    {}
};

json busy_json()
{
    return json{
        {"ok", false},
        {"busy", true},
        {"error", "Upload or exclusive host command in progress — console is locked"}
    };
}

class PrinterSession
{
public:
    // Keep retries low: while the printer is down, Device polling must not SynSent-spam it.
    PrinterSession(const std::string &host, const std::string &port, int attempts = 1)
        : m_socket(m_io)
    {
        tcp::resolver             resolver(m_io);
        boost::system::error_code ec;
        std::string               last_msg = "connection failed";
        for (int i = 0; i < std::max(1, attempts); ++i) {
            auto endpoints = resolver.resolve(host, port, ec);
            if (!ec) {
                boost::asio::connect(m_socket, endpoints, ec);
                if (!ec) {
                    m_socket.set_option(boost::asio::socket_base::linger(true, 0));
                    return;
                }
            }
            last_msg = ec.message();
            boost::system::error_code ignored;
            m_socket.close(ignored);
            m_socket = tcp::socket(m_io);
            if (i + 1 < attempts)
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        throw std::runtime_error("Flashforge connect: " + last_msg);
    }

    // after_ok_ms: keep reading after the first "ok" (M661 sends the file list afterwards).
    std::string exchange(const std::string &payload,
                         int                timeout_ms = 4000,
                         bool               binary     = false,
                         std::size_t        max_bytes  = 200000,
                         int                after_ok_ms = 0)
    {
        boost::asio::write(m_socket, boost::asio::buffer(payload));

        std::string            result;
        std::array<char, 8192> buf{};
        const auto             deadline  = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        auto                   last_data = std::chrono::steady_clock::now();
        bool                   got_data  = false;
        bool                   saw_ok    = false;
        auto                   ok_deadline = deadline;
        while (std::chrono::steady_clock::now() < deadline && result.size() < max_bytes) {
            m_socket.non_blocking(true);
            boost::system::error_code ec;
            const std::size_t         n = m_socket.read_some(boost::asio::buffer(buf), ec);
            if (ec == boost::asio::error::would_block) {
                if (binary && got_data &&
                    std::chrono::steady_clock::now() - last_data > std::chrono::milliseconds(400))
                    break;
                if (!binary && saw_ok && after_ok_ms > 0 &&
                    std::chrono::steady_clock::now() > ok_deadline)
                    break;
                if (!binary && saw_ok && after_ok_ms <= 0)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (ec || n == 0)
                break;
            result.append(buf.data(), n);
            got_data  = true;
            last_data = std::chrono::steady_clock::now();
            if (!binary && !saw_ok &&
                (boost::algorithm::icontains(result, "ok") || result.size() > 4096)) {
                saw_ok = true;
                if (after_ok_ms <= 0)
                    break;
                ok_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(after_ok_ms);
            }
        }
        return result;
    }

private:
    boost::asio::io_context m_io;
    tcp::socket             m_socket;
};

template<typename Fn>
auto with_control(const std::string &host, const std::string &port, Fn &&fn, int connect_attempts = 1,
                  int wait_ms = kConsoleWaitMs)
    -> decltype(fn(std::declval<PrinterSession &>()))
{
    // Never block Device polls behind a multi-minute upload — return busy instead.
    if (printer_host_busy_flag().load(std::memory_order_acquire))
        throw PrinterBusy();
    std::unique_lock<std::timed_mutex> lock(printer_io_mutex(), std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(std::max(0, wait_ms))))
        throw PrinterBusy();

    PrinterSession session(host, port, connect_attempts);
    session.exchange(kControlCmd);
    struct ReleaseGuard
    {
        PrinterSession &session;
        ~ReleaseGuard()
        {
            try {
                session.exchange(kReleaseCmd, 1500);
            } catch (...) {
            }
        }
    } release{session};
    return fn(session);
}

std::string controlled_cmd(const std::string &host, const std::string &port, const std::string &cmd,
                           bool binary = false, int timeout_ms = 4000, int connect_attempts = 2,
                           int after_ok_ms = 0)
{
    return with_control(
        host, port,
        [&](PrinterSession &session) {
            return session.exchange(cmd, timeout_ms, binary, 200000, after_ok_ms);
        },
        connect_attempts);
}

bool machine_is_printing(const json &status)
{
    const std::string ms = status.value("MachineStatus", "");
    return boost::algorithm::icontains(ms, "BUILDING") || boost::algorithm::icontains(ms, "PAUSED");
}

json parse_files(const std::string &raw)
{
    json files = json::array();
    // M661 payload after ok: paths like /data/Name.gx separated by :: / NULs / control chars.
    static const std::regex re(R"((/data/[^\x00-\x1f:]+))", std::regex::ECMAScript);
    std::sregex_iterator it(raw.begin(), raw.end(), re);
    std::sregex_iterator end;
    std::vector<std::string> seen;
    for (; it != end; ++it) {
        std::string path = (*it)[1].str();
        boost::algorithm::trim(path);
        if (path.size() < 7)
            continue;
        if (std::find(seen.begin(), seen.end(), path) != seen.end())
            continue;
        seen.push_back(path);
        const auto slash = path.find_last_of('/');
        const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
        files.push_back({{"path", path}, {"name", name}});
    }
    return files;
}

// FlashPrint always starts with ~M23 0:/user/<basename> (not /data/...).
std::string start_path_for(std::string filename)
{
    boost::algorithm::trim(filename);
    if (filename.empty())
        return {};
    if (boost::algorithm::starts_with(filename, "0:/user/"))
        return filename;
    // Strip any storage prefix down to the basename FlashPrint uses.
    auto slash = filename.find_last_of("/\\");
    if (slash != std::string::npos)
        filename = filename.substr(slash + 1);
    if (filename.empty())
        return {};
    return "0:/user/" + filename;
}

std::string url_decode(std::string value)
{
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '+' ) {
            out.push_back(' ');
        } else if (value[i] == '%' && i + 2 < value.size()) {
            const auto hex = value.substr(i + 1, 2);
            try {
                out.push_back(static_cast<char>(std::stoi(hex, nullptr, 16)));
                i += 2;
            } catch (...) {
                out.push_back(value[i]);
            }
        } else {
            out.push_back(value[i]);
        }
    }
    return out;
}

std::string preview_path_for(std::string filename)
{
    boost::algorithm::trim(filename);
    while (!filename.empty() && filename.front() == '/')
        filename.erase(filename.begin());
    if (boost::algorithm::starts_with(filename, "data/"))
        return "/" + filename;
    if (boost::algorithm::starts_with(filename, "0:/user/"))
        filename = filename.substr(std::strlen("0:/user/"));
    return "/data/" + filename;
}

bool extract_preview(const std::string &raw, std::string &out_bytes, std::string &out_ctype)
{
    const auto bmp = raw.find("BM");
    const auto png = raw.find("\x89PNG\r\n\x1a\n");
    if (bmp != std::string::npos && (png == std::string::npos || bmp < png)) {
        if (raw.size() < bmp + 6)
            return false;
        std::uint32_t size = 0;
        std::memcpy(&size, raw.data() + bmp + 2, sizeof(size));
        if (size < 54 || size > 500000)
            size = static_cast<std::uint32_t>(raw.size() - bmp);
        out_bytes = raw.substr(bmp, size);
        out_ctype = "image/bmp";
        return true;
    }
    if (png != std::string::npos) {
        out_bytes = raw.substr(png);
        out_ctype = "image/png";
        return true;
    }
    return false;
}

std::string read_request_body(std::istream &is, boost::asio::streambuf &request, tcp::socket &sock, std::size_t length)
{
    std::string body;
    body.reserve(length);
    while (body.size() < length) {
        const auto avail = request.in_avail();
        if (avail > 0) {
            const auto take = std::min<std::size_t>(static_cast<std::size_t>(avail), length - body.size());
            std::vector<char> chunk(take);
            is.read(chunk.data(), static_cast<std::streamsize>(take));
            body.append(chunk.data(), take);
            continue;
        }
        std::array<char, 4096> buf{};
        boost::system::error_code ec;
        const std::size_t n = sock.read_some(boost::asio::buffer(buf), ec);
        if (ec || n == 0)
            break;
        const auto take = std::min(n, length - body.size());
        body.append(buf.data(), take);
    }
    return body;
}

std::optional<std::string> match_field(const std::string &raw, const std::string &field)
{
    const std::regex re("(?:^|\\r?\\n)" + field + ": ?(.+?)(?:\\r?\\n|$)");
    std::smatch      m;
    if (std::regex_search(raw, m, re) && m.size() > 1)
        return std::string(m[1]);
    return std::nullopt;
}

json parse_info(const std::string &raw)
{
    json out = json::object();
    auto type = match_field(raw, "Machine Type");
    if (!type) type = match_field(raw, "Type");
    auto name = match_field(raw, "Machine Name");
    if (!name) name = match_field(raw, "Name");
    if (type) out["Type"] = *type;
    if (name) out["Name"] = *name;
    if (auto v = match_field(raw, "Firmware")) out["Firmware"] = *v;
    if (auto v = match_field(raw, "SN")) out["SN"] = *v;
    if (auto v = match_field(raw, "Tool Count")) out["Tool Count"] = *v;
    return out;
}

json parse_status(const std::string &raw)
{
    json out = json::object();
    for (const char *field : {"MachineStatus", "MoveMode", "Endstop", "Status", "CurrentFile", "LED"}) {
        if (auto v = match_field(raw, field))
            out[field] = *v;
    }
    return out;
}

json parse_temp(const std::string &raw)
{
    json out = json::object();
    std::smatch m;
    if (std::regex_search(raw, m, std::regex(R"(T0:(-?\d+(?:\.\d+)?)\s*/\s*(-?\d+(?:\.\d+)?))")) && m.size() > 2) {
        out["Temperature"] = std::stod(m[1]);
        out["TargetTemperature"] = std::stod(m[2]);
    }
    if (std::regex_search(raw, m, std::regex(R"(B:(-?\d+(?:\.\d+)?)\s*/\s*(-?\d+(?:\.\d+)?))")) && m.size() > 2) {
        out["BedTemperature"] = std::stod(m[1]);
        out["BedTargetTemperature"] = std::stod(m[2]);
    }
    return out;
}

json parse_progress(const std::string &raw)
{
    json out = json::object();
    std::smatch m;
    int printed = 0;
    int total   = 0;
    if (std::regex_search(raw, m, std::regex(R"((\d+)\s*/\s*(\d+))")) && m.size() > 2) {
        printed = std::stoi(m[1]);
        total   = std::stoi(m[2]);
    }
    int percentage = (total == 100 && printed <= 100) ? printed : (total ? int(printed * 100.0 / total) : 0);
    out["BytesPrinted"] = printed;
    out["BytesTotal"] = total;
    out["PercentageCompleted"] = percentage;
    // Adventurer 5M / 5M Pro also report "Layer: <current>/<total>".
    if (std::regex_search(raw, m, std::regex(R"(Layer:\s*(\d+)\s*/\s*(\d+))")) && m.size() > 2) {
        out["Layer"]      = std::stoi(m[1]);
        out["LayerTotal"] = std::stoi(m[2]);
    }
    return out;
}

std::string content_type_for(const fs::path &path)
{
    const auto ext = boost::algorithm::to_lower_copy(path.extension().string());
    if (ext == ".html") return "text/html; charset=utf-8";
    if (ext == ".js") return "application/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".png") return "image/png";
    if (ext == ".svg") return "image/svg+xml";
    return "application/octet-stream";
}

std::string http_response(int code, const std::string &reason, const std::string &ctype, const std::string &body)
{
    std::ostringstream oss;
    oss << "HTTP/1.1 " << code << ' ' << reason << "\r\n"
        << "Content-Type: " << ctype << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Access-Control-Allow-Origin: *\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    return oss.str();
}

fs::path web_root()
{
    return fs::path(resources_dir()) / "web" / "flashforge";
}

std::string read_file(const fs::path &path)
{
    std::ifstream in(path.string(), std::ios::binary);
    if (!in)
        return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string path_only(const std::string &request_target)
{
    auto q = request_target.find('?');
    return q == std::string::npos ? request_target : request_target.substr(0, q);
}

std::string query_param(const std::string &request_target, const std::string &key)
{
    auto q = request_target.find('?');
    if (q == std::string::npos)
        return {};
    std::string query = request_target.substr(q + 1);
    std::vector<std::string> parts;
    boost::split(parts, query, boost::is_any_of("&"));
    for (const auto &part : parts) {
        auto eq = part.find('=');
        if (eq == std::string::npos)
            continue;
        if (part.substr(0, eq) == key)
            return part.substr(eq + 1);
    }
    return {};
}

json json_ok(json extra = json::object())
{
    extra["ok"] = true;
    return extra;
}

std::string json_response(int code, const json &body)
{
    const char *reason = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 409 ? "Conflict" :
                         code == 503 ? "Service Unavailable" : code == 404 ? "Not Found" : "Error";
    return http_response(code, reason, "application/json; charset=utf-8", body.dump(2));
}

boost::filesystem::path path_from_utf8(const std::string &s);
std::string             utf8_of_path(const boost::filesystem::path &p);

int64_t epoch_now()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// ---- Printer alerts ---------------------------------------------------------------------------
// The legacy console (8899) keeps saying BUILDING_FROM_SD while a 5M Pro waits for filament
// (seen 2026-12-15: a 9 h runout stop logged no PAUSE at all). The printer's error code is only in
// the 8898 /detail reply (needs serial + check code). Without it, the only sign is a job that
// stops making progress.

// Texts Flashforge's own slicer (Orca-Flashforge 1.5.1) shows for the /detail errorCode; taken
// from its binary, where they sit next to the Adventurer 5M model names.
const char *printer_error_text(const std::string &code)
{
    static const std::map<std::string, const char *> texts = {
        {"E0001", L("The printer move out of range. Please go home again!")},
        {"E0002", L("Lost communication with MCU eboard")},
        {"E0003", L("TMC reports error: GSTAT")},
        {"E0004", L("Unable to read tmc")},
        {"E0005", L("MCU eboard: Unable to connect")},
        {"E0006", L("Nozzle temperature error.")},
        {"E0007", L("Extruder not heating at expected. Please check extruder.")},
        {"E0009", L("Platform not heating at expected. Please check platform.")},
        {"E0010", L("Chamber not heating at expected. Please check chamber.")},
        {"E0011", L("Host error, please restart!")},
        {"E0012", L("Z-Axis go home error.")},
        {"E0013", L("Y-Axis go home error.")},
        {"E0014", L("X-Axis go home error.")},
        {"E0015", L("Extruder temperature error!")},
        {"E0016", L("Platform temperature error!")},
        {"E0017", L("Move queue overflow")},
        {"E0018", L("No filament")},
        {"E0115", L("Lidar focus failure detected. Please check the Lidar.")}};
    const auto it = texts.find(code);
    return it == texts.end() ? nullptr : it->second;
}

struct AlertMonitor
{
    std::mutex mutex;
    // Console (8899) view of the job.
    std::string machine, move_mode, status_field, file;
    bool        printing = false, paused = false;
    int         layer = -1, layer_total = 0, pct = -1;
    int64_t     console_seen     = 0; // last console sample
    int64_t     progress_changed = 0; // last layer / progress change while printing (0: not printing)
    // Local API (8898) /detail.
    bool        local_api     = false;
    json        detail        = json::object(); // status, errorCode, printProgress, printLayer, ...
    int64_t     detail_seen   = 0;
    int64_t     detail_polled = 0;
    std::string detail_error;
    int64_t     pause_requested = 0; // the dashboard sent pause at this time
    int         stall_min       = 15;
    // The current alert (null: none).
    json        alert       = nullptr;
    int         next_id     = 1;
    int         notified_id = 0;
    std::string last_state; // for the state change log
};
AlertMonitor &alert_monitor()
{
    static AlertMonitor monitor;
    return monitor;
}

std::string detail_error_code(const json &detail)
{
    if (!detail.contains("errorCode"))
        return {};
    const json &v = detail["errorCode"];
    std::string code = v.is_string() ? v.get<std::string>() : v.is_number() ? v.dump() : std::string();
    boost::algorithm::trim(code);
    return code == "0" ? std::string() : code;
}

// Every change of the printer's reported state, one JSON line each, so the next runout or error
// leaves hard data on what each protocol said (<data_dir>/flashforge_state_log.jsonl, ~2 MB, one old copy).
void log_state_change_locked(AlertMonitor &m, int64_t now)
{
    const json state = {{"machine", m.machine},
                        {"move", m.move_mode},
                        {"status", m.status_field},
                        {"detail_status", m.detail.value("status", std::string())},
                        {"error_code", detail_error_code(m.detail)},
                        {"alert", m.alert.is_null() ? std::string() : m.alert.value("kind", std::string())}};
    const std::string sig = state.dump();
    if (sig == m.last_state)
        return;
    m.last_state = sig;
    json line    = state;
    line["t"]    = now;
    line["file"] = m.file;
    line["layer"] = m.layer;
    line["pct"]   = m.pct;
    try {
        const fs::path dir  = path_from_utf8(data_dir());
        const fs::path file = dir / "flashforge_state_log.jsonl";
        boost::system::error_code ec;
        if (fs::exists(file, ec) && fs::file_size(file, ec) > 2u * 1024 * 1024)
            fs::rename(file, dir / "flashforge_state_log.1.jsonl", ec);
        boost::nowide::ofstream out(utf8_of_path(file).c_str(), std::ios::app);
        out << line.dump() << "\n";
    } catch (const std::exception &ex) {
        BOOST_LOG_TRIVIAL(warning) << "[Flashforge state log] " << ex.what();
    }
}

std::string fmt_minutes(int64_t s)
{
    const int64_t m = std::max<int64_t>(0, s) / 60;
    // TRN A duration: %1% hours and %2% minutes.
    return m >= 60 ? Slic3r::format(_u8L("%1% h %2% min"), m / 60, m % 60) :
                     // TRN A duration in minutes.
                     Slic3r::format(_u8L("%1% min"), m);
}

// Work out the alert from the latest console sample and /detail reply. Lock held.
void evaluate_alert_locked(AlertMonitor &m, int64_t now)
{
    const bool        console_fresh = m.console_seen > 0 && now - m.console_seen <= 120;
    const bool        detail_fresh  = m.local_api && m.detail_seen > 0 && now - m.detail_seen <= 60;
    const std::string dstatus = detail_fresh ? boost::algorithm::to_lower_copy(m.detail.value("status", std::string())) : std::string();
    const std::string dcode   = detail_fresh ? detail_error_code(m.detail) : std::string();
    const bool        in_job  = (console_fresh && (m.printing || m.paused)) || dstatus == "printing" || dstatus == "pausing" ||
                        dstatus == "pause" || dstatus == "heating";

    std::string kind, code, title, message;
    int64_t     since = now;
    bool        popup = true;
    if (!dcode.empty()) {
        kind = "error";
        code = dcode;
        if (dcode == "E0018") {
            title   = _u8L("Filament ran out");
            message = _u8L("The printer reports E0018 (No filament) and has stopped. Load filament, then resume the print on the "
                           "printer's screen or with Resume on the Device tab.");
        } else {
            const char *text = printer_error_text(dcode);
            // TRN %1% is the printer's error code, for example E0007.
            title   = Slic3r::format(_u8L("Printer error %1%"), dcode);
            message = text ? _u8L(text) : _u8L("The printer reports this error code. Check the printer's screen.");
        }
    } else if (in_job && (dstatus == "pause" || dstatus == "pausing" || (console_fresh && m.paused))) {
        kind  = "paused";
        title = _u8L("Print paused");
        popup = now - m.pause_requested > 120; // no popup for a pause sent from the Device tab
        message = popup ? _u8L("The print was paused on the printer. Check its screen: it pauses for a filament runout, "
                               "an open door or other prompts.")
                        : _u8L("Paused from the Device tab.");
    } else if (m.stall_min > 0 && console_fresh && m.printing && m.progress_changed > 0 &&
               now - m.progress_changed >= int64_t(m.stall_min) * 60) {
        kind    = "stall";
        title   = _u8L("No progress");
        since   = m.progress_changed;
        // TRN %1% is a duration, for example "15 min" or "1 h 5 min".
        message = m.local_api ?
                      Slic3r::format(_u8L("The printer reports it is printing, but the layer and progress have not changed for %1%. "
                                          "It may be waiting on its screen: filament runout, a prompt or an error."),
                                     fmt_minutes(now - m.progress_changed)) :
                      Slic3r::format(_u8L("The printer reports it is printing, but the layer and progress have not changed for %1%. "
                                          "It may be waiting on its screen: filament runout, a prompt or an error. "
                                          "Orca can read the printer's error codes (E0018 = no filament) only when the check code is set: "
                                          "Printer settings > Connection > API Key / Password."),
                                     fmt_minutes(now - m.progress_changed));
    }

    if (kind.empty()) {
        m.alert = nullptr;
    } else {
        const std::string key = kind + "|" + code + "|" + m.file;
        if (m.alert.is_null() || m.alert.value("key", std::string()) != key) {
            // A runout often shows first as "no progress", then as the error code: the stop began
            // with the earlier alert on the same job.
            if (!m.alert.is_null() && m.alert.value("file", std::string()) == m.file && kind != "stall")
                since = std::min(since, m.alert.value("since", since));
            m.alert = json{{"id", m.next_id++}, {"key", key}, {"since", since}};
        }
        json &a = m.alert;
        a["kind"]       = kind;
        a["code"]       = code;
        a["title"]      = title;
        a["message"]    = message;
        a["popup"]      = popup;
        a["source"]     = detail_fresh ? "local_api" : "console";
        a["local_api"]  = m.local_api;
        a["file"]       = m.file;
        a["move_mode"]  = m.move_mode;
        a["layer"]      = m.layer;
        a["layer_total"] = m.layer_total;
        a["pct"]        = m.pct;
        if (detail_fresh) {
            if (m.detail.contains("printLayer") && m.detail["printLayer"].is_number())
                a["layer"] = m.detail["printLayer"].get<int>();
            if (m.detail.contains("targetPrintLayer") && m.detail["targetPrintLayer"].is_number())
                a["layer_total"] = m.detail["targetPrintLayer"].get<int>();
            if (m.detail.contains("printProgress") && m.detail["printProgress"].is_number())
                a["pct"] = int(std::lround(m.detail["printProgress"].get<double>() * 100.0));
            if (m.file.empty() && m.detail.contains("printFileName") && m.detail["printFileName"].is_string())
                a["file"] = m.detail["printFileName"].get<std::string>();
        }
        a["duration_s"] = now - a.value("since", now);
    }
    log_state_change_locked(m, now);
}

void alert_on_console(const json &status, const json &progress, int64_t now)
{
    const std::string machine = status.value("MachineStatus", std::string());
    if (machine.empty())
        return;
    auto &m = alert_monitor();
    std::lock_guard<std::mutex> lock(m.mutex);
    const bool completed = boost::algorithm::icontains(machine, "COMPLETE");
    m.machine      = machine;
    m.move_mode    = status.value("MoveMode", std::string());
    m.status_field = status.value("Status", std::string());
    m.paused       = !completed && boost::algorithm::icontains(machine, "PAUSE");
    m.printing     = !completed && !m.paused && boost::algorithm::icontains(machine, "BUILDING");
    m.console_seen = now;
    std::string file = status.value("CurrentFile", std::string());
    if (const auto slash = file.find_last_of("/\\"); slash != std::string::npos)
        file = file.substr(slash + 1);
    if (!m.printing) {
        m.progress_changed = 0; // the no-progress clock restarts when printing resumes
        m.file             = file;
        return;
    }
    if (!progress.is_object() || !progress.contains("Layer"))
        return; // layer not polled in this sample
    const int layer = progress.value("Layer", 0);
    const int pct   = progress.value("PercentageCompleted", 0);
    if (m.progress_changed == 0 || file != m.file || layer != m.layer || pct != m.pct)
        m.progress_changed = now;
    m.file        = file;
    m.layer       = layer;
    m.pct         = pct;
    m.layer_total = progress.value("LayerTotal", 0);
}

// Short reason for status lines: "filament ran out", "no progress", ...
std::string hold_reason_text(const std::string &reason)
{
    if (reason.empty())
        return {};
    if (reason == "E0018")
        return "filament ran out";
    if (reason == "stall")
        return "no progress";
    if (reason == "paused")
        return "print paused";
    return "printer error " + reason;
}

// For the print log: since when the printer has been held by an alert (0: not held), and why.
std::pair<int64_t, std::string> alert_hold(int64_t now)
{
    auto &m = alert_monitor();
    std::lock_guard<std::mutex> lock(m.mutex);
    evaluate_alert_locked(m, now);
    if (m.alert.is_null())
        return {0, {}};
    const std::string kind = m.alert.value("kind", std::string());
    return {m.alert.value("since", now), kind == "error" ? m.alert.value("code", kind) : kind};
}

json alert_json()
{
    auto &m = alert_monitor();
    std::lock_guard<std::mutex> lock(m.mutex);
    json d = json::object();
    if (m.local_api) {
        d               = m.detail; // never holds the serial number or check code
        d["error_code"] = detail_error_code(m.detail);
        d["seen"]       = m.detail_seen;
        d["error"]      = m.detail_error;
    }
    return json{{"alert", m.alert}, {"local_api", m.local_api}, {"detail", d}, {"stall_min", m.stall_min}};
}

// Last printer state seen by any Device request, so the timelapse worker only polls
// the console itself when nobody has the Device tab open.
struct StatusCache
{
    std::mutex                            mutex;
    json                                  status   = json::object();
    json                                  progress = json::object();
    std::string                           printer; // M115 machine name, for file names
    std::chrono::steady_clock::time_point when{};
};
StatusCache &status_cache()
{
    static StatusCache cache;
    return cache;
}
void remember_status(const json &status, const json &progress)
{
    {
        auto &c = status_cache();
        std::lock_guard<std::mutex> lock(c.mutex);
        c.status   = status;
        c.progress = progress;
        c.when     = std::chrono::steady_clock::now();
    }
    const int64_t now = epoch_now();
    alert_on_console(status, progress, now);
    const auto hold = alert_hold(now);
    FlashforgeMedia::PrintLog::instance().observe(status, progress, hold.first, hold.second);
}

// M662 thumbnails do not change for a stored file; cache them so scrolling the file
// list does not open a console session per row every time.
struct ThumbCache
{
    std::mutex                                               mutex;
    std::map<std::string, std::pair<std::string, std::string>> items; // path -> (bytes, content type)
};
ThumbCache &thumb_cache()
{
    static ThumbCache cache;
    return cache;
}

// Native dialogs must run on the wx main thread; the HTTP handlers run on their own threads.
template<typename R>
std::optional<R> run_on_ui(std::function<R()> fn, int timeout_ms = 10 * 60 * 1000)
{
    if (wxTheApp == nullptr)
        return std::nullopt;
    auto promise = std::make_shared<std::promise<R>>();
    auto future  = promise->get_future();
    wxTheApp->CallAfter([promise, fn]() {
        try {
            promise->set_value(fn());
        } catch (...) {
            try {
                promise->set_exception(std::current_exception());
            } catch (...) {
            }
        }
    });
    if (future.wait_for(std::chrono::milliseconds(timeout_ms)) != std::future_status::ready)
        return std::nullopt;
    return future.get();
}

wxWindow *dialog_parent()
{
    return wxTheApp ? wxTheApp->GetTopWindow() : nullptr;
}

// Dashboard uploads run in the background; the page polls /api/upload/status.
struct UploadState
{
    std::mutex  mutex;
    bool        active = false;
    bool        done   = false;
    bool        ok     = false;
    std::string name;
    std::string error;
    std::size_t sent  = 0;
    std::size_t total = 0;
    std::string temp_file; // removed when the upload ends
};
UploadState &upload_state()
{
    static UploadState state;
    return state;
}

json upload_status_json()
{
    auto &u = upload_state();
    std::lock_guard<std::mutex> lock(u.mutex);
    return json{{"ok", true},   {"active", u.active}, {"done", u.done},   {"success", u.ok},
                {"name", u.name}, {"error", u.error}, {"sent", u.sent},   {"total", u.total}};
}

std::string utf8_of(const wxString &s) { return std::string(s.ToUTF8().data()); }

std::string utf8_of_path(const boost::filesystem::path &p)
{
#ifdef _WIN32
    return utf8_of(wxString(p.wstring()));
#else
    return p.string();
#endif
}

boost::filesystem::path path_from_utf8(const std::string &s)
{
#ifdef _WIN32
    return boost::filesystem::path(wxString::FromUTF8(s.c_str()).ToStdWstring());
#else
    return boost::filesystem::path(s);
#endif
}

// Start Flashforge::upload (the same code the Send/Print dialog uses) on a worker thread.
struct HostCreds
{
    std::string host, model, serial, check_code;
    bool        local_api() const { return !serial.empty() && !check_code.empty(); }
};

DynamicPrintConfig host_config(const HostCreds &c)
{
    DynamicPrintConfig cfg;
    cfg.set_key_value("print_host", new ConfigOptionString(c.host));
    cfg.set_key_value("printer_model", new ConfigOptionString(c.model));
    cfg.set_key_value("flashforge_serial_number", new ConfigOptionString(c.serial));
    cfg.set_key_value("printhost_apikey", new ConfigOptionString(c.check_code));
    return cfg;
}

bool start_dashboard_upload(const HostCreds &creds, const std::string &source_utf8, const std::string &remote_name,
                            bool start_print, bool level, bool remove_source, std::string &err)
{
    auto &u = upload_state();
    {
        std::lock_guard<std::mutex> lock(u.mutex);
        if (u.active) {
            err = "Another upload is still running";
            return false;
        }
        u.active    = true;
        u.done      = false;
        u.ok        = false;
        u.name      = remote_name;
        u.error.clear();
        u.sent      = 0;
        u.total     = 0;
        u.temp_file = remove_source ? source_utf8 : std::string();
    }
    std::thread([creds, source_utf8, remote_name, start_print, level]() {
        auto &u = upload_state();
        bool  ok = false;
        std::string error;
        try {
            DynamicPrintConfig cfg = host_config(creds);
            Flashforge      host_impl(&cfg);
            PrintHostUpload up;
            up.source_path = path_from_utf8(source_utf8);
            up.upload_path = path_from_utf8(remote_name);
            up.post_action = start_print ? PrintHostPostUploadAction::StartPrint : PrintHostPostUploadAction::None;
            // Local API upload honours this header; the legacy console path has no levelling option.
            up.extended_info["levelingBeforePrint"] = (start_print && level) ? "1" : "0";
            ok = host_impl.upload(
                std::move(up),
                [&u](Http::Progress progress, bool & /*cancel*/) {
                    std::lock_guard<std::mutex> lock(u.mutex);
                    u.sent  = progress.ulnow;
                    u.total = progress.ultotal;
                },
                [&error](wxString msg) { error = utf8_of(msg); },
                [](wxString, wxString) {});
        } catch (const std::exception &ex) {
            error = ex.what();
        }
        std::string temp;
        {
            std::lock_guard<std::mutex> lock(u.mutex);
            u.active = false;
            u.done   = true;
            u.ok     = ok;
            u.error  = ok ? std::string() : (error.empty() ? std::string("Upload failed") : error);
            temp     = u.temp_file;
            u.temp_file.clear();
        }
        if (!temp.empty()) {
            boost::system::error_code ec;
            boost::filesystem::remove(path_from_utf8(temp), ec);
        }
        // New file on the printer: thumbnails stay valid, but drop the cache entry for a replaced name.
        auto &tc = thumb_cache();
        std::lock_guard<std::mutex> lock(tc.mutex);
        tc.items.erase(preview_path_for(remote_name));
    }).detach();
    return true;
}

std::string cached_printer_name()
{
    auto &c = status_cache();
    std::lock_guard<std::mutex> lock(c.mutex);
    return c.printer;
}

json media_status_json()
{
    using namespace FlashforgeMedia;
    const Settings s = load_settings();
    return json{{"ok", true},
                {"save_dir", s.save_dir},
                {"timelapse_enabled", s.timelapse},
                {"settings", settings_to_json(s)},
                {"free_gb", std::round(free_gb(s.save_dir) * 10.0) / 10.0},
                {"camera", CameraHub::instance().status()},
                {"recording", Recorder::instance().status()},
                {"timelapse", Timelapse::instance().status()},
                {"conversion", conversion_status()}};
}

// Poll 8898 /detail for the printer's status and error code: every 5 s during a job or an alert,
// every 30 s otherwise. Only with serial + check code set.
void poll_detail(const HostCreds &creds, int64_t now)
{
    auto &m = alert_monitor();
    {
        std::lock_guard<std::mutex> lock(m.mutex);
        m.local_api = creds.local_api();
        if (!m.local_api) {
            m.detail      = json::object();
            m.detail_seen = 0;
            m.detail_error.clear();
            return;
        }
        const bool busy = m.printing || m.paused || !m.alert.is_null();
        if (m.detail_polled > 0 && now - m.detail_polled < (busy ? 5 : 30))
            return;
        m.detail_polled = now;
    }
    std::string body;
    wxString    msg;
    bool        ok = false;
    try {
        DynamicPrintConfig cfg = host_config(creds);
        Flashforge         ff(&cfg);
        ok = ff.fetch_detail(body, msg);
    } catch (const std::exception &ex) {
        msg = wxString::FromUTF8(ex.what());
    }
    const json parsed = ok ? json::parse(body, nullptr, false) : json();
    std::lock_guard<std::mutex> lock(m.mutex);
    if (!ok || !parsed.is_object()) {
        m.detail_error = ok ? std::string("unreadable /detail reply") : utf8_of(msg);
        return;
    }
    const json &d    = parsed.contains("detail") && parsed["detail"].is_object() ? parsed["detail"] : parsed;
    json        keep = json::object();
    // Job + alert fields, then the printer details/totals/fan states Flashforge's own Device page shows.
    for (const char *k : {"status", "errorCode", "printProgress", "printLayer", "targetPrintLayer", "printFileName",
                          "internalFanStatus", "externalFanStatus", "cumulativePrintTime", "cumulativeFilament", "nozzleModel",
                          "measure", "firmwareVersion", "chamberFanSpeed", "coolingFanSpeed", "remainingDiskSpace", "ipAddr",
                          "name", "lightStatus"})
        if (d.contains(k))
            keep[k] = d[k];
    // /detail progress is finer than M27's whole percent: count it as progress too.
    if (m.printing && m.progress_changed > 0 && keep.contains("printProgress") && m.detail.contains("printProgress") &&
        keep["printProgress"] != m.detail["printProgress"])
        m.progress_changed = now;
    m.detail      = std::move(keep);
    m.detail_seen = now;
    m.detail_error.clear();
    evaluate_alert_locked(m, now);
}

std::atomic<bool> &alert_dialog_open()
{
    static std::atomic<bool> open{false};
    return open;
}

// Orca's own message dialog, on the UI thread, wherever the user is in the app.
void show_alert_dialog(const json &alert)
{
    using namespace Slic3r::GUI;
    if (alert_dialog_open().exchange(true))
        return;
    MainFrame *frame = wxTheApp ? wxGetApp().mainframe : nullptr;
    if (frame)
        frame->RequestUserAttention(wxUSER_ATTENTION_ERROR); // taskbar flash / dock bounce
    std::string text = alert.value("message", std::string());
    std::string context;
    const std::string file = alert.value("file", std::string());
    if (!file.empty())
        // TRN %1% is the name of the file the printer is printing.
        context += Slic3r::format(_u8L("File: %1%"), file) + "\n";
    const int layer = alert.value("layer", -1), total = alert.value("layer_total", 0), pct = alert.value("pct", -1);
    if (total > 0)
        // TRN Print progress: layer %1% of %2% layers, %3% percent done.
        context += (pct >= 0 ? Slic3r::format(_u8L("Layer %1% / %2% (%3% %%)"), std::max(0, layer), total, pct) :
                               // TRN Print progress: layer %1% of %2% layers.
                               Slic3r::format(_u8L("Layer %1% / %2%"), std::max(0, layer), total)) + "\n";
    const int64_t since = alert.value("since", int64_t(0));
    if (since > 0)
        // TRN %1% is the time of day (hours:minutes) the alert started.
        context += Slic3r::format(_u8L("Since %1%"), utf8_of(wxDateTime(static_cast<time_t>(since)).Format("%H:%M"))) + "\n";
    if (!context.empty())
        text += "\n\n" + context;
    MessageDialog dlg(frame, wxString::FromUTF8(text.c_str()), wxString::FromUTF8(alert.value("title", _u8L("Printer")).c_str()),
                      wxYES_NO | wxICON_WARNING);
    dlg.SetButtonLabel(wxID_YES, _L("Open Device tab"));
    dlg.SetButtonLabel(wxID_NO, _L("Close"));
    const int answer = dlg.ShowModal();
    alert_dialog_open().store(false);
    if (answer == wxID_YES && frame)
        frame->select_tab(wxString(TAB_ID_MONITOR));
}

// Raise the popup once per new alert.
void notify_alert(const FlashforgeMedia::Settings &settings)
{
    auto &m = alert_monitor();
    json  alert;
    {
        std::lock_guard<std::mutex> lock(m.mutex);
        if (m.alert.is_null() || m.alert.value("id", 0) == m.notified_id || alert_dialog_open().load())
            return;
        m.notified_id = m.alert.value("id", 0);
        alert         = m.alert;
    }
    BOOST_LOG_TRIVIAL(warning) << "[Flashforge alert] " << alert.value("title", std::string()) << ": " << alert.value("message", std::string());
    if (!settings.alert_popup || !alert.value("popup", true) || !wxTheApp)
        return;
    wxTheApp->CallAfter([alert]() { show_alert_dialog(alert); });
}

} // namespace

struct FlashforgeDeviceServer::Impl
{
    boost::asio::io_context        io;
    std::unique_ptr<tcp::acceptor> acceptor;
};

FlashforgeDeviceServer &FlashforgeDeviceServer::instance()
{
    static FlashforgeDeviceServer server;
    return server;
}

struct FlashforgeDeviceServer::PrinterIoLock::State
{
    std::unique_lock<std::timed_mutex> lock;
};

FlashforgeDeviceServer::PrinterIoLock::PrinterIoLock()
    : m_state(std::make_unique<State>())
{
    // Raise the flag first so new Device requests stop queueing behind the upload.
    printer_host_busy_flag().store(true, std::memory_order_release);
    m_state->lock = std::unique_lock<std::timed_mutex>(printer_io_mutex());
}

FlashforgeDeviceServer::PrinterIoLock::~PrinterIoLock()
{
    printer_host_busy_flag().store(false, std::memory_order_release);
}

FlashforgeDeviceServer::~FlashforgeDeviceServer()
{
    stop();
    // Close open recordings so their files get exact sizes and durations.
    FlashforgeMedia::Recorder::instance().shutdown();
    FlashforgeMedia::Timelapse::instance().shutdown();
    FlashforgeMedia::CameraHub::instance().shutdown();
}

void FlashforgeDeviceServer::stop()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = false;
    if (m_impl) {
        boost::system::error_code ec;
        if (m_impl->acceptor)
            m_impl->acceptor->close(ec);
        m_impl->io.stop();
    }
    if (m_thread.joinable())
        m_thread.join();
    if (m_worker.joinable())
        m_worker.join();
    m_impl.reset();
    m_port = 0;
}

bool FlashforgeDeviceServer::start_locked()
{
    if (m_running)
        return true;

    m_impl = std::make_unique<Impl>();
    try {
        m_impl->acceptor = std::make_unique<tcp::acceptor>(
            m_impl->io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0));
        m_port = m_impl->acceptor->local_endpoint().port();
    } catch (const std::exception &ex) {
        BOOST_LOG_TRIVIAL(error) << "FlashforgeDeviceServer: bind failed: " << ex.what();
        m_impl.reset();
        m_port = 0;
        return false;
    }

    m_running = true;
    m_thread  = std::thread([this] {
        auto do_accept = std::make_shared<std::function<void()>>();
        *do_accept = [this, do_accept]() {
            if (!m_running || !m_impl || !m_impl->acceptor)
                return;
            m_impl->acceptor->async_accept([this, do_accept](const boost::system::error_code &ec, tcp::socket socket) {
                if (!ec) {
                    std::thread([this, sock = std::move(socket)]() mutable {
                        try {
                            boost::asio::streambuf request;
                            boost::asio::read_until(sock, request, "\r\n\r\n");
                            std::istream is(&request);
                            std::string method, target, version;
                            is >> method >> target >> version;
                            std::string header_line;
                            std::getline(is, header_line); // rest of request line
                            std::size_t content_length = 0;
                            // Set by the dashboard's own fetch(). A custom header makes browsers send a CORS
                            // preflight, which this server never approves, so other web pages cannot drive the
                            // printer through 127.0.0.1.
                            bool from_dashboard = false;
                            while (std::getline(is, header_line) && header_line != "\r" && !header_line.empty()) {
                                if (!header_line.empty() && header_line.back() == '\r')
                                    header_line.pop_back();
                                if (boost::algorithm::istarts_with(header_line, "X-FF-Dashboard:"))
                                    from_dashboard = true;
                                if (boost::algorithm::istarts_with(header_line, "Content-Length:")) {
                                    try {
                                        content_length = static_cast<std::size_t>(std::stoul(boost::algorithm::trim_copy(header_line.substr(15))));
                                    } catch (...) {
                                        content_length = 0;
                                    }
                                }
                            }

                            std::string host = m_printer_host;
                            std::string port = m_console_port;
                            if (auto h = query_param(target, "host"); !h.empty())
                                host = h;
                            if (auto p = query_param(target, "port"); !p.empty())
                                port = p;

                            const std::string route = path_only(target);
                            std::string response;
                            auto creds = [&]() {
                                std::lock_guard<std::mutex> lock(m_mutex);
                                return HostCreds{host, m_printer_model, m_serial_number, m_check_code};
                            };

                            if (method == "OPTIONS") {
                                response = "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\n"
                                           "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                                           "Access-Control-Allow-Headers: Content-Type\r\nConnection: close\r\n\r\n";
                            } else if (!from_dashboard && (method == "POST" || route == "/api/command")) {
                                // Anything that changes the printer or this PC comes only from the dashboard page.
                                response = json_response(403, json{{"ok", false}, {"error", "request did not come from the Device dashboard"}});
                            } else if (route == "/" || route == "/index.html") {
                                const auto body = read_file(web_root() / "index.html");
                                response = body.empty()
                                    ? http_response(404, "Not Found", "text/plain", "missing flashforge index.html")
                                    : http_response(200, "OK", "text/html; charset=utf-8", body);
                            } else if (route == "/app.js" || route == "/style.css") {
                                const fs::path file = web_root() / route.substr(1);
                                const auto body = read_file(file);
                                response = body.empty()
                                    ? http_response(404, "Not Found", "text/plain", "missing asset")
                                    : http_response(200, "OK", content_type_for(file), body);
                            } else if (route == "/api/camera/stream") {
                                // Relay the shared camera connection as MJPEG; runs until the viewer goes away.
                                auto &hub = FlashforgeMedia::CameraHub::instance();
                                hub.set_host(host);
                                const std::string head =
                                    "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=ffframe\r\n"
                                    "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n";
                                boost::system::error_code wec;
                                boost::asio::write(sock, boost::asio::buffer(head), wec);
                                uint64_t seq  = 0;
                                int      idle = 0;
                                while (!wec && m_running) {
                                    FlashforgeMedia::Frame frame;
                                    if (!hub.wait_frame(seq, frame, 2000) || !frame) {
                                        if (++idle > 15) // 30 s without a frame: let the page retry
                                            break;
                                        continue;
                                    }
                                    idle = 0;
                                    const std::string part = "--ffframe\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                                                             std::to_string(frame->size()) + "\r\n\r\n";
                                    const std::array<boost::asio::const_buffer, 3> bufs{
                                        boost::asio::buffer(part), boost::asio::buffer(*frame), boost::asio::buffer("\r\n", 2)};
                                    boost::asio::write(sock, bufs, wec);
                                }
                            } else if (route == "/api/camera/snapshot") {
                                auto &hub = FlashforgeMedia::CameraHub::instance();
                                hub.set_host(host);
                                const auto frame = hub.latest(3000, 4000);
                                if (!frame) {
                                    response = json_response(503, json{{"ok", false}, {"error", "No camera frame (camera busy or offline)"}});
                                } else if (method == "POST") {
                                    const auto  settings = FlashforgeMedia::load_settings();
                                    std::string job;
                                    {
                                        auto &c = status_cache();
                                        std::lock_guard<std::mutex> lock(c.mutex);
                                        if (machine_is_printing(c.status))
                                            job = c.status.value("CurrentFile", std::string());
                                    }
                                    std::string err;
                                    const auto  out = FlashforgeMedia::make_output_path(
                                        settings.save_dir, FlashforgeMedia::expand_name(settings, "snapshot", job, cached_printer_name()), ".jpg",
                                        settings.min_free_gb, err);
                                    if (out.empty()) {
                                        response = json_response(409, json{{"ok", false}, {"error", err}, {"need_folder", settings.save_dir.empty()}});
                                    } else {
                                        boost::nowide::ofstream f(out.c_str(), std::ios::binary | std::ios::trunc);
                                        f.write(frame->data(), static_cast<std::streamsize>(frame->size()));
                                        f.close();
                                        response = f ? json_response(200, json_ok({{"file", out}}))
                                                     : json_response(500, json{{"ok", false}, {"error", "Could not write " + out}});
                                    }
                                } else {
                                    response = http_response(200, "OK", "image/jpeg", *frame);
                                }
                            } else if (route == "/api/record/start" && method == "POST") {
                                FlashforgeMedia::CameraHub::instance().set_host(host);
                                const auto  settings = FlashforgeMedia::load_settings();
                                std::string job;
                                bool        printing_now = false;
                                {
                                    auto &c = status_cache();
                                    std::lock_guard<std::mutex> lock(c.mutex);
                                    job          = c.status.value("CurrentFile", std::string());
                                    printing_now = machine_is_printing(c.status);
                                }
                                const std::string name = FlashforgeMedia::expand_name(settings, "camera", printing_now ? job : std::string(),
                                                                                      cached_printer_name());
                                std::string out, err;
                                if (FlashforgeMedia::Recorder::instance().start(settings, name, false, out, err))
                                    response = json_response(200, json_ok({{"file", out}}));
                                else
                                    response = json_response(409, json{{"ok", false}, {"error", err}, {"need_folder", settings.save_dir.empty()}});
                            } else if (route == "/api/record/stop" && method == "POST") {
                                std::string out, err;
                                const bool  ok = FlashforgeMedia::Recorder::instance().stop(out, err);
                                response = json_response(ok ? 200 : 409, json{{"ok", ok}, {"file", out}, {"error", err}});
                            } else if (route == "/api/printlog") {
                                response = json_response(200, FlashforgeMedia::PrintLog::instance().log_json(500));
                            } else if (route == "/api/media/status") {
                                response = json_response(200, media_status_json());
                            } else if (route == "/api/settings" && method == "GET") {
                                const auto s = FlashforgeMedia::load_settings();
                                response = json_response(200, json{{"ok", true},
                                                                   {"settings", FlashforgeMedia::settings_to_json(s)},
                                                                   {"ffmpeg", FlashforgeMedia::ffmpeg_info(s)}});
                            } else if (route == "/api/settings" && method == "POST") {
                                const auto body = read_request_body(is, request, sock, content_length);
                                const auto req  = body.empty() ? json::object() : json::parse(body, nullptr, false);
                                auto       s    = FlashforgeMedia::load_settings();
                                FlashforgeMedia::settings_from_json(req, s);
                                std::string err;
                                response = FlashforgeMedia::save_settings(s, err)
                                    ? json_response(200, media_status_json())
                                    : json_response(500, json{{"ok", false}, {"error", err}});
                            } else if (route == "/api/settings/browse" && method == "POST") {
                                // body {field: "save_dir" | "timelapse_dir" | "ffmpeg_path"}
                                const auto body  = read_request_body(is, request, sock, content_length);
                                const auto req   = body.empty() ? json::object() : json::parse(body, nullptr, false);
                                std::string field = req.is_object() ? req.value("field", std::string("save_dir")) : std::string("save_dir");
                                if (field != "timelapse_dir" && field != "ffmpeg_path")
                                    field = "save_dir";
                                auto       s       = FlashforgeMedia::load_settings();
                                std::string &target = field == "timelapse_dir" ? s.timelapse_dir : field == "ffmpeg_path" ? s.ffmpeg_path : s.save_dir;
                                const auto current = target.empty() ? s.save_dir : target;
                                const bool pick_file = field == "ffmpeg_path";
                                const auto picked  = run_on_ui<std::string>([current, pick_file]() {
                                    if (pick_file) {
                                        wxFileDialog dlg(dialog_parent(), _L("Choose ffmpeg"), wxEmptyString, wxEmptyString,
#ifdef _WIN32
                                                         "ffmpeg.exe|ffmpeg.exe|Programs (*.exe)|*.exe",
#else
                                                         "ffmpeg|ffmpeg|All files|*",
#endif
                                                         wxFD_OPEN | wxFD_FILE_MUST_EXIST);
                                        return dlg.ShowModal() == wxID_OK ? utf8_of(dlg.GetPath()) : std::string();
                                    }
                                    wxDirDialog dlg(dialog_parent(), _L("Choose a folder for camera files"),
                                                    wxString::FromUTF8(current.c_str()), wxDD_DEFAULT_STYLE | wxDD_NEW_DIR_BUTTON);
                                    return dlg.ShowModal() == wxID_OK ? utf8_of(dlg.GetPath()) : std::string();
                                });
                                if (picked && !picked->empty()) {
                                    target = *picked;
                                    std::string err;
                                    FlashforgeMedia::save_settings(s, err);
                                }
                                json st = media_status_json();
                                st["changed"] = picked && !picked->empty();
                                response = json_response(200, st);
                            } else if (route == "/api/open-folder" && method == "POST") {
                                const auto s = FlashforgeMedia::load_settings();
                                if (s.save_dir.empty()) {
                                    response = json_response(409, json{{"ok", false}, {"error", "No save folder set"}, {"need_folder", true}});
                                } else {
                                    const auto dir = s.save_dir;
                                    run_on_ui<bool>([dir]() { return wxLaunchDefaultApplication(wxString::FromUTF8(dir.c_str())); }, 5000);
                                    response = json_response(200, json_ok());
                                }
                            } else if (route == "/api/upload/status") {
                                response = json_response(200, upload_status_json());
                            } else if (route == "/api/upload/pick" && method == "POST") {
                                const auto body  = read_request_body(is, request, sock, content_length);
                                const auto req   = body.empty() ? json::object() : json::parse(body, nullptr, false);
                                const bool start = req.is_object() && req.value("start", false);
                                const auto picked = run_on_ui<std::string>([]() {
                                    wxFileDialog dlg(dialog_parent(), _L("Upload to printer"), wxEmptyString, wxEmptyString,
                                                     "G-code / 3MF (*.gcode;*.3mf;*.gx;*.g)|*.gcode;*.3mf;*.gx;*.g|All files (*.*)|*.*",
                                                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
                                    return dlg.ShowModal() == wxID_OK ? utf8_of(dlg.GetPath()) : std::string();
                                });
                                if (!picked || picked->empty()) {
                                    response = json_response(200, json{{"ok", true}, {"cancelled", true}});
                                } else {
                                    const auto  slash = picked->find_last_of("/\\");
                                    const auto  name  = slash == std::string::npos ? *picked : picked->substr(slash + 1);
                                    std::string err;
                                    const bool  level = req.is_object() && req.value("level", false);
                                    response = start_dashboard_upload(creds(), *picked, name, start, level, false, err)
                                        ? json_response(200, upload_status_json())
                                        : json_response(409, json{{"ok", false}, {"error", err}});
                                }
                            } else if (route == "/api/upload/data" && method == "POST") {
                                // Raw file bytes in the body, ?name=<file name>&start=0|1.
                                std::string name = url_decode(query_param(target, "name"));
                                const auto  slash = name.find_last_of("/\\");
                                if (slash != std::string::npos)
                                    name = name.substr(slash + 1);
                                const bool start = query_param(target, "start") == "1";
                                const bool level = query_param(target, "level") == "1";
                                if (name.empty() || content_length == 0 || content_length > (512u << 20)) {
                                    response = json_response(400, json{{"ok", false}, {"error", "name and a body up to 512 MB are required"}});
                                } else {
                                    const auto body = read_request_body(is, request, sock, content_length);
                                    const auto dir  = boost::filesystem::path(path_from_utf8(data_dir())) / "flashforge_upload_tmp";
                                    boost::system::error_code ec;
                                    boost::filesystem::create_directories(dir, ec);
                                    const auto tmp = dir / path_from_utf8(name);
                                    {
                                        boost::nowide::ofstream f(utf8_of_path(tmp).c_str(), std::ios::binary | std::ios::trunc);
                                        f.write(body.data(), static_cast<std::streamsize>(body.size()));
                                    }
                                    std::string err;
                                    response = body.size() != content_length
                                        ? json_response(400, json{{"ok", false}, {"error", "upload body was cut short"}})
                                        : start_dashboard_upload(creds(), utf8_of_path(tmp), name, start, level, true, err)
                                            ? json_response(200, upload_status_json())
                                            : json_response(409, json{{"ok", false}, {"error", err}});
                                }
                            } else if (route == "/api/command" && (method == "POST" || method == "GET")) {
                                try {
                                    std::string cmd;
                                    std::string file;
                                    int         value = 0;
                                    bool        have_value = false;
                                    bool        level = false;
                                    std::string mode;
                                    if (method == "POST") {
                                        const auto body = read_request_body(is, request, sock, content_length);
                                        const auto req  = body.empty() ? json::object() : json::parse(body);
                                        cmd  = boost::algorithm::to_lower_copy(req.value("cmd", std::string()));
                                        file = req.value("file", std::string());
                                        level = req.value("level", false);
                                        mode = boost::algorithm::to_lower_copy(req.value("mode", std::string()));
                                        if (req.contains("temp")) {
                                            value = req.at("temp").get<int>();
                                            have_value = true;
                                        } else if (req.contains("percent")) {
                                            value = req.at("percent").get<int>();
                                            have_value = true;
                                        } else if (req.contains("value")) {
                                            value = req.at("value").get<int>();
                                            have_value = true;
                                        }
                                    } else {
                                        cmd  = boost::algorithm::to_lower_copy(query_param(target, "cmd"));
                                        file = url_decode(query_param(target, "file"));
                                        level = query_param(target, "level") == "1";
                                        mode  = boost::algorithm::to_lower_copy(query_param(target, "mode"));
                                        if (auto v = query_param(target, "temp"); !v.empty()) {
                                            value = std::stoi(v);
                                            have_value = true;
                                        } else if (auto v = query_param(target, "percent"); !v.empty()) {
                                            value = std::stoi(v);
                                            have_value = true;
                                        }
                                    }
                                    // Mirror FlashPrint console verbs captured on AD3.
                                    // M30 is not exposed: ok but files stay in M661.
                                    auto reply_ok = [&](const std::string &raw, json extra = json::object()) {
                                        extra["ok"] = boost::algorithm::icontains(raw, "ok");
                                        extra["cmd"] = cmd;
                                        extra["response"] = raw;
                                        response = http_response(200, "OK", "application/json; charset=utf-8", extra.dump(2));
                                    };
                                    if (cmd == "start") {
                                        const auto path = start_path_for(file);
                                        if (path.empty()) {
                                            response = http_response(400, "Bad Request", "application/json; charset=utf-8",
                                                                     json({{"ok", false}, {"error", "start requires file"}}).dump(2));
                                        } else if (const HostCreds c = creds(); c.local_api()) {
                                            // 5M local API: /printGcode can level the bed first.
                                            DynamicPrintConfig cfg = host_config(c);
                                            Flashforge         ff(&cfg);
                                            wxString           msg;
                                            {
                                                // A finished/cancelled job leaves a dialog on the printer; clear it first.
                                                std::string ms;
                                                {
                                                    auto &sc = status_cache();
                                                    std::lock_guard<std::mutex> lock(sc.mutex);
                                                    ms = sc.status.value("MachineStatus", std::string());
                                                }
                                                if (boost::algorithm::icontains(ms, "COMPLETE") || boost::algorithm::icontains(ms, "CANCEL")) {
                                                    wxString ignored;
                                                    ff.local_control("stateCtrl_cmd", R"({"action":"setClearPlatform"})", ignored);
                                                }
                                            }
                                            const bool ok = ff.start_stored_file(file, level, msg);
                                            response = json_response(ok ? 200 : 502, json{{"ok", ok}, {"cmd", cmd}, {"file", file}, {"level", level},
                                                                                         {"via", "local_api"}, {"error", ok ? std::string() : utf8_of(msg)}});
                                        } else if (level) {
                                            response = json_response(409, json{{"ok", false}, {"need_check_code", true},
                                                {"error", "Bed levelling before print needs the printer's serial number and check code "
                                                          "(Printer settings > Connection > Serial Number and API Key / Password)"}});
                                        } else {
                                            // FlashPrint: M23 alone selects and starts (no M24).
                                            const auto raw = controlled_cmd(host, port, "~M23 " + path + "\r\n", false, 6000, 2);
                                            reply_ok(raw, json{{"file", path}, {"via", "console"}});
                                        }
                                    } else if (cmd == "filtration") {
                                        // 5M Pro air filtration fans: circulateCtl_cmd {internal, external: open|close}.
                                        if (const HostCreds c = creds(); !c.local_api()) {
                                            response = json_response(409, json{{"ok", false}, {"need_check_code", true},
                                                {"error", "Filtration needs the printer's serial number and check code "
                                                          "(Printer settings > Connection > Serial Number and API Key / Password)"}});
                                        } else if (mode != "off" && mode != "internal" && mode != "external") {
                                            response = json_response(400, json{{"ok", false}, {"error", "mode must be off, internal or external"}});
                                        } else {
                                            DynamicPrintConfig cfg = host_config(c);
                                            Flashforge         ff(&cfg);
                                            wxString           msg;
                                            const json args = {{"internal", mode == "internal" ? "open" : "close"},
                                                               {"external", mode == "external" ? "open" : "close"}};
                                            const bool ok = ff.local_control("circulateCtl_cmd", args.dump(), msg);
                                            {
                                                auto &am = alert_monitor();
                                                std::lock_guard<std::mutex> lock(am.mutex);
                                                am.detail_polled = 0; // read the fan state back on the next tick
                                            }
                                            response = json_response(ok ? 200 : 502, json{{"ok", ok}, {"cmd", cmd}, {"mode", mode}, {"via", "local_api"},
                                                                                         {"error", ok ? std::string() : utf8_of(msg)}});
                                        }
                                    } else if (cmd == "delete") {
                                        const auto path = start_path_for(file);
                                        if (path.empty()) {
                                            response = json_response(400, json{{"ok", false}, {"error", "delete requires file"}});
                                        } else {
                                            const auto raw = controlled_cmd(host, port, "~M30 " + path + "\r\n", false, 6000, 2);
                                            {
                                                auto &tc = thumb_cache();
                                                std::lock_guard<std::mutex> tl(tc.mutex);
                                                tc.items.erase(preview_path_for(file));
                                            }
                                            reply_ok(raw, json{{"file", path}});
                                        }
                                    } else if (cmd == "set_nozzle") {
                                        if (!have_value) {
                                            response = http_response(400, "Bad Request", "application/json; charset=utf-8",
                                                                     json({{"ok", false}, {"error", "set_nozzle requires temp"}}).dump(2));
                                        } else {
                                            value = std::clamp(value, 0, 300);
                                            const auto raw = controlled_cmd(
                                                host, port, (boost::format("~M104 S%1% T0\r\n") % value).str());
                                            reply_ok(raw, json{{"temp", value}});
                                        }
                                    } else if (cmd == "set_bed") {
                                        if (!have_value) {
                                            response = http_response(400, "Bad Request", "application/json; charset=utf-8",
                                                                     json({{"ok", false}, {"error", "set_bed requires temp"}}).dump(2));
                                        } else {
                                            value = std::clamp(value, 0, 120);
                                            const auto raw = controlled_cmd(
                                                host, port, (boost::format("~M140 S%1%\r\n") % value).str());
                                            reply_ok(raw, json{{"temp", value}});
                                        }
                                    } else if (cmd == "set_speed") {
                                        // FlashPrint print speed: ~M663 S<percent> (100 = 100%).
                                        if (!have_value) {
                                            response = http_response(400, "Bad Request", "application/json; charset=utf-8",
                                                                     json({{"ok", false}, {"error", "set_speed requires percent"}}).dump(2));
                                        } else {
                                            value = std::clamp(value, 10, 200);
                                            const auto raw = controlled_cmd(
                                                host, port, (boost::format("~M663 S%1%\r\n") % value).str());
                                            reply_ok(raw, json{{"percent", value}});
                                        }
                                    } else {
                                        const char *gcode = nullptr;
                                        if (cmd == "pause")
                                            gcode = kPauseCmd;
                                        else if (cmd == "resume")
                                            gcode = kResumeCmd;
                                        else if (cmd == "stop")
                                            gcode = kStopCmd;
                                        else if (cmd == "led_on")
                                            gcode = kLedOnCmd;
                                        else if (cmd == "led_off")
                                            gcode = kLedOffCmd;
                                        if (cmd == "pause") {
                                            auto &am = alert_monitor();
                                            std::lock_guard<std::mutex> lock(am.mutex);
                                            am.pause_requested = epoch_now();
                                        }
                                        const char *job_action = cmd == "pause" ? "pause" : cmd == "resume" ? "continue" : cmd == "stop" ? "cancel" : nullptr;
                                        if (const HostCreds c = creds(); job_action && c.local_api()) {
                                            // Documented 5M job control (the console verbs were captured on an AD3).
                                            DynamicPrintConfig cfg = host_config(c);
                                            Flashforge         ff(&cfg);
                                            wxString           msg;
                                            const bool ok = ff.local_control("jobCtl_cmd", json{{"jobID", ""}, {"action", job_action}}.dump(), msg);
                                            response = json_response(ok ? 200 : 502, json{{"ok", ok}, {"cmd", cmd}, {"via", "local_api"},
                                                                                         {"error", ok ? std::string() : utf8_of(msg)}});
                                        } else if (!gcode) {
                                            response = http_response(400, "Bad Request", "application/json; charset=utf-8",
                                                                     json({{"ok", false}, {"error", "unknown cmd: " + cmd}}).dump(2));
                                        } else {
                                            const auto raw = controlled_cmd(host, port, gcode);
                                            reply_ok(raw);
                                        }
                                    }
                                } catch (const PrinterBusy &) {
                                    response = http_response(503, "Service Unavailable", "application/json; charset=utf-8",
                                                             busy_json().dump(2));
                                } catch (const std::exception &ex) {
                                    json err = {{"ok", false}, {"error", ex.what()}};
                                    response = http_response(502, "Bad Gateway", "application/json; charset=utf-8", err.dump(2));
                                }
                            } else if (boost::algorithm::starts_with(route, "/api/")) {
                                json payload = json::object();
                                try {
                                    if (route == "/api/busy") {
                                        payload = {
                                            {"ok", true},
                                            {"busy", printer_host_busy_flag().load(std::memory_order_acquire)}
                                        };
                                    } else if (route == "/api/health" || route == "/api/config") {
                                        payload = {
                                            {"ok", true},
                                            {"host", host},
                                            {"port", std::stoi(port)},
                                            {"busy", printer_host_busy_flag().load(std::memory_order_acquire)},
                                            {"camera_url", "http://" + host + ":8080/?action=stream"},
                                            // AD3 M30 acknowledges but does not delete; keep UI honest.
                                            {"delete_supported", false},
                                            // Never the codes themselves: only whether they are set.
                                            {"local_api", creds().local_api()},
                                            {"serial_set", !creds().serial.empty()}
                                        };
                                    } else if (route == "/api/alert") {
                                        payload       = alert_json();
                                        payload["ok"] = true;
                                    } else if (route == "/api/files") {
                                        // List is large and slow — only on demand, never in the poll loop.
                                        const auto raw = controlled_cmd(host, port, kFilesCmd, false, 12000, 2, 2000);
                                        payload = {{"ok", true}, {"files", parse_files(raw)}};
                                    } else if (route == "/api/thumbnail") {
                                        std::string file = url_decode(query_param(target, "file"));
                                        if (file.empty()) {
                                            auto status = parse_status(controlled_cmd(host, port, kStatusCmd));
                                            if (status.contains("CurrentFile"))
                                                file = status["CurrentFile"].get<std::string>();
                                        }
                                        boost::algorithm::trim(file);
                                        if (file.empty() || boost::algorithm::iequals(file, "ok")) {
                                            response = http_response(404, "Not Found", "application/json; charset=utf-8",
                                                                     "{\"ok\":false,\"error\":\"no current file\"}");
                                        } else {
                                            const auto path = preview_path_for(file);
                                            std::string bytes, ctype;
                                            {
                                                auto &tc = thumb_cache();
                                                std::lock_guard<std::mutex> tl(tc.mutex);
                                                if (auto it = tc.items.find(path); it != tc.items.end()) {
                                                    bytes = it->second.first;
                                                    ctype = it->second.second;
                                                }
                                            }
                                            bool have = !bytes.empty();
                                            if (!have) {
                                                const auto raw = controlled_cmd(host, port, "~M662 " + path + "\r\n", true, 8000);
                                                have = extract_preview(raw, bytes, ctype);
                                                if (have) {
                                                    auto &tc = thumb_cache();
                                                    std::lock_guard<std::mutex> tl(tc.mutex);
                                                    if (tc.items.size() > 400)
                                                        tc.items.clear();
                                                    tc.items[path] = {bytes, ctype};
                                                }
                                            }
                                            if (!have) {
                                                response = http_response(404, "Not Found", "application/json; charset=utf-8",
                                                                         "{\"ok\":false,\"error\":\"no preview\"}");
                                            } else {
                                                response = http_response(200, "OK", ctype, bytes);
                                            }
                                        }
                                    } else if (route == "/api/snapshot") {
                                        // Fast path: upload holds PrinterIoLock — don't stall the WebView.
                                        if (printer_host_busy_flag().load(std::memory_order_acquire)) {
                                            payload = busy_json();
                                            payload["ok"] = true; // bridge is fine; host is just locked
                                            payload["host"] = host;
                                            payload["port"] = std::stoi(port);
                                        } else {
                                        // FlashPrint polls M119 + M105 + M27 on one long-lived session.
                                        // We open one short session per snapshot; skip M27 when idle to
                                        // cut console traffic (M601/M602 each poll is already heavier).
                                        payload = with_control(host, port, [&](PrinterSession &session) {
                                            json status   = parse_status(session.exchange(kStatusCmd));
                                            json temp     = parse_temp(session.exchange(kTempCmd));
                                            json progress = json::object();
                                            if (machine_is_printing(status))
                                                progress = parse_progress(session.exchange(kProgressCmd));
                                            remember_status(status, progress);
                                            return json{
                                                {"host", host},
                                                {"port", std::stoi(port)},
                                                {"ok", true},
                                                {"status", std::move(status)},
                                                {"temp", std::move(temp)},
                                                {"progress", std::move(progress)},
                                                {"job", FlashforgeMedia::PrintLog::instance().job_json()},
                                                {"alerts", alert_json()}};
                                        }, /*connect_attempts=*/1);
                                        }
                                    } else if (route == "/api/refresh") {
                                        if (printer_host_busy_flag().load(std::memory_order_acquire)) {
                                            payload = busy_json();
                                            payload["ok"] = true;
                                            payload["host"] = host;
                                            payload["port"] = std::stoi(port);
                                        } else {
                                        payload = with_control(host, port, [&](PrinterSession &session) {
                                            json info     = parse_info(session.exchange(kInfoCmd));
                                            {
                                                auto &c = status_cache();
                                                std::lock_guard<std::mutex> lock(c.mutex);
                                                c.printer = info.value("Name", std::string());
                                            }
                                            json status   = parse_status(session.exchange(kStatusCmd));
                                            json temp     = parse_temp(session.exchange(kTempCmd));
                                            json progress = json::object();
                                            if (machine_is_printing(status))
                                                progress = parse_progress(session.exchange(kProgressCmd));
                                            remember_status(status, progress);
                                            return json{
                                                {"host", host},
                                                {"port", std::stoi(port)},
                                                {"ok", true},
                                                {"info", info},
                                                {"status", std::move(status)},
                                                {"temp", std::move(temp)},
                                                {"progress", std::move(progress)},
                                                {"job", FlashforgeMedia::PrintLog::instance().job_json()},
                                                {"alerts", alert_json()}};
                                        }, /*connect_attempts=*/1);
                                        // Camera URL is static; the UI opens the MJPEG stream only on demand.
                                        payload["camera"] = {
                                            {"available", true},
                                            {"url", "http://" + host + ":8080/?action=stream"}
                                        };
                                        }
                                    } else {
                                        response = http_response(404, "Not Found", "application/json", "{\"ok\":false}");
                                    }
                                    if (response.empty()) {
                                        const int code = payload.value("busy", false) ? 503 : 200;
                                        response = http_response(code, code == 503 ? "Service Unavailable" : "OK",
                                                                 "application/json; charset=utf-8", payload.dump(2));
                                    }
                                } catch (const PrinterBusy &) {
                                    response = http_response(503, "Service Unavailable", "application/json; charset=utf-8",
                                                             busy_json().dump(2));
                                } catch (const std::exception &ex) {
                                    json err = {{"ok", false}, {"error", ex.what()}};
                                    response = http_response(502, "Bad Gateway", "application/json; charset=utf-8", err.dump(2));
                                }
                            } else {
                                response = http_response(404, "Not Found", "text/plain", "Not found");
                            }

                            boost::asio::write(sock, boost::asio::buffer(response));
                        } catch (const std::exception &ex) {
                            BOOST_LOG_TRIVIAL(debug) << "FlashforgeDeviceServer request error: " << ex.what();
                        }
                        boost::system::error_code ignored;
                        sock.close(ignored);
                    }).detach();
                }
                if (m_running)
                    (*do_accept)();
            });
        };
        (*do_accept)();
        while (m_running) {
            m_impl->io.run_for(std::chrono::milliseconds(200));
            if (m_impl->io.stopped())
                m_impl->io.restart();
        }
    });

    // Timelapse: one frame per layer while printing, also when the Device tab is closed.
    m_worker = std::thread([this] {
        while (m_running) {
            for (int i = 0; i < 20 && m_running; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (!m_running)
                break;
            try {
                timelapse_tick();
            } catch (const std::exception &ex) {
                BOOST_LOG_TRIVIAL(debug) << "[Flashforge timelapse] " << ex.what();
            }
        }
    });

    BOOST_LOG_TRIVIAL(info) << "FlashforgeDeviceServer listening on 127.0.0.1:" << m_port.load();
    return true;
}

void FlashforgeDeviceServer::timelapse_tick()
{
    using namespace FlashforgeMedia;
    const Settings settings = load_settings();
    auto          &tl       = Timelapse::instance();
    auto          &rec      = Recorder::instance();
    // Always keep the print log's clock running; poll ourselves only when the Device tab is not.

    std::string host, port;
    HostCreds   creds;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        host  = m_printer_host;
        port  = m_console_port;
        creds = HostCreds{m_printer_host, m_printer_model, m_serial_number, m_check_code};
    }
    if (host.empty())
        return;
    {
        auto &am = alert_monitor();
        std::lock_guard<std::mutex> lock(am.mutex);
        am.stall_min = settings.alert_stall_min;
    }
    // Printer error codes (E0018 = filament runout) are only in the local API's /detail.
    poll_detail(creds, epoch_now());

    json status, progress;
    bool fresh = false;
    {
        auto &c = status_cache();
        std::lock_guard<std::mutex> lock(c.mutex);
        // Timelapse/auto-record need every layer (6 s); the print log alone is fine at 10 s.
        const bool media = settings.timelapse || settings.auto_record || tl.status().value("active", false) ||
                           (rec.active() && rec.automatic());
        fresh = c.when.time_since_epoch().count() != 0 &&
                std::chrono::steady_clock::now() - c.when < std::chrono::seconds(media ? 6 : 10);
        status   = c.status;
        progress = c.progress;
    }
    if (!fresh) {
        // Nobody polled recently (Device tab closed): poll status + layer ourselves, never waiting long.
        try {
            with_control(host, port, [&](PrinterSession &session) {
                status   = parse_status(session.exchange(kStatusCmd));
                progress = json::object();
                if (machine_is_printing(status))
                    progress = parse_progress(session.exchange(kProgressCmd));
                return 0;
            }, 1, 500);
            remember_status(status, progress);
        } catch (const std::exception &) {
            // Console unreachable: still report a /detail error code.
            const auto hold = alert_hold(epoch_now());
            notify_alert(settings);
            rec.set_hold(hold.first > 0, hold_reason_text(hold.second));
            return;
        }
    }
    // Re-evaluate every tick: the no-progress alert depends on time passing.
    const auto hold = alert_hold(epoch_now());
    notify_alert(settings);
    // Runout / error / pause / no progress: recording and timelapse stop taking frames and carry on
    // in the same files by themselves once the print moves again (e.g. after a filament reload).
    const bool        held      = hold.first > 0;
    const std::string hold_text = held ? hold_reason_text(hold.second) : std::string();
    rec.set_hold(held, hold_text);
    CameraHub::instance().set_host(host);
    const std::string machine = status.value("MachineStatus", std::string());
    const std::string file    = status.value("CurrentFile", std::string());
    const std::string printer = cached_printer_name();
    tl.update(machine, file, progress.value("Layer", 0), progress.value("LayerTotal", 0), settings, printer, held, hold_text);

    // Auto-record: whole print, from the first printing poll until the job leaves BUILDING/PAUSED.
    const bool in_job = machine_is_printing(status) && !boost::algorithm::icontains(machine, "COMPLETE");
    if (settings.auto_record && in_job && !rec.active()) {
        std::string out, err;
        if (!rec.start(settings, expand_name(settings, "print", file, printer), true, out, err))
            BOOST_LOG_TRIVIAL(warning) << "[Flashforge camera] auto-record: " << err;
    } else if (rec.active() && rec.automatic() && (!in_job || !settings.auto_record)) {
        std::string out, err;
        rec.stop(out, err);
    }
}

std::string FlashforgeDeviceServer::ensure_url_for_host(const std::string &printer_host, const std::string &console_port,
                                                        const std::string &printer_model, const std::string &serial_number,
                                                        const std::string &check_code)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_printer_host = printer_host;
    m_console_port = console_port.empty() ? "8899" : console_port;
    if (!printer_model.empty())
        m_printer_model = printer_model;
    m_serial_number = serial_number;
    m_check_code    = check_code;
    FlashforgeMedia::CameraHub::instance().set_host(printer_host);
    if (!start_locked())
        return {};
    // orca_theme=1: PrinterWebView injects the app theme (colours, font, dark/light) into this page.
    return "http://127.0.0.1:" + std::to_string(m_port.load()) + "/?host=" + printer_host + "&orca_theme=1";
}

} // namespace Slic3r
