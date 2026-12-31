//
//  MediaPlayCtrl.h
//  libslic3r_gui
//
//  Created by cmguo on 2021/12/7.
//

#ifndef MediaPlayCtrl_h
#define MediaPlayCtrl_h

#include "WebRtcMediaController.hpp"
#include "slic3r/Utils/CameraStream.hpp"

#include <wx/gdicmn.h>
#include <wx/mediactrl.h>
#include <wx/event.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <memory>
#include <cstdint>
#include <optional>
#include <wx/datetime.h>
#include <wx/panel.h>

#include <boost/thread.hpp>
#include <boost/thread/condition_variable.hpp>

#include <deque>
#include <wx/string.h>

class wxMediaCtrl3;
class wxShowEvent;
class wxWindow;
namespace Slic3r::GUI { class IMediaController; }

class Button;
class Label;

namespace Slic3r {

class MachineObject;

namespace GUI {

// Whether a printer agent's camera plays the URL the agent gives (HTTP, HTTPS, snapshot or RTSP)
bool plays_agent_camera_url(CameraStreamMode mode);

class MediaPlayCtrl : public wxPanel
{
public:
    MediaPlayCtrl(wxWindow *parent, wxMediaCtrl3 *media_ctrl, const wxPoint &pos = wxDefaultPosition, const wxSize &size = wxDefaultSize);

    ~MediaPlayCtrl();

    void SetMachineObject(MachineObject * obj);

    void SetWebMediaController(IMediaController *ctrl);

    void StopWebStream();

    // Stops playback for a view switch: not a stream failure, so it leaves no retry count,
    // back-off or LAN dialog behind.
    void StopPlayback();

    // Stops playback and keeps the camera stopped for a network plugin reload. New play,
    // load and retry work is refused, pending cloud lookups are invalidated, queued media
    // tasks are drained, and the native renderer is stopped and waited for until `deadline`.
    // Returns false if either drain times out; the caller may ResumePlaybackAfterReload()
    // and abort the reload.
    bool SuspendPlaybackForReload(std::chrono::steady_clock::time_point deadline);

    // Clears the reload suspension and restores normal cleanup behavior without auto-playing.
    // Idempotent.
    void ResumePlaybackAfterReload();

    bool IsStreaming() const;

    // Whether the camera plays or is starting, as opposed to stopped
    bool IsPlaying() const { return m_last_state != MEDIASTATE_IDLE; }

    void ToggleStream();

    void msw_rescale();

    void jump_to_play(std::string expected_id);

    // Stops playback and drops the published selection state when the selected printer changes.
    void InvalidateSelection();

protected:
    void onStateChanged(wxMediaEvent & event);

    void Play();

    void Stop(wxString const &msg = {});

    void TogglePlay();

    void SetStatus(wxString const &msg, bool hyperlink = true);
    void on_webrtc_status(WebRtcMediaController::Status status);

private:
    void load();

    // Refreshes the published camera setup when the live mode, acquisition or selected device
    // differs, so Play() consumes a coherent snapshot/backend state.
    bool refresh_camera_setup();

    // Pending playback requested before the intended device is published/ready.
    void clear_deferred_play();
    void defer_play(std::string const & dev_id, CameraStreamMode mode, CameraAcquisition acquisition);
    bool resume_deferred_play(bool descriptor_enabled);

    void on_show_hide(wxShowEvent & evt);

    // The picture shown before the camera plays, following the selected printer preset's vendor.
    void update_idle_image();

    void media_proc();

    CameraStreamMode current_mode() const;
    void set_active_media_controller(CameraStreamMode mode);

    CameraOpenOptions camera_open_options(CameraPurpose purpose) const;
    void handle_camera_failure(const CameraFailure & failure);

    // How the selected printer's camera must be turned to appear upright.
    void apply_camera_orientation();

private:
    static inline const wxMediaState MEDIASTATE_IDLE = static_cast<wxMediaState>(3);
    static inline const wxMediaState MEDIASTATE_INITIALIZING = static_cast<wxMediaState>(4);
    static inline const wxMediaState MEDIASTATE_LOADING = static_cast<wxMediaState>(5);
    static inline const wxMediaState MEDIASTATE_BUFFERING = static_cast<wxMediaState>(6);

    // token
    std::shared_ptr<int> m_token = std::make_shared<int>(0);
    // Renewed for each pending playback lookup; expired on Stop(), target change and teardown.
    std::shared_ptr<int> m_pending_playback = std::make_shared<int>(0);
    // Renewed for each virtual-camera request; expired on suspension, target change and teardown.
    std::shared_ptr<int> m_pending_virtual_camera = std::make_shared<int>(0);

    wxMediaCtrl3 * m_media_ctrl;
    IMediaController * m_active_media_controller = nullptr;
    IMediaController * m_web_ctrl = nullptr;
    std::unique_ptr<WebRtcMediaController> m_webrtc_ctrl;
    // Published camera routing and its matching captured snapshot/backend, so playback never
    // combines a new mode, acquisition or device with a URL/backend built for the previous one.
    struct CameraSetup {
        CameraStreamMode     mode        = CameraStreamMode::none;
        CameraAcquisition    acquisition = CameraAcquisition::Reported;
        CameraDeviceSnapshot snapshot;
        std::string          backend_id;
        bool                 exists = false;
    };
    CameraSetup m_camera_setup;
    // Set when playback was requested before the selected device was published, bound to the
    // intended device, mode and acquisition so a selection or routing change does not inherit it.
    struct DeferredPlay {
        std::string          dev_id;
        CameraStreamMode     mode;
        CameraAcquisition    acquisition;
    };
    std::optional<DeferredPlay> m_deferred_play;
    std::uint64_t m_webrtc_epoch = 0;
    // Renewed by each queued jump_to_play() request and by Stop().
    std::uint64_t m_jump_generation = 0;
    std::string m_agent_camera_url;
    CameraOrientation m_agent_camera_orientation;
    bool m_web_user_stopped = false;
    wxMediaState m_last_state = MEDIASTATE_IDLE;
    std::string m_machine;
    wxString m_url;

    struct MediaTask {
        wxString command;
        IMediaController *controller = nullptr;
        std::function<void()> run; // for the "<run>" command
        std::string backend_id;
    };
    std::deque<MediaTask> m_tasks;
    boost::mutex m_mutex;
    boost::condition_variable m_cond;
    boost::thread m_thread;

    std::atomic_bool m_suspended{false};
    bool m_streaming = false;
    bool m_user_triggered = false;
    int m_failed_retry = 0;
    int m_failed_code = 0;
    wxDateTime    m_next_retry;

    ::Button *m_button_play;
    ::Label * m_label_stat;
    ::Label * m_label_status;
};

}}

#endif /* MediaPlayCtrl_h */
