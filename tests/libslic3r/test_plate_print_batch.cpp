#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/PlatePrintBatch.hpp"
#include "libslic3r/PlateSliceBatch.hpp"
#include "libslic3r/ObjectID.hpp"
#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

TEST_CASE("Project printing keeps printable plates in workspace order even with stale slices", "[PlatePrintBatch]")
{
    const std::vector<PlateSliceCandidate> candidates {
        {ObjectID(1), "a", true, true}, {ObjectID(2), "b", false, true},
        {ObjectID(3), "b", true, false}, {ObjectID(4), "a", true, true},
        {ObjectID(1), "a", true, true}};
    PlatePrintBatch batch(candidates, SliceScope::Project, ObjectID(4), "");
    REQUIRE(batch.targets() == std::vector<ObjectID>{ObjectID(1), ObjectID(3), ObjectID(4)});
    PlatePrintBatch stage(candidates, SliceScope::Stage, ObjectID(3), "a");
    REQUIRE(stage.targets() == std::vector<ObjectID>{ObjectID(1), ObjectID(4)});
    PlatePrintBatch missing(candidates, SliceScope::Stage, ObjectID(1), "");
    REQUIRE(missing.total() == 0);
}

TEST_CASE("A print batch advances only after its current plate is accepted", "[PlatePrintBatch]")
{
    PlatePrintBatch batch({{ObjectID(1), "", true, true}, {ObjectID(2), "", true, true}},
                          SliceScope::Project, ObjectID(1), "");
    REQUIRE_FALSE(batch.complete(ObjectID(1), true));
    REQUIRE(batch.begin_review());
    REQUIRE_FALSE(batch.begin_review());
    batch.preparing();
    REQUIRE_FALSE(batch.complete(ObjectID(2), true));
    REQUIRE(batch.complete(ObjectID(1), true));
    REQUIRE(batch.submitted() == 1);
    REQUIRE_FALSE(batch.complete(ObjectID(1), true));
    REQUIRE(batch.begin_review());
    REQUIRE(batch.complete(ObjectID(2), true));
    REQUIRE(batch.state() == PlatePrintBatch::State::Finished);
}

TEST_CASE("Cancel or failed preparation prevents every remaining submission", "[PlatePrintBatch]")
{
    PlatePrintBatch batch({{ObjectID(1), "", true, true}, {ObjectID(2), "", true, true}},
                          SliceScope::Project, ObjectID(1), "");
    REQUIRE(batch.begin_review());
    batch.preparing();
    SECTION("The user stops") { batch.stop(); }
    SECTION("Preparation fails") { REQUIRE(batch.complete(ObjectID(1), false)); }
    REQUIRE_FALSE(batch.complete(ObjectID(1), true));
    REQUIRE_FALSE(batch.begin_review());
    REQUIRE(batch.submitted() == 0);
    REQUIRE(batch.state() == PlatePrintBatch::State::Stopped);
}

TEST_CASE("A plate with a printer is offered only that printer's device", "[PlatePrintBatch]")
{
    const std::vector<std::string> available {"FIXTURE-OTHER", "FIXTURE-BAMBU", "FIXTURE-SPARE"};
    const auto offered = [&available](const PlateSendTarget& target) {
        std::vector<std::string> devices;
        std::copy_if(available.begin(), available.end(), std::back_inserter(devices),
                     [&target](const std::string& device) { return target.allows(device); });
        return devices;
    };
    SECTION("Its device is available")
    {
        REQUIRE(offered({true, "FIXTURE-BAMBU"}) == std::vector<std::string>{"FIXTURE-BAMBU"});
    }
    SECTION("Its device is unavailable: nothing is offered, so the send is refused")
    {
        REQUIRE(offered({true, "FIXTURE-OFFLINE"}).empty());
    }
    SECTION("Its printer names no device on this computer")
    {
        REQUIRE(offered({true, ""}).empty());
        REQUIRE_FALSE(PlateSendTarget{true, ""}.allows(""));
    }
    SECTION("A plate without a printer keeps every available device")
    {
        REQUIRE(offered({}) == available);
    }
}

namespace {
using Next = PlatePrintReview::Next;
using Submission = PlatePrintReview::Submission;
using Issue = PlatePrintReview::Issue;

// The single-plate delivery dialogs as the review sees them. Plates are ready
// for their own device unless a test changes them; each dialog reports sending
// to the plate's device unless `sent_to` names another.
struct FakeDelivery final : PlatePrintReview::Port
{
    std::map<ObjectID, PlatePrintReview::Plate> plates;
    std::map<ObjectID, Submission> results;
    std::map<ObjectID, std::string> sent_to;
    std::function<void(ObjectID)> on_activate;
    bool ready_again {true};
    std::vector<ObjectID> activated;
    std::vector<ObjectID> submitted;
    std::vector<ObjectID> repeats;
    std::vector<std::pair<ObjectID, Issue>> refusals;

    PlatePrintReview::Plate inspect(ObjectID plate) override { return plates.at(plate); }
    bool activate(ObjectID plate) override
    {
        activated.push_back(plate);
        if (on_activate) on_activate(plate);
        return true;
    }
    void refuse(ObjectID plate, Issue issue) override { refusals.emplace_back(plate, issue); }
    bool confirm_repeat(ObjectID plate) override
    {
        repeats.push_back(plate);
        return ready_again;
    }
    PlatePrintReview::Receipt submit(ObjectID plate) override
    {
        submitted.push_back(plate);
        const auto result = results.find(plate);
        const auto device = sent_to.find(plate);
        return {result == results.end() ? Submission::Submitted : result->second,
                device == sent_to.end() ? plates.at(plate).device : device->second};
    }
};

// Plates in workspace order with their devices; each is ready and selected.
std::vector<PlateSliceCandidate> deliveries(FakeDelivery& delivery, const std::vector<std::pair<std::size_t, std::string>>& plates)
{
    std::vector<PlateSliceCandidate> candidates;
    for (const auto& [id, device] : plates) {
        candidates.push_back({ObjectID(id), "", true, true});
        delivery.plates[ObjectID(id)] = {true, true, true, device};
    }
    return candidates;
}

// Reviews plates as the dialog does until the review waits or closes.
Next review_all(PlatePrintReview& review)
{
    Next next = Next::Review;
    while (next == Next::Review && review.begin()) next = review.reviewed(review.review());
    return next;
}

const PlateScope project {SliceScope::Project, ObjectID(1), ""};
}

TEST_CASE("A print review submits each plate in workspace order", "[PlatePrintBatch]")
{
    FakeDelivery delivery;
    PlatePrintReview review(delivery, deliveries(delivery, {{3, "a"}, {1, "b"}, {2, "c"}}), project);
    REQUIRE(review.preflight().empty());
    REQUIRE(review_all(review) == Next::Finish);
    REQUIRE(delivery.activated == std::vector<ObjectID>{ObjectID(3), ObjectID(1), ObjectID(2)});
    REQUIRE(delivery.submitted == delivery.activated);
    REQUIRE(review.submitted() == 3);
    REQUIRE(delivery.repeats.empty());
}

TEST_CASE("Preflight lists plates without a current slice or destination before any delivery", "[PlatePrintBatch]")
{
    FakeDelivery delivery;
    PlatePrintReview review(delivery, deliveries(delivery, {{1, "a"}, {2, "b"}, {3, ""}, {4, ""}}), project);
    delivery.plates[ObjectID(2)].ready = false;
    delivery.plates[ObjectID(3)].assigned = false;
    delivery.plates[ObjectID(4)] = {};
    const std::vector<std::pair<ObjectID, Issue>> expected {
        {ObjectID(2), Issue::Unsliced}, {ObjectID(3), Issue::Unassigned}, {ObjectID(4), Issue::Unsliced}};
    REQUIRE(review.preflight() == expected);
    REQUIRE(delivery.activated.empty());
}

TEST_CASE("Cancel, a declined dialog or a refused plate stops every remaining plate", "[PlatePrintBatch]")
{
    FakeDelivery delivery;
    PlatePrintReview review(delivery, deliveries(delivery, {{1, "a"}, {2, "b"}, {3, "c"}}), project);
    std::vector<ObjectID> reviewed {ObjectID(1)};
    SECTION("Cancel between plates")
    {
        REQUIRE(review.begin());
        REQUIRE(review.reviewed(review.review()) == Next::Review);
        REQUIRE(review.cancel(true));
        REQUIRE_FALSE(review.begin());
        REQUIRE(review.submitted() == 1);
    }
    SECTION("The plate's own printer dialog is cancelled")
    {
        delivery.results[ObjectID(1)] = Submission::Stopped;
        REQUIRE(review_all(review) == Next::Stop);
        REQUIRE(review.submitted() == 0);
    }
    SECTION("A plate's slice changes when it is activated")
    {
        delivery.on_activate = [&](ObjectID plate) { if (plate == ObjectID(2)) delivery.plates[plate].ready = false; };
        REQUIRE(review_all(review) == Next::Stop);
        REQUIRE(delivery.refusals == std::vector<std::pair<ObjectID, Issue>>{{ObjectID(2), Issue::Unsliced}});
        reviewed.push_back(ObjectID(2));
    }
    SECTION("A plate's printer is not the active connection")
    {
        delivery.plates[ObjectID(2)].selected = false;
        REQUIRE(review_all(review) == Next::Stop);
        REQUIRE(delivery.refusals == std::vector<std::pair<ObjectID, Issue>>{{ObjectID(2), Issue::NotSelected}});
        REQUIRE(delivery.submitted == std::vector<ObjectID>{ObjectID(1)});
        reviewed.push_back(ObjectID(2));
    }
    REQUIRE(delivery.activated == reviewed);
    REQUIRE_FALSE(review.begin());
}

TEST_CASE("Each further plate for a used printer asks for an empty bed once", "[PlatePrintBatch]")
{
    FakeDelivery delivery;
    PlatePrintReview review(delivery, deliveries(delivery, {{1, "a"}, {2, "b"}, {3, "a"}, {4, "a"}}), project);
    const bool ready = GENERATE(true, false);
    delivery.ready_again = ready;
    if (ready) {
        REQUIRE(review_all(review) == Next::Finish);
        REQUIRE(delivery.repeats == std::vector<ObjectID>{ObjectID(3), ObjectID(4)});
        REQUIRE(review.submitted() == 4);
    } else {
        REQUIRE(review_all(review) == Next::Stop);
        REQUIRE(delivery.repeats == std::vector<ObjectID>{ObjectID(3)});
        REQUIRE(delivery.submitted == std::vector<ObjectID>{ObjectID(1), ObjectID(2)});
        REQUIRE(delivery.activated.size() == 3);
    }
}

TEST_CASE("The printer a dialog reports sending to needs an empty bed before its next plate", "[PlatePrintBatch]")
{
    FakeDelivery delivery;
    PlatePrintReview review(delivery, deliveries(delivery, {{1, "a"}, {2, "b"}, {3, "c"}, {4, "a"}}), project);
    // Plate 1's dialog sent it to printer b, not the planned a.
    delivery.sent_to[ObjectID(1)] = "b";
    REQUIRE(review_all(review) == Next::Finish);
    // Plate 2 follows a job that reached b; plate 4's planned printer a is still
    // treated as used, so no repeat goes unconfirmed.
    REQUIRE(delivery.repeats == std::vector<ObjectID>{ObjectID(2), ObjectID(4)});
    REQUIRE(review.submitted() == 4);
}

TEST_CASE("A plate's export preparation finishes before another plate is activated", "[PlatePrintBatch]")
{
    FakeDelivery delivery;
    PlatePrintReview review(delivery, deliveries(delivery, {{1, "a"}, {2, "b"}}), project);
    delivery.results[ObjectID(1)] = Submission::Preparing;
    REQUIRE(review_all(review) == Next::Wait);
    REQUIRE_FALSE(review.begin());
    REQUIRE(delivery.activated == std::vector<ObjectID>{ObjectID(1)});
    SECTION("Preparation completes")
    {
        REQUIRE(review.prepared(true) == Next::Review);
        REQUIRE(review_all(review) == Next::Finish);
        REQUIRE(delivery.activated == std::vector<ObjectID>{ObjectID(1), ObjectID(2)});
        REQUIRE(review.submitted() == 2);
    }
    SECTION("Cancel waits for the preparation, then stops the remaining plates")
    {
        REQUIRE_FALSE(review.cancel(true));
        REQUIRE(review.prepared(true) == Next::Stop);
        REQUIRE(review.cancel(true));
        REQUIRE(review.submitted() == 1);
    }
    SECTION("Closing the application does not wait")
    {
        REQUIRE(review.cancel(false));
        REQUIRE(review.prepared(true) == Next::None);
        REQUIRE(review.submitted() == 0);
    }
    SECTION("Preparation fails")
    {
        REQUIRE(review.prepared(false) == Next::Stop);
        REQUIRE(review.submitted() == 0);
    }
    REQUIRE_FALSE(review.begin());
    if (review.submitted() < 2) REQUIRE(delivery.activated == std::vector<ObjectID>{ObjectID(1)});
}
