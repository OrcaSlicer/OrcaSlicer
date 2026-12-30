#pragma once

#include "ICameraPlaybackBackend.hpp"

#include <memory>

namespace Slic3r { namespace GUI {

std::unique_ptr<ICameraPlaybackBackend> make_bambu_tunnel_playback_backend();

}} // namespace Slic3r::GUI
