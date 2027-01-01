#pragma once

#include "slic3r/Utils/CameraStream.hpp"

#include <functional>
#include <memory>
#include <string>

class wxWindow;
class wxEvtHandler;

namespace Slic3r {

class NetworkAgent;

namespace GUI {

struct VirtualCameraCallbacks {
    std::weak_ptr<int>                      lifetime;
    std::function<bool(const std::string&)> is_current_machine;
    std::function<void(bool)>               set_streaming;
    std::function<void()>                   retry;
};

bool read_virtual_camera_url(std::string* url);

void toggle_virtual_camera(wxWindow* parent, wxEvtHandler* event_handler, NetworkAgent* agent,
                           const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options,
                           bool streaming, const VirtualCameraCallbacks& callbacks);

}} // namespace Slic3r::GUI
