#ifndef __CREALITY_PRINT_AGENT_HPP__
#define __CREALITY_PRINT_AGENT_HPP__

#include "PrintRequest.hpp"
#include "AgentResult.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkTypes.hpp"
#include "MoonrakerPrinterAgent.hpp"

#include <map>
#include <string>
#include <vector>

namespace Slic3r {

class PresetCollection;

// Filament sync for Creality K-series printers with CFS.
//
// Inherits MoonrakerPrinterAgent for all communication / certificates / discovery /
// binding / print-job operations. Overrides fetch_filament_info() to query the
// K-series CFS over its port-9999 WebSocket, convert each loaded slot to an
// AmsTrayData entry, and publish via the base-class build_ams_payload() — the
// same shape used by QidiPrinterAgent and SnapmakerPrinterAgent.
//
// Model detection delegated to CrealityPrint::supports_multi_color_print() (PR #13291).
// For non-CFS K-series boards or when the WS query fails, falls back to the base
// MoonrakerPrinterAgent behaviour.

class CrealityPrintAgent : public MoonrakerPrinterAgent
{
public:
    struct CFSSlot
    {
        int         box_id  = 0;   // CFS unit index (0 for first box, 1 for chained second box)
        int         slot_id = 0;   // Slot index within the box (0..3)
        std::string color_hex;     // "#RRGGBB"
        std::string filament_type; // "PLA", "ABS", "PETG", ... or "" if the printer cannot name the spool
        std::string brand_name;    // "Hyper PLA", ... or ""
        std::string vendor;        // "Creality", "eSUN", or "" if unknown
        int         remain = -1;   // Filament left on the spool, 0..100; -1 when the box did not measure it
    };

    explicit CrealityPrintAgent(std::string log_dir);
    ~CrealityPrintAgent() override { shutdown(); }

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }
    // Creality's upload protocol does not support Moonraker's directory field on all models.
    bool supports_upload_directories() const override { return false; }

    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;
    FilamentSyncMode get_filament_sync_mode() const override { return FilamentSyncMode::pull; }

    // K2 firmware uploads to /upload/<file>; Moonraker's free space is not queried, so it
    // is unknown rather than absent.
    bool queries_free_space() const override { return false; }
    // The K2 validates the access code on the real /upload transfer; the Moonraker-style
    // probe would only leave a stray "verify_job" file on the printer.
    bool requires_upload_check() const override { return false; }
    // Stock firmware may offer no Moonraker status, and then only a filament pull makes the printer ready.
    // Readiness is driven by the AMS payload this agent only produces on request.
    bool needs_status_pull_before_ready() const override { return true; }
    // command_ams_refresh_rfid() is not implemented here.
    bool supports_ams_slot_refresh() const override { return false; }
    std::string ams_unit_name(int ams_id) const override { return "CFS " + std::to_string(ams_id + 1); }
    bool upload_gcode(const std::string& local_path,
                      const std::string& filename,
                      const std::string& directory,
                      const std::string& base_url,
                      const std::string& api_key,
                      JobProgressFn update_fn,
                      WasCancelledFn cancel_fn) override;
    // The port Moonraker is reached on: the entered one, or the stock K2 port when a K2 is
    // given a bare address over http. Other Creality models keep the entered port.
    static std::string moonraker_port_for(const std::string& model_code, const std::string& entered_port, bool use_ssl);
    // A bare address names Creality's own web server; a K2 has Moonraker on another port.
    bool init_device_info(const PrinterConnectionParams& params) override;
    // K2 firmware starts a print over the port-9999 CuraPrint WebSocket.
    bool print_uploaded_file(const PrintRequest& request, const std::string& filename) override;

    // The colorMatch_n entries of a print start, which tell the firmware the CFS slot each tool feeds from.
    static std::map<std::string, std::string> color_matches(const PrintRequest& request);

    // Parse the boxsInfo JSON returned by CrealityPrint::query_boxes_info() into
    // a flat list of loaded slots, plus the count of CFS boxes the printer reports.
    static bool parse_cfs_response(const std::string&    response,
                                   std::vector<CFSSlot>& slots,
                                   int&                  box_count,
                                   std::string&          error);

    // One tray per slot of `box_count` four-slot boxes, from the loaded slots parse_cfs_response()
    // read. With `filaments`, each loaded spool is matched to a filament preset.
    static std::vector<AmsTrayData> cfs_trays(const std::vector<CFSSlot>& slots, int box_count, const PresetCollection* filaments);

    // Strip PLA/PETG/... subtype suffixes ("PLA Silk", "PLA+", "ABS Pro") to base
    // type so the preset_bundle->filaments.filament_id_by_type() lookup succeeds.
    static std::string normalize_filament_type(const std::string& filament_type);

    // Score visible compatible filament presets against the CFS spool metadata and
    // return the best-matching filament_id. See implementation for scoring details.
    static std::string match_filament_preset(const PresetCollection& filaments,
                                             const std::string&      vendor,
                                             const std::string&      brand_name,
                                             const std::string&      base_type);

private:
    // Reads the CFS, or without one what Moonraker knows of the filament. The work of dispatch_filament_fetch().
    bool read_cfs(bool apply_inline);
};

} // namespace Slic3r

#endif
