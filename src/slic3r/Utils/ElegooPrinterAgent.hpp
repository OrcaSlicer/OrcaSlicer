#pragma once

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"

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

// Elegoo Centauri Carbon (CC1) with a CANVAS multi-filament unit.
//
// Inherits MoonrakerPrinterAgent for the connection / discovery / binding plumbing, like
// CrealityPrintAgent. The CC1 does not speak Moonraker: it uses Elegoo's SDCP protocol over a
// WebSocket on port 3030. This agent reads the CANVAS slots (command 324) to fill the AMS panel,
// and starts prints through ElegooLink with the filament -> tray mapping (command 128).
class ElegooPrinterAgent final : public MoonrakerPrinterAgent
{
public:
    explicit ElegooPrinterAgent(std::string log_dir);
    ~ElegooPrinterAgent() override = default;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    // Reads the CANVAS trays of the printer and publishes them to the filament panel. A model other than
    // the Centauri Carbon, or a printer without a CANVAS, is left to the base agent.
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    // Uploads the plate's G-code and starts the print with the filament -> CANVAS tray mapping chosen in the
    // send dialog.
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;

    // The mapping of the send dialog (PrintParams::ams_mapping2, a JSON array with one {"ams_id", "slot_id"}
    // per filament, 255 for a filament without a tray) as slot map items. A filament without a CANVAS
    // tray is left out, and the printer feeds it as it would have without a mapping.
    static std::vector<ElegooSlotMapItem> build_slot_map(const std::string& ams_mapping2_json);

    // The slot map as the JSON array the printer takes, or an empty string when there is nothing to map.
    static std::string slot_map_to_json(const std::vector<ElegooSlotMapItem>& items);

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

    // Index of a tray in the flat slot list shown by the AMS panel (4 trays per CANVAS unit).
    static int flat_slot_index(int canvas_id, int tray_id);

    // Only the original Centauri Carbon is handled here, not the Carbon 2.
    static bool is_supported_model(const std::string& printer_model);
};

} // namespace Slic3r
