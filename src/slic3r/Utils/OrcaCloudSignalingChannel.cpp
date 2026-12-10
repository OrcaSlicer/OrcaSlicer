#include "OrcaCloudSignalingChannel.hpp"

#include "AsyncWebsocket.hpp"
#include "Http.hpp"
#include "OrcaCloudServiceAgent.hpp"
#include "ICameraSignalingChannel.hpp"
#include "PrinterCommLogger.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r {

using boost::asio::ip::tcp;

// The Cloud closes a camera viewer socket that sends nothing for 180 s, and the
// signalling socket is otherwise silent once ICE has finished, so the channel
// sends the OPCP keepalive at the browsers' cadence. The Cloud matches the
// text byte for byte.
static constexpr std::chrono::seconds KEEPALIVE_INTERVAL{30};
static constexpr std::string_view KEEPALIVE_MESSAGE = R"({"type":"ping"})";
// Tells the Cloud this viewer ended its peer, so the printer closes its end now.
static constexpr std::string_view PEER_CLOSED_MESSAGE = R"({"type":"webrtc.closed"})";
// curl's connect phase for the live-token request: name lookup, TCP and TLS. close() can't cut
// it short, so it is kept short.
static constexpr long TOKEN_CONNECT_TIMEOUT_S = 5;

namespace {

using Done = std::function<void(boost::system::error_code)>;

// Returns the string at key, or "" if absent or not a string (JSON null included).
std::string json_string(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    return (it != object.end() && it->is_string()) ? it->get<std::string>() : std::string{};
}

// Declares the viewer's transport as WebRTC. A reopened socket names the peer it
// reattaches to; the socket that negotiated the peer names none.
std::string camera_mode_message(const std::string& viewer_id)
{
    nlohmann::json message{{"type", "camera.mode"}, {"transport", "webrtc"}};
    if (!viewer_id.empty())
        message["viewer_id"] = viewer_id;
    return message.dump();
}

std::vector<CameraIceServer> parse_ice_servers(const nlohmann::json& token_response)
{
    std::vector<CameraIceServer> ice_servers;
    if (token_response.contains("ice_servers") && token_response["ice_servers"].is_array()) {
        for (const auto& entry : token_response["ice_servers"]) {
            if (entry.is_string()) {
                ice_servers.push_back({entry.get<std::string>(), {}, {}});
            } else if (entry.is_object()) {
                // RTCIceServer.urls is "string | string[]" (Cloudflare
                // Realtime returns an array). Emit one CameraIceServer per
                // URL, sharing the credentials.
                const std::string username   = entry.value("username", std::string{});
                const std::string credential = entry.value("credential", std::string{});
                const auto        add_url    = [&](const nlohmann::json& url) {
                    if (url.is_string() && !url.get<std::string>().empty())
                        ice_servers.push_back({url.get<std::string>(), username, credential});
                };
                const auto urls = entry.find("urls");
                if (urls != entry.end()) {
                    if (urls->is_array()) {
                        for (const auto& url : *urls)
                            add_url(url);
                    } else {
                        add_url(*urls);
                    }
                }
            }
        }
    }
    // The Cloud omits ice_servers when it mints no TURN credentials. A peer
    // without a STUN server offers only its LAN addresses, which a printer on
    // another network cannot reach, so fall back to the public STUN servers
    // the OrcaCloud web client uses in that case.
    if (ice_servers.empty())
        ice_servers = {{"stun:stun.cloudflare.com:3478", {}, {}}, {"stun:stun.l.google.com:19302", {}, {}}};
    return ice_servers;
}


} // namespace

// ----------------------------------------------------------------------------
// The signaling WebSocket, on an io_context of its own. Every operation on it runs on
// that io_context's thread, so close() only ever posts there. Writes go through an
// outbox with one write in flight, as Beast requires, so no write blocks that thread.
// ----------------------------------------------------------------------------
struct OrcaCloudSignalingChannel::Socket {
    boost::asio::io_context   io_context;
    boost::asio::steady_timer keepalive{io_context};
    AsyncWebsocket            websocket;
    // Why the socket ended: the first error seen.
    std::string error;
    // fail() or end() has run; nothing more is started, and a completion that was already
    // queued, even a successful one, is ignored.
    bool ended = false;
    // When the upgrade completed, after which frames can be written.
    std::optional<std::chrono::steady_clock::time_point> opened_at;
    // What close()'s peer-closed write did, written on this socket's thread and copied out by
    // close() after the worker has joined. Starts as handler_not_reached: close() posted its
    // handler, but the I/O loop had already stopped, so it never ran.
    CloseTrace close_trace{CloseTrace::Outcome::handler_not_reached};
    // Test seams, copied from the channel.
    std::function<void(std::size_t)> on_write_started;
    bool                             simulate_delayed_write_completion = false;

    // tls: wss, with the Cloud's certificate checked against the system's and the platform's
    // root certificates.
    explicit Socket(bool tls) : websocket(io_context, tls, {}, TlsTrust::system_roots()) {}

    // Connects to one of the addresses, secures the connection over TLS and upgrades it to the
    // WebSocket at target, all within timeout.
    void async_open(const Endpoint& endpoint, const tcp::resolver::results_type& addresses, const std::string& target,
                    std::chrono::milliseconds timeout, Done done)
    {
        websocket.expires_after(timeout);
        websocket.lowest_layer().async_connect(addresses, [this, endpoint, target, done](boost::system::error_code ec,
                                                                                          const tcp::endpoint&) {
            if (ec)
                return done(ec);
            websocket.async_tls_handshake(endpoint.host, [this, endpoint, target, done](boost::system::error_code ec) {
                if (ec)
                    return done(ec);
                websocket.async_handshake(endpoint.authority, target, [this, done](boost::system::error_code ec) {
                    // An open socket stays up for as long as the Cloud keeps it.
                    if (!ec)
                        websocket.expires_never();
                    done(ec);
                });
            });
        });
    }

    // Ends the socket: every pending operation completes, so io_context.run() returns.
    void end()
    {
        ended = true;
        keepalive.cancel();
        websocket.close_socket();
    }
    void fail(const std::string& detail)
    {
        if (error.empty())
            error = detail;
        end();
    }
    // Runs the socket until it ends. A handler that throws fails the socket, and the pending
    // operations still complete.
    void run()
    {
        for (;;) {
            try {
                io_context.run();
                return;
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "signaling: session failed: " << e.what();
                fail(e.what());
                io_context.restart();
            }
        }
    }

    // Queues a text frame. A write error fails the socket. peer_close tags close()'s
    // best-effort peer-closed frame, whose outcome close()'s trace records.
    void send(std::string text, bool peer_close = false)
    {
        outbox.push_back(std::move(text));
        if (!writing)
            write_next(peer_close);
    }
    // Sends text only when the socket is open with nothing queued or being written, and records
    // what that attempt did. A started write is still aborted if the socket closes before the
    // kernel takes the frame, so nothing is promised about delivery. Behind a backlog the frame
    // couldn't be sent in time, so it is dropped rather than waited for.
    void send_if_idle(std::string text)
    {
        close_trace         = CloseTrace{};
        close_trace.opened  = opened_at.has_value();
        close_trace.ended   = ended;
        close_trace.writing = writing;
        close_trace.outbox  = outbox.size();
        if (!opened_at || ended || writing || !outbox.empty()) {
            close_trace.outcome = (opened_at && !ended) ? CloseTrace::Outcome::busy
                                                        : CloseTrace::Outcome::socket_unavailable;
            return;
        }
        // Reaching the write is an attempt, but not yet a started write: write_next replaces
        // this with write_started only once async_write has accepted the frame. A throw before
        // that (queue allocation, write hook) leaves the attempt visible.
        close_trace.outcome = CloseTrace::Outcome::initiation_attempted;
        send(std::move(text), true);
    }

private:
    void write_next(bool peer_close = false)
    {
        if (ended || outbox.empty())
            return;
        writing = true;
        if (on_write_started)
            on_write_started(outbox.front().size());
        websocket.async_write(outbox.front(), [this, peer_close](boost::system::error_code ec, std::size_t written) {
            // Recorded before the ended check below, which would otherwise leave a started
            // write's completion unseen.
            if (peer_close) {
                close_trace.completion_seen = true;
                close_trace.error           = ec;
                close_trace.bytes           = written;
            }
            // Test seam: a completion that succeeded on an open socket is left unbooked, so
            // `writing` stays set as it would while the write's handler had not run yet. The
            // write itself has completed; only its bookkeeping is simulated as late.
            if (simulate_delayed_write_completion && !ec && !ended)
                return;
            writing = false;
            if (ended)
                return;
            if (ec)
                return fail(ec.message());
            outbox.pop_front();
            write_next();
        });
        // Reaching here means async_write accepted the frame. Record the peer-closed frame as
        // initiated only now, so a throw above leaves the attempt unstarted.
        if (peer_close)
            close_trace.outcome = CloseTrace::Outcome::write_started;
    }

    std::deque<std::string> outbox;
    bool                    writing = false;
};

OrcaCloudSignalingChannel::OrcaCloudSignalingChannel(OrcaCloudServiceAgent* cloud, std::string dev_id)
    : m_cloud(cloud)
    , m_dev_id(std::move(dev_id))
{
}

OrcaCloudSignalingChannel::~OrcaCloudSignalingChannel()
{
    close();
}

void OrcaCloudSignalingChannel::open()
{
    bool expected = false;
    if (!m_open.compare_exchange_strong(expected, true))
        return;
    m_stop.store(false);
    m_thread = std::thread([this] { run(); });
}

void OrcaCloudSignalingChannel::close()
{
    m_stop.store(true);
    std::shared_ptr<Http>   request;
    std::shared_ptr<Socket> socket;
    bool                    negotiated = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        request    = m_request;
        socket     = m_socket;
        negotiated = m_negotiated;
    }
    m_wake.notify_all();
    if (request)
        request->cancel();
    if (socket) {
        // Ends the socket on its io_context's thread, which owns every operation on it, so
        // everything pending completes and the worker's run() returns. A session that installs
        // a socket after this point sees m_stop and never starts. Held weakly: if run() has
        // already returned the handler never runs, and must not keep the io_context alive.
        // When an offer went out, the Cloud is told the viewer ended its peer, best-effort:
        // nothing waits for the frame (Socket::send_if_idle), and its outcome is recorded in the
        // socket's close trace rather than logged here.
        boost::asio::post(socket->io_context, [weak = std::weak_ptr<Socket>(socket), negotiated] {
            const auto live = weak.lock();
            if (!live)
                return;
            if (negotiated)
                live->send_if_idle(std::string(PEER_CLOSED_MESSAGE));
            live->fail("closed");
        });
    }
    // The worker may be in a step that blocks (see the class comment); this waits for it.
    if (m_thread.joinable())
        m_thread.join();
    // The trace is written only on the socket's I/O thread, which has now stopped; the local
    // shared_ptr above keeps the socket alive for this last read. close() can run again (the
    // destructor calls it), and a repeat must not replace what the first close attempted.
    if (!m_close_trace_recorded) {
        if (!negotiated)
            m_close_trace = CloseTrace{CloseTrace::Outcome::not_requested};
        else if (socket)
            m_close_trace = socket->close_trace;
        else
            m_close_trace = CloseTrace{CloseTrace::Outcome::no_socket};
        m_close_trace_recorded = true;
    }
    m_open.store(false);
}

void OrcaCloudSignalingChannel::send_offer(std::string sdp)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_negotiated = true;
    }
    send_json(nlohmann::json{{"type", "webrtc.offer"}, {"sdp", std::move(sdp)}}.dump());
}

void OrcaCloudSignalingChannel::send_ice(std::string candidate, std::string mid)
{
    // OPCP takes a viewer's candidate only as an RTCIceCandidateInit object, the
    // form browsers produce with RTCIceCandidate.toJSON(); the Cloud forwards it
    // to the printer unchanged.
    send_json(nlohmann::json{{"type", "webrtc.ice"},
                             {"candidate", {{"candidate", std::move(candidate)}, {"sdpMid", std::move(mid)}}}}
                  .dump());
}

void OrcaCloudSignalingChannel::peer_connected()
{
    if (m_peer_connected.exchange(true))
        return;
    // From now on the Cloud leaves the printer's peer running when this socket
    // closes, as it does for the web client, instead of sending webrtc.closed.
    send_json(camera_mode_message({}));
}

// "https://api.example.com", "http://127.0.0.1:8787/prefix" or a bare host, which
// means https. An IPv6 literal is bracketed.
std::optional<OrcaCloudSignalingChannel::Endpoint> OrcaCloudSignalingChannel::parse_endpoint(const std::string& url)
{
    Endpoint    endpoint;
    std::string rest = url;
    if (rest.compare(0, 8, "https://") == 0) {
        rest.erase(0, 8);
    } else if (rest.compare(0, 7, "http://") == 0) {
        endpoint.tls = false;
        rest.erase(0, 7);
    }
    const size_t slash = rest.find('/');
    endpoint.authority = rest.substr(0, slash);
    endpoint.base_path = slash == std::string::npos ? std::string{} : rest.substr(slash);
    while (!endpoint.base_path.empty() && endpoint.base_path.back() == '/')
        endpoint.base_path.pop_back();

    const std::string& authority = endpoint.authority;
    size_t             port_colon;
    if (!authority.empty() && authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string::npos)
            return std::nullopt;
        endpoint.host = authority.substr(1, close - 1);
        port_colon    = authority.size() > close + 1 && authority[close + 1] == ':' ? close + 1 : std::string::npos;
    } else {
        port_colon    = authority.find(':');
        endpoint.host = authority.substr(0, port_colon);
    }
    endpoint.port = port_colon == std::string::npos ? std::string{} : authority.substr(port_colon + 1);
    if (endpoint.port.empty())
        endpoint.port = endpoint.tls ? "443" : "80";
    if (endpoint.host.empty())
        return std::nullopt;
    return endpoint;
}

void OrcaCloudSignalingChannel::unavailable(CameraUnavailableReason reason, std::string detail)
{
#ifdef ORCA_PRINTER_COMM_LOG
    const char* reason_name = "error";
    switch (reason) {
    case CameraUnavailableReason::Busy: reason_name = "busy"; break;
    case CameraUnavailableReason::Error: reason_name = "error"; break;
    case CameraUnavailableReason::Disabled: reason_name = "disabled"; break;
    case CameraUnavailableReason::Closed: reason_name = "closed"; break;
    case CameraUnavailableReason::SignInRefused: reason_name = "sign_in_refused"; break;
    }
    PrinterCommLogger::instance().log_event("video", "signaling_unavailable",
                                            {{"dev_id", m_dev_id}, {"reason", reason_name}, {"detail", detail}});
#endif
    if (on_unavailable)
        on_unavailable(reason, std::move(detail));
}

bool OrcaCloudSignalingChannel::wait_to_reconnect(std::chrono::milliseconds delay)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return !m_wake.wait_for(lock, delay, [this] { return m_stop.load(); });
}

std::chrono::steady_clock::time_point OrcaCloudSignalingChannel::now() const
{
    return m_now ? m_now() : std::chrono::steady_clock::now();
}

bool OrcaCloudSignalingChannel::install(const std::shared_ptr<Socket>& socket)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stop.load())
        return false;
    m_socket = socket;
    return true;
}

void OrcaCloudSignalingChannel::uninstall()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_socket.reset();
}

void OrcaCloudSignalingChannel::run()
{
    try {
        run_sessions();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "signaling: channel failed: " << e.what();
        if (!m_stop.load())
            unavailable(CameraUnavailableReason::Error, e.what());
    }
    m_open.store(false);
}

void OrcaCloudSignalingChannel::run_sessions()
{
    bool reattach = false;
    // A refresh succeeded and no token request has been accepted since: another refusal
    // then means the camera route refuses even a fresh sign-in, which no retry can fix.
    bool refreshed = false;
    // The wait before the next reopen. It starts at the first delay and doubles each time
    // up to the cap.
    auto next_delay = m_reconnect_delay;
    while (!m_stop.load()) {
        const SessionEnd end = run_session(reattach);
        if (m_stop.load())
            return;
        if (end.mint_status >= 200 && end.mint_status < 300)
            refreshed = false;
        if (end.unauthorized) {
            // Refusals no retry can fix end the camera only. It doesn't sign the user out: the
            // Slicer's own requests recover the sign-in, or not, under its usual policy.
            if (refreshed) {
                unavailable(CameraUnavailableReason::SignInRefused, "OrcaCloud refused the refreshed sign-in");
                return;
            }
            BOOST_LOG_TRIVIAL(info) << "signaling: OrcaCloud refused the sign-in; refreshing it";
            const RefreshResult refresh = m_cloud->refresh_after_unauthorized(end.rejected_token, "camera");
            if (m_stop.load())
                return; // close() came during the refresh
            if (refresh == RefreshResult::AuthRejected) {
                unavailable(CameraUnavailableReason::SignInRefused, "OrcaCloud rejected the sign-in");
                return;
            }
            refreshed = refresh == RefreshResult::Success;
            // The first session tries again at once with the new token; a reattach after the
            // usual wait.
            if (refreshed && !m_peer_connected.load())
                continue;
        }
        if (!m_peer_connected.load() || end.final) {
            // Nothing to keep, or nothing that could reattach: the consumer starts over if it
            // wants to.
            unavailable(end.reason, end.detail);
            return;
        }

        // A socket that stayed open as long as the longest wait starts the backoff over.
        if (end.open_for >= m_reconnect_delay_max)
            next_delay = m_reconnect_delay;
        const auto delay = std::min(next_delay, m_reconnect_delay_max);
        next_delay       = std::min(delay * 2, m_reconnect_delay_max);
        BOOST_LOG_TRIVIAL(info) << "signaling: connection lost (" << end.detail << "); peer kept, reconnecting in "
                                << delay.count() << " ms";
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "signaling_lost",
                                                                 {{"dev_id", m_dev_id}, {"detail", end.detail}}));
        if (m_on_reconnect_wait)
            m_on_reconnect_wait(delay);
        if (!wait_to_reconnect(delay))
            return;
        reattach = true;
    }
}

OrcaCloudSignalingChannel::SessionEnd OrcaCloudSignalingChannel::run_session(bool reattach)
{
    using Reason = CameraUnavailableReason;
    if (!m_cloud)
        return {Reason::Error, "OrcaCloud session is unavailable"};
    // The peer belongs to the account the first session was opened for. The token is read
    // with the account, so the check can't go stale before the token is used.
    if (!reattach)
        m_user_id = m_cloud->get_user_id();
    const std::optional<std::string> token = m_cloud->get_access_token_for(m_user_id);
    if (!token) {
        const bool signed_out = m_user_id.empty() || m_cloud->get_user_id().empty();
        return {Reason::Error, signed_out ? "Not signed in to OrcaCloud" : "Signed in to another OrcaCloud account", {}, 0, true};
    }
    if (token->empty()) // a session start() restored, whose token hasn't arrived yet
        return {Reason::Error, "No OrcaCloud access token yet", {}, 0, false, true, {}};
    const std::optional<Endpoint> endpoint = parse_endpoint(m_cloud->get_api_base_url());
    if (!endpoint)
        return {Reason::Error, "OrcaCloud API address is invalid"};

    const std::string printer_path = endpoint->base_path + "/api/v1/printers/" + Http::url_encode(m_dev_id);
    const std::string mint_url = (endpoint->tls ? "https://" : "http://") + endpoint->authority + printer_path + "/live-token";
    BOOST_LOG_TRIVIAL(info) << "signaling: POST " << mint_url << " (dev_id=" << m_dev_id << ")";

    unsigned    http_code = 0;
    std::string token_body;
    std::string request_error;
    {
        // curl counts the overall timeout in whole seconds, and takes 0 as none.
        const long timeout_s = std::max<long>(1, static_cast<long>((m_open_timeout.count() + 999) / 1000));
        auto       request   = std::make_shared<Http>(Http::post(mint_url));
        request->header("Authorization", "Bearer " + *token)
            .header("Content-Type", "application/json")
            .set_post_body(std::string("{}"))
            .tls_verify(true)
            .timeout_connect(TOKEN_CONNECT_TIMEOUT_S)
            .timeout_max(timeout_s)
            .on_complete([&http_code, &token_body](std::string body, unsigned status) {
                http_code  = status;
                token_body = std::move(body);
            })
            .on_error([&http_code, &token_body, &request_error](std::string body, std::string error, unsigned status) {
                http_code     = status;
                token_body    = std::move(body);
                request_error = std::move(error);
            });
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stop.load())
                return {Reason::Closed, "closed"};
            m_request = request;
        }
        // Clears m_request however perform_sync() ends, so close() never cancels a finished one.
        struct Release {
            OrcaCloudSignalingChannel& channel;
            ~Release()
            {
                std::lock_guard<std::mutex> lock(channel.m_mutex);
                channel.m_request.reset();
            }
        } release{*this};
        request->perform_sync();
    }
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "signaling_mint", {{"dev_id", m_dev_id}, {"status", http_code}}));
    if (m_stop.load())
        return {Reason::Closed, "closed"};
    if (http_code == 401)
        return {Reason::Error, "OrcaCloud refused the access token", {}, http_code, false, true, *token};
    if (http_code == 404) {
        // The user can no longer see this printer, because it was removed or no longer
        // shared. The Cloud closes the printer's peer too, so nothing could reattach, as
        // the web viewer's session also ends.
        return {Reason::Error, "Access to the printer's camera ended", {}, http_code, true};
    }
    const nlohmann::json token_response = nlohmann::json::parse(token_body, nullptr, false);
    if (http_code < 200 || http_code >= 300 || !token_response.is_object() || !token_response.contains("token") ||
        !token_response["token"].is_string()) {
        const std::string detail = http_code == 0 ? "Unable to request a camera live token: " + request_error :
                                                    "Unable to mint camera live token (HTTP " + std::to_string(http_code) + ")";
        return {Reason::Error, detail, {}, http_code};
    }

    const auto socket                         = std::make_shared<Socket>(endpoint->tls);
    socket->on_write_started                  = m_on_write_started;
    socket->simulate_delayed_write_completion = m_simulate_delayed_write_completion;
    // curl has just looked the same host up, so the system's cache usually answers this one.
    boost::system::error_code         lookup_error;
    const tcp::resolver::results_type addresses = tcp::resolver(socket->io_context).resolve(endpoint->host, endpoint->port,
                                                                                             lookup_error);
    if (lookup_error)
        return {Reason::Error, "Unable to look up " + endpoint->host + ": " + lookup_error.message(), {}, http_code};
    if (!install(socket))
        return {Reason::Closed, "closed", {}, http_code};
    socket->async_open(*endpoint, addresses,
                       printer_path + "/camera/live?token=" + Http::url_encode(token_response["token"].get<std::string>()),
                       m_open_timeout, [this, socket, reattach, &token_response](boost::system::error_code ec) {
                           if (ec == boost::beast::error::timeout)
                               return socket->fail("Timed out connecting to OrcaCloud");
                           if (ec)
                               return socket->fail(ec.message());
                           // close() has posted the end of this session while this completion
                           // was already queued.
                           if (m_stop.load() || socket->ended)
                               return;
                           socket->opened_at = now();
                           BOOST_LOG_TRIVIAL(info) << "signaling: websocket handshake ok" << (reattach ? " (reattaching)" : "");
                           PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
                               "video", "signaling_open", {{"dev_id", m_dev_id}, {"reattach", reattach}}));
                           if (reattach) {
                               // The peer outlived the previous socket. Naming it ties this
                               // socket to it again, so the Cloud can still close it, and keeps
                               // the viewer's WebRTC transport for the next drop.
                               socket->send(camera_mode_message(m_viewer_id));
                           } else if (on_ready) {
                               on_ready(parse_ice_servers(token_response));
                           }
                           schedule_keepalive(socket);
                           do_read(socket);
                       });
    socket->run();
    uninstall();
    // Read on the thread that ran the session's handlers.
    const auto open_for = socket->opened_at ? now() - *socket->opened_at : std::chrono::steady_clock::duration{};
    return {Reason::Closed, socket->error, open_for, http_code};
}

void OrcaCloudSignalingChannel::do_read(const std::shared_ptr<Socket>& socket)
{
    auto buffer = std::make_shared<boost::beast::flat_buffer>();
    socket->websocket.async_read(*buffer, [this, socket, buffer](boost::system::error_code ec, std::size_t) {
        if (ec) {
            socket->fail(ec.message());
            return; // do not re-arm; io_context.run() unwinds
        }
        // A frame queued just before the socket failed is neither acted on nor followed by
        // another read.
        if (socket->ended)
            return;
        const std::string raw = boost::beast::buffers_to_string(buffer->data());
        // A malformed or unexpectedly-shaped message must not tear down the
        // session: parse/dispatch is guarded.
        try {
            dispatch_message(nlohmann::json::parse(raw), raw);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "signaling: ignoring malformed message: " << e.what()
                                       << " raw=" << raw.substr(0, 256);
        }
        if (!m_stop.load())
            do_read(socket);
    });
}

void OrcaCloudSignalingChannel::schedule_keepalive(const std::shared_ptr<Socket>& socket)
{
    socket->keepalive.expires_after(KEEPALIVE_INTERVAL);
    socket->keepalive.async_wait([this, socket](boost::system::error_code ec) {
        // A completion queued before the socket failed can still arrive without an error, so
        // the socket's own state decides; re-arming then would keep io_context.run() going.
        if (ec || m_stop.load() || socket->ended)
            return;
        // A write error fails the socket through the outbox, which also cancels this timer.
        socket->send(std::string(KEEPALIVE_MESSAGE));
        schedule_keepalive(socket);
    });
}

#ifdef ORCA_PRINTER_COMM_LOG
// A signaling message as recorded in the capture. An SDP body is reduced to its size and an ICE
// candidate to its type (host, srflx, relay): they carry the session's ICE password and the
// host's addresses. Every other field is protocol and is kept.
static nlohmann::json signaling_record(const std::string& dev_id, const nlohmann::json& message)
{
    nlohmann::json body = message.is_object() ? message : nlohmann::json::object();
    const auto     sdp  = body.find("sdp");
    if (sdp != body.end() && sdp->is_string())
        *sdp = std::to_string(sdp->get<std::string>().size()) + " bytes";

    const auto summarize = [](nlohmann::json& candidate) {
        if (!candidate.is_string())
            return;
        const std::string text = candidate.get<std::string>();
        const size_t      typ  = text.find(" typ ");
        if (typ == std::string::npos) {
            candidate = "<candidate>";
            return;
        }
        const size_t start = typ + 5;
        const size_t end   = text.find(' ', start);
        candidate          = "typ " + text.substr(start, end == std::string::npos ? std::string::npos : end - start);
    };
    const auto candidate = body.find("candidate");
    if (candidate != body.end()) {
        const auto inner = candidate->is_object() ? candidate->find("candidate") : candidate->end();
        summarize(inner != candidate->end() ? *inner : *candidate);
    }
    return {{"dev_id", dev_id}, {"message", std::move(body)}};
}
#endif

void OrcaCloudSignalingChannel::dispatch_message(const nlohmann::json& message, const std::string& raw)
{
    const std::string type = json_string(message, "type");
    if (type == "pong")
        return; // the keepalive's reply, every 30 s; nothing to act on or log
    BOOST_LOG_TRIVIAL(info) << "signaling: recv type=" << type << " raw=" << raw.substr(0, 256);
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "signaling_recv", signaling_record(m_dev_id, message)));
    if (type == "webrtc.answer") {
        const std::string viewer_id = json_string(message, "viewer_id");
        if (!viewer_id.empty())
            m_viewer_id = viewer_id;
        const std::string sdp = json_string(message, "sdp");
        if (on_answer && !sdp.empty())
            on_answer(sdp);
    } else if (type == "webrtc.ice" && message.contains("candidate")) {
        // The peer may send "candidate" as a flat string or as a nested
        // RTCIceCandidateInit object { candidate, sdpMid, sdpMLineIndex }.
        const nlohmann::json& candidate = message["candidate"];
        std::string sdp_candidate;
        std::string mid = json_string(message, "sdpMid");
        if (candidate.is_string()) {
            sdp_candidate = candidate.get<std::string>();
        } else if (candidate.is_object()) {
            sdp_candidate = json_string(candidate, "candidate");
            std::string nested_mid = json_string(candidate, "sdpMid");
            if (!nested_mid.empty())
                mid = std::move(nested_mid);
        }
        if (on_ice && !sdp_candidate.empty())
            on_ice(sdp_candidate, mid);
    } else if (type == "webrtc.unavailable") {
        const std::string reason = json_string(message, "reason");
        unavailable(reason == "busy" ? CameraUnavailableReason::Busy
                                     : reason == "disabled" ? CameraUnavailableReason::Disabled
                                                            : CameraUnavailableReason::Error,
                    reason.empty() ? "error" : reason);
    }
}

void OrcaCloudSignalingChannel::send_json(const std::string& message)
{
    std::shared_ptr<Socket> socket;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        socket = m_socket;
    }
    if (!socket || m_stop.load())
        return;
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "signaling_send",
                                                             signaling_record(m_dev_id, nlohmann::json::parse(message, nullptr, false))));
    // Writes run on the socket's io_context thread, which also reads, so the stream sees
    // one operation of each kind at a time. Held weakly, as in close(); a frame for a
    // socket that isn't open yet, or has ended, is dropped.
    boost::asio::post(socket->io_context, [this, weak = std::weak_ptr<Socket>(socket), message] {
        const auto live = weak.lock();
        if (live && live->opened_at && !live->ended && !m_stop.load())
            live->send(message);
    });
}

} // namespace Slic3r
