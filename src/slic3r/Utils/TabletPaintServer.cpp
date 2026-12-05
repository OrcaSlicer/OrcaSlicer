#include "TabletPaintServer.hpp"
#include "libslic3r/TabletPaint.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <thread>
#include <boost/asio/post.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>

namespace Slic3r {
std::map<std::string, std::string> load_tablet_paint_assets(const std::string& directory)
{
    namespace fs = std::filesystem;
    const auto root = fs::canonical(fs::u8path(directory));
    std::ifstream manifest(root / "assets.json", std::ios::binary);
    if (!manifest || fs::file_size(root / "assets.json") > 16384)
        throw std::runtime_error("The tablet editor is missing. Reinstall Porca to restore it.");
    const auto names = nlohmann::json::parse(manifest);
    if (!names.is_array() || names.empty() || names.size() > 128)
        throw std::runtime_error("The tablet editor has an invalid file list. Reinstall Porca to restore it.");
    size_t bytes = 0;
    std::map<std::string, std::string> assets;
    for (const auto& item : names) {
        const auto name = item.get<std::string>();
        const auto filename = name.substr(name.find_last_of('/') == std::string::npos ? 0 : name.find_last_of('/') + 1);
        if ((name != "index.html" && name != "compiled/" + filename) || filename.empty() ||
            filename == "." || filename == ".." || !std::all_of(filename.begin(), filename.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
            }))
            throw std::runtime_error("The tablet editor contains an invalid file name.");
        const auto path = fs::canonical(root / fs::u8path(name));
        const auto relative = path.lexically_relative(root);
        if (relative.empty() || *relative.begin() == ".." || !fs::is_regular_file(path))
            throw std::runtime_error("The tablet editor contains an invalid file path.");
        const auto size = fs::file_size(path);
        if (size > 8 * 1024 * 1024 || (bytes += size) > 32 * 1024 * 1024)
            throw std::runtime_error("The tablet editor files are too large.");
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("The tablet editor is missing. Reinstall Porca to restore it.");
        assets.emplace(name, std::string(std::istreambuf_iterator<char>(input), {}));
    }
    if (!assets.count("index.html") || !assets.count("compiled/editor.js") || !assets.count("compiled/editor.css"))
        throw std::runtime_error("The tablet editor is incomplete. Reinstall Porca to restore it.");
    return assets;
}

TabletPaintSession::TabletPaintSession(std::string token, std::string host, std::string scene,
                                     std::map<std::string, std::string> assets)
    : m_prefix("/" + token + "/"), m_host(std::move(host)), m_scene(std::move(scene)),
      m_assets(std::move(assets)), m_deadline(std::chrono::steady_clock::now() + std::chrono::hours(2)) {}

bool TabletPaintSession::expired() const { return std::chrono::steady_clock::now() >= m_deadline; }
TabletPaintResponse TabletPaintSession::request(const std::string& method, const std::string& path,
    const std::string& host, const std::string& origin, const std::string& content_type, const std::string& body)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto reply = [](unsigned status, const std::string& message) {
        return TabletPaintResponse{status, "application/json", nlohmann::json{{"message", message}}.dump()};
    };
    if (host != m_host || path.compare(0, m_prefix.size(), m_prefix) != 0)
        return reply(404, "This painting session is unavailable.");
    if (!origin.empty() && origin != "http://" + m_host) return reply(403, "Open the link from Porca.");
    if (expired()) return reply(410, "This session has ended. Open a new link in Porca.");
    const auto route = path.substr(m_prefix.size());
    if (method == "GET") {
        if (route == "scene") { m_connected = true; return {200, "application/json", m_scene}; }
        if (route == "status") return {200, "application/json", nlohmann::json{{"state", m_status}, {"message", m_message}}.dump()};
        auto it = m_assets.find(route.empty() ? "index.html" : route);
        if (it != m_assets.end()) {
            const auto dot = route.find_last_of('.');
            const auto extension = dot == std::string::npos ? std::string{} : route.substr(dot);
            const std::string type = route.empty() || extension == ".html" ? "text/html; charset=utf-8" :
                extension == ".css" ? "text/css" : extension == ".js" ? "text/javascript" :
                extension == ".woff2" ? "font/woff2" : extension == ".svg" ? "image/svg+xml" : "application/octet-stream";
            return {200, type, it->second};
        }
    } else if (method == "POST" && route == "apply") {
        if (origin != "http://" + m_host || content_type != "application/json")
            return reply(403, "Open the link from Porca.");
        if (body.empty() || body.size() > TabletPaint::max_body) return reply(413, "This painting is too large.");
        // One transaction per session. Retries cannot create a second undo entry or replace a queued Apply.
        if (m_status == "ready") { m_submission = body; m_pending = body; m_status = "applying"; }
        else if (body != m_submission) return reply(409, "An earlier painting was already submitted. Check Porca before starting a new session.");
        return {202, "application/json", nlohmann::json{{"state", m_status}, {"message", m_message}}.dump()};
    }
    return reply(404, "This painting session is unavailable.");
}
std::string TabletPaintSession::take_pending() { std::lock_guard<std::mutex> lock(m_mutex); return std::exchange(m_pending, {}); }
void TabletPaintSession::finish(bool success, const std::string& message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_status != "applying") return;
    m_status = success ? "applied" : "rejected";
    m_message = message;
}

namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = net::ip::tcp;
struct TabletPaintServer::Impl {
    net::io_context io;
    tcp::acceptor acceptor{io};
    std::unique_ptr<TabletPaintSession> session;
    unsigned address = 0, netmask = 0;
    std::shared_ptr<size_t> connections = std::make_shared<size_t>(0);
    std::thread worker;
    std::atomic<bool> failed{false};
    bool expiry_posted = false; // Accessed only by the UI thread.

    struct Connection : std::enable_shared_from_this<Connection> {
        Impl& owner;
        std::shared_ptr<size_t> count;
        beast::tcp_stream stream;
        beast::flat_buffer buffer{8192};
        http::request_parser<http::string_body> parser;
        http::response<http::string_body> response;
        Connection(Impl& owner, tcp::socket socket) : owner(owner), count(owner.connections), stream(std::move(socket)) { ++*count; }
        ~Connection() { --*count; }
        void read() {
            parser.body_limit(TabletPaint::max_body);
            parser.header_limit(8192);
            stream.expires_after(std::chrono::seconds(20));
            http::async_read(stream, buffer, parser, [self = shared_from_this()](beast::error_code ec, size_t) {
                if (ec) return;
                const auto& req = self->parser.get();
                auto result = self->owner.session->request(std::string(req.method_string()), std::string(req.target()),
                    std::string(req[http::field::host]), std::string(req[http::field::origin]),
                    std::string(req[http::field::content_type]), req.body());
                self->response = {http::status(result.status), 11};
                self->response.set(http::field::content_type, result.type);
                self->response.set(http::field::cache_control, "no-store");
                self->response.set("Referrer-Policy", "no-referrer");
                self->response.set("X-Content-Type-Options", "nosniff");
                self->response.set("Content-Security-Policy", "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self' 'unsafe-inline'; connect-src 'self' blob: data:; img-src 'self' blob: data:; worker-src 'self' blob:; object-src 'none'; frame-ancestors 'none'; base-uri 'none'");
                self->response.keep_alive(false);
                self->response.body() = std::move(result.body);
                self->response.prepare_payload();
                self->stream.expires_after(std::chrono::seconds(20));
                http::async_write(self->stream, self->response, [self](beast::error_code, size_t) {
                    beast::error_code ignored;
                    self->stream.socket().shutdown(tcp::socket::shutdown_both, ignored);
                });
            });
        }
    };
    void accept() {
        acceptor.async_accept([this](beast::error_code ec, tcp::socket socket) {
            if (!ec) {
                beast::error_code peer_error;
                auto peer = socket.remote_endpoint(peer_error);
                if (!peer_error && peer.address().is_v4() && *connections < 4 &&
                    (peer.address().to_v4().to_uint() & netmask) == (address & netmask))
                    std::make_shared<Connection>(*this, std::move(socket))->read();
            }
            if (acceptor.is_open() && !session->expired()) accept();
        });
    }
    ~Impl() {
        // Stop and join before releasing session state or owned sockets. Handlers
        // never touch wx; only the UI thread takes/finishes a paint transaction.
        io.stop();
        if (worker.joinable()) worker.join();
        beast::error_code ignored;
        acceptor.close(ignored);
    }
};
TabletPaintServer::TabletPaintServer() = default;
TabletPaintServer::~TabletPaintServer() = default;
std::string TabletPaintServer::start(unsigned address, unsigned netmask, std::string scene,
                                    std::map<std::string, std::string> assets)
{
    if (m_impl || netmask == 0) throw std::runtime_error("No local network is available.");
    auto impl = std::make_unique<Impl>();
    impl->address = address; impl->netmask = netmask;
    impl->acceptor.open(tcp::v4());
    impl->acceptor.bind({net::ip::address_v4(address), 0});
    impl->acceptor.listen(4);
    const std::string host = net::ip::address_v4(address).to_string() + ":" + std::to_string(impl->acceptor.local_endpoint().port());
    std::random_device random;
    std::string token;
    for (int i = 0; i < 4; ++i) {
        unsigned word = random();
        for (int n = 0; n < 8; ++n) { token += "0123456789abcdef"[word & 15]; word >>= 4; }
    }
    impl->session = std::make_unique<TabletPaintSession>(token, host, std::move(scene), std::move(assets));
    impl->accept();
    impl->worker = std::thread([state = impl.get()] {
        try { state->io.run(); }
        catch (...) { state->failed = true; }
    });
    m_impl = std::move(impl);
    return "http://" + host + "/" + token + "/";
}
void TabletPaintServer::poll()
{
    if (!m_impl) return;
    if (m_impl->failed) throw std::runtime_error("The painting connection stopped. Close this window and start a new session.");
    if (m_impl->session->expired() && !m_impl->expiry_posted) {
        m_impl->expiry_posted = true;
        net::post(m_impl->io, [state = m_impl.get()] {
            beast::error_code ignored;
            state->acceptor.close(ignored);
        });
    }
}
TabletPaintSession* TabletPaintServer::session() { return m_impl ? m_impl->session.get() : nullptr; }
} // namespace Slic3r
