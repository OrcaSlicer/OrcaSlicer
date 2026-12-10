#pragma once

#include "ICameraSignalingChannel.hpp"

#include <nlohmann/json_fwd.hpp>

#include <boost/system/error_code.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace Slic3r {

class Http;
class OrcaCloudServiceAgent;

// WebRTC signaling for one camera viewer through the OrcaCloud API: a live token
// from /api/v1/printers/{id}/live-token, then the /camera/live WebSocket.
//
// The socket is needed only to set the peer up; the video flows peer to peer. Once
// the consumer reports the peer connected, the channel declares the viewer's
// transport as WebRTC, which makes the Cloud keep the printer's peer when the socket
// closes. A lost socket is then reopened in the background and reattached to the
// peer by the Cloud's viewer_id, so a signaling drop never interrupts the video.
//
// close() runs on the GUI thread and joins the worker. The socket, its writes and the
// wait before a reconnect end at once, but three steps block the worker, and on a bad
// network close() waits for them: the live-token request until curl next looks for the
// cancel (about a second once connected, up to the connect timeout before that), the
// name lookup for the socket, and a sign-in refresh after the Cloud refused the token.
class OrcaCloudSignalingChannel : public ICameraSignalingChannel {
public:
    OrcaCloudSignalingChannel(OrcaCloudServiceAgent* cloud, std::string dev_id);
    ~OrcaCloudSignalingChannel() override;

    void open() override;
    void close() override;
    void send_offer(std::string sdp) override;
    void send_ice(std::string candidate, std::string mid) override;
    void peer_connected() override;

private:
    friend struct OrcaCloudSignalingChannelTestAccess;

    // The signaling WebSocket; defined in the .cpp.
    struct Socket;
    // Where the Cloud API lives, taken from the agent's API base URL.
    struct Endpoint {
        bool        tls = true;
        std::string host;      // for DNS, SNI and the certificate check
        std::string port;
        std::string authority; // host[:port] as written in the URL
        std::string base_path; // path prefix, without a trailing '/'
    };
    // How one session (live token, socket, reads) ended.
    struct SessionEnd {
        CameraUnavailableReason reason;
        std::string             detail;
        // How long the socket stayed open; zero if it never opened.
        std::chrono::steady_clock::duration open_for{};
        // The live-token request's HTTP status, 0 if none.
        unsigned mint_status = 0;
        // Nothing will reattach: the channel ends after this session, peer or not.
        bool final = false;
        // The Cloud refused the bearer, or the account had no token yet.
        bool unauthorized = false;
        // The bearer that session used, for the refresh to compare against. A secret: never logged.
        std::string rejected_token;
    };
    // What close()'s best-effort peer-closed write did, for a test to explain a missing
    // webrtc.closed frame. Fixed size, and free of payloads and identifiers.
    struct CloseTrace {
        enum class Outcome {
            not_requested,        // the session sent no offer, so close() sent nothing
            no_socket,            // close() found no socket to write to
            handler_not_reached,  // the posted close never ran: the socket's I/O loop had stopped
            socket_unavailable,   // the socket had not opened, or had already ended
            busy,                 // a write was in flight or queued, so the frame was dropped
            initiation_attempted, // the frame was chosen, but async_write never accepted it
            write_started,        // the frame's write started
        };
        explicit CloseTrace(Outcome first = Outcome::not_requested) : outcome(first) {}

        Outcome outcome = Outcome::not_requested;
        // The socket's state when the frame was attempted: whether it had opened and ended, and
        // whether a write was already in flight or queued.
        bool        opened  = false;
        bool        ended   = false;
        bool        writing = false;
        std::size_t outbox  = 0;
        // The started write's completion: unseen until the I/O thread reports it.
        bool                      completion_seen = false;
        boost::system::error_code error{};
        // The bytes the write reported as written.
        std::size_t bytes = 0;
    };
    void       run();
    void       run_sessions();
    // reattach: the peer outlived an earlier socket.
    SessionEnd run_session(bool reattach);
    // Makes socket the one close() ends and signaling messages go to; false when close() has
    // already come.
    bool install(const std::shared_ptr<Socket>& socket);
    void uninstall();
    void do_read(const std::shared_ptr<Socket>& socket);
    void schedule_keepalive(const std::shared_ptr<Socket>& socket);
    void dispatch_message(const nlohmann::json& message, const std::string& raw);
    void send_json(const std::string& message);
    void unavailable(CameraUnavailableReason reason, std::string detail);
    // Sleeps before the next reconnect; false when close() cut the wait short.
    bool wait_to_reconnect(std::chrono::milliseconds delay);
    // The clock a socket's lifetime is measured on.
    std::chrono::steady_clock::time_point now() const;
    // Empty when the URL names no host.
    static std::optional<Endpoint> parse_endpoint(const std::string& url);

    OrcaCloudServiceAgent* m_cloud;
    std::string            m_dev_id;

    // Reconnect backoff for a connected peer without a socket: the delay doubles from
    // the first value up to the cap, and starts over after a socket that stayed open
    // as long as the cap.
    std::chrono::milliseconds m_reconnect_delay{2000};
    std::chrono::milliseconds m_reconnect_delay_max{30000};
    // How long the live-token request may take (in whole seconds, as curl counts them), and then
    // how long the socket's open may take.
    std::chrono::milliseconds m_open_timeout{20000};

    std::atomic<bool>       m_stop{false};
    std::atomic<bool>       m_open{false};
    std::atomic<bool>       m_peer_connected{false};
    std::thread             m_thread;
    mutable std::mutex      m_mutex;
    std::condition_variable m_wake;
    // What close() ends: the live-token request in progress, or the socket, which also takes the
    // signaling messages.
    std::shared_ptr<Http>   m_request;
    std::shared_ptr<Socket> m_socket;
    // The account the first session was opened for. The peer is that account's, so a session
    // finding another account signed in ends the channel. Only the worker thread touches it.
    std::string m_user_id;
    // The Cloud's name for this viewer's peer, from the printer's answer. A reopened
    // socket gets a new name, so it reattaches to the peer by this one. Only the worker
    // thread, which runs every session's io_context, touches it, so it takes no lock.
    std::string m_viewer_id;
    // An offer went out, so the printer may hold a peer for this channel to end.
    bool m_negotiated = false;

    // What the latest close() attempted with the peer-closed frame: copied from its socket
    // once the worker has joined, so it is final. The first close() to record it keeps it; a
    // later one, the destructor's included, leaves it alone.
    CloseTrace m_close_trace;
    bool       m_close_trace_recorded = false;

    // Test seams, set only through OrcaCloudSignalingChannelTestAccess before open().
    // Called with each wait the worker chooses before reopening a socket.
    std::function<void(std::chrono::milliseconds)> m_on_reconnect_wait;
    // Replaces the clock a socket's lifetime is measured on.
    std::function<std::chrono::steady_clock::time_point()> m_now;
    // Called on the I/O thread with each frame's size when its write starts.
    std::function<void(std::size_t)> m_on_write_started;
    // Leaves a successful write's completion unbooked, with `writing` still set, as a completion
    // whose handler had not run yet would: a simulated late completion, not a kernel backlog.
    bool m_simulate_delayed_write_completion = false;
};

} // namespace Slic3r
