#pragma once

#include "IMediaController.hpp"

#include <wx/gdicmn.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <wx/uri.h>
#include <wx/mediactrl.h>

class wxImage;
namespace Slic3r { class CloudPrinterConnection; }
namespace Slic3r { enum class CameraUnavailableReason; }

namespace Slic3r { namespace GUI {

// Plays the camera of a printer reached through OrcaCloud: opens it on the printer's shared WebRTC
// connection and decodes its JPEG frames on a thread of its own.
class WebRtcMediaController : public IMediaController {
public:
    struct Status {
        enum Kind {
            Connecting,
            Playing,
            Paused, // a download takes the connection; the picture comes back by itself
            Stopped,
            Failed,
        } kind = Stopped;
        enum Code {
            ICE_FAILED,
            SIGNALING_CLOSED,
            UNAVAILABLE_BUSY,
            UNAVAILABLE_ERROR,
            UNAVAILABLE_DISABLED,
            DECODE_ERROR,
            TIMEOUT,
            UNAVAILABLE_SIGN_IN_REFUSED,
        } code = ICE_FAILED;
        // Identifies the Play attempt this status belongs to, so the
        // consumer can drop CallAfter-queued events from a superseded attempt.
        std::uint64_t epoch = 0;
    };

    WebRtcMediaController(std::function<void(const wxImage&, wxSize)> frame_sink,
                          std::function<void(Status)> on_status);
    ~WebRtcMediaController() override;

    // The connection the next Play() opens the camera on.
    void set_connection(std::shared_ptr<CloudPrinterConnection> connection);
    std::uint64_t epoch() const { return m_epoch.load(); }
    bool is_active() const { return m_alive.load(); }

    void Load(wxURI) override {}
    void Play() override;
    void Stop() override;
    wxMediaState GetState() override;
    wxSize GetVideoSize() const override;

private:
    void teardown(bool notify);
    void report(Status status);
    void on_paused(bool paused);
    void on_ended(CameraUnavailableReason reason);
    void decode_loop();
    void enqueue_jpeg(std::vector<std::byte> jpeg);
    void deliver_jpeg(std::vector<std::byte> jpeg);

    mutable std::mutex m_mutex;
    std::condition_variable m_cond;
    std::deque<std::vector<std::byte>> m_jpeg_queue;
    // Used from the thread that plays and stops.
    std::shared_ptr<CloudPrinterConnection> m_pending_connection;
    std::shared_ptr<CloudPrinterConnection> m_connection;
    std::uint64_t m_camera = 0;
    std::thread m_decode_thread;
    std::atomic<bool> m_alive{false};
    std::atomic<std::uint64_t> m_epoch{0};
    wxMediaState m_state = static_cast<wxMediaState>(3);
    wxSize m_video_size = wxDefaultSize;
    std::function<void(const wxImage&, wxSize)> m_frame_sink;
    std::function<void(Status)> m_on_status;
    bool m_paused = false;
    // Since the camera started, or came back from a pause.
    bool m_has_frame = false;
    std::chrono::steady_clock::time_point m_last_frame_time{};
};

}} // namespace Slic3r::GUI
