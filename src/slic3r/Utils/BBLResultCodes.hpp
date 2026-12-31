#pragma once

#include <functional>

#include "AgentResult.hpp"
#include "NetworkTypes.hpp"

namespace Slic3r {

// Orca's code for one of the Bambu plug-in's. A code only the plug-in has, a success and a progress
// percentage are returned as they are.
int orca_code_from_bambu(int code);

// The result a code of the plug-in stands for, which `native_code` keeps. Python agents return the same codes.
AgentResult agent_result_from_bambu(int code);

// Runs a job of an agent that reports the way the Bambu plug-in does, where one callback carries both the
// progress and the errors: `run` gets that callback, empty when `progress_fn` is, and returns the code.
AgentResult run_reporting_job(const JobProgressFn& progress_fn, const std::function<int(OnUpdateStatusFn)>& run);

} // namespace Slic3r
