#pragma once

#include "ObjectID.hpp"
#include "PlateSliceBatch.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

// Drives a scoped slice batch one plate at a time through a port implemented
// by the GUI. The runner owns the batch generation and each worker job's
// completion token: completions and deferred steps belonging to a cancelled or
// replaced batch, or to an earlier job, are rejected here.
class PlateSliceRunner
{
public:
    // Identifies one worker job. Its completion is reported with this value.
    struct Job
    {
        std::uint64_t generation {0};
        ObjectID plate;
    };
    enum class Outcome { Succeeded, Failed, Cancelled };
    // Why a plate stopped the batch: a message from the port or an exception,
    // a successful job without a usable result, or an unidentified error.
    enum class Failure { Message, NoResult, Unknown };

    class Port
    {
    public:
        virtual ~Port() = default;
        // Whether the project is the selected workspace. A hidden project
        // slices from setups captured when its batch began; it never selects a
        // plate or loads settings into the visible workspace.
        virtual bool visible() const = 0;
        // Makes `plate` the next job's input. Returns why it cannot, or nothing.
        virtual std::string activate(ObjectID plate, bool visible) = 0;
        virtual bool reusable(ObjectID plate) const = 0;
        // Asks before slicing the plate. Declining cancels the batch through
        // the GUI's own cancellation and returns false.
        virtual bool confirm(ObjectID plate, bool visible) = 0;
        // Starts the worker for `job`. Returns why it cannot, or nothing.
        virtual std::string start(const Job& job, bool force, bool visible) = 0;
        // Runs `task` after pending UI events, unless the workspace is closing.
        virtual void defer(std::function<void()> task) = 0;
        // A worker started or finished, or the batch stopped.
        virtual void changed() = 0;
        // `plate` stopped the batch; results of earlier plates are kept.
        virtual void failed(ObjectID plate, Failure failure, const std::string& message) = 0;
    };

    explicit PlateSliceRunner(Port& port) : m_port(port) {}

    // Selects the scope's jobs. Nothing starts until advance(), so a batch can
    // wait for its turn among other projects.
    void begin(const std::vector<PlateSliceCandidate>& candidates, const PlateScope& scope, bool force);
    // Starts the current plate unless its worker job is outstanding. A
    // reusable result completes the plate without a worker unless forced.
    void advance();
    // Reports the completion of `job`. A late completion returns false without
    // calling `collect`. Otherwise `collect` consumes the worker's result, may
    // re-enter the runner, and returns the job's outcome.
    bool finish(const Job& job, const std::function<Outcome()>& collect);
    // Stops a running batch at its current plate.
    void fail(Failure failure, const std::string& message = {});
    // Invalidates the batch, its worker job and every deferred step.
    void cancel();

    const PlateSliceBatch& batch() const { return m_batch; }
    bool running() const { return m_batch.running(); }
    // True while the runner activates or starts a plate. Setting changes made
    // by that activation belong to the batch and must not cancel it.
    bool driving() const { return m_driving; }

private:
    bool current(const Job& job) const;
    // After a completed plate: report the change and continue later, or report the stopped batch.
    void proceed(bool notify);

    Port& m_port;
    PlateSliceBatch m_batch;
    std::optional<Job> m_job;
    bool m_force {false};
    bool m_driving {false};
};

} // namespace Slic3r
