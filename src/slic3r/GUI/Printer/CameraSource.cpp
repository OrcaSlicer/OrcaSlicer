#include "CameraSource.hpp"

#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include "slic3r/Utils/PrinterNetworkTypes.hpp"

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

}} // namespace Slic3r::GUI
