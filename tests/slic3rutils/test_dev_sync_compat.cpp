#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/DeviceCore/DevSyncCompat.h"

using namespace Slic3r;

namespace {

SyncInputs matching_inputs()
{
    SyncInputs in;
    in.preset_agent_id     = "bbl";
    in.printer_agent_id    = "bbl";
    in.model_advertised    = true;
    in.printer_model_known = true;
    in.preset_model_known  = true;
    in.printer_model_id    = "N2S";
    in.preset_model_id     = "N2S";
    in.printer_extruders   = 1;
    in.preset_extruders    = 1;
    return in;
}

} // namespace

TEST_CASE("A printer matching the preset in agent, model and extruders is compatible", "[DeviceManager]")
{
    const SyncCompatibility c = classify_sync(matching_inputs());
    CHECK(c.compatible());
    CHECK(c == SyncCompatibility{});
}

TEST_CASE("Different agents mismatch; an empty agent id on either side does not", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_agent_id = "moonraker";
    CHECK(classify_sync(in).agent_mismatch);
    CHECK_FALSE(classify_sync(in).compatible());

    in.printer_agent_id = "";
    CHECK_FALSE(classify_sync(in).agent_mismatch);
    in.printer_agent_id = "moonraker";
    in.preset_agent_id  = "";
    CHECK_FALSE(classify_sync(in).agent_mismatch);
}

TEST_CASE("An unadvertised printer model is unidentified, not mismatched", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.model_advertised    = false;
    in.printer_model_known = false;
    in.printer_model_id    = "other";
    const SyncCompatibility c = classify_sync(in);
    CHECK(c.unidentified_model);
    CHECK_FALSE(c.unknown_model);
    CHECK_FALSE(c.model_mismatch);
    CHECK_FALSE(c.compatible());
}

TEST_CASE("An advertised model no profile knows is unknown, not mismatched", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_model_known = false;
    in.printer_model_id    = "other";
    const SyncCompatibility c = classify_sync(in);
    CHECK(c.unknown_model);
    CHECK_FALSE(c.unidentified_model);
    CHECK_FALSE(c.model_mismatch);
    CHECK_FALSE(c.compatible());
}

TEST_CASE("Two known, different models mismatch; an unknown preset model does not", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_model_id = "other";
    CHECK(classify_sync(in).model_mismatch);
    CHECK_FALSE(classify_sync(in).compatible());

    in.preset_model_known = false;
    CHECK_FALSE(classify_sync(in).model_mismatch);
}

TEST_CASE("Different extruder counts mismatch; an unknown count does not", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_extruders = 2;
    CHECK(classify_sync(in).extruder_count_mismatch);
    CHECK_FALSE(classify_sync(in).compatible());

    in.printer_extruders = 0;
    CHECK_FALSE(classify_sync(in).extruder_count_mismatch);
    in.printer_extruders = 2;
    in.preset_extruders  = 0;
    CHECK_FALSE(classify_sync(in).extruder_count_mismatch);
}

TEST_CASE("Several differences are each reported", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_agent_id  = "moonraker";
    in.printer_extruders = 2;
    const SyncCompatibility c = classify_sync(in);
    CHECK(c.agent_mismatch);
    CHECK(c.extruder_count_mismatch);
    CHECK_FALSE(c.unidentified_model);
    CHECK_FALSE(c.unknown_model);
    CHECK_FALSE(c.model_mismatch);
    CHECK_FALSE(c.compatible());
}

TEST_CASE("Sync inputs compare equal only when every field matches", "[DeviceManager]")
{
    const SyncInputs base = matching_inputs();
    CHECK(base == matching_inputs());

    auto differs = [&](auto change) {
        SyncInputs in = matching_inputs();
        change(in);
        return !(in == base);
    };
    CHECK(differs([](SyncInputs& in) { in.preset_agent_id = "x"; }));
    CHECK(differs([](SyncInputs& in) { in.printer_agent_id = "x"; }));
    CHECK(differs([](SyncInputs& in) { in.model_advertised = false; }));
    CHECK(differs([](SyncInputs& in) { in.printer_model_known = false; }));
    CHECK(differs([](SyncInputs& in) { in.preset_model_known = false; }));
    CHECK(differs([](SyncInputs& in) { in.printer_model_id = "x"; }));
    CHECK(differs([](SyncInputs& in) { in.preset_model_id = "x"; }));
    CHECK(differs([](SyncInputs& in) { in.printer_extruders = 2; }));
    CHECK(differs([](SyncInputs& in) { in.preset_extruders = 2; }));
}
