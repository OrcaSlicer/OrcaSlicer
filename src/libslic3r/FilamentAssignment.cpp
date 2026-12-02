#include "FilamentAssignment.hpp"

#include "PrintConfig.hpp"

#include <cstddef>

namespace Slic3r {

int FilamentAssignment::extruder_for_filament(const PrintConfig &config, int filament_id) const
{
    if (m_groups_onto_nozzles && config.nozzle_diameter.size() > 1 &&
        filament_id >= 1 && static_cast<size_t>(filament_id - 1) < config.filament_map.size())
        return config.filament_map.get_at(filament_id - 1);
    return filament_id;
}

double FilamentAssignment::nozzle_diameter_for_filament(const PrintConfig &config, int filament_id) const
{
    return config.nozzle_diameter.get_at(extruder_for_filament(config, filament_id) - 1);
}

} // namespace Slic3r
