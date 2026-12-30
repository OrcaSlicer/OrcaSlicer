#include "ICameraPlaybackBackend.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <wx/uri.h>

std::unique_ptr<ICameraPlaybackBackend> make_ffmpeg_playback_backend();

namespace {

struct RegisteredCameraPlaybackBackend
{
    std::string                    id;
    CameraPlaybackBackendFactory   factory;
    CameraPlaybackBackendMatcher   matcher;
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
            backend.factory = std::move(factory);
            backend.matcher = std::move(matcher);
            return;
        }
    }
    backends.push_back(RegisteredCameraPlaybackBackend{backend_id, std::move(factory), std::move(matcher)});
}

std::unique_ptr<ICameraPlaybackBackend> make_camera_playback_backend(const wxURI& url, const std::string& backend_id)
{
    CameraPlaybackBackendFactory factory;

    {
        std::lock_guard<std::mutex> lock(registry_mutex());
        auto&                        backends = registered_camera_playback_backends();

        if (!backend_id.empty()) {
            for (const auto& backend : backends) {
                if (backend.id == backend_id && backend.factory) {
                    factory = backend.factory;
                    break;
                }
            }
        }
        if (!factory) {
            for (const auto& backend : backends) {
                if (backend.factory && backend.matcher && backend.matcher(url)) {
                    factory = backend.factory;
                    break;
                }
            }
        }
    }

    if (factory)
        return factory();
    return make_ffmpeg_playback_backend();
}
