#include "ICameraPlaybackBackend.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <wx/uri.h>

CameraPlaybackRegistry& camera_playback_registry()
{
    static CameraPlaybackRegistry registry;
    return registry;
}

void CameraPlaybackRegistry::add(const std::string& id, CameraPlaybackBackendFactory factory,
                                 CameraPlaybackBackendMatcher matcher)
{
    if (id.empty() || !factory)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& entry : m_entries) {
        if (entry.id == id) {
            entry.factory = std::move(factory);
            entry.matcher = std::move(matcher);
            return;
        }
    }
    m_entries.push_back(Entry{id, std::move(factory), std::move(matcher)});
}

std::unique_ptr<ICameraPlaybackBackend> CameraPlaybackRegistry::make(const wxURI& url, const std::string& id) const
{
    CameraPlaybackBackendFactory factory;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!id.empty()) {
            for (const auto& entry : m_entries) {
                if (entry.id == id && entry.factory) {
                    factory = entry.factory;
                    break;
                }
            }
        }
        if (!factory) {
            for (const auto& entry : m_entries) {
                if (entry.factory && entry.matcher && entry.matcher(url)) {
                    factory = entry.factory;
                    break;
                }
            }
        }
    }

    if (factory)
        return factory();
    return make_ffmpeg_playback_backend();
}

void register_camera_playback_backend(const std::string& backend_id, CameraPlaybackBackendFactory factory,
                                      CameraPlaybackBackendMatcher matcher)
{
    camera_playback_registry().add(backend_id, std::move(factory), std::move(matcher));
}

std::unique_ptr<ICameraPlaybackBackend> make_camera_playback_backend(const wxURI& url, const std::string& backend_id)
{
    return camera_playback_registry().make(url, backend_id);
}
