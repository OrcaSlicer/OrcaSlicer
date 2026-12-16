#pragma once

#include <slic3r/GUI/IMediaController.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>

#include <functional>
#include <string>
#include <utility>
#include <wx/uri.h>

class wxWebView;

namespace Slic3r { namespace GUI {

class WebMediaController : public IMediaController
{
public:
    explicit WebMediaController(wxWebView* webview);

    void Load(wxURI url) override;

    void set_mode(CameraStreamMode mode);

    // Called when the snapshot page cannot load a frame for long enough to call the stream failed.
    // It runs on the UI thread, from the page's script message.
    using FailureFn = std::function<void()>;
    void set_failure_callback(FailureFn fn) { m_failure_callback = std::move(fn); }

    // Turns the snapshot view's frames as the video view turns its own: rotated clockwise by a quarter-turn
    // `rotation` (0, 90, 180 or 270; anything else is none), then mirrored. It applies at once while a
    // snapshot plays, and otherwise at the next Play().
    void set_orientation(bool flip_horizontal, bool flip_vertical, int rotation);

    void Play() override;

    void Stop() override;

private:
    wxWebView* m_webview = nullptr;
    std::string m_url;
    CameraStreamMode m_stream_mode = CameraStreamMode::http;
    bool m_flip_horizontal = false;
    bool m_flip_vertical   = false;
    int  m_rotation        = 0;
    // True while the snapshot page is shown, so an orientation change can be applied to it.
    bool m_playing = false;
    FailureFn m_failure_callback;
};

}} // namespace Slic3r::GUI
