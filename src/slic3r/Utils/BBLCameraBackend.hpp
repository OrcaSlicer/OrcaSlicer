#pragma once

#include "CameraStream.hpp"

#include <string>

namespace Slic3r { namespace GUI {

// Bambu-owned playback backend identity and lazy library preparation.
const std::string& bambu_camera_playback_backend_id();
void prepare_bambu_camera_playback_backend();

// Diagnostic play log for the requested camera path.
void log_camera_play_diagnostics(const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options, int remote_proto);

}} // namespace Slic3r::GUI
