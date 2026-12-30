#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <string>

#include <wx/bitmap.h>
#include <wx/gdicmn.h>
#include <wx/image.h>
#include <wx/string.h>
#include <wx/uri.h>

#include "slic3r/Utils/CameraStream.hpp"

#ifdef _WIN32
using CameraFrame = wxBitmap;
#else
using CameraFrame = wxImage;
#endif

struct CameraRenderTarget
{
    wxSize                     size;
    Slic3r::CameraOrientation orientation;
};

struct CameraPlaybackSink
{
    std::function<bool()>                       cancelled;
    std::function<bool(std::chrono::milliseconds)> wait_cancelled;
    std::function<bool(wxSize, bool)>           ready;
    std::function<CameraRenderTarget()>         render_target;
    std::function<bool(CameraFrame&)>           present;
    std::function<void(int)>                    error;
    std::function<void(const wxString&)>        statistics;
};

class ICameraPlaybackBackend
{
public:
    virtual ~ICameraPlaybackBackend() = default;

    virtual int run(const wxURI& url, const CameraPlaybackSink& sink) = 0;
};

using CameraPlaybackBackendFactory = std::function<std::unique_ptr<ICameraPlaybackBackend>()>;
using CameraPlaybackBackendMatcher = std::function<bool(const wxURI&)>;

void register_camera_playback_backend(const std::string& backend_id, CameraPlaybackBackendFactory factory,
                                      CameraPlaybackBackendMatcher matcher = {});

// Fallback backend for URLs no specific matcher claims.
void register_camera_playback_fallback_backend(const std::string& backend_id, CameraPlaybackBackendFactory factory);

std::unique_ptr<ICameraPlaybackBackend> make_camera_playback_backend(const wxURI& url, const std::string& backend_id = {});
