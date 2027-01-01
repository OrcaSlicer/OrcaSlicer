#include "wxMediaCtrl3.h"
#include "slic3r/GUI/Printer/ICameraPlaybackBackend.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include <cassert>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <wx/dcclient.h>
#include <wx/event.h>
#include <wx/uri.h>
#include <wx/gdicmn.h>
#include <wx/mediactrl.h>
#include <wx/string.h>
#include <wx/image.h>
#ifdef __WIN32__
#include <versionhelpers.h>
#include <wx/msw/registry.h>
#include <shellapi.h>
#endif

wxDEFINE_EVENT(EVT_MEDIA_CTRL_STAT, wxCommandEvent);

BEGIN_EVENT_TABLE(wxMediaCtrl3, wxWindow)

// catch paint events
EVT_PAINT(wxMediaCtrl3::paintEvent)

END_EVENT_TABLE()

wxMediaCtrl3::wxMediaCtrl3(wxWindow *parent)
    : wxWindow(parent, wxID_ANY)
    , m_thread([this] { PlayThread(); })
{
    SetBackgroundColour("#000001ff");
}

wxMediaCtrl3::~wxMediaCtrl3()
{
    {
        std::unique_lock<std::mutex> lk(m_mutex);
        m_thread_exit = true;
        m_url.reset();
        m_url_backend_id.clear();
        m_generation.next();
        m_frame = wxImage(m_idle_image);
        m_cond.notify_all();
    }
    m_thread.join();
}

static void adjust_frame_size(wxSize& frame, wxSize const& video, wxSize const& window);

void wxMediaCtrl3::Load(wxURI url)
{
    Load(std::move(url), std::string());
}

void wxMediaCtrl3::Load(wxURI url, std::string const &backend_id)
{
    std::unique_lock<std::mutex> lk(m_mutex);
    if (m_external)
        return;
    m_video_size = wxDefaultSize;
    m_error = 0;
    m_url.reset(new wxURI(url));
    m_url_backend_id = backend_id;
    m_generation.next();
    m_cond.notify_all();
}

void wxMediaCtrl3::Play()
{
    std::unique_lock<std::mutex> lk(m_mutex);
    if (m_external)
        return;
    if (m_state != wxMEDIASTATE_PLAYING) {
        m_state = wxMEDIASTATE_PLAYING;
        wxMediaEvent event(wxEVT_MEDIA_STATECHANGED);
        event.SetId(GetId());
        event.SetInt(m_generation.current());
        event.SetEventObject(this);
        wxPostEvent(this, event);
    }
}

void wxMediaCtrl3::stop_locked()
{
    m_url.reset();
    m_url_backend_id.clear();
    m_generation.next();
    m_frame = wxImage(m_idle_image);
    m_frame_size = wxDefaultSize;
    m_video_size = wxDefaultSize;
    NotifyStopped();
    m_cond.notify_all();
    Refresh();
}

void wxMediaCtrl3::Stop()
{
    std::unique_lock<std::mutex> lk(m_mutex);
    stop_locked();
}

bool wxMediaCtrl3::StopAndWait(std::chrono::steady_clock::time_point deadline)
{
    std::unique_lock<std::mutex> lk(m_mutex);
    stop_locked();
    return m_cond.wait_until(lk, deadline, [this] { return !m_backend_active; });
}

void wxMediaCtrl3::apply_frame_geometry(wxSize videoSize)
{
    // The reported size describes the frame before the turn.
    if (!videoSize.IsFullySpecified())
        m_video_size = m_frame.GetSize();
    else if (m_orientation.rotation == 90 || m_orientation.rotation == 270)
        m_video_size = wxSize(videoSize.y, videoSize.x);
    else
        m_video_size = videoSize;
    adjust_frame_size(m_frame_size, m_video_size, GetSize());
}

void wxMediaCtrl3::SetExternalFrame(const wxImage& frame, wxSize videoSize)
{
    if (!frame.IsOk())
        return;
    {
        std::unique_lock<std::mutex> lk(m_mutex);
        if (!m_external)
            return;
        m_frame = m_orientation.is_identity() ? frame : orient_camera_frame(frame, frame.GetSize(), m_orientation);
        apply_frame_geometry(videoSize);
    }
    CallAfter([this] { Refresh(); });
}

#ifdef _WIN32
void wxMediaCtrl3::SetExternalFrame(const wxBitmap& frame, wxSize videoSize)
{
    if (!frame.IsOk())
        return;
    {
        std::unique_lock<std::mutex> lk(m_mutex);
        if (!m_external)
            return;
        m_frame = wxBitmap(m_orientation.is_identity() ? frame : orient_camera_frame(frame.ConvertToImage(), frame.GetSize(), m_orientation));
        apply_frame_geometry(videoSize);
    }
    CallAfter([this] { Refresh(); });
}
#endif

void wxMediaCtrl3::BeginExternalStream()
{
    std::unique_lock<std::mutex> lk(m_mutex);
    m_external = true;
    m_url.reset();
    m_url_backend_id.clear();
    m_generation.next();
    m_video_size = wxDefaultSize;
    m_frame = wxImage(m_idle_image);
    m_cond.notify_all();
    Refresh();
}

void wxMediaCtrl3::EndExternalStream()
{
    std::unique_lock<std::mutex> lk(m_mutex);
    m_external = false;
    m_url.reset();
    m_url_backend_id.clear();
    m_generation.next();
    m_video_size = wxDefaultSize;
    m_frame = wxImage(m_idle_image);
    m_cond.notify_all();
    Refresh();
}

wxImage orient_camera_frame(const wxImage& frame, wxSize size, const Slic3r::CameraOrientation& orientation)
{
    // The decoder pads each row to a multiple of 16 pixels, which turning would move onto the picture
    wxImage image = size.IsFullySpecified() && frame.GetWidth() > size.x ? frame.GetSubImage({0, 0, size.x, frame.GetHeight()}) : frame;
    if (orientation.rotation == 90)
        image = image.Rotate90(true);
    else if (orientation.rotation == 180)
        image = image.Rotate180();
    else if (orientation.rotation == 270)
        image = image.Rotate90(false);
    if (orientation.flip_horizontal)
        image = image.Mirror(true);
    if (orientation.flip_vertical)
        image = image.Mirror(false);
    return image;
}

wxSize unrotated_video_size(wxSize video_size, const Slic3r::CameraOrientation& orientation)
{
    if (video_size.IsFullySpecified() && (orientation.rotation == 90 || orientation.rotation == 270))
        return {video_size.y, video_size.x};
    return video_size;
}

void wxMediaCtrl3::SetOrientation(const Slic3r::CameraOrientation& orientation)
{
    std::unique_lock<std::mutex> lk(m_mutex);
    m_orientation = orientation;
    if (m_orientation.rotation != 90 && m_orientation.rotation != 180 && m_orientation.rotation != 270)
        m_orientation.rotation = 0;
}

void wxMediaCtrl3::SetIdleImage(wxString const &image)
{
    if (m_idle_image == image)
        return;
    m_idle_image = image;
    if (m_url == nullptr) {
        std::unique_lock<std::mutex> lk(m_mutex);
        m_frame = wxImage(m_idle_image);
        assert(m_frame.IsOk());
        Refresh();
    }
}

wxMediaState wxMediaCtrl3::GetState()
{
    std::unique_lock<std::mutex> lk(m_mutex);
    return m_state;
}

int wxMediaCtrl3::GetLastError() const
{
    std::unique_lock<std::mutex> lk(m_mutex);
    return m_error;
}

wxSize wxMediaCtrl3::GetVideoSize() const
{
    std::unique_lock<std::mutex> lk(m_mutex);
    return m_video_size;
}

wxSize wxMediaCtrl3::GetUnrotatedVideoSize() const
{
    std::unique_lock<std::mutex> lk(m_mutex);
    return unrotated_video_size(m_video_size, m_orientation);
}

bool wxMediaCtrl3::IsCurrentStream(int generation) const
{
    std::unique_lock<std::mutex> lk(m_mutex);
    return m_generation.is_current(generation);
}

wxSize wxMediaCtrl3::DoGetBestSize() const
{
    return {-1, -1};
}

static void adjust_frame_size(wxSize & frame, wxSize const & video, wxSize const & window)
{
    if (video.x * window.y < video.y * window.x)
        frame = { video.x * window.y / video.y, window.y };
    else
        frame = { window.x, video.y * window.x / video.x };
}

void wxMediaCtrl3::paintEvent(wxPaintEvent &evt)
{
    wxPaintDC dc(this);
    auto      size = GetSize();
    if (size.x <= 0 || size.y <= 0)
        return;
    std::unique_lock<std::mutex> lk(m_mutex);
    if (!m_frame.IsOk())
        return;
    auto size2 = m_frame.GetSize();
    if (size2.x != m_frame_size.x && size2.y == m_frame_size.y)
        size2.x = m_frame_size.x;
    auto size3 = (size - size2) / 2;
    if (size2.x != size.x && size2.y != size.y) {
        double scale = 1.;
        if (size.x * size2.y > size.y * size2.x) {
            size3 = {size.x * size2.y / size.y, size2.y};
            scale = double(size.y) / size2.y;
        } else {
            size3 = {size2.x, size.y * size2.x / size.x};
            scale = double(size.x) / size2.x;
        }
        dc.SetUserScale(scale, scale);
        size3 = (size3 - size2) / 2;
    }
    dc.DrawBitmap(m_frame, size3.x, size3.y);
}

void wxMediaCtrl3::DoSetSize(int x, int y, int width, int height, int sizeFlags)
{
    wxWindow::DoSetSize(x, y, width, height, sizeFlags);
    if (sizeFlags == wxSIZE_USE_EXISTING) return;
    wxMediaCtrl_OnSize(this, m_video_size, width, height);
    std::unique_lock<std::mutex> lk(m_mutex);
    adjust_frame_size(m_frame_size, m_video_size, GetSize());
    Refresh();
}

CameraPlaybackSink wxMediaCtrl3::make_playback_sink(std::shared_ptr<wxURI> const &url, int generation)
{
    CameraPlaybackSink sink;
    sink.cancelled = [this, url] {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_url != url;
    };
    sink.wait_cancelled = [this, url](std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(m_mutex);
        m_cond.wait_for(lk, timeout);
        return m_url != url;
    };
    sink.ready = [this, url](wxSize size, bool apply_orientation) {
        std::unique_lock<std::mutex> lk(m_mutex);
        if (m_url != url)
            return false;
        if (apply_orientation && (m_orientation.rotation == 90 || m_orientation.rotation == 270))
            m_video_size = wxSize(size.y, size.x);
        else
            m_video_size = size;
        adjust_frame_size(m_frame_size, m_video_size, GetSize());
        NotifyStopped();
        return true;
    };
    sink.render_target = [this] {
        std::unique_lock<std::mutex> lk(m_mutex);
        return CameraRenderTarget{m_frame_size, m_orientation};
    };
    sink.present = [this, url](CameraFrame& frame) {
        std::unique_lock<std::mutex> lk(m_mutex);
        if (m_url != url) {
            frame = CameraFrame();
            return false;
        }
        if (frame.IsOk())
            m_frame = frame;
        frame = CameraFrame();
        RequestRefresh();
        return true;
    };
    sink.error = [this, url, generation](int error) {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_url != url || !m_generation.is_current(generation))
            return;
        m_error = error;
    };
    sink.statistics = [this](const wxString& stats) {
        wxCommandEvent evt(EVT_MEDIA_CTRL_STAT);
        evt.SetEventObject(this);
        evt.SetString(stats);
        wxPostEvent(this, evt);
    };
    return sink;
}

// At most one repaint is queued at a time, so frames that arrive faster than the UI paints
// don't pile up CallAfter events.
void wxMediaCtrl3::RequestRefresh()
{
    if (!m_refresh_pending.exchange(true)) {
        CallAfter([this] {
            m_refresh_pending.store(false);
            Refresh();
        });
    }
}

void wxMediaCtrl3::PlayThread()
{
    std::shared_ptr<wxURI> url;
    std::unique_lock<std::mutex> lk(m_mutex);
    while (true) {
        m_cond.wait(lk, [this, &url] { return m_thread_exit || m_url != url; });
        if (m_thread_exit)
            break;
        url = m_url;
        const std::string backend_id = m_url_backend_id;
        const int generation = m_generation.current();
        if (url == nullptr)
            continue;
        if (!url->HasScheme()) {
            if (m_url == url)
                m_error = 2;
            NotifyStopped();
            continue;
        }
        m_backend_active = true;
        lk.unlock();
        int error = 0;
        std::unique_ptr<ICameraPlaybackBackend> backend = make_camera_playback_backend(*url, backend_id);
        if (backend) {
            CameraPlaybackSink sink = make_playback_sink(url, generation);
            if (!sink.cancelled())
                error = backend->run(*url, sink);
            backend.reset();
        } else {
            error = 2;
        }
        lk.lock();
        m_backend_active = false;
        m_cond.notify_all();
        if (finish_stream(m_generation, generation, error, m_error, m_frame_size, m_video_size))
            NotifyStopped();
    }
}

bool finish_stream(const MediaStreamGeneration& generations, int generation, int error, int& last_error, wxSize& frame_size,
                   wxSize& video_size)
{
    if (!generations.is_current(generation))
        return false;
    last_error = error;
    frame_size = wxDefaultSize;
    video_size = wxDefaultSize;
    return true;
}

void wxMediaCtrl3::NotifyStopped()
{
    m_state = wxMEDIASTATE_STOPPED;
    wxMediaEvent event(wxEVT_MEDIA_STATECHANGED);
    event.SetId(GetId());
    event.SetInt(m_generation.current());
    event.SetEventObject(this);
    wxPostEvent(this, event);
}
