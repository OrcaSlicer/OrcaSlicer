#include "MoonrakerWebsocket.hpp"

#include "AsyncWebsocket.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket/error.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/beast/websocket/stream_base.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <variant>

namespace beast     = boost::beast;
namespace http      = beast::http;
namespace websocket = beast::websocket;
namespace net       = boost::asio;
using tcp           = net::ip::tcp;

namespace Slic3r {

struct MoonrakerWebsocket::Impl
{
    using PlainWebsocket  = websocket::stream<beast::tcp_stream>;
    using SecureWebsocket = websocket::stream<beast::ssl_stream<beast::tcp_stream>>;
    using PlainPtr        = std::unique_ptr<PlainWebsocket>;
    using SecurePtr       = std::unique_ptr<SecureWebsocket>;

    explicit Impl(bool secure, std::string api_key, std::string ca_file)
        : secure(secure), api_key(std::move(api_key)), ca_file(std::move(ca_file))
    {
        if (this->secure) {
            ssl_context = make_tls_context(TlsTrust::ca_file_or_none(this->ca_file));
            websocket   = std::make_unique<SecureWebsocket>(ioc, *ssl_context);
        } else {
            websocket = std::make_unique<PlainWebsocket>(beast::tcp_stream{ioc});
        }
    }

    bool                             secure;
    std::string                      api_key;
    std::string                      ca_file;
    net::io_context                  ioc;
    std::unique_ptr<net::ssl::context> ssl_context;
    std::variant<PlainPtr, SecurePtr> websocket;
};

MoonrakerWebsocket::MoonrakerWebsocket(bool secure, std::string api_key, std::string ca_file)
    : m_impl(std::make_unique<Impl>(secure, std::move(api_key), std::move(ca_file)))
{}

MoonrakerWebsocket::~MoonrakerWebsocket() = default;

void MoonrakerWebsocket::connect(const std::string& host, const std::string& port, std::chrono::seconds timeout)
{
    tcp::resolver resolver(m_impl->ioc);
    std::visit(
        [&](auto& websocket_ptr) {
            auto& stream = beast::get_lowest_layer(*websocket_ptr);
            stream.expires_after(timeout);
            stream.connect(resolver.resolve(host, port));
        },
        m_impl->websocket);
}

void MoonrakerWebsocket::tls_handshake(const std::string& host)
{
    if (!m_impl->secure) {
        return;
    }

    auto& websocket  = *std::get<Impl::SecurePtr>(m_impl->websocket);
    auto& tls_stream = websocket.next_layer();
    prepare_tls_stream(tls_stream, host, !m_impl->ca_file.empty());

    tls_stream.handshake(net::ssl::stream_base::client);
}

void MoonrakerWebsocket::handshake(const std::string& host, const std::string& target)
{
    std::visit(
        [&](auto& websocket_ptr) {
            websocket_ptr->set_option(websocket::stream_base::decorator([api_key = m_impl->api_key](websocket::request_type& req) {
                req.set(http::field::user_agent, "OrcaSlicer");
                if (!api_key.empty()) {
                    req.set("X-Api-Key", api_key);
                }
            }));
            websocket_ptr->handshake(host, target);
        },
        m_impl->websocket);
}

void MoonrakerWebsocket::text(bool enabled)
{
    std::visit([&](auto& websocket_ptr) { websocket_ptr->text(enabled); }, m_impl->websocket);
}

void MoonrakerWebsocket::write(const std::string& body)
{
    std::visit([&](auto& websocket_ptr) { websocket_ptr->write(net::buffer(body)); }, m_impl->websocket);
}

MoonrakerWebsocket::ReadResult MoonrakerWebsocket::read(std::string& payload, std::string& error_message)
{
    beast::flat_buffer buffer;
    beast::error_code  error;
    std::visit([&](auto& websocket_ptr) { websocket_ptr->read(buffer, error); }, m_impl->websocket);

    if (error == beast::error::timeout) {
        return ReadResult::timeout;
    }
    if (error == websocket::error::closed) {
        return ReadResult::closed;
    }
    if (error) {
        error_message = error.message();
        return ReadResult::error;
    }

    payload = beast::buffers_to_string(buffer.data());
    return ReadResult::message;
}

void MoonrakerWebsocket::close()
{
    beast::error_code error;
    std::visit([&](auto& websocket_ptr) { websocket_ptr->close(websocket::close_code::normal, error); }, m_impl->websocket);
}

void MoonrakerWebsocket::expires_after(std::chrono::seconds timeout)
{
    std::visit([&](auto& websocket_ptr) { beast::get_lowest_layer(*websocket_ptr).expires_after(timeout); }, m_impl->websocket);
}

void MoonrakerWebsocket::abort()
{
    std::visit(
        [](auto& websocket_ptr) {
            beast::error_code error;
            beast::get_lowest_layer(*websocket_ptr).socket().shutdown(tcp::socket::shutdown_both, error);
        },
        m_impl->websocket);
}

} // namespace Slic3r
