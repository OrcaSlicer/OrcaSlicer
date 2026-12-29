#ifndef slic3r_PrinterAgentFileRuntime_hpp_
#define slic3r_PrinterAgentFileRuntime_hpp_

#include "slic3r/plugin/PythonPluginInterface.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace Slic3r {

class PrinterAgentPluginCapability;

// Bits of the immutable hook-presence mask cached for each printer-agent capability under the GIL
// after the plugin has loaded. The mask only says which sync file hooks the Python class defines;
// the actual override is resolved again for every invocation.
enum class PrinterFileHook : std::uint32_t {
    List        = 1u << 0,
    Thumbnail   = 1u << 1,
    Read        = 1u << 2,
    Delete      = 1u << 3,
    Metadata    = 1u << 4,
    ReadProject = 1u << 5,
    Move        = 1u << 6,
    Mkdir       = 1u << 7,
    Rmdir       = 1u << 8,
};

inline constexpr std::uint32_t printer_file_hook_bit(PrinterFileHook hook)
{
    return static_cast<std::uint32_t>(hook);
}

// Shared helpers for safe printer-relative paths and local download basenames.
std::string printer_file_basename(const std::string& path);
bool        is_safe_printer_file_path(const std::string& path);
bool        is_safe_printer_file_basename(const std::string& name);

// The captured native main-thread dispatcher of one capability. The worker snapshots its queue
// function and generation at submission. Every queue replacement, clear, and runtime reset
// advances the generation so already accepted completions are claimed as cancelled and
// rescheduled through a valid main mechanism instead of being silently dropped or run on the
// worker thread.
struct PrinterAgentFileDispatcher
{
    mutable std::mutex mutex;
    QueueOnMainFn      queue;
    std::uint64_t      generation = 0;
    bool               valid      = false;
};

// One accepted job's native completion, settled exactly once. settle() delivers the normal result
// if no claim won first; claim() marks a cancellation (or retry) claim and deliver_claimed() runs
// that already claimed result. The two paths share the delivery flag so an invalidation that
// reschedules a cancelled completion cannot duplicate the host callback.
class PrinterAgentFileCompletion
{
public:
    explicit PrinterAgentFileCompletion(std::function<void(int)> deliver);
    ~PrinterAgentFileCompletion();

    PrinterAgentFileCompletion(const PrinterAgentFileCompletion&)            = delete;
    PrinterAgentFileCompletion& operator=(const PrinterAgentFileCompletion&) = delete;

    void settle(int result);
    bool claim(int result);
    void deliver_claimed();
    bool is_delivered() const;

private:
    mutable std::mutex       mutex;
    bool                     claimed   = false;
    bool                     delivered = false;
    int                      result    = BAMBU_NETWORK_ERR_CANCELED;
    std::function<void(int)> deliver;
};

// One queued filesystem operation. It owns a strong aliasing capability reference and a
// RefCounter for the plugin unload barrier, but no Python objects: Python overrides are resolved
// under the GIL on the worker. The runtime calls run(), or run_cancelled() when the job is
// cancelled before it starts or to settle an unexpected run() failure. The job's terminal claim
// ensures the host callback/done is settled at most once.
class PrinterAgentFileJob
{
public:
    explicit PrinterAgentFileJob(std::shared_ptr<PrinterAgentPluginCapability> capability);
    virtual ~PrinterAgentFileJob();

    virtual void run()           = 0;
    virtual void run_cancelled(int result) = 0;

    std::shared_ptr<PrinterAgentPluginCapability> capability;
    const PluginCapabilityInterface*              capability_key = nullptr;
    std::unique_ptr<PluginCapabilityInterface::RefCounter> ref_counter;
    bool                                          needs_main_dispatcher = false;

    std::atomic<bool> cancelled{false};
    int               cancel_result = BAMBU_NETWORK_ERR_CANCELED;

    // Dispatcher snapshot taken under the runtime lock when the job is queued.
    std::shared_ptr<PrinterAgentFileDispatcher> dispatcher;
    QueueOnMainFn                               main_queue;
    std::uint64_t                               dispatcher_generation = 0;
    bool                                        has_main_queue        = false;

    bool claim_terminal() noexcept { return !terminal_claimed.exchange(true, std::memory_order_acq_rel); }

private:
    std::atomic<bool> terminal_claimed{false};
};

// Host-owned serial worker for printer-agent filesystem hooks. One lazy worker thread processes
// a bounded FIFO queue; it never runs jobs inline on the caller or on detached threads.
class PrinterAgentFileRuntime
{
public:
    enum class SubmitResult { Accepted, QueueFull, Unavailable };

    static PrinterAgentFileRuntime& instance();

    ~PrinterAgentFileRuntime();
    PrinterAgentFileRuntime(const PrinterAgentFileRuntime&)            = delete;
    PrinterAgentFileRuntime& operator=(const PrinterAgentFileRuntime&) = delete;

    SubmitResult submit(std::shared_ptr<PrinterAgentFileJob> job);

    // Hands an accepted job's native terminal completion to the main thread. The completion is
    // tracked until actually executed; dispatcher replacement/clear/reset claims pending
    // completions as cancelled and reschedules them through a valid mechanism exactly once.
    void post_main_completion(const PrinterAgentFileJob& job, int result,
                              std::shared_ptr<PrinterAgentFileCompletion> completion);

    // Called by set_queue_on_main_fn() before forwarding to Python. A null dispatcher invalidates
    // its generation and cancels outstanding jobs for the capability. Replacing an already valid
    // dispatcher also advances its generation and cancels work accepted under the old one.
    void set_main_dispatcher(const PluginCapabilityInterface* capability, QueueOnMainFn queue);
    bool has_valid_dispatcher(const PluginCapabilityInterface* capability) const;

    // Cooperative cancellation: queued jobs are removed from the execution queue, their Python
    // ownership is released on this thread, and their native cancelled completion runs on the
    // worker without invoking Python. An active job checks the flag before and after Python
    // calls. Never blocks waiting for Python to unwind.
    void cancel(const PluginCapabilityInterface* capability, int result = BAMBU_NETWORK_ERR_CANCELED);
    bool has_active_work(const PluginCapabilityInterface* capability) const;

    // Removes the capability's captured dispatcher and cancels any work; used after unload or
    // capability destruction. Never joins the worker thread.
    void forget_capability(const PluginCapabilityInterface* capability);

    // Stop admitting work, cancel queued/active work and drain the worker before interpreter
    // finalization. reset() re-arms admission after shutdown() for a later initialize(), and
    // invalidates all dispatcher generations before discarding their captured callbacks.
    void shutdown();
    void reset();

private:
    PrinterAgentFileRuntime();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Slic3r

#endif // slic3r_PrinterAgentFileRuntime_hpp_
