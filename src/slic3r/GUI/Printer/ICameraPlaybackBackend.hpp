#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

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

class CameraPlaybackRegistry
{
public:
    void add(const std::string& id, CameraPlaybackBackendFactory factory,
             CameraPlaybackBackendMatcher matcher = {});
    std::unique_ptr<ICameraPlaybackBackend> make(const wxURI& url, const std::string& id = {}) const;

private:
    struct Entry
    {
        std::string                  id;
        CameraPlaybackBackendFactory factory;
        CameraPlaybackBackendMatcher matcher;
    };

    mutable std::mutex m_mutex;
    std::vector<Entry> m_entries;
};

CameraPlaybackRegistry& camera_playback_registry();
std::unique_ptr<ICameraPlaybackBackend> make_ffmpeg_playback_backend();

// Compatibility wrappers around the process-wide camera playback registry.
// Matchers run while the registry mutex is held, so they must not call the
// registration or resolution functions.
void register_camera_playback_backend(const std::string& backend_id, CameraPlaybackBackendFactory factory,
                                      CameraPlaybackBackendMatcher matcher = {});

// Resolution order: an explicit non-empty backend id is used first, then the
// first registered URL matcher that accepts the URL, otherwise the default
// FFmpeg backend.
std::unique_ptr<ICameraPlaybackBackend> make_camera_playback_backend(const wxURI& url, const std::string& backend_id = {});
