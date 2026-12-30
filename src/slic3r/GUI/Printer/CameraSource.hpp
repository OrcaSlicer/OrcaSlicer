#pragma once

#include "slic3r/Utils/CameraStream.hpp"

namespace Slic3r {

class MachineObject;

namespace GUI {

// Captures the camera inputs the device currently reports. Requested agents read the
// private connection fields; reported agents only get the attachment/dev_id identity.
CameraDeviceSnapshot capture_camera_snapshot(MachineObject* object, CameraAcquisition acquisition);

}} // namespace Slic3r::GUI
