#include "BBLPrinterAgent.hpp"

#include "BBLCameraBackend.hpp"
#include "BBLNetworkPlugin.hpp"
#include "CameraStream.hpp"
#include "IPrinterAgent.hpp"
#include "PrinterNetworkTypes.hpp"

#include <boost/algorithm/string/predicate.hpp>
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

std::string bbl_lan_url(const CameraDeviceSnapshot& snapshot, const std::string& username, const std::string& access_code,
                        const CameraOpenOptions& options, const std::string& agent_version, bool virtual_camera)
{
    std::string url;
    if (snapshot.local == LVL_Local)
        url = "bambu:///local/" + snapshot.address + ".?port=6000&user=" + username + "&passwd=" + access_code;
    else if (snapshot.local == LVL_Rtsps)
        url = "bambu:///rtsps___" + username + ":" + access_code + "@" + snapshot.address + "/streaming/live/1?proto=rtsps";
    else if (snapshot.local == LVL_Rtsp)
        url = "bambu:///rtsp___" + username + ":" + access_code + "@" + snapshot.address + "/streaming/live/1?proto=rtsp";
    url += "&device=" + snapshot.dev_id;
    if (!virtual_camera)
        url += "&net_ver=" + agent_version;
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
        if (boost::algorithm::starts_with(url, "bambu:///")) {
            url += "&device=" + dev_id;
            url += "&net_ver=" + net_ver;
            url += "&dev_ver=" + firmware;
            url += "&refresh_url=" + refresh_url;
            url += "&cli_id=" + cli_id;
            url += "&cli_ver=" + cli_ver;
        }
        if (url.empty() || !boost::algorithm::starts_with(url, "bambu:///")) {
            int failed_code = 3;
            if (boost::algorithm::ends_with(url, "]")) {
                size_t n = url.find_last_of('[');
                if (n != std::string::npos)
                    failed_code = std::atoi(url.substr(n + 1, url.length() - n - 2).c_str());
            }
            return CameraFailure{CameraProblem::ConnectionFailed, failed_code, url, {}};
        }
        return CameraTarget{url};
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
    GUI::prepare_bambu_camera_playback_backend();
    if (reported != CameraStreamMode::none)
        return IPrinterAgent::describe_camera(reported, snapshot);
    CameraDescriptor descriptor;
    descriptor.mode        = reported;
    descriptor.orientation = get_camera_orientation();
    descriptor.exists      = snapshot.attached && snapshot.has_camera;
    descriptor.enabled     = snapshot.attached && snapshot.info_ready && snapshot.has_push;
    descriptor.backend_id  = GUI::bambu_camera_playback_backend_id();
    return descriptor;
}

CameraPlan BBLPrinterAgent::plan_camera_stream(const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options) const
{
    GUI::prepare_bambu_camera_playback_backend();
    CameraPlan plan;
    plan.skip_local_next = options.skip_local;
    const LiveviewRemote remote = bbl_effective_remote(snapshot);

    if (options.purpose == CameraPurpose::Playback) {
        if (snapshot.dev_id.empty() || !options.enabled) {
            plan.action = CameraFailure{CameraProblem::NotConnected};
            return plan;
        }
        if (snapshot.busy) {
            plan.action = CameraFailure{CameraProblem::Busy};
            return plan;
        }
        if (!options.exists) {
            plan.action = CameraFailure{CameraProblem::Missing};
            return plan;
        }

        GUI::log_camera_play_diagnostics(snapshot, options, static_cast<int>(remote));
        const std::string agent_version = BBLNetworkPlugin::instance().get_version();
        if (snapshot.local > LVL_Disable && (snapshot.lan_only || remote == LVR_None) && !options.skip_local &&
            !snapshot.address.empty()) {
            plan.skip_local_next = remote != LVR_None && !snapshot.lan_only; // try remote next time
            plan.action = CameraTarget{bbl_lan_url(snapshot, default_lan_username(), snapshot.access_code, options,
                                                   agent_version, false)};
            return plan;
        }

        // m_lan_mode && m_lan_proto > LVL_Disable (use local tunnel)
        // m_lan_mode && m_lan_proto == LVL_Disable (*)
        // m_lan_mode && m_lan_proto == LVL_None (x)
        // !m_lan_mode && m_remote_proto (go on)
        // !m_lan_mode && !m_remote_proto && m_lan_proto > LVL_None (use local tunnel)
        // !m_lan_mode && !m_remote_proto && m_lan_proto == LVL_Disable (*)
        // !m_lan_mode && !m_remote_proto && m_lan_proto == LVL_None (x)

        if (snapshot.local <= LVL_Disable && (snapshot.lan_only || remote == LVR_None)) {
            plan.action = CameraFailure{snapshot.local == LVL_None ? CameraProblem::Firmware : CameraProblem::LanDisabled};
            return plan;
        }

        plan.skip_local_next = false;
        if (remote == LVR_None) { // not support tutk
            plan.action = CameraFailure{CameraProblem::AddressRequired, -1, {}, "bambu:///local/"};
            return plan;
        }
        plan.action = bbl_cloud_lookup(snapshot, options, remote, agent_version);
        return plan;
    }

    if (snapshot.local > LVL_Disable && (snapshot.lan_only || remote == LVR_None) && !options.skip_local &&
        !snapshot.address.empty()) {
        plan.action = CameraTarget{bbl_lan_url(snapshot, default_lan_username(), snapshot.access_code, options,
                                               std::string(), true)};
        return plan;
    }

    const std::string agent_version = BBLNetworkPlugin::instance().get_version();
    plan.action = bbl_cloud_lookup(snapshot, options, remote, agent_version);
    return plan;
}

} // namespace Slic3r
