#include "PrinterAgentHandoffJob.hpp"

#include "libslic3r/LifecycleEvents.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/NotificationManager.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "slic3r/plugin/PythonPluginInterface.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <wx/app.h>
#include <wx/thread.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace Slic3r { namespace GUI {

namespace {
constexpr std::chrono::milliseconds POLL_INTERVAL{100};

// The plugin data root is an implicit read-write audit root, and plugin-created threads keep only
// global roots, not a call's scoped ones. A handoff copy under it is therefore readable by the
// agent on any thread it starts, and by any other plugin that knows the path. Fall back to the
// temporary dir for callers without app state (tests, headless use), where no plugin audit scope
// is active.
boost::filesystem::path handoff_parent()
{
    const std::string &data = Slic3r::data_dir();
    if (!data.empty())
        return boost::filesystem::path(data);
    const std::string &temp = Slic3r::temporary_dir();
    return temp.empty() ? boost::filesystem::temp_directory_path() : boost::filesystem::path(temp);
}

void post_to_ui(std::function<void()> fn)
{
    // wxTheApp may be cleared between this check and CallAfter during teardown, as with other
    // Orca worker callbacks. A missed lifecycle event is preferable to touching a destroyed app.
    if (wxTheApp == nullptr)
        return;
    GUI_App *app = dynamic_cast<GUI_App *>(wxTheApp);
    if (app == nullptr || app->is_closing())
        return;
    app->CallAfter(std::move(fn));
}
} // namespace

PrinterAgentHandoffJob::Lifecycle::Lifecycle(Action action, std::string project_name, DispatchFn dispatch)
    : m_action(action)
    , m_project_name(std::move(project_name))
    , m_dispatch(std::move(dispatch))
{}

bool PrinterAgentHandoffJob::Lifecycle::handle_update(int status, int code, std::string msg)
{
    if (status != PRINTER_AGENT_HANDOFF_SUBMIT_STATUS)
        return false; // Ordinary progress; only the reserved status is a submission signal.
    if (code != 0) {
        BOOST_LOG_TRIVIAL(warning) << "printer agent handoff: ignored submission signal with code " << code;
        return false;
    }
    return signal(std::move(msg));
}

bool PrinterAgentHandoffJob::Lifecycle::signal(std::string payload)
{
    const std::string prefix{PRINTER_AGENT_HANDOFF_SUBMIT_PREFIX};
    if (payload.size() <= prefix.size() || payload.compare(0, prefix.size(), prefix) != 0) {
        BOOST_LOG_TRIVIAL(warning) << "printer agent handoff: ignored unknown reserved-status payload";
        return false;
    }
    const std::string device_id = payload.substr(prefix.size());
    const auto has_non_space = std::any_of(device_id.begin(), device_id.end(), [](unsigned char c) { return std::isspace(c) == 0; });
    const bool malformed = device_id.empty() || device_id.size() > 256 || !has_non_space ||
                           std::any_of(device_id.begin(), device_id.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
    if (malformed) {
        BOOST_LOG_TRIVIAL(warning) << "printer agent handoff: ignored submission signal without a usable device id";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_finish_requested) {
            BOOST_LOG_TRIVIAL(warning) << "printer agent handoff: ignored late submission signal";
            return false;
        }
        if (m_signaled) {
            BOOST_LOG_TRIVIAL(warning) << "printer agent handoff: ignored duplicate submission signal";
            return false;
        }

        m_signaled       = true;
        m_device_id      = device_id; // Opaque: preserved exactly as the agent sent it.
        m_start_emitted  = true;
        m_start_emitting = true;
    }

    try {
        // Match PrintJob/SendJob: Started is broadcast on the calling worker thread, before
        // update_fn returns. The plugin lifecycle trampoline uses PyGILState_Ensure, which is
        // reentrant on the thread already inside the Python agent call.
        fire_started_event(device_id);
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "printer agent handoff: failed to broadcast the started event";
    }

    bool pending_finish = false;
    int  finish_result  = 0;
    bool finish_error   = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_start_emitting = false;
        if (m_finish_pending) {
            m_finish_pending = false;
            pending_finish   = true;
            finish_result    = m_finish_result;
            finish_error     = m_finish_exception;
        }
    }
    if (pending_finish)
        dispatch_finish(finish_result, finish_error);
    return true;
}

void PrinterAgentHandoffJob::Lifecycle::finish(int result, bool exception)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_finish_requested)
            return;
        m_finish_requested = true;
        if (!m_signaled)
            return; // No signal means no lifecycle events at all.

        if (m_start_emitting) {
            // The start broadcast is still on its way out to every observer. Deliver the finish
            // only after it completes, so no observer sees the pair reversed.
            m_finish_pending   = true;
            m_finish_result    = result;
            m_finish_exception = exception;
            return;
        }
    }
    dispatch_finish(result, exception);
}

void PrinterAgentHandoffJob::Lifecycle::dispatch_finish(int result, bool exception)
{
    auto self = shared_from_this();
    if (!m_dispatch)
        return;
    try {
        m_dispatch([self, result, exception] { self->emit_finished(result, exception); });
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "printer agent handoff: failed to schedule the finished event";
    }
}

void PrinterAgentHandoffJob::Lifecycle::emit_finished(int result, bool exception)
{
    bool        emit_start = false;
    std::string device_id;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_finish_emitted || !m_signaled)
            return;
        m_finish_emitted = true;
        if (!m_start_emitted) {
            m_start_emitted = true;
            emit_start      = true;
        }
        device_id = m_device_id;
    }

    if (emit_start)
        fire_started_event(device_id);

    LifecycleEventContext ctx;
    ctx.name      = m_project_name;
    ctx.device_id = device_id;
    ctx.source    = m_action == Action::print ? "print_job" : "send_job";
    ctx.code      = exception ? LifecycleEvtCode::Error :
                                (result == BAMBU_NETWORK_ERR_CANCELED ? LifecycleEvtCode::Warn :
                                 (result == 0 ? LifecycleEvtCode::Ok : LifecycleEvtCode::Error));
    ctx.msg       = exception ? "exception" :
                                (result == BAMBU_NETWORK_ERR_CANCELED ? "cancelled" : (result == 0 ? "" : "failed"));
    fire_lifecycle_event(m_action == Action::print ? LifecycleEvent::PrintJobFinished : LifecycleEvent::SendJobFinished, ctx);
}

void PrinterAgentHandoffJob::Lifecycle::fire_started_event(const std::string &device_id)
{
    LifecycleEventContext ctx;
    ctx.name      = m_project_name;
    ctx.device_id = device_id;
    ctx.source    = m_action == Action::print ? "print_job" : "send_job";
    fire_lifecycle_event(m_action == Action::print ? LifecycleEvent::PrintJobStarted : LifecycleEvent::SendJobStarted, ctx);
}

PrinterAgentHandoffFile::PrinterAgentHandoffFile(const std::string &source)
{
    if (source.empty())
        throw std::runtime_error("no exported 3MF file");

    const boost::filesystem::path parent = handoff_parent();
    boost::system::error_code       ec;
    boost::filesystem::create_directories(parent, ec);
    if (!boost::filesystem::is_directory(parent))
        throw std::runtime_error("no handoff directory");

    // create_directory is the exclusive claim: it fails when the name already exists, so a
    // collision can never hand us a directory owned by something else.
    boost::filesystem::path directory;
    bool                    created = false;
    for (int attempt = 0; attempt < 16 && !created; ++attempt) {
        directory = parent / boost::filesystem::unique_path("handoff-%%%%-%%%%-%%%%");
        created   = boost::filesystem::create_directory(directory, ec);
        if (ec)
            throw std::runtime_error("failed to create handoff directory");
    }
    if (!created)
        throw std::runtime_error("failed to create handoff directory");

#ifndef _WIN32
    boost::filesystem::permissions(directory, boost::filesystem::owner_all, ec);
    if (ec) {
        boost::filesystem::remove_all(directory, ec);
        throw std::runtime_error("failed to make handoff directory owner-only");
    }
#endif

    const boost::filesystem::path destination = directory / "print.3mf";
    try {
        boost::filesystem::copy_file(boost::filesystem::path(source), destination);
    } catch (...) {
        // The directory is ours, so removing it never touches another owner's file.
        boost::filesystem::remove_all(directory, ec);
        throw;
    }
    m_dir  = directory.string();
    m_path = destination.string();
}

PrinterAgentHandoffFile::~PrinterAgentHandoffFile()
{
    if (m_dir.empty())
        return;
    boost::system::error_code ec;
    boost::filesystem::remove_all(m_dir, ec);
}

PrinterAgentHandoffJob::PrinterAgentHandoffJob(Action                                   action,
                                               PrintParams                              params,
                                               std::shared_ptr<IPrinterAgent>           agent,
                                               std::shared_ptr<std::atomic<bool>>       call_running,
                                               std::chrono::milliseconds                cancel_grace,
                                               std::string                              project_name,
                                               std::shared_ptr<PrinterAgentHandoffFile> handoff_file,
                                               Lifecycle::DispatchFn                    lifecycle_dispatch,
                                               std::function<bool()>                    is_ui_thread)
    : m_action(action)
    , m_params(std::move(params))
    , m_agent(std::move(agent))
    , m_call_running(std::move(call_running))
    , m_cancel_grace(cancel_grace)
    , m_handoff_file(std::move(handoff_file))
    , m_lifecycle(std::make_shared<Lifecycle>(
          action, project_name.empty() ? m_params.project_name : std::move(project_name),
          lifecycle_dispatch ? std::move(lifecycle_dispatch) : Lifecycle::DispatchFn([](std::function<void()> fn) { post_to_ui(std::move(fn)); })))
    , m_is_ui_thread(is_ui_thread ? std::move(is_ui_thread)
                                  : std::function<bool()>([] { return wxTheApp != nullptr && wxIsMainThread(); }))
{}

// Not in finalize(): cancel_all() drops a queued job without finalizing it.
PrinterAgentHandoffJob::~PrinterAgentHandoffJob()
{
    if (!m_call_started)
        *m_call_running = false;
}

const std::shared_ptr<std::atomic<bool>>& PrinterAgentHandoffJob::app_call_running()
{
    static const auto running = std::make_shared<std::atomic<bool>>(false);
    return running;
}

void PrinterAgentHandoffJob::process(Ctl& ctl)
{
    if (!m_agent) {
        m_result = -1;
        return;
    }

    std::shared_ptr<PrinterAgentHandoffFile> handoff_file = m_handoff_file;
    if (!handoff_file) {
        // Tests and other direct callers do not prepare the copy; production callers prepare it
        // synchronously, before another export can replace the source.
        try {
            handoff_file = std::make_shared<PrinterAgentHandoffFile>(m_params.filename);
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(error) << "printer agent handoff: failed to copy '" << m_params.filename << "': " << e.what();
            m_result = -1;
            return;
        }
    }
    m_params.filename = handoff_file->path();

    // The thread can outlive this job when the agent ignores a cancel, so it owns copies of
    // everything it touches. handoff_file keeps the handoff copy alive, and lifecycle keeps the
    // opt-in event state alive until the call actually returns.
    auto canceled     = std::make_shared<std::atomic<bool>>(false);
    auto lifecycle    = m_lifecycle;
    auto is_ui_thread = m_is_ui_thread;
    auto result       = std::make_shared<std::promise<int>>();
    std::future<int> done = result->get_future();

    create_thread([result, canceled, lifecycle, is_ui_thread, running = m_call_running, agent = m_agent, action = m_action, params = m_params, handoff_file]() {
        auto update_fn = [lifecycle, is_ui_thread](int status, int code, std::string msg) {
            // Lifecycle observers run synchronously inside this call, including the agent itself.
            // A UI-thread signal would re-enter them on the UI thread, so reject it.
            if (status == PRINTER_AGENT_HANDOFF_SUBMIT_STATUS && is_ui_thread && is_ui_thread()) {
                BOOST_LOG_TRIVIAL(warning) << "printer agent handoff: ignored submission signal from the UI thread";
                return;
            }
            lifecycle->handle_update(status, code, std::move(msg));
        };
        auto cancel_fn = [canceled]() { return canceled->load(); };
        try {
            int                call_result    = -1;
            bool               call_exception = false;
            std::exception_ptr call_error;
            try {
                call_result = action == Action::print ? agent->start_local_print(params, update_fn, cancel_fn) :
                                                        agent->start_send_gcode_to_sdcard(params, update_fn, cancel_fn, nullptr);
            } catch (...) {
                call_exception = true;
                call_error     = std::current_exception();
            }
            // Finish is posted only after the call actually returned or threw, so cancel-grace
            // expiry never reports an outcome the agent has not produced yet. It runs before the
            // promise wakes the job, closing the window for a late update_fn signal.
            lifecycle->finish(call_exception ? -1 : call_result, call_exception);
            if (call_exception)
                result->set_exception(call_error);
            else
                result->set_value(call_result);
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "printer agent handoff: failed to record the agent result";
            // Do not leave the job waiting for a promise that will never be set.
            try {
                result->set_exception(std::current_exception());
            } catch (...) {
            }
        }
        *running = false;
    }).detach();
    m_call_started = true;

    std::optional<std::chrono::steady_clock::time_point> give_up_at;
    while (done.wait_for(POLL_INTERVAL) != std::future_status::ready) {
        if (!give_up_at && ctl.was_canceled()) {
            *canceled  = true;
            give_up_at = std::chrono::steady_clock::now() + m_cancel_grace;
        }
        if (give_up_at && std::chrono::steady_clock::now() >= *give_up_at) {
            const auto plugin = std::dynamic_pointer_cast<PluginCapabilityInterface>(m_agent);
            BOOST_LOG_TRIVIAL(warning) << "Printer agent '" << (plugin ? plugin->audit_plugin_key() : std::string("built-in"))
                                       << "' did not return within " << m_cancel_grace.count()
                                       << " ms of a canceled print handoff; the call is left running";
            m_result = BAMBU_NETWORK_ERR_CANCELED;
            return;
        }
    }
    m_result = done.get();
}

void PrinterAgentHandoffJob::finalize(bool canceled, std::exception_ptr& eptr)
{
    if (Plater* plater = wxGetApp().plater())
        plater->get_notification_manager()->close_notification_of_type(NotificationType::PrinterAgentHandoff);

    if (canceled || eptr || m_result >= 0 || m_result == BAMBU_NETWORK_ERR_CANCELED)
        return;
    show_error(wxGetApp().plater(), _L("Failed to send the print job. Please try again."));
}

}} // namespace Slic3r::GUI
