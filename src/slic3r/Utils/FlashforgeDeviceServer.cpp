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
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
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
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "libslic3r/Utils.hpp"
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
constexpr const char *kHeadCmd     = "~M114\r\n";
constexpr const char *kPauseCmd    = "~M25\r\n";
constexpr const char *kResumeCmd   = "~M24\r\n";
constexpr const char *kStopCmd     = "~M26\r\n";

std::string tcp_exchange(const std::string &host, const std::string &port, const std::string &payload,
                         int timeout_ms = 4000, bool binary = false, std::size_t max_bytes = 200000)
{
    boost::asio::io_context io;
    tcp::resolver           resolver(io);
    tcp::socket             socket(io);
    auto endpoints = resolver.resolve(host, port);
    boost::asio::connect(socket, endpoints);
    socket.set_option(boost::asio::socket_base::linger(true, 0));

    boost::asio::write(socket, boost::asio::buffer(payload));

    std::string            result;
    std::array<char, 8192> buf{};
    const auto             deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    auto                   last_data = std::chrono::steady_clock::now();
    bool                   got_data  = false;
    while (std::chrono::steady_clock::now() < deadline && result.size() < max_bytes) {
        socket.non_blocking(true);
        boost::system::error_code ec;
        const std::size_t n = socket.read_some(boost::asio::buffer(buf), ec);
        if (ec == boost::asio::error::would_block) {
            if (binary && got_data &&
                std::chrono::steady_clock::now() - last_data > std::chrono::milliseconds(400))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (ec || n == 0)
            break;
        result.append(buf.data(), n);
        got_data  = true;
        last_data = std::chrono::steady_clock::now();
        if (!binary && (boost::algorithm::icontains(result, "ok") || result.size() > 4096))
            break;
    }
    boost::system::error_code ignored;
    socket.close(ignored);
    return result;
}

std::string controlled_cmd(const std::string &host, const std::string &port, const std::string &cmd,
                           bool binary = false, int timeout_ms = 4000)
{
    tcp_exchange(host, port, kControlCmd);
    std::string response = tcp_exchange(host, port, cmd, timeout_ms, binary);
    try {
        tcp_exchange(host, port, kReleaseCmd, 1500);
    } catch (...) {
    }
    return response;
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
    return out;
}

bool camera_open(const std::string &host, unsigned short port = 8080)
{
    try {
        boost::asio::io_context io;
        tcp::socket socket(io);
        tcp::resolver resolver(io);
        auto endpoints = resolver.resolve(host, std::to_string(port));
        boost::system::error_code ec;
        boost::asio::connect(socket, endpoints, ec);
        return !ec;
    } catch (...) {
        return false;
    }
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

FlashforgeDeviceServer::~FlashforgeDeviceServer()
{
    stop();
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
                            while (std::getline(is, header_line) && header_line != "\r" && !header_line.empty()) {
                                if (!header_line.empty() && header_line.back() == '\r')
                                    header_line.pop_back();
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

                            if (method == "OPTIONS") {
                                response = "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\n"
                                           "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                                           "Access-Control-Allow-Headers: Content-Type\r\nConnection: close\r\n\r\n";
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
                            } else if (method == "POST" && route == "/api/command") {
                                try {
                                    const auto body = read_request_body(is, request, sock, content_length);
                                    const auto req  = body.empty() ? json::object() : json::parse(body);
                                    const auto cmd  = boost::algorithm::to_lower_copy(req.value("cmd", std::string()));
                                    const char *gcode = nullptr;
                                    if (cmd == "pause")
                                        gcode = kPauseCmd;
                                    else if (cmd == "resume")
                                        gcode = kResumeCmd;
                                    else if (cmd == "stop")
                                        gcode = kStopCmd;
                                    if (!gcode) {
                                        response = http_response(400, "Bad Request", "application/json; charset=utf-8",
                                                                 json({{"ok", false}, {"error", "unknown cmd: " + cmd}}).dump(2));
                                    } else {
                                        const auto raw = controlled_cmd(host, port, gcode);
                                        response = http_response(200, "OK", "application/json; charset=utf-8",
                                                                 json({{"ok", boost::algorithm::icontains(raw, "ok")},
                                                                       {"cmd", cmd},
                                                                       {"response", raw}}).dump(2));
                                    }
                                } catch (const std::exception &ex) {
                                    json err = {{"ok", false}, {"error", ex.what()}};
                                    response = http_response(502, "Bad Gateway", "application/json; charset=utf-8", err.dump(2));
                                }
                            } else if (boost::algorithm::starts_with(route, "/api/")) {
                                json payload = json::object();
                                try {
                                    if (route == "/api/health" || route == "/api/config") {
                                        payload = {
                                            {"ok", true},
                                            {"host", host},
                                            {"port", std::stoi(port)},
                                            {"camera_url", "http://" + host + ":8080/?action=stream"},
                                            {"camera_available", camera_open(host)}
                                        };
                                    } else if (route == "/api/probe") {
                                        const auto raw = tcp_exchange(host, port, kControlCmd);
                                        payload = {
                                            {"ok", boost::algorithm::icontains(raw, "ok") || boost::algorithm::contains(raw, "Control Success")},
                                            {"response", raw}
                                        };
                                    } else if (route == "/api/info") {
                                        payload = parse_info(controlled_cmd(host, port, kInfoCmd));
                                    } else if (route == "/api/status") {
                                        payload = parse_status(controlled_cmd(host, port, kStatusCmd));
                                    } else if (route == "/api/temp") {
                                        payload = parse_temp(controlled_cmd(host, port, kTempCmd));
                                    } else if (route == "/api/progress") {
                                        payload = parse_progress(controlled_cmd(host, port, kProgressCmd));
                                    } else if (route == "/api/head") {
                                        const auto raw = controlled_cmd(host, port, kHeadCmd);
                                        payload = json::object();
                                        std::smatch m;
                                        for (const char *axis : {"X", "Y", "Z"}) {
                                            if (std::regex_search(raw, m, std::regex(std::string(axis) + R"(:(-?\d+(?:\.\d+)?))")) && m.size() > 1)
                                                payload[axis] = std::string(m[1]);
                                        }
                                    } else if (route == "/api/thumbnail") {
                                        std::string file = query_param(target, "file");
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
                                            const auto raw  = controlled_cmd(host, port, "~M662 " + path + "\r\n", true, 8000);
                                            std::string bytes, ctype;
                                            if (!extract_preview(raw, bytes, ctype)) {
                                                response = http_response(404, "Not Found", "application/json; charset=utf-8",
                                                                         "{\"ok\":false,\"error\":\"no preview\"}");
                                            } else {
                                                response = http_response(200, "OK", ctype, bytes);
                                            }
                                        }
                                    } else if (route == "/api/snapshot") {
                                        payload = {
                                            {"host", host},
                                            {"port", std::stoi(port)},
                                            {"ok", true},
                                            {"info", parse_info(controlled_cmd(host, port, kInfoCmd))},
                                            {"status", parse_status(controlled_cmd(host, port, kStatusCmd))},
                                            {"temp", parse_temp(controlled_cmd(host, port, kTempCmd))},
                                            {"progress", parse_progress(controlled_cmd(host, port, kProgressCmd))},
                                            {"camera", {
                                                {"available", camera_open(host)},
                                                {"url", "http://" + host + ":8080/?action=stream"}
                                            }}
                                        };
                                    } else {
                                        response = http_response(404, "Not Found", "application/json", "{\"ok\":false}");
                                    }
                                    if (response.empty())
                                        response = http_response(200, "OK", "application/json; charset=utf-8", payload.dump(2));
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

    BOOST_LOG_TRIVIAL(info) << "FlashforgeDeviceServer listening on 127.0.0.1:" << m_port.load();
    return true;
}

std::string FlashforgeDeviceServer::ensure_url_for_host(const std::string &printer_host, const std::string &console_port)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_printer_host = printer_host;
    m_console_port = console_port.empty() ? "8899" : console_port;
    if (!start_locked())
        return {};
    return "http://127.0.0.1:" + std::to_string(m_port.load()) + "/?host=" + printer_host;
}

} // namespace Slic3r
