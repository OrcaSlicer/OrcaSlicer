#include "wxMediaCtrl3.h"
#include "AVVideoDecoder.hpp"
#include <algorithm>
#include <boost/log/trivial.hpp>
#include "slic3r/GUI/Printer/BambuTunnel.h"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "libslic3r/FramePacer.hpp"
#include <cassert>
#include <memory>
#include <string>
#include <chrono>
#include <thread>
#include <wx/dcclient.h>
#include <cstdarg>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <wx/event.h>
#include <wx/uri.h>
#include <wx/gdicmn.h>
#include <wx/mediactrl.h>
#include <wx/string.h>
#include <wx/image.h>
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/log.h>

class wxWindow;
}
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

struct StaticBambuLib : BambuLib
{
    static StaticBambuLib &get(BambuLib *);
};

wxMediaCtrl3::wxMediaCtrl3(wxWindow *parent)
    : wxWindow(parent, wxID_ANY)
    , BambuLib(StaticBambuLib::get(this))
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
        m_generation.next();
        m_frame = wxImage(m_idle_image);
        m_cond.notify_all();
    }
    m_thread.join();
}

static void adjust_frame_size(wxSize& frame, wxSize const& video, wxSize const& window);

void wxMediaCtrl3::Load(wxURI url)
{
    std::unique_lock<std::mutex> lk(m_mutex);
    if (m_external)
        return;
    m_video_size = wxDefaultSize;
    m_error = 0;
    m_url.reset(new wxURI(url));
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

void wxMediaCtrl3::Stop()
{
    std::unique_lock<std::mutex> lk(m_mutex);
    m_url.reset();
    m_generation.next();
    m_frame = wxImage(m_idle_image);
    m_frame_size = wxDefaultSize;
    m_video_size = wxDefaultSize;
    NotifyStopped();
    m_cond.notify_all();
    Refresh();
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
    m_generation.next();
    m_active_url.reset();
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
    m_generation.next();
    m_active_url.reset();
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

void wxMediaCtrl3::bambu_log(void *ctx, int level, tchar const *msg2)
{
#ifdef _WIN32
    wxString msg(msg2);
#else
    wxString msg = wxString::FromUTF8(msg2);
#endif
    if (level == 1) {
        if (msg.EndsWith("]")) {
            int n = msg.find_last_of('[');
            if (n != wxString::npos) {
                long val = 0;
                wxMediaCtrl3 *ctrl = (wxMediaCtrl3 *) ctx;
                if (msg.SubString(n + 1, msg.Length() - 2).ToLong(&val)) {
                    std::unique_lock<std::mutex> lk(ctrl->m_mutex);
                    ctrl->m_error = (int) val;
                }
            }
        } else if (msg.Contains("stat_log")) {
            wxCommandEvent evt(EVT_MEDIA_CTRL_STAT);
            wxMediaCtrl3 *ctrl = (wxMediaCtrl3 *) ctx;
            evt.SetEventObject(ctrl);
            evt.SetString(msg.Mid(msg.Find(' ') + 1));
            wxPostEvent(ctrl, evt);
        }
    }
    BOOST_LOG_TRIVIAL(info) << msg.ToUTF8().data();
}

// FFmpeg's own diagnostics (HTTP status, "Invalid data found", demuxer choice,
// missing stream dimensions, ...) are otherwise swallowed: a failed camera open
// only surfaces as wxMediaCtrl3's generic error code, which MediaPlayCtrl maps to
// the misleading "Player is malfunctioning" string. Forward them to the Orca log
// instead. Verbosity defaults to AV_LOG_VERBOSE and can be raised at runtime with
// ORCA_FFMPEG_LOG_LEVEL=debug|trace|... (or lowered to warning/error/quiet).
static int ffmpeg_log_level_from_env()
{
    const char *env = std::getenv("ORCA_FFMPEG_LOG_LEVEL");
    if (env == nullptr || *env == '\0')
        return AV_LOG_VERBOSE;
    const wxString v = wxString(env).Lower();
    if (v == "quiet")   return AV_LOG_QUIET;
    if (v == "panic")   return AV_LOG_PANIC;
    if (v == "fatal")   return AV_LOG_FATAL;
    if (v == "error")   return AV_LOG_ERROR;
    if (v == "warning") return AV_LOG_WARNING;
    if (v == "info")    return AV_LOG_INFO;
    if (v == "verbose") return AV_LOG_VERBOSE;
    if (v == "debug")   return AV_LOG_DEBUG;
    if (v == "trace")   return AV_LOG_TRACE;
    return AV_LOG_VERBOSE;
}

static void ffmpeg_log_callback(void *avcl, int level, const char *fmt, va_list vl)
{
    if (level > av_log_get_level())
        return;
    thread_local int print_prefix = 1;
    char line[1024];
    av_log_format_line2(avcl, level, fmt, vl, line, (int) sizeof(line), &print_prefix);
    size_t len = std::strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' '))
        line[--len] = '\0';
    if (len == 0)
        return;
    if (level <= AV_LOG_ERROR)
        BOOST_LOG_TRIVIAL(error) << "ffmpeg: " << line;
    else if (level <= AV_LOG_WARNING)
        BOOST_LOG_TRIVIAL(warning) << "ffmpeg: " << line;
    else if (level <= AV_LOG_INFO)
        BOOST_LOG_TRIVIAL(info) << "ffmpeg: " << line;
    else
        BOOST_LOG_TRIVIAL(debug) << "ffmpeg: " << line;
}

static void install_ffmpeg_logger()
{
    av_log_set_level(ffmpeg_log_level_from_env());
    av_log_set_callback(&ffmpeg_log_callback);
}

int wxMediaCtrl3::ffmpeg_interrupt_callback(void *opaque)
{
    auto *ctrl = static_cast<wxMediaCtrl3 *>(opaque);
    std::lock_guard<std::mutex> lock(ctrl->m_mutex);
    return ctrl->m_url != ctrl->m_active_url;
}

int wxMediaCtrl3::PlayFfmpeg(std::shared_ptr<wxURI> const &url, std::unique_lock<std::mutex> &lock)
{
    static std::once_flag logger_once;
    std::call_once(logger_once, install_ffmpeg_logger);

    if (avformat_network_init() < 0)
        return 2;

    AVFormatContext *format_context = avformat_alloc_context();
    if (!format_context) {
        avformat_network_deinit();
        return 2;
    }

    format_context->interrupt_callback = {&wxMediaCtrl3::ffmpeg_interrupt_callback, this};
    format_context->flags |= AVFMT_FLAG_NOBUFFER;
    format_context->max_delay = 0;
    m_active_url = url;

    auto finish = [&](int error) {
        lock.unlock();
        avformat_close_input(&format_context);
        avformat_network_deinit();
        lock.lock();
        m_active_url.reset();
        return error;
    };

    const std::string uri = url->BuildURI().ToUTF8().data();
    const wxString scheme = url->GetScheme();
    const bool http_stream = scheme.CmpNoCase("http") == 0 || scheme.CmpNoCase("https") == 0;
    AVDictionary *options = nullptr;
    if (http_stream) {
        // Live multipart MJPEG. fflags=nobuffer / AVFMT_FLAG_NOBUFFER / max_delay=0
        // (set above) are the low-latency levers - they disable the demuxer
        // read-ahead queue. probesize / analyzeduration only bound the one-off
        // avformat_find_stream_info() at open; a 32-byte budget returned before a
        // whole JPEG frame was seen, so width/height came back unset and the open
        // was rejected. Give it room to identify one frame (a startup cost only).
        // rw_timeout / timeout bound a wedged connect or read so a stale stream
        // fails fast and is retried, instead of the reader thread hanging.
        // avioflags=direct is deliberately NOT set: unbuffered reads make the
        // mpjpeg demuxer emit "Packet corrupt" and bail on any short read across
        // a multipart boundary.
        av_dict_set(&options, "fflags", "nobuffer", 0);
        av_dict_set(&options, "probesize", "5000000", 0);
        av_dict_set(&options, "analyzeduration", "1000000", 0);
        av_dict_set(&options, "rw_timeout", "5000000", 0);
        av_dict_set(&options, "timeout", "5000000", 0);
    } else {
        av_dict_set(&options, "rtsp_transport", "tcp", 0);
    }
    lock.unlock();
    int error = avformat_open_input(&format_context, uri.c_str(), nullptr, &options);
    av_dict_free(&options);
    lock.lock();
    if (error < 0)
        return finish(2);

    lock.unlock();
    error = avformat_find_stream_info(format_context, nullptr);
    lock.lock();
    if (error < 0)
        return finish(2);

    const int video_stream = av_find_best_stream(format_context, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_stream < 0)
        return finish(2);

    AVVideoDecoder decoder;
    if (decoder.open(*format_context->streams[video_stream]->codecpar) < 0)
        return finish(2);

    // Prefer the dimensions the container reported. A small probe budget, or a
    // camera that doesn't announce a size up front, can leave these unset - in
    // that case fill them in from the first frame that decodes (below) rather
    // than failing the open outright.
    auto apply_video_size = [&](wxSize size) {
        // Load() or Stop() moved on while the stream opened: the stream after it reports its own size
        if (m_url != url)
            return false;
        if (!size.IsFullySpecified() || size.x <= 0 || size.y <= 0)
            return false;
        // A camera turned a quarter shows its picture the other way round
        m_video_size = m_orientation.rotation == 90 || m_orientation.rotation == 270 ? wxSize(size.y, size.x) : size;
        adjust_frame_size(m_frame_size, m_video_size, GetSize());
        NotifyStopped();
        return true;
    };
    bool have_size = apply_video_size({format_context->streams[video_stream]->codecpar->width,
                                      format_context->streams[video_stream]->codecpar->height});
    int size_probe_frames = 0; // frames spent still waiting for a usable size

    AVPacket *packet = av_packet_alloc();
    if (!packet)
        return finish(2);

    while (m_url == url) {
        lock.unlock();
        error = av_read_frame(format_context, packet);
        lock.lock();
        if (m_url != url)
            break;
        if (error < 0)
            break;
        if (packet->stream_index == video_stream) {
            const int decode_error = decoder.decode(*packet);
            if (decode_error == 0) {
                if (!have_size) {
                    have_size = apply_video_size(decoder.decoded_frame_size());
                    if (!have_size) {
                        av_packet_unref(packet);
                        // MJPEG yields a sized frame on the first full packet; if
                        // several seconds of frames never do, treat it as a bad
                        // stream instead of sitting in "Loading..." forever.
                        if (++size_probe_frames > 120)
                            break;
                        continue;
                    }
                }
                auto frame_size = m_frame_size;
                const Slic3r::CameraOrientation orientation = m_orientation;
                if (orientation.rotation == 90 || orientation.rotation == 270)
                    frame_size = {frame_size.y, frame_size.x}; // decoded as the camera sends it, turned after
                lock.unlock();
#ifdef _WIN32
                wxBitmap frame;
                if (orientation.is_identity()) {
                    decoder.toWxBitmap(frame, frame_size);
                } else if (wxImage image; decoder.toWxImage(image, frame_size)) {
                    frame = wxBitmap(orient_camera_frame(image, frame_size, orientation));
                }
#else
                wxImage frame;
                decoder.toWxImage(frame, frame_size);
                if (frame.IsOk() && !orientation.is_identity())
                    frame = orient_camera_frame(frame, frame_size, orientation);
#endif
                lock.lock();
                if (m_url != url)
                    break;
                if (frame.IsOk())
                    m_frame = frame;
                RequestRefresh();
            }
        }
        av_packet_unref(packet);
    }

    av_packet_free(&packet);
    return finish(m_url == url ? 2 : 1);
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

// Shows the frames of a tunnel stream when the FramePacer says: at the stream's frame rate, but
// never settling behind it.
void wxMediaCtrl3::DisplayThread(std::shared_ptr<wxURI> url, int frame_rate, size_t queue_capacity)
{
    using namespace std::chrono_literals;
    Slic3r::FramePacer     pacer(frame_rate, queue_capacity);
    std::unique_ptr<Frame> frame;
    while (!m_display_exit.load()) {
        if (!m_frame_queue.pop(frame, 100ms)) {
            pacer.reset(); // The stream paused: start a fresh schedule with the next frame.
            continue;
        }
        const auto schedule = pacer.schedule(Slic3r::FramePacer::Clock::now(), m_frame_queue.size());
        if (schedule.skip_to_newest)
            while (m_frame_queue.pop(frame, 0ms)) {}
        std::this_thread::sleep_until(schedule.show_at);
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            // Stop() or a new Load() has moved on: leave its idle image in place.
            if (m_url != url)
                break;
            // Share the data with m_frame and drop this thread's reference while still locked.
            m_frame = *frame;
            frame.reset();
        }
        RequestRefresh();
    }
}

void wxMediaCtrl3::PlayThread()
{
    using namespace std::chrono_literals;
    std::shared_ptr<wxURI> url;
    std::unique_lock<std::mutex> lk(m_mutex);
    while (true) {
        m_cond.wait(lk, [this, &url] { return m_thread_exit || m_url != url; });
        if (m_thread_exit)
            break;
        url = m_url;
        const int generation = m_generation.current();
        if (url == nullptr)
            continue;
        if (!url->HasScheme()) {
            if (m_url == url)
                m_error = 2;
            NotifyStopped();
            continue;
        }
        const wxString scheme = url->GetScheme();
        const bool generic_ffmpeg = scheme.CmpNoCase("http") == 0 || scheme.CmpNoCase("https") == 0 ||
                                    scheme.CmpNoCase("rtsp") == 0 || scheme.CmpNoCase("rtsps") == 0;
        int error = 0;
        if (generic_ffmpeg) {
            error = PlayFfmpeg(url, lk);
        } else {
            lk.unlock();
            Bambu_Tunnel tunnel = nullptr;
            error = Bambu_Create(&tunnel, url->BuildURI().ToUTF8());
            if (error == 0) {
                Bambu_SetLogger(tunnel, &wxMediaCtrl3::bambu_log, this);
                error = Bambu_Open(tunnel);
                if (error == 0)
                    error = Bambu_would_block;
            }
            lk.lock();
            while (error == int(Bambu_would_block)) {
                m_cond.wait_for(lk, 100ms);
                if (m_url != url) {
                    error = 1;
                    break;
                }
                lk.unlock();
                error = Bambu_StartStream(tunnel, true);
                lk.lock();
            }
            // Moved on while the last start ran unlocked: the next stream reports its own size
            if (error == 0 && m_url != url)
                error = 1;
            Bambu_StreamInfo info;
            if (error == 0)
                error = Bambu_GetStreamInfo(tunnel, 0, &info);
            AVVideoDecoder decoder;
            size_t         capacity = 1;
            const bool     opened   = error == 0;
            if (opened) {
                decoder.open(info);
                m_video_size = { info.format.video.width, info.format.video.height };
                adjust_frame_size(m_frame_size, m_video_size, GetSize());
                NotifyStopped();
                // Hold at most ~300 ms of frames (at least one), which bounds how far behind the picture can fall.
                const int    frame_rate = std::max(info.format.video.frame_rate, 1);
                capacity                = static_cast<size_t>(std::max(300 * frame_rate / 1000, 1));
                m_frame_queue.clear();
                m_frame_queue.set_capacity(capacity);
                m_display_exit.store(false);
                m_display_thread = std::thread([this, url, frame_rate, capacity] { DisplayThread(url, frame_rate, capacity); });
            }
            Bambu_Sample sample;
            if (error == 0) {
                lk.unlock();
                error = Bambu_ReadSample(tunnel, &sample);
                lk.lock();
            }
            // Bound for how long a backlog may hold the picture still while it is decoded.
            const auto max_hold = 300ms;
            auto       last_shown = std::chrono::steady_clock::now();
            size_t     ready_in_a_row = 0;
            while (opened && (error == 0 || error == int(Bambu_would_block))) {
                if (error == int(Bambu_would_block)) {
                    // Poll often enough that frames arrive one by one rather than in bursts.
                    m_cond.wait_for(lk, 10ms);
                    if (m_url != url) {
                        error = 1;
                        break;
                    }
                    lk.unlock();
                    error = Bambu_ReadSample(tunnel, &sample);
                    lk.lock();
                    continue;
                }
                auto frame_size = m_frame_size;
                lk.unlock();
                decoder.decode(sample);
                // Never wait here: the tunnel must be drained as fast as frames arrive, or they
                // queue up inside it and the picture falls further behind for good. More samples
                // already waiting in a row than the queue holds means the stream is behind, after a
                // stall or while the app was in the background, not a burst the pacer can smooth:
                // every frame must still be decoded, but only the newest is converted and shown,
                // so the picture jumps back to live instead of playing the backlog fast.
                error          = Bambu_ReadSample(tunnel, &sample);
                ready_in_a_row = error == 0 ? ready_in_a_row + 1 : 0;
                std::unique_ptr<Frame> frame;
                const auto now = std::chrono::steady_clock::now();
                if (ready_in_a_row <= capacity || now - last_shown >= max_hold) {
                    frame = std::make_unique<Frame>();
#ifdef _WIN32
                    decoder.toWxBitmap(*frame, frame_size);
#else
                    decoder.toWxImage(*frame, frame_size);
#endif
                    last_shown = now;
                }
                lk.lock();
                if (m_url != url) {
                    error = 1;
                    break;
                }
                if (frame && frame->IsOk())
                    m_frame_queue.push(std::move(frame));
            }
            if (m_display_thread.joinable()) {
                lk.unlock();
                m_display_exit.store(true);
                m_display_thread.join();
                m_frame_queue.clear();
                lk.lock();
            }
            if (tunnel) {
                lk.unlock();
                Bambu_Close(tunnel);
                Bambu_Destroy(tunnel);
                tunnel = nullptr;
                lk.lock();
            }
        }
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
