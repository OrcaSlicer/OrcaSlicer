#include "BambuCameraBackend.hpp"
#include "slic3r/Utils/BBLCameraBackend.hpp"
#include "ICameraPlaybackBackend.hpp"

#include "slic3r/GUI/AVVideoDecoder.hpp"
#include "slic3r/GUI/Printer/StaticBambuLib.hpp"
#include "slic3r/GUI/Printer/BambuTunnel.h"
#include "libslic3r/DropOldestQueue.hpp"
#include "libslic3r/FramePacer.hpp"

#include <algorithm>
#include <atomic>
#include <boost/log/trivial.hpp>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include <wx/string.h>
#include <wx/uri.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace Slic3r { namespace GUI {

namespace {

struct LoggerContext
{
    const CameraPlaybackSink *sink = nullptr;
};

void bambu_log(void *ctx, int level, tchar const *msg2)
{
#ifdef _WIN32
    wxString msg(msg2);
#else
    wxString msg = wxString::FromUTF8(msg2);
#endif
    if (level == 1) {
        LoggerContext *context = static_cast<LoggerContext *>(ctx);
        if (msg.EndsWith("]")) {
            int n = msg.find_last_of('[');
            if (n != wxString::npos) {
                long val = 0;
                if (msg.SubString(n + 1, msg.Length() - 2).ToLong(&val))
                    context->sink->error((int) val);
            }
        } else if (msg.Contains("stat_log")) {
            context->sink->statistics(msg.Mid(msg.Find(' ') + 1));
        }
    }
    BOOST_LOG_TRIVIAL(info) << msg.ToUTF8().data();
}

class BambuTunnelBackend final : public ICameraPlaybackBackend
{
public:
    int run(const wxURI& url, const CameraPlaybackSink& sink) override;

private:
    using Frame = CameraFrame;

    void DisplayThread(int frame_rate, size_t queue_capacity, const CameraPlaybackSink& sink);

    Slic3r::DropOldestQueue<std::unique_ptr<Frame>> m_frame_queue{1};
    std::thread m_display_thread;
    std::atomic_bool m_display_exit{false};
};

int BambuTunnelBackend::run(const wxURI& url, const CameraPlaybackSink& sink)
{
    using namespace std::chrono_literals;
    LoggerContext logger_context{&sink};
    Bambu_Tunnel tunnel = nullptr;
    // Hold the lease from Create through Close/Destroy and the display thread's join.
    StaticBambuLib::Lease lib = StaticBambuLib::get();
    if (!lib)
        return -2;
    int error = lib->Bambu_Create(&tunnel, url.BuildURI().ToUTF8());
    if (error == 0) {
        lib->Bambu_SetLogger(tunnel, &bambu_log, &logger_context);
        error = lib->Bambu_Open(tunnel);
        if (error == 0)
            error = Bambu_would_block;
    }
    while (error == int(Bambu_would_block)) {
        if (sink.wait_cancelled(100ms)) {
            error = 1;
            break;
        }
        error = lib->Bambu_StartStream(tunnel, true);
    }
    // Moved on while the last start ran unlocked: the next stream reports its own size
    if (error == 0 && sink.cancelled())
        error = 1;
    Bambu_StreamInfo info;
    if (error == 0)
        error = lib->Bambu_GetStreamInfo(tunnel, 0, &info);
    AVVideoDecoder decoder;
    size_t         capacity = 1;
    const bool     opened   = error == 0;
    if (opened) {
        decoder.open(info.sub_type == AVC1 ? AV_CODEC_ID_H264 : AV_CODEC_ID_MJPEG);
        sink.ready(wxSize{info.format.video.width, info.format.video.height}, false);
        // Hold at most ~300 ms of frames (at least one), which bounds how far behind the picture can fall.
        const int    frame_rate = std::max(info.format.video.frame_rate, 1);
        capacity                = static_cast<size_t>(std::max(300 * frame_rate / 1000, 1));
        m_frame_queue.clear();
        m_frame_queue.set_capacity(capacity);
        m_display_exit.store(false);
        m_display_thread = std::thread([this, frame_rate, capacity, &sink] {
            DisplayThread(frame_rate, capacity, sink);
        });
    }
    Bambu_Sample sample;
    if (error == 0)
        error = lib->Bambu_ReadSample(tunnel, &sample);
    // Bound for how long a backlog may hold the picture still while it is decoded.
    const auto max_hold = 300ms;
    auto       last_shown = std::chrono::steady_clock::now();
    size_t     ready_in_a_row = 0;
    while (opened && (error == 0 || error == int(Bambu_would_block))) {
        if (error == int(Bambu_would_block)) {
            // Poll often enough that frames arrive one by one rather than in bursts.
            if (sink.wait_cancelled(10ms)) {
                error = 1;
                break;
            }
            error = lib->Bambu_ReadSample(tunnel, &sample);
            continue;
        }
        const CameraRenderTarget target = sink.render_target();
        auto frame_size = target.size;
        decoder.decode(sample.buffer, sample.size);
        // Never wait here: the tunnel must be drained as fast as frames arrive, or they
        // queue up inside it and the picture falls further behind for good. More samples
        // already waiting in a row than the queue holds means the stream is behind, after a
        // stall or while the app was in the background, not a burst the pacer can smooth:
        // every frame must still be decoded, but only the newest is converted and shown,
        // so the picture jumps back to live instead of playing the backlog fast.
        error          = lib->Bambu_ReadSample(tunnel, &sample);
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
        if (sink.cancelled()) {
            error = 1;
            break;
        }
        if (frame && frame->IsOk())
            m_frame_queue.push(std::move(frame));
    }
    if (m_display_thread.joinable()) {
        m_display_exit.store(true);
        m_display_thread.join();
        m_frame_queue.clear();
    }
    if (tunnel) {
        lib->Bambu_Close(tunnel);
        lib->Bambu_Destroy(tunnel);
        tunnel = nullptr;
    }
    return error;
}

void BambuTunnelBackend::DisplayThread(int frame_rate, size_t queue_capacity, const CameraPlaybackSink& sink)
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
        if (!sink.present(*frame))
            break;
    }
}

} // namespace

std::unique_ptr<ICameraPlaybackBackend> make_bambu_tunnel_playback_backend()
{
    return std::make_unique<BambuTunnelBackend>();
}

void register_bambu_camera_playback_backend(CameraPlaybackRegistry& registry)
{
    registry.add(BBL_CAMERA_BACKEND_ID,
                 [] { return make_bambu_tunnel_playback_backend(); },
                 [](const wxURI& url) {
                     return url.HasScheme() && url.GetScheme().CmpNoCase("bambu") == 0;
                 });
}

}} // namespace Slic3r::GUI
