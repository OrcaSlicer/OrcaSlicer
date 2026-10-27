#include "TabletPaintServer.hpp"
#include "libslic3r/TabletPaint.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <random>
#include <stdexcept>
#include <utility>

namespace Slic3r {
TabletPaintSession::TabletPaintSession(std::string token, std::string host, std::string scene,
                                     std::map<std::string, std::string> assets)
    : m_prefix("/" + token + "/"), m_host(std::move(host)), m_scene(std::move(scene)),
      m_assets(std::move(assets)), m_deadline(std::chrono::steady_clock::now() + std::chrono::hours(2)) {}

bool TabletPaintSession::expired() const { return std::chrono::steady_clock::now() >= m_deadline; }
TabletPaintResponse TabletPaintSession::request(const std::string& method, const std::string& path,
    const std::string& host, const std::string& origin, const std::string& content_type, const std::string& body)
{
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
        if (it != m_assets.end()) return {200, route.empty() || route == "index.html" ? "text/html; charset=utf-8" :
            route == "style.css" ? "text/css" : "text/javascript", it->second};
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
std::string TabletPaintSession::take_pending() { return std::exchange(m_pending, {}); }
void TabletPaintSession::finish(bool success, const std::string& message)
{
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
                self->response.set("Content-Security-Policy", "default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; object-src 'none'; frame-ancestors 'none'; base-uri 'none'");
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
        // Destroy queued handlers while Connection::owner is still alive.
        io.stop();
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
    m_impl = std::move(impl);
    return "http://" + host + "/" + token + "/";
}
void TabletPaintServer::poll()
{
    if (!m_impl) return;
    if (m_impl->session->expired()) {
        beast::error_code ignored; m_impl->acceptor.close(ignored);
    }
    m_impl->io.restart();
    for (int i = 0; i < 8 && m_impl->io.poll_one(); ++i) {}
}
TabletPaintSession* TabletPaintServer::session() { return m_impl ? m_impl->session.get() : nullptr; }
} // namespace Slic3r
