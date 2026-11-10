#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/PlateSliceRunner.hpp"
#include "libslic3r/PlateSliceBatch.hpp"
#include "libslic3r/ObjectID.hpp"
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Job = PlateSliceRunner::Job;
using Outcome = PlateSliceRunner::Outcome;
using Failure = PlateSliceRunner::Failure;

namespace {
// Records every request the runner makes of the GUI; deferred steps run only
// when the test drains them, as queued UI events would.
struct FakeWorkspace final : PlateSliceRunner::Port
{
    struct Activation { ObjectID plate; bool visible; bool driving; };
    struct Failed { ObjectID plate; Failure failure; std::string message; };

    PlateSliceRunner* runner {nullptr};
    bool shown {true};
    bool decline {false};
    std::set<ObjectID> usable;
    std::map<ObjectID, std::string> activation_refusals;
    std::map<ObjectID, std::string> start_refusals;
    std::function<void()> while_starting;
    std::vector<Activation> activations;
    std::vector<Job> started;
    std::vector<bool> started_visible;
    std::vector<bool> started_driving;
    std::vector<std::function<void()>> deferred;
    std::vector<Failed> failures;
    int changes {0};

    bool visible() const override { return shown; }
    std::string activate(ObjectID plate, bool visible) override
    {
        activations.push_back({plate, visible, runner->driving()});
        const auto refusal = activation_refusals.find(plate);
        return refusal == activation_refusals.end() ? std::string{} : refusal->second;
    }
    bool reusable(ObjectID plate) const override { return usable.count(plate) > 0; }
    bool confirm(ObjectID, bool) override
    {
        if (decline) runner->cancel();
        return !decline;
    }
    std::string start(const Job& job, bool, bool visible) override
    {
        started.push_back(job);
        started_visible.push_back(visible);
        started_driving.push_back(runner->driving());
        if (while_starting) while_starting();
        const auto refusal = start_refusals.find(job.plate);
        return refusal == start_refusals.end() ? std::string{} : refusal->second;
    }
    void defer(std::function<void()> task) override { deferred.push_back(std::move(task)); }
    void changed() override { ++changes; }
    void failed(ObjectID plate, Failure failure, const std::string& message) override
    {
        failures.push_back({plate, failure, message});
    }

    void drain()
    {
        auto tasks = std::move(deferred);
        deferred.clear();
        for (auto& task : tasks) task();
    }
    // Reports the latest worker job with `outcome`; success produces a usable result.
    bool finish(Outcome outcome, bool produced = true)
    {
        const Job job = started.back();
        return runner->finish(job, [&] {
            if (outcome == Outcome::Succeeded && produced) usable.insert(job.plate);
            return outcome;
        });
    }
};

std::vector<PlateSliceCandidate> plates(std::initializer_list<std::size_t> ids)
{
    std::vector<PlateSliceCandidate> candidates;
    for (const auto id : ids) candidates.push_back({ObjectID(id), "", true, false});
    return candidates;
}

std::vector<ObjectID> started_plates(const FakeWorkspace& workspace)
{
    std::vector<ObjectID> ids;
    for (const auto& job : workspace.started) ids.push_back(job.plate);
    return ids;
}

const PlateScope project {SliceScope::Project, ObjectID(1), ""};
}

TEST_CASE("A scoped batch waits for its turn, then slices each plate in workspace order", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    runner.begin(plates({30, 8, 55}), project, false);
    REQUIRE(runner.running());
    REQUIRE(workspace.started.empty());

    runner.advance();
    REQUIRE(started_plates(workspace) == std::vector<ObjectID>{ObjectID(30)});
    REQUIRE(workspace.changes == 1);
    REQUIRE(workspace.finish(Outcome::Succeeded));
    REQUIRE(runner.batch().completed() == 1);
    // The next plate starts only from the deferred step, after the completion event returns.
    REQUIRE(workspace.started.size() == 1);
    workspace.drain();
    REQUIRE(workspace.finish(Outcome::Succeeded));
    workspace.drain();
    REQUIRE(workspace.finish(Outcome::Succeeded));
    REQUIRE(workspace.deferred.empty());
    REQUIRE(runner.batch().state() == PlateSliceBatch::State::Completed);
    REQUIRE(started_plates(workspace) == std::vector<ObjectID>{ObjectID(30), ObjectID(8), ObjectID(55)});
    REQUIRE(workspace.failures.empty());
}

TEST_CASE("A late completion from a cancelled or replaced batch is ignored", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    runner.begin(plates({1, 2}), project, false);
    runner.advance();
    const Job late = workspace.started.back();
    const bool replace = GENERATE(false, true);
    runner.cancel();
    if (replace) {
        runner.begin(plates({1, 2}), project, false);
        runner.advance();
    }
    bool collected = false;
    REQUIRE_FALSE(runner.finish(late, [&] { collected = true; return Outcome::Succeeded; }));
    REQUIRE_FALSE(collected);
    REQUIRE(runner.batch().completed() == 0);
    REQUIRE(runner.running() == replace);
    if (replace) {
        REQUIRE(workspace.started.size() == 2);
        REQUIRE(workspace.finish(Outcome::Succeeded));
        REQUIRE(runner.batch().completed() == 1);
    }
}

TEST_CASE("A deferred step from a cancelled batch cannot start its replacement", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    runner.begin(plates({1, 2}), project, false);
    runner.advance();
    REQUIRE(workspace.finish(Outcome::Succeeded));
    REQUIRE(workspace.deferred.size() == 1);
    runner.cancel();
    // The replacement is still queued behind another project.
    runner.begin(plates({3, 4}), project, false);
    workspace.drain();
    REQUIRE(started_plates(workspace) == std::vector<ObjectID>{ObjectID(1)});
    runner.advance();
    REQUIRE(started_plates(workspace) == std::vector<ObjectID>{ObjectID(1), ObjectID(3)});
}

TEST_CASE("An earlier job's completion cannot complete the next plate", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    runner.begin(plates({1, 2}), project, false);
    runner.advance();
    const Job first = workspace.started.back();
    REQUIRE(workspace.finish(Outcome::Succeeded));
    workspace.drain();
    REQUIRE_FALSE(runner.finish(first, [] { return Outcome::Succeeded; }));
    REQUIRE(runner.batch().current() == ObjectID(2));
    // An outstanding job is never started twice.
    runner.advance();
    REQUIRE(workspace.started.size() == 2);
}

TEST_CASE("A plate whose result became reusable completes without a worker unless forced", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    const bool force = GENERATE(false, true);
    runner.begin(plates({1, 2, 3}), project, force);
    workspace.usable = {ObjectID(2), ObjectID(3)};
    runner.advance();
    REQUIRE(workspace.finish(Outcome::Succeeded));
    workspace.drain();
    if (force) {
        REQUIRE(started_plates(workspace) == std::vector<ObjectID>{ObjectID(1), ObjectID(2)});
        return;
    }
    // Plate 2 was activated and reused; its successor waits for a deferred step.
    REQUIRE(workspace.activations.size() == 2);
    REQUIRE(started_plates(workspace) == std::vector<ObjectID>{ObjectID(1)});
    REQUIRE(runner.batch().completed() == 2);
    const int changes = workspace.changes;
    workspace.drain();
    // The last plate is reused as well, which stops the batch and reports it.
    REQUIRE(runner.batch().state() == PlateSliceBatch::State::Completed);
    REQUIRE(workspace.changes == changes + 1);
    REQUIRE(started_plates(workspace) == std::vector<ObjectID>{ObjectID(1)});
    REQUIRE(workspace.deferred.empty());
}

TEST_CASE("The first failure stops the batch and keeps earlier results", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    runner.begin(plates({1, 2, 3}), project, false);
    runner.advance();
    REQUIRE(workspace.finish(Outcome::Succeeded));

    SECTION("The next plate cannot be opened")
    {
        workspace.activation_refusals[ObjectID(2)] = "This plate could not be opened.";
        workspace.drain();
        REQUIRE(workspace.failures.size() == 1);
        REQUIRE(workspace.failures[0].plate == ObjectID(2));
        REQUIRE(workspace.failures[0].failure == Failure::Message);
        REQUIRE(workspace.failures[0].message == "This plate could not be opened.");
        REQUIRE(workspace.started.size() == 1);
    }
    SECTION("Its worker cannot start")
    {
        workspace.start_refusals[ObjectID(2)] = "invalid settings";
        workspace.drain();
        REQUIRE(workspace.failures.size() == 1);
        REQUIRE(workspace.failures[0].message == "invalid settings");
    }
    SECTION("Starting it throws")
    {
        const bool standard = GENERATE(true, false);
        workspace.while_starting = [standard] {
            if (standard) throw std::runtime_error("boom");
            throw 7;
        };
        workspace.drain();
        REQUIRE(workspace.failures.size() == 1);
        REQUIRE(workspace.failures[0].failure == (standard ? Failure::Message : Failure::Unknown));
        REQUIRE(workspace.failures[0].message == (standard ? "boom" : ""));
    }
    SECTION("Its worker reports an error")
    {
        workspace.drain();
        REQUIRE(workspace.finish(Outcome::Failed));
        // The worker's own error report stands; the runner adds no second one.
        REQUIRE(workspace.failures.empty());
    }
    SECTION("Its worker succeeds without a usable result")
    {
        workspace.drain();
        REQUIRE(workspace.finish(Outcome::Succeeded, false));
        REQUIRE(workspace.failures.size() == 1);
        REQUIRE(workspace.failures[0].failure == Failure::NoResult);
    }
    REQUIRE(runner.batch().state() == PlateSliceBatch::State::Failed);
    REQUIRE(runner.batch().completed() == 1);
    workspace.drain();
    for (const auto& activation : workspace.activations) REQUIRE(activation.plate != ObjectID(3));
}

TEST_CASE("A hidden project slices through the hidden activation and never selects a visible plate", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    const bool hidden_from_start = GENERATE(true, false);
    workspace.shown = !hidden_from_start;
    runner.begin(plates({1, 2}), project, false);
    runner.advance();
    REQUIRE(workspace.finish(Outcome::Succeeded));
    // Switching projects between plates hides the batch's workspace.
    workspace.shown = false;
    workspace.drain();
    REQUIRE(workspace.finish(Outcome::Succeeded));
    REQUIRE(runner.batch().state() == PlateSliceBatch::State::Completed);
    REQUIRE(workspace.activations.size() == 2);
    REQUIRE(workspace.activations[0].visible == !hidden_from_start);
    REQUIRE_FALSE(workspace.activations[1].visible);
    REQUIRE(workspace.started_visible == std::vector<bool>{!hidden_from_start, false});
}

TEST_CASE("Activating and starting a plate drives the batch, but consuming its result does not", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    runner.begin(plates({1}), project, false);
    runner.advance();
    REQUIRE(workspace.activations[0].driving);
    REQUIRE(workspace.started_driving == std::vector<bool>{true});
    REQUIRE_FALSE(runner.driving());
    bool driving_while_collecting = true;
    REQUIRE(runner.finish(workspace.started.back(), [&] {
        driving_while_collecting = runner.driving();
        workspace.usable.insert(ObjectID(1));
        return Outcome::Succeeded;
    }));
    REQUIRE_FALSE(driving_while_collecting);
}

TEST_CASE("Cancelling before or while a worker starts leaves nothing to complete", "[PlateSliceRunner]")
{
    FakeWorkspace workspace;
    PlateSliceRunner runner(workspace);
    workspace.runner = &runner;
    runner.begin(plates({1, 2}), project, false);
    SECTION("The pre-slice warning is declined")
    {
        workspace.decline = true;
        runner.advance();
        REQUIRE(workspace.started.empty());
    }
    SECTION("The worker reports cancellation")
    {
        runner.advance();
        REQUIRE(workspace.finish(Outcome::Cancelled));
        REQUIRE(workspace.deferred.empty());
    }
    SECTION("The batch is cancelled while its worker starts")
    {
        workspace.while_starting = [&] { runner.cancel(); };
        runner.advance();
        REQUIRE(workspace.changes == 0);
        REQUIRE_FALSE(workspace.finish(Outcome::Succeeded));
    }
    REQUIRE(runner.batch().state() == PlateSliceBatch::State::Cancelled);
    REQUIRE(workspace.failures.empty());
    runner.advance();
    REQUIRE(workspace.started.size() <= 1);
}
