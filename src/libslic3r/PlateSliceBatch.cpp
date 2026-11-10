#include "PlateSliceBatch.hpp"
#include "ObjectID.hpp"
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace Slic3r {

bool PlateScope::contains(ObjectID id, const std::string& stage) const
{
    if (id.invalid()) return false;
    switch (kind) {
    case SliceScope::Project: return true;
    case SliceScope::Plate: return id == plate;
    case SliceScope::Stage: return !stage_id.empty() && stage == stage_id;
    }
    return false;
}

std::vector<ObjectID> PlateScope::jobs(const std::vector<PlateSliceCandidate>& candidates, bool include_valid) const
{
    std::vector<ObjectID> jobs;
    std::set<ObjectID> seen;
    for (const auto& candidate : candidates) {
        if (!seen.insert(candidate.plate_id).second) continue;
        if (contains(candidate.plate_id, candidate.stage_id) && candidate.printable && (include_valid || !candidate.result_valid))
            jobs.push_back(candidate.plate_id);
    }
    return jobs;
}

void PlateSliceBatch::begin(const std::vector<PlateSliceCandidate>& candidates, SliceScope scope,
                            ObjectID active_plate, const std::string& stage_id, bool force)
{
    ++m_generation;
    m_completed = 0;
    m_targets = PlateScope{scope, active_plate, stage_id}.jobs(candidates, force);
    m_total = m_targets.size();
    m_state = m_total == 0 ? State::Completed : State::Running;
}

ObjectID PlateSliceBatch::current() const
{
    return running() ? m_targets[m_completed] : ObjectID{};
}

bool PlateSliceBatch::complete(uint64_t generation, ObjectID plate_id, bool success)
{
    if (!running() || generation != m_generation || plate_id != current()) return false;
    if (!success) {
        m_state = State::Failed;
        m_targets.clear();
    } else if (++m_completed == m_total) {
        m_state = State::Completed;
        m_targets.clear();
    }
    return true;
}

void PlateSliceBatch::cancel()
{
    ++m_generation;
    m_state = State::Cancelled;
    m_targets.clear();
}

} // namespace Slic3r
