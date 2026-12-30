#pragma once

#include "slic3r/Utils/CameraStream.hpp"

#include <string>

#include <wx/string.h>

namespace Slic3r { namespace GUI {

// User-facing messages for camera failures and LAN fallback.
wxString camera_failed_message(int failed_code, bool was_playing);
wxString camera_problem_message(CameraProblem problem);
wxString camera_lan_connection_failed_title();

// Picture shown before playback starts, following the selected printer preset's vendor.
wxString camera_idle_image_path();

// Developer-only diagnostic hooks.
bool     camera_stat_debug_size_enabled();
void     maybe_start_camera_ping_test(int failed_code);
void     append_camera_developer_dump_url(wxString& url);
std::string camera_refresh_callback_string();

// Stream path parsing and LAN troubleshooting policy.
std::string camera_stream_path_name(const wxString& url);
bool        camera_stream_path_is_local(const std::string& path);
bool        camera_should_prompt_lan_address(int failed_code, int last_state, int failed_retry, bool user_triggered, bool local);
std::string log_camera_stop_diagnostics(const wxString& url, int last_state, int failed_code, int failed_retry);

// Diagnostic logs, with the same redaction and fields as the camera player used.
void log_camera_play_diagnostics(const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options, int remote_proto);
void log_camera_play_lan_url(const CameraDeviceSnapshot& snapshot, const std::string& url);
void log_camera_play_remote_url(const std::string& url);
void log_camera_toggle_stream_lan_url(const CameraDeviceSnapshot& snapshot, const std::string& url);
void log_camera_toggle_stream_remote_url(const std::string& url);
void log_camera_status(const wxString& msg, const CameraDeviceSnapshot& snapshot);

}} // namespace Slic3r::GUI
