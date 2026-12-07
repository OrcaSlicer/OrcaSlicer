#include "AsyncWebsocket.hpp"

#include "Http.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/verify_mode.hpp>

#include <memory>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/core/error.hpp>
#include <openssl/ssl.h>
#include <openssl/tls1.h>

#include <stdexcept>
#include <utility>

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

} // namespace Slic3r
