#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wx/string.h>

#include "slic3r/GUI/Jobs/BoostThreadWorker.hpp"
#include "slic3r/GUI/Jobs/Job.hpp"
#include "slic3r/GUI/Jobs/ProgressIndicator.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"

using Slic3r::ProgressIndicator;
using Slic3r::GUI::BoostThreadWorker;
using Slic3r::GUI::Job;
using Slic3r::GUI::queue_job;

namespace {

class RecordingProgressIndicator : public ProgressIndicator
{
public:
    struct Call
    {
        std::string     name;
        std::thread::id thread;
    };

    void clear_percent() override { record("clear_percent"); }

    void show_error_info(wxString /*msg*/, int /*code*/, wxString /*description*/, wxString /*extra*/) override
    {
        record("show_error_info");
    }

    void set_range(int range) override { m_range = range; }
    void set_cancel_callback(CancelFn /*fn*/ = CancelFn()) override {}
    void set_progress(int /*pr*/) override { record("set_progress"); }
    void set_status_text(const char * /*txt*/) override { record("set_status_text"); }
    int  get_range() const override { return m_range; }

    std::vector<Call> calls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_calls;
    }

private:
    void record(std::string name)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_calls.push_back(Call{std::move(name), std::this_thread::get_id()});
    }

    mutable std::mutex m_mutex;
    std::vector<Call>  m_calls;
    int                m_range = 0;
};

// What happened to one job, read on the main thread once the worker is idle.
struct JobLog
{
    std::atomic<bool> processed{ false };
    bool              finalized = false;
    bool              canceled  = false;
    bool              dropped   = false;
};

// Runs until the worker cancels it, so the jobs queued behind it are still waiting when cancel_all()
// comes. `started` says when it is running.
class RecordingJob : public Job
{
public:
    RecordingJob(JobLog &log, std::atomic<bool> *started = nullptr) : m_log(log), m_started(started) {}

    void process(Ctl &ctl) override
    {
        m_log.processed = true;
        if (m_started == nullptr)
            return;
        m_started->store(true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!ctl.was_canceled() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    void finalize(bool canceled, std::exception_ptr &) override
    {
        m_log.finalized = true;
        m_log.canceled  = canceled;
    }
    void dropped() override { m_log.dropped = true; }

private:
    JobLog            &m_log;
    std::atomic<bool> *m_started;
};

} // namespace

TEST_CASE("A job's calls to its progress indicator run on the main thread", "[JobWorker]")
{
    auto indicator = std::make_shared<RecordingProgressIndicator>();

    std::thread::id job_thread;
    {
        BoostThreadWorker worker{indicator, "test_worker"};

        REQUIRE(queue_job(worker, [&job_thread](Job::Ctl &ctl) {
            job_thread = std::this_thread::get_id();
            ctl.update_status(50, "sending");
            ctl.clear_percent();
            ctl.show_error_info("send failed", 7, "description", "extra");
        }));

        // Waiting for the finalize message also delivers everything queued before it.
        REQUIRE(worker.wait_for_current_job(10000));
    }

    REQUIRE(job_thread != std::this_thread::get_id());

    const std::vector<RecordingProgressIndicator::Call> calls = indicator->calls();

    std::vector<std::string> names;
    for (const auto &call : calls) {
        names.push_back(call.name);
        REQUIRE(call.thread == std::this_thread::get_id());
    }

    REQUIRE(names == std::vector<std::string>{"set_progress", "set_status_text", "clear_percent", "show_error_info"});
}

TEST_CASE("A worker destroyed with a call still queued delivers it", "[JobWorker]")
{
    auto indicator = std::make_shared<RecordingProgressIndicator>();

    {
        std::promise<void> job_done;
        std::future<void>  done = job_done.get_future();

        BoostThreadWorker worker{indicator, "test_worker"};

        REQUIRE(queue_job(worker, [&job_done](Job::Ctl &ctl) {
            ctl.clear_percent();
            job_done.set_value();
        }));

        // Nothing drains the worker's queue before the destructor, so the job signals
        // through its own promise.
        REQUIRE(done.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    }

    const std::vector<RecordingProgressIndicator::Call> calls = indicator->calls();

    REQUIRE(calls.size() == 1);
    REQUIRE(calls.front().name == "clear_percent");
    REQUIRE(calls.front().thread == std::this_thread::get_id());
}

TEST_CASE("cancel_all settles the running job and tells the waiting ones they were dropped", "[JobWorker]")
{
    JobLog            running, waiting_a, waiting_b;
    std::atomic<bool> started{ false };
    {
        BoostThreadWorker worker(nullptr, "test_worker");
        REQUIRE(Slic3r::GUI::queue_job(worker, std::make_unique<RecordingJob>(running, &started)));
        REQUIRE(Slic3r::GUI::queue_job(worker, std::make_unique<RecordingJob>(waiting_a)));
        REQUIRE(Slic3r::GUI::queue_job(worker, std::make_unique<RecordingJob>(waiting_b)));

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!started && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(started);

        worker.cancel_all();
        REQUIRE(worker.wait_for_idle(10000));
    }

    CHECK(running.processed);
    CHECK(running.finalized);
    CHECK(running.canceled);
    CHECK_FALSE(running.dropped);

    for (const JobLog *log : { &waiting_a, &waiting_b }) {
        CHECK(log->dropped);
        CHECK_FALSE(log->processed);
        CHECK_FALSE(log->finalized);
    }
}

TEST_CASE("A job that runs to the end is finalized and not dropped", "[JobWorker]")
{
    JobLog log;
    {
        BoostThreadWorker worker(nullptr, "test_worker");
        REQUIRE(Slic3r::GUI::queue_job(worker, std::make_unique<RecordingJob>(log)));
        REQUIRE(worker.wait_for_idle(10000));
    }
    CHECK(log.processed);
    CHECK(log.finalized);
    CHECK_FALSE(log.canceled);
    CHECK_FALSE(log.dropped);
}
