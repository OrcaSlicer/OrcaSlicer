#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/core/string_type.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/beast/websocket/stream_base.hpp>

#include <chrono>
#include <cstddef>
#include <functional>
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
// any step. Handlers are std::functions so that the operations are compiled once, in the .cpp:
// a template would compile Beast's websocket code again for every handler.
class AsyncWebsocket
{
public:
    using PlainWebsocket  = boost::beast::websocket::stream<boost::beast::tcp_stream>;
    using SecureWebsocket = boost::beast::websocket::stream<boost::beast::ssl_stream<boost::beast::tcp_stream>>;
    using PlainPtr        = std::unique_ptr<PlainWebsocket>;
    using SecurePtr       = std::unique_ptr<SecureWebsocket>;

    using DoneFn     = std::function<void(boost::beast::error_code)>;
    using TransferFn = std::function<void(boost::beast::error_code, std::size_t)>;
    using ControlFn  = std::function<void(boost::beast::websocket::frame_type, boost::beast::string_view)>;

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

    void async_connect(const boost::asio::ip::tcp::endpoint& endpoint, DoneFn handler);

    void async_tls_handshake(const std::string& host, DoneFn handler);

    void set_timeout(const boost::beast::websocket::stream_base::timeout& timeouts)
    {
        std::visit([&](auto& ws) { ws->set_option(timeouts); }, m_websocket);
    }

    void control_callback(ControlFn fn);

    void async_handshake(const std::string& host, const std::string& target, DoneFn handler);

    void text(bool enabled)
    {
        std::visit([&](auto& ws) { ws->text(enabled); }, m_websocket);
    }

    // body must stay alive until the handler runs.
    void async_write(const std::string& body, TransferFn handler);

    void async_read(boost::beast::flat_buffer& buffer, TransferFn handler);

    void async_close(boost::beast::websocket::close_code code, DoneFn handler);

private:
    bool                                       m_secure;
    bool                                       m_verify;
    std::string                                m_api_key;
    std::unique_ptr<boost::asio::ssl::context> m_ssl_context; // before the websocket, which refers to it
    std::variant<PlainPtr, SecurePtr>          m_websocket;
};

} // namespace Slic3r
