#pragma once

#include "ICameraPlaybackBackend.hpp"

#include <memory>

namespace Slic3r { namespace GUI {

void register_bambu_camera_playback_backend(::CameraPlaybackRegistry& registry);
std::unique_ptr<ICameraPlaybackBackend> make_bambu_tunnel_playback_backend();

}} // namespace Slic3r::GUI
