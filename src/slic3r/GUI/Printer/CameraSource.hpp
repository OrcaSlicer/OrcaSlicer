#pragma once

#include "slic3r/Utils/CameraStream.hpp"

#include <functional>
#include <memory>
#include <string>

namespace Slic3r {

class MachineObject;
class NetworkAgent;

namespace GUI {

// Captures the camera inputs the device currently reports. Requested agents read the
// private connection fields; reported agents only get the attachment/dev_id identity.
CameraDeviceSnapshot capture_camera_snapshot(MachineObject* object, CameraAcquisition acquisition);

// The cloud provider of the printer the device page currently drives. With cross-agent
// selection this follows the live agent, not necessarily the selected preset's agent.
std::string camera_cloud_provider();

// Completes a cloud camera lookup and posts one GUI continuation for it. The lifetime token
// guards both completion and the queued continuation; an expired token drops the lookup.
// log_remote receives the success URL or failure detail for redacted diagnostics.
void request_camera_lookup(NetworkAgent* agent, CameraCloudLookup lookup, std::weak_ptr<int> lifetime,
                           std::function<void(const std::string&)> log_remote,
                           std::function<void(CameraResult)> ready);

}} // namespace Slic3r::GUI
