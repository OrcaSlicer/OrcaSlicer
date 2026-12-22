#include "DevStatus.h"
#include <boost/log/trivial.hpp>
#include <exception>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace Slic3r {

std::optional<DevJobState> DevStatus::JobStateFromGcodeState(const std::string& gcode_state)
{
    if (gcode_state == "IDLE")    return DevJobState::JobStateIdle;
    if (gcode_state == "SLICING") return DevJobState::JobStateSlicing;
    if (gcode_state == "PREPARE") return DevJobState::JobStatePrepare;
    if (gcode_state == "RUNNING") return DevJobState::JobStateRunning;
    if (gcode_state == "PAUSE")   return DevJobState::JobStatePause;
    if (gcode_state == "FINISH")  return DevJobState::JobStateFinish;
    if (gcode_state == "FAILED")  return DevJobState::JobStateFailed;
    return std::nullopt;
}

void DevStatus::ParseStatus(const nlohmann::json& print_jj)
{
    try {
        if (const auto state_it = print_jj.find("gcode_state");
            state_it != print_jj.end() && state_it->is_string()) {
            if (const auto new_state = JobStateFromGcodeState(state_it->get<std::string>())) {
                if (m_job_state != new_state) {
                    m_job_state = new_state;
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": gcode_state-> " << static_cast<int>(*new_state);
                }
            }
        }
    } catch (const std::exception& e) {
#if BBL_RELEASE_TO_PUBLIC
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": get exception";
#else
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": get exception=" << e.what();
#endif
        (void)e; // suppress C4101 when BBL_RELEASE_TO_PUBLIC
    }
}

} // namespace Slic3r
