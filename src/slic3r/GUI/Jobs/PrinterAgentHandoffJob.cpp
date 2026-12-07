#include "PrinterAgentHandoffJob.hpp"

#include "libslic3r/Thread.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/NotificationManager.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "slic3r/plugin/PythonPluginInterface.hpp"

#include <boost/log/trivial.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace Slic3r { namespace GUI {

namespace {
constexpr std::chrono::milliseconds POLL_INTERVAL{100};
}

PrinterAgentHandoffJob::PrinterAgentHandoffJob(Action                             action,
                                               PrintParams                        params,
                                               std::shared_ptr<IPrinterAgent>     agent,
                                               std::shared_ptr<std::atomic<bool>> call_running,
                                               std::chrono::milliseconds          cancel_grace)
    : m_action(action)
    , m_params(std::move(params))
    , m_agent(std::move(agent))
    , m_call_running(std::move(call_running))
    , m_cancel_grace(cancel_grace)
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

    // The thread can outlive this job when the agent ignores a cancel, so it owns copies of
    // everything it touches.
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    auto result   = std::make_shared<std::promise<int>>();
    std::future<int> done = result->get_future();

    create_thread([result, canceled, running = m_call_running, agent = m_agent, action = m_action, params = m_params]() {
        auto update_fn = [](int, int, std::string) {};
        auto cancel_fn = [canceled]() { return canceled->load(); };
        try {
            result->set_value(action == Action::print ? agent->start_local_print(params, update_fn, cancel_fn) :
                                                        agent->start_send_gcode_to_sdcard(params, update_fn, cancel_fn, nullptr));
        } catch (...) {
            result->set_exception(std::current_exception());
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
