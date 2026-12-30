#include "ICameraPlaybackBackend.hpp"

#include "slic3r/GUI/AVVideoDecoder.hpp"
#include "slic3r/GUI/wxMediaCtrl3.h"
#include "slic3r/Utils/CameraStream.hpp"

#include <boost/log/trivial.hpp>
#include <cstdarg>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include <wx/bitmap.h>
#include <wx/gdicmn.h>
#include <wx/image.h>
#include <wx/string.h>
#include <wx/uri.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/log.h>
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

static int ffmpeg_interrupt_callback(void *opaque)
{
    const CameraPlaybackSink *sink = static_cast<const CameraPlaybackSink *>(opaque);
    return sink->cancelled() ? 1 : 0;
}

class FfmpegBackend final : public ICameraPlaybackBackend
{
public:
    int run(const wxURI& url, const CameraPlaybackSink& sink) override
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

        format_context->interrupt_callback = {&ffmpeg_interrupt_callback, const_cast<CameraPlaybackSink *>(&sink)};
        format_context->flags |= AVFMT_FLAG_NOBUFFER;
        format_context->max_delay = 0;

        auto finish = [&](int error) {
            avformat_close_input(&format_context);
            avformat_network_deinit();
            return error;
        };

        // The registry falls back to this backend for URLs no matcher claims, so
        // reject anything that is not a network stream: file://, fd: and pipe: URLs
        // must not be opened as local input.
        const wxString scheme = url.GetScheme();
        const bool http_stream = scheme.CmpNoCase("http") == 0 || scheme.CmpNoCase("https") == 0;
        const bool rtsp_stream = scheme.CmpNoCase("rtsp") == 0 || scheme.CmpNoCase("rtsps") == 0;
        if (!url.HasScheme() || (!http_stream && !rtsp_stream))
            return finish(2);

        const std::string uri = url.BuildURI().ToUTF8().data();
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
        int error = avformat_open_input(&format_context, uri.c_str(), nullptr, &options);
        av_dict_free(&options);
        if (error < 0)
            return finish(2);

        error = avformat_find_stream_info(format_context, nullptr);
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
            if (sink.cancelled())
                return false;
            if (!size.IsFullySpecified() || size.x <= 0 || size.y <= 0)
                return false;
            // A camera turned a quarter shows its picture the other way round
            return sink.ready(size, true);
        };
        bool have_size = apply_video_size({format_context->streams[video_stream]->codecpar->width,
                                          format_context->streams[video_stream]->codecpar->height});
        int size_probe_frames = 0; // frames spent still waiting for a usable size

        AVPacket *packet = av_packet_alloc();
        if (!packet)
            return finish(2);

        while (!sink.cancelled()) {
            error = av_read_frame(format_context, packet);
            if (sink.cancelled())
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
                    const CameraRenderTarget target = sink.render_target();
                    auto frame_size = target.size;
                    const Slic3r::CameraOrientation orientation = target.orientation;
                    if (orientation.rotation == 90 || orientation.rotation == 270)
                        frame_size = {frame_size.y, frame_size.x}; // decoded as the camera sends it, turned after
#ifdef _WIN32
                    CameraFrame frame;
                    if (orientation.is_identity()) {
                        decoder.toWxBitmap(frame, frame_size);
                    } else if (wxImage image; decoder.toWxImage(image, frame_size)) {
                        frame = wxBitmap(orient_camera_frame(image, frame_size, orientation));
                    }
#else
                    CameraFrame frame;
                    decoder.toWxImage(frame, frame_size);
                    if (frame.IsOk() && !orientation.is_identity())
                        frame = orient_camera_frame(frame, frame_size, orientation);
#endif
                    if (!sink.present(frame))
                        break;
                }
            }
            av_packet_unref(packet);
        }

        av_packet_free(&packet);
        return finish(sink.cancelled() ? 1 : 2);
    }
};

std::unique_ptr<ICameraPlaybackBackend> make_ffmpeg_playback_backend()
{
    return std::make_unique<FfmpegBackend>();
}
