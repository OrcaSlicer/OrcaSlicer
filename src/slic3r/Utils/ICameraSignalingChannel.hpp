#pragma once

#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace Slic3r {

struct CameraIceServer {
    std::string urls;
    std::string username;
    std::string credential;
    // How long the credential lasts from when the server was given; 0 when it does not lapse.
    std::chrono::seconds lifetime{0};
};

enum class CameraUnavailableReason {
    Busy,
    Error,
    Disabled,
    Closed,
    // OrcaCloud refused the sign-in, even after a refresh; retrying won't help until the user acts.
    SignInRefused,
    // The peer connection to the printer could not be made, or dropped.
    PeerFailed,
};

class ICameraSignalingChannel {
public:
    virtual ~ICameraSignalingChannel() = default;

    virtual void open() = 0;
    // Ends the session for good, and with it the peer this channel negotiated.
    virtual void close() = 0;
    virtual void send_offer(std::string sdp) = 0;
    // candidate is the attribute value ("candidate:..."), without the SDP "a=" prefix.
    virtual void send_ice(std::string candidate, std::string mid) = 0;
    // The peer now carries media. Signaling is only needed to set a peer up, so from
    // here on a lost connection no longer ends the session: the channel restores it in
    // the background, and on_unavailable reports only what the remote side refuses.
    virtual void peer_connected() = 0;

    // These callbacks are invoked by the channel's worker thread. Consumers
    // must marshal UI work to the GUI thread themselves.
    std::function<void(std::vector<CameraIceServer>)> on_ready;
    std::function<void(std::string)> on_answer;
    std::function<void(std::string, std::string)> on_ice;
    std::function<void(CameraUnavailableReason, std::string)> on_unavailable;
};

} // namespace Slic3r
