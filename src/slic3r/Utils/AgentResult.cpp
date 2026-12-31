#include "AgentResult.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include <boost/log/trivial.hpp>

#include "NetworkTypes.hpp"

namespace Slic3r {

JobProgressFn progress_on_route(JobProgressFn progress_fn, JobRoute route)
{
    if (!progress_fn)
        return nullptr;
    return [progress_fn = std::move(progress_fn), route](JobProgress progress) {
        progress.route = route;
        progress_fn(progress);
    };
}

AgentResult run_reporting_job(const JobProgressFn& progress_fn, const std::function<int(OnUpdateStatusFn)>& run)
{
    if (!progress_fn)
        return agent_result_from_code(run(nullptr));

    // The callback runs on whatever thread the agent uses, and may outlive the call.
    struct Reported
    {
        std::mutex                 mutex;
        std::optional<AgentReport> last;
    };
    const auto reported = std::make_shared<Reported>();
    AgentResult result  = agent_result_from_code(run([progress_fn, reported](int stage, int code, std::string message) {
        const bool is_error = code < 0 || code > 100 || stage == PrintingStageERROR;
        if (is_error) {
            BOOST_LOG_TRIVIAL(warning) << "print job: the agent reported an error, stage=" << stage << " code=" << code;
            std::lock_guard<std::mutex> lock(reported->mutex);
            reported->last = AgentReport{code, message};
        }
        if (!is_error || stage == PrintingStageLimit)
            progress_fn({static_cast<JobStage>(stage), code, std::move(message)});
    }));
    std::lock_guard<std::mutex> lock(reported->mutex);
    result.reported = reported->last;
    return result;
}

} // namespace Slic3r
