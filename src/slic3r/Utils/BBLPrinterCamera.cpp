#include "BBLPrinterAgent.hpp"

#include "BBLCameraBackend.hpp"
#include "BBLNetworkPlugin.hpp"
#include "CameraStream.hpp"
#include "IPrinterAgent.hpp"
#include "PrinterCommLogger.hpp"
#include "PrinterNetworkTypes.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <cstddef>
#include <cstdlib>
#include <string>

namespace Slic3r {

namespace {

LiveviewRemote bbl_effective_remote(const CameraDeviceSnapshot& snapshot)
{
    if (snapshot.series == "series_o" && BBLNetworkPlugin::instance().use_legacy_network())
        return LVR_None;
    return snapshot.remote;
}

void log_camera_play_diagnostics(const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options, LiveviewRemote remote)
{
    const int remote_proto = static_cast<int>(remote);
    BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl::Play: " << int(snapshot.local) << remote_proto << false;
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "play",
                                           {{"lan_mode", snapshot.lan_only},
                                            {"lan_proto", int(snapshot.local)},
                                            {"remote_proto", remote_proto},
                                            {"disable_lan", false},
                                            {"has_lan_ip", !snapshot.address.empty()},
                                            {"tutk_state", snapshot.tutk_state},
                                            {"camera_exists", options.exists},
                                            {"device_busy", snapshot.busy}}));
}

std::string bbl_lan_url(const CameraDeviceSnapshot& snapshot, const std::string& username, const CameraOpenOptions& options)
{
    const bool virtual_camera = options.purpose == CameraPurpose::VirtualCamera;
    std::string url;
    if (snapshot.local == LVL_Local)
        url = "bambu:///local/" + snapshot.address + ".?port=6000&user=" + username + "&passwd=" + snapshot.access_code;
    else if (snapshot.local == LVL_Rtsps)
        url = "bambu:///rtsps___" + username + ":" + snapshot.access_code + "@" + snapshot.address + "/streaming/live/1?proto=rtsps";
    else if (snapshot.local == LVL_Rtsp)
        url = "bambu:///rtsp___" + username + ":" + snapshot.access_code + "@" + snapshot.address + "/streaming/live/1?proto=rtsp";
    url += "&device=" + snapshot.dev_id;
    if (!virtual_camera)
        url += "&net_ver=" + BBLNetworkPlugin::instance().get_version();
    url += "&dev_ver=" + snapshot.firmware;
    if (!virtual_camera) {
        url += "&cli_id=" + options.client_id;
        url += "&cli_ver=" + options.client_version;
    }
    return url;
}

CameraCloudLookup bbl_cloud_lookup(const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options, LiveviewRemote remote,
                                   const std::string& agent_version)
{
    static const char* protocols[] = {"", "\"tutk\"", "\"agora\"", "\"tutk\",\"agora\""};
    CameraCloudLookup lookup;
    lookup.request = snapshot.dev_id + "|" + snapshot.firmware + "|" + protocols[static_cast<int>(remote)];
    lookup.complete = [dev_id = snapshot.dev_id, net_ver = agent_version, firmware = snapshot.firmware,
                       refresh_url = options.refresh_url, cli_id = options.client_id, cli_ver = options.client_version]
                      (std::string url) -> CameraResult {
        if (!url.empty() && boost::algorithm::starts_with(url, "bambu:///")) {
            url += "&device=" + dev_id;
            url += "&net_ver=" + net_ver;
            url += "&dev_ver=" + firmware;
            url += "&refresh_url=" + refresh_url;
            url += "&cli_id=" + cli_id;
            url += "&cli_ver=" + cli_ver;
            return CameraTarget{url};
        }
        int failed_code = 3;
        if (boost::algorithm::ends_with(url, "]")) {
            size_t n = url.find_last_of('[');
            if (n != std::string::npos)
                failed_code = std::atoi(url.substr(n + 1, url.length() - n - 2).c_str());
        }
        return CameraFailure{CameraProblem::ConnectionFailed, failed_code, url, {}};
    };
    return lookup;
}

} // namespace

CameraAcquisition BBLPrinterAgent::camera_acquisition() const
{
    return CameraAcquisition::Requested;
}

CameraDescriptor BBLPrinterAgent::describe_camera(CameraStreamMode reported, const CameraDeviceSnapshot& snapshot) const
{
    if (reported != CameraStreamMode::none)
        return IPrinterAgent::describe_camera(reported, snapshot);
    CameraDescriptor descriptor;
    descriptor.orientation = get_camera_orientation();
    descriptor.exists      = snapshot.attached && snapshot.has_camera;
    descriptor.enabled     = snapshot.attached && snapshot.info_ready && snapshot.has_push;
    descriptor.backend_id  = BBL_CAMERA_BACKEND_ID;
    return descriptor;
}

CameraPlan BBLPrinterAgent::plan_camera_stream(const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options) const
{
    const LiveviewRemote remote = bbl_effective_remote(snapshot);
    const bool use_lan = snapshot.local > LVL_Disable && (snapshot.lan_only || remote == LVR_None) && !snapshot.address.empty();

    if (options.purpose == CameraPurpose::Playback) {
        if (snapshot.dev_id.empty() || !options.enabled)
            return CameraFailure{CameraProblem::NotConnected};
        if (snapshot.busy)
            return CameraFailure{CameraProblem::Busy};
        if (!options.exists)
            return CameraFailure{CameraProblem::Missing};

        log_camera_play_diagnostics(snapshot, options, remote);
        if (use_lan)
            return CameraTarget{bbl_lan_url(snapshot, default_lan_username(), options)};

        if (snapshot.local <= LVL_Disable && (snapshot.lan_only || remote == LVR_None))
            return CameraFailure{snapshot.local == LVL_None ? CameraProblem::Firmware : CameraProblem::LanDisabled};

        if (remote == LVR_None) // not support tutk
            return CameraFailure{CameraProblem::AddressRequired, -1, {}, "bambu:///local/"};
    }

    if (use_lan)
        return CameraTarget{bbl_lan_url(snapshot, default_lan_username(), options)};

    return bbl_cloud_lookup(snapshot, options, remote, BBLNetworkPlugin::instance().get_version());
}

} // namespace Slic3r
