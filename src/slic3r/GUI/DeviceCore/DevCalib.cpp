#include "DevCalib.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "libslic3r/calib.hpp"

#include <string>
#include <vector>


namespace Slic3r {

bool DevCalib::IsVersionExpired() const
{
    if (m_last_calib_version.has_value())
        return m_last_calib_version.value() != m_calib_version;
    else
        return true;
}

void DevCalib::RequestPAResult()
{
    m_pa_results_status = CalibStatus::REQUEST;
}

void DevCalib::ResetPAResult()
{
    m_pa_calib_results.clear();
    m_pa_results_status = CalibStatus::IDLE;
}

int DevCalib::RequestPAHistory(const PACalibExtruderInfo &calib_info)
{
    m_pa_calib_tab.clear();
    m_pa_table_status = CalibStatus::REQUEST;

    return GetOwner()->command_get_pa_calibration_tab(calib_info);
}

void DevCalib::ResetPAHistory()
{
    m_pa_calib_tab.clear();
    m_pa_table_status = CalibStatus::IDLE;
}

void DevCalib::RequestFlowRateResult()
{
    m_flow_results_status = CalibStatus::REQUEST;
}

void DevCalib::ResetFlowRateResult()
{
    m_flow_ratio_results.clear();
    m_flow_results_status = CalibStatus::IDLE;
}

} // namespace Slic3r