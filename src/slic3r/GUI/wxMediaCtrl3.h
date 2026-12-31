//
//  wxMediaCtrl3.h
//  libslic3r_gui
//
//  Created by cmguo on 2024/6/22.
//

#ifndef wxMediaCtrl3_h
#define wxMediaCtrl3_h

#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <chrono>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include "wx/window.h"
#include "wx/bitmap.h"
#include "wx/uri.h"
#include "wx/mediactrl.h"
#include "IMediaController.hpp"
#include "Printer/ICameraPlaybackBackend.hpp"

wxDECLARE_EVENT(EVT_MEDIA_CTRL_STAT, wxCommandEvent);

void wxMediaCtrl_OnSize(wxWindow * ctrl, wxSize const & videoSize, int width, int height);

#include <atomic>
#include <condition_variable>
#include <thread>
#include <wx/image.h>
#include "slic3r/Utils/CameraStream.hpp"

// A decoded frame of `size` (its padding cut off) as a camera mounted with `orientation` shows it
wxImage orient_camera_frame(const wxImage& frame, wxSize size, const Slic3r::CameraOrientation& orientation);

// The size the camera sends of a picture shown as `video_size` with `orientation`: a quarter turn swaps the sides back
wxSize unrotated_video_size(wxSize video_size, const Slic3r::CameraOrientation& orientation);

// Counts the streams a wxMediaCtrl3 plays: each Load(), Stop() and switch to or from an external stream starts the
// next. A state event carries the stream it was posted for, because the UI may handle it only after the stream was
// replaced: the stopped event of the Stop() before a camera switch's Load() would otherwise read as the new camera
// failing to open.
class MediaStreamGeneration
{
public:
    int  next() { return m_current = m_current == std::numeric_limits<int>::max() ? 0 : m_current + 1; }
    int  current() const { return m_current; }
    bool is_current(int generation) const { return generation == m_current; }

private:
    int m_current = 0;
};

// What a play thread does when the stream of `generation` ends: only the stream still current resets the size and
// error, and is reported stopped (true). A stream replaced by Load() or Stop() leaves them to the stream after it.
bool finish_stream(const MediaStreamGeneration& generations, int generation, int error, int& last_error, wxSize& frame_size,
                   wxSize& video_size);

class wxMediaCtrl3 : public wxWindow, public Slic3r::GUI::IMediaController
{
public:
    wxMediaCtrl3(wxWindow *parent);

    ~wxMediaCtrl3() override;

    void Load(wxURI url) override;

    void Load(wxURI url, std::string const &backend_id);

    void Play() override;

    void Stop() override;

    // Stops the stream like Stop() and waits until the play thread has left its
    // backend or `deadline` has passed; returns false on timeout. Callable from
    // the GUI thread (the play thread never calls it).
    bool StopAndWait(std::chrono::steady_clock::time_point deadline);

    // Render frames supplied by a controller which owns its own transport.
    // The frame is copied while m_mutex is held; callers may release it after
    // this method returns.
    void SetExternalFrame(const wxImage& frame, wxSize videoSize);
#ifdef _WIN32
    void SetExternalFrame(const wxBitmap& frame, wxSize videoSize);
#endif
    void BeginExternalStream();
    void EndExternalStream();

    void SetIdleImage(wxString const & image);

    // How the camera is mounted; each frame is transformed as it arrives, including external frames
    void SetOrientation(const Slic3r::CameraOrientation& orientation);

    wxMediaState GetState() override;

    int GetLastError() const override;

    wxSize GetVideoSize() const override;

    // The video size before the camera's orientation turns it, as the camera sends it
    wxSize GetUnrotatedVideoSize() const;

    // Whether a state event of this control was posted for the stream it plays now
    bool IsCurrentStream(int generation) const;

protected:
    DECLARE_EVENT_TABLE()

    void paintEvent(wxPaintEvent &evt);

    wxSize DoGetBestSize() const override;

    void DoSetSize(int x, int y, int width, int height, int sizeFlags) override;

    void PlayThread();
    CameraPlaybackSink make_playback_sink(std::shared_ptr<wxURI> const &url, int generation);
    void RequestRefresh();

    void NotifyStopped();

private:
    // Fits a frame that was just stored, from the size reported before the turn. Caller holds m_mutex.
    void apply_frame_geometry(wxSize videoSize);

    // The body of Stop(); caller holds m_mutex.
    void stop_locked();

    wxString m_idle_image;
    wxMediaState m_state  = wxMEDIASTATE_STOPPED;
    int m_error  = 0;
    wxSize m_video_size = wxDefaultSize;
    wxSize m_frame_size = wxDefaultSize;
    CameraFrame m_frame;

    std::shared_ptr<wxURI> m_url;
    std::string m_url_backend_id;
    MediaStreamGeneration m_generation;
    bool m_external = false;
    bool m_thread_exit = false;
    bool m_backend_active = false;
    Slic3r::CameraOrientation m_orientation;
    mutable std::mutex m_mutex;
    std::condition_variable m_cond;
    std::thread m_thread;
    std::atomic_bool m_refresh_pending{false};
};

#endif /* wxMediaCtrl3_h */
