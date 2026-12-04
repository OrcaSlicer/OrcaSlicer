#include "MoonrakerPrinterAgent.hpp"
#include "MoonrakerFilamentSources.hpp"
#include "AsioUtils.hpp"
#include "CrealityCfs.hpp"
#include "Http.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "../GUI/DeviceCore/DevStorage.h"
#include "../GUI/DeviceCore/DevFirmware.h"
#include "nlohmann/json.hpp"
#include <atomic>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/verify_mode.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/core/string_type.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/beast/websocket.hpp>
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
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cctype>
#include <ios>
#include <functional>
#include <exception>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <variant>
#include <string>
#include <string_view>
#include <mutex>
#include <sstream>
#include <regex>
#include <set>
#include <vector>

namespace {

namespace beast     = boost::beast;
namespace http      = beast::http;
namespace websocket = beast::websocket;
namespace net       = boost::asio;
using tcp           = net::ip::tcp;

// Moonraker's default ports. Plaintext is 7125; secure connections default to 7130
// (not 7125) so enabling TLS does not silently reuse the plaintext port. Overridable
// via the connection port, which flows through normalize_base_url().
constexpr const char* MOONRAKER_DEFAULT_PORT     = "7125";
constexpr const char* MOONRAKER_DEFAULT_TLS_PORT = "7130";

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

// TLS context shared by the synchronous and the asynchronous websocket. The printer's certificate is
// verified only against a CA file the user configured; without one the connection is accepted
// unverified, as the agent's HTTP requests are, so a printer's self-signed certificate works.
std::unique_ptr<net::ssl::context> make_tls_context(const std::string& ca_file)
{
    auto context = std::make_unique<net::ssl::context>(net::ssl::context::tls_client);
    if (ca_file.empty()) {
        context->set_verify_mode(net::ssl::verify_none);
    } else {
        context->load_verify_file(ca_file);
        context->set_verify_mode(net::ssl::verify_peer);
    }
    return context;
}

// Sends the host name for SNI and, when the certificate is verified, requires the leaf certificate
// to match the requested host, not just to chain to the configured CA.
void prepare_tls_stream(beast::ssl_stream<beast::tcp_stream>& stream, const std::string& host, bool verify)
{
    // Server name indication carries a host name only, never an address
    beast::error_code not_address;
    net::ip::make_address(host, not_address);
    if (not_address && !SSL_set_tlsext_host_name(stream.native_handle(), host.c_str())) {
        throw std::runtime_error("Moonraker WSS: failed to set TLS server name");
    }
    if (verify) {
        stream.set_verify_callback(net::ssl::host_name_verification(host));
    }
}

// Asynchronous websocket over either plain TCP or TLS, decided once from the endpoint. Every
// operation is asynchronous so run_until_done() can give it a deadline and abort it on stop.
class AsyncWebsocket
{
public:
    using PlainWebsocket  = websocket::stream<beast::tcp_stream>;
    using SecureWebsocket = websocket::stream<beast::ssl_stream<beast::tcp_stream>>;
    using PlainPtr        = std::unique_ptr<PlainWebsocket>;
    using SecurePtr       = std::unique_ptr<SecureWebsocket>;

    AsyncWebsocket(net::io_context& ioc, bool secure, std::string api_key, std::string ca_file)
        : m_secure(secure), m_verify(!ca_file.empty()), m_api_key(std::move(api_key))
    {
        if (m_secure) {
            // Build the TLS context lazily so plaintext connections do not initialize OpenSSL.
            m_ssl_context = make_tls_context(ca_file);
            m_websocket   = std::make_unique<SecureWebsocket>(ioc, *m_ssl_context);
        } else {
            m_websocket = std::make_unique<PlainWebsocket>(beast::tcp_stream{ioc});
        }
    }

    bool is_open() const { return std::visit([](const auto& ws) { return ws->is_open(); }, m_websocket); }

    beast::tcp_stream& lowest_layer()
    {
        return std::visit([](auto& ws) -> beast::tcp_stream& { return beast::get_lowest_layer(*ws); }, m_websocket);
    }

    void expires_after(std::chrono::milliseconds timeout) { lowest_layer().expires_after(timeout); }
    void expires_never() { lowest_layer().expires_never(); }

    void close_socket()
    {
        beast::error_code ignored;
        lowest_layer().socket().close(ignored);
    }

    template<class Handler>
    void async_connect(const tcp::endpoint& endpoint, Handler&& handler)
    {
        std::visit([&](auto& ws) { beast::get_lowest_layer(*ws).async_connect(endpoint, std::forward<Handler>(handler)); }, m_websocket);
    }

    template<class Handler>
    void async_tls_handshake(const std::string& host, Handler&& handler)
    {
        if (!m_secure) {
            handler(beast::error_code{});
            return;
        }
        auto& stream = std::get<SecurePtr>(m_websocket)->next_layer();
        prepare_tls_stream(stream, host, m_verify);
        stream.async_handshake(net::ssl::stream_base::client, std::forward<Handler>(handler));
    }

    void set_timeout(const websocket::stream_base::timeout& timeouts)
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
                ws->set_option(websocket::stream_base::decorator([api_key = m_api_key](websocket::request_type& req) {
                    req.set(http::field::user_agent, "OrcaSlicer");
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

    template<class Handler>
    void async_write(const std::string& body, Handler&& handler)
    {
        std::visit([&](auto& ws) { ws->async_write(net::buffer(body), std::forward<Handler>(handler)); }, m_websocket);
    }

    template<class Handler>
    void async_read(beast::flat_buffer& buffer, Handler&& handler)
    {
        std::visit([&](auto& ws) { ws->async_read(buffer, std::forward<Handler>(handler)); }, m_websocket);
    }

    template<class Handler>
    void async_close(websocket::close_code code, Handler&& handler)
    {
        std::visit([&](auto& ws) { ws->async_close(code, std::forward<Handler>(handler)); }, m_websocket);
    }

private:
    bool                               m_secure;
    bool                               m_verify;
    std::string                        m_api_key;
    std::unique_ptr<net::ssl::context> m_ssl_context;
    std::variant<PlainPtr, SecurePtr>  m_websocket;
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
            ssl_context = make_tls_context(this->ca_file);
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

const std::string MoonrakerPrinterAgent_VERSION = "1.0.0";

namespace {

// Applies the printer's advertised model to its MachineObject. Must run on the GUI thread. When
// the printer did not advertise a model, printer_type becomes unknown so no preset-derived id
// can be mistaken for an advertisement; the selected preset itself is never changed here.
void apply_printer_identity_to(MachineObject* obj, const std::string& advertised_model)
{
    if (!obj)
        return;

    const std::string model_id     = DevPrinterConfigUtil::resolve_printer_model_id(advertised_model);
    const bool        advertised   = !model_id.empty();
    const std::string printer_type = advertised ? model_id : std::string();

    if (obj->printer_type == printer_type && obj->printer_model_advertised == advertised)
        return;

    if (!advertised) {
        BOOST_LOG_TRIVIAL(warning) << "Moonraker printer identity: printer did not advertise a usable model, leaving the selected preset unchanged"
                                   << ", advertised_model=" << advertised_model
                                   << ", previous printer_type=" << obj->printer_type;
    }
    obj->printer_type             = printer_type;
    obj->printer_model_advertised = advertised;
}

// Looks the device up on the GUI thread, so a queued update for a device that has gone away is dropped.
void apply_printer_identity(const std::string& dev_id, const std::string& advertised_model)
{
    // This runs on the GUI thread. Refresh the registry there, so a worker-side report never
    // reads the preset bundle and a lazily loaded preset bundle is not missed forever.
    if (auto* preset_bundle = GUI::wxGetApp().preset_bundle)
        DevPrinterConfigUtil::set_installed_printer_models(*preset_bundle);

    auto* dev_manager = GUI::wxGetApp().getDeviceManager();
    if (!dev_manager)
        return;
    apply_printer_identity_to(dev_manager->get_my_machine(dev_id), advertised_model);
}

} // namespace

bool moonraker_is_light_name(const std::string& name)
{
    std::string lower_name = name;
    std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    size_t pos = lower_name.find("led");
    while (pos != std::string::npos) {
        const bool   at_start = pos == 0 || lower_name[pos - 1] == '_' || lower_name[pos - 1] == '-';
        const size_t end      = pos + 3;
        const bool   at_end   = end == lower_name.size() || lower_name[end] == '_' || lower_name[end] == '-';
        if (at_start && at_end) {
            return true;
        }
        pos = lower_name.find("led", pos + 1);
    }
    return lower_name.find("light") != std::string::npos;
}

int moonraker_light_name_direction(const std::string& name)
{
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    auto has_suffix = [&lower](const std::string& suffix) {
        return lower.size() >= suffix.size() &&
               lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0;
    };

    const bool off = has_suffix("_off") || has_suffix("_disable") || has_suffix("_stop") || has_suffix("_close");
    const bool on  = has_suffix("_on") || has_suffix("_enable") || has_suffix("_start") || has_suffix("_open");

    if (on && !off)
        return 1;
    if (off && !on)
        return -1;
    return 0;
}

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

    // Stop the producers before waiting on in-flight fetches.
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        ++connect_generation;
        ++*model_apply_generation;
    }
    if (connect_thread.joinable()) {
        connect_thread.join();
    }
    stop_status_stream();
    {
        std::lock_guard<std::mutex> lock(cmd_mutex);
        cmd_stop = true;
        cmd_queue.clear();
    }
    cmd_cv.notify_one();
    if (cmd_thread.joinable()) {
        cmd_thread.join();
    }

    {
        std::unique_lock<std::mutex> lock(fetch_lifecycle_mutex);
        fetch_done_cv.wait(lock, [this] { return filament_fetch_in_flight.load() == 0; });
    }

    // Fetches read device_info without the lock; clear it once none can run.
    {
        std::lock_guard<std::recursive_mutex> lock(connect_mutex);
        device_info = MoonrakerDeviceInfo{};
    }
}

void MoonrakerPrinterAgent::enqueue_command(std::function<void()> fn)
{
    {
        std::lock_guard<std::mutex> lock(cmd_mutex);
        if (cmd_stop) {
            return;
        }
        if (!cmd_thread.joinable()) {
            cmd_thread = std::thread(&MoonrakerPrinterAgent::run_command_worker, this);
        }
        cmd_queue.emplace_back(std::move(fn));
    }
    cmd_cv.notify_one();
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
            command = std::move(cmd_queue.front());
            cmd_queue.pop_front();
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
        init_device_info(params);
        gen = ++connect_generation;
        // A queued identity from the previous connection must not land on the new one.
        ++*model_apply_generation;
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
    stop_status_stream();
    {
        std::lock_guard<std::mutex> lock(cmd_mutex);
        cmd_queue.clear();
    }
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        status_cache = nlohmann::json::object();
    }
    has_storage.store(false);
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
        ++connect_generation;  // Invalidate any in-flight connection
        ++*model_apply_generation;
        if (connect_thread.joinable()) {
            previous_connect_thread = std::move(connect_thread);
        }
    }

    // The connection worker may have started a stream immediately before it was
    // invalidated, so join it before the final stream shutdown.
    if (previous_connect_thread.joinable()) {
        previous_connect_thread.join();
    }
    stop_status_stream();
    {
        std::lock_guard<std::mutex> lock(cmd_mutex);
        cmd_queue.clear();
    }
    return BAMBU_NETWORK_SUCCESS;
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
    if (!upload_gcode(file.path(), file.upload_name(params.project_name), connection, update_fn, cancel_fn)) {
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

    // Upload file
    if (update_fn)
        update_fn(PrintingStageUpload, 0, _u8L("Uploading G-code..."));
    if (!upload_gcode(file.path(), upload_filename, connection, update_fn, cancel_fn)) {
        return BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED;
    }

    // Check cancellation
    if (cancel_fn && cancel_fn()) {
        return BAMBU_NETWORK_ERR_CANCELED;
    }

    if (update_fn)
        update_fn(PrintingStageSending, 0, _u8L("Starting print..."));
    if (!print_uploaded_file(params, upload_filename)) {
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    }

    if (update_fn)
        update_fn(PrintingStageFinished, 100, _u8L("Print started"));
    return BAMBU_NETWORK_SUCCESS;
}

bool MoonrakerPrinterAgent::print_uploaded_file(const PrintParams& /*params*/, const std::string& filename)
{
    // Start print via gcode script (simpler than JSON-RPC); quoted so spaces and apostrophes stay part of the name
    const ConnectionSettings connection = get_connection_settings();
    return send_gcode(connection.dev_id, "SDCARD_PRINT_FILE FILENAME=\"" + filename + "\"", connection);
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
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    queue_on_main_fn = fn;
    return BAMBU_NETWORK_SUCCESS;
}

void MoonrakerPrinterAgent::build_ams_payload(int ams_count, int max_lane_index, const std::vector<AmsTrayData>& trays, bool apply_inline,
                                             ResolveAmsTrayIdsFn resolve_tray_ids)
{
    // This may be called from a background thread (e.g. run_status_stream's read loop,
    // for subscription-mode agents) as well as from the GUI thread (Sidebar's pull-mode
    // path). Everything below touches MachineObject/DevFilaSystem, which the GUI thread
    // reads without locking — so the actual mutation must run on the main thread.
    //
    // In the pull path the caller is already the GUI thread and reads DevFilaSystem as soon
    // as this returns, so the payload is applied inline (apply_inline == true) rather than
    // posted back through the event queue, which would land after that read. Snapshot
    // queue_on_main_fn and the two device_info fields we need up front, then defer the rest,
    // mirroring dispatch_message's existing queue_fn ? queue_fn(x) : x() idiom.
    QueueOnMainFn queue_fn;
    if (!apply_inline) {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        queue_fn = queue_on_main_fn;
    }

    const MoonrakerDeviceInfo info = snapshot_device_info();
    std::string dev_id           = info.dev_id;
    std::string advertised_model = info.advertised_model;
    bool        identity_fetched = info.identity_fetched;
    // Snapshot the extruder status cache up front as well: submit_ams_payload consumes it inside
    // the commit, which must not capture `this` (the commit may outlive the agent once queued).
    const std::map<int, nlohmann::json> extruder_status = collect_extruder_status();
    const bool storage = has_storage.load();
    // Unit names come from a virtual, so they are read here rather than inside the commit
    std::vector<std::string> unit_names;
    for (int ams_id = 0; ams_id < ams_count; ++ams_id) {
        unit_names.push_back(ams_unit_name(ams_id));
    }

    auto apply = [dev_id, advertised_model, identity_fetched, extruder_status, storage, unit_names, ams_count, max_lane_index, trays, resolve_tray_ids]() {
    // Resolve preset-dependent tray ids on the main thread, not on the background fetch thread
    // that produced `trays`. resolve_tray_ids must not capture `this` (this commit may outlive
    // the agent once queued).
    std::vector<AmsTrayData> resolved = trays;
    if (resolve_tray_ids) {
        resolve_tray_ids(resolved);
    }

    // Build BBL-format JSON for DevFilaSystemParser::ParseV1_0
    nlohmann::json ams_array = nlohmann::json::array();

    // Calculate ams_exist_bits and tray_exist_bits
    unsigned long ams_exist_bits = 0;
    unsigned long tray_exist_bits = 0;

    for (int ams_id = 0; ams_id < ams_count; ++ams_id) {
        if (ams_id < 32) {
            ams_exist_bits |= (1UL << ams_id);
        }

        nlohmann::json tray_array = nlohmann::json::array();
        int max_slot_in_this_ams = std::min(3, max_lane_index - ams_id * 4);
        for (int slot_id = 0; slot_id <= max_slot_in_this_ams; ++slot_id) {
            int slot_index = ams_id * 4 + slot_id;

            // Find tray with matching slot_index
            const AmsTrayData* tray = nullptr;
            for (const auto& t : resolved) {
                if (t.slot_index == slot_index) {
                    tray = &t;
                    break;
                }
            }

            if (tray && tray->has_filament && slot_index < 32) {
                tray_exist_bits |= (1UL << slot_index);
            }

            static const AmsTrayData empty_tray;
            tray_array.push_back(make_ams_tray_json(std::to_string(slot_id), tray ? *tray : empty_tray));
        }

        nlohmann::json ams_unit = nlohmann::json::object();
        ams_unit["id"] = std::to_string(ams_id);
        // Generic unit: type 1 (AMS) maps to AMSModel::GENERIC_AMS, which drives the
        // variable-lane rendering. This is not a real Bambu AMS-Lite.
        ams_unit["info"] = "0001";
        if (!unit_names[ams_id].empty()) {
            ams_unit["display_name"] = unit_names[ams_id];
        }
        ams_unit["tray"] = tray_array;
        ams_array.push_back(ams_unit);
    }

    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::build_ams_payload: Parsed " << resolved.size() << " trays";
    submit_ams_payload(dev_id, advertised_model, identity_fetched, extruder_status, storage, ams_array, ams_exist_bits, tray_exist_bits);
    };

    if (apply_inline) {
        // Pull path: the caller is the GUI thread and reads DevFilaSystem as soon as this
        // returns, so apply directly instead of posting back through the event queue.
        apply();
    } else if (queue_fn) {
        queue_fn(apply);
    }
    // else: queue_on_main_fn was cleared (e.g. during GUI shutdown) while this background fetch
    // is still running. Skip the mutation rather than touch MachineObject off the main thread.
}

void MoonrakerPrinterAgent::build_ams_payload_grouped(const std::vector<AmsTrayData>& trays, bool apply_inline,
                                                     ResolveAmsTrayIdsFn resolve_tray_ids)
{
    // Same threading contract as build_ams_payload: the MachineObject mutation runs on the main
    // thread, inline for pull-mode callers and deferred through queue_on_main_fn otherwise.
    QueueOnMainFn queue_fn;
    if (!apply_inline) {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        queue_fn = queue_on_main_fn;
    }

    const MoonrakerDeviceInfo info = snapshot_device_info();
    std::string dev_id           = info.dev_id;
    std::string advertised_model = info.advertised_model;
    bool        identity_fetched = info.identity_fetched;
    const std::map<int, nlohmann::json> extruder_status = collect_extruder_status();
    const bool storage = has_storage.load();

    auto apply = [dev_id, advertised_model, identity_fetched, extruder_status, storage, trays, resolve_tray_ids]() {
    // Resolve preset-dependent tray ids on the main thread, not on the background fetch thread
    // that produced `trays`. resolve_tray_ids must not capture `this` (this commit may outlive
    // the agent once queued).
    std::vector<AmsTrayData> resolved = trays;
    if (resolve_tray_ids) {
        resolve_tray_ids(resolved);
    }

    // One AMS box per extruder, best effort. Lane-data changers (AFC, recent Happy Hare) report an
    // extruder per lane but no physical box layout, so a box here is a logical feed group, not a
    // discovered unit. Lanes without an extruder fall back to the main extruder.
    std::map<int, std::vector<const AmsTrayData*>> boxes;
    for (const auto& tray : resolved) {
        boxes[tray.extruder_id].push_back(&tray);
    }

    nlohmann::json ams_array = nlohmann::json::array();
    unsigned long ams_exist_bits = 0;
    unsigned long tray_exist_bits = 0;

    int ams_id = 0;
    // Cumulative lane index across all boxes, in box then slot order. A lane maps to exactly one
    // extruder, so this is the lane's identity; the parser derives the same index for generic units.
    int lane_index = 0;
    for (auto& [extruder_id, lanes] : boxes) {
        if (ams_id < 32) {
            ams_exist_bits |= (1UL << ams_id);
        }

        // Keep a deterministic slot order within the box.
        std::stable_sort(lanes.begin(), lanes.end(),
                         [](const AmsTrayData* a, const AmsTrayData* b) { return a->slot_index < b->slot_index; });

        nlohmann::json tray_array = nlohmann::json::array();
        for (size_t slot = 0; slot < lanes.size(); ++slot) {
            const AmsTrayData& tray = *lanes[slot];
            // A logical feed group is not a four-slot Bambu AMS: the bit is the lane's cumulative
            // index, not ams_id*4+slot. DevFilaSystemParser::ParseV1_0 reads the same index.
            const int bit = lane_index++;
            if (tray.has_filament && bit < 32) {
                tray_exist_bits |= (1UL << bit);
            }
            tray_array.push_back(make_ams_tray_json(std::to_string(slot), tray));
        }

        nlohmann::json ams_unit = nlohmann::json::object();
        ams_unit["id"] = std::to_string(ams_id);
        // info: bits 0-3 = unit type (1 = AMS, i.e. AMSModel::GENERIC_AMS), bits 8-11 = bound
        // extruder id. A logical feed group is a generic unit, not a Bambu AMS-Lite.
        const int   info_val   = 1 | ((extruder_id & 0x0F) << 8);
        const char* hex_digits = "0123456789ABCDEF";
        std::string info       = "0000";
        info[3] = hex_digits[info_val & 0x0F];
        info[2] = hex_digits[(info_val >> 4) & 0x0F];
        info[1] = hex_digits[(info_val >> 8) & 0x0F];
        info[0] = hex_digits[(info_val >> 12) & 0x0F];
        ams_unit["info"] = info;
        ams_unit["tray"] = tray_array;
        ams_array.push_back(ams_unit);
        ++ams_id;
    }

    size_t has_filament_count = 0;
    for (const auto& tray : resolved) {
        if (tray.has_filament) ++has_filament_count;
    }
    std::ostringstream box_summary;
    bool first_box = true;
    for (const auto& [extruder_id, lanes] : boxes) {
        if (!first_box) box_summary << ", ";
        box_summary << "ext" << extruder_id << ":" << lanes.size();
        first_box = false;
    }
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::build_ams_payload_grouped: input trays " << resolved.size()
                            << " extruders " << boxes.size() << " has_filament " << has_filament_count
                            << " boxes [" << box_summary.str() << "]";
    submit_ams_payload(dev_id, advertised_model, identity_fetched, extruder_status, storage, ams_array, ams_exist_bits, tray_exist_bits);
    };

    if (apply_inline) {
        apply();
    } else if (queue_fn) {
        queue_fn(apply);
    }
    // else: queue_on_main_fn was cleared during GUI shutdown; skip the mutation rather than touch
    // MachineObject off the main thread.
}

nlohmann::json MoonrakerPrinterAgent::make_ams_tray_json(const std::string& tray_id, const AmsTrayData& tray)
{
    nlohmann::json tray_json = nlohmann::json::object();
    tray_json["id"] = tray_id;
    tray_json["tag_uid"] = "0000000000000000";

    if (tray.has_filament) {
        tray_json["tray_info_idx"] = tray.tray_info_idx;
        tray_json["tray_type"] = tray.tray_type;
        tray_json["tray_color"] = normalize_color_value(tray.tray_color);
        // "ctype" uses the filament_colour_type values (0 = gradient, 1 = solid or segments).
        const bool     multi = tray.tray_colors.size() > 1;
        nlohmann::json cols  = nlohmann::json::array();
        if (multi) {
            for (const std::string& color : tray.tray_colors)
                cols.push_back(normalize_color_value(color));
        } else {
            cols.push_back(tray_json["tray_color"]);
        }
        tray_json["cols"]  = cols;
        tray_json["ctype"] = multi && tray.colors_gradient ? 0 : 1;

        // Add temperature data if provided
        if (tray.bed_temp > 0) {
            tray_json["bed_temp"] = std::to_string(tray.bed_temp);
        }
        if (tray.nozzle_temp > 0) {
            tray_json["nozzle_temp_max"] = std::to_string(tray.nozzle_temp);
        }
        // A spool that resolved to no preset (the printer cannot name it, or no preset
        // of its type is installed) gives the project no filament, so the sync keeps
        // the project filament in that position as it does for an empty slot. The
        // tray still exists, so the mapping dialog shows it in its colour.
        if (tray.tray_info_idx.empty()) {
            tray_json["tray_slot_placeholder"] = "1";
        }
    } else {
        tray_json["tray_info_idx"] = "";
        tray_json["tray_type"] = "";
        tray_json["tray_color"] = "00000000";
        tray_json["tray_slot_placeholder"] = "1";
    }

    return tray_json;
}

void MoonrakerPrinterAgent::submit_ams_payload(const std::string& dev_id, const std::string& advertised_model, bool identity_fetched,
                                               const std::map<int, nlohmann::json>& extruder_status, bool has_storage,
                                               const nlohmann::json& ams_array, unsigned long ams_exist_bits, unsigned long tray_exist_bits)
{
    // Runs on the main thread as part of a build_ams_payload commit; static so the commit never
    // captures `this`. Everything it needs from the agent arrives snapshotted by value.
    // Look up MachineObject via DeviceManager
    auto* dev_manager = GUI::wxGetApp().getDeviceManager();
    if (!dev_manager) {
        return;
    }
    MachineObject* obj = dev_manager->get_my_machine(dev_id);
    if (!obj) {
        return;
    }

    // Format as hex strings (matching BBL protocol)
    std::ostringstream ams_exist_ss;
    ams_exist_ss << std::hex << std::uppercase << ams_exist_bits;
    std::ostringstream tray_exist_ss;
    tray_exist_ss << std::hex << std::uppercase << tray_exist_bits;

    nlohmann::json ams_json = nlohmann::json::object();
    ams_json["ams"] = ams_array;
    ams_json["ams_exist_bits"] = ams_exist_ss.str();
    ams_json["tray_exist_bits"] = tray_exist_ss.str();

    // Wrap in the expected structure for ParseV1_0
    nlohmann::json print_json = nlohmann::json::object();
    print_json["ams"] = ams_json;

    // Diagnostic: log the AMS-box boundary input (box count and per-box tray counts) so what the
    // parser produces can be compared against what the agent actually submitted.
    std::ostringstream box_trays;
    for (size_t i = 0; i < ams_array.size(); ++i) {
        if (i > 0) box_trays << ", ";
        box_trays << "box" << ams_array[i].value("id", std::string()) << ":"
                  << ((ams_array[i].contains("tray") && ams_array[i]["tray"].is_array()) ? ams_array[i]["tray"].size() : 0);
    }
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::submit_ams_payload: boundary boxes " << ams_array.size()
                            << " trays [" << box_trays.str() << "]";

    // Call the parser to populate DevFilaSystem
    DevFilaSystemParser::ParseV1_0(print_json, obj, obj->GetFilaSystem().get(), false);

    // ParseV1_0 handles only the AMS boxes, so grow the external-spool slots directly here too:
    // pull mode bypasses MachineObject::parse_json(), the only place the push-status vir_slot is
    // applied. Each Moonraker extruder gets one empty native virtual tray (id = 255 - extruder_id),
    // kept at its id-derived index so a non-contiguous extruder set does not shift slots. Slots that
    // already carry reported spool metadata are left untouched (only missing slots are added).
    for (const auto& entry : extruder_status) {
        const int extruder_id = entry.first;
        if (extruder_id < 0 || extruder_id > VIRTUAL_TRAY_MAIN_ID) {
            continue;
        }
        // Address the slot by its virtual tray id (VIRTUAL_TRAY_MAIN_ID - extruder_id), which places
        // it at vector index extruder_id. Append-only, so a reported spool and the extruder
        // association survive refreshes.
        grow_virtual_tray_slots(obj->vt_slot, static_cast<std::size_t>(VIRTUAL_TRAY_MAIN_ID - extruder_id));
        auto& tray = obj->vt_slot[extruder_id];
        tray.is_slot_placeholder = !tray.is_exists && tray.setting_id.empty() && tray.m_fila_type.empty();
    }
    if (!extruder_status.empty()) {
        // A native virtual tray implies external-spool support, matching parse_vt_tray().
        obj->ams_support_virtual_tray = true;
    }

    // Apply the model the printer itself reported. A preset-derived model is never written here:
    // when the printer advertises none, printer_type stays unknown and the selected preset is kept.
    if (identity_fetched)
        apply_printer_identity_to(obj, advertised_model);

    // Set push counters so is_info_ready() returns true for pull-mode agents.
    if (obj->m_push_count == 0) {
        obj->m_push_count = 1;
    }
    if (obj->m_full_msg_count == 0) {
        obj->m_full_msg_count = 1;
    }
    obj->last_push_time = std::chrono::system_clock::now();

    // SelectMachineDialog blocks printing with "No SD card" unless the storage state is normal.
    obj->GetStorage()->set_sdcard_state(has_storage ? DevStorage::HAS_SDCARD_NORMAL : DevStorage::NO_SDCARD);

    // Populate module_vers so is_info_ready() passes the version check.
    // Moonraker printers don't have BBL-style version info, but we need a non-empty map.
    if (obj->module_vers.empty()) {
        DevFirmwareVersionInfo ota_info;
        ota_info.name = "ota";
        ota_info.sw_ver = "1.0.0";  // Placeholder version for Moonraker printers
        obj->module_vers.emplace("ota", ota_info);
    }
}

bool MoonrakerPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode)
{
    if (sync_mode != get_filament_sync_mode())
        return false;

    std::vector<AmsTrayData> trays;
    int max_lane_index = 0;
    const ConnectionSettings connection = get_connection_settings();
    const bool apply_inline = sync_mode == FilamentSyncMode::pull;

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

    switch (source) {
    case MoonrakerFilamentSource::Lanes:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Moonraker filament system with "
                                << (max_lane_index + 1) << " lanes";
        build_ams_payload_grouped(trays, apply_inline);
        break;
    case MoonrakerFilamentSource::HappyHare:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Happy Hare MMU with "
                                << trays.size() << " gates";
        build_ams_payload_grouped(trays, apply_inline);
        break;
    case MoonrakerFilamentSource::CrealityCfs:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Detected Creality CFS with "
                                << (max_lane_index + 1) << " slots";
        build_ams_payload((max_lane_index + 4) / 4, max_lane_index, trays, apply_inline);
        break;
    case MoonrakerFilamentSource::EmptyLanes:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: Preserving empty lane_data topology with "
                                << (max_lane_index + 1) << " lanes";
        build_ams_payload_grouped(lane_trays, apply_inline);
        break;
    case MoonrakerFilamentSource::None:
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_filament_info: No MMU system detected";
        return false;
    }

    return true;
}

CameraStreamMode MoonrakerPrinterAgent::get_camera_stream_mode() const
{
    // Cache read only: the status loop refreshes this off the GUI thread (see
    // refresh_webcam_info), so a getter must never block on an HTTP request.
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    return webcam_stream_mode;
}

std::string MoonrakerPrinterAgent::get_camera_url() const
{
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    return webcam_stream_url;
}

void MoonrakerPrinterAgent::refresh_webcam_info() const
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
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        webcam_stream_url.clear();
        webcam_stream_mode = CameraStreamMode::none;
        webcam_info_next_attempt_ms.store(now_ms + WEBCAM_INFO_FAILURE_BACKOFF_MS);
        return;
    }

    const bool ok = fetch_webcam_info(connection, connect_generation.load());
    webcam_info_next_attempt_ms.store(now_ms + (ok ? WEBCAM_INFO_REFRESH_INTERVAL_MS
                                                   : WEBCAM_INFO_FAILURE_BACKOFF_MS));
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

    if (auto* bundle = GUI::wxGetApp().preset_bundle) {
        const Preset* preset = bundle->filaments.find_preset("Generic " + it->second + " @System");
        if (preset != nullptr && preset->is_system && !preset->filament_id.empty())
            return preset->filament_id;
    }

    // Unknown material, or no loaded preset data to resolve against
    return UNKNOWN_FILAMENT_ID;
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
            if (status == 200)
                response_body = std::move(body);
        })
        .perform_sync();

    std::vector<CrealityCfsSlot> slots;
    if (response_body.empty() || !parse_creality_cfs_response(response_body, slots) || slots.empty())
        return false;

    trays.clear();
    max_lane_index = 0;
    auto* bundle = GUI::wxGetApp().preset_bundle;
    for (const auto& slot : slots) {
        AmsTrayData data;
        data.slot_index = slot.slot_index;
        data.tray_type = slot.material_type;
        data.tray_color = slot.color;
        data.has_filament = true;
        data.tray_info_idx = bundle ? bundle->filaments.filament_id_by_type(data.tray_type) : std::string();
        if (data.tray_info_idx.empty())
            data.tray_info_idx = map_filament_type_to_generic_id(data.tray_type);
        max_lane_index = std::max(max_lane_index, data.slot_index);
        trays.push_back(std::move(data));
    }
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_creality_cfs_data: Detected " << trays.size() << " CFS slots";
    return true;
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

std::string MoonrakerPrinterAgent::normalize_color_value(const std::string& color)
{
    std::string value = color;
    boost::trim(value);

    // Remove 0x or 0X prefix if present
    if (value.size() >= 2 && (value.rfind("0x", 0) == 0 || value.rfind("0X", 0) == 0)) {
        value = value.substr(2);
    }
    // Remove # prefix if present
    if (!value.empty() && value[0] == '#') {
        value = value.substr(1);
    }

    // Extract only hex digits
    std::string normalized;
    for (char c : value) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            normalized.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }

    // If 6 hex digits, add FF alpha
    if (normalized.size() == 6) {
        normalized += "FF";
    }

    // Validate length - return default if invalid
    if (normalized.size() != 8) {
        return "00000000";
    }

    return normalized;
}

// Fetch filament info from moonraker database
bool MoonrakerPrinterAgent::fetch_moonraker_filament_data(const ConnectionSettings& connection,
                                                          std::vector<AmsTrayData>& trays, int& max_lane_index)
{
    // Fetch lane data from Moonraker database
    std::string url = join_url(connection.base_url, "/server/database/item?namespace=lane_data");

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
            if (status == 200) {
                response_body = body;
                success = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: Failed to fetch lane data: " << http_error;
        return false;
    }

    auto json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: Invalid JSON response";
        return false;
    }

    // Expected structure: { "result": { "namespace": "lane_data", "value": { "lane1": {...}, ... } } }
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
        auto* bundle = GUI::wxGetApp().preset_bundle;
        if (tray.tray_info_idx.empty() && bundle)
            tray.tray_info_idx = bundle->filaments.filament_id_by_type(tray.tray_type);
        if (tray.tray_info_idx.empty())
            tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);

        max_lane_index = std::max(max_lane_index, lane_index);
        trays.push_back(tray);
        BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent::fetch_moonraker_filament_data: lane " << lane_index
                                << " src_extruder " << source_extruder_field << "=" << source_extruder
                                << " mapped_extruder " << tray.extruder_id
                                << " material " << tray.tray_type
                                << " color " << tray.tray_color
                                << " preset_resolved " << (!tray.tray_info_idx.empty());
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
            if (status == 200) {
                response_body = body;
                success = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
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

            auto* bundle = GUI::wxGetApp().preset_bundle;
            tray.tray_info_idx = bundle ? bundle->filaments.filament_id_by_type(tray.tray_type) : std::string();
            if (tray.tray_info_idx.empty())
                tray.tray_info_idx = map_filament_type_to_generic_id(tray.tray_type);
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
            body        = std::move(response);
            status_code = status;
        })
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
    auto connection_snapshot = [this]() {
        return get_connection_settings();
    };
    auto json = nlohmann::json::parse(json_str, nullptr, false);
    if (json.is_discarded()) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: Invalid JSON request";
        return BAMBU_NETWORK_ERR_INVALID_RESULT;
    }

    // Handle info commands
    if (json.contains("info") && json["info"].contains("command")) {
        const auto& command = json["info"]["command"];
        if (command.is_string() && command.get<std::string>() == "get_version") {
            return send_version_info(dev_id);
        }
    }

    // Handle system commands
    if (json.contains("system") && json["system"].contains("command")) {
        const auto& command = json["system"]["command"];
        if (command.is_string() && command.get<std::string>() == "get_access_code") {
            return send_access_code(dev_id);
        }
        if (command.is_string() && command.get<std::string>() == "ledctrl") {
            const auto& system = json["system"];
            if (!system.contains("led_node") || !system["led_node"].is_string() || !system.contains("led_mode") ||
                !system["led_mode"].is_string()) {
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }
            const std::string led_node = system["led_node"].get<std::string>();
            // why: DevLamp::CtrlSetChamberLight publishes chamber_light and chamber_light2 per click.
            // That is idempotent for absolute writes, but toggle macros fired twice are a net no-op.
            if (led_node != "chamber_light") {
                return BAMBU_NETWORK_SUCCESS;
            }
            const std::string led_mode = system["led_mode"].get<std::string>();
            // why: Klipper has no flash primitive, so flashing collapses to full brightness.
            const std::string value = (led_mode == "on" || led_mode == "flashing") ? "1" : "0";
            const bool        requested_light_on = value == "1";
            std::string       gcode;
            {
                std::lock_guard<std::recursive_mutex> lock(payload_mutex);
                if (requested_light_on == assumed_light_on) {
                    return BAMBU_NETWORK_SUCCESS;
                }
                // why: available_objects is a std::set, so first-match-and-break means alphabetical priority.
                // That deliberately prefers FLASHLIGHT_SWITCH over MODLELIGHT_SWITCH on Elegoo Neptune 4.
                for (const auto& object : available_objects) {
                    // why: Klipper wants the bare pin name, not the "output_pin " section prefix.
                    const size_t prefix = object.rfind("output_pin ", 0) == 0 ? 11 : 0;
                    if (prefix != 0 && object.size() > prefix && moonraker_is_light_name(object.substr(prefix))) {
                        gcode = "SET_PIN PIN=" + object.substr(prefix) + " VALUE=" + value;
                        break;
                    }
                }
                if (gcode.empty()) {
                    for (const auto& object : available_objects) {
                        const size_t prefix = object.rfind("led ", 0) == 0 ? 4 : object.rfind("neopixel ", 0) == 0 ? 9 : 0;
                        if (prefix != 0 && object.size() > prefix && moonraker_is_light_name(object.substr(prefix))) {
                            gcode = "SET_LED LED=" + object.substr(prefix) + " RED=" + value + " GREEN=" + value +
                                    " BLUE=" + value + " WHITE=" + value;
                            break;
                        }
                    }
                }
                if (gcode.empty()) {
                    // gcode_macro: a printer may expose a pair (e.g. LIGHT_ON / LIGHT_OFF).
                    // Pick the macro whose name encodes the requested direction; only fall
                    // back to an ambiguous toggle macro when no directional one exists.
                    // available_objects is a sorted std::set, so without this LIGHT_OFF
                    // (which sorts first) would be run for both directions.
                    const int wanted = requested_light_on ? 1 : -1;
                    auto find_light_macro = [&](int direction) -> std::string {
                        for (const auto& object : available_objects) {
                            const size_t prefix = object.rfind("gcode_macro ", 0) == 0 ? 12 : 0;
                            if (prefix == 0 || object.size() <= prefix) {
                                continue;
                            }
                            const std::string name = object.substr(prefix);
                            if (moonraker_is_light_name(name) && moonraker_light_name_direction(name) == direction) {
                                return name;
                            }
                        }
                        return {};
                    };
                    gcode = find_light_macro(wanted);
                    if (gcode.empty()) {
                        gcode = find_light_macro(0);
                    }
                }
            }
            if (gcode.empty()) {
                BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: ledctrl - no light object found, dropping";
                return ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE;
            }
            auto connection = connection_snapshot();
            enqueue_command([this, dev_id, gcode = std::move(gcode), connection = std::move(connection), requested_light_on]() {
                if (send_gcode(dev_id, gcode, connection)) {
                    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
                    assumed_light_on = requested_light_on;
                }
            });
            return BAMBU_NETWORK_SUCCESS;
        }
    }

    // why: the whole "pushing" namespace asks the printer to (re)send status - pushall, start, stop.
    // The ws status stream already pushes unsolicited, so every member of it is genuinely satisfied
    // rather than dropped. Accepting the namespace instead of naming its members keeps this a
    // handled case rather than a suppression list; it also fires from the DevManager keepalive
    // timer roughly once a second, which the not-supported default below would otherwise warn on.
    if (json.contains("pushing") && json["pushing"].contains("command")) {
        return BAMBU_NETWORK_SUCCESS;
    }

    // Handle print commands
    if (json.contains("print") && json["print"].contains("command")) {
        const auto& command = json["print"]["command"];
        if (!command.is_string()) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: print command is not a string";
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        }

        const std::string cmd = command.get<std::string>();

        // Handle gcode_line command - this is how G-code commands are sent from OrcaSlicer
        if (cmd == "gcode_line") {
            if (!json["print"].contains("param") || !json["print"]["param"].is_string()) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: gcode_line missing param value, full json: " << json_str;
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }
            std::string gcode = json["print"]["param"].get<std::string>();

            // Extract sequence_id from request if present
            std::string sequence_id;
            if (json["print"].contains("sequence_id") && json["print"]["sequence_id"].is_string()) {
                sequence_id = json["print"]["sequence_id"].get<std::string>();
            }

            nlohmann::json response;
            response["print"]["command"] = "gcode_line";
            if (!sequence_id.empty()) {
                response["print"]["sequence_id"] = sequence_id;
            }
            response["print"]["param"] = gcode;

            MessageRouter router = make_message_router(dev_id);
            send_gcode_async(dev_id, gcode, [router, response](bool success) mutable {
                response["print"]["result"] = success ? "success" : "failed";
                router.deliver(response.dump());
            });
            return BAMBU_NETWORK_SUCCESS;
        }

        // Print control commands. post_print_action runs on the command queue, so a failure
        // is reported on the message channel instead of the return value: returning success
        // here would leave the UI showing a state the printer never entered.
        auto post_control = [&](const char* action, const char* command_name) {
            auto        connection = connection_snapshot();
            std::string sequence_id;
            if (json["print"].contains("sequence_id") && json["print"]["sequence_id"].is_string()) {
                sequence_id = json["print"]["sequence_id"].get<std::string>();
            }
            const std::string dev = dev_id;
            enqueue_command([this, dev, action = std::string(action), command_name = std::string(command_name),
                             sequence_id = std::move(sequence_id), connection = std::move(connection)]() {
                if (post_print_action(action, connection)) {
                    return;
                }
                nlohmann::json response;
                response["print"]["command"] = command_name;
                if (!sequence_id.empty()) {
                    response["print"]["sequence_id"] = sequence_id;
                }
                response["print"]["result"] = "failed";
                dispatch_message(dev, response.dump());
            });
            return BAMBU_NETWORK_SUCCESS;
        };
        if (cmd == "pause") {
            return post_control("pause", "pause");
        }
        if (cmd == "resume") {
            return post_control("resume", "resume");
        }
        if (cmd == "stop") {
            return post_control("cancel", "stop");
        }

        // Bed temperature - UI sends "temp" field
        if (cmd == "set_bed_temp") {
            if (json["print"].contains("temp") && json["print"]["temp"].is_number()) {
                int         temp  = json["print"]["temp"].get<int>();
                std::string gcode = "SET_HEATER_TEMPERATURE HEATER=heater_bed TARGET=" + std::to_string(temp);
                send_gcode_async(dev_id, gcode);
                return BAMBU_NETWORK_SUCCESS;
            }
        }

        // Nozzle temperature - UI sends "target_temp" and "extruder_index" fields
        if (cmd == "set_nozzle_temp") {
            if (json["print"].contains("target_temp") && json["print"]["target_temp"].is_number()) {
                int temp         = json["print"]["target_temp"].get<int>();
                int extruder_idx = 0; // Default to main extruder
                if (json["print"].contains("extruder_index") && json["print"]["extruder_index"].is_number()) {
                    extruder_idx = json["print"]["extruder_index"].get<int>();
                }
                std::string heater = (extruder_idx == 0) ? "extruder" : "extruder" + std::to_string(extruder_idx);
                std::string gcode  = "SET_HEATER_TEMPERATURE HEATER=" + heater + " TARGET=" + std::to_string(temp);
                send_gcode_async(dev_id, gcode);
                return BAMBU_NETWORK_SUCCESS;
            }
        }

        // Tool selection is printer-specific G-code. Moonraker forwards the
        // conventional T<index> command to Klipper, where the printer can
        // implement logical selection or a physical toolhead attach macro.
        if (cmd == "select_extruder") {
            if (!json["print"].contains("extruder_index") || !json["print"]["extruder_index"].is_number_integer()) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: select_extruder missing integer extruder_index, full json: " << json_str;
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }

            const int extruder_idx = json["print"]["extruder_index"].get<int>();
            if (extruder_idx < 0) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: select_extruder received negative extruder_index: " << extruder_idx;
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            }

            send_gcode_async(dev_id, "T" + std::to_string(extruder_idx));
            return BAMBU_NETWORK_SUCCESS;
        }

        // why: no current OrcaSlicer sender emits the "home" discriminator;
        // GUI homing uses gcode_line with G28 instead.
        if (cmd == "home") {
            send_gcode_async(dev_id, "G28");
            return BAMBU_NETWORK_SUCCESS;
        }
    }

    std::string command_namespace = "unknown";
    std::string command_name      = "unknown";
    if (json.is_object()) {
        for (const char* namespace_name : {"info", "system", "print", "camera", "xcam", "upgrade", "pushing"}) {
            if (!json.contains(namespace_name) || !json[namespace_name].is_object()) {
                continue;
            }
            const auto& namespace_object = json[namespace_name];
            if (!namespace_object.contains("command") || !namespace_object["command"].is_string()) {
                continue;
            }
            command_namespace = namespace_name;
            command_name      = namespace_object["command"].get<std::string>();
            break;
        }
    }

    // why: reaching here means no case claimed the command, which is the honest verdict for
    // every control Klipper has no equivalent for. Returning SUCCESS instead made all of them
    // look like they worked. The caller (MachineObject::publish_json) maps this code to the
    // "not supported on this printer" dialog, so only a command the user actually fired should
    // reach here.
    BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: no translation for " << command_namespace << "." << command_name
                               << ", dropping";
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

bool MoonrakerPrinterAgent::init_device_info(const PrinterConnectionParams& params)
{
    device_info         = MoonrakerDeviceInfo{};
    auto* preset_bundle = GUI::wxGetApp().preset_bundle;
    if (!preset_bundle) {
        return false;
    }

    device_info.dev_ip     = params.host;
    device_info.api_key    = params.password;
    device_info.use_ssl    = params.use_ssl;
    device_info.base_url   = normalize_base_url(params.use_ssl, params.host, params.port);
    device_info.dev_id     = params.dev_id;
    device_info.version    = "";
    device_info.dev_name   = device_info.dev_id;
    device_info.ca_file    = params.ca_file;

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
    {
        std::lock_guard<std::mutex> lock(fetch_lifecycle_mutex);
        filament_fetch_in_flight.fetch_sub(1, std::memory_order_relaxed);
    }
    fetch_done_cv.notify_all();
}

void MoonrakerPrinterAgent::configure_http(Http& http, const ConnectionSettings& connection) const
{
    // The printer's certificate is verified only against a CA file the user configured, so a
    // self-signed certificate works without one
    http.tls_verify(!connection.ca_file.empty());
    if (!connection.ca_file.empty()) {
        http.ca_file(connection.ca_file);
    }
}

float MoonrakerPrinterAgent::parse_nozzle_diameter(const nlohmann::json& response)
{
    const nlohmann::json* status = nullptr;
    if (response.contains("result") && response["result"].is_object()) {
        status = response["result"].contains("status") ? &response["result"]["status"] : &response["result"];
    } else if (response.contains("status")) {
        status = &response["status"];
    }

    if (status == nullptr || !status->is_object() || !status->contains("configfile") || !(*status)["configfile"].is_object()) {
        return 0.0f;
    }

    const auto& configfile = (*status)["configfile"];
    for (const char* key : {"settings", "config"}) {
        if (!configfile.contains(key) || !configfile[key].is_object()) {
            continue;
        }

        for (const auto& item : configfile[key].items()) {
            if (item.key() != "extruder" && item.key().rfind("extruder", 0) != 0) {
                continue;
            }
            const auto& section = item.value();
            if (!section.is_object() || !section.contains("nozzle_diameter")) {
                continue;
            }

            const auto& value = section["nozzle_diameter"];
            try {
                if (value.is_number()) {
                    return value.get<float>();
                }
                if (value.is_string()) {
                    return std::stof(value.get<std::string>());
                }
            } catch (...) {
                // Malformed for this extruder; keep scanning the others instead of giving up.
                continue;
            }
        }
    }

    return 0.0f;
}

bool MoonrakerPrinterAgent::get_json(const ConnectionSettings&    connection,
                                     const std::string&           url,
                                     const std::function<bool()>& cancelled,
                                     nlohmann::json&              json,
                                     std::string&                 error) const
{
    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_progress(cancel_when(cancelled))
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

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

    // nozzle_diameter is part of Klipper's configfile object rather than the live
    // extruder status object. Keep this optional so older/custom Moonraker builds
    // remain connectable when they do not expose configfile through the API.
    nlohmann::json config_response;
    std::string    config_error;
    if (get_json(connection, join_url(connection.base_url, "/printer/objects/query?configfile"), cancelled, config_response,
                 config_error)) {
        info.nozzle_diameter = parse_nozzle_diameter(config_response);
    } else {
        BOOST_LOG_TRIVIAL(debug) << "MoonrakerPrinterAgent: nozzle configuration unavailable: " << config_error;
    }

    return true;
}

bool MoonrakerPrinterAgent::query_printer_status(const ConnectionSettings&    connection,
                                                 nlohmann::json&              status,
                                                 std::string&                 error,
                                                 const std::function<bool()>& cancelled) const
{
    nlohmann::json json;
    if (!get_json(connection, join_url(connection.base_url, "/printer/objects/query?print_stats&virtual_sdcard&toolhead&extruder&heater_bed&fan"),
                  cancelled, json, error)) {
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

bool MoonrakerPrinterAgent::fetch_webcam_info(const ConnectionSettings& connection, uint64_t generation) const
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
            webcam_stream_url = error.empty() ? camera_url : "";
            webcam_stream_mode = error.empty() ? stream_mode : CameraStreamMode::none;
        }
    }
    if (!error.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: webcam discovery failed: " << error;
        return false;
    }
    BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: selected webcam '" << webcam_name << "' with camera URL " << camera_url;
    return true;
}

bool MoonrakerPrinterAgent::post_print_action(const std::string& action) const
{
    // why: snapshot then release - holding connect_mutex across the blocking HTTP call
    // would stall any UI-thread handle_request waiting to take its own snapshot.
    return post_print_action(action, get_connection_settings());
}

bool MoonrakerPrinterAgent::post_print_action(const std::string& action,
                                              const ConnectionSettings& connection) const
{
    // why: /printer/print/{pause,resume,cancel} map to Klipper's pause_resume
    // webhook (a direct interrupt). A raw PAUSE/RESUME/CANCEL_PRINT queued through
    // /printer/gcode/script waits behind the gcode queue and can no-op while the
    // printer is busy (long move, heating, inside a macro).
    // note: empty JSON body avoids a body-less POST (curl would treat it as a
    // streamed upload and fail).
    const std::string full_url = join_url(connection.base_url, "/printer/print/" + action);
    bool              success  = false;
    std::string       http_error;

    auto http = Http::post(full_url);
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(std::string("{}"))
        .timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status_code) {
            (void) body;
            if (status_code == 200) {
                success = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status_code);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status_code) {
            (void) body;
            http_error = err;
            if (status_code > 0) {
                http_error += " (HTTP " + std::to_string(status_code) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: print/" << action << " failed: " << http_error;
        return false;
    }

    return true;
}

void MoonrakerPrinterAgent::send_gcode_async(const std::string& dev_id, const std::string& gcode,
                                             std::function<void(bool)> on_result) const
{
    (void) dev_id;
    const ConnectionSettings connection = get_connection_settings();

    auto http = Http::post(join_url(connection.base_url, "/printer/gcode/script"));
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.header("Content-Type", "application/json")
        .set_post_body(nlohmann::json{{"script", gcode}}.dump())
        .timeout_connect(5)
        .timeout_max(10)
        .on_complete([on_result](std::string body, unsigned status_code) {
            (void) body;
            const bool success = status_code == 200;
            if (!success) {
                BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: send_gcode failed: HTTP error " << status_code;
            }
            if (on_result) {
                on_result(success);
            }
        })
        .on_error([on_result](std::string body, std::string err, unsigned status_code) {
            (void) body;
            std::string error = err;
            if (status_code > 0) {
                error += " (HTTP " + std::to_string(status_code) + ")";
            }
            BOOST_LOG_TRIVIAL(error) << "MoonrakerPrinterAgent: send_gcode failed: " << error;
            if (on_result) {
                on_result(false);
            }
        })
        .perform();
}

bool MoonrakerPrinterAgent::send_gcode(const std::string& dev_id, const std::string& gcode) const
{
    return send_gcode_sync(dev_id, gcode);
}

bool MoonrakerPrinterAgent::send_gcode_sync(const std::string& dev_id, const std::string& gcode) const
{
    // why: snapshot then release - see post_print_action.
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

    auto full_url = join_url(connection.base_url, "/printer/gcode/script");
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

bool MoonrakerPrinterAgent::fetch_object_list(const ConnectionSettings& connection,
                                              std::set<std::string>& objects,
                                              std::string&           error) const
{
    nlohmann::json json;
    // Gives up once the status stream, the only caller, stops
    if (!get_json(connection, join_url(connection.base_url, "/printer/objects/list"), [this] { return ws_stop.load(); }, json, error)) {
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

bool MoonrakerPrinterAgent::fetch_has_free_storage(const ConnectionSettings& connection, bool& has_free, std::string& error) const
{
    nlohmann::json json;
    // Gives up once the status stream, the only caller, stops
    if (!get_json(connection, join_url(connection.base_url, "/server/files/directory?path=gcodes"), [this] { return ws_stop.load(); }, json,
                  error)) {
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

int MoonrakerPrinterAgent::send_version_info(const std::string& dev_id)
{
    nlohmann::json payload;
    payload["info"]["command"] = "get_version";
    payload["info"]["result"]  = "success";
    payload["info"]["module"]  = nlohmann::json::array();

    nlohmann::json module;
    module["name"]         = "ota";
    module["sw_ver"]       = snapshot_device_info().version;
    module["product_name"] = "Moonraker";
    payload["info"]["module"].push_back(module);

    dispatch_message(dev_id, payload.dump());
    return BAMBU_NETWORK_SUCCESS;
}

int MoonrakerPrinterAgent::send_access_code(const std::string& dev_id)
{
    nlohmann::json payload;
    payload["system"]["command"]     = "get_access_code";
    payload["system"]["access_code"] = snapshot_device_info().api_key;
    dispatch_message(dev_id, payload.dump());
    return BAMBU_NETWORK_SUCCESS;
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
        if (!ssdp_fn || info.dev_id.empty() || info.dev_ip.empty() || info.base_url.empty()) {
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

    // Reconnection logic
    ws_reconnect_requested.store(false); // Reset reconnect flag
    int retry_count = 0;

    while (!ws_stop.load()) {
        bool connection_lost = false; // Flag to distinguish clean shutdown from unexpected disconnect

        tcp::resolver                     resolver{ioc};
        std::unique_ptr<AsyncWebsocket>   ws;  // Created inside the try so a TLS context failure is caught and retried
        net::steady_timer                 close_deadline{ioc};
        bool                              closing          = false;
        bool                              deadline_pending = false;
        auto                              last_message     = std::chrono::steady_clock::now();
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

        try {
            ws = std::make_unique<AsyncWebsocket>(ioc, endpoint.secure, connection.api_key, connection.ca_file);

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

            std::set<std::string> subscribe_objects = {"print_stats", "virtual_sdcard"};
            std::set<std::string> available_objects;
            std::string           list_error;
            if (fetch_object_list(connection, available_objects, list_error)) {
                {
                    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
                    this->available_objects = std::move(available_objects);
                }

                if (this->available_objects.count("heater_bed") != 0) {
                    subscribe_objects.insert("heater_bed");
                }
                if (this->available_objects.count("fan") != 0) {
                    subscribe_objects.insert("fan");
                }

                // Add toolhead for homing status
                if (this->available_objects.count("toolhead") != 0) {
                    subscribe_objects.insert("toolhead");
                }

                // Add display_status for layer info (if available)
                if (this->available_objects.count("display_status") != 0) {
                    subscribe_objects.insert("display_status");
                }

                for (const auto& name : this->available_objects) {
                    const bool is_main_extruder = name == "extruder";
                    const bool is_additional_extruder =
                        name.rfind("extruder", 0) == 0 && name.size() > 8 &&
                        std::all_of(name.begin() + 8, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
                    if (is_main_extruder || is_additional_extruder) {
                        subscribe_objects.insert(name);
                    }
                }
            } else {
                subscribe_objects.insert("extruder");
                subscribe_objects.insert("heater_bed");
                subscribe_objects.insert("toolhead"); // Add toolhead as fallback
                subscribe_objects.insert("fan");      // Try to subscribe to fan as fallback
            }

            // Queried before the subscription, so the first status push already carries the storage state
            if (!ws_stop.load()) {
                refresh_storage(connection);
            }
            auto last_storage_check = std::chrono::steady_clock::now();

            nlohmann::json subscribe;
            subscribe["jsonrpc"]   = "2.0";
            subscribe["method"]    = "printer.objects.subscribe";
            nlohmann::json objects = nlohmann::json::object();
            for (const auto& name : subscribe_objects) {
                objects[name] = nullptr;
            }
            subscribe["params"]["objects"] = std::move(objects);
            subscribe["id"]                = 1;
            const std::string subscribe_payload = subscribe.dump();
            if (const auto ec = run([&](auto&& handler) { ws->async_write(subscribe_payload, handler); })) {
                throw beast::system_error{ec};
            }

            // Eager fetch so AMS data is available immediately after connecting,
            // without waiting on the loop's own refresh clock below.
            fetch_filament_info(dev_id, FilamentSyncMode::subscription);
            ams_last_fetch_ms.store(steady_now_ms());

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
                {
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
                // Check if handle_ws_message triggered reconnection request
                if (ws_reconnect_requested.exchange(false)) {
                    connection_lost = true;
                    break;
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

        close_politely(ws_stop.load() ? websocket::close_code::going_away : websocket::close_code::normal);
        ioc.restart();
        // Both handlers refer to this connection, so neither may be left queued for the next one
        while ((closing || deadline_pending) && ioc.run_one() != 0) {}

        // Exit loop on clean shutdown
        if (!connection_lost) {
            break;
        }

        // Check if we should stop reconnection attempts
        if (ws_stop.load()) {
            break;
        }

        // Exponential backoff before reconnection, capped at 32 times reconnect_delay so a printer that comes back is found again
        const auto delay = timings.reconnect_delay * (1 << std::min(retry_count, 5));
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

    // Check for subscription response (has "result.status") - initial subscription is critical
    if (json.contains("result") && json["result"].contains("status") && json["result"]["status"].is_object()) {
        update_status_cache(json["result"]["status"]);
        updated     = true;
        is_critical = true; // Initial subscription response - dispatch immediately
    }

    // Check for status update notifications
    if (json.contains("method") && json["method"].is_string()) {
        const std::string method = json["method"].get<std::string>();
        if (method == "notify_status_update" && json.contains("params") && json["params"].is_array() && !json["params"].empty() &&
            json["params"][0].is_object()) {
            update_status_cache(json["params"][0]);
            updated = true;
            // Note: is_critical stays false for regular status updates (telemetry)
        } else if (method == "notify_klippy_ready") {
            nlohmann::json updates;
            updates["print_stats"]["state"] = "standby";
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
        } else if (method == "notify_klippy_shutdown") {
            nlohmann::json updates;
            updates["print_stats"]["state"] = "error";
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
        }
        // Handle Klippy disconnect - update status and trigger reconnection
        else if (method == "notify_klippy_disconnected") {
            // Klippy disconnected - update status to reflect disconnect state
            nlohmann::json updates;
            updates["print_stats"]["state"] = "error";
            update_status_cache(updates);
            updated     = true;
            is_critical = true; // Klippy events are critical
            // Set flag to trigger reconnection after dispatching the status update
            ws_reconnect_requested.store(true);
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Klippy disconnected, triggering reconnection";
        }
    }

    // Check for print state changes (critical - always dispatch immediately)
    if (updated && !is_critical) {
        std::string current_state;
        {
            std::lock_guard<std::recursive_mutex> lock(payload_mutex);
            if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("state") &&
                status_cache["print_stats"]["state"].is_string()) {
                current_state = status_cache["print_stats"]["state"].get<std::string>();
            }
        }

        if (!current_state.empty() && current_state != last_print_state) {
            is_critical      = true;
            last_print_state = current_state;
        }
    }

    if (updated) {
        // Uses the connection captured at stream start, not the mutable device_info
        refresh_thumbnail_url(connection);

        const auto now_ms           = steady_now_ms();
        const auto last_dispatch_ms = ws_last_dispatch_ms.load();

        // Dispatch if: critical change OR throttle interval elapsed
        const bool should_dispatch = is_critical || last_dispatch_ms == 0 || now_ms - last_dispatch_ms >= STATUS_UPDATE_INTERVAL_MS;

        if (should_dispatch) {
            nlohmann::json message;
            {
                std::lock_guard<std::recursive_mutex> lock(payload_mutex);
                message = build_print_payload_locked();
            }

            dispatch_message(dev_id, message.dump());
            ws_last_dispatch_ms.store(now_ms);
            ws_last_emit_ms.store(now_ms); // Also update heartbeat timer
        }
        // else: skip dispatch, cache is updated for next dispatch cycle
    }
}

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

void MoonrakerPrinterAgent::dispatch_status(const std::string& dev_id)
{
    nlohmann::json message;
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        message = build_print_payload_locked();
    }
    dispatch_message(dev_id, message.dump());
    ws_last_emit_ms.store(steady_now_ms());
}

bool MoonrakerPrinterAgent::refresh_storage(const ConnectionSettings& connection)
{
    bool        has_free = false;
    std::string error;
    // Storage that could not be checked counts as unavailable
    if (!fetch_has_free_storage(connection, has_free, error)) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: storage query failed: " << error;
    }
    return has_storage.exchange(has_free) != has_free;
}

void MoonrakerPrinterAgent::update_status_cache(const nlohmann::json& updates)
{
    if (!updates.is_object()) {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    if (!status_cache.is_object()) {
        status_cache = nlohmann::json::object();
    }

    for (const auto& item : updates.items()) {
        if (item.value().is_object()) {
            nlohmann::json& target = status_cache[item.key()];
            if (!target.is_object()) {
                target = nlohmann::json::object();
            }
            for (const auto& field : item.value().items()) {
                target[field.key()] = field.value();
            }
        } else {
            status_cache[item.key()] = item.value();
        }
    }
}

// Snapshot Moonraker toolhead status objects ("extruder", "extruder1", ...) keyed by extruder id.
// An id is the suffix of the object name, so a non-contiguous set keeps its real ids.
std::map<int, nlohmann::json> MoonrakerPrinterAgent::collect_extruder_status() const
{
    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    std::map<int, nlohmann::json> extruder_status;
    for (const auto& item : status_cache.items()) {
        int extruder_id = -1;
        if (item.key() == "extruder") {
            extruder_id = 0;
        } else if (item.key().rfind("extruder", 0) == 0 && item.key().size() > 8 &&
                   std::all_of(item.key().begin() + 8, item.key().end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
            try {
                extruder_id = std::stoi(item.key().substr(8));
            } catch (...) {
                extruder_id = -1;
            }
        }
        if (extruder_id >= 0 && item.value().is_object()) {
            extruder_status.emplace(extruder_id, item.value());
        }
    }
    return extruder_status;
}

// why: resolving a thumbnail is a blocking HTTP round-trip, so it must stay OUT of
// build_print_payload_locked() - that runs on the ws thread holding payload_mutex, which the UI
// thread also takes. Cached per filename, and a miss caches empty so a printer whose gcode has no
// embedded thumbnail is not re-queried on every push.
void MoonrakerPrinterAgent::refresh_thumbnail_url(const ConnectionSettings& connection)
{
    std::string filename;
    {
        std::lock_guard<std::recursive_mutex> lock(payload_mutex);
        if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("filename") &&
            status_cache["print_stats"]["filename"].is_string()) {
            filename = status_cache["print_stats"]["filename"].get<std::string>();
        }
        if (filename.empty() || (filename == thumbnail_filename && (!thumbnail_url.empty() || thumbnail_lookup_attempts >= 3))) {
            return;
        }
        if (filename != thumbnail_filename) {
            // why: claim the filename on the FIRST attempt, not on give-up. Leaving it unclaimed made
            // every transient failure look like a new file and reset the counter, so an unreachable
            // printer re-issued this blocking lookup on every push instead of stopping after 3.
            thumbnail_filename        = filename;
            thumbnail_url.clear();
            thumbnail_lookup_attempts = 0;
        }
        ++thumbnail_lookup_attempts;
    }

    std::string response_body;
    bool        request_succeeded = false;
    auto        http = Http::get(join_url(connection.base_url, "/server/files/thumbnails?filename=" + Http::url_encode(filename)));
    configure_http(http, connection);
    if (!connection.api_key.empty()) {
        http.header("X-Api-Key", connection.api_key);
    }
    http.timeout_connect(2)
        .timeout_max(4)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = std::move(body);
                request_succeeded = true;
            }
        })
        .on_error([&](std::string, std::string, unsigned) { request_succeeded = false; })
        .on_progress([this](Http::Progress, bool& cancel) { cancel = ws_stop.load(); })
        .perform_sync();

    // why: transient (connection refused, non-2xx, timeout, cancel) - leave the counter standing so the
    // next push retries, and the >= 3 guard above stops it. Only a clean 200 caches a verdict.
    if (!request_succeeded) {
        return;
    }

    std::string path;
    int         best_width = -1;
    const auto  thumbnails = nlohmann::json::parse(response_body, nullptr, false, true);
    if (!thumbnails.is_discarded() && thumbnails.contains("result") && thumbnails["result"].is_array()) {
        for (const auto& item : thumbnails["result"]) {
            if (!item.is_object()) {
                continue;
            }
            // note: Moonraker renamed this key across versions; accept both spellings.
            const char* key = item.contains("thumbnail_path") ? "thumbnail_path" : "relative_path";
            if (!item.contains(key) || !item[key].is_string()) {
                continue;
            }
            // why: the list is ordered smallest-first, so taking [0] would pick the 32x32 icon.
            const int width = (item.contains("width") && item["width"].is_number()) ? item["width"].get<int>() : 0;
            if (width > best_width) {
                best_width = width;
                path       = item[key].get<std::string>();
            }
        }
    }

    std::string url;
    if (!path.empty()) {
        // why: the returned path is relative to the gcodes root, which is served at /server/files/gcodes.
        const std::string root = path.rfind("gcodes/", 0) == 0 ? "/server/files/" : "/server/files/gcodes/";
        std::string encoded_path;
        size_t      segment_start = 0;
        while (segment_start <= path.size()) {
            const size_t segment_end = path.find('/', segment_start);
            if (!encoded_path.empty() || segment_start > 0) {
                encoded_path += '/';
            }
            encoded_path += Http::url_encode(path.substr(segment_start, segment_end - segment_start));
            if (segment_end == std::string::npos) {
                break;
            }
            segment_start = segment_end + 1;
        }
        url = join_url(connection.base_url, root + encoded_path);
    }

    std::lock_guard<std::recursive_mutex> lock(payload_mutex);
    thumbnail_filename = filename;
    thumbnail_url      = url;
    thumbnail_lookup_attempts = url.empty() ? 3 : 0;
}

nlohmann::json MoonrakerPrinterAgent::build_print_payload_locked() const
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
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("state") &&
        status_cache["print_stats"]["state"].is_string()) {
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
    // NOTE: home_flag is a packed BBL status field. MachineObject::parse_home_flag()
    // decodes the storage state from bits 8-9 (get_flag_bits(flag, 8, 2)) and writes it
    // to DevStorage. Every push sets the storage state twice, from "sdcard" and then from
    // those bits, so both must report whether the gcodes root has free space, or the send
    // dialog blocks. Other support bits (3=220V, 4=auto-recovery, etc.) are intentionally
    // left 0 for Moonraker.
    const bool storage = has_storage.load();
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

    // MachineObject::parse_json routes nozzle_diameter through the legacy nozzle
    // parser only when nozzle_type is present as well. Moonraker/Klipper exposes
    // the diameter but not Bambu's nozzle type, so use the parser's neutral value.
    const float nozzle_diameter = snapshot_device_info().nozzle_diameter;
    if (nozzle_diameter > 0.0f) {
        payload["print"]["nozzle_diameter"] = nozzle_diameter;
        payload["print"]["nozzle_type"]     = "N/A";
    }

    payload["print"]["support_send_to_sd"] = true;
    if (!webcam_stream_url.empty()) {
        payload["print"]["ipcam"]["ipcam_dev"] = "1";
        payload["print"]["ipcam"]["stream_url"] = webcam_stream_url;
    } else {
        payload["print"]["ipcam"]["ipcam_dev"] = "0";
    }
    // Detect bed_leveling support from available objects (bed_mesh or probe)
    // Default to 0 (not supported) if neither object exists
    bool has_bed_leveling                    = (available_objects.count("bed_mesh") != 0 || available_objects.count("probe") != 0);
    payload["print"]["support_bed_leveling"] = has_bed_leveling ? 1 : 0;
    payload["print"]["lights_report"] = {{{"node", "chamber_light"}, {"mode", assumed_light_on ? "on" : "off"}}};

    const nlohmann::json* extruder = nullptr;
    if (status_cache.contains("extruder") && status_cache["extruder"].is_object()) {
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

    // MachineObject::parse_new_info() only parses device.extruder when the four
    // legacy new-protocol fields are present. Moonraker has no equivalents, so
    // empty values act as compatibility markers without enabling any features.
    const auto extruder_status = collect_extruder_status();

    if (!extruder_status.empty()) {
        auto& device_extruder = payload["print"]["device"]["extruder"];

        int current_extruder_id = 0;
        if (status_cache.contains("toolhead") && status_cache["toolhead"].is_object() &&
            status_cache["toolhead"].contains("extruder") && status_cache["toolhead"]["extruder"].is_string()) {
            const std::string active_extruder = status_cache["toolhead"]["extruder"].get<std::string>();
            if (active_extruder != "extruder" && active_extruder.rfind("extruder", 0) == 0 && active_extruder.size() > 8 &&
                std::all_of(active_extruder.begin() + 8, active_extruder.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
                try {
                    const int parsed_id = std::stoi(active_extruder.substr(8));
                    if (parsed_id >= 0 && parsed_id < 16 && extruder_status.count(parsed_id) != 0) {
                        current_extruder_id = parsed_id;
                    }
                } catch (...) {
                    // Keep the main extruder as the fallback for malformed status data.
                }
            }
        }

        const int extruder_count = std::min<int>(static_cast<int>(extruder_status.size()), 0xF);
        device_extruder["state"] = extruder_count | (current_extruder_id << 4);
        device_extruder["info"] = nlohmann::json::array();

        auto encoded_temperature = [](const nlohmann::json& status, const char* key) {
            if (!status.contains(key) || !status[key].is_number()) {
                return 0;
            }
            const double temperature = status[key].get<double>();
            return std::clamp(static_cast<int>(temperature + 0.5), 0, 65535);
        };

        for (const auto& [extruder_id, status] : extruder_status) {
            const int current_temperature = encoded_temperature(status, "temperature");
            const int target_temperature  = encoded_temperature(status, "target");
            device_extruder["info"].push_back({
                {"id", extruder_id},
                {"filam_bak", nlohmann::json::array()},
                {"info", 1 << 3}, // The configured Moonraker extruder has a toolhead.
                {"temp", current_temperature | (target_temperature << 16)},
                {"spre", 0},
                {"snow", 0},
                {"star", 0},
                {"stat", 0},
                {"hnow", 0},
            });
        }

        payload["print"]["cfg"]  = "";
        payload["print"]["fun"]  = "";
        payload["print"]["aux"]  = "";
        payload["print"]["stat"] = "";

        // External-spool placeholders. Moonraker reports the extruders but no external-spool
        // filament, so emit one empty native virtual tray per extruder (id = 255 - extruder_id).
        // Emitting vir_slot makes the parser grow vt_slot and set ams_support_virtual_tray, giving
        // every extruder a load slot instead of only the main one. Ids come from the extruder_status
        // map, so a non-contiguous extruder set keeps its id mapping (the parser fills the holes
        // with placeholders) rather than shifting every slot down.
        auto& vir_slot = payload["print"]["vir_slot"];
        vir_slot       = nlohmann::json::array();
        for (const auto& entry : extruder_status) {
            if (entry.first < 0 || entry.first > VIRTUAL_TRAY_MAIN_ID) {
                continue;
            }
            vir_slot.push_back({{"id", std::to_string(VIRTUAL_TRAY_MAIN_ID - entry.first)}});
        }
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
        if (status_cache["print_stats"]["filename"].is_string()) {
            const std::string filename = status_cache["print_stats"]["filename"].get<std::string>();
            payload["print"]["task_id"] = filename;
            // why: url is resolved by refresh_thumbnail_url() off this lock - the lookup is a blocking
            // HTTP round-trip and this builder runs on the ws thread holding payload_mutex.
            if (thumbnail_filename == filename && !thumbnail_url.empty())
                payload["print"]["thumbnail_url"] = thumbnail_url;
        }
    }

    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("info") &&
        status_cache["print_stats"]["info"].contains("current_layer") && status_cache["print_stats"]["info"]["current_layer"].is_number()) {
        payload["print"]["layer_num"] = status_cache["print_stats"]["info"]["current_layer"];
    }
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("info") &&
        status_cache["print_stats"]["info"].contains("total_layer") && status_cache["print_stats"]["info"]["total_layer"].is_number()) {
        payload["print"]["total_layer_num"] = status_cache["print_stats"]["info"]["total_layer"];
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

    // why: total_duration and print_duration are both elapsed counters; their difference is overhead, not ETA.
    if (status_cache.contains("print_stats") && status_cache["print_stats"].contains("print_duration") &&
        status_cache["print_stats"]["print_duration"].is_number() && status_cache.contains("virtual_sdcard") &&
        status_cache["virtual_sdcard"].contains("progress") && status_cache["virtual_sdcard"]["progress"].is_number()) {
        const double elapsed  = status_cache["print_stats"]["print_duration"].get<double>();
        const double progress = status_cache["virtual_sdcard"]["progress"].get<double>();
        // why: progress is file position and starts before the print, so ETA is garbage below 2%.
        if (elapsed >= 0.0 && progress >= 0.02) {
            const auto remaining_minutes = std::max(0, static_cast<int>((elapsed * (1.0 - progress) / progress) / 60.0));
            payload["print"]["mc_remaining_time"] = remaining_minutes;
        }
    }

    const auto now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    payload["t_utc"] = now_ms;

    return payload;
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

void MoonrakerPrinterAgent::dispatch_message(const std::string& dev_id, const std::string& payload)
{
    OnMessageFn   local_fn;
    OnMessageFn   cloud_fn;
    QueueOnMainFn queue_fn;
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        local_fn = on_local_message_fn;
        cloud_fn = on_message_fn;
        queue_fn = queue_on_main_fn;
    }

    if (!local_fn && !cloud_fn) {
        BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: dispatch_message - no message callback registered!";
        return;
    }

    auto dispatch = [dev_id, payload, local_fn, cloud_fn]() {
        if (local_fn) {
            local_fn(dev_id, payload);
            return;
        }
        if (cloud_fn) {
            cloud_fn(dev_id, payload);
        }
    };

    if (queue_fn) {
        queue_fn(dispatch);
    } else {
        dispatch();
    }
}

bool MoonrakerPrinterAgent::upload_gcode(const std::string& local_path,
                                         const std::string& filename,
                                         const ConnectionSettings& connection,
                                         OnUpdateStatusFn   update_fn,
                                         WasCancelledFn     cancel_fn)
{
    namespace fs = boost::filesystem;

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
    http.form_add("root", "gcodes") // Upload to gcodes directory
        .form_add("print", "false") // Don't auto-start print
        .form_add_file("file", source_path.string(), safe_filename)
        .timeout_connect(5)
        .timeout_max(300) // 5 minutes for large files
        .on_complete([&](std::string body, unsigned status) {
            (void) body;
            (void) status;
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

    int         result = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
    std::string error_msg;
    std::string advertised_model;
    bool        identity_fetched = false;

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
            device_info.dev_name         = fetched_info.dev_name.empty() ? dev_id : fetched_info.dev_name;
            device_info.version          = fetched_info.version;
            device_info.klippy_state     = fetched_info.klippy_state;
            device_info.nozzle_diameter  = fetched_info.nozzle_diameter;
            device_info.advertised_model = fetched_info.advertised_model;
            device_info.identity_fetched = fetched_info.identity_fetched;
            advertised_model             = device_info.advertised_model;
            identity_fetched             = device_info.identity_fetched;
        }

// Orca todo: disable websocket for now, as we don't use MonitorPanel for Moonraker printers yet
#if 1
        // Query initial status
        nlohmann::json initial_status;
        if (query_printer_status(connection, initial_status, error_msg, is_stale)) {
            // Under payload_mutex, the lock connect_printer clears the cache under, so a superseded
            // connection never writes into the next connection's cache. (Taking connect_mutex here
            // would invert the payload_mutex -> connect_mutex order the websocket thread's payload
            // builder already uses through snapshot_device_info().)
            std::lock_guard<std::recursive_mutex> lock(payload_mutex);
            if (is_stale()) {
                return;
            }
            update_status_cache(initial_status);
            BOOST_LOG_TRIVIAL(info) << "MoonrakerPrinterAgent: Initial status queried successfully";
        } else if (!is_stale()) {
            BOOST_LOG_TRIVIAL(warning) << "MoonrakerPrinterAgent: Initial status query failed: " << error_msg;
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
            // Announce the printer's own model on the GUI thread before any connected callback opens
            // a dialog that reads it. The ticket makes a newer connection or a destroyed agent win.
            if (identity_fetched) {
                QueueOnMainFn queue_fn;
                {
                    std::lock_guard<std::recursive_mutex> state_lock(state_mutex);
                    queue_fn = queue_on_main_fn;
                }
                if (queue_fn) {
                    const std::shared_ptr<std::atomic<uint64_t>> token  = model_apply_generation;
                    const uint64_t                               ticket = ++*token;
                    queue_fn([dev_id, advertised_model, token, ticket]() {
                        if (token->load() != ticket)
                            return;
                        apply_printer_identity(dev_id, advertised_model);
                    });
                }
            }
            dispatch_local_connect(ConnectStatusOk, dev_id, "0");
            dispatch_printer_connected(dev_id);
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

std::string MoonrakerPrinterAgent::join_url(const std::string& base_url, const std::string& path) const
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
