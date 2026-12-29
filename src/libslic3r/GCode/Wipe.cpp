// Wipe and ooze prevention, the per-toolhead move and standby-temperature helpers GCode drives.

#include "Wipe.hpp"

#include "libslic3r/GCode.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/IMEXHelpers.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r {

    std::string OozePrevention::pre_toolchange(GCode& gcodegen)
    {
        unsigned int extruder_id = gcodegen.writer().filament()->id();

        // Check if this tool will ever be used again in this print.
        bool is_last_use = false;
        if (gcodegen.m_print != nullptr && !gcodegen.m_print->tool_ordering().empty()) {
            coordf_t current_z        = gcodegen.layer() ? gcodegen.layer()->print_z : gcodegen.writer().get_position().z();
            const auto& tool_ordering = gcodegen.m_print->tool_ordering();
            const auto& cfg           = gcodegen.config();
            // Filaments that one toolhead changes between share its heater.
            const bool              per_toolhead = gcodegen.m_print->flushes_per_toolhead();
            const std::vector<int> &filament_map = cfg.filament_map.values;
            auto heater_of = [&](unsigned int filament_id) {
                return per_toolhead && filament_id < filament_map.size() ? filament_map[filament_id] - 1 :
                                                                           imex_physical_heater_for(cfg.is_imex.value, cfg.physical_extruder_map, int(filament_id));
            };
            const int heater          = heater_of(extruder_id);
            is_last_use               = tool_ordering.is_last_extrusion_layer(current_z, extruder_id);
            for (unsigned int f : tool_ordering.all_extruders())
                if (is_last_use && heater_of(f) == heater)
                    is_last_use = tool_ordering.is_last_extrusion_layer(current_z, f);
        }

        int temp = 0;
        if (!is_last_use) {
            const auto& filament_idle_temp = gcodegen.config().idle_temperature;
            if (filament_idle_temp.get_at(extruder_id) == 0) {
                if (gcodegen.config().standby_temperature_delta.value == 0)
                    return std::string();
                temp = this->_get_temp(gcodegen) + gcodegen.config().standby_temperature_delta.value;
            } else {
                temp = filament_idle_temp.get_at(extruder_id);
            }
        }

        std::string gcode = gcodegen.writer().set_temperature(temp, false, extruder_id);
        gcode.pop_back();
        gcode += " ;cooldown\n"; // this is a marker for GCodeProcessor, so it can supress the commands when needed
        return gcode;
    }

    std::string OozePrevention::post_toolchange(GCode& gcodegen)
    {
        return (gcodegen.config().standby_temperature_delta.value != 0) ?
            gcodegen.writer().set_temperature(this->_get_temp(gcodegen), true, gcodegen.writer().filament()->id()) :
            std::string();
    }

    int OozePrevention::_get_temp(const GCode &gcodegen) const
    {
        // Resolve the filament's per-variant config column (equals its id on static prints).
        size_t fi = gcodegen.get_filament_config_index((int)gcodegen.writer().filament()->id());
        // First layer temperature should be used when on the first layer (obviously) and when
        // "other layers" is set to zero (which means it should not be used).
        return (gcodegen.layer() == nullptr || gcodegen.layer()->id() == 0
             || gcodegen.config().nozzle_temperature.get_at(fi) == 0)
            ? gcodegen.config().nozzle_temperature_initial_layer.get_at(fi)
            : gcodegen.config().nozzle_temperature.get_at(fi);
    }
    
    // Orca:
    // Function to calculate the excess retraction length that should be retracted either before or after wiping
    // in order for the wipe operation to respect the filament retraction speed
    Wipe::RetractionValues Wipe::calculateWipeRetractionLengths(GCode& gcodegen, bool toolchange) {
        auto& writer = gcodegen.writer();
        auto& config = gcodegen.config();
        auto extruder = writer.filament();
        auto last_pos = gcodegen.last_pos();
        
        // Declare & initialize retraction lengths
        double retraction_length_remaining = 0,
            retraction_length_before_wipe = 0,
            retraction_length_during_wipe = 0,
            retraction_length_after_wipe = 0;
        
        // Initialise the remaining retraction amount with the full retraction amount.
        retraction_length_remaining = toolchange ? 
            extruder->retract_length_toolchange() : extruder->retraction_length();
        
        // Nothing to retract - return early
        if (retraction_length_remaining <= EPSILON)
            return { 0.f, 0.f, 0.f };
        
        // Calculate retraction before and after wipe distances from the user setting. 
        // Keep adding to the for retraction before wipe variable any excess retraction 
        // needed to be performed before the wipe.
        retraction_length_before_wipe = retraction_length_remaining * extruder->retract_before_wipe();
        retraction_length_after_wipe = retraction_length_remaining * extruder->retract_after_wipe();

        // Subtract it from the remaining retraction length
        retraction_length_remaining -= retraction_length_before_wipe + retraction_length_after_wipe;

        // All of the retraction is to be done before the wipe
        if (retraction_length_remaining <= EPSILON) 
            return { retraction_length_before_wipe, 0., retraction_length_after_wipe };
        
        // Calculate wipe speed
        // Orca: resolve the travel_speed slot via the Print-side per-layer resolver; the writer's
        // per-layer synced config would yield the same index.
        double wipe_speed = config.role_based_wipe_speed ? writer.get_current_speed() / 60.0 : config.get_abs_value("wipe_speed", gcodegen.config().travel_speed.get_at(gcodegen.get_nozzle_config_index(gcodegen.writer().filament()->id())));
        wipe_speed = std::max(wipe_speed, 10.0);

        // Process wipe path & calculate wipe path length
        double wipe_dist = scale_(config.wipe_distance.get_at(extruder->config_index()));
        Polyline wipe_path = {last_pos};
        wipe_path.append(this->path.points.begin() + 1, this->path.points.end());
        double wipe_path_length = std::min(wipe_path.length(), wipe_dist);

        // Calculate the maximum retraction amount during wipe
        retraction_length_during_wipe = config.retraction_speed.get_at(extruder->config_index()) *
            unscale_(wipe_path_length) / wipe_speed;

        // If the maximum retraction amount during wipe is too small,
        // disable wipe-time retraction and leave any remaining retract amount
        // to the subsequent standard retract flow.
        if (retraction_length_during_wipe <= EPSILON) 
            return { retraction_length_before_wipe, 0., retraction_length_after_wipe };
        
        // If the maximum retraction amount during wipe is greater than any remaining retraction length
        // return the remaining retraction length to be retracted during the wipe
        if (retraction_length_during_wipe - retraction_length_remaining > EPSILON) 
            return { retraction_length_before_wipe, retraction_length_remaining, retraction_length_after_wipe };
        
        // We will always proceed with incrementing the retraction amount before wiping with the difference
        // and return the maximum allowed wipe amount to be retracted during the wipe move
        retraction_length_before_wipe += retraction_length_remaining - retraction_length_during_wipe;

        return { retraction_length_before_wipe, retraction_length_during_wipe, retraction_length_after_wipe };
    }

    // Orca: rebuild the stored wipe path while preserving Polyline's boundary deduplication.
    void Wipe::update_path(const ExtrusionPaths &paths, bool reverse)
    {
        reset_path();
        for (const ExtrusionPath& extrusion_path : paths)
            path.append(extrusion_path.polyline.to_polyline());
        if (reverse)
            path.reverse();
    }

    std::string Wipe::wipe(GCode& gcodegen,double length, bool toolchange, bool is_last)
    {
        std::string gcode;

        /*  Reduce feedrate a bit; travel speed is often too high to move on existing material.
            Too fast = ripping of existing material; too slow = short wipe path, thus more blob.  */
        // Orca: resolve the travel_speed slot via the Print-side per-layer resolver; the writer's
        // per-layer synced config would yield the same index.
        double _wipe_speed = gcodegen.config().get_abs_value("wipe_speed", gcodegen.config().travel_speed.get_at(gcodegen.get_nozzle_config_index(gcodegen.writer().filament()->id())));// gcodegen.writer().config.travel_speed.value * 0.8;
        if(gcodegen.config().role_based_wipe_speed)
            _wipe_speed = gcodegen.writer().get_current_speed() / 60.0;
        if(_wipe_speed < 10)
            _wipe_speed = 10;


        //SoftFever: allow 100% retract before wipe
        if (length >= 0)
        {
            /*  Calculate how long we need to travel in order to consume the required
                amount of retraction. In other words, how far do we move in XY at wipe_speed
                for the time needed to consume retraction_length at retraction_speed?  */
            // BBS
            double wipe_dist = scale_(gcodegen.config().wipe_distance.get_at(gcodegen.get_filament_config_index((int)gcodegen.writer().filament()->id())));

            // Replace the stored first point with the actual nozzle position,
            // including any loop clipping or Wipe on loop move.
            Polyline wipe_path;
            wipe_path.append(gcodegen.last_pos());
            wipe_path.append(
                this->path.points.begin() + 1,
                this->path.points.end()
            );

            wipe_path.clip_end(wipe_path.length() - wipe_dist);

            // subdivide the retraction in segments
            if (!wipe_path.empty()) {
                // BBS. Handle short path case.
                if (wipe_path.length() < wipe_dist) {
                    wipe_dist = wipe_path.length();
                    //BBS: avoid to divide 0
                    wipe_dist = wipe_dist < EPSILON ? EPSILON : wipe_dist;
                }

                // add tag for processor
                gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Start, gcodegen.writer().is_bbl_printers()) + "\n";
                //BBS: don't need to enable cooling makers when this is the last wipe. Because no more cooling layer will clean this "_WIPE"
                //Softfever:
                std::string cooling_mark = "";
                if (gcodegen.enable_cooling_markers() && !is_last)
                    cooling_mark = /*gcodegen.config().role_based_wipe_speed ? ";_EXTERNAL_PERIMETER" : */";_WIPE";

                // Orca: set speed once because wipe_speed is constant for all segments.
                gcode += gcodegen.writer().set_speed(_wipe_speed * 60, "", cooling_mark);
                for (const Line& line : wipe_path.lines()) {
                    double segment_length = line.length();
                    double dE = length * (segment_length / wipe_dist);
                    gcode += gcodegen.writer().extrude_to_xy(
                        gcodegen.point_to_gcode(line.b),
                        -dE,
                        "wipe and retract"
                    );
                }
                // add tag for processor
                gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_End, gcodegen.writer().is_bbl_printers()) + "\n";
                gcodegen.set_last_pos(wipe_path.points.back());
            }

            // prevent wiping again on same path
            this->reset_path();
        }

        return gcode;
    }

} // namespace Slic3r
