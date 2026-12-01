#include <catch2/catch_test_macros.hpp>

#include <string>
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

} // namespace

TEST_CASE("A printer of the preset's model keeps the best-effort sync", "[DeviceManager]")
{
    CHECK(plan_sync_switch(SyncCompatibility{}, true, "BL-P001", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
}

TEST_CASE("A printer that differs only in its agent keeps the best-effort sync", "[DeviceManager]")
{
    SyncCompatibility c;
    c.agent_mismatch = true;
    CHECK(plan_sync_switch(c, true, "BL-P001", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
}

TEST_CASE("A printer that reports no model keeps the best-effort sync", "[DeviceManager]")
{
    SyncCompatibility c;
    c.unidentified_model = true;
    CHECK(plan_sync_switch(c, true, "", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
}

TEST_CASE("A model no installed profile knows and no vendor offers keeps the best-effort sync", "[DeviceManager]")
{
    SyncCompatibility c;
    c.unknown_model = true;
    CHECK(plan_sync_switch(c, true, "N7", 0.4f, offers_with_n2s({})) == SyncSwitch{});
}

TEST_CASE("A preset whose model is unknown keeps the best-effort sync for a model no installed profile knows", "[DeviceManager]")
{
    SyncCompatibility c;
    c.unknown_model = true;
    CHECK(plan_sync_switch(c, false, "N2S", 0.4f, offers_with_n2s({})) == SyncSwitch{});
}

TEST_CASE("A different model installed with the printer's nozzle switches to that preset", "[DeviceManager]")
{
    CHECK(plan_sync_switch(model_mismatch(), true, "N2S", 0.6f, offers_with_n2s({"0.4", "0.6"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.6"));
    // The model is found by its profile model id too.
    CHECK(plan_sync_switch(model_mismatch(), true, "Bambu Lab A1", 0.6f, offers_with_n2s({"0.4", "0.6"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.6"));
}

TEST_CASE("A different model installed without the printer's nozzle switches to its default nozzle", "[DeviceManager]")
{
    CHECK(plan_sync_switch(model_mismatch(), true, "N2S", 0.8f, offers_with_n2s({"0.2", "0.4"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.4"));
    // The default variant is not installed either: the first installed one.
    CHECK(plan_sync_switch(model_mismatch(), true, "N2S", 0.8f, offers_with_n2s({"0.6", "0.2"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.6"));
    // No nozzle reported: the default.
    CHECK(plan_sync_switch(model_mismatch(), true, "N2S", 0.f, offers_with_n2s({"0.6", "0.4"})) ==
          plan(SyncAction::Switch, "BBL", "Bambu Lab A1", "0.4"));
}

TEST_CASE("A different model that is not installed is installed with the printer's nozzle", "[DeviceManager]")
{
    CHECK(plan_sync_switch(model_mismatch(), true, "N2S", 0.2f, offers_with_n2s({})) ==
          plan(SyncAction::Install, "BBL", "Bambu Lab A1", "0.2"));
    // A model of a vendor no installed profile has is unknown to the classification, but a vendor offers it.
    SyncCompatibility c;
    c.unknown_model = true;
    c.agent_mismatch = true;
    CHECK(plan_sync_switch(c, true, "N2S", 0.f, offers_with_n2s({})) == plan(SyncAction::Install, "BBL", "Bambu Lab A1", "0.4"));
    // A nozzle the model does not offer: the default.
    CHECK(plan_sync_switch(model_mismatch(), true, "N2S", 1.0f, offers_with_n2s({})) ==
          plan(SyncAction::Install, "BBL", "Bambu Lab A1", "0.4"));
}

TEST_CASE("A vendor with the model installed wins over one without", "[DeviceManager]")
{
    std::vector<SyncModelOffer> offers = offers_with_n2s({});
    offers.push_back(offer("Clone", "Clone A1", "N2S", {"0.4"}, {"0.4"}));
    CHECK(plan_sync_switch(model_mismatch(), true, "N2S", 0.4f, offers) == plan(SyncAction::Switch, "Clone", "Clone A1", "0.4"));
}

TEST_CASE("A different model no vendor offers keeps the best-effort sync", "[DeviceManager]")
{
    CHECK(plan_sync_switch(model_mismatch(), true, "C13", 0.4f, offers_with_n2s({"0.4"})) == SyncSwitch{});
    // A model offered with no nozzle variant cannot be installed or selected.
    CHECK(plan_sync_switch(model_mismatch(), true, "X", 0.4f, {offer("V", "M", "X", {}, {})}) == SyncSwitch{});
}
