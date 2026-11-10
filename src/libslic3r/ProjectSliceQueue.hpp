#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>

namespace Slic3r {
// Orders scoped slice batches across open projects so one slicing worker runs
// at a time. The head project's batch starts once no worker is running and
// keeps the head until it stops; a repeated request keeps its original place.
class ProjectSliceQueue
{
public:
    struct Ticket {
        std::uint64_t project {0};
        std::uint64_t generation {0};
    };
    class Port
    {
    public:
        virtual ~Port() = default;
        // Whether the project's scoped batch is still running; false for a closed project.
        virtual bool batch_running(std::uint64_t project) const = 0;
        // Whether a slicing worker runs in any project other than `except` (0 excludes none).
        virtual bool worker_running(std::uint64_t except) const = 0;
        // Continues the project's queued batch.
        virtual void continue_batch(std::uint64_t project) = 0;
    };

    Ticket enqueue(std::uint64_t project)
    {
        const auto found = std::find_if(m_requests.begin(), m_requests.end(),
            [project](Ticket t) { return t.project == project; });
        if (found != m_requests.end()) return *found;
        m_requests.push_back({project, ++m_generation});
        return m_requests.back();
    }
    Ticket current() const { return m_requests.empty() ? Ticket{} : m_requests.front(); }
    bool complete(Ticket ticket)
    {
        const auto active = current();
        if (!active.project || active.project != ticket.project || active.generation != ticket.generation) return false;
        m_requests.pop_front();
        return true;
    }
    void cancel(std::uint64_t project)
    {
        if (current().project == project) m_started = false;
        m_requests.erase(std::remove_if(m_requests.begin(), m_requests.end(),
            [project](Ticket t) { return t.project == project; }), m_requests.end());
    }
    // Call periodically. Retires the head once its batch stops; otherwise
    // starts it once, when no worker is running. The next project starts on a
    // later call.
    void pump(Port& port)
    {
        const auto ticket = current();
        if (!ticket.project) return;
        if (!port.batch_running(ticket.project)) {
            complete(ticket);
            m_started = false;
            return;
        }
        if (m_started || port.worker_running(0)) return;
        m_started = true;
        port.continue_batch(ticket.project);
    }
    // Whether `project` may start ordinary background slicing: no other
    // project's worker runs and no other project holds the head.
    bool may_start(std::uint64_t project, const Port& port) const
    {
        const auto head = current().project;
        return !port.worker_running(project) && (!head || head == project);
    }

private:
    std::uint64_t m_generation {0};
    std::deque<Ticket> m_requests;
    bool m_started {false};
};
}
