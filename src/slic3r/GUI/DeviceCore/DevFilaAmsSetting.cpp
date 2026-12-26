#include "DevFilaAmsSetting.h"

namespace Slic3r {

void DevAmsSystemSetting::Reset()
{
    m_enable_detect_on_insert.reset();
    SetDetectOnPowerupEnabled(false);
    SetDetectRemainEnabled(false);
    SetAutoRefillEnabled(false);
}

void DevAmsSystemFirmwareSwitch::Reset()
{
    m_status.clear();
    m_current_firmware_run = DevAmsSystemFirmware();
    m_current_firmware_sel = DevAmsSystemFirmware();
    m_firmwares.clear();
}

}
