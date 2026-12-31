#include "AsyncWebsocket.hpp"

#include "Http.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/asio/ssl/verify_mode.hpp>

#include <memory>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream_base.hpp>
#include <openssl/ssl.h>
#include <openssl/tls1.h>

#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace Slic3r {

std::unique_ptr<boost::asio::ssl::context> make_tls_context(const TlsTrust& trust)
{
    auto context = std::make_unique<boost::asio::ssl::context>(boost::asio::ssl::context::tls_client);
    if (trust.use_system_roots) {
        context->set_default_verify_paths();
        Http::add_platform_root_certificates(context->native_handle());
        context->set_verify_mode(boost::asio::ssl::verify_peer);
    } else if (!trust.ca_file.empty()) {
        context->load_verify_file(trust.ca_file);
        context->set_verify_mode(boost::asio::ssl::verify_peer);
    } else {
        context->set_verify_mode(boost::asio::ssl::verify_none);
    }
    return context;
}

void prepare_tls_stream(boost::beast::ssl_stream<boost::beast::tcp_stream>& stream, const std::string& host, bool verify)
{
    // Server name indication carries a host name only, never an address
    boost::beast::error_code not_address;
    boost::asio::ip::make_address(host, not_address);
    if (not_address && !SSL_set_tlsext_host_name(stream.native_handle(), host.c_str())) {
        throw std::runtime_error("WSS: failed to set TLS server name");
    }
    if (verify) {
        stream.set_verify_callback(boost::asio::ssl::host_name_verification(host));
    }
}

AsyncWebsocket::AsyncWebsocket(boost::asio::io_context& ioc, bool secure, std::string api_key, TlsTrust trust)
    : m_secure(secure), m_verify(trust.verifies()), m_api_key(std::move(api_key))
{
    if (m_secure) {
        // Build the TLS context only when needed, so plaintext connections do not initialize OpenSSL.
        m_ssl_context = make_tls_context(trust);
        m_websocket   = std::make_unique<SecureWebsocket>(ioc, *m_ssl_context);
    } else {
        m_websocket = std::make_unique<PlainWebsocket>(boost::beast::tcp_stream{ioc});
    }
}

void AsyncWebsocket::async_connect(const boost::asio::ip::tcp::endpoint& endpoint, DoneFn handler)
{
    lowest_layer().async_connect(endpoint, std::move(handler));
}

void AsyncWebsocket::async_tls_handshake(const std::string& host, DoneFn handler)
{
    if (!m_secure) {
        handler(boost::beast::error_code{});
        return;
    }
    auto& stream = std::get<SecurePtr>(m_websocket)->next_layer();
    prepare_tls_stream(stream, host, m_verify);
    stream.async_handshake(boost::asio::ssl::stream_base::client, std::move(handler));
}

void AsyncWebsocket::control_callback(ControlFn fn)
{
    std::visit([&](auto& ws) { ws->control_callback(std::move(fn)); }, m_websocket);
}

void AsyncWebsocket::async_handshake(const std::string& host, const std::string& target, DoneFn handler)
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
            ws->async_handshake(host, target, std::move(handler));
        },
        m_websocket);
}

void AsyncWebsocket::async_write(const std::string& body, TransferFn handler)
{
    std::visit([&](auto& ws) { ws->async_write(boost::asio::buffer(body), std::move(handler)); }, m_websocket);
}

void AsyncWebsocket::async_read(boost::beast::flat_buffer& buffer, TransferFn handler)
{
    std::visit([&](auto& ws) { ws->async_read(buffer, std::move(handler)); }, m_websocket);
}

void AsyncWebsocket::async_close(boost::beast::websocket::close_code code, DoneFn handler)
{
    std::visit([&](auto& ws) { ws->async_close(code, std::move(handler)); }, m_websocket);
}

} // namespace Slic3r
