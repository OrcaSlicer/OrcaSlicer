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

// One filament slot or spool holder, as read from the printer.
struct AmsTrayData {
    int         slot_index = 0;      // 0-based slot index
    int         extruder_id = 0;     // Extruder this lane feeds (AFC extruder_index); 0 when unknown
    bool        has_filament = false;
    std::string tray_type;           // Material type (e.g., "PLA", "ASA")
    std::string tray_color;          // Raw color (#RRGGBB, 0xRRGGBB, or RRGGBBAA)
    std::vector<std::string> tray_colors; // Optional: every color of a multi-color spool, in order (same formats).
                                          // Used when it holds two or more; otherwise tray_color is the only one.
    bool        colors_gradient = false;  // With tray_colors: blend them as a gradient instead of drawing segments
    std::string tray_info_idx;       // Filament ID (optional)
    std::string filament_vendor;     // Optional: vendor reported with the spool, for preset matching
    std::string filament_sub_type;   // Optional: raw sub type reported with the spool
    int         bed_temp = 0;        // Optional
    int         nozzle_temp = 0;     // Optional
    int         remain = -1;         // Filament left, 0..100; -1 when the printer does not report it
};

struct SlotUnit {
    std::string              model;        // "AFC", "Happy Hare", "CFS", "QIDI Box"; empty when unknown
    std::string              name;         // Shown instead of the default, "Qidi Box 1"; may be empty
    std::vector<int>         feeds;        // Klipper extruder numbers
    std::vector<AmsTrayData> trays;        // In slot order; an empty slot has has_filament false
};

struct Slots {
    std::vector<SlotUnit>    units;
    std::vector<AmsTrayData> holders;      // Direct spools, by extruder_id
    bool                     tells_filament_present = false;   // The printer says which tool is loaded (Snapmaker)
};

// Each keeps at most the 64 box slots OPCP holds, over all units.
// Boxes of four slots up to max_lane_index, each tray in the slot its slot_index names.
Slots units_of_four(int unit_count, int max_lane_index, const std::vector<AmsTrayData>& trays,
                    const std::vector<std::string>& names, const std::string& model);
// One unit per extruder that lanes report, in extruder order.
Slots units_by_extruder(std::vector<AmsTrayData> trays, const std::string& model);
// No unit: each tray is the spool holder of its extruder.
Slots direct_spools(std::vector<AmsTrayData> trays);

// RRGGBBAA in upper case from #RRGGBB, 0xRRGGBB or RRGGBBAA; "00000000" for anything else.
std::string normalize_color_value(const std::string& color);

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
    std::optional<double> estimated_time;                     // The printed file's estimated print time in seconds; empty when unknown
    std::string           model;                              // As the printer reported it
    std::string           version;                            // Moonraker's
    std::optional<Slots>  slots;                              // Empty until the first read
};

std::string    gcode_state(std::string print_stats_state);    // OPCP's job state for Klipper's
Fault          fault(const PrinterState&);                    // Before the dismissal
nlohmann::json status(const PrinterState&);                   // {"print": {...}, "t_utc": ms}
nlohmann::json capabilities(const PrinterState&);             // Flags, topology and model; equal for an unchanged printer
nlohmann::json manifest(const nlohmann::json& capabilities, const std::string& sequence_id = {}); // {"info": {...}}
nlohmann::json version(const PrinterState&, const std::string& sequence_id = {});                 // {"info": {...}}
// Acknowledges a request; the reason goes only with a result other than 0.
nlohmann::json reply(const nlohmann::json& request, int result, const std::string& reason = {});
bool           is_light_name(const std::string& name);        // Whether a pin, LED or macro is named as a light
// The pin or LED that light_gcode switches; empty when it runs a macro
std::string    light_object(const std::set<std::string>& available);
// Whether a pin's or LED's reading is lit; empty when it does not say
std::optional<bool> light_reading(const nlohmann::json& object);
std::string    light_gcode(const PrinterState&, bool on);     // Empty without a switchable light

// What a request asks of the printer. Nothing is sent here.
struct Action {
    enum class Kind {
        unsupported,     // Not sent, not answered: the caller returns "not supported"
        invalid,         // A required field is missing or has the wrong type
        done,            // Nothing to do, and no reply
        refuse,          // Answer -19 with `reason`
        gcode,           // Run `script`; when Klipper refuses it, run `recover`
        print_action,    // POST /printer/print/<script>: pause, resume, cancel
        emergency_stop,
        dismiss_error,
        report, version, capabilities, access_code
    } kind = Kind::unsupported;
    std::string         script;
    std::string         recover;
    std::string         reason;
    int                 refused_result = -4;    // The result when Klipper refuses the script
    std::optional<bool> light_on;               // The light's state once the script ran, when Klipper does not report it
};
Action command(const PrinterState&, const nlohmann::json& request);
bool   supports_command(const std::string& name);             // "print.set_fan": is it in the table

} // namespace Slic3r::MoonrakerOpcp
