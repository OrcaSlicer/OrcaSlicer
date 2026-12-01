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

    bool operator==(const SyncCompatibility& o) const
    {
        return agent_mismatch == o.agent_mismatch && unidentified_model == o.unidentified_model &&
               unknown_model == o.unknown_model && model_mismatch == o.model_mismatch &&
               extruder_count_mismatch == o.extruder_count_mismatch;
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

} // namespace Slic3r
