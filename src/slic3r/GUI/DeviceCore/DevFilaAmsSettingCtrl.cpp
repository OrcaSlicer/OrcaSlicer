#include "DevFilaAmsSetting.h"
#include "DevFilaSystem.h"

#include <nlohmann/json.hpp>
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevCtrl.h"

using json = nlohmann::json;

namespace Slic3r {
    int DevAmsSystemFirmwareSwitch::CrtlSwitchFirmware(int firmware_idx)
    {
        if (!m_owner) {
            return -1;
        }

        MachineObject* obj_ =  m_owner->GetOwner();

        const int sequence_id = obj_->m_sequence_id++;
        json command_json;
        int rtn = obj_->command_ams_switch_firmware(firmware_idx, sequence_id, &command_json);
        if (rtn == 0) {
            m_status = "SWITCHING";
            m_ctrl_switching = DevCtrlInfo(obj_, sequence_id, command_json, 3, 1);
        }

        return rtn;
    };
}
