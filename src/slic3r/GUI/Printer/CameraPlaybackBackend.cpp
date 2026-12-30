#include "ICameraPlaybackBackend.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <wx/string.h>
#include <wx/uri.h>

std::unique_ptr<ICameraPlaybackBackend> make_ffmpeg_playback_backend();

namespace {

struct RegisteredCameraPlaybackBackend
{
    std::string                    id;
    CameraPlaybackBackendFactory   factory;
    CameraPlaybackBackendMatcher   matcher;
    bool                           fallback = false;
};

std::mutex& registry_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::vector<RegisteredCameraPlaybackBackend>& registered_camera_playback_backends()
{
    static std::vector<RegisteredCameraPlaybackBackend> backends;
    return backends;
}

} // namespace

void register_camera_playback_backend(const std::string& backend_id, CameraPlaybackBackendFactory factory,
                                      CameraPlaybackBackendMatcher matcher)
{
    if (backend_id.empty() || !factory)
        return;
    std::lock_guard<std::mutex> lock(registry_mutex());
    auto&                        backends = registered_camera_playback_backends();
    for (auto& backend : backends) {
        if (backend.id == backend_id) {
            backend.factory  = std::move(factory);
            backend.matcher  = std::move(matcher);
            backend.fallback = false;
            return;
        }
    }
    backends.push_back(RegisteredCameraPlaybackBackend{backend_id, std::move(factory), std::move(matcher), false});
}

void register_camera_playback_fallback_backend(const std::string& backend_id, CameraPlaybackBackendFactory factory)
{
    if (backend_id.empty() || !factory)
        return;
    std::lock_guard<std::mutex> lock(registry_mutex());
    auto&                        backends = registered_camera_playback_backends();
    for (auto& backend : backends) {
        if (backend.id == backend_id) {
            backend.factory  = std::move(factory);
            backend.matcher  = {};
            backend.fallback = true;
            return;
        }
    }
    backends.push_back(RegisteredCameraPlaybackBackend{backend_id, std::move(factory), {}, true});
}

std::unique_ptr<ICameraPlaybackBackend> make_camera_playback_backend(const wxURI& url, const std::string& backend_id)
{
    if (!backend_id.empty()) {
        std::lock_guard<std::mutex> lock(registry_mutex());
        for (auto& backend : registered_camera_playback_backends()) {
            if (backend.id == backend_id && backend.factory)
                return backend.factory();
        }
    }

    if (url.HasScheme()) {
        const wxString scheme = url.GetScheme();
        if (scheme.CmpNoCase("http") == 0 || scheme.CmpNoCase("https") == 0 ||
            scheme.CmpNoCase("rtsp") == 0 || scheme.CmpNoCase("rtsps") == 0)
            return make_ffmpeg_playback_backend();
    }

    std::lock_guard<std::mutex> lock(registry_mutex());
    for (auto& backend : registered_camera_playback_backends()) {
        if (!backend.fallback && backend.factory && backend.matcher && backend.matcher(url))
            return backend.factory();
    }
    for (auto& backend : registered_camera_playback_backends()) {
        if (backend.fallback && backend.factory)
            return backend.factory();
    }
    return nullptr;
}
