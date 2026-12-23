#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "IPrinterAgent.hpp" // CameraStreamMode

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

enum class Klippy { ready, startup, shutdown, error, disconnected };

struct Fault {
    uint32_t    code = 0;                                   // 0: none
    std::string message;
};
inline bool operator==(const Fault& a, const Fault& b) { return a.code == b.code && a.message == b.message; }
inline bool operator!=(const Fault& a, const Fault& b) { return !(a == b); }

struct PrinterState {
    nlohmann::json        objects = nlohmann::json::object(); // Klipper objects as last reported
    std::set<std::string> available;                          // Empty until the list was read
    PrinterConfig         config;
    Klippy                klippy = Klippy::ready;
    std::string           klippy_message;
    Fault                 dismissed;
    bool                  has_storage = false;
    bool                  light_on    = false;
    std::string           webcam_url;
    CameraStreamMode      webcam_mode = CameraStreamMode::none;
    std::string           thumbnail_url;                      // Of the current job, else empty
    std::string           model;                              // As the printer reported it
    std::string           version;                            // Moonraker's
};

std::string    gcode_state(std::string print_stats_state);    // OPCP's job state for Klipper's
Fault          fault(const PrinterState&);                    // Before the dismissal
nlohmann::json status(const PrinterState&);                   // {"print": {...}, "t_utc": ms}
bool           is_light_name(const std::string& name);        // Whether a pin, LED or macro is named as a light
std::string    light_gcode(const PrinterState&, bool on);     // Empty without a switchable light

} // namespace Slic3r::MoonrakerOpcp
