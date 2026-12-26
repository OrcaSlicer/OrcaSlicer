#include "Config.hpp"
#include "Exception.hpp"
#include "Flow.hpp"
#include "Print.hpp"
#include <cstddef>
#include "PrintConfig.hpp"
#include "libslic3r.h"
#include <cmath>
#include <vector>
#include <algorithm>

namespace Slic3r {

// 1-based extruder identifier for this region and role.
unsigned int PrintRegion::extruder(FlowRole role) const
{
    size_t extruder = 0;
    if (role == frPerimeter)
        extruder = m_config.inner_wall_filament_id;
    else if (role == frExternalPerimeter)
        extruder = m_config.outer_wall_filament_id;
    else if (role == frInfill)
        extruder = m_config.sparse_infill_filament_id;
    else if (role == frSolidInfill)
        extruder = m_config.internal_solid_filament_id;
    else if (role == frTopSolidInfill)
        extruder = m_config.top_surface_filament_id;
    else
        throw Slic3r::InvalidArgument("Unknown role");
    return extruder;
}

Flow PrintRegion::flow(const PrintObject &object, FlowRole role, double layer_height, bool first_layer) const
{
    const PrintConfig          &print_config = object.print()->config();
    ConfigOptionFloatOrPercent config_width;
    // Get extrusion width from configuration.
    // (might be an absolute value, or a percent value, or zero for auto)
    // Rack printers in single-diameter mode, as Bambu Studio: the infill of the first layer has its own line width,
    // which takes over from "initial_layer_line_width" for the infill roles only. Zero keeps following
    // "initial_layer_line_width". Multi-diameter mode scales its first layer widths on its own below.
    const bool multi = multi_nozzle_diameter_mode_enabled(object.print()->full_print_config());
    const bool first_layer_infill_width = first_layer && !multi && print_config.handle_hotend_as_extruder.value &&
        (role == frInfill || role == frSolidInfill || role == frTopSolidInfill) &&
        print_config.initial_layer_infill_line_width.value > 0;
    if (first_layer_infill_width) {
        config_width = print_config.initial_layer_infill_line_width;
    } else if (first_layer && print_config.initial_layer_line_width.value > 0) {
        config_width = print_config.initial_layer_line_width;
    } else if (role == frExternalPerimeter) {
        config_width = m_config.outer_wall_line_width;
    } else if (role == frPerimeter) {
        config_width = m_config.inner_wall_line_width;
    } else if (role == frInfill) {
        config_width = m_config.sparse_infill_line_width;
    } else if (role == frSolidInfill) {
        config_width = m_config.internal_solid_infill_line_width;
    } else if (role == frTopSolidInfill) {
        config_width = m_config.top_surface_line_width;
    } else {
        throw Slic3r::InvalidArgument("Unknown role");
    }

    if (config_width.value == 0)
        config_width = object.config().line_width;
    
    // Get the configured nozzle_diameter for the extruder associated to the flow role requested.
    // Here this->extruder(role) - 1 may underflow to MAX_INT, but then the get_at() will follback to zero'th element, so everything is all right.
    auto nozzle_diameter = float(nozzle_diameter_for_filament(print_config, this->extruder(role), object.print()->filament_map_assigns_tools()));
    if (first_layer && uses_multi_nozzle_initial_layer_line_width(object.print()->full_print_config(), multi))
        config_width = ConfigOptionFloatOrPercent(multi_nozzle_initial_layer_line_width, false);
    return Flow::new_from_config_width(role, config_width, multi ? float(primary_nozzle_diameter(object.print()->full_print_config())) : nozzle_diameter,
                                       nozzle_diameter, float(layer_height), multi);
}

coordf_t PrintRegion::nozzle_dmr_avg(const PrintConfig &print_config) const
{
    if (print_config.multi_nozzle_diameter_mode.value)
        return (nozzle_diameter_for_filament(print_config, unsigned(m_config.outer_wall_filament_id.value)) +
                nozzle_diameter_for_filament(print_config, unsigned(m_config.inner_wall_filament_id.value)) +
                nozzle_diameter_for_filament(print_config, unsigned(m_config.sparse_infill_filament_id.value)) +
                nozzle_diameter_for_filament(print_config, unsigned(m_config.internal_solid_filament_id.value)) +
                nozzle_diameter_for_filament(print_config, unsigned(m_config.top_surface_filament_id.value)) +
                nozzle_diameter_for_filament(print_config, unsigned(m_config.bottom_surface_filament_id.value))) / 6.;
    return (print_config.nozzle_diameter.get_at(m_config.outer_wall_filament_id.value    - 1) +
            print_config.nozzle_diameter.get_at(m_config.inner_wall_filament_id.value    - 1) +
            print_config.nozzle_diameter.get_at(m_config.sparse_infill_filament_id.value       - 1) +
            print_config.nozzle_diameter.get_at(m_config.internal_solid_filament_id.value - 1) +
            print_config.nozzle_diameter.get_at(m_config.top_surface_filament_id.value    - 1) +
            print_config.nozzle_diameter.get_at(m_config.bottom_surface_filament_id.value - 1)) / 6.;
}

coordf_t PrintRegion::bridging_height_avg(const PrintConfig &print_config) const
{
    return this->nozzle_dmr_avg(print_config) * sqrt(m_config.bridge_flow.value);
}

void PrintRegion::collect_object_printing_extruders(const PrintConfig &print_config, const PrintRegionConfig &region_config, const bool has_brim, std::vector<unsigned int> &object_extruders)
{
    // These checks reflect the same logic used in the GUI for enabling/disabling extruder selection fields.
    // BBS
    auto num_extruders = (int)print_config.filament_diameter.size();
    auto emplace_extruder = [num_extruders, &object_extruders](int extruder_id) {
    	int i = std::max(0, extruder_id - 1);
        object_extruders.emplace_back((i >= num_extruders) ? 0 : i);
    };
    if (region_config.wall_loops.value > 0 || has_brim) {
    	emplace_extruder(region_config.outer_wall_filament_id);
                if (region_config.wall_loops.value > 1)
			emplace_extruder(region_config.inner_wall_filament_id);
    }
    if (region_config.sparse_infill_density.value > 0)
    	emplace_extruder(region_config.sparse_infill_filament_id);
    if (region_config.sparse_infill_density.value > 0 || region_config.top_shell_layers.value > 0 || region_config.bottom_shell_layers.value > 0)
    	emplace_extruder(region_config.internal_solid_filament_id);
    if (region_config.top_shell_layers.value > 0)
    	emplace_extruder(region_config.top_surface_filament_id);
    if (region_config.bottom_shell_layers.value > 0)
    	emplace_extruder(region_config.bottom_surface_filament_id);
}

void PrintRegion::collect_object_printing_extruders(const Print &print, std::vector<unsigned int> &object_extruders) const
{
    // PrintRegion, if used by some PrintObject, shall have all the extruders set to an existing printer extruder.
    // If not, then there must be something wrong with the Print::apply() function.
#ifndef NDEBUG
    // BBS
    auto num_extruders = int(print.config().filament_diameter.size());
    assert(this->config().outer_wall_filament_id    <= num_extruders);
    assert(this->config().inner_wall_filament_id    <= num_extruders);
    assert(this->config().sparse_infill_filament_id       <= num_extruders);
    assert(this->config().internal_solid_filament_id <= num_extruders);
    assert(this->config().top_surface_filament_id <= num_extruders);
    assert(this->config().bottom_surface_filament_id <= num_extruders);
#endif
    collect_object_printing_extruders(print.config(), this->config(), print.has_brim(), object_extruders);
}

}
