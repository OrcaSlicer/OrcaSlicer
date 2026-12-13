#pragma once

#include <slic3r/GUI/IMediaController.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>

#include <string>
#include <wx/uri.h>

class wxWebView;

namespace Slic3r { namespace GUI {

class WebMediaController : public IMediaController
{
public:
    explicit WebMediaController(wxWebView* webview);

    void Load(wxURI url) override;

    void set_mode(CameraStreamMode mode);

    // Turns the snapshot view's frames as the video view turns its own: rotated clockwise by a quarter-turn
    // `rotation` (0, 90, 180 or 270; anything else is none), then mirrored. Takes effect at the next Play().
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
};

}} // namespace Slic3r::GUI
