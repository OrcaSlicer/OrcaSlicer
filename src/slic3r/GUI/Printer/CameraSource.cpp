#include "CameraSource.hpp"

#include "bambu_networking.hpp"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/PrinterNetworkTypes.hpp"

#include <atomic>
#include <memory>
#include <functional>
#include <utility>
#include <variant>

#include <wx/app.h>

namespace Slic3r { namespace GUI {

CameraDeviceSnapshot capture_camera_snapshot(MachineObject* object, CameraAcquisition acquisition)
{
    CameraDeviceSnapshot snapshot;
    if (!object)
        return snapshot;

    snapshot.attached = true;
    snapshot.dev_id   = object->get_dev_id();
    if (acquisition != CameraAcquisition::Requested)
        return snapshot;

    snapshot.has_camera = object->has_ipcam;
    snapshot.firmware   = object->get_ota_version();
    snapshot.lan_only   = object->is_lan_mode_printer();
    snapshot.local      = object->liveview_local;
    snapshot.remote     = static_cast<LiveviewRemote>(object->get_liveview_remote());
    snapshot.address    = object->get_dev_ip();
    snapshot.access_code = object->get_access_code();
    snapshot.busy       = object->is_camera_busy_off();
    snapshot.tutk_state = object->tutk_state;
    snapshot.series     = DevPrinterConfigUtil::get_printer_series_str(object->printer_type);
    snapshot.info_ready = object->is_info_ready();
    snapshot.has_push   = object->m_push_count > 0;
    return snapshot;
}

std::string camera_cloud_provider()
{
    if (wxTheApp == nullptr)
        return ORCA_CLOUD_PROVIDER;
    // Mirrors DeviceManager::get_selected_machine(): with cross-agent selection the account
    // of the printer in use follows the live agent, while the preset may name another one.
    if (DeviceManager* devices = wxGetApp().getDeviceManager();
        devices && devices->cross_agent_selection()) {
        const std::string agent_id = devices->get_current_printer_agent_id();
        if (!agent_id.empty())
            return agent_id == BBL_PRINTER_AGENT_ID ? BBL_CLOUD_PROVIDER : ORCA_CLOUD_PROVIDER;
    }
    return wxGetApp().get_printer_cloud_provider();
}

void request_camera_lookup(NetworkAgent* agent, CameraCloudLookup lookup, std::weak_ptr<int> lifetime,
                           std::function<void(const std::string&)> log_remote,
                           std::function<void(CameraResult)> ready)
{
    if (!agent || !lookup.complete || lifetime.expired())
        return;

    const std::string provider  = camera_cloud_provider();
    auto              completed = std::make_shared<std::atomic<bool>>(false);
    auto              finish    = std::make_shared<std::function<void(std::string)>>();
    *finish = [lifetime, completed, complete = std::move(lookup.complete),
               log_remote = std::move(log_remote), ready = std::move(ready)](std::string url) mutable {
        if (completed->exchange(true))
            return;
        if (lifetime.expired())
            return;
        CameraResult result = complete(std::move(url));
        if (const auto* target = std::get_if<CameraTarget>(&result)) {
            if (log_remote)
                log_remote(target->url);
        } else if (const auto* failure = std::get_if<CameraFailure>(&result)) {
            if (log_remote)
                log_remote(failure->detail);
        }
        if (wxTheApp == nullptr)
            return;
        wxGetApp().CallAfter([lifetime, ready = std::move(ready), result = std::move(result)]() mutable {
            if (lifetime.expired())
                return;
            if (ready)
                ready(std::move(result));
        });
    };
    // A failed dispatch (missing provider or unavailable plugin) completes the lookup once
    // with an empty URL so the lookup's own failure mapping decides the problem/code
    // (bbl_cloud_lookup maps empty to code 3). The once-only guard also covers a callback
    // that ran before get_camera_url returned an error.
    const int ret = agent->get_camera_url(std::move(lookup.request),
        [finish](std::string url) { (*finish)(std::move(url)); }, provider);
    if (ret != BAMBU_NETWORK_SUCCESS)
        (*finish)(std::string());
}

}} // namespace Slic3r::GUI
