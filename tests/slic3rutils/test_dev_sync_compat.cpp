#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "slic3r/GUI/DeviceCore/DevSyncCompat.h"

#include <string>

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

TEST_CASE("A printer matching the preset is printed to", "[DeviceManager]")
{
    CHECK(print_gate(classify_sync(matching_inputs()), false) == PrintGate::Allow);
    CHECK(print_gate(SyncCompatibility{}, true) == PrintGate::Allow);
}

TEST_CASE("A printer of the preset's model through another agent warns and prints", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_agent_id = "moonraker";
    CHECK(print_gate(classify_sync(in), false) == PrintGate::Warn);
    CHECK(print_gate(classify_sync(in), true) == PrintGate::Warn);

    // An extruder count that differs is no model difference either.
    in.printer_extruders = 2;
    CHECK(print_gate(classify_sync(in), false) == PrintGate::Warn);
}

TEST_CASE("A printer of another known model blocks, offering a switch where one is planned", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_model_id = "other";
    CHECK(print_gate(classify_sync(in), true) == PrintGate::BlockWithSwitch);
    CHECK(print_gate(classify_sync(in), false) == PrintGate::Block);

    // The agent differing too changes nothing.
    in.printer_agent_id = "moonraker";
    CHECK(print_gate(classify_sync(in), true) == PrintGate::BlockWithSwitch);
}

namespace {

// A printer reporting no model (`advertised` false) or one no profile knows, through `agent`.
SyncInputs unidentified_or_unknown(bool advertised, const std::string& agent)
{
    SyncInputs in          = matching_inputs();
    in.printer_agent_id    = agent;
    in.model_advertised    = advertised;
    in.printer_model_known = false;
    in.printer_model_id    = advertised ? "other" : "";
    return in;
}

} // namespace

TEST_CASE("A printer of an unknown model through another agent blocks, offering a switch where one is planned", "[DeviceManager]")
{
    const SyncCompatibility c = classify_sync(unidentified_or_unknown(true, "moonraker"));
    CHECK(print_gate(c, true) == PrintGate::BlockWithSwitch);
    CHECK(print_gate(c, false) == PrintGate::Block);
}

TEST_CASE("A printer reporting no model through another agent blocks with no switch", "[DeviceManager]")
{
    const SyncCompatibility c = classify_sync(unidentified_or_unknown(false, "moonraker"));
    CHECK(print_gate(c, false) == PrintGate::Block);
    // No model to switch to, whatever the caller planned.
    CHECK(print_gate(c, true) == PrintGate::Block);
}

TEST_CASE("A printer reporting no model, or one no profile knows, through the preset's agent warns and prints", "[DeviceManager]")
{
    // As a Klipper printer that reports no model under its own Klipper preset.
    const bool advertised = GENERATE(false, true);
    CAPTURE(advertised);
    const SyncCompatibility c = classify_sync(unidentified_or_unknown(advertised, "bbl"));
    CHECK_FALSE(print_blocked(c));
    CHECK(print_gate(c, false) == PrintGate::Warn);
    CHECK(print_gate(c, true, true) == PrintGate::Warn);
}

TEST_CASE("A printer of a model listed as compatible with the preset's warns and prints", "[DeviceManager]")
{
    SyncInputs in = matching_inputs();
    in.printer_model_id = "other";
    const SyncCompatibility c = classify_sync(in);
    CHECK_FALSE(print_blocked(c, true));
    CHECK(print_gate(c, true, false, true) == PrintGate::Warn);
    CHECK(print_gate(c, false, false, true) == PrintGate::Warn);
    // Not listed: blocked.
    CHECK(print_gate(c, false, false, false) == PrintGate::Block);
}

TEST_CASE("Only a model difference blocks a print, and an unreported or unknown one only through another agent", "[DeviceManager]")
{
    SyncCompatibility c;
    CHECK_FALSE(print_blocked(c));
    c.agent_mismatch          = true;
    c.extruder_count_mismatch = true;
    CHECK_FALSE(print_blocked(c));

    SyncCompatibility mismatch;
    mismatch.model_mismatch = true;
    CHECK(print_blocked(mismatch));
    CHECK_FALSE(print_blocked(mismatch, true));

    for (bool SyncCompatibility::*field : {&SyncCompatibility::unidentified_model, &SyncCompatibility::unknown_model}) {
        SyncCompatibility m;
        m.*field = true;
        CHECK_FALSE(print_blocked(m));
        m.agent_mismatch = true;
        CHECK(print_blocked(m));
    }
}

TEST_CASE("A printer through another agent that has not reported a model it holds is waited for, not blocked as a mismatch", "[DeviceManager]")
{
    const SyncCompatibility c = classify_sync(unidentified_or_unknown(false, "moonraker"));
    CHECK(print_gate(c, false, true) == PrintGate::Waiting);
    CHECK(print_gate(c, true, true) == PrintGate::Waiting);
    // Once the wait is over, the usual rule.
    CHECK(print_gate(c, false, false) == PrintGate::Block);

    // Only an unidentified model is waited for.
    SyncInputs other = matching_inputs();
    other.printer_model_id = "other";
    CHECK(print_gate(classify_sync(other), false, true) == PrintGate::Block);
    CHECK(print_gate(classify_sync(matching_inputs()), false, true) == PrintGate::Allow);
}
