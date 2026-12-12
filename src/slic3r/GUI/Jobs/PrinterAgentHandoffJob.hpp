#pragma once

#include "Job.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace Slic3r {
class IPrinterAgent;

namespace GUI {

// A self-deleting copy of the 3MF handed to a printer agent. The copy lives under data_dir(), which
// the plugin audit already treats as a global read-write root, so the agent can read it from the
// calling thread or a thread it starts. That root is shared by every plugin: the path is handed
// only to the agent, but any plugin can read the file while it exists. The unique directory gets
// owner-only permissions on POSIX; Windows relies on the per-user data directory ACL.
class PrinterAgentHandoffFile
{
public:
    // Throws when the source cannot be copied.
    explicit PrinterAgentHandoffFile(const std::string &source);
    ~PrinterAgentHandoffFile();

    PrinterAgentHandoffFile(const PrinterAgentHandoffFile &)            = delete;
    PrinterAgentHandoffFile &operator=(const PrinterAgentHandoffFile &) = delete;

    const std::string &path() const { return m_path; }

private:
    std::string m_dir;
    std::string m_path;
};

// Hands a sliced plate to a printer agent that shows its own print and send UI, so none of the
// storage, LAN or device-tab handling of PrintJob and SendJob applies. The agent can opt into
// PrintJob*/SendJob* lifecycle events by signaling its actual target through update_fn
// (PRINTER_AGENT_HANDOFF_SUBMIT_STATUS); without that signal the handoff reports none. See
// docs/HLSD/printer-agent.md.
class PrinterAgentHandoffJob : public Job
{
public:
    enum class Action { print, send };

    // Opt-in lifecycle for a takeover handoff. The agent reports its actual target by calling
    // update_fn(PRINTER_AGENT_HANDOFF_SUBMIT_STATUS, 0,
    // PRINTER_AGENT_HANDOFF_SUBMIT_PREFIX + device_id) immediately before it submits. Only that
    // reserved status and payload prefix start the paired PrintJob*/SendJob* events; ordinary
    // progress is ignored, and no events are reported without a valid signal. Started fires
    // synchronously on the calling agent thread before update_fn returns, matching the existing job
    // events. Finished is dispatched only after the agent call actually returns or throws; the
    // dispatcher must preserve that order. A signal is accepted until the call returns, even after
    // cancel grace. The signal must come from the agent worker, not a UI callback, and without
    // holding a lock a lifecycle observer might acquire: Started synchronously calls every enabled
    // observer, including the signaling capability itself, before update_fn returns.
    class Lifecycle : public std::enable_shared_from_this<Lifecycle>
    {
    public:
        using DispatchFn = std::function<void(std::function<void()>)>;

        Lifecycle(Action action, std::string project_name, DispatchFn dispatch);

        // Handles one update_fn call. Returns true only for the first valid submission signal.
        bool handle_update(int status, int code, std::string msg);

        // Called once the agent call returned or threw. Emits Finished only for a signaled handoff.
        void finish(int result, bool exception);

    private:
        void emit_finished(int result, bool exception);
        void dispatch_finish(int result, bool exception);
        void fire_started_event(const std::string &device_id);
        bool signal(std::string payload);

        Action        m_action;
        std::string   m_project_name;
        DispatchFn    m_dispatch;
        std::mutex    m_mutex;
        std::string   m_device_id;
        bool          m_signaled         = false;
        bool          m_start_emitted    = false;
        bool          m_start_emitting   = false;
        bool          m_finish_requested = false;
        bool          m_finish_pending   = false;
        bool          m_finish_emitted   = false;
        int           m_finish_result    = 0;
        bool          m_finish_exception = false;
    };

    // How long a canceled agent has to return before the job stops waiting for it.
    static constexpr std::chrono::milliseconds CANCEL_GRACE{5000};

    // The caller sets call_running. The job clears it when the agent returns, which can be after
    // the job ends. A null handoff_file makes process() copy params.filename itself; production
    // callers copy before queueing so another export cannot replace the source. An empty
    // lifecycle_dispatch uses the UI-thread CallAfter dispatcher; tests inject their own. An empty
    // is_ui_thread uses wxTheApp/wxIsMainThread; tests can inject a predicate.
    PrinterAgentHandoffJob(Action                                   action,
                           PrintParams                              params,
                           std::shared_ptr<IPrinterAgent>           agent,
                           std::shared_ptr<std::atomic<bool>>       call_running,
                           std::chrono::milliseconds                cancel_grace = CANCEL_GRACE,
                           std::string                              project_name = {},
                           std::shared_ptr<PrinterAgentHandoffFile> handoff_file = {},
                           Lifecycle::DispatchFn                    lifecycle_dispatch = {},
                           std::function<bool()>                    is_ui_thread = {});
    ~PrinterAgentHandoffJob() override;

    // One flag for the whole app, so a new plater after a GUI rebuild still sees a call that runs.
    static const std::shared_ptr<std::atomic<bool>>& app_call_running();

    void process(Ctl& ctl) override;
    void finalize(bool canceled, std::exception_ptr& eptr) override;

    int result() const { return m_result; }

private:
    Action                                   m_action;
    PrintParams                              m_params;
    std::shared_ptr<IPrinterAgent>           m_agent;
    std::shared_ptr<std::atomic<bool>>       m_call_running;
    std::chrono::milliseconds                m_cancel_grace;
    std::shared_ptr<PrinterAgentHandoffFile> m_handoff_file;
    std::shared_ptr<Lifecycle>               m_lifecycle;
    std::function<bool()>                    m_is_ui_thread;
    bool                                     m_call_started = false;
    int                                      m_result       = 0;
};

}} // namespace Slic3r::GUI
