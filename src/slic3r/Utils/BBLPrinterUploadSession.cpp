#include "BBLPrinterUploadSession.hpp"

#include "BBLPrinterTransport.hpp"
#include "FileTransferUtils.hpp"
#include "PrinterTransport.hpp"
#include "IPrinterUploadSession.hpp"
#include "bambu_networking.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <functional>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

constexpr auto CONNECT_TIMEOUT   = std::chrono::seconds(8);
constexpr auto UPLOAD_TIMEOUT    = std::chrono::seconds(200);
constexpr auto DISCOVERY_TIMEOUT = std::chrono::seconds(30);
constexpr int  REQUEST_MEDIA_ABILITY = 7;

struct UploadState;
struct StorageDiscoveryState;

using QueueOnMainFn = std::function<void(std::function<void()>)>;

struct RetiredHandles
{
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
};

// All file-transfer handles belong to the networking plug-in module. They are never destroyed from
// inside a plug-in callback: finished/cancelled handles are collected here and a deferred drain on
// the caller's main queue releases them once no callback wrapper is active. Module unload still
// runs a final synchronous drain after the plug-in agent stopped.
std::mutex& handles_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::vector<RetiredHandles>& retired_handles()
{
    static std::vector<RetiredHandles> handles;
    return handles;
}

std::atomic<int>& active_callback_count()
{
    static std::atomic<int> count{0};
    return count;
}

bool& cleanup_posted()
{
    static bool posted = false;
    return posted;
}

int& cleanup_delay_turns()
{
    static int turns = 0;
    return turns;
}

std::uint64_t& handles_epoch()
{
    static std::uint64_t epoch = 1;
    return epoch;
}

bool& handles_unloading()
{
    static bool unloading = false;
    return unloading;
}

std::condition_variable& handles_drain_cv()
{
    static std::condition_variable cv;
    return cv;
}

int& active_native_probes()
{
    static int count = 0;
    return count;
}

struct CallbackScope
{
    CallbackScope() { active_callback_count().fetch_add(1, std::memory_order_relaxed); }
    ~CallbackScope() { active_callback_count().fetch_sub(1, std::memory_order_acq_rel); }
};

struct WatchdogRecord
{
    std::thread                        thread;
    std::shared_ptr<std::atomic<bool>> done;
};

struct WatchdogRegistry
{
    std::mutex                mutex;
    std::list<WatchdogRecord> records;
    bool                      accepting = true;

    ~WatchdogRegistry()
    {
        for (WatchdogRecord& record : records)
            if (record.thread.joinable())
                record.thread.join();
    }
};

WatchdogRegistry& watchdog_registry()
{
    static WatchdogRegistry registry;
    return registry;
}

void join_finished_watchdogs()
{
    std::list<WatchdogRecord> finished;
    {
        WatchdogRegistry& registry = watchdog_registry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        auto&                       records = registry.records;
        for (auto it = records.begin(); it != records.end();) {
            if (it->done && it->done->load(std::memory_order_acquire)) {
                auto current = it++;
                finished.splice(finished.end(), records, current);
            } else {
                ++it;
            }
        }
    }
    for (WatchdogRecord& record : finished)
        if (record.thread.joinable())
            record.thread.join();
}

void join_all_watchdogs()
{
    std::list<WatchdogRecord> records;
    {
        WatchdogRegistry& registry = watchdog_registry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.accepting = false;
        records.splice(records.end(), registry.records);
    }
    for (WatchdogRecord& record : records)
        if (record.thread.joinable())
            record.thread.join();
}

void start_watchdog(std::function<void()> fn)
{
    join_finished_watchdogs();
    WatchdogRegistry& registry = watchdog_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    if (!registry.accepting)
        return;
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([done, fn = std::move(fn)]() mutable {
        try {
            if (fn)
                fn();
        } catch (...) {
        }
        done->store(true, std::memory_order_release);
    });
    WatchdogRecord record;
    record.thread = std::move(thread);
    record.done   = std::move(done);
    registry.records.push_back(std::move(record));
}

template<typename T>
void register_active_state(std::vector<std::weak_ptr<T>>& states, const std::shared_ptr<T>& state)
{
    std::lock_guard<std::mutex> lock(handles_mutex());
    states.erase(std::remove_if(states.begin(), states.end(), [](const std::weak_ptr<T>& item) { return item.expired(); }),
                 states.end());
    states.push_back(state);
}

void drain_retired_handles_on_main(const QueueOnMainFn& queue, std::uint64_t epoch);

void retire_handles(std::shared_ptr<FileTransferTunnel> tunnel, std::shared_ptr<FileTransferJob> job,
                    const QueueOnMainFn& queue)
{
    if (!tunnel && !job)
        return;
    bool                  schedule = false;
    std::uint64_t         epoch    = 1;
    QueueOnMainFn         queued   = queue;
    {
        std::lock_guard<std::mutex> lock(handles_mutex());
        if (handles_unloading()) {
            retired_handles().push_back(RetiredHandles{std::move(tunnel), std::move(job)});
            return;
        }
        retired_handles().push_back(RetiredHandles{std::move(tunnel), std::move(job)});
        epoch = handles_epoch();
        cleanup_delay_turns() = 1;
        if (!cleanup_posted() && queued) {
            cleanup_posted() = true;
            schedule        = true;
        }
    }
    if (schedule)
        queued([queued, epoch]() { drain_retired_handles_on_main(queued, epoch); });
}

void drain_retired_handles_on_main(const QueueOnMainFn& queue, std::uint64_t epoch)
{
    std::vector<RetiredHandles> release;
    bool                        requeue = false;
    {
        std::lock_guard<std::mutex> lock(handles_mutex());
        if (epoch != handles_epoch() || handles_unloading()) {
            if (epoch == handles_epoch())
                cleanup_posted() = false;
            return;
        }
        if (active_callback_count().load(std::memory_order_acquire) > 0) {
            requeue = true;
        } else if (cleanup_delay_turns() > 0) {
            --cleanup_delay_turns();
            requeue = true;
        } else {
            release.swap(retired_handles());
            cleanup_posted() = false;
        }
    }
    if (requeue) {
        if (queue)
            queue([queue, epoch]() { drain_retired_handles_on_main(queue, epoch); });
        return;
    }
    // Destroy outside the lock after the callback wrappers have drained.
}

void release_retired_handles_now()
{
    std::vector<RetiredHandles> release;
    {
        std::lock_guard<std::mutex> lock(handles_mutex());
        release.swap(retired_handles());
        cleanup_posted() = false;
        cleanup_delay_turns() = 0;
        ++handles_epoch();
    }
    // Destroy outside the lock while the networking module is still loaded.
}

bool run_internal_upload_probe(const std::string& url, const std::weak_ptr<int>& agent_life, std::uint64_t created_epoch)
{
    if (agent_life.expired())
        return false;
    {
        std::lock_guard<std::mutex> lock(handles_mutex());
        if (handles_unloading() || handles_epoch() != created_epoch)
            return false;
        if (agent_life.expired())
            return false;
        ++active_native_probes();
    }
    struct ActiveProbeScope
    {
        ~ActiveProbeScope()
        {
            {
                std::lock_guard<std::mutex> lock(handles_mutex());
                --active_native_probes();
            }
            handles_drain_cv().notify_all();
        }
    } scope;
    try {
        FileTransferTunnel tunnel(module(), url);
        return tunnel.sync_start_connect();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "eMMC tunnel unavailable, falling back to FTP: " << e.what();
        return false;
    } catch (...) {
        return false;
    }
}

std::string upload_error_message(int code)
{
    switch (code) {
    case 3:
        return _u8L("Reconnecting the printer, the operation cannot be completed immediately, please try again later.");
    case 5:
        return _u8L("The device cannot handle more conversations. Please retry later.");
    case 6:
        return _u8L("Timeout, please try again.");
    case 10:
        return _u8L("File does not exist.");
    case 15:
        return _u8L("File checksum error. Please retry.");
    case 16:
        return _u8L("Not supported on the current printer version.");
    case 17:
        return _u8L("Current firmware does not support file transfer to internal storage.");
    case 18:
        return _u8L("The firmware version of the printer is too low. Please update the firmware and try again.");
    case 19:
        return _u8L("The file already exists, do you want to replace it?");
    case 20:
        return _u8L("Insufficient storage space, please clear the space and try again.");
    case 21:
        return _u8L("File creation failed, please try again.");
    case 22:
        return _u8L("File write failed, please try again.");
    case 23:
        return _u8L("MD5 verification failed, please try again.");
    case 24:
        return _u8L("File renaming failed, please try again.");
    case 25:
        return _u8L("File upload failed, please try again.");
    default:
        return {};
    }
}

std::string generic_upload_failure()
{
    return _u8L("Sending failed, please try again!");
}

std::string transfer_init_failure()
{
    return _u8L("Failed to initialize the printer file transfer. Please check the connection and try again.");
}

std::string connection_timeout_failure()
{
    return _u8L("Connection timed out, please check your network.");
}

std::string upload_timeout_failure(bool near_complete)
{
    return near_complete ? _u8L("File upload timed out. Please check if the firmware version supports this operation or verify if the printer is functioning properly.")
                         : _u8L("Upload file timeout, please check if the firmware version supports it.");
}

struct StorageCache
{
    std::mutex                        mutex;
    std::vector<PrinterUploadStorage> storages;
};

PrinterUploadStorageKind classify_upload_storage_id(const std::string& storage)
{
    std::string lower = storage;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "emmc" || lower == "internal" || lower == "internal_storage")
        return PrinterUploadStorageKind::Internal;
    if (lower == "sdcard" || lower == "sd" || lower == "external" || lower == "removable")
        return PrinterUploadStorageKind::Removable;
    return PrinterUploadStorageKind::Primary;
}

struct UploadState : public std::enable_shared_from_this<UploadState>
{
    enum class Phase {
        Idle,
        Connecting,
        ResolvingRemote,
        Uploading,
        Finished,
    };

    std::mutex                mutex;
    std::condition_variable   cv;
    std::weak_ptr<int>        life;
    std::shared_ptr<BBLPrinterTransport> transport;
    BblTransportDeviceInfo    device;
    PrinterTransportContext   context;
    std::string               path;
    std::string               filename;
    std::string               storage;
    std::uint64_t             total = 0;
    PrinterUploadDone         done;
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
    QueueOnMainFn             main_queue;
    Phase                     phase = Phase::Idle;
    std::uint64_t             attempt = 0;
    bool                      finished = false;
    bool                      cancelled = false;
    bool                      remote_attempted = false;
    bool                      has_deadline = false;
    bool                      near_complete = false;
    std::chrono::steady_clock::time_point deadline{};
};

bool owner_alive(const UploadState& state)
{
    return !state.life.expired();
}

void finish_state(const std::shared_ptr<UploadState>& state, PrinterUploadOutcome outcome, bool cancel_handles = false)
{
    PrinterUploadDone                 done;
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished)
            return;
        state->finished    = true;
        state->cancelled   = outcome.state == PrinterUploadState::Cancelled;
        state->phase       = UploadState::Phase::Finished;
        state->has_deadline = false;
        done               = std::move(state->done);
        tunnel             = std::move(state->tunnel);
        job                = std::move(state->job);
        state->cv.notify_all();
    }
    if (cancel_handles) {
        if (job)
            job->cancel();
        if (tunnel)
            tunnel->shutdown();
    }
    retire_handles(std::move(tunnel), std::move(job), state->main_queue);
    if (done)
        done(std::move(outcome));
}

void cancel_state(const std::shared_ptr<UploadState>& state, bool deliver)
{
    PrinterUploadDone                   done;
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished)
            return;
        state->finished     = true;
        state->cancelled    = true;
        state->phase        = UploadState::Phase::Finished;
        state->has_deadline = false;
        tunnel              = std::move(state->tunnel);
        job                 = std::move(state->job);
        if (deliver)
            done = std::move(state->done);
        else
            state->done = {};
        state->cv.notify_all();
    }
    if (job)
        job->cancel();
    if (tunnel)
        tunnel->shutdown();
    retire_handles(std::move(tunnel), std::move(job), state->main_queue);
    if (done) {
        PrinterUploadOutcome outcome;
        outcome.ok    = false;
        outcome.state = PrinterUploadState::Cancelled;
        done(std::move(outcome));
    }
}

void start_attempt(const std::shared_ptr<UploadState>& state, const std::string& url, bool remote);
void start_remote_fallback(const std::shared_ptr<UploadState>& state);
void attempt_failed(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, const std::string& message, int error_code);
void handle_timeout(const std::shared_ptr<UploadState>& state, UploadState::Phase phase, std::uint64_t attempt);
void on_connection(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, bool ok, int error_code, std::string message);
void on_job_progress(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, int kind, const std::string& json_text);
void on_job_result(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, int res, int resp_ec, std::string json_text,
                   std::vector<std::byte> bin);

void on_connection(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, bool ok, int error_code, std::string message)
{
    if (!owner_alive(*state)) {
        cancel_state(state, false);
        return;
    }
    std::shared_ptr<FileTransferTunnel> tunnel;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt || state->phase != UploadState::Phase::Connecting)
            return;
        if (!ok) {
            // Handled below after unlocking by attempt_failed.
        } else {
            state->has_deadline = false;
            state->cv.notify_all();
            tunnel = state->tunnel;
        }
    }
    if (!ok) {
        (void) message;
        attempt_failed(state, attempt, transfer_init_failure(), error_code);
        return;
    }
    if (!tunnel)
        return;

    nlohmann::json params;
    params["cmd_type"]     = 5;
    params["dest_storage"] = state->storage;
    params["dest_name"]    = state->filename;
    params["file_path"]    = state->path;

    std::shared_ptr<FileTransferJob> job;
    try {
        job = std::make_shared<FileTransferJob>(module(), params.dump());
        if (!job || !job->check_valid())
            throw std::runtime_error("FileTransferJob invalid");
        std::weak_ptr<UploadState> weak = state;
        job->on_msg([weak, attempt](int kind, std::string json_text) {
            if (auto current = weak.lock()) {
                CallbackScope guard;
                on_job_progress(current, attempt, kind, json_text);
            }
        });
        job->on_result([weak, attempt](int res, int resp_ec, std::string json_text, std::vector<std::byte> bin) {
            if (auto current = weak.lock()) {
                CallbackScope guard;
                on_job_result(current, attempt, res, resp_ec, std::move(json_text), std::move(bin));
            }
        });
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL upload session: FileTransferJob setup failed: " << e.what();
        if (job)
            retire_handles({}, std::move(job), state->main_queue);
        finish_state(state, PrinterUploadOutcome{false, PrinterUploadState::Failed, generic_upload_failure()}, true);
        return;
    }

    bool stale = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt || state->phase != UploadState::Phase::Connecting) {
            stale = true;
        } else {
            state->job           = job;
            state->phase         = UploadState::Phase::Uploading;
            state->has_deadline  = true;
            state->deadline      = std::chrono::steady_clock::now() + UPLOAD_TIMEOUT;
            state->near_complete = false;
            state->cv.notify_all();
        }
    }
    if (stale) {
        retire_handles({}, std::move(job), state->main_queue);
        return;
    }
    try {
        job->start_on(*tunnel);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL upload session: FileTransferJob start failed: " << e.what();
        finish_state(state, PrinterUploadOutcome{false, PrinterUploadState::Failed, generic_upload_failure()}, true);
    }
}

void on_job_progress(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, int kind, const std::string& json_text)
{
    if (!owner_alive(*state)) {
        cancel_state(state, false);
        return;
    }
    if (kind != 0)
        return;
    const nlohmann::json doc = nlohmann::json::parse(json_text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object())
        return;
    const auto progress_it = doc.find("progress");
    if (progress_it == doc.end() || !progress_it->is_number_integer())
        return;
    int percent = 0;
    try {
        percent = progress_it->get<int>();
    } catch (...) {
        return;
    }
    percent = std::clamp(percent, 0, 100);

    PrinterUploadProgressCallback callback;
    std::uint64_t               total = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt || state->phase != UploadState::Phase::Uploading)
            return;
        if (percent >= 99) {
            state->near_complete = true;
            state->deadline      = std::chrono::steady_clock::now() + UPLOAD_TIMEOUT;
            state->cv.notify_all();
        }
        callback = state->context.upload_progress;
        total    = state->total;
    }
    if (callback) {
        const std::uint64_t denominator = total ? total : 100;
        const std::uint64_t sent        = total ? (total * static_cast<std::uint64_t>(percent)) / 100 : static_cast<std::uint64_t>(percent);
        callback(sent, denominator);
    }
}

void on_job_result(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, int res, int resp_ec, std::string json_text,
                   std::vector<std::byte> bin)
{
    (void) json_text;
    (void) bin;
    if (!owner_alive(*state)) {
        cancel_state(state, false);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt || state->phase != UploadState::Phase::Uploading)
            return;
    }
    // The FileTransferJob result trampoline is still running after this callback returns. Its
    // handles are retired rather than destroyed here by finish_state.
    if (res == 0) {
        PrinterUploadOutcome outcome;
        outcome.ok    = true;
        outcome.state = PrinterUploadState::Succeeded;
        finish_state(state, std::move(outcome));
        return;
    }
    const int         code    = resp_ec != 0 ? resp_ec : res;
    std::string       message = upload_error_message(code);
    if (message.empty())
        message = generic_upload_failure();
    PrinterUploadOutcome outcome;
    outcome.ok      = false;
    outcome.state   = PrinterUploadState::Failed;
    outcome.message = std::move(message);
    finish_state(state, std::move(outcome));
}

void start_remote_fallback(const std::shared_ptr<UploadState>& state)
{
    std::uint64_t attempt = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->phase == UploadState::Phase::Finished)
            return;
        state->remote_attempted = true;
        attempt                 = ++state->attempt;
        state->phase            = UploadState::Phase::ResolvingRemote;
        state->has_deadline     = true;
        state->deadline         = std::chrono::steady_clock::now() + CONNECT_TIMEOUT;
        state->cv.notify_all();
    }
    if (!state->transport) {
        finish_state(state, PrinterUploadOutcome{false, PrinterUploadState::Failed, transfer_init_failure()});
        return;
    }
    std::weak_ptr<UploadState> weak = state;
    state->transport->resolve_remote_endpoint(
        state->device, BblTransportRemote::Tutk,
        [weak, attempt](BblRemoteResolution resolution) {
            auto current = weak.lock();
            if (!current)
                return;
            if (!owner_alive(*current)) {
                cancel_state(current, false);
                return;
            }
            {
                std::lock_guard<std::mutex> lock(current->mutex);
                if (current->finished || current->cancelled || current->attempt != attempt ||
                    current->phase != UploadState::Phase::ResolvingRemote)
                    return;
            }
            if (resolution.ok && !resolution.url.empty()) {
                start_attempt(current, resolution.url, true);
            } else {
                PrinterUploadOutcome outcome;
                outcome.ok      = false;
                outcome.state   = PrinterUploadState::Failed;
                outcome.message = resolution.message.empty() ? transfer_init_failure() : resolution.message;
                finish_state(current, std::move(outcome));
            }
        });
}

void start_attempt(const std::shared_ptr<UploadState>& state, const std::string& url, bool remote)
{
    (void) remote;
    if (url.empty()) {
        attempt_failed(state, state->attempt, transfer_init_failure(), 0);
        return;
    }
    std::uint64_t attempt = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->phase == UploadState::Phase::Finished)
            return;
        attempt             = ++state->attempt;
        state->phase        = UploadState::Phase::Connecting;
        state->has_deadline = true;
        state->deadline     = std::chrono::steady_clock::now() + CONNECT_TIMEOUT;
        state->near_complete = false;
        state->cv.notify_all();
    }

    std::shared_ptr<FileTransferTunnel> tunnel;
    try {
        tunnel = std::make_shared<FileTransferTunnel>(module(), url);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL upload session: FileTransferTunnel unavailable";
        (void) e;
        attempt_failed(state, attempt, transfer_init_failure(), 0);
        return;
    }

    std::weak_ptr<UploadState> weak = state;
    tunnel->on_connection([weak, attempt](bool ok, int error_code, std::string message) {
        if (auto current = weak.lock()) {
            CallbackScope guard;
            on_connection(current, attempt, ok, error_code, std::move(message));
        }
    });

    bool stale = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt || state->phase != UploadState::Phase::Connecting)
            stale = true;
        else
            state->tunnel = tunnel;
    }
    if (stale) {
        retire_handles(std::move(tunnel), {}, state->main_queue);
        return;
    }
    try {
        tunnel->start_connect();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL upload session: FileTransferTunnel start failed";
        (void) e;
        attempt_failed(state, attempt, transfer_init_failure(), 0);
    }
}

void attempt_failed(const std::shared_ptr<UploadState>& state, std::uint64_t attempt, const std::string& message, int error_code)
{
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
    bool                                do_remote = false;
    bool                                do_fail   = false;
    std::string                         fail_message;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt)
            return;
        tunnel               = std::move(state->tunnel);
        job                  = std::move(state->job);
        state->has_deadline  = false;
        if (!state->device.lan_mode && !state->remote_attempted) {
            state->phase = UploadState::Phase::ResolvingRemote;
            do_remote    = true;
        } else {
            do_fail      = true;
            fail_message = message.empty() ? transfer_init_failure() : message;
            state->phase = UploadState::Phase::Finished;
        }
        state->cv.notify_all();
    }
    if (job)
        job->cancel();
    if (tunnel)
        tunnel->shutdown();
    retire_handles(std::move(tunnel), std::move(job), state->main_queue);
    if (do_remote) {
        start_remote_fallback(state);
    } else if (do_fail) {
        (void) error_code;
        PrinterUploadOutcome outcome;
        outcome.ok      = false;
        outcome.state   = PrinterUploadState::Failed;
        outcome.message = std::move(fail_message);
        finish_state(state, std::move(outcome));
    }
}

void handle_timeout(const std::shared_ptr<UploadState>& state, UploadState::Phase phase, std::uint64_t attempt)
{
    bool connect_timeout  = false;
    bool upload_timeout   = false;
    bool near_complete    = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt || state->phase != phase ||
            !state->has_deadline || std::chrono::steady_clock::now() < state->deadline)
            return;
        if (phase == UploadState::Phase::Connecting || phase == UploadState::Phase::ResolvingRemote) {
            connect_timeout = true;
        } else if (phase == UploadState::Phase::Uploading) {
            upload_timeout = true;
            near_complete  = state->near_complete;
        }
    }
    if (connect_timeout) {
        attempt_failed(state, attempt, connection_timeout_failure(), 0);
    } else if (upload_timeout) {
        PrinterUploadOutcome outcome;
        outcome.ok      = false;
        outcome.state   = PrinterUploadState::Failed;
        outcome.message = upload_timeout_failure(near_complete);
        finish_state(state, std::move(outcome), true);
    }
}

void watchdog_loop(const std::weak_ptr<UploadState>& weak)
{
    auto state = weak.lock();
    if (!state)
        return;
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->finished && !state->cancelled) {
        if (!state->has_deadline) {
            state->cv.wait(lock, [&state]() { return state->finished || state->cancelled || state->has_deadline; });
            continue;
        }
        const auto            deadline = state->deadline;
        const auto            phase    = state->phase;
        const std::uint64_t   attempt  = state->attempt;
        state->cv.wait_until(lock, deadline);
        if (state->finished || state->cancelled)
            break;
        if (state->has_deadline && state->phase == phase && state->attempt == attempt &&
            std::chrono::steady_clock::now() >= state->deadline) {
            lock.unlock();
            handle_timeout(state, phase, attempt);
            lock.lock();
        }
    }
}

void begin_upload(const std::shared_ptr<UploadState>& state)
{
    if (!state->transport) {
        finish_state(state, PrinterUploadOutcome{false, PrinterUploadState::Failed, transfer_init_failure()});
        return;
    }
    const std::string local_url = state->transport->local_upload_url(state->device);
    if (!local_url.empty()) {
        start_attempt(state, local_url, false);
        return;
    }
    if (!state->device.lan_mode) {
        start_remote_fallback(state);
        return;
    }
    finish_state(state, PrinterUploadOutcome{false, PrinterUploadState::Failed, transfer_init_failure()});
}

std::string storage_discovery_failure()
{
    return _u8L("Failed to read the printer storage list.");
}

struct StorageDiscoveryState : public std::enable_shared_from_this<StorageDiscoveryState>
{
    enum class Phase {
        Idle,
        Connecting,
        ResolvingRemote,
        Querying,
        Finished,
    };

    std::mutex                            mutex;
    std::condition_variable               cv;
    std::weak_ptr<int>                    life;
    std::shared_ptr<BBLPrinterTransport>  transport;
    BblTransportDeviceInfo                device;
    std::shared_ptr<StorageCache>         cache;
    PrinterUploadStorageDone              done;
    std::shared_ptr<FileTransferTunnel>   tunnel;
    std::shared_ptr<FileTransferJob>      job;
    QueueOnMainFn                         main_queue;
    Phase                                 phase = Phase::Idle;
    std::uint64_t                         attempt = 0;
    bool                                  finished = false;
    bool                                  cancelled = false;
    bool                                  remote_attempted = false;
    bool                                  has_deadline = false;
    std::chrono::steady_clock::time_point deadline{};
};

std::vector<std::weak_ptr<UploadState>>& active_upload_states()
{
    static std::vector<std::weak_ptr<UploadState>> states;
    return states;
}

std::vector<std::weak_ptr<StorageDiscoveryState>>& active_discovery_states()
{
    static std::vector<std::weak_ptr<StorageDiscoveryState>> states;
    return states;
}

void register_upload_state(const std::shared_ptr<UploadState>& state)
{
    register_active_state(active_upload_states(), state);
}

void register_discovery_state(const std::shared_ptr<StorageDiscoveryState>& state)
{
    register_active_state(active_discovery_states(), state);
}

bool discovery_owner_alive(const StorageDiscoveryState& state)
{
    return !state.life.expired();
}

void finish_discovery(const std::shared_ptr<StorageDiscoveryState>& state, PrinterUploadStorageList result,
                      bool cancel_handles = false)
{
    // A LAN discovery failure offers the send-job path; remote failures and cancellation stop. The
    // decision uses the device snapshot captured with the request, never live device state.
    if (result.error != 0 && result.error != BAMBU_NETWORK_ERR_CANCELED && state->device.lan_mode)
        result.failure_action = PrinterUploadFailureAction::UseSendJob;
    PrinterUploadStorageDone            done;
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished)
            return;
        state->finished     = true;
        state->cancelled    = result.error == BAMBU_NETWORK_ERR_CANCELED;
        state->phase        = StorageDiscoveryState::Phase::Finished;
        state->has_deadline = false;
        done                = std::move(state->done);
        tunnel              = std::move(state->tunnel);
        job                 = std::move(state->job);
        state->cv.notify_all();
    }
    if (result.error == 0 && state->cache) {
        std::lock_guard<std::mutex> lock(state->cache->mutex);
        state->cache->storages = result.storages;
    }
    if (cancel_handles) {
        if (job)
            job->cancel();
        if (tunnel)
            tunnel->shutdown();
    }
    retire_handles(std::move(tunnel), std::move(job), state->main_queue);
    if (done)
        done(std::move(result));
}

void cancel_discovery_state(const std::shared_ptr<StorageDiscoveryState>& state, bool deliver)
{
    PrinterUploadStorageDone            done;
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished)
            return;
        state->finished     = true;
        state->cancelled    = true;
        state->phase        = StorageDiscoveryState::Phase::Finished;
        state->has_deadline = false;
        tunnel              = std::move(state->tunnel);
        job                 = std::move(state->job);
        if (deliver)
            done = std::move(state->done);
        else
            state->done = {};
        state->cv.notify_all();
    }
    if (job)
        job->cancel();
    if (tunnel)
        tunnel->shutdown();
    retire_handles(std::move(tunnel), std::move(job), state->main_queue);
    if (done) {
        PrinterUploadStorageList result;
        result.error = BAMBU_NETWORK_ERR_CANCELED;
        done(std::move(result));
    }
}

void start_discovery_attempt(const std::shared_ptr<StorageDiscoveryState>& state, const std::string& url);
void start_discovery_remote(const std::shared_ptr<StorageDiscoveryState>& state);
void discovery_attempt_failed(const std::shared_ptr<StorageDiscoveryState>& state, std::uint64_t attempt,
                              const std::string& message, int error_code);
void handle_discovery_timeout(const std::shared_ptr<StorageDiscoveryState>& state,
                              StorageDiscoveryState::Phase phase, std::uint64_t attempt);
void on_discovery_connection(const std::shared_ptr<StorageDiscoveryState>& state, std::uint64_t attempt,
                             bool ok, int error_code, std::string message);
void on_discovery_result(const std::shared_ptr<StorageDiscoveryState>& state, std::uint64_t attempt,
                         int res, int resp_ec, std::string json_text);

void on_discovery_connection(const std::shared_ptr<StorageDiscoveryState>& state, std::uint64_t attempt,
                             bool ok, int error_code, std::string message)
{
    if (!discovery_owner_alive(*state)) {
        cancel_discovery_state(state, false);
        return;
    }
    std::shared_ptr<FileTransferTunnel> tunnel;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt ||
            state->phase != StorageDiscoveryState::Phase::Connecting)
            return;
        if (ok) {
            state->has_deadline = false;
            state->cv.notify_all();
            tunnel = state->tunnel;
        }
    }
    if (!ok) {
        (void) message;
        discovery_attempt_failed(state, attempt, transfer_init_failure(), error_code);
        return;
    }
    if (!tunnel)
        return;

    nlohmann::json params;
    params["cmd_type"] = REQUEST_MEDIA_ABILITY;
    std::shared_ptr<FileTransferJob> job;
    try {
        job = std::make_shared<FileTransferJob>(module(), params.dump());
        if (!job || !job->check_valid())
            throw std::runtime_error("FileTransferJob invalid");
        std::weak_ptr<StorageDiscoveryState> weak = state;
        job->on_msg([](int, std::string) {});
        job->on_result([weak, attempt](int res, int resp_ec, std::string json_text, std::vector<std::byte>) {
            if (auto current = weak.lock()) {
                CallbackScope guard;
                on_discovery_result(current, attempt, res, resp_ec, std::move(json_text));
            }
        });
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL storage discovery: FileTransferJob setup failed: " << e.what();
        if (job)
            retire_handles({}, std::move(job), state->main_queue);
        PrinterUploadStorageList result;
        result.error   = BAMBU_NETWORK_ERR_CONNECT_FAILED;
        result.message = storage_discovery_failure();
        finish_discovery(state, std::move(result), true);
        return;
    }

    bool stale = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt ||
            state->phase != StorageDiscoveryState::Phase::Connecting) {
            stale = true;
        } else {
            state->job          = job;
            state->phase        = StorageDiscoveryState::Phase::Querying;
            state->has_deadline = true;
            state->deadline     = std::chrono::steady_clock::now() + DISCOVERY_TIMEOUT;
            state->cv.notify_all();
        }
    }
    if (stale) {
        retire_handles({}, std::move(job), state->main_queue);
        return;
    }
    try {
        job->start_on(*tunnel);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL storage discovery: FileTransferJob start failed: " << e.what();
        PrinterUploadStorageList result;
        result.error   = BAMBU_NETWORK_ERR_CONNECT_FAILED;
        result.message = storage_discovery_failure();
        finish_discovery(state, std::move(result), true);
    }
}

void on_discovery_result(const std::shared_ptr<StorageDiscoveryState>& state, std::uint64_t attempt,
                         int res, int resp_ec, std::string json_text)
{
    if (!discovery_owner_alive(*state)) {
        cancel_discovery_state(state, false);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt ||
            state->phase != StorageDiscoveryState::Phase::Querying)
            return;
    }
    if (res == 0) {
        std::vector<PrinterUploadStorage> storages;
        if (parse_bbl_upload_storage_list(json_text, storages)) {
            PrinterUploadStorageList result;
            result.storages = std::move(storages);
            finish_discovery(state, std::move(result));
        } else {
            PrinterUploadStorageList result;
            result.error   = BAMBU_NETWORK_ERR_INVALID_RESULT;
            result.message = storage_discovery_failure();
            finish_discovery(state, std::move(result));
        }
        return;
    }
    const int   code    = resp_ec != 0 ? resp_ec : res;
    std::string message = upload_error_message(code);
    if (message.empty())
        message = storage_discovery_failure();
    PrinterUploadStorageList result;
    result.error   = code != 0 ? code : BAMBU_NETWORK_ERR_INVALID_RESULT;
    result.message = std::move(message);
    finish_discovery(state, std::move(result));
}

void start_discovery_remote(const std::shared_ptr<StorageDiscoveryState>& state)
{
    std::uint64_t attempt = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->phase == StorageDiscoveryState::Phase::Finished)
            return;
        state->remote_attempted = true;
        attempt                 = ++state->attempt;
        state->phase            = StorageDiscoveryState::Phase::ResolvingRemote;
        state->has_deadline     = true;
        state->deadline         = std::chrono::steady_clock::now() + CONNECT_TIMEOUT;
        state->cv.notify_all();
    }
    if (!state->transport) {
        PrinterUploadStorageList result;
        result.error   = BAMBU_NETWORK_ERR_CONNECT_FAILED;
        result.message = transfer_init_failure();
        finish_discovery(state, std::move(result));
        return;
    }
    std::weak_ptr<StorageDiscoveryState> weak = state;
    state->transport->resolve_remote_endpoint(
        state->device, BblTransportRemote::Tutk,
        [weak, attempt](BblRemoteResolution resolution) {
            auto current = weak.lock();
            if (!current)
                return;
            if (!discovery_owner_alive(*current)) {
                cancel_discovery_state(current, false);
                return;
            }
            {
                std::lock_guard<std::mutex> lock(current->mutex);
                if (current->finished || current->cancelled || current->attempt != attempt ||
                    current->phase != StorageDiscoveryState::Phase::ResolvingRemote)
                    return;
            }
            if (resolution.ok && !resolution.url.empty()) {
                start_discovery_attempt(current, resolution.url);
            } else {
                PrinterUploadStorageList result;
                result.error   = resolution.error != 0 ? resolution.error : BAMBU_NETWORK_ERR_CONNECT_FAILED;
                result.message = resolution.message.empty() ? storage_discovery_failure() : resolution.message;
                finish_discovery(current, std::move(result));
            }
        });
}

void start_discovery_attempt(const std::shared_ptr<StorageDiscoveryState>& state, const std::string& url)
{
    if (url.empty()) {
        discovery_attempt_failed(state, state->attempt, transfer_init_failure(), BAMBU_NETWORK_ERR_CONNECT_FAILED);
        return;
    }
    std::uint64_t attempt = 0;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->phase == StorageDiscoveryState::Phase::Finished)
            return;
        attempt             = ++state->attempt;
        state->phase        = StorageDiscoveryState::Phase::Connecting;
        state->has_deadline = true;
        state->deadline     = std::chrono::steady_clock::now() + CONNECT_TIMEOUT;
        state->cv.notify_all();
    }

    std::shared_ptr<FileTransferTunnel> tunnel;
    try {
        tunnel = std::make_shared<FileTransferTunnel>(module(), url);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL storage discovery: FileTransferTunnel unavailable";
        (void) e;
        discovery_attempt_failed(state, attempt, transfer_init_failure(), BAMBU_NETWORK_ERR_CONNECT_FAILED);
        return;
    }
    std::weak_ptr<StorageDiscoveryState> weak = state;
    tunnel->on_connection([weak, attempt](bool ok, int error_code, std::string message) {
        if (auto current = weak.lock()) {
            CallbackScope guard;
            on_discovery_connection(current, attempt, ok, error_code, std::move(message));
        }
    });
    bool stale = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt ||
            state->phase != StorageDiscoveryState::Phase::Connecting)
            stale = true;
        else
            state->tunnel = tunnel;
    }
    if (stale) {
        retire_handles(std::move(tunnel), {}, state->main_queue);
        return;
    }
    try {
        tunnel->start_connect();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "BBL storage discovery: FileTransferTunnel start failed";
        (void) e;
        discovery_attempt_failed(state, attempt, transfer_init_failure(), BAMBU_NETWORK_ERR_CONNECT_FAILED);
    }
}

void discovery_attempt_failed(const std::shared_ptr<StorageDiscoveryState>& state, std::uint64_t attempt,
                              const std::string& message, int error_code)
{
    std::shared_ptr<FileTransferTunnel> tunnel;
    std::shared_ptr<FileTransferJob>    job;
    bool                                do_remote = false;
    bool                                do_fail   = false;
    std::string                         fail_message;
    int                                 fail_code = BAMBU_NETWORK_ERR_CONNECT_FAILED;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt)
            return;
        tunnel               = std::move(state->tunnel);
        job                  = std::move(state->job);
        state->has_deadline  = false;
        if (!state->device.lan_mode && !state->remote_attempted) {
            state->phase = StorageDiscoveryState::Phase::ResolvingRemote;
            do_remote    = true;
        } else {
            do_fail      = true;
            fail_message = message.empty() ? storage_discovery_failure() : message;
            fail_code    = error_code != 0 ? error_code : BAMBU_NETWORK_ERR_CONNECT_FAILED;
            state->phase = StorageDiscoveryState::Phase::Finished;
        }
        state->cv.notify_all();
    }
    if (job)
        job->cancel();
    if (tunnel)
        tunnel->shutdown();
    retire_handles(std::move(tunnel), std::move(job), state->main_queue);
    if (do_remote) {
        start_discovery_remote(state);
    } else if (do_fail) {
        PrinterUploadStorageList result;
        result.error   = fail_code;
        result.message = std::move(fail_message);
        finish_discovery(state, std::move(result));
    }
}

void handle_discovery_timeout(const std::shared_ptr<StorageDiscoveryState>& state,
                              StorageDiscoveryState::Phase phase, std::uint64_t attempt)
{
    bool connect_timeout = false;
    bool query_timeout   = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->finished || state->cancelled || state->attempt != attempt || state->phase != phase ||
            !state->has_deadline || std::chrono::steady_clock::now() < state->deadline)
            return;
        if (phase == StorageDiscoveryState::Phase::Connecting ||
            phase == StorageDiscoveryState::Phase::ResolvingRemote)
            connect_timeout = true;
        else if (phase == StorageDiscoveryState::Phase::Querying)
            query_timeout = true;
    }
    if (connect_timeout) {
        discovery_attempt_failed(state, attempt, connection_timeout_failure(), BAMBU_NETWORK_ERR_TIMEOUT);
    } else if (query_timeout) {
        PrinterUploadStorageList result;
        result.error   = BAMBU_NETWORK_ERR_TIMEOUT;
        result.message = storage_discovery_failure();
        finish_discovery(state, std::move(result), true);
    }
}

void discovery_watchdog_loop(const std::weak_ptr<StorageDiscoveryState>& weak)
{
    auto state = weak.lock();
    if (!state)
        return;
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->finished && !state->cancelled) {
        if (!state->has_deadline) {
            state->cv.wait(lock, [&state]() { return state->finished || state->cancelled || state->has_deadline; });
            continue;
        }
        const auto                            deadline = state->deadline;
        const auto                            phase    = state->phase;
        const std::uint64_t                   attempt  = state->attempt;
        state->cv.wait_until(lock, deadline);
        if (state->finished || state->cancelled)
            break;
        if (state->has_deadline && state->phase == phase && state->attempt == attempt &&
            std::chrono::steady_clock::now() >= state->deadline) {
            lock.unlock();
            handle_discovery_timeout(state, phase, attempt);
            lock.lock();
        }
    }
}

void begin_discovery(const std::shared_ptr<StorageDiscoveryState>& state)
{
    if (!state->transport) {
        PrinterUploadStorageList result;
        result.error   = BAMBU_NETWORK_ERR_CONNECT_FAILED;
        result.message = transfer_init_failure();
        finish_discovery(state, std::move(result));
        return;
    }
    const std::string local_url = state->transport->local_upload_url(state->device);
    if (!local_url.empty()) {
        start_discovery_attempt(state, local_url);
        return;
    }
    if (!state->device.lan_mode) {
        start_discovery_remote(state);
        return;
    }
    PrinterUploadStorageList result;
    result.error   = BAMBU_NETWORK_ERR_CONNECT_FAILED;
    result.message = transfer_init_failure();
    finish_discovery(state, std::move(result));
}

class BBLPrinterUploadSession final : public IPrinterUploadSession
{
public:
    BBLPrinterUploadSession(std::shared_ptr<BBLPrinterTransport> transport, std::weak_ptr<int> agent_life,
                            QueueOnMainFn queue_on_main)
        : m_transport(std::move(transport))
        , m_agent_life(std::move(agent_life))
        , m_storage_cache(std::make_shared<StorageCache>())
        , m_main_queue(std::move(queue_on_main))
    {}

    ~BBLPrinterUploadSession() override
    {
        std::shared_ptr<UploadState>          state;
        std::shared_ptr<StorageDiscoveryState> discovery;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            state     = std::move(m_state);
            discovery = std::move(m_discovery_state);
        }
        if (state)
            cancel_state(state, false);
        if (discovery)
            cancel_discovery_state(discovery, false);
        join_finished_watchdogs();
    }

    bool prepare(const PrinterTransportContext& context, const std::string& path, const std::string& filename) override
    {
        std::shared_ptr<UploadState> old_state;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            old_state = std::move(m_state);
        }
        if (old_state)
            cancel_state(old_state, false);
        if (old_state)
            join_finished_watchdogs();

        if (!m_transport || context.dev_id.empty() || path.empty() || filename.empty() || m_agent_life.expired())
            return false;
        BblTransportDeviceInfo device = m_transport->device_info(context);
        if (!device.media.upload)
            return false;
        if (device.lan_mode && m_transport->local_upload_url(device).empty())
            return false;

        std::string storage;
        {
            std::lock_guard<std::mutex> lock(m_storage_cache->mutex);
            if (!resolve_bbl_upload_storage(context.upload_storage, m_storage_cache->storages, storage))
                return false;
        }

        boost::system::error_code ec;
        const boost::filesystem::path file_path(path);
        if (!boost::filesystem::is_regular_file(file_path, ec))
            return false;
        const std::uintmax_t size = boost::filesystem::file_size(file_path, ec);
        if (ec)
            return false;

        auto state = std::make_shared<UploadState>();
        state->life       = m_agent_life;
        state->transport  = m_transport;
        state->device     = std::move(device);
        state->context    = context;
        state->main_queue = m_main_queue;
        state->path      = path;
        state->filename  = filename;
        state->storage   = std::move(storage);
        state->total     = static_cast<std::uint64_t>(size);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state = state;
        }
        register_upload_state(state);
        return true;
    }

    bool discover_storages(const PrinterTransportContext& context, PrinterUploadStorageDone done) override
    {
        if (!m_transport || context.dev_id.empty() || !done || m_agent_life.expired())
            return false;
        BblTransportDeviceInfo device = m_transport->device_info(context);
        if (!device.media.upload)
            return false;
        if (device.lan_mode && m_transport->local_upload_url(device).empty())
            return false;

        std::shared_ptr<StorageDiscoveryState> old_state;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            old_state = std::move(m_discovery_state);
        }
        if (old_state)
            cancel_discovery_state(old_state, false);
        if (old_state)
            join_finished_watchdogs();

        auto state = std::make_shared<StorageDiscoveryState>();
        state->life       = m_agent_life;
        state->transport  = m_transport;
        state->device     = std::move(device);
        state->cache      = m_storage_cache;
        state->done       = std::move(done);
        state->main_queue = m_main_queue;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_discovery_state = state;
        }
        register_discovery_state(state);
        start_watchdog([weak = std::weak_ptr<StorageDiscoveryState>(state)]() { discovery_watchdog_loop(weak); });
        begin_discovery(state);
        return true;
    }

    void upload(const PrinterUploadProgress& progress, PrinterUploadDone done) override
    {
        std::shared_ptr<UploadState> state;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            state = m_state;
        }
        if (!state) {
            if (done) {
                PrinterUploadOutcome outcome;
                outcome.ok      = false;
                outcome.state   = PrinterUploadState::Failed;
                outcome.message = _u8L("Sending failed, please try again!");
                done(std::move(outcome));
            }
            return;
        }
        if (m_agent_life.expired()) {
            if (done) {
                PrinterUploadOutcome outcome;
                outcome.ok      = false;
                outcome.state   = PrinterUploadState::Failed;
                outcome.message = _u8L("Sending failed, please try again!");
                done(std::move(outcome));
            }
            return;
        }
        bool invalid = false;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->finished || state->phase != UploadState::Phase::Idle) {
                invalid = true;
            } else {
                state->done = std::move(done);
                if (progress.total > 0)
                    state->total = progress.total;
                state->finished     = false;
                state->cancelled    = false;
                state->has_deadline = false;
                state->cv.notify_all();
            }
        }
        if (invalid) {
            if (done) {
                PrinterUploadOutcome outcome;
                outcome.ok      = false;
                outcome.state   = PrinterUploadState::Failed;
                outcome.message = _u8L("Sending failed, please try again!");
                done(std::move(outcome));
            }
            return;
        }
        start_watchdog([weak = std::weak_ptr<UploadState>(state)]() { watchdog_loop(weak); });
        begin_upload(state);
    }

    void cancel() override
    {
        std::shared_ptr<UploadState>          state;
        std::shared_ptr<StorageDiscoveryState> discovery;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            state     = m_state;
            discovery = m_discovery_state;
        }
        if (state)
            cancel_state(state, true);
        if (discovery)
            cancel_discovery_state(discovery, true);
        join_finished_watchdogs();
    }

private:
    std::mutex                             m_mutex;
    std::shared_ptr<BBLPrinterTransport>   m_transport;
    std::weak_ptr<int>                     m_agent_life;
    std::shared_ptr<StorageCache>          m_storage_cache;
    QueueOnMainFn                          m_main_queue;
    std::shared_ptr<UploadState>           m_state;
    std::shared_ptr<StorageDiscoveryState> m_discovery_state;
};

} // namespace

void cancel_bbl_printer_upload_operations()
{
    std::vector<std::shared_ptr<UploadState>>          uploads;
    std::vector<std::shared_ptr<StorageDiscoveryState>> discoveries;
    {
        std::lock_guard<std::mutex> lock(handles_mutex());
        handles_unloading() = true;
        ++handles_epoch();
        cleanup_posted() = false;
        cleanup_delay_turns() = 0;
        for (const std::weak_ptr<UploadState>& weak : active_upload_states())
            if (auto state = weak.lock())
                uploads.push_back(std::move(state));
        active_upload_states().clear();
        for (const std::weak_ptr<StorageDiscoveryState>& weak : active_discovery_states())
            if (auto state = weak.lock())
                discoveries.push_back(std::move(state));
        active_discovery_states().clear();
    }
    for (const std::shared_ptr<UploadState>& state : uploads)
        cancel_state(state, false);
    for (const std::shared_ptr<StorageDiscoveryState>& state : discoveries)
        cancel_discovery_state(state, false);
    // Every watchdog is cancelled above; wait for all joinable workers to return before the
    // networking module can be unloaded. No watchdog waits on the GUI queue.
    join_all_watchdogs();
}

void release_bbl_printer_upload_handles()
{
    {
        std::unique_lock<std::mutex> lock(handles_mutex());
        handles_unloading() = true;
        active_upload_states().clear();
        active_discovery_states().clear();
        // A probe already inside the native module must return before the module is unloaded.
        handles_drain_cv().wait(lock, [] { return active_native_probes() == 0; });
    }
    release_retired_handles_now();
    {
        WatchdogRegistry& registry = watchdog_registry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.accepting = true;
    }
    {
        std::lock_guard<std::mutex> lock(handles_mutex());
        handles_unloading() = false;
    }
}

std::shared_ptr<IPrinterUploadSession> create_bbl_printer_upload_session(
    std::shared_ptr<BBLPrinterTransport> transport, std::weak_ptr<int> agent_life,
    std::function<void(std::function<void()>)> queue_on_main)
{
    return std::make_shared<BBLPrinterUploadSession>(std::move(transport), std::move(agent_life),
                                                     std::move(queue_on_main));
}

std::function<bool()> create_bbl_internal_upload_probe(std::string url, std::weak_ptr<int> agent_life)
{
    if (url.empty() || agent_life.expired())
        return {};
    std::uint64_t created_epoch = 0;
    {
        std::lock_guard<std::mutex> lock(handles_mutex());
        if (handles_unloading())
            return {};
        created_epoch = handles_epoch();
    }
    return [url = std::move(url), agent_life = std::move(agent_life), created_epoch]() {
        return run_internal_upload_probe(url, agent_life, created_epoch);
    };
}

bool parse_bbl_upload_storage_list(const std::string& json_text, std::vector<PrinterUploadStorage>& storages)
{
    storages.clear();
    const nlohmann::json doc = nlohmann::json::parse(json_text, nullptr, false);
    if (doc.is_discarded())
        return false;
    const nlohmann::json* array = nullptr;
    if (doc.is_array()) {
        array = &doc;
    } else if (doc.is_object()) {
        for (const char* key : {"storage", "storages"}) {
            const auto it = doc.find(key);
            if (it != doc.end() && it->is_array()) {
                array = &*it;
                break;
            }
        }
    }
    if (!array)
        return false;
    for (const nlohmann::json& item : *array) {
        if (!item.is_string())
            return false;
        const std::string value = item.get<std::string>();
        if (value.empty())
            continue;
        const bool seen = std::any_of(storages.begin(), storages.end(),
                                      [&value](const PrinterUploadStorage& entry) { return entry.id == value; });
        if (!seen)
            storages.push_back(PrinterUploadStorage{value, classify_upload_storage_id(value)});
    }
    return true;
}

bool resolve_bbl_upload_storage(const std::string& requested, const std::vector<PrinterUploadStorage>& discovered,
                                std::string& resolved)
{
    if (requested.empty()) {
        resolved = discovered.empty() ? std::string("emmc") : discovered.front().id;
        return true;
    }
    if (!discovered.empty() &&
        std::none_of(discovered.begin(), discovered.end(),
                     [&requested](const PrinterUploadStorage& entry) { return entry.id == requested; }))
        return false;
    resolved = requested;
    return true;
}

} // namespace Slic3r
