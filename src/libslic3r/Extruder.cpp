#include "Extruder.hpp"
#include "Exception.hpp"
#include "GCodeWriter.hpp"
#include "PrintConfig.hpp"
#include <vector>
#include "libslic3r.h"
#include <cassert>
#include <algorithm>
#include <cmath>
#include "Config.hpp"
#include "I18N.hpp"

namespace Slic3r {

std::vector<double> Extruder::m_share_E = std::vector<double>(MAXIMUM_EXTRUDER_NUMBER, 0);
std::vector<double> Extruder::m_share_retracted = std::vector<double>(MAXIMUM_EXTRUDER_NUMBER, 0);

Extruder::Extruder(unsigned int id, GCodeConfig *config, bool share_extruder) :
    m_id(id),
    m_config(config),
    m_share_extruder(share_extruder)
{
    reset();

    m_config_index = int(m_id);
    // cache values that are going to be called often
    m_e_per_mm3 = this->filament_flow_ratio();
    m_e_per_mm3 /= this->filament_crossection();
}

void Extruder::set_config_index(int idx)
{
    m_config_index = idx < 0 ? int(m_id) : idx;
    // keep the cached flow term reading the same column as the getters
    m_e_per_mm3 = this->filament_flow_ratio();
    m_e_per_mm3 /= this->filament_crossection();
}

unsigned int Extruder::extruder_id() const
{
    assert(m_config);
    if (m_id < m_config->filament_map.size()) {
        const int mapped_extruder = m_config->filament_map.get_at(m_id);
        if (mapped_extruder <= 0)
            return 0;
        if (mapped_extruder > int(MAXIMUM_EXTRUDER_NUMBER))
            throw Slic3r::RuntimeError("Filament map references an unsupported physical extruder.");
        return unsigned(mapped_extruder - 1);
    }
    return 0;
}

// The retraction state of a filament belongs to the hotend holding it. On single-extruder
// multi-nozzle machines (handle_hotend_as_extruder, H3C) filament_map is all 1, so extruder_id()
// would collapse every rack hotend onto one slot and a filament would deretract whatever the
// previously printed one retracted. Index by hotend there instead; filaments sharing a hotend
// still share the slot, which is what happens physically. Ported from BambuStudio.
unsigned int Extruder::retracted_slot_id() const
{
    assert(m_config);
    if (m_config->handle_hotend_as_extruder.value && m_id < m_config->filament_nozzle_map.size()) {
        // filament_nozzle_map is a 0-based index into the nozzle list.
        const int nozzle_idx = m_config->filament_nozzle_map.get_at(m_id);
        if (nozzle_idx >= 0)
            return unsigned(nozzle_idx);
    }
    return extruder_id();
}

// filament_nozzle_map is refreshed per layer and may address more hotends than the initial slot
// count, so grow on demand instead of assuming a fixed size.
double &Extruder::share_retracted(unsigned int slot)
{
    if (slot >= m_share_retracted.size())
        m_share_retracted.resize(slot + 1, 0.);
    return m_share_retracted[slot];
}

double Extruder::extrude(double dE)
{
    // BBS
    if (m_share_extruder) {
        if (m_config->use_relative_e_distances)
            m_share_E[extruder_id()] = 0.;
        m_share_E[extruder_id()] += dE;
        m_absolute_E += dE;
        if (dE < 0.)
            share_retracted(retracted_slot_id()) -= dE;
    } else {
        // in case of relative E distances we always reset to 0 before any output
        if (m_config->use_relative_e_distances)
            m_E = 0.;
        m_E          += dE;
        m_absolute_E += dE;
        if (dE < 0.)
            m_retracted -= dE;
    }
    return dE;
}

double Extruder::E_to_emit(bool high_precision, double extra)
{
    const double e = this->E() + extra;
    if (! m_config->use_relative_e_distances.value || ! high_precision)
        return e;
    // Rounding each relative move on its own biases the flow when short moves of about the same length all round
    // the same way. Carrying the rounding error into the next move keeps the written E within half of the last
    // decimal of the extruded length, as with absolute E distances. Moves written with the standard precision
    // (supports) are rounded on their own, as without high precision G-code, and keep the carry for the next move
    // written with high precision.
    const double carried = e + m_E_rounding_carry;
    const double emitted = GCodeFormatter::quantize_e(carried, true);
    m_E_rounding_carry   = carried - emitted;
    return emitted;
}

/* This method makes sure the extruder is retracted by the specified amount
   of filament and returns the amount of filament retracted.
   If the extruder is already retracted by the same or a greater amount,
   this method is a no-op.
   The restart_extra argument sets the extra length to be used for
   unretraction. Unless the length is zero, any restart_extra value supplied
   will overwrite the previous one if any. */
double Extruder::retract(double length, double restart_extra)
{
    // BBS
    if (m_share_extruder) {
        if (m_config->use_relative_e_distances)
            m_share_E[extruder_id()] = 0.;
        double to_retract = std::max(0., length - share_retracted(retracted_slot_id()));
        if (to_retract > 0.) {
            m_share_E[extruder_id()]             -= to_retract;
            m_absolute_E          -= to_retract;
            share_retracted(retracted_slot_id())     += to_retract;
        }
        // Set even when nothing is left to retract: a wipe may have finished the retraction, and its
        // extra length must still be primed. A zero length retracts nothing, so it keeps the extra
        // length of the retraction still pending, if any. Keep both cases when syncing with PrusaSlicer
        // (sets it only inside `to_retract > 0`, losing the extra after a wipe) or BambuStudio (its
        // `length + EPSILON >= retracted` guard still primes the extra with a zero length).
        if (length > EPSILON)
            m_restart_extra = restart_extra;
        return to_retract;
    } else {
        // in case of relative E distances we always reset to 0 before any output
        if (m_config->use_relative_e_distances)
            m_E = 0.;
        double to_retract = std::max(0., length - m_retracted);
        if (to_retract > 0.) {
            m_E             -= to_retract;
            m_absolute_E    -= to_retract;
            m_retracted     += to_retract;
        }
        if (length > EPSILON)
            m_restart_extra = restart_extra;
        return to_retract;
    }
}

double Extruder::unretract()
{
    // BBS
    if (m_share_extruder) {
        double dE = share_retracted(retracted_slot_id()) + m_restart_extra;
        this->extrude(dE);
        share_retracted(retracted_slot_id())     = 0.;
        m_restart_extra = 0.;
        return dE;
    } else {
        double dE = m_retracted + m_restart_extra;
        this->extrude(dE);
        m_retracted     = 0.;
        m_restart_extra = 0.;
        return dE;
    }
}

// Setting the retract state from the script.
// Sets current retraction value & restart extra filament amount if retracted > 0.
void Extruder::set_retracted(double retracted, double restart_extra)
{
    if (retracted < - EPSILON)
        throw Slic3r::RuntimeError(_u8L("Custom G-code reports negative z_retracted."));
    if (restart_extra < - EPSILON)
        throw Slic3r::RuntimeError(_u8L("Custom G-code reports negative z_restart_extra."));

    if (retracted > EPSILON) {
        m_retracted     = retracted;
        m_restart_extra = restart_extra < EPSILON ? 0 : restart_extra;
    } else {
        m_retracted     = 0;
        m_restart_extra = 0;
    }
}

// Used filament volume in mm^3.
double Extruder::extruded_volume() const
{
    // BBS
    if (m_share_extruder) {
        // FIXME: need to count m_retracted for share extruder machine
        return this->used_filament() * this->filament_crossection();
    } else {
        return this->used_filament() * this->filament_crossection();
    }
}

// Used filament length in mm.
double Extruder::used_filament() const
{
    // BBS
    if (m_share_extruder) {
        // FIXME: need to count retracted length for share-extruder machine
        return m_absolute_E;
    } else {
        return m_absolute_E + m_retracted;
    }
}

double Extruder::filament_diameter() const
{
    return m_config->filament_diameter.get_at(m_id);
}

double Extruder::filament_density() const
{
    return m_config->filament_density.get_at(m_id);
}

double Extruder::filament_cost() const
{
    return m_config->filament_cost.get_at(m_id);
}

double Extruder::filament_flow_ratio() const
{
    return m_config->filament_flow_ratio.get_at(m_config_index);
}

// Return a "retract_before_wipe" percentage as a factor clamped to <0, 1>
double Extruder::retract_before_wipe() const
{
    return std::clamp(m_config->retract_before_wipe.get_at(m_config_index) * 0.01, 0., 1.);
}

// Orca:
// Return a "retract_after_wipe" percentage as a factor clamped to <0, 1>
double Extruder::retract_after_wipe() const
{
    return std::min(std::clamp(m_config->retract_after_wipe.get_at(m_config_index) * 0.01, 0., 1.), 1. - retract_before_wipe());
}

double Extruder::retraction_length() const
{
    return m_config->retraction_length.get_at(m_config_index);
}

double Extruder::retract_lift() const
{
    return m_config->z_hop.get_at(m_config_index);
}

int Extruder::retract_speed() const
{
    return int(floor(m_config->retraction_speed.get_at(m_config_index)+0.5));
}

bool Extruder::use_firmware_retraction() const
{
    return m_config->use_firmware_retraction;
}

int Extruder::deretract_speed() const
{
    int speed = int(floor(m_config->deretraction_speed.get_at(m_config_index)+0.5));
    return (speed > 0) ? speed : this->retract_speed();
}

double Extruder::retract_restart_extra() const
{
    return m_config->retract_restart_extra.get_at(m_config_index);
}

double Extruder::retract_length_toolchange() const
{
    return m_config->retract_length_toolchange.get_at(m_config_index);
}

double Extruder::retract_restart_extra_toolchange() const
{
    return m_config->retract_restart_extra_toolchange.get_at(m_config_index);
}

double Extruder::travel_slope() const
{
    // Orca: deliberately keyed by the physical extruder, not the filament column — this read
    // predates the per-variant merge and switching it would change existing multi-extruder output.
    return m_config->travel_slope.get_at(extruder_id()) * PI / 180;
}

}
