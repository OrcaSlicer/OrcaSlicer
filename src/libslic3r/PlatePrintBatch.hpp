#pragma once

#include "ObjectID.hpp"
#include "PlateSliceBatch.hpp"
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

// The native devices a plate's printer dialog may send it to. A plate without a
// printer keeps every device the dialog offers. A plate with one is pinned to its
// printer's native device (see saved_printer_device_id()): the dialog offers only
// that device and refuses the send while it is unidentified or unavailable,
// instead of offering another printer.
struct PlateSendTarget
{
    bool pinned {false};
    // The printer's native device ID; empty when it names no device on this computer.
    std::string device;

    bool allows(const std::string& device_id) const { return !pinned || (!device.empty() && device_id == device); }
};

// Tracks reviewed submissions, not physical print completion. Transport ownership
// remains with the existing single-plate delivery path.
class PlatePrintBatch
{
public:
    enum class State { Ready, Reviewing, Preparing, Finished, Stopped };

    PlatePrintBatch(const std::vector<PlateSliceCandidate>& candidates, SliceScope scope,
                    ObjectID active, const std::string& stage)
        : m_targets(PlateScope{scope, active, stage}.jobs(candidates, true))
    {
        if (m_targets.empty()) m_state = State::Finished;
    }

    ObjectID current() const { return m_done < m_targets.size() ? m_targets[m_done] : ObjectID(); }
    const std::vector<ObjectID>& targets() const { return m_targets; }
    State state() const { return m_state; }
    size_t submitted() const { return m_done; }
    size_t total() const { return m_targets.size(); }
    bool begin_review()
    {
        if (m_state != State::Ready) return false;
        m_state = State::Reviewing;
        return true;
    }
    void preparing() { if (m_state == State::Reviewing) m_state = State::Preparing; }
    bool complete(ObjectID id, bool accepted)
    {
        if (id != current() || (m_state != State::Reviewing && m_state != State::Preparing)) return false;
        if (!accepted) { stop(); return true; }
        ++m_done;
        m_state = m_done == m_targets.size() ? State::Finished : State::Ready;
        return true;
    }
    void stop() { if (m_state != State::Finished) m_state = State::Stopped; }

private:
    std::vector<ObjectID> m_targets;
    size_t m_done {0};
    State m_state {State::Ready};
};

// Guides one reviewed submission per plate, in workspace order, through the
// existing single-plate delivery dialogs behind the port. Cancel stops the
// remaining plates without recalling earlier submissions. A plate whose export
// is still being prepared finishes first: no other plate is activated until it
// does. Each further plate for a printer already used in this review, whether
// planned for an earlier plate or reported by the dialog that sent it, needs its
// own ready, empty-bed confirmation.
class PlatePrintReview
{
public:
    enum class Submission { Stopped, Preparing, Submitted };
    // Before review: no current slice, or no available destination. During
    // review: the slice changed, or the active connection is another printer.
    enum class Issue { Unsliced, Unassigned, NotSelected };
    // What the review dialog does next.
    enum class Next { None, Review, Wait, Finish, Stop };
    struct Plate
    {
        bool ready {false};    // its current slice can be sent
        bool assigned {false}; // it names an available destination
        bool selected {false}; // once activated, the active connection is that destination
        std::string device;    // the printer it is sent to: its native device or upload host
    };
    // The outcome of a plate's own delivery dialog.
    struct Receipt
    {
        Submission submission {Submission::Stopped};
        std::string device; // the printer the dialog sent the plate to; empty when unreported
    };
    class Port
    {
    public:
        virtual ~Port() = default;
        virtual Plate inspect(ObjectID plate) = 0;
        // Selects the plate and its setup. False stops the review.
        virtual bool activate(ObjectID plate) = 0;
        virtual void refuse(ObjectID plate, Issue issue) = 0;
        // An earlier plate of this review was submitted to the same printer.
        virtual bool confirm_repeat(ObjectID plate) = 0;
        virtual Receipt submit(ObjectID plate) = 0;
    };

    PlatePrintReview(Port& port, const std::vector<PlateSliceCandidate>& candidates, const PlateScope& scope)
        : m_port(port), m_batch(candidates, scope.kind, scope.plate, scope.stage_id) {}

    // Plates that cannot be reviewed, checked before any delivery begins.
    std::vector<std::pair<ObjectID, Issue>> preflight();
    // Takes the next plate under review; false when none is waiting.
    bool begin() { return m_batch.begin_review(); }
    // Activates, checks and submits the plate under review. Port exceptions
    // propagate; pass Stopped to reviewed() after reporting one.
    Submission review();
    Next reviewed(Submission submission);
    // The export preparation of the plate under review finished.
    Next prepared(bool success);
    // Stops the remaining plates and returns true, unless `wait` is set while
    // the current plate's export is prepared: the review then stops once it finishes.
    bool cancel(bool wait);

    size_t submitted() const { return m_batch.submitted(); }
    size_t total() const { return m_batch.total(); }

private:
    Next finish(bool success);

    Port& m_port;
    PlatePrintBatch m_batch;
    std::set<std::string> m_devices;
    bool m_stop_after_current {false};
};

} // namespace Slic3r
