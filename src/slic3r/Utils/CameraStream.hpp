#ifndef slic3r_Utils_CameraStream_hpp_
#define slic3r_Utils_CameraStream_hpp_

#include "PrinterNetworkTypes.hpp"

#include <functional>
#include <string>
#include <variant>
#include <vector>

namespace Slic3r {

enum class CameraStreamMode {
    none = 0,
    http,  // LAN or Cloud
    https, // LAN or Cloud over TLS
    rtsp,  // LAN only
    webrtc, // Cloud only
    http_snapshot // HTTP endpoint returning one image per request
};

// How a camera is mounted: its picture is turned clockwise by rotation degrees (0, 90, 180 or 270), then mirrored, as
// Moonraker's webcam settings and the web frontends have it
struct CameraOrientation {
    int  rotation        = 0;
    bool flip_horizontal = false;
    bool flip_vertical   = false;

    bool is_identity() const { return rotation == 0 && !flip_horizontal && !flip_vertical; }
    bool operator==(const CameraOrientation& other) const
    {
        return rotation == other.rotation && flip_horizontal == other.flip_horizontal && flip_vertical == other.flip_vertical;
    }
    bool operator!=(const CameraOrientation& other) const { return !(*this == other); }
};

// One of a printer's cameras, as an agent with several lists them
struct CameraInfo {
    std::string       name; // shown in the camera picker; empty for the picker to number it
    std::string       uid;  // stable across connections, to remember the user's choice, and never shown
    CameraStreamMode  mode = CameraStreamMode::none;
    std::string       url;
    CameraOrientation orientation;
};

enum class CameraAcquisition {
    Reported,
    Requested
};

enum class CameraPurpose {
    Playback,
    VirtualCamera
};

// Snapshot of one printer's camera inputs. Connection/vendor fields are populated only for
// agents that acquire the camera through plan_camera_stream().
struct CameraDeviceSnapshot {
    bool        attached = false;
    std::string dev_id;

    bool          info_ready = false;
    bool          has_push = false;
    bool          has_camera = false;
    bool          busy = false;
    bool          lan_only = false;
    std::string   address;
    std::string   access_code;
    std::string   firmware;
    std::string   series;
    LiveviewLocal local = LVL_None;
    LiveviewRemote remote = LVR_None; // effective remote transport (get_liveview_remote())
    std::string   tutk_state;
};

struct CameraDescriptor {
    CameraStreamMode  mode = CameraStreamMode::none;
    CameraOrientation orientation;
    std::string       url;
    bool              exists = false;
    bool              enabled = false;
    std::string       backend_id;
};

struct CameraOpenOptions {
    CameraPurpose purpose = CameraPurpose::Playback;
    bool          skip_local = false;
    bool          enabled = false;
    bool          exists = false;
    std::string   client_id;
    std::string   client_version;
    std::string   refresh_url;
};

enum class CameraProblem {
    NotConnected,
    Busy,
    Missing,
    Firmware,
    LanDisabled,
    AddressRequired,
    ConnectionFailed
};

struct CameraTarget {
    std::string url;
};

struct CameraFailure {
    CameraProblem problem = CameraProblem::NotConnected;
    int           code = 0;
    std::string   detail;
    std::string   attempted_url;
};

using CameraResult = std::variant<CameraTarget, CameraFailure>;

struct CameraCloudLookup {
    std::string                         request;
    std::function<CameraResult(std::string)> complete;
};

struct CameraPlan {
    std::variant<CameraTarget, CameraFailure, CameraCloudLookup> action;
    bool skip_local_next = false;
};

} // namespace Slic3r

#endif // slic3r_Utils_CameraStream_hpp_
