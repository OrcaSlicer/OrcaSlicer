#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "slic3r/Utils/ICameraSignalingChannel.hpp"
#include "slic3r/Utils/OrcaCloudServiceAgent.hpp"
#include "slic3r/Utils/OrcaCloudSignalingChannel.hpp"
#include "orca_cloud_test_utils.hpp"
#include "test_utils.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <slic3r/Utils/ICloudServiceAgent.hpp>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r {

struct OrcaCloudSignalingChannelTestAccess
{
    using Endpoint = OrcaCloudSignalingChannel::Endpoint;

    static void set_reconnect_delays(OrcaCloudSignalingChannel& channel, std::chrono::milliseconds first,
                                     std::chrono::milliseconds max)
    {
        channel.m_reconnect_delay     = first;
        channel.m_reconnect_delay_max = max;
    }

    static void set_open_timeout(OrcaCloudSignalingChannel& channel, std::chrono::milliseconds timeout)
    {
        channel.m_open_timeout = timeout;
    }

    static std::optional<Endpoint> parse_endpoint(const std::string& url)
    {
        return OrcaCloudSignalingChannel::parse_endpoint(url);
    }

    static void set_on_reconnect_wait(OrcaCloudSignalingChannel& channel, std::function<void(std::chrono::milliseconds)> on_wait)
    {
        channel.m_on_reconnect_wait = std::move(on_wait);
    }

    static void set_now(OrcaCloudSignalingChannel& channel, std::function<std::chrono::steady_clock::time_point()> now)
    {
        channel.m_now = std::move(now);
    }

    static void set_on_write_started(OrcaCloudSignalingChannel& channel, std::function<void(std::size_t)> on_write)
    {
        channel.m_on_write_started = std::move(on_write);
    }

    using CloseTrace = OrcaCloudSignalingChannel::CloseTrace;

    static const CloseTrace& close_trace(const OrcaCloudSignalingChannel& channel) { return channel.m_close_trace; }

    static void set_simulate_delayed_write_completion(OrcaCloudSignalingChannel& channel, bool simulate)
    {
        channel.m_simulate_delayed_write_completion = simulate;
    }

    static void set_negotiated(OrcaCloudSignalingChannel& channel, bool negotiated)
    {
        std::lock_guard<std::mutex> lock(channel.m_mutex);
        channel.m_negotiated = negotiated;
    }
};

} // namespace Slic3r

using namespace Slic3r;
using namespace std::chrono_literals;
namespace beast     = boost::beast;
namespace http      = boost::beast::http;
namespace websocket = boost::beast::websocket;
using boost::asio::ip::tcp;

namespace {

constexpr auto WAIT = 5s;
// Another never-expiring access token, as a refresh returns it.
constexpr const char* REFRESHED_JWT = "eyJhbGciOiJub25lIn0.eyJleHAiOjQxMDI0NDQ4MDAsImp0aSI6InJlZnJlc2hlZCJ9.sig";

// What close()'s peer-closed write did, as one line for an expectation about the webrtc.closed
// frame. delivery is unknown for an attempted write: the frame can still be aborted or lost in
// the network, so a local success does not promise the Cloud received it.
std::string describe_close_trace(const OrcaCloudSignalingChannelTestAccess::CloseTrace& trace)
{
    using Outcome = OrcaCloudSignalingChannelTestAccess::CloseTrace::Outcome;
    switch (trace.outcome) {
    case Outcome::not_requested: return "outcome=not_attempted reason=no_offer_sent";
    case Outcome::no_socket: return "outcome=socket_unavailable reason=no_socket";
    case Outcome::handler_not_reached: return "outcome=not_attempted reason=handler_not_run";
    case Outcome::socket_unavailable:
        return std::string("outcome=socket_unavailable reason=") + (trace.ended ? "ended" : "not_opened") +
               " opened=" + (trace.opened ? "1" : "0") + " ended=" + (trace.ended ? "1" : "0");
    case Outcome::busy:
        return "outcome=busy writing=" + std::to_string(trace.writing ? 1 : 0) + " outbox=" + std::to_string(trace.outbox) +
               " delivery=unknown";
    case Outcome::initiation_attempted: return "outcome=initiation_attempted delivery=unknown";
    case Outcome::write_started:
        if (!trace.completion_seen)
            return "outcome=completion_not_observed delivery=unknown";
        if (!trace.error)
            return "outcome=local_write_success bytes=" + std::to_string(trace.bytes) + " delivery=unknown";
        if (trace.error == boost::asio::error::operation_aborted)
            return "outcome=operation_aborted bytes=" + std::to_string(trace.bytes) + " delivery=unknown";
        return "outcome=non_abort_error error=" + trace.error.message() + " bytes=" + std::to_string(trace.bytes) +
               " delivery=unknown";
    }
    return "outcome=unknown";
}

// State that another thread changes, and a bounded wait for it to reach a condition.
class WatchedState
{
protected:
    template<class Change> void record(Change change)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        change();
        m_changed.notify_all();
    }

    template<class Predicate> bool wait(Predicate predicate)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, WAIT, predicate);
    }

    mutable std::mutex      m_mutex;
    std::condition_variable m_changed;
};

// A loopback Cloud for the camera signaling channel, in plain HTTP. It mints live tokens
// at POST .../live-token, refreshes the sign-in at POST /auth/v1/token, and accepts the
// .../camera/live WebSocket. It records what each request and socket received, replies to
// an offer as the printer would, can hold any kind of request unanswered, and can drop a
// socket the way Cloudflare's edge does: the TCP connection ends with no WebSocket close
// frame.
class FakeCameraCloud : WatchedState
{
public:
    // Requests the Cloud can hold unanswered: received, counted, and left waiting.
    enum class Hold { Upgrades, TokenRequests, Refreshes };

    FakeCameraCloud() : m_acceptor(m_io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0))
    {
        m_accept_thread = std::thread([this] { accept_loop(); });
    }

    ~FakeCameraCloud()
    {
        record([this] {
            m_stopping = true;
            for (const auto& socket : m_sockets)
                shut_down(*socket);
        });
        // Wakes the blocking accept so the loop sees m_stopping.
        boost::system::error_code ec;
        tcp::socket               wake(m_io);
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_accept_thread.join();
        for (std::thread& thread : m_threads)
            thread.join();
    }

    std::string url() const { return "http://127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port()); }

    void set_mint_status(http::status status)
    {
        record([&] { m_mint_status = status; });
    }

    // A live-token request with this access token is refused as unauthorized.
    void reject_access_token(std::string token)
    {
        record([&] { m_rejected_tokens.insert(std::move(token)); });
    }

    // The session a refresh of the sign-in returns.
    void set_refreshed_session(nlohmann::json session)
    {
        record([&] { m_refreshed_session = std::move(session); });
    }

    // Answers a refresh with this status instead: 503 for a transient failure, 400 for a rejection.
    void set_refresh_status(http::status status)
    {
        record([&] { m_refresh_status = status; });
    }

    void hold(Hold kind, bool held)
    {
        record([&] { held_flag(kind) = held; });
    }

    // Lets every held request and paused socket go, so nothing a test leaves held keeps a client
    // thread waiting.
    void release_all()
    {
        record([&] {
            m_hold_upgrades = m_hold_token_requests = m_hold_refreshes = false;
            for (const auto& socket : m_sockets)
                socket->paused = false;
        });
    }

    // The frame each socket sends back when it receives a webrtc.offer; none while null.
    void reply_to_offers(nlohmann::json reply)
    {
        record([&] { m_offer_reply = std::move(reply); });
    }

    // While paused, the socket's frames are left unread, so a large write can't complete. A read
    // already under way finishes first; wait_for_parked() says when the socket reads no more.
    void pause_reading(size_t index, bool paused)
    {
        record([&] {
            if (index < m_sockets.size())
                m_sockets[index]->paused = paused;
        });
    }

    bool wait_for_upgrade_requests(size_t count) { return wait([&] { return m_upgrade_requests >= count; }); }
    bool wait_for_mints(size_t count) { return wait([&] { return m_mints.size() >= count; }); }
    bool wait_for_refreshes(size_t count) { return wait([&] { return m_refresh_bodies.size() >= count; }); }
    bool wait_for_sockets(size_t count) { return wait([&] { return m_sockets.size() >= count; }); }
    bool wait_for_closed(size_t index) { return wait([&] { return index < m_sockets.size() && m_sockets[index]->closed; }); }
    bool wait_for_parked(size_t index) { return wait([&] { return index < m_sockets.size() && m_sockets[index]->parked; }); }

    size_t mints() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_mints.size();
    }

    size_t refreshes() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_refresh_bodies.size();
    }

    // The body of each refresh request, in order.
    std::vector<std::string> refresh_bodies() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_refresh_bodies;
    }

    // The Authorization header of each live-token request, in order.
    std::vector<std::string> mint_authorizations() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<std::string> authorizations;
        for (const Mint& mint : m_mints)
            authorizations.push_back(mint.authorization);
        return authorizations;
    }

    std::string last_mint_authorization() const
    {
        const std::vector<std::string> authorizations = mint_authorizations();
        return authorizations.empty() ? std::string{} : authorizations.back();
    }

    // A header of the latest live-token request.
    std::string last_mint_header(http::field field) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_mints.empty())
            return {};
        return field == http::field::content_type ? m_mints.back().content_type : m_mints.back().host;
    }

    size_t socket_count() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_sockets.size();
    }

    // The first text frame of `type` that socket `index` received, or null after a timeout.
    nlohmann::json wait_for_frame(size_t index, const std::string& type)
    {
        nlohmann::json found;
        wait([&] {
            if (index >= m_sockets.size())
                return false;
            for (const nlohmann::json& frame : m_sockets[index]->frames)
                if (frame.value("type", "") == type) {
                    found = frame;
                    return true;
                }
            return false;
        });
        return found;
    }

    std::vector<nlohmann::json> frames(size_t index) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return index < m_sockets.size() ? m_sockets[index]->frames : std::vector<nlohmann::json>{};
    }

    size_t frame_count(size_t index, const std::string& type) const
    {
        size_t count = 0;
        for (const nlohmann::json& frame : frames(index))
            count += frame.value("type", "") == type ? 1 : 0;
        return count;
    }

    std::string target(size_t index) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return index < m_sockets.size() ? m_sockets[index]->target : std::string{};
    }

    // Ends socket `index` with a TCP FIN and no WebSocket close frame.
    void drop(size_t index)
    {
        if (std::shared_ptr<Socket> socket = socket_at(index))
            shut_down(*socket);
    }

private:
    struct Socket
    {
        explicit Socket(tcp::socket socket) : ws(std::move(socket)) {}
        websocket::stream<tcp::socket> ws;
        std::string                    target;
        std::vector<nlohmann::json>    frames;
        bool                           closed{false};
        bool                           paused{false};
        bool                           parked{false}; // paused, and between reads
    };
    struct Mint
    {
        std::string authorization;
        std::string content_type;
        std::string host;
    };

    bool& held_flag(Hold kind)
    {
        switch (kind) {
        case Hold::Upgrades: return m_hold_upgrades;
        case Hold::TokenRequests: return m_hold_token_requests;
        case Hold::Refreshes: break;
        }
        return m_hold_refreshes;
    }

    std::shared_ptr<Socket> socket_at(size_t index)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return index < m_sockets.size() ? m_sockets[index] : nullptr;
    }

    static void shut_down(Socket& socket)
    {
        boost::system::error_code ec;
        beast::get_lowest_layer(socket.ws).shutdown(tcp::socket::shutdown_both, ec);
    }

    // Records a request with `count_it`, then waits, with no time limit, while `kind` is held:
    // a held request stays held until the test lets it go. False when the Cloud is stopping.
    template<class Count> bool receive(Hold kind, Count count_it)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        count_it();
        m_changed.notify_all();
        m_changed.wait(lock, [&] { return !held_flag(kind) || m_stopping; });
        return !m_stopping;
    }

    void accept_loop()
    {
        for (;;) {
            tcp::socket               socket(m_io);
            boost::system::error_code ec;
            m_acceptor.accept(socket, ec);
            std::lock_guard<std::mutex> lock(m_mutex);
            if (ec || m_stopping)
                return;
            m_threads.emplace_back([this, socket = std::move(socket)]() mutable { serve(std::move(socket)); });
        }
    }

    // Answers one request: a live-token mint, a refresh, or the camera socket's upgrade. Each
    // connection carries one request, so no idle keep-alive connection holds its thread when
    // the Cloud shuts down.
    void serve(tcp::socket socket)
    {
        beast::flat_buffer               buffer;
        http::request<http::string_body> request;
        boost::system::error_code        ec;
        http::read(socket, buffer, request, ec);
        if (ec)
            return;
        if (websocket::is_upgrade(request)) {
            if (receive(Hold::Upgrades, [&] { ++m_upgrade_requests; }))
                serve_websocket(std::move(socket), request);
            return;
        }
        http::response<http::string_body> response;
        const std::string                 target(request.target());
        if (target.rfind("/auth/v1/token", 0) == 0) {
            if (!receive(Hold::Refreshes, [&] { m_refresh_bodies.push_back(request.body()); }))
                return;
            record([&] {
                const http::status status = m_refresh_status ? *m_refresh_status :
                                            m_refreshed_session.is_object() ? http::status::ok : http::status::bad_request;
                response.result(status);
                response.body() = status == http::status::ok ? m_refreshed_session.dump() : R"({"error":"invalid_grant"})";
            });
        } else {
            Mint mint{std::string(request[http::field::authorization]), std::string(request[http::field::content_type]),
                      std::string(request[http::field::host])};
            if (!receive(Hold::TokenRequests, [&] { m_mints.push_back(mint); }))
                return;
            record([&] {
                if (mint.authorization.rfind("Bearer ", 0) == 0 && m_rejected_tokens.count(mint.authorization.substr(7))) {
                    response.result(http::status::unauthorized);
                    response.body() = R"({"error":"unauthorized"})";
                    return;
                }
                response.result(m_mint_status);
                if (m_mint_status == http::status::ok) {
                    const nlohmann::json ice_servers = nlohmann::json::array({{{"urls", "stun:stun.example.test:3478"}}});
                    response.body() = nlohmann::json{{"token", "live-" + std::to_string(m_mints.size())},
                                                     {"expires_at", 4102444800},
                                                     {"ice_servers", ice_servers}}
                                          .dump();
                } else {
                    response.body() = R"({"error":"unavailable"})";
                }
            });
        }
        response.version(request.version());
        response.set(http::field::content_type, "application/json");
        response.keep_alive(false);
        response.prepare_payload();
        http::write(socket, response, ec);
    }

    // Every read and write on a socket's stream runs on this thread: a Beast stream takes no
    // concurrent operations.
    void serve_websocket(tcp::socket socket, const http::request<http::string_body>& request)
    {
        auto                      entry = std::make_shared<Socket>(std::move(socket));
        boost::system::error_code ec;
        entry->ws.accept(request, ec);
        if (ec)
            return;
        entry->ws.text(true);
        entry->ws.read_message_max(0); // the tests' largest offer is far above Beast's default limit
        record([&] {
            entry->target = std::string(request.target());
            m_sockets.push_back(entry);
            if (m_stopping)
                shut_down(*entry);
        });
        for (;;) {
            {
                // A paused socket stays unread for as long as the test pauses it.
                std::unique_lock<std::mutex> lock(m_mutex);
                entry->parked = entry->paused;
                m_changed.notify_all();
                m_changed.wait(lock, [&] { return !entry->paused || m_stopping; });
                entry->parked = false;
            }
            beast::flat_buffer frame;
            entry->ws.read(frame, ec);
            if (ec)
                break;
            nlohmann::json message = nlohmann::json::parse(beast::buffers_to_string(frame.data()), nullptr, false);
            if (!message.is_object())
                message = nlohmann::json::object();
            nlohmann::json reply;
            record([&] {
                entry->frames.push_back(message);
                if (message.value("type", "") == "webrtc.offer")
                    reply = m_offer_reply;
            });
            if (!reply.is_null())
                entry->ws.write(boost::asio::buffer(reply.dump()), ec);
        }
        record([&] { entry->closed = true; });
    }

    boost::asio::io_context              m_io;
    tcp::acceptor                        m_acceptor;
    std::thread                          m_accept_thread;
    std::vector<std::thread>             m_threads;
    std::vector<std::shared_ptr<Socket>> m_sockets;
    nlohmann::json                       m_offer_reply;
    http::status                         m_mint_status{http::status::ok};
    std::set<std::string>                m_rejected_tokens;
    nlohmann::json                       m_refreshed_session;
    std::optional<http::status>          m_refresh_status;
    std::vector<std::string>             m_refresh_bodies;
    std::vector<Mint>                    m_mints;
    size_t                               m_upgrade_requests{0};
    bool                                 m_hold_upgrades{false};
    bool                                 m_hold_token_requests{false};
    bool                                 m_hold_refreshes{false};
    bool                                 m_stopping{false};
};

// What the channel reported through its callbacks, from its own thread.
class ChannelLog : WatchedState
{
public:
    void attach(ICameraSignalingChannel& channel)
    {
        channel.on_ready       = [this](std::vector<CameraIceServer>) { record([this] { ++m_ready; }); };
        channel.on_answer      = [this](std::string) { record([this] { ++m_answers; }); };
        channel.on_unavailable = [this](CameraUnavailableReason reason, std::string) {
            record([&] { m_unavailable.push_back(reason); });
        };
    }

    bool wait_ready() { return wait([&] { return m_ready > 0; }); }
    bool wait_answer() { return wait([&] { return m_answers > 0; }); }
    std::optional<CameraUnavailableReason> wait_unavailable()
    {
        if (!wait([&] { return !m_unavailable.empty(); }))
            return std::nullopt;
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_unavailable.front();
    }

    size_t ready_count() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_ready;
    }
    size_t unavailable_count() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_unavailable.size();
    }

private:
    size_t                               m_ready{0};
    size_t                               m_answers{0};
    std::vector<CameraUnavailableReason> m_unavailable;
};

// The waits the channel chose before reopening its socket.
class WaitLog : WatchedState
{
public:
    std::function<void(std::chrono::milliseconds)> recorder()
    {
        return [this](std::chrono::milliseconds wait) { record([&] { m_waits.push_back(wait); }); };
    }
    bool wait_for_count(size_t count) { return wait([&] { return m_waits.size() >= count; }); }
    std::vector<std::chrono::milliseconds> waits() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_waits;
    }

private:
    std::vector<std::chrono::milliseconds> m_waits;
};

// A clock for a socket's lifetime that moves only when the test advances it, so "a socket
// that stayed open" doesn't depend on scheduling.
class TestClock
{
public:
    std::function<std::chrono::steady_clock::time_point()> function() const
    {
        return [offset = m_offset_ms, base = m_base] { return base + std::chrono::milliseconds(offset->load()); };
    }
    void advance(std::chrono::milliseconds by) { m_offset_ms->fetch_add(by.count()); }

private:
    std::shared_ptr<std::atomic<long long>> m_offset_ms = std::make_shared<std::atomic<long long>>(0);
    std::chrono::steady_clock::time_point   m_base      = std::chrono::steady_clock::now();
};

// Holds whatever calls wait() until the test releases it.
struct Gate
{
    void wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        ++entered;
        changed.notify_all();
        changed.wait(lock, [&] { return released; });
    }
    bool wait_entered(int count)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, WAIT, [&] { return entered >= count; });
    }
    void release()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        changed.notify_all();
    }
    int calls()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return entered;
    }

    std::mutex              mutex;
    std::condition_variable changed;
    int                     entered  = 0;
    bool                    released = false;
};

// Lets go of everything the fake Cloud holds however a test ends. Declared after a future that
// waits on a held request, it runs first, so a failed assertion can't leave that future stranded.
struct ReleaseOnExit
{
    FakeCameraCloud& cloud;
    ~ReleaseOnExit() { cloud.release_all(); }
};

// Closes the channel on a thread of its own: true when close() returned within the bound. Then
// release runs whatever happened, so a held request or write can't leave the close stranded.
bool close_within(OrcaCloudSignalingChannel& channel, std::chrono::milliseconds bound, const std::function<void()>& release = {})
{
    auto       closing = std::async(std::launch::async, [&channel] { channel.close(); });
    const bool in_time = closing.wait_for(bound) == std::future_status::ready;
    if (release)
        release();
    closing.wait();
    return in_time;
}

// A signed-in agent whose API base URL is the fake Cloud, and a channel to a printer
// there. Members are declared so the channel goes first, then the agent it uses, then
// the Cloud.
struct SignalingFixture
{
    SignalingFixture()
    {
        agent = make_file_backed_agent(dir.path());
        agent->set_api_base_url(cloud.url());
        agent->set_auth_base_url(cloud.url());
        agent->set_on_http_error_fn([this](CloudEvent, unsigned, std::string) { http_errors.fetch_add(1); });
        REQUIRE(agent->set_user_session(nlohmann::json{{"access_token", FAR_FUTURE_JWT}, {"user_id", "user-1"}}, false));
        channel = std::make_unique<OrcaCloudSignalingChannel>(agent.get(), "printer-1");
        OrcaCloudSignalingChannelTestAccess::set_reconnect_delays(*channel, 20ms, 200ms);
        OrcaCloudSignalingChannelTestAccess::set_on_reconnect_wait(*channel, waits.recorder());
        OrcaCloudSignalingChannelTestAccess::set_now(*channel, clock.function());
        log.attach(*channel);
    }

    // Anything a test left held would keep the agent's refresh thread, which the agent joins,
    // or the channel's worker waiting.
    ~SignalingFixture() { cloud.release_all(); }

    // A session whose stored refresh token the fake Cloud's refresh answers.
    void sign_in_with_refresh_token()
    {
        REQUIRE(agent->set_user_session(
            nlohmann::json{{"access_token", FAR_FUTURE_JWT}, {"refresh_token", "refresh-1"}, {"user_id", "user-1"}}, false));
        cloud.set_refreshed_session({{"access_token", REFRESHED_JWT}, {"refresh_token", "refresh-2"}, {"user_id", "user-1"}});
    }

    // Opens the channel, and waits for the Cloud to accept its socket and for on_ready.
    void open_channel()
    {
        channel->open();
        REQUIRE(cloud.wait_for_sockets(1));
        REQUIRE(log.wait_ready());
    }

    // As open_channel(), then sends an offer, to which the Cloud replies with `reply`.
    void send_offer(nlohmann::json reply)
    {
        cloud.reply_to_offers(std::move(reply));
        open_channel();
        channel->send_offer("offer-sdp");
        REQUIRE(cloud.wait_for_frame(0, "webrtc.offer").is_object());
    }

    // As send_offer(), with the printer's answer for viewer-1.
    void negotiate()
    {
        send_offer({{"type", "webrtc.answer"}, {"viewer_id", "viewer-1"}, {"sdp", "answer-sdp"}});
        REQUIRE(log.wait_answer());
    }

    // As negotiate(), then the peer reports its data channel open.
    void connect_peer()
    {
        negotiate();
        channel->peer_connected();
        REQUIRE(cloud.wait_for_frame(0, "camera.mode").is_object());
    }

    // Loopback traffic must not go through a proxy configured in the environment. curl, which
    // the agent's refresh uses, reads no_proxy before NO_PROXY.
    ScopedEnvVar                               no_proxy{"no_proxy", "127.0.0.1"};
    FakeCameraCloud                            cloud;
    ScopedTemporaryDir                         dir{"orca-signaling"};
    std::unique_ptr<OrcaCloudServiceAgent>     agent;
    std::atomic<int>                           http_errors{0};
    ChannelLog                                 log;
    WaitLog                                    waits;
    TestClock                                  clock;
    std::unique_ptr<OrcaCloudSignalingChannel> channel;
};

std::vector<std::chrono::milliseconds> ms(std::initializer_list<long long> values)
{
    std::vector<std::chrono::milliseconds> result;
    for (long long value : values)
        result.emplace_back(value);
    return result;
}

} // namespace

TEST_CASE("The close trace formatter names how the peer-closed write ended", "[OrcaCloudSignalingChannel]")
{
    using Trace   = OrcaCloudSignalingChannelTestAccess::CloseTrace;
    using Outcome = Trace::Outcome;

    CHECK(describe_close_trace(Trace{Outcome::not_requested}) == "outcome=not_attempted reason=no_offer_sent");
    CHECK(describe_close_trace(Trace{Outcome::no_socket}) == "outcome=socket_unavailable reason=no_socket");
    CHECK(describe_close_trace(Trace{Outcome::handler_not_reached}) == "outcome=not_attempted reason=handler_not_run");

    Trace busy{Outcome::busy};
    busy.writing = true;
    busy.outbox  = 2;
    CHECK(describe_close_trace(busy) == "outcome=busy writing=1 outbox=2 delivery=unknown");

    Trace unavailable{Outcome::socket_unavailable};
    unavailable.opened = true;
    unavailable.ended  = true;
    CHECK(describe_close_trace(unavailable) == "outcome=socket_unavailable reason=ended opened=1 ended=1");

    CHECK(describe_close_trace(Trace{Outcome::write_started}) == "outcome=completion_not_observed delivery=unknown");
    CHECK(describe_close_trace(Trace{Outcome::initiation_attempted}) ==
          "outcome=initiation_attempted delivery=unknown");

    Trace local_success{Outcome::write_started};
    local_success.completion_seen = true;
    CHECK(describe_close_trace(local_success) == "outcome=local_write_success bytes=0 delivery=unknown");

    Trace aborted{Outcome::write_started};
    aborted.completion_seen = true;
    aborted.error           = boost::asio::error::make_error_code(boost::asio::error::operation_aborted);
    CHECK(describe_close_trace(aborted) == "outcome=operation_aborted bytes=0 delivery=unknown");

    Trace failed{Outcome::write_started};
    failed.completion_seen = true;
    failed.error           = boost::asio::error::make_error_code(boost::asio::error::timed_out);
    CHECK(describe_close_trace(failed).rfind("outcome=non_abort_error error=", 0) == 0);
}

TEST_CASE("The Cloud endpoint follows the API base URL's scheme, port and path", "[OrcaCloudSignalingChannel]")
{
    using Endpoint = OrcaCloudSignalingChannelTestAccess::Endpoint;
    const auto [url, expected] = GENERATE(table<std::string, std::optional<Endpoint>>({
        {"https://api.orcaslicer.com", Endpoint{true, "api.orcaslicer.com", "443", "api.orcaslicer.com", ""}},
        {"api.orcaslicer.com", Endpoint{true, "api.orcaslicer.com", "443", "api.orcaslicer.com", ""}},
        {"http://127.0.0.1:8787/", Endpoint{false, "127.0.0.1", "8787", "127.0.0.1:8787", ""}},
        {"https://[::1]:9443/cloud/", Endpoint{true, "::1", "9443", "[::1]:9443", "/cloud"}},
        {"http://localhost", Endpoint{false, "localhost", "80", "localhost", ""}},
        {"https://", std::nullopt},
    }));
    const std::optional<Endpoint> parsed = OrcaCloudSignalingChannelTestAccess::parse_endpoint(url);
    INFO(url);
    REQUIRE(parsed.has_value() == expected.has_value());
    if (!expected)
        return;
    CHECK(parsed->tls == expected->tls);
    CHECK(parsed->host == expected->host);
    CHECK(parsed->port == expected->port);
    CHECK(parsed->authority == expected->authority);
    CHECK(parsed->base_path == expected->base_path);
}

TEST_CASE_METHOD(SignalingFixture, "The live-token request carries the bearer, its content type and the host",
                 "[OrcaCloudSignalingChannel]")
{
    open_channel();

    CHECK(cloud.last_mint_authorization() == std::string("Bearer ") + FAR_FUTURE_JWT);
    CHECK(cloud.last_mint_header(http::field::content_type) == "application/json");
    CHECK(cloud.last_mint_header(http::field::host) == cloud.url().substr(std::string("http://").size()));
}

TEST_CASE_METHOD(SignalingFixture, "A signaling socket lost before the peer connects ends the session", "[OrcaCloudSignalingChannel]")
{
    negotiate();
    cloud.drop(0);

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::Closed);
    // Long enough for several reconnect delays: nothing reconnects.
    std::this_thread::sleep_for(300ms);
    CHECK(cloud.mints() == 1);
    CHECK(cloud.socket_count() == 1);
}

TEST_CASE_METHOD(SignalingFixture, "A connected peer is declared to the Cloud as a WebRTC viewer", "[OrcaCloudSignalingChannel]")
{
    connect_peer();

    const nlohmann::json mode = cloud.wait_for_frame(0, "camera.mode");
    REQUIRE(mode.is_object());
    CHECK(mode.value("transport", "") == "webrtc");
    // The socket that negotiated the peer already owns it, so it names none.
    CHECK_FALSE(mode.contains("viewer_id"));
}

TEST_CASE_METHOD(SignalingFixture, "A signaling socket lost after the peer connects is reopened and reattached to the peer",
                 "[OrcaCloudSignalingChannel]")
{
    connect_peer();
    cloud.drop(0);

    REQUIRE(cloud.wait_for_sockets(2));
    const nlohmann::json reattach = cloud.wait_for_frame(1, "camera.mode");
    REQUIRE(reattach.is_object());
    CHECK(reattach.value("transport", "") == "webrtc");
    CHECK(reattach.value("viewer_id", "") == "viewer-1");
    // It is the new socket's first frame, on a freshly minted live token.
    CHECK(cloud.frames(1).front().value("type", "") == "camera.mode");
    CHECK(cloud.target(1).find("token=live-2") != std::string::npos);
    // The consumer sees none of it, and no second peer is set up.
    CHECK(log.unavailable_count() == 0);
    CHECK(log.ready_count() == 1);
    CHECK(cloud.frame_count(1, "webrtc.offer") == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A lost signaling socket is retried until the Cloud mints a live token again",
                 "[OrcaCloudSignalingChannel]")
{
    connect_peer();
    cloud.set_mint_status(http::status::service_unavailable);
    cloud.drop(0);

    // The first mint opened socket 0; three more were refused.
    REQUIRE(cloud.wait_for_mints(4));
    CHECK(cloud.socket_count() == 1);
    cloud.set_mint_status(http::status::ok);

    REQUIRE(cloud.wait_for_sockets(2));
    const nlohmann::json reattach = cloud.wait_for_frame(1, "camera.mode");
    REQUIRE(reattach.is_object());
    CHECK(reattach.value("viewer_id", "") == "viewer-1");
    CHECK(log.unavailable_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "The wait before reopening doubles up to its cap", "[OrcaCloudSignalingChannel]")
{
    OrcaCloudSignalingChannelTestAccess::set_reconnect_delays(*channel, 100ms, 300ms);
    connect_peer();
    cloud.set_mint_status(http::status::service_unavailable);
    cloud.drop(0);

    REQUIRE(waits.wait_for_count(4));
    const auto chosen = waits.waits();
    CHECK(std::vector<std::chrono::milliseconds>(chosen.begin(), chosen.begin() + 4) == ms({100, 200, 300, 300}));
}

TEST_CASE_METHOD(SignalingFixture, "After a socket that stayed open, the wait before reopening starts over",
                 "[OrcaCloudSignalingChannel]")
{
    OrcaCloudSignalingChannelTestAccess::set_reconnect_delays(*channel, 100ms, 1s);
    connect_peer();
    // Sockets 0 and 1 close at once, which doubles the wait.
    cloud.drop(0);
    REQUIRE(cloud.wait_for_frame(1, "camera.mode").is_object());
    cloud.drop(1);
    REQUIRE(cloud.wait_for_frame(2, "camera.mode").is_object());
    // Socket 2 stays open past the cap, then the Cloud refuses to mint.
    clock.advance(2s);
    cloud.set_mint_status(http::status::service_unavailable);
    cloud.drop(2);

    REQUIRE(waits.wait_for_count(4));
    const auto chosen = waits.waits();
    CHECK(std::vector<std::chrono::milliseconds>(chosen.begin(), chosen.begin() + 4) == ms({100, 200, 100, 200}));
}

TEST_CASE_METHOD(SignalingFixture, "A socket that was slow to open but closed soon doesn't start the wait over",
                 "[OrcaCloudSignalingChannel]")
{
    OrcaCloudSignalingChannelTestAccess::set_reconnect_delays(*channel, 100ms, 1s);
    connect_peer();
    cloud.hold(FakeCameraCloud::Hold::Upgrades, true);
    cloud.drop(0);

    // Socket 1 takes longer to open than the cap, then closes at once.
    REQUIRE(cloud.wait_for_upgrade_requests(2));
    clock.advance(2s);
    cloud.hold(FakeCameraCloud::Hold::Upgrades, false);
    REQUIRE(cloud.wait_for_frame(1, "camera.mode").is_object());
    cloud.drop(1);

    REQUIRE(waits.wait_for_count(2));
    const auto chosen = waits.waits();
    CHECK(std::vector<std::chrono::milliseconds>(chosen.begin(), chosen.begin() + 2) == ms({100, 200}));
}

TEST_CASE_METHOD(SignalingFixture, "A reattach the Cloud refuses as unauthorized refreshes the sign-in and mints again",
                 "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    connect_peer();
    // The token is revoked although it hasn't expired.
    cloud.reject_access_token(FAR_FUTURE_JWT);
    cloud.drop(0);

    REQUIRE(cloud.wait_for_sockets(2));
    const nlohmann::json reattach = cloud.wait_for_frame(1, "camera.mode");
    REQUIRE(reattach.is_object());
    CHECK(reattach.value("viewer_id", "") == "viewer-1");
    CHECK(cloud.refreshes() == 1);
    const std::string old_bearer = std::string("Bearer ") + FAR_FUTURE_JWT;
    const std::string new_bearer = std::string("Bearer ") + REFRESHED_JWT;
    CHECK(cloud.mint_authorizations() == std::vector<std::string>{old_bearer, old_bearer, new_bearer});
    CHECK(log.unavailable_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A refreshed sign-in the Cloud refuses again ends the camera", "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    connect_peer();
    cloud.reject_access_token(FAR_FUTURE_JWT);
    cloud.reject_access_token(REFRESHED_JWT);
    cloud.drop(0);

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::SignInRefused);
    CHECK(cloud.refreshes() == 1);
    // The camera doesn't sign the user out.
    CHECK(http_errors.load() == 0);
    CHECK(agent->is_user_login());
}

TEST_CASE_METHOD(SignalingFixture, "A refresh the auth host rejects ends the camera without signing out",
                 "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    cloud.set_refresh_status(http::status::bad_request);
    connect_peer();
    cloud.reject_access_token(FAR_FUTURE_JWT);
    cloud.drop(0);

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::SignInRefused);
    CHECK(cloud.refreshes() == 1);
    CHECK(http_errors.load() == 0);
    CHECK(agent->is_user_login());
}

TEST_CASE_METHOD(SignalingFixture, "A sign-in with no refresh token ends the camera when the Cloud refuses it",
                 "[OrcaCloudSignalingChannel]")
{
    // The fixture's session has no refresh token, so the agent can't refresh it.
    connect_peer();
    cloud.reject_access_token(FAR_FUTURE_JWT);
    cloud.drop(0);

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::SignInRefused);
    std::this_thread::sleep_for(300ms);
    CHECK(cloud.mints() == 2);
    CHECK(cloud.socket_count() == 1);
    CHECK(cloud.refreshes() == 0);
    CHECK(http_errors.load() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A refresh that fails on the network is tried again later", "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    cloud.set_refresh_status(http::status::service_unavailable);
    connect_peer();
    cloud.reject_access_token(FAR_FUTURE_JWT);
    cloud.drop(0);

    // Each refusal costs a refresh and the agent's own retry; a second refusal shows the
    // channel went on.
    REQUIRE(cloud.wait_for_refreshes(3));
    REQUIRE(cloud.wait_for_mints(3));
    CHECK(log.unavailable_count() == 0);
    CHECK(http_errors.load() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A first session the Cloud refuses refreshes the sign-in and opens at once",
                 "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    cloud.reject_access_token(FAR_FUTURE_JWT);
    open_channel();

    CHECK(cloud.refreshes() == 1);
    CHECK(cloud.last_mint_authorization() == std::string("Bearer ") + REFRESHED_JWT);
    CHECK(log.ready_count() == 1);
    CHECK(log.unavailable_count() == 0);
    CHECK(waits.waits().empty());
}

TEST_CASE_METHOD(SignalingFixture, "A restored session with no access token yet is refreshed before the token request",
                 "[OrcaCloudSignalingChannel]")
{
    // As start() restores a stored session: the user and refresh token, no access token.
    REQUIRE(agent->set_user_session("", "user-1", "", "", "", "refresh-1", true));
    cloud.set_refreshed_session({{"access_token", REFRESHED_JWT}, {"refresh_token", "refresh-2"}, {"user_id", "user-1"}});
    open_channel();

    CHECK(cloud.refreshes() == 1);
    CHECK(cloud.mint_authorizations() == std::vector<std::string>{std::string("Bearer ") + REFRESHED_JWT});
}

TEST_CASE_METHOD(SignalingFixture, "Another account signed in ends the channel before a reattach", "[OrcaCloudSignalingChannel]")
{
    connect_peer();
    REQUIRE(agent->set_user_session(nlohmann::json{{"access_token", FAR_FUTURE_JWT}, {"user_id", "user-2"}}, false));
    cloud.drop(0);

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::Error);
    CHECK(cloud.mints() == 1);
}

TEST_CASE_METHOD(SignalingFixture, "A refresh for a token already replaced reports success without refreshing",
                 "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    CHECK(agent->refresh_after_unauthorized("a-token-since-replaced", "test") == RefreshResult::Success);
    CHECK(cloud.refreshes() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A refresh doesn't retry once a new token replaced the refused one",
                 "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    cloud.set_refresh_status(http::status::service_unavailable);
    cloud.hold(FakeCameraCloud::Hold::Refreshes, true);
    auto          refresh = std::async(std::launch::async,
                                       [this] { return agent->refresh_after_unauthorized(FAR_FUTURE_JWT, "test"); });
    ReleaseOnExit release{cloud};

    // The first attempt carries the session's refresh token. While it is held, a new token
    // arrives; then it fails on the network, and the retry finds the refused token replaced.
    REQUIRE(cloud.wait_for_refreshes(1));
    CHECK(cloud.refresh_bodies().front().find("refresh-1") != std::string::npos);
    REQUIRE(agent->set_user_session(
        nlohmann::json{{"access_token", REFRESHED_JWT}, {"refresh_token", "refresh-2"}, {"user_id", "user-1"}}, false));
    cloud.hold(FakeCameraCloud::Hold::Refreshes, false);

    REQUIRE(refresh.wait_for(WAIT) == std::future_status::ready);
    CHECK(refresh.get() == RefreshResult::Success);
    CHECK(cloud.refreshes() == 1);
}

TEST_CASE_METHOD(SignalingFixture, "Closing the channel tells the Cloud the viewer ended its peer", "[OrcaCloudSignalingChannel]")
{
    negotiate();
    // Its socket is open with a keepalive scheduled, which the close must not wait for.
    CHECK(close_within(*channel, 2s));

    REQUIRE(cloud.wait_for_closed(0));
    CHECK(cloud.frame_count(0, "webrtc.closed") == 1);
    CHECK(log.unavailable_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "Closing a channel that sent no offer tells the Cloud nothing", "[OrcaCloudSignalingChannel]")
{
    open_channel();
    channel->close();

    REQUIRE(cloud.wait_for_closed(0));
    CHECK(cloud.frame_count(0, "webrtc.closed") == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A printer whose camera is turned off is reported as disabled", "[OrcaCloudSignalingChannel]")
{
    send_offer({{"type", "webrtc.unavailable"}, {"reason", "disabled"}});

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::Disabled);
}

TEST_CASE_METHOD(SignalingFixture, "Closing the channel while it waits to reconnect returns at once", "[OrcaCloudSignalingChannel]")
{
    OrcaCloudSignalingChannelTestAccess::set_reconnect_delays(*channel, 10s, 10s);
    connect_peer();
    cloud.drop(0);
    REQUIRE(waits.wait_for_count(1));

    CHECK(close_within(*channel, 2s));
    CHECK(cloud.mints() == 1);
    CHECK(log.unavailable_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "Closing the channel while its socket is still opening returns at once",
                 "[OrcaCloudSignalingChannel]")
{
    cloud.hold(FakeCameraCloud::Hold::Upgrades, true);
    channel->open();
    REQUIRE(cloud.wait_for_upgrade_requests(1));

    CHECK(close_within(*channel, 2s, [&] { cloud.hold(FakeCameraCloud::Hold::Upgrades, false); }));
    // The session ended before its socket opened: no peer was ever set up.
    CHECK(log.ready_count() == 0);
    CHECK(log.unavailable_count() == 0);
    CHECK(cloud.socket_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "Closing the channel while its live-token request is unanswered cancels the request",
                 "[OrcaCloudSignalingChannel]")
{
    cloud.hold(FakeCameraCloud::Hold::TokenRequests, true);
    channel->open();
    REQUIRE(cloud.wait_for_mints(1));

    // curl looks for the cancel about once a second.
    CHECK(close_within(*channel, 3s, [&] { cloud.hold(FakeCameraCloud::Hold::TokenRequests, false); }));
    CHECK(log.ready_count() == 0);
    CHECK(log.unavailable_count() == 0);
    CHECK(cloud.socket_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A live-token request that takes too long ends the first session", "[OrcaCloudSignalingChannel]")
{
    cloud.hold(FakeCameraCloud::Hold::TokenRequests, true);
    OrcaCloudSignalingChannelTestAccess::set_open_timeout(*channel, 200ms);
    channel->open();

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::Error);
    CHECK(cloud.mints() == 1);
    CHECK(cloud.socket_count() == 0);
    CHECK(log.ready_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "A channel opened while signed out fails without a token request", "[OrcaCloudSignalingChannel]")
{
    REQUIRE(agent->user_logout(false) == 0);
    channel->open();

    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::Error);
    CHECK(cloud.mints() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "Closing the channel while the sign-in is being refreshed opens nothing more",
                 "[OrcaCloudSignalingChannel]")
{
    sign_in_with_refresh_token();
    connect_peer();
    cloud.reject_access_token(FAR_FUTURE_JWT);
    cloud.hold(FakeCameraCloud::Hold::Refreshes, true);
    cloud.drop(0);
    REQUIRE(cloud.wait_for_refreshes(1));
    const auto mints = cloud.mints();

    // The refresh runs on the channel's worker, so close() waits for it, then ends the channel.
    auto          closing = std::async(std::launch::async, [this] { channel->close(); });
    ReleaseOnExit release{cloud};
    CHECK(closing.wait_for(200ms) == std::future_status::timeout);
    cloud.hold(FakeCameraCloud::Hold::Refreshes, false);
    REQUIRE(closing.wait_for(WAIT) == std::future_status::ready);
    CHECK(cloud.mints() == mints);
    CHECK(log.unavailable_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "Closing the channel while a write is stuck returns at once", "[OrcaCloudSignalingChannel]")
{
    auto       started = std::make_shared<Gate>();
    constexpr std::size_t large = std::size_t(32) << 20;
    OrcaCloudSignalingChannelTestAccess::set_on_write_started(*channel, [started](std::size_t size) {
        if (size >= large) {
            std::lock_guard<std::mutex> lock(started->mutex);
            ++started->entered;
            started->changed.notify_all();
        }
    });
    negotiate();
    // The Cloud stops reading socket 0. A small frame lets a read already under way finish, so
    // the socket is parked between reads before an offer larger than any socket buffers is sent:
    // its write can't complete.
    cloud.pause_reading(0, true);
    channel->send_ice("candidate:1 1 udp 1 192.0.2.1 9 typ host", "0");
    REQUIRE(cloud.wait_for_parked(0));
    channel->send_offer(std::string(large, 'x'));
    REQUIRE(started->wait_entered(1));

    CHECK(close_within(*channel, 2s, [&] { cloud.pause_reading(0, false); }));
}

TEST_CASE_METHOD(SignalingFixture, "Closing the channel while a write's completion is unbooked drops the peer-closed frame",
                 "[OrcaCloudSignalingChannel]")
{
    // The seam leaves a completed write's bookkeeping undone: the offer reached the Cloud, but
    // `writing` stays set as it would while a real write were still in flight. close() then sees
    // a busy socket and drops the peer-closed frame; no kernel backlog is involved. Bounded close
    // has its own test; this one only checks the drop.
    OrcaCloudSignalingChannelTestAccess::set_simulate_delayed_write_completion(*channel, true);
    negotiate();

    channel->close();
    const auto& trace = OrcaCloudSignalingChannelTestAccess::close_trace(*channel);
    INFO(describe_close_trace(trace));
    CHECK(trace.outcome == OrcaCloudSignalingChannelTestAccess::CloseTrace::Outcome::busy);
    REQUIRE(cloud.wait_for_closed(0));
    CHECK(cloud.frame_count(0, "webrtc.closed") == 0);
    CHECK(log.unavailable_count() == 0);
}

TEST_CASE_METHOD(SignalingFixture, "Closing an idle socket with a negotiated peer starts the peer-closed frame",
                 "[OrcaCloudSignalingChannel]")
{
    open_channel();
    // send_offer is the production writer of m_negotiated; setting it here keeps this test on
    // the idle socket alone.
    OrcaCloudSignalingChannelTestAccess::set_negotiated(*channel, true);
    channel->close();

    const auto& trace = OrcaCloudSignalingChannelTestAccess::close_trace(*channel);
    INFO(describe_close_trace(trace));
    CHECK(trace.outcome == OrcaCloudSignalingChannelTestAccess::CloseTrace::Outcome::write_started);
    // The socket was idle, so the write was attempted. Its local end is not asserted: the close
    // right after can still abort it, and success does not mean the Cloud received the frame.
    CHECK(trace.completion_seen);
}

TEST_CASE_METHOD(SignalingFixture, "Closing a reattached channel tells the Cloud the viewer ended its peer",
                 "[OrcaCloudSignalingChannel]")
{
    connect_peer();
    cloud.drop(0);
    REQUIRE(cloud.wait_for_frame(1, "camera.mode").is_object());
    channel->close();

    // The frame is best-effort, and the camera.mode frame just written can leave the socket busy.
    INFO(describe_close_trace(OrcaCloudSignalingChannelTestAccess::close_trace(*channel)));
    REQUIRE(cloud.wait_for_closed(1));
    CHECK(cloud.frame_count(1, "webrtc.closed") == 1);
}

TEST_CASE_METHOD(SignalingFixture, "A reattach the Cloud refuses as not found ends the session", "[OrcaCloudSignalingChannel]")
{
    connect_peer();
    cloud.set_mint_status(http::status::not_found);
    cloud.drop(0);

    // The user lost access to the printer: the session ends as the web viewer's does,
    // instead of minting again every 30 s while the printer closes its end.
    const auto reason = log.wait_unavailable();
    REQUIRE(reason.has_value());
    CHECK(*reason == CameraUnavailableReason::Error);
    std::this_thread::sleep_for(300ms);
    CHECK(cloud.mints() == 2);
    CHECK(cloud.socket_count() == 1);
}
