#include <catch2/catch_all.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <memory>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include "slic3r/GUI/Jobs/BoostThreadWorker.hpp"
#include "slic3r/GUI/Jobs/Job.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"

using Slic3r::GUI::BoostThreadWorker;
using Slic3r::GUI::Job;

namespace {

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
