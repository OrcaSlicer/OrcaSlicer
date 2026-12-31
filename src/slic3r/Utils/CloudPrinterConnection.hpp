#pragma once

#include "ICameraSignalingChannel.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r {

// The WebRTC connection to one printer reached through OrcaCloud. Everything in the app that shows the
// printer shares it: the camera has one channel, and each file being read has one of its own
// (docs/HLSD/orca-printer-agent.md, The connection to a Cloud printer).
//
// The connection opens when the camera or a file is first asked for, stays for a while after the last
// channel closes so the next file starts at once, and then closes. A connection that drops ends what was
// open on it, with a reason; asking again opens a new one. Relay credentials last a few minutes: before
// they lapse the connection is replaced, which the camera survives and an unfinished file resumes from.
//
// All of it runs on one worker thread, so no call here waits for the network but get_file(), which is for
// worker threads.
class CloudPrinterConnection
{
public:
    // How long things may take, and what counts as a download that starves the camera.
    struct Limits
    {
        std::chrono::milliseconds connect{30000};       // from the first need to a connected peer
        std::chrono::milliseconds silence{30000};       // a file channel without a byte
        std::chrono::milliseconds idle{60000};          // no open channel, before the connection closes
        std::chrono::milliseconds refuse_files{5000};   // after a failed attempt, files fail at once for this long
        std::chrono::milliseconds renew_before{60000};  // relay credentials are renewed this long before they lapse,
        std::chrono::milliseconds renew_latest{10000};  // and at the latest this long before, with a file still coming
        // The camera gives way to a download with this much to come while files arrive slower than this, and
        // comes back this long after the last one.
        std::uint64_t             big_download   = 8 * 1024 * 1024;
        std::uint64_t             slow_rate      = 768 * 1024; // bytes per second
        std::chrono::milliseconds rate_window{3000};
        std::chrono::milliseconds camera_back{2000};
    };

    // What happens to the camera. Called from this class's threads, one at a time.
    struct CameraEvents
    {
        std::function<void(std::vector<std::byte> jpeg)> on_frame;
        // The camera gave way to a download (true), or is coming back (false).
        std::function<void(bool paused)> on_paused;
        // The camera ended, and needs open_camera() to start again.
        std::function<void(CameraUnavailableReason reason, std::string detail)> on_ended;
    };

    // The printer's answer to one file request.
    struct FileAnswer
    {
        int                                status = 0; // as in HTTP; 0 when no answer came
        std::map<std::string, std::string> headers;    // names in lower case
        std::string                        body;       // unless a FileBodyFn took it
        bool                               complete  = false; // the whole body arrived
        bool                               cancelled = false;
        std::string                        error; // why it is not complete, for the log
    };
    // Takes the next bytes of a 200 or 206 answer, whose status and headers `head` holds; false stops it.
    using FileBodyFn = std::function<bool(const FileAnswer& head, const char* data, std::size_t size)>;

    using SignalingFactory = std::function<std::unique_ptr<ICameraSignalingChannel>()>;

    // `make_signaling` creates the channel each new connection is negotiated over, on the worker thread.
    // It returns null when there is no one to sign in as.
    explicit CloudPrinterConnection(SignalingFactory make_signaling);
    CloudPrinterConnection(SignalingFactory make_signaling, const Limits& limits);
    ~CloudPrinterConnection();
    CloudPrinterConnection(const CloudPrinterConnection&)            = delete;
    CloudPrinterConnection& operator=(const CloudPrinterConnection&) = delete;

    // Whether the printer serves files on this connection, which is why it stays open between them. One
    // that does not drops the whole connection with the camera's channel.
    void set_serves_files(bool serves_files);

    // Starts the camera and returns its id. A camera already open ends with CameraUnavailableReason::Closed.
    std::uint64_t open_camera(CameraEvents events);
    // Ends the camera `id`, unless it has ended. None of its events runs once this returns.
    void close_camera(std::uint64_t id);

    // Sends one of OPCP's download requests and reads the answer, at most four of them at a time. `target`
    // is the request target as on the LAN, and `headers` may hold Range and If-Range. Waits for the
    // connection, for a free channel and for the whole body; `cancelled` is asked all along.
    FileAnswer get_file(const std::string& target, const std::map<std::string, std::string>& headers = {},
                        const FileBodyFn& on_body = {}, const std::function<bool()>& cancelled = {});

    // Ends the camera, the files and the connection. The next need opens a new one.
    void close();
    // The same for good, returning once nothing runs any more.
    void shut_down();

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

} // namespace Slic3r
