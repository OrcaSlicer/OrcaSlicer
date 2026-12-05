#pragma once

#include "PrinterConnectionStatus.hpp"
#include "PrinterSessionRegistry.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

namespace Slic3r {

class SavedPrinters;

// What one availability check started with. Its result applies only while the
// saved entry, code and certificate pin are unchanged and the printer's record
// has not been forgotten.
struct SavedPrinterCheck
{
    DiscoveredPrinter printer;
    std::string code, certificate; // Saved access code and certificate pin.
    std::uint64_t record = 0;      // The monitor record the result belongs to.
};
bool operator==(const SavedPrinterCheck& a, const SavedPrinterCheck& b);
inline bool operator!=(const SavedPrinterCheck& a, const SavedPrinterCheck& b) { return !(a == b); }

struct SavedPrinterCheckResult
{
    SavedPrinterCheck check;
    PrinterLinkResult result;
    std::string serial;      // Reported by an Elegoo control panel.
    std::string certificate; // Fingerprint the printer presented.
};

// Runs bounded availability checks on workers. The owner passes each result to
// SavedPrinterMonitor::deliver on the monitor's thread.
class SavedPrinterChecks
{
public:
    virtual ~SavedPrinterChecks() = default;
    // Workers that have not finished, including cancelled ones.
    virtual std::size_t running() = 0;
    virtual void start(const SavedPrinterCheck& check) = 0;
};

struct SavedPrinterSession
{
    PrinterControlState state = PrinterControlState::connecting;
    bool deferred = false; // An upload holds it or has just released it.
    bool stale = false;    // It did not connect, or its status stopped, in time.
    std::string error;     // The transport's sanitized failure reason.
};

enum class SavedPrinterSessionStart {
    not_opened,          // No native adapter applies, or the current attempt cannot be replaced yet.
    missing_credentials, // The adapter needs an access code that is not saved.
    no_transport,        // A separate connection could not be created.
    failed,              // The connection request failed immediately.
    started,
};

// Native control sessions, one attempt per device.
class SavedPrinterSessions
{
public:
    using Clock = std::chrono::steady_clock;
    virtual ~SavedPrinterSessions() = default;
    // The application can open control connections.
    virtual bool ready() = 0;
    // The device's current or retired attempt. `receiving`: its machine reports fresh status.
    virtual std::optional<SavedPrinterSession> find(const std::string& device_id, bool receiving, Clock::time_point now) = 0;
    // Opens a new attempt in place of a retired one.
    virtual SavedPrinterSessionStart open(const DiscoveredPrinter& printer) = 0;
    // Retires an idle attempt, keeping its identity for the replacement; false while an upload holds it.
    virtual bool expire(const std::string& device_id) = 0;
};

struct SavedPrinterMachine
{
    bool connected = false, connecting = false, printing = false, paused = false;
    int progress = 0;
    std::string reported_job;
};

// Machine status reported through control connections.
class SavedPrinterMachines
{
public:
    virtual ~SavedPrinterMachines() = default;
    // The record a native control session updates.
    virtual std::optional<SavedPrinterMachine> local(const std::string& device_id) = 0;
    // The machine selected for monitoring, when it is this device; it may be connected through an account.
    virtual std::optional<SavedPrinterMachine> selected(const std::string& device_id) = 0;
    // Marks the local record offline after its session was retired.
    virtual void mark_offline(const std::string& device_id) = 0;
};

enum class SavedPrinterState {
    saved,      // Not checked yet.
    checking,   // The first check, or a retry after fewer than three failures.
    available,  // A periodic check answered. This is not a control connection.
    not_ready,  // A periodic check answered, but the printer cannot take a job now.
    connecting, // A control connection is opening or has no status yet.
    connected,  // A control connection reports fresh status.
    printing,   // Connected, with a job running or paused.
    stale,      // A control connection is open, but its status stopped arriving.
    offline,    // Unreachable, failed or lost; retried with backoff.
    rejected,   // The printer refused the saved credentials or the request.
};

// Detail for a state. `none`: the latest availability check, if any, explains it.
enum class SavedPrinterReason {
    none,
    opening_controls,   // connecting: the control connection has not answered.
    machine_connecting, // connecting: the printer reports that it is still connecting.
    waiting_for_status, // connecting: selected for monitoring without a session or status.
    paused,             // printing
    controls_rejected,  // rejected: the control connection refused the saved code.
    connection_lost,    // offline: the control connection ended.
    no_transport,       // offline: a separate connection could not be created.
    connect_failed,     // offline: the control connection could not start.
    status_stopped,     // offline: retired after its status stopped arriving.
    attempt_timed_out,  // offline: retired after it did not connect in time.
};

struct SavedPrinterSnapshot
{
    SavedPrinterState state = SavedPrinterState::saved;
    SavedPrinterReason reason = SavedPrinterReason::none;
    PrinterLinkResult check{PrinterLinkStatus::unreachable, PrinterLinkFailure::none}; // Latest availability result.
    std::string control_error; // Transport reason of an offline control session.
    int progress = 0;          // Printing percentage.
    std::string reported_job;  // Present only with fresh machine telemetry.
};

// Supervises saved printers from one thread: schedules bounded availability checks
// and native control sessions, applies check results, learns certificate pins and
// reports one state per printer. Precedence: a control session's own state, then
// the machine selected for monitoring or the session's machine record, then the
// latest availability check. A periodic check never reports a control connection.
class SavedPrinterMonitor
{
public:
    using Clock = std::chrono::steady_clock;
    SavedPrinterMonitor(SavedPrinters& store, SavedPrinterSessions& sessions, SavedPrinterMachines& machines,
                        std::function<Clock::time_point()> now = &Clock::now);

    // Call about once a second, never during discovery. Visits printers round-robin
    // and either retires one stale session, opens one session or starts one check.
    void tick(SavedPrinterChecks& checks);
    // Applies a check's result; true when it stored a learned certificate pin.
    bool deliver(const SavedPrinterCheckResult& result);
    // Drops the printer's record after an edit, removal or new code. A check in
    // flight still finishes, but its result is ignored.
    void forget(const std::string& key);
    // Clears the last control problem and checks again on the next tick. The
    // failure count and last result remain, so repeated failures keep backing off.
    void check_now(const std::string& key);
    SavedPrinterSnapshot snapshot(const DiscoveredPrinter& printer);

private:
    struct Record
    {
        std::uint64_t id = 0;
        SavedPrinterCheck subject; // What `result`, `checking` and `failures` describe.
        PrinterLinkResult result{PrinterLinkStatus::unreachable, PrinterLinkFailure::none};
        SavedPrinterReason problem = SavedPrinterReason::none; // From the last control attempt.
        bool checking = true;
        bool retry_rejected = false;
        unsigned failures = 0;
        Clock::time_point next_check{};
        bool logged_check = false;
        std::optional<PrinterControlState> logged_session;
        bool logged_receiving = false;
    };

    SavedPrinters& m_store;
    SavedPrinterSessions& m_sessions;
    SavedPrinterMachines& m_machines;
    std::function<Clock::time_point()> m_now;
    std::map<std::string, Record> m_records;
    std::set<std::string> m_in_flight;
    std::size_t m_cursor = 0;
    std::uint64_t m_last_record = 0;

    Record& record(const std::string& key);
    SavedPrinterCheck check_for(const DiscoveredPrinter& printer, const Record& record) const;
    bool open_session(const DiscoveredPrinter& printer, Record& record, Clock::time_point now);
    void log_session(const DiscoveredPrinter& printer, Record& record, const SavedPrinterSession& session, bool receiving);
};

} // namespace Slic3r
