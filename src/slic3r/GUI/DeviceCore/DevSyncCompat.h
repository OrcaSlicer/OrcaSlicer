#pragma once

#include <string>

#include "DevAgentOrder.h"

namespace Slic3r {

// What the connected printer and the printer preset each say about themselves.
struct SyncInputs
{
    std::string preset_agent_id, printer_agent_id;
    bool        model_advertised    = false; // the printer reports its model
    bool        printer_model_known = false; // advertised and an installed profile knows it
    bool        preset_model_known  = false; // an installed profile knows the preset's model
    std::string printer_model_id, preset_model_id;
    int         printer_extruders = 0, preset_extruders = 0; // 0 = unknown, never a mismatch

    bool operator==(const SyncInputs& o) const
    {
        return preset_agent_id == o.preset_agent_id && printer_agent_id == o.printer_agent_id &&
               model_advertised == o.model_advertised && printer_model_known == o.printer_model_known &&
               preset_model_known == o.preset_model_known && printer_model_id == o.printer_model_id &&
               preset_model_id == o.preset_model_id && printer_extruders == o.printer_extruders &&
               preset_extruders == o.preset_extruders;
    }
};

// How the printer differs from the preset. Unidentified and unknown models are not mismatches.
struct SyncCompatibility
{
    bool agent_mismatch          = false;
    bool unidentified_model      = false; // the printer does not report its model
    bool unknown_model           = false; // advertised, but no installed profile knows it
    bool model_mismatch          = false; // both models known and different
    bool extruder_count_mismatch = false; // both counts known and different

    bool compatible() const
    {
        return !agent_mismatch && !unidentified_model && !unknown_model && !model_mismatch && !extruder_count_mismatch;
    }
};

inline SyncCompatibility classify_sync(const SyncInputs& in)
{
    SyncCompatibility c;
    c.agent_mismatch     = printer_agent_mismatch(in.preset_agent_id, in.printer_agent_id);
    c.unidentified_model = !in.model_advertised;
    c.unknown_model      = in.model_advertised && !in.printer_model_known;
    c.model_mismatch     = in.printer_model_known && in.preset_model_known && in.printer_model_id != in.preset_model_id;
    c.extruder_count_mismatch = in.printer_extruders > 0 && in.preset_extruders > 0 && in.printer_extruders != in.preset_extruders;
    return c;
}

// What Print and Send do with a connected printer while the use_printer_agents setting is on.
enum class PrintGate {
    Allow,           // the printer matches the preset
    Warn,            // a difference that does not block: warn, then print
    Waiting,         // no model reported yet, while a saved one waits to be confirmed: wait for the report
    BlockWithSwitch, // blocked, and a switch to the printer's own preset is planned
    Block            // blocked, and no switch is planned
};

// Whether Print and Send are blocked: a known model other than the preset's that the app does not treat as compatible
// with it (`compatible_model`: listed in its compatible_machine), or a model that is not reported or that no profile
// knows from a printer of another agent than the preset's. Through the preset's own agent such a printer is printed
// to, as a Klipper printer that reports no model is under its own Klipper preset.
inline bool print_blocked(const SyncCompatibility& c, bool compatible_model = false)
{
    return (c.model_mismatch && !compatible_model) || ((c.unidentified_model || c.unknown_model) && c.agent_mismatch);
}

// `switch_planned`: a switch to, or install of, the printer's own preset is planned (plan_sync_switch()), which an
// unidentified model never has. `model_pending`: the printer holds a model it has not reported yet, such as a saved one,
// and is still within the wait for it. `compatible_model`: as for print_blocked().
inline PrintGate print_gate(const SyncCompatibility& c, bool switch_planned, bool model_pending = false, bool compatible_model = false)
{
    if (!print_blocked(c, compatible_model))
        return c.compatible() ? PrintGate::Allow : PrintGate::Warn;
    if (c.unidentified_model)
        return model_pending ? PrintGate::Waiting : PrintGate::Block;
    return switch_planned ? PrintGate::BlockWithSwitch : PrintGate::Block;
}

} // namespace Slic3r
