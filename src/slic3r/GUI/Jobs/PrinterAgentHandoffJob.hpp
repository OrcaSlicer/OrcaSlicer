#pragma once

#include "Job.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

#include <atomic>
#include <chrono>
#include <exception>
#include <memory>

namespace Slic3r {
class IPrinterAgent;

namespace GUI {

// Hands a sliced plate to a printer agent that shows its own print and send UI, so none of the
// storage, LAN or device-tab handling of PrintJob and SendJob applies.
class PrinterAgentHandoffJob : public Job
{
public:
    enum class Action { print, send };

    // How long a canceled agent has to return before the job stops waiting for it.
    static constexpr std::chrono::milliseconds CANCEL_GRACE{5000};

    // The caller sets call_running. The job clears it when the agent returns, which can be after
    // the job ends.
    PrinterAgentHandoffJob(Action                             action,
                           PrintParams                        params,
                           std::shared_ptr<IPrinterAgent>     agent,
                           std::shared_ptr<std::atomic<bool>> call_running,
                           std::chrono::milliseconds          cancel_grace = CANCEL_GRACE);
    ~PrinterAgentHandoffJob() override;

    // One flag for the whole app, so a new plater after a GUI rebuild still sees a call that runs.
    static const std::shared_ptr<std::atomic<bool>>& app_call_running();

    void process(Ctl& ctl) override;
    void finalize(bool canceled, std::exception_ptr& eptr) override;

    int result() const { return m_result; }

private:
    Action                             m_action;
    PrintParams                        m_params;
    std::shared_ptr<IPrinterAgent>     m_agent;
    std::shared_ptr<std::atomic<bool>> m_call_running;
    std::chrono::milliseconds          m_cancel_grace;
    bool                               m_call_started = false;
    int                                m_result       = 0;
};

}} // namespace Slic3r::GUI
