#include "PlatePrintBatch.hpp"
#include "ObjectID.hpp"
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

std::vector<std::pair<ObjectID, PlatePrintReview::Issue>> PlatePrintReview::preflight()
{
    std::vector<std::pair<ObjectID, Issue>> issues;
    for (const ObjectID id : m_batch.targets()) {
        const Plate plate = m_port.inspect(id);
        if (!plate.ready) issues.emplace_back(id, Issue::Unsliced);
        else if (!plate.assigned) issues.emplace_back(id, Issue::Unassigned);
    }
    return issues;
}

PlatePrintReview::Submission PlatePrintReview::review()
{
    const ObjectID id = m_batch.current();
    if (m_batch.state() != PlatePrintBatch::State::Reviewing || !m_port.activate(id)) return Submission::Stopped;
    const Plate plate = m_port.inspect(id);
    if (!plate.ready || !plate.selected) {
        m_port.refuse(id, plate.ready ? Issue::NotSelected : Issue::Unsliced);
        return Submission::Stopped;
    }
    if (m_destinations.count(plate.destination) && !m_port.confirm_repeat(id)) return Submission::Stopped;
    const Submission result = m_port.submit(id);
    if (result != Submission::Stopped) m_destinations.insert(plate.destination);
    return result;
}

PlatePrintReview::Next PlatePrintReview::reviewed(Submission submission)
{
    if (submission != Submission::Preparing) return finish(submission == Submission::Submitted);
    m_batch.preparing();
    return m_batch.state() == PlatePrintBatch::State::Preparing ? Next::Wait : Next::None;
}

PlatePrintReview::Next PlatePrintReview::prepared(bool success)
{
    return m_batch.state() == PlatePrintBatch::State::Preparing ? finish(success) : Next::None;
}

PlatePrintReview::Next PlatePrintReview::finish(bool success)
{
    if (!m_batch.complete(m_batch.current(), success)) return Next::None;
    if (m_stop_after_current) return Next::Stop;
    if (m_batch.state() == PlatePrintBatch::State::Ready) return Next::Review;
    return success ? Next::Finish : Next::Stop;
}

bool PlatePrintReview::cancel(bool wait)
{
    if (wait && m_batch.state() == PlatePrintBatch::State::Preparing) {
        m_stop_after_current = true;
        return false;
    }
    m_batch.stop();
    return true;
}

} // namespace Slic3r
