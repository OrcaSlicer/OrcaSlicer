#include "libslic3r/ProductionPlanning.hpp"
#include "libslic3r/ProductionLedger.hpp"
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

TEST_CASE("Production keeps a first job on every compatible printer it starts", "[ProductionPlanning]")
{
    ProductionPrinterLoad first{1, false}, idle, busy{0, true};
    CHECK(idle.can_start_now());
    CHECK_FALSE(first.can_start_now());
    CHECK_FALSE(busy.can_start_now());
    CHECK(idle.queued_stages() < first.queued_stages());
    CHECK(idle.queued_stages() < busy.queued_stages());
    ++idle.jobs;
    ++busy.jobs;
    CHECK_FALSE(idle.can_give_up_job());
    CHECK_FALSE(busy.can_give_up_job());
    ++first.jobs;
    CHECK(first.can_give_up_job());
}

TEST_CASE("Production jobs reuse cleared beds before adding a plate", "[ProductionPlanning]")
{
    // Plate 0 still holds an unmatched pink part. Its purple parts may move,
    // but a purple job must never take ownership of plate 0 or its palette.
    const std::vector<std::vector<int>> sources{{0}, {2, 2}, {3}, {0}};
    const std::vector<int> expected{1, 2, 3, -1};
    CHECK(production_job_plates(sources, {{0, 3}, {1, 0}, {2, 2}, {3, 1}}) == expected);
}

TEST_CASE("Filament matching follows spools after they change slots", "[ProductionPlanning]")
{
    const std::vector<ProductionMaterial> wanted{{1, "PLA", "#FF0000"}, {2, "PETG", "#0000FF"}};
    std::vector<LoadedFilament> loaded{{"A1", "PETG", "0000FFFF"}, {"A2", "PLA", "FF0000FF"}};
    auto match = match_production_filaments(wanted, loaded);
    REQUIRE(match);
    CHECK(match->at(0).slot == "A2");
    CHECK(match->at(1).slot == "A1");
    std::swap(loaded[0].slot, loaded[1].slot);
    match = match_production_filaments(wanted, loaded);
    REQUIRE(match);
    CHECK(match->at(0).slot == "A1");
    CHECK(match->at(1).slot == "A2");
}

TEST_CASE("Nearby colors require approval for the same material and colors", "[ProductionPlanning]")
{
    const std::vector<ProductionMaterial> wanted{{1, "PLA", "#FF0000"}};
    const std::vector<LoadedFilament> loaded{{"A1", "PLA", "#F00000"}};
    CHECK_FALSE(match_production_filaments(wanted, loaded));
    auto proposal = match_production_filaments(wanted, loaded, {}, true);
    REQUIRE(proposal);
    CHECK_FALSE(proposal->front().approved);
    CHECK(proposal->front().distance > 0.);
    CHECK(match_production_filaments(wanted, loaded, {{"PLA", "#FF0000", "#F00000"}}));
    CHECK_FALSE(match_production_filaments(wanted, loaded, {{"PETG", "#FF0000", "#F00000"}}));
    CHECK_FALSE(match_production_filaments(wanted, {{"A1", "PLA", "#E00000"}}, {{"PLA", "#FF0000", "#F00000"}}));
}

TEST_CASE("Unknown or incompatible filament is never a loaded color match", "[ProductionPlanning]")
{
    const std::vector<ProductionMaterial> wanted{{1, "PLA", "#FFFFFF"}};
    for (const std::string color : {"", "white", "#FFF", "00000000", "FFFFFF00", "FFFFFFFA", "GGFFFFFF"})
        CHECK_FALSE(match_production_filaments(wanted, {{"A1", "PLA", color}}, {}, true));
    CHECK_FALSE(match_production_filaments(wanted, {{"A1", "PETG", "#FFFFFF"}}, {}, true));
    CHECK_FALSE(match_production_filaments(wanted, {{"A1", "PLA-CF", "#FFFFFF"}}, {}, true));
    CHECK_FALSE(match_production_filaments(wanted, {{"A1", "", "#FFFFFF"}}, {}, true));
    CHECK_FALSE(match_production_filaments(wanted, {{"A1", "PLA", "#000000"}}, {}, true));
}

TEST_CASE("A selected loaded shade applies only to its requested material and color", "[ProductionPlanning]")
{
    const std::vector<ProductionMaterial> purple{{1, "PETG", "#5E43B7"}};
    const std::vector<ProductionMaterial> pink{{1, "PETG", "#F55A74"}};
    const std::vector<LoadedFilament> loaded{{"A1", "PETG", "#A03CF7"}};
    const std::set<ProductionColorApproval> approved{{"PETG", "#5E43B7", "#A03CF7"}};
    CHECK_FALSE(match_production_filaments(purple, loaded));
    CHECK_FALSE(match_production_filaments(purple, loaded, {}, true));
    CHECK(match_production_filaments(purple, loaded, approved));
    CHECK_FALSE(match_production_filaments(pink, loaded, approved));
    CHECK_FALSE(match_production_filaments(purple, {{"A1", "PLA", "#A03CF7"}}, approved));
}

TEST_CASE("One loaded slot cannot silently replace two project filaments", "[ProductionPlanning]")
{
    const std::vector<ProductionMaterial> wanted{{1, "PLA", "#FF0000"}, {2, "PLA", "#FF0000"}};
    CHECK_FALSE(match_production_filaments(wanted, {{"A1", "PLA", "#FF0000"}}));
    CHECK_FALSE(match_production_filaments(wanted, {{"A1", "PLA", "#FF0000"}, {"A1", "PLA", "#FF0000"}}));
    CHECK(match_production_filaments(wanted, {{"A1", "PLA", "#FF0000"}, {"A2", "PLA", "#FF0000"}}));
}

TEST_CASE("Whole palette matching preserves exact matches even when the first slot is similar", "[ProductionPlanning]")
{
    const std::vector<ProductionMaterial> wanted{{1, "PLA", "#F00000"}, {2, "PLA", "#FF0000"}};
    auto match = match_production_filaments(wanted, {{"A1", "PLA", "#FF0000"}, {"A2", "PLA", "#F00000"}}, {}, true);
    REQUIRE(match);
    CHECK(match->at(0).slot == "A2");
    CHECK(match->at(1).slot == "A1");
    CHECK(match->at(0).approved);
    CHECK(match->at(1).approved);
}

TEST_CASE("Outstanding attempts stay out of replacement planning until reviewed", "[ProductionPlanning]")
{
    ProductionLedger ledger;
    ledger.project_id = "test-project";
    ledger.parts = {{"wheel", "Wheel", 4}, {"pin", "Pin", 2}};
    ledger.runs.push_back({"first", "Plate", "Printer", "today", "manual", "printing",
                          {{"wheel", 3, 0}, {"pin", 1, 0}}});
    CHECK(ledger.remaining("wheel") == 1);
    CHECK(ledger.outstanding("wheel") == 3);
    CHECK(ledger.accepted("wheel") == 0);
    ledger.review("first", {{"wheel", 2}, {"pin", 1}}, "later");
    CHECK(ledger.remaining("wheel") == 2);
    CHECK(ledger.remaining("pin") == 1);
    CHECK(ledger.outstanding("wheel") == 0);
    ledger.review("first", {{"wheel", 1}, {"pin", 1}}, "correction");
    const auto restored = ProductionLedger::deserialize(ledger.serialize());
    CHECK(restored.remaining("wheel") == 3);
    CHECK(restored.remaining("pin") == 1);
    CHECK(restored.runs.front().reviews.size() == 2);
    CHECK(restored.runs.front().reviews.front().parts.front().accepted == 2);
}

TEST_CASE("Invalid result corrections leave all previous progress intact", "[ProductionPlanning]")
{
    ProductionLedger ledger;
    ledger.project_id = "test-project";
    ledger.parts = {{"wheel", "Wheel", 1}, {"pin", "Pin", 1}};
    ledger.runs.push_back({"run", "Plate", "Printer", "today", "manual", "printing",
                          {{"wheel", 1, 0}, {"pin", 1, 0}}});
    ledger.review("run", {{"wheel", 1}, {"pin", 1}}, "accepted");
    const auto before = ledger.serialize();
    CHECK_THROWS(ledger.review("run", {{"wheel", 0}}, "incomplete"));
    CHECK_THROWS(ledger.review("run", {{"wheel", -1}, {"pin", 1}}, "negative"));
    CHECK_THROWS(ledger.review("run", {{"wheel", 2}, {"pin", 1}}, "too many"));
    CHECK_THROWS(ledger.review("missing", {{"wheel", 0}, {"pin", 0}}, "wrong run"));
    CHECK(ledger.serialize() == before);
}
