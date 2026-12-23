#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Turns the state of a Klipper printer, as Moonraker reports it, into OPCP messages. Plain
// functions: no network, lock, wx or MachineObject, so they are tested without a printer.
namespace Slic3r::MoonrakerOpcp {

struct Tool {
    std::string          extruder;                          // Klipper's name, such as "extruder4"
    int                  number = 0;                        // Its number, the 4 in T4
    std::optional<float> nozzle_diameter;
    std::optional<int>   max_temp;
    float                max_extrude_only_distance = 50.f;  // Klipper's default
    std::string          part_fan;                          // Klipper object, empty when none was found
};

struct PrinterConfig {
    std::vector<Tool>            tools;                     // By number; the index is the OPCP tool
    std::optional<int>           bed_max_temp;
    std::string                  chamber_heater;            // Klipper objects, empty when there is none
    std::string                  chamber_sensor;
    std::optional<int>           chamber_max_temp;
    bool                         has_set_ctt = false;
    bool                         has_m106    = false;       // A `fan` object or an M106 macro
    std::string                  aux_fan;
    std::string                  chamber_fan;
    std::map<std::string, float> pin_scale;                 // output_pin object -> scale, 1 when unset
};

// `settings` is configfile.settings, or configfile.config when the printer has none (values are then text);
// section names in settings are lower case. `objects` is the printer's object list.
PrinterConfig read_config(const nlohmann::json& settings, const std::set<std::string>& objects);
int           opcp_tool(const PrinterConfig&, int extruder_number);   // -1 when the printer has no such extruder

} // namespace Slic3r::MoonrakerOpcp
