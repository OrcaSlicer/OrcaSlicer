#pragma once
#include <optional>
#include <string>
#include <nlohmann/json.hpp>


namespace Slic3r {

enum DevJobState
{
    JobStateIdle      = 0,
    JobStateSlicing   = 1,
    JobStatePrepare   = 2,
    JobStateStarting  = 3,
    JobStateRunning   = 4,
    JobStatePause     = 5,
    JobStatePausing   = 6,
    JobStateResuming  = 7,
    JobStateFinish    = 8,
    JobStateFailed    = 9,
    JobStateFinishing = 10,
    JobStateStoppping = 11,
};

class MachineObject;
class DevStatus
{
public:
    DevStatus(MachineObject* owner) : m_owner(owner) {};

public:
    std::optional<DevJobState> GetJobState() const { return m_job_state; }

    // Maps canonical flat print.gcode_state to the internal job-state enum.
    static std::optional<DevJobState> JobStateFromGcodeState(const std::string& gcode_state);

    // Parse
    void ParseStatus(const nlohmann::json& print_jj);

private:
    [[maybe_unused]] MachineObject *m_owner = nullptr;
    std::optional<DevJobState> m_job_state; // unset until a full snapshot reports gcode_state
};

} // namespace Slic3r