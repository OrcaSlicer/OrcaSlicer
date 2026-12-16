#pragma once

namespace Slic3r {

class PrintConfig;

// Which nozzle prints a filament. On a machine that groups filaments onto nozzles the filament_map
// says; elsewhere filament n is printed by extruder n. A machine hands one out through
// Machine::filament_assignment().
class FilamentAssignment
{
public:
    explicit FilamentAssignment(bool groups_onto_nozzles) : m_groups_onto_nozzles(groups_onto_nozzles) {}

    bool groups_onto_nozzles() const { return m_groups_onto_nozzles; }

    // The extruder (1-based) whose nozzle prints filament_id (1-based); 0 for filament id 0.
    int extruder_for_filament(const PrintConfig &config, int filament_id) const;
    // The diameter of that extruder's nozzle; the first nozzle's when the extruder is out of range.
    double nozzle_diameter_for_filament(const PrintConfig &config, int filament_id) const;

private:
    bool m_groups_onto_nozzles;
};

} // namespace Slic3r
