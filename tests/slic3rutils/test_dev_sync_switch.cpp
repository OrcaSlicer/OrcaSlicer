#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

#include "slic3r/GUI/DeviceCore/DevSyncCompat.h"
#include "slic3r/GUI/DeviceCore/DevSyncSwitch.h"

using namespace Slic3r;

namespace {

SyncCompatibility model_mismatch()
{
    SyncCompatibility c;
    c.model_mismatch = true;
    return c;
}

SyncModelOffer offer(const std::string& vendor, const std::string& model, const std::string& model_id,
                     std::vector<std::string> nozzles, std::vector<std::string> installed)
{
    return SyncModelOffer{vendor, model, model_id, std::move(nozzles), std::move(installed)};
}

// The preset's own model, installed, and the printer's, offered by a vendor with no installed nozzle.
std::vector<SyncModelOffer> offers_with_n2s(std::vector<std::string> n2s_installed)
{
    return {offer("BBL", "Bambu Lab X1 Carbon", "BL-P001", {"0.4", "0.2", "0.6", "0.8"}, {"0.4"}),
            offer("BBL", "Bambu Lab A1", "N2S", {"0.4", "0.2", "0.6", "0.8"}, std::move(n2s_installed))};
}

SyncSwitch plan(SyncAction action, const std::string& vendor, const std::string& model, const std::string& nozzle)
{
    SyncSwitch s;
    s.action = action;
    s.vendor = vendor;
    s.model  = model;
    s.nozzle = nozzle;
    return s;
}

// The plan with the app's default nozzle, 0.4, for a printer that reports `name` as its own, against a preset for the
// X1 Carbon (BL-P001).
SyncSwitch plan_for(const SyncCompatibility& compat, bool preset_model_known, const std::string& id, float diameter,
                    const std::vector<SyncModelOffer>& offers, const std::string& name = {})
{
    return plan_sync_switch(compat, preset_model_known, "BL-P001", id, name, diameter, "0.4", offers);
}

} // namespace

TEST_CASE("A printer of the preset's model keeps the best-effort sync", "[DeviceManager]")
{
    CHECK(plan_for(SyncCompatibility{}, true, "BL-P001", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
}

TEST_CASE("A printer that differs only in its agent keeps the best-effort sync", "[DeviceManager]")
{
    SyncCompatibility c;
    c.agent_mismatch = true;
    CHECK(plan_for(c, true, "BL-P001", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
}

TEST_CASE("A printer that reports no model keeps the best-effort sync", "[DeviceManager]")
{
    SyncCompatibility c;
    c.unidentified_model = true;
    CHECK(plan_for(c, true, "", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
}

TEST_CASE("A model no installed profile knows and no vendor offers keeps the best-effort sync", "[DeviceManager]")
{
    SyncCompatibility c;
    c.unknown_model = true;
    CHECK(plan_for(c, true, "N7", 0.4f, offers_with_n2s({})) == SyncSwitch{});
}

TEST_CASE("A preset whose model is unknown keeps the best-effort sync for a model no installed profile knows", "[DeviceManager]")
{
    SyncCompatibility c;
    c.unknown_model = true;
    CHECK(plan_for(c, false, "N2S", 0.4f, offers_with_n2s({})) == SyncSwitch{});
}

TEST_CASE("A report that resolves to the preset's own model plans no switch", "[DeviceManager]")
{
    // A stale or unresolved report must never ask to switch from the X1 Carbon to the X1 Carbon.
    SyncCompatibility c;
    c.unknown_model = true;
    CHECK(plan_for(c, true, "BL-P001", 0.4f, offers_with_n2s({})) == SyncSwitch{});
    CHECK(plan_for(c, true, "Bambu Lab X1 Carbon", 0.4f, offers_with_n2s({})) == SyncSwitch{});
    // The preset's model is matched by its profile model id too.
    CHECK(plan_sync_switch(c, true, "Bambu Lab X1 Carbon", "BL-P001", "", 0.4f, "0.4", offers_with_n2s({})) == SyncSwitch{});
}

TEST_CASE("A different model installed with the printer's nozzle switches to that preset", "[DeviceManager]")
{
    CHECK(plan_for(model_mismatch(), true, "N2S", 0.6f, offers_with_n2s({"0.4", "0.6"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.6"));
    // The model is found by its profile model id too.
    CHECK(plan_for(model_mismatch(), true, "Bambu Lab A1", 0.6f, offers_with_n2s({"0.4", "0.6"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.6"));
}

TEST_CASE("A different model installed without the printer's nozzle switches to its default nozzle", "[DeviceManager]")
{
    CHECK(plan_for(model_mismatch(), true, "N2S", 0.8f, offers_with_n2s({"0.2", "0.4"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.4"));
    // The default variant is not installed either: the first installed one.
    CHECK(plan_for(model_mismatch(), true, "N2S", 0.8f, offers_with_n2s({"0.6", "0.2"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.6"));
    // No nozzle reported: the default.
    CHECK(plan_for(model_mismatch(), true, "N2S", 0.f, offers_with_n2s({"0.6", "0.4"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.4"));
}

TEST_CASE("A different model that is not installed is installed with the printer's nozzle", "[DeviceManager]")
{
    CHECK(plan_for(model_mismatch(), true, "N2S", 0.2f, offers_with_n2s({})) ==
          plan(SyncAction::Install, "BBL", "Bambu Lab A1", "0.2"));
    // A model of a vendor no installed profile has is unknown to the classification, but a vendor offers it.
    SyncCompatibility c;
    c.unknown_model = true;
    c.agent_mismatch = true;
    CHECK(plan_for(c, true, "N2S", 0.f, offers_with_n2s({})) == plan(SyncAction::Install, "BBL", "Bambu Lab A1", "0.4"));
    // A nozzle the model does not offer: the default.
    CHECK(plan_for(model_mismatch(), true, "N2S", 1.0f, offers_with_n2s({})) ==
          plan(SyncAction::Install, "BBL", "Bambu Lab A1", "0.4"));
}

TEST_CASE("A vendor with the model installed wins over one without", "[DeviceManager]")
{
    std::vector<SyncModelOffer> offers = offers_with_n2s({});
    offers.push_back(offer("Clone", "Clone A1", "N2S", {"0.4"}, {"0.4"}));
    CHECK(plan_for(model_mismatch(), true, "N2S", 0.4f, offers) == plan(SyncAction::Switch, "Clone", "Clone A1", "0.4"));
}

TEST_CASE("A different model no vendor offers with a nozzle gets no switch plan", "[DeviceManager]")
{
    CHECK(plan_for(model_mismatch(), true, "C13", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
    // A model offered with no nozzle variant cannot be installed or selected.
    CHECK(plan_for(model_mismatch(), true, "X", 0.4f, {offer("V", "M", "X", {}, {})}) == SyncSwitch{});
}

TEST_CASE("The default nozzle is 0.4 where the model offers it, not the first listed", "[DeviceManager]")
{
    const std::vector<SyncModelOffer> h2s = {offer("BBL", "Bambu Lab H2S", "O1S", {"0.2", "0.4", "0.6", "0.8"}, {})};
    CHECK(plan_for(model_mismatch(), true, "O1S", 0.f, h2s) == plan(SyncAction::Install, "BBL", "Bambu Lab H2S", "0.4"));
    const std::vector<SyncModelOffer> h2s_installed = {offer("BBL", "Bambu Lab H2S", "O1S", {"0.2", "0.4", "0.6"}, {"0.2", "0.4"})};
    CHECK(plan_for(model_mismatch(), true, "O1S", 0.f, h2s_installed) == plan(SyncAction::Switch, "BBL", "Bambu Lab H2S", "0.4"));
    // A model without 0.4: its first.
    const std::vector<SyncModelOffer> fine = {offer("V", "Fine", "F1", {"0.25", "0.6"}, {})};
    CHECK(plan_for(model_mismatch(), true, "F1", 0.f, fine) == plan(SyncAction::Install, "V", "Fine", "0.25"));
}

TEST_CASE("Of two models sharing an id, the one the printer names wins, else the first listed", "[DeviceManager]")
{
    const std::vector<SyncModelOffer> shared = {offer("Snapmaker", "Snapmaker Artisan", "797581801", {"0.4"}, {}),
                                                offer("Snapmaker", "Snapmaker U1", "797581801", {"0.4"}, {})};
    CHECK(plan_for(model_mismatch(), true, "797581801", 0.4f, shared, "snapmaker u1") ==
          plan(SyncAction::Install, "Snapmaker", "Snapmaker U1", "0.4"));
    CHECK(plan_for(model_mismatch(), true, "797581801", 0.4f, shared) == plan(SyncAction::Install, "Snapmaker", "Snapmaker Artisan", "0.4"));
    CHECK(plan_for(model_mismatch(), true, "797581801", 0.4f, shared, "Something else") ==
          plan(SyncAction::Install, "Snapmaker", "Snapmaker Artisan", "0.4"));
}

TEST_CASE("A sync stops for a printer of another agent whose model cannot be found", "[DeviceManager]")
{
    // No model reported, as a Qidi printer through its own agent under a Bambu preset.
    SyncCompatibility unidentified;
    unidentified.unidentified_model = true;
    unidentified.agent_mismatch     = true;
    CHECK(sync_model_unfound(unidentified, false));
    CHECK(sync_model_unfound(unidentified, true));

    // A model no profile knows, with no switch or install planned; one planned switches instead.
    SyncCompatibility unknown;
    unknown.unknown_model  = true;
    unknown.agent_mismatch = true;
    CHECK(sync_model_unfound(unknown, false));
    CHECK_FALSE(sync_model_unfound(unknown, true));
}

TEST_CASE("A sync keeps the best-effort question for a model that cannot be found through the preset's own agent", "[DeviceManager]")
{
    // As a Klipper printer that reports no model under its own Moonraker preset.
    for (bool SyncCompatibility::*field : {&SyncCompatibility::unidentified_model, &SyncCompatibility::unknown_model}) {
        SyncCompatibility c;
        c.*field = true;
        CHECK_FALSE(sync_model_unfound(c, false));
        c.extruder_count_mismatch = true;
        CHECK_FALSE(sync_model_unfound(c, false));
    }
}

TEST_CASE("A sync keeps the best-effort question for an agent-only or extruder-count-only difference", "[DeviceManager]")
{
    SyncCompatibility agent;
    agent.agent_mismatch = true;
    CHECK_FALSE(sync_model_unfound(agent, false));
    SyncCompatibility extruders;
    extruders.extruder_count_mismatch = true;
    CHECK_FALSE(sync_model_unfound(extruders, false));
    CHECK_FALSE(sync_model_unfound(model_mismatch(), false));
}

TEST_CASE("A sync stops where Print and Send block a model that cannot be found", "[DeviceManager]")
{
    // The same agent rule as print_blocked(): stopped exactly where an unreported or unknown model blocks a print.
    for (bool agent_mismatch : {false, true})
        for (bool SyncCompatibility::*field : {&SyncCompatibility::unidentified_model, &SyncCompatibility::unknown_model}) {
            SyncCompatibility c;
            c.*field         = true;
            c.agent_mismatch = agent_mismatch;
            CHECK(sync_model_unfound(c, false) == print_blocked(c));
        }
}
