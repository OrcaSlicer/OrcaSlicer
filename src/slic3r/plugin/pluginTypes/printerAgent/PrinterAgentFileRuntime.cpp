#include "PrinterAgentFileRuntime.hpp"

#include "PrinterAgentPluginCapability.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"

#include <atomic>
#include <boost/log/trivial.hpp>
#include <mutex>
#include <slic3r/plugin/PythonPluginInterface.hpp>
#include <cstdint>
#include <wx/app.h>
#include <wx/event.h>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Slic3r {

std::string printer_file_basename(const std::string& path)
{
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool is_safe_printer_file_basename(const std::string& name)
{
    if (name.empty() || name == "." || name == "..")
        return false;

    for (const unsigned char ch : name) {
        if (ch < 0x20 || ch == '/' || ch == '\\' || ch == ':' || ch == '<' || ch == '>' || ch == '"' ||
            ch == '|' || ch == '?' || ch == '*')
            return false;
    }
    if (name.back() == '.' || name.back() == ' ')
        return false;

    // Reject the Windows device names so a listing entry can always be used as a local download
    // filename on every supported platform, including before the first dot.
    std::string stem;
    stem.reserve(name.size());
    for (const unsigned char ch : name) {
        if (ch == '.')
            break;
        stem.push_back(static_cast<char>(std::toupper(ch)));
    }
    while (!stem.empty() && stem.back() == ' ')
        stem.pop_back();
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL")
        return false;
    if (stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) && stem[3] >= '1' && stem[3] <= '9')
        return false;

    return true;
}

bool is_safe_printer_file_path(const std::string& path)
{
    if (path.empty() || path.front() == '/')
        return false;

    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end   = slash == std::string::npos ? path.size() : slash;
        if (end == start)
            return false;
        const std::string_view part(path.data() + start, end - start);
        if (!is_safe_printer_file_basename(std::string(part)))
            return false;
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    return true;
}

namespace {

void mark_cancelled(PrinterAgentFileJob& job, int result)
{
    if (!job.cancelled.load(std::memory_order_relaxed)) {
        job.cancel_result = result;
        job.cancelled.store(true, std::memory_order_release);
    }
}

void release_job_ownership(const std::shared_ptr<PrinterAgentFileJob>& job)
{
    if (!job || (!job->ref_counter && !job->capability))
        return;

    // Dropping the aliasing shared_ptr can drop the last Python owner, but the owner is
    // PluginInstanceHandle: its destructor already acquires the runtime lease/GIL itself (or
    // leaks the wrapper if shutdown won). Do not take the GIL here; cancellation/rejection must
    // not block behind an unrelated worker's Python call.
    job->ref_counter.reset();
    job->capability.reset();
}

struct RetiredJob
{
    std::shared_ptr<PrinterAgentFileJob> job;
    int                                  result = BAMBU_NETWORK_ERR_CANCELED;
};

void release_retired_ownership(std::vector<RetiredJob>& retired)
{
    for (RetiredJob& entry : retired)
        if (entry.job)
            release_job_ownership(entry.job);
    retired.clear();
}

void run_completion_task(const std::function<void()>& task)
{
    try {
        task();
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Printer agent file completion failed: " << ex.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Printer agent file completion failed with an unknown error";
    }
}

void schedule_completion_task(const std::function<void()>& task, const QueueOnMainFn& preferred_queue)
{
    if (!task)
        return;
    if (preferred_queue) {
        try {
            preferred_queue(task);
            return;
        } catch (...) {
        }
    }
    if (wxTheApp != nullptr) {
        try {
            wxTheApp->CallAfter(task);
            return;
        } catch (...) {
        }
        BOOST_LOG_TRIVIAL(warning) << "Printer agent file completion: could not post to main thread; settling inline";
    }
    run_completion_task(task);
}

void settle_pending_completions(const std::vector<std::shared_ptr<PrinterAgentFileCompletion>>& completions,
                                const QueueOnMainFn& preferred_queue)
{
    for (const std::shared_ptr<PrinterAgentFileCompletion>& completion : completions) {
        if (!completion || !completion->claim(BAMBU_NETWORK_ERR_CANCELED))
            continue;
        const std::shared_ptr<PrinterAgentFileCompletion> claimed = completion;
        std::function<void()> task = [claimed]() { claimed->deliver_claimed(); };
        schedule_completion_task(task, preferred_queue);
    }
}

} // namespace

PrinterAgentFileCompletion::PrinterAgentFileCompletion(std::function<void(int)> fn) : deliver(std::move(fn)) {}

PrinterAgentFileCompletion::~PrinterAgentFileCompletion() = default;

void PrinterAgentFileCompletion::settle(int value)
{
    std::function<void(int)> fn;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (claimed || delivered)
            return;
        claimed   = true;
        delivered = true;
        result    = value;
        fn        = std::move(deliver);
    }
    if (fn)
        run_completion_task([fn = std::move(fn), value]() mutable { fn(value); });
}

bool PrinterAgentFileCompletion::claim(int value)
{
    std::lock_guard<std::mutex> lock(mutex);
    if (delivered)
        return false;
    claimed = true;
    result  = value;
    return true;
}

void PrinterAgentFileCompletion::deliver_claimed()
{
    std::function<void(int)> fn;
    int                      value = BAMBU_NETWORK_ERR_CANCELED;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (delivered || !claimed)
            return;
        delivered = true;
        value     = result;
        fn        = std::move(deliver);
    }
    if (fn)
        run_completion_task([fn = std::move(fn), value]() mutable { fn(value); });
}

bool PrinterAgentFileCompletion::is_delivered() const
{
    std::lock_guard<std::mutex> lock(mutex);
    return delivered;
}

PrinterAgentFileJob::PrinterAgentFileJob(std::shared_ptr<PrinterAgentPluginCapability> cap)
    : capability(std::move(cap))
{
    if (capability) {
        PluginCapabilityInterface* iface = static_cast<PluginCapabilityInterface*>(capability.get());
        capability_key                 = iface;
        ref_counter                     = std::make_unique<PluginCapabilityInterface::RefCounter>(*iface);
    }
}

PrinterAgentFileJob::~PrinterAgentFileJob() = default;

struct PrinterAgentFileRuntime::Impl
{
    static constexpr std::size_t MAX_OUTSTANDING = 32;

    struct PendingCompletion
    {
        const PluginCapabilityInterface*            capability_key = nullptr;
        std::shared_ptr<PrinterAgentFileCompletion> completion;
    };

    std::mutex                                                         mutex;
    std::condition_variable                                            cv;
    std::deque<std::shared_ptr<PrinterAgentFileJob>>                   queue;
    // Cancelled queued jobs whose ownership was already released and whose native cancelled
    // completion still has to run on the worker thread (read done has worker-thread affinity).
    std::deque<RetiredJob>                                             retired_completions;
    std::vector<PendingCompletion>                                     pending_completions;
    std::shared_ptr<PrinterAgentFileJob>                               active;
    std::thread                                                        worker;
    std::unordered_map<const PluginCapabilityInterface*, std::shared_ptr<PrinterAgentFileDispatcher>> dispatchers;
    std::size_t                                                        outstanding = 0;
    bool                                                               stopping    = false;

    void prune_pending_locked()
    {
        pending_completions.erase(
            std::remove_if(pending_completions.begin(), pending_completions.end(),
                           [](const PendingCompletion& entry) {
                               return !entry.completion || entry.completion->is_delivered();
                           }),
            pending_completions.end());
    }

    std::vector<std::shared_ptr<PrinterAgentFileCompletion>> collect_pending_locked(const PluginCapabilityInterface* capability)
    {
        prune_pending_locked();
        std::vector<std::shared_ptr<PrinterAgentFileCompletion>> completions;
        for (const PendingCompletion& entry : pending_completions) {
            if (!entry.completion || (capability != nullptr && entry.capability_key != capability))
                continue;
            // Claiming while the runtime lock is held makes invalidation win deterministically
            // over a concurrently executing normal wrapper; the one-shot delivery flag prevents
            // both paths from running the host callback.
            if (entry.completion->claim(BAMBU_NETWORK_ERR_CANCELED))
                completions.push_back(entry.completion);
        }
        return completions;
    }

    std::vector<RetiredJob> cancel_locked(const PluginCapabilityInterface* capability, int result)
    {
        std::vector<RetiredJob> removed;
        if (!capability)
            return removed;
        for (auto it = queue.begin(); it != queue.end();) {
            if (*it && (*it)->capability_key == capability) {
                mark_cancelled(**it, result);
                RetiredJob retired{*it, (*it)->cancel_result};
                retired_completions.push_back(retired);
                removed.push_back(std::move(retired));
                it = queue.erase(it);
                if (outstanding > 0)
                    --outstanding;
            } else {
                ++it;
            }
        }
        if (active && active->capability_key == capability)
            mark_cancelled(*active, result);
        return removed;
    }

    std::vector<RetiredJob> cancel_all_locked(int result)
    {
        std::vector<RetiredJob> retired;
        retired.reserve(queue.size());
        for (const std::shared_ptr<PrinterAgentFileJob>& job : queue) {
            if (!job)
                continue;
            mark_cancelled(*job, result);
            RetiredJob entry{job, job->cancel_result};
            retired_completions.push_back(entry);
            retired.push_back(std::move(entry));
        }
        if (!queue.empty()) {
            if (outstanding >= queue.size())
                outstanding -= queue.size();
            else
                outstanding = 0;
            queue.clear();
        }
        if (active)
            mark_cancelled(*active, result);
        return retired;
    }

    static void settle_failed_job(const std::shared_ptr<PrinterAgentFileJob>& job)
    {
        if (!job)
            return;
        // A run() that threw before claiming its terminal completion still owes the host a
        // failure callback/done. If it had already claimed its terminal (for example the host
        // done callback itself threw), run_cancelled() is a no-op through the terminal claim.
        try {
            job->run_cancelled(BAMBU_NETWORK_ERR_INVALID_HANDLE);
        } catch (const std::exception& ex) {
            BOOST_LOG_TRIVIAL(error) << "Printer agent filesystem failure completion failed: " << ex.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "Printer agent filesystem failure completion failed with an unknown error";
        }
    }

    void worker_loop()
    {
        for (;;) {
            RetiredJob                           retired_job;
            bool                                 have_retired = false;
            std::shared_ptr<PrinterAgentFileJob> job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [this] { return !retired_completions.empty() || !queue.empty() || stopping; });
                if (!retired_completions.empty()) {
                    retired_job  = std::move(retired_completions.front());
                    retired_completions.pop_front();
                    have_retired = true;
                } else if (!queue.empty()) {
                    job = std::move(queue.front());
                    queue.pop_front();
                    active = job;
                } else {
                    break;
                }
            }

            if (have_retired) {
                if (retired_job.job) {
                    try {
                        retired_job.job->run_cancelled(retired_job.result);
                    } catch (const std::exception& ex) {
                        BOOST_LOG_TRIVIAL(error) << "Printer agent filesystem cancelled job completion failed: " << ex.what();
                    } catch (...) {
                        BOOST_LOG_TRIVIAL(error) << "Printer agent filesystem cancelled job completion failed with an unknown error";
                    }
                }
                continue;
            }

            try {
                if (job->cancelled.load(std::memory_order_acquire))
                    job->run_cancelled(job->cancel_result);
                else
                    job->run();
            } catch (const std::exception& ex) {
                BOOST_LOG_TRIVIAL(error) << "Printer agent filesystem job failed: " << ex.what();
                settle_failed_job(job);
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "Printer agent filesystem job failed with an unknown error";
                settle_failed_job(job);
            }

            release_job_ownership(job);

            {
                std::lock_guard<std::mutex> lock(mutex);
                active.reset();
                if (outstanding > 0)
                    --outstanding;
            }
            cv.notify_all();
        }
    }
};

PrinterAgentFileRuntime& PrinterAgentFileRuntime::instance()
{
    static PrinterAgentFileRuntime inst;
    return inst;
}

PrinterAgentFileRuntime::PrinterAgentFileRuntime() : m_impl(std::make_unique<Impl>()) {}

PrinterAgentFileRuntime::~PrinterAgentFileRuntime()
{
    if (!PythonInterpreter::process_exiting()) {
        shutdown();
        return;
    }
    // During Windows process exit other threads are already being torn down and a mutex they
    // held may be abandoned. Leak the runtime state without locking or joining.
    (void) m_impl.release();
}

PrinterAgentFileRuntime::SubmitResult PrinterAgentFileRuntime::submit(std::shared_ptr<PrinterAgentFileJob> job)
{
    if (!job)
        return SubmitResult::Unavailable;
    if (!job->capability_key || !job->capability) {
        release_job_ownership(job);
        return SubmitResult::Unavailable;
    }

    SubmitResult result = SubmitResult::Unavailable;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->stopping) {
            result = SubmitResult::Unavailable;
        } else if (m_impl->outstanding >= Impl::MAX_OUTSTANDING) {
            result = SubmitResult::QueueFull;
        } else if (!job->capability->is_enabled() || job->capability->is_unloading()) {
            result = SubmitResult::Unavailable;
        } else {
            bool has_valid_dispatcher = false;
            const auto it              = m_impl->dispatchers.find(job->capability_key);
            if (it != m_impl->dispatchers.end() && it->second) {
                const std::shared_ptr<PrinterAgentFileDispatcher> state = it->second;
                std::lock_guard<std::mutex>                       state_lock(state->mutex);
                if (state->valid && state->queue) {
                    has_valid_dispatcher       = true;
                    job->dispatcher            = state;
                    job->main_queue            = state->queue;
                    job->dispatcher_generation = state->generation;
                    job->has_main_queue        = true;
                }
            }

            // Callback jobs need a main-thread dispatcher whenever a wx app exists; without a wx
            // app the completion may be settled inline on the worker. The check runs under the
            // admission lock so a concurrent clear cannot be missed after check_file_dispatch().
            if (job->needs_main_dispatcher && wxTheApp != nullptr && !has_valid_dispatcher) {
                result = SubmitResult::Unavailable;
            } else {
                m_impl->queue.push_back(job);
                ++m_impl->outstanding;
                result = SubmitResult::Accepted;
                if (!m_impl->worker.joinable()) {
                    try {
                        m_impl->worker = std::thread([impl = m_impl.get()] { impl->worker_loop(); });
                    } catch (...) {
                        m_impl->queue.pop_back();
                        if (m_impl->outstanding > 0)
                            --m_impl->outstanding;
                        job->dispatcher.reset();
                        job->main_queue = QueueOnMainFn{};
                        job->dispatcher_generation = 0;
                        job->has_main_queue = false;
                        result = SubmitResult::Unavailable;
                    }
                }
                if (result == SubmitResult::Accepted)
                    m_impl->cv.notify_all();
            }
        }
    }

    if (result != SubmitResult::Accepted)
        release_job_ownership(job);
    return result;
}

void PrinterAgentFileRuntime::post_main_completion(const PrinterAgentFileJob& job, int result,
                                                   std::shared_ptr<PrinterAgentFileCompletion> completion)
{
    if (!completion)
        return;

    bool                                             job_valid               = false;
    bool                                             dispatcher_invalidated  = false;
    const std::shared_ptr<PrinterAgentFileDispatcher> job_dispatcher         = job.dispatcher;
    const std::uint64_t                              job_generation          = job.dispatcher_generation;
    QueueOnMainFn                                    normal_queue;
    QueueOnMainFn                                    current_queue;

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->prune_pending_locked();
        if (job_dispatcher) {
            std::lock_guard<std::mutex> state_lock(job_dispatcher->mutex);
            job_valid = job_dispatcher->valid && job_dispatcher->generation == job_generation;
            dispatcher_invalidated = !job_valid;
        }
        if (job_valid && job.has_main_queue && job.main_queue)
            normal_queue = job.main_queue;
        if (dispatcher_invalidated) {
            const auto it = m_impl->dispatchers.find(job.capability_key);
            if (it != m_impl->dispatchers.end() && it->second) {
                std::lock_guard<std::mutex> state_lock(it->second->mutex);
                if (it->second->valid && it->second->queue)
                    current_queue = it->second->queue;
            }
        }
        m_impl->pending_completions.push_back({job.capability_key, completion});
    }

    if (job_valid && job.has_main_queue && job.main_queue) {
        const std::shared_ptr<PrinterAgentFileDispatcher> state      = job_dispatcher;
        const std::uint64_t                               generation = job_generation;
        std::function<void()> task = [state, generation, result, completion]() {
            bool still_valid = false;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                still_valid = state->valid && state->generation == generation;
            }
            completion->settle(still_valid ? result : BAMBU_NETWORK_ERR_CANCELED);
        };
        schedule_completion_task(task, normal_queue);
        return;
    }

    if (dispatcher_invalidated) {
        std::function<void()> task = [completion]() { completion->settle(BAMBU_NETWORK_ERR_CANCELED); };
        schedule_completion_task(task, current_queue);
        return;
    }

    // No dispatcher was captured at admission (headless); or a valid snapshot had no captured
    // queue. Preserve the result through the wx main-thread fallback/inline headless path.
    std::function<void()> task = [completion, result]() { completion->settle(result); };
    schedule_completion_task(task, QueueOnMainFn{});
}

void PrinterAgentFileRuntime::set_main_dispatcher(const PluginCapabilityInterface* capability, QueueOnMainFn queue)
{
    if (!capability)
        return;

    std::vector<RetiredJob>                                  removed;
    std::vector<std::shared_ptr<PrinterAgentFileCompletion>> pending;
    QueueOnMainFn                                            pending_queue;
    QueueOnMainFn                                            old_queue;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (!queue) {
            const auto it = m_impl->dispatchers.find(capability);
            if (it != m_impl->dispatchers.end()) {
                const std::shared_ptr<PrinterAgentFileDispatcher> state = it->second;
                m_impl->dispatchers.erase(it);
                if (state) {
                    std::lock_guard<std::mutex> state_lock(state->mutex);
                    old_queue    = std::move(state->queue);
                    state->valid = false;
                    ++state->generation;
                }
            }
            removed = m_impl->cancel_locked(capability, BAMBU_NETWORK_ERR_CANCELED);
            pending = m_impl->collect_pending_locked(capability);
            m_impl->cv.notify_all();
        } else {
            auto& slot = m_impl->dispatchers[capability];
            if (!slot)
                slot = std::make_shared<PrinterAgentFileDispatcher>();
            bool was_valid = false;
            {
                std::lock_guard<std::mutex> state_lock(slot->mutex);
                was_valid    = slot->valid;
                old_queue    = std::move(slot->queue);
                slot->queue  = std::move(queue);
                slot->valid  = true;
                ++slot->generation;
                if (was_valid)
                    pending_queue = slot->queue;
            }
            if (was_valid) {
                removed = m_impl->cancel_locked(capability, BAMBU_NETWORK_ERR_CANCELED);
                pending = m_impl->collect_pending_locked(capability);
                m_impl->cv.notify_all();
            }
        }
    }
    // Release queued ownership immediately on this thread; native completions run on the worker.
    old_queue = QueueOnMainFn{};
    release_retired_ownership(removed);
    settle_pending_completions(pending, pending_queue);
}

bool PrinterAgentFileRuntime::has_valid_dispatcher(const PluginCapabilityInterface* capability) const
{
    if (!capability)
        return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->dispatchers.find(capability);
    if (it == m_impl->dispatchers.end() || !it->second)
        return false;
    std::lock_guard<std::mutex> state_lock(it->second->mutex);
    return it->second->valid && !!it->second->queue;
}

void PrinterAgentFileRuntime::cancel(const PluginCapabilityInterface* capability, int result)
{
    std::vector<RetiredJob> removed;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        removed = m_impl->cancel_locked(capability, result);
        m_impl->cv.notify_all();
    }
    release_retired_ownership(removed);
}

bool PrinterAgentFileRuntime::has_active_work(const PluginCapabilityInterface* capability) const
{
    if (!capability)
        return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->active && m_impl->active->capability_key == capability)
        return true;
    return std::any_of(m_impl->queue.begin(), m_impl->queue.end(), [capability](const std::shared_ptr<PrinterAgentFileJob>& job) {
        return job && job->capability_key == capability;
    });
}

void PrinterAgentFileRuntime::forget_capability(const PluginCapabilityInterface* capability)
{
    set_main_dispatcher(capability, QueueOnMainFn{});
}

void PrinterAgentFileRuntime::shutdown()
{
    std::thread             worker_to_join;
    std::vector<RetiredJob> removed;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->stopping = true;
        removed          = m_impl->cancel_all_locked(BAMBU_NETWORK_ERR_CANCELED);
        m_impl->cv.notify_all();
        if (m_impl->worker.joinable() && m_impl->worker.get_id() != std::this_thread::get_id())
            worker_to_join = std::move(m_impl->worker);
    }
    release_retired_ownership(removed);
    // The worker drains retired_completions before exiting even when stopping is set.
    if (worker_to_join.joinable())
        worker_to_join.join();
}

void PrinterAgentFileRuntime::reset()
{
    shutdown();

    std::vector<QueueOnMainFn>                               old_queues;
    std::vector<std::shared_ptr<PrinterAgentFileCompletion>> pending;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        for (auto& [capability, state] : m_impl->dispatchers) {
            (void) capability;
            if (!state)
                continue;
            std::lock_guard<std::mutex> state_lock(state->mutex);
            state->valid = false;
            ++state->generation;
            old_queues.push_back(std::move(state->queue));
        }
        m_impl->dispatchers.clear();
        m_impl->stopping = false;
        pending          = m_impl->collect_pending_locked(nullptr);
    }
    old_queues.clear();
    settle_pending_completions(pending, QueueOnMainFn{});
}

} // namespace Slic3r
