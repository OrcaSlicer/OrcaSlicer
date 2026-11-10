#include "PlateSliceRunner.hpp"
#include "ObjectID.hpp"
#include "PlateSliceBatch.hpp"
#include <exception>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

void PlateSliceRunner::begin(const std::vector<PlateSliceCandidate>& candidates, const PlateScope& scope, bool force)
{
    m_batch.begin(candidates, scope.kind, scope.plate, scope.stage_id, force);
    m_job.reset();
    m_force = force;
}

bool PlateSliceRunner::current(const Job& job) const
{
    return running() && job.generation == m_batch.generation() && job.plate == m_batch.current();
}

void PlateSliceRunner::advance()
{
    if (!running() || m_job || m_driving) return;
    const Job job {m_batch.generation(), m_batch.current()};
    std::optional<Failure> failure;
    std::string reason;
    bool reused = false;
    // Port calls can show dialogs and process events. Each result is used only
    // while this job still belongs to the running batch.
    m_driving = true;
    try {
        const bool visible = m_port.visible();
        reason = m_port.activate(job.plate, visible);
        if (reason.empty() && current(job)) {
            reused = !m_force && m_port.reusable(job.plate);
            if (!reused && m_port.confirm(job.plate, visible) && current(job)) {
                m_job = job;
                reason = m_port.start(job, m_force, visible);
            }
        }
    } catch (const std::exception& error) {
        failure = Failure::Message;
        reason = error.what();
    } catch (...) {
        failure = Failure::Unknown;
    }
    m_driving = false;
    if (!current(job)) return;
    if (failure || !reason.empty()) fail(failure.value_or(Failure::Message), reason);
    else if (reused) {
        m_batch.complete(job.generation, job.plate, true);
        proceed(false);
    } else if (m_job) m_port.changed();
}

bool PlateSliceRunner::finish(const Job& job, const std::function<Outcome()>& collect)
{
    if (!m_job || !current(job)) return false;
    const Outcome outcome = collect();
    if (!current(job)) return true;
    m_job.reset();
    if (outcome == Outcome::Succeeded && !m_port.reusable(job.plate)) {
        fail(Failure::NoResult);
        return true;
    }
    if (outcome == Outcome::Cancelled) m_batch.cancel();
    else m_batch.complete(job.generation, job.plate, outcome == Outcome::Succeeded);
    proceed(true);
    return true;
}

void PlateSliceRunner::proceed(bool notify)
{
    if (notify || !running()) m_port.changed();
    if (!running()) return;
    m_port.defer([this, generation = m_batch.generation()] {
        if (running() && m_batch.generation() == generation) advance();
    });
}

void PlateSliceRunner::fail(Failure failure, const std::string& message)
{
    if (!running()) return;
    const ObjectID plate = m_batch.current();
    m_batch.complete(m_batch.generation(), plate, false);
    m_job.reset();
    m_port.failed(plate, failure, message);
    m_port.changed();
}

void PlateSliceRunner::cancel()
{
    m_batch.cancel();
    m_job.reset();
}

} // namespace Slic3r
