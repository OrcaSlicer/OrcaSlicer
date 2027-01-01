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
    if (first_layer && print_config.initial_layer_line_width.value > 0) {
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
    return Flow::new_from_config_width(role, config_width, nozzle_diameter, float(layer_height));
}

coordf_t PrintRegion::nozzle_dmr_avg(const PrintConfig &print_config) const
{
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

void PrintRegion::collect_object_printing_extruders(size_t num_extruders, const PrintRegionConfig &region_config, const bool has_brim, const bool spiral_top_surface, std::vector<unsigned int> &object_extruders)
{
    // These checks reflect the same logic used in the GUI for enabling/disabling extruder selection fields.
    auto emplace_extruder = [num_extruders, &object_extruders](int extruder_id) {
    	unsigned int i = (unsigned int)std::max(0, extruder_id - 1);
        object_extruders.emplace_back((i >= num_extruders) ? 0 : i);
    };
    // The alternate extra wall prints an outer wall on a part with no wall loops when the infill is at least 1%.
    const bool extra_wall = region_config.alternate_extra_wall.value && int(region_config.sparse_infill_density.value) > 0;
    const bool has_walls  = region_config.wall_loops.value > 0 || extra_wall;
    if (has_walls || has_brim) {
    	emplace_extruder(region_config.outer_wall_filament_id);
                if (region_config.wall_loops.value > 1)
			emplace_extruder(region_config.inner_wall_filament_id);
    }
    if (region_config.sparse_infill_density.value > 0)
    	emplace_extruder(region_config.sparse_infill_filament_id);
    if (region_config.sparse_infill_density.value > 0 || region_config.top_shell_layers.value > 0 || region_config.bottom_shell_layers.value > 0)
    	emplace_extruder(region_config.internal_solid_filament_id);
    // All solid ironing and the last bottom layer of a spiral vase print with the top surface filament even with no top shell layers.
    const bool irons_solid = region_config.ironing_type.value == IroningType::AllSolid &&
                             (has_walls || region_config.sparse_infill_density.value > 0 || region_config.bottom_shell_layers.value > 0);
    if (region_config.top_shell_layers.value > 0 || irons_solid || spiral_top_surface)
    	emplace_extruder(region_config.top_surface_filament_id);
    if (region_config.bottom_shell_layers.value > 0)
    	emplace_extruder(region_config.bottom_surface_filament_id);
}

void PrintRegion::collect_object_printing_extruders(const PrintConfig &print_config, const PrintRegionConfig &region_config, const bool has_brim, std::vector<unsigned int> &object_extruders)
{
    collect_object_printing_extruders(print_config.filament_diameter.size(), region_config, has_brim,
                                      print_config.spiral_mode.value && region_config.bottom_shell_layers.value > 1, object_extruders);
}

void PrintRegion::collect_object_printing_extruders(const PrintObject &object, std::vector<unsigned int> &object_extruders) const
{
    const PrintConfig &print_config = object.print()->config();
    // PrintRegion, if used by some PrintObject, shall have all the extruders set to an existing printer extruder.
    // If not, then there must be something wrong with the Print::apply() function.
#ifndef NDEBUG
    // BBS
    auto num_extruders = int(print_config.filament_diameter.size());
    assert(this->config().outer_wall_filament_id    <= num_extruders);
    assert(this->config().inner_wall_filament_id    <= num_extruders);
    assert(this->config().sparse_infill_filament_id       <= num_extruders);
    assert(this->config().internal_solid_filament_id <= num_extruders);
    assert(this->config().top_surface_filament_id <= num_extruders);
    assert(this->config().bottom_surface_filament_id <= num_extruders);
#endif
    // The bottom layer count of the first region decides where a spiral vase prints its top surface, in every region.
    collect_object_printing_extruders(print_config.filament_diameter.size(), this->config(), object.has_brim() && ! print_config.belt_printer.value,
                                      print_config.spiral_mode.value && object.printing_region(0).config().bottom_shell_layers.value > 1, object_extruders);
}

}
