#include <catch2/catch_test_macros.hpp>
#include "libslic3r/ProjectSliceQueue.hpp"
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <vector>

TEST_CASE("Projects slice in request order and repeated clicks retain the original request", "[ProjectSliceQueue]")
{
    Slic3r::ProjectSliceQueue queue;
    const auto a = queue.enqueue(11);
    const auto b = queue.enqueue(22);
    REQUIRE(queue.enqueue(11).generation == a.generation);
    REQUIRE(queue.current().project == 11);
    REQUIRE_FALSE(queue.complete(b));
    REQUIRE(queue.complete(a));
    REQUIRE(queue.current().project == 22);
    REQUIRE(queue.complete(b));
    REQUIRE(queue.current().project == 0);
}

TEST_CASE("A completion from cancelled work cannot consume its replacement or another project", "[ProjectSliceQueue]")
{
    Slic3r::ProjectSliceQueue queue;
    const auto old = queue.enqueue(11);
    const auto b = queue.enqueue(22);
    queue.cancel(11);
    const auto replacement = queue.enqueue(11);
    REQUIRE_FALSE(queue.complete(old));
    REQUIRE(queue.current().project == 22);
    REQUIRE(queue.complete(b));
    REQUIRE_FALSE(queue.complete(old));
    REQUIRE(queue.complete(replacement));
}

namespace {
// Open projects as the scheduler sees them: whose batch runs, whose worker runs
// and which batches the scheduler continued.
struct FakeProjects final : Slic3r::ProjectSliceQueue::Port
{
    std::set<std::uint64_t> batches;
    std::set<std::uint64_t> workers;
    std::vector<std::uint64_t> continued;

    bool batch_running(std::uint64_t project) const override { return batches.count(project) > 0; }
    bool worker_running(std::uint64_t except) const override
    {
        return std::any_of(workers.begin(), workers.end(), [except](std::uint64_t project) { return project != except; });
    }
    void continue_batch(std::uint64_t project) override { continued.push_back(project); }
};
}

TEST_CASE("The head project's batch starts once and keeps the worker until it stops", "[ProjectSliceQueue]")
{
    Slic3r::ProjectSliceQueue queue;
    FakeProjects projects;
    projects.batches = {11, 22};
    queue.enqueue(11);
    queue.enqueue(22);
    queue.pump(projects);
    REQUIRE(projects.continued == std::vector<std::uint64_t>{11});
    // Between its plates the batch has no worker, but it still owns the queue.
    for (const bool working : {true, false}) {
        projects.workers = working ? std::set<std::uint64_t>{11} : std::set<std::uint64_t>{};
        queue.pump(projects);
    }
    REQUIRE(projects.continued == std::vector<std::uint64_t>{11});

    projects.batches.erase(11);
    projects.workers = {11};
    queue.pump(projects);
    REQUIRE(queue.current().project == 22);
    queue.pump(projects);
    REQUIRE(projects.continued == std::vector<std::uint64_t>{11});
    projects.workers.clear();
    queue.pump(projects);
    REQUIRE(projects.continued == std::vector<std::uint64_t>{11, 22});
}

TEST_CASE("A closed or cancelled head lets the next project start", "[ProjectSliceQueue]")
{
    Slic3r::ProjectSliceQueue queue;
    FakeProjects projects;
    projects.batches = {11, 22};
    queue.enqueue(11);
    queue.enqueue(22);
    queue.pump(projects);
    REQUIRE(projects.continued == std::vector<std::uint64_t>{11});
    SECTION("The head project cancels") { queue.cancel(11); }
    SECTION("The head project closes")
    {
        projects.batches.erase(11);
        queue.pump(projects);
        REQUIRE(projects.continued == std::vector<std::uint64_t>{11});
    }
    queue.pump(projects);
    REQUIRE(projects.continued == std::vector<std::uint64_t>{11, 22});
}

TEST_CASE("Ordinary slicing waits for another project's worker or queued batch", "[ProjectSliceQueue]")
{
    Slic3r::ProjectSliceQueue queue;
    FakeProjects projects;
    REQUIRE(queue.may_start(33, projects));
    projects.workers = {33};
    REQUIRE(queue.may_start(33, projects));
    REQUIRE_FALSE(queue.may_start(11, projects));
    projects.workers.clear();
    queue.enqueue(11);
    REQUIRE(queue.may_start(11, projects));
    REQUIRE_FALSE(queue.may_start(33, projects));
}
