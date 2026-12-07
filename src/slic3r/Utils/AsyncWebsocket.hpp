#pragma once

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/beast/websocket/stream_base.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <variant>

namespace Slic3r {

// How a TLS client checks the server's certificate.
struct TlsTrust
{
    // Against the system's and the platform's root certificates, as for a public service.
    static TlsTrust system_roots() { return {true, {}}; }
    // Against this CA file only or, without one, not at all, so a printer's self-signed certificate
    // works, as the printer agents' HTTP requests accept it.
    static TlsTrust ca_file_or_none(std::string ca_file) { return {false, std::move(ca_file)}; }

    bool verifies() const { return use_system_roots || !ca_file.empty(); }

    bool        use_system_roots = false;
    std::string ca_file;
};

// A TLS client context that checks the server's certificate as trust says.
std::unique_ptr<boost::asio::ssl::context> make_tls_context(const TlsTrust& trust);

// Sends the host name for SNI and, when the certificate is verified, requires the leaf certificate
// to match the requested host, not just to chain to a trusted root.
void prepare_tls_stream(boost::beast::ssl_stream<boost::beast::tcp_stream>& stream, const std::string& host, bool verify);

// Asynchronous websocket over either plain TCP or TLS, decided once from the endpoint. Every
// operation is asynchronous, so a deadline set with expires_after(), or close_socket(), ends it at
// any step.
class AsyncWebsocket
{
public:
    using PlainWebsocket  = boost::beast::websocket::stream<boost::beast::tcp_stream>;
    using SecureWebsocket = boost::beast::websocket::stream<boost::beast::ssl_stream<boost::beast::tcp_stream>>;
    using PlainPtr        = std::unique_ptr<PlainWebsocket>;
    using SecurePtr       = std::unique_ptr<SecureWebsocket>;

    // api_key, when set, goes in the upgrade request's X-Api-Key header.
    AsyncWebsocket(boost::asio::io_context& ioc, bool secure, std::string api_key, TlsTrust trust);

    bool is_open() const { return std::visit([](const auto& ws) { return ws->is_open(); }, m_websocket); }

    boost::beast::tcp_stream& lowest_layer()
    {
        return std::visit([](auto& ws) -> boost::beast::tcp_stream& { return boost::beast::get_lowest_layer(*ws); }, m_websocket);
    }

    void expires_after(std::chrono::milliseconds timeout) { lowest_layer().expires_after(timeout); }
    void expires_never() { lowest_layer().expires_never(); }

    void close_socket()
    {
        boost::beast::error_code ignored;
        lowest_layer().socket().close(ignored);
    }

    template<class Handler>
    void async_connect(const boost::asio::ip::tcp::endpoint& endpoint, Handler&& handler)
    {
        lowest_layer().async_connect(endpoint, std::forward<Handler>(handler));
    }

    template<class Handler>
    void async_tls_handshake(const std::string& host, Handler&& handler)
    {
        if (!m_secure) {
            handler(boost::beast::error_code{});
            return;
        }
        auto& stream = std::get<SecurePtr>(m_websocket)->next_layer();
        prepare_tls_stream(stream, host, m_verify);
        stream.async_handshake(boost::asio::ssl::stream_base::client, std::forward<Handler>(handler));
    }

    void set_timeout(const boost::beast::websocket::stream_base::timeout& timeouts)
    {
        std::visit([&](auto& ws) { ws->set_option(timeouts); }, m_websocket);
    }

    template<class Fn>
    void control_callback(Fn&& fn)
    {
        std::visit([&](auto& ws) { ws->control_callback(std::forward<Fn>(fn)); }, m_websocket);
    }

    template<class Handler>
    void async_handshake(const std::string& host, const std::string& target, Handler&& handler)
    {
        std::visit(
            [&](auto& ws) {
                ws->set_option(boost::beast::websocket::stream_base::decorator(
                    [api_key = m_api_key](boost::beast::websocket::request_type& req) {
                        req.set(boost::beast::http::field::user_agent, "OrcaSlicer");
                        if (!api_key.empty()) {
                            req.set("X-Api-Key", api_key);
                        }
                    }));
                ws->async_handshake(host, target, std::forward<Handler>(handler));
            },
            m_websocket);
    }

    void text(bool enabled)
    {
        std::visit([&](auto& ws) { ws->text(enabled); }, m_websocket);
    }

    // body must stay alive until the handler runs.
    template<class Handler>
    void async_write(const std::string& body, Handler&& handler)
    {
        std::visit([&](auto& ws) { ws->async_write(boost::asio::buffer(body), std::forward<Handler>(handler)); }, m_websocket);
    }

    template<class Handler>
    void async_read(boost::beast::flat_buffer& buffer, Handler&& handler)
    {
        std::visit([&](auto& ws) { ws->async_read(buffer, std::forward<Handler>(handler)); }, m_websocket);
    }

    template<class Handler>
    void async_close(boost::beast::websocket::close_code code, Handler&& handler)
    {
        std::visit([&](auto& ws) { ws->async_close(code, std::forward<Handler>(handler)); }, m_websocket);
    }

private:
    bool                                       m_secure;
    bool                                       m_verify;
    std::string                                m_api_key;
    std::unique_ptr<boost::asio::ssl::context> m_ssl_context; // before the websocket, which refers to it
    std::variant<PlainPtr, SecurePtr>          m_websocket;
};

} // namespace Slic3r
