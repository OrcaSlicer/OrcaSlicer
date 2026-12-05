#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Slic3r {

// One filament loaded in a CANVAS tray of an Elegoo Centauri Carbon.
struct ElegooCanvasTray
{
    int         canvas_id = 0;       // CANVAS unit index (0 for the first unit)
    int         tray_id = 0;         // Tray index within the unit (0..3)
    std::string color_hex;           // "#RRGGBB"
    std::string filament_type;       // "PLA", "PETG", ... or "" for an unknown spool
    std::string brand;               // "Elegoo", ... or ""
    std::string filament_name;       // "PLA+", ... or ""
    int         min_nozzle_temp = 0;
    int         max_nozzle_temp = 0;
};

// Filament `t` of the G-code is fed by tray `tray_id` of CANVAS unit `canvas_id`.
struct ElegooSlotMapItem
{
    int t         = 0;
    int canvas_id = 0;
    int tray_id   = 0;
};

// The CANVAS multi-filament unit of the Elegoo Centauri Carbon (CC1). The printer speaks Elegoo's SDCP
// protocol over a WebSocket on port 3030: command 324 reports the CANVAS trays, and the start print
// command (128, sent by ElegooLink) takes the filament -> tray mapping.
class ElegooCanvas
{
public:
    // Asks the printer at `ip` for its CANVAS trays (SDCP command 324 over its WebSocket), waiting at most
    // a few seconds. `error` says why when it returns false.
    static bool query_canvas(const std::string&            ip,
                             std::vector<ElegooCanvasTray>& trays,
                             int&                           canvas_count,
                             std::string&                   error);

    // The CANVAS status request (SDCP command 324) sent over the printer's WebSocket.
    static std::string build_canvas_request(const std::string& request_id, std::int64_t timestamp_ms);

    // Parse the answer to the CANVAS status request (SDCP command 324) into the loaded trays,
    // and the number of CANVAS units the printer reports as connected.
    static bool parse_canvas_status(const std::string&            response,
                                    std::vector<ElegooCanvasTray>& trays,
                                    int&                           canvas_count,
                                    std::string&                   error);

    // The slot map as the JSON array the printer takes, or an empty string when there is nothing to map.
    static std::string slot_map_to_json(const std::vector<ElegooSlotMapItem>& items);

    // Only the original Centauri Carbon is handled here, not the Carbon 2.
    static bool is_supported_model(const std::string& printer_model);
};

} // namespace Slic3r
