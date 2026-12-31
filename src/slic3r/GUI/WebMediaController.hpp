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

    // How the camera is mounted, applied to the snapshots of the next Play()
    void set_orientation(const CameraOrientation& orientation);

    void Play() override;

    void Stop() override;

private:
    wxWebView* m_webview = nullptr;
    std::string m_url;
    CameraStreamMode m_stream_mode = CameraStreamMode::http;
    CameraOrientation m_orientation;
};

}} // namespace Slic3r::GUI
