#ifndef __CREALITY_PRINT_AGENT_HPP__
#define __CREALITY_PRINT_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "bambu_networking.hpp"
#include "MoonrakerPrinterAgent.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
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
    ~CrealityPrintAgent() override;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }
    // Creality's upload protocol does not support Moonraker's directory field on all models.
    bool supports_upload_directories() const override { return false; }

    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    // The device page's Load and Unload, carried out by a K1-family board's box. Other boards and
    // commands go to the base agent.
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override;
    // The device page's per-slot refresh: a K1-family box reads the slot's tag again before the
    // slots are read back.
    int command_ams_refresh_rfid(std::string dev_id, int ams_id, int slot_id, int sequence_id, bool lan_mode) override;

    // The script a K1-family box runs to load slot `slot_id` of box `ams_id` (both from 0), or to
    // unload whatever the toolhead holds when `load` is false. `nozzle_temp` is the temperature
    // the filament moves at; 0 or less takes the box's own default.
    static std::string change_filament_gcode(bool load, int ams_id, int slot_id, int nozzle_temp);
    // The script a K1-family box runs to read the tag of slot `slot_id` of box `ams_id` again.
    static std::string refresh_slot_gcode(int ams_id, int slot_id);

    // The slot index, four per box, whose filament a K1-family box reports in the toolhead, -1 when
    // it reports none, and nothing when the reply names no box.
    static std::optional<int> parse_loaded_slot(const std::string& response);

    // Whether a K1-family box can read a slot's tag again. That moves the slot's filament, so not
    // while a print runs or is paused, nor for the slot feeding the toolhead.
    enum class SlotRefresh { Allowed, Printing, Loaded, Unknown };
    // `response` is the reply for the `box` and `print_stats` objects; `slot` counts four per box.
    // Unknown when the reply does not tell.
    static SlotRefresh check_slot_refresh(const std::string& response, int slot);

    // K2 firmware uploads to /upload/<file>; Moonraker's free space is not queried, so it
    // is unknown rather than absent.
    bool queries_free_space() const override { return false; }
    // The K2 validates the access code on the real /upload transfer; the Moonraker-style
    // probe would only leave a stray "verify_job" file on the printer.
    bool requires_upload_check() const override { return false; }
    // Readiness is driven by the AMS payload this agent only produces on request.
    bool needs_status_pull_before_ready() const override { return true; }
    // command_ams_refresh_rfid() only works on a box this agent knows how to command.
    bool supports_ams_slot_refresh() const override { return can_command_box; }
    std::string ams_unit_name(int ams_id) const override { return "CFS " + std::to_string(ams_id + 1); }
    bool upload_gcode(const std::string& local_path,
                      const std::string& filename,
                      const std::string& directory,
                      const std::string& base_url,
                      const std::string& api_key,
                      OnUpdateStatusFn update_fn,
                      WasCancelledFn cancel_fn) override;
    // The port Moonraker is reached on: the entered one, or the stock K2 port when a K2 is
    // given a bare address over http. Other Creality models keep the entered port.
    static std::string moonraker_port_for(const std::string& model_code, const std::string& entered_port, bool use_ssl);
    // A bare address names Creality's own web server; a K2 has Moonraker on another port.
    bool init_device_info(const std::string& dev_id, const std::string& dev_ip, const std::string& username,
                          const std::string& password, bool use_ssl, const std::string& port) override;
    // K2 firmware starts a print over the port-9999 CuraPrint WebSocket.
    bool print_uploaded_file(const PrintParams& params, const std::string& filename) override;

    // Parse the boxsInfo JSON returned by CrealityPrint::query_boxes_info() into
    // a flat list of loaded slots, plus the count of CFS boxes the printer reports.
    static bool parse_cfs_response(const std::string&    response,
                                   std::vector<CFSSlot>& slots,
                                   int&                  box_count,
                                   std::string&          error);

    // Strip PLA/PETG/... subtype suffixes ("PLA Silk", "PLA+", "ABS Pro") to base
    // type so the preset_bundle->filaments.filament_id_by_type() lookup succeeds.
    static std::string normalize_filament_type(const std::string& filament_type);

    // Score visible compatible filament presets against the CFS spool metadata and
    // return the best-matching filament_id. See implementation for scoring details.
    static std::string match_filament_preset(const PresetCollection& filaments,
                                             const std::string&      vendor,
                                             const std::string&      brand_name,
                                             const std::string&      base_type);

protected:
    void on_printer_connected(const std::string& dev_id) override;

private:
    // One reading of the printer's slots, made without the preset bundle or the device page so that
    // it can run on any thread.
    struct SlotReading
    {
        MoonrakerDeviceInfo            device;
        std::optional<int>             loaded_slot; // See parse_loaded_slot(); only for a K1-family board
        std::vector<CFSSlot>           slots;
        int                            box_count = 0;
        std::optional<FilamentReading> base; // Set when the base agent's sources stand in for the CFS
    };
    static SlotReading read_slots(const MoonrakerDeviceInfo& device);
    // Matches the slots to presets and shows them; main thread only.
    bool apply_slots(const SlotReading& reading);
    // Reads the slots in the background and shows them. Safe to call from any thread.
    void refresh_slots_async(const std::string& dev_id);

    // Tells the device page whether the box is changing filament; main thread only.
    void report_filament_change(const std::string& dev_id);
    bool is_changing_filament(const std::string& dev_id) const;

    // Tells the user why a slot's tag is not read again. Safe to call from any thread.
    void report_refused_refresh(const std::string& dev_id, SlotRefresh reason);

    // Tells the device page which slot feeds the toolhead.
    void report_loaded_slot(int loaded_slot);

    // Whether the last filament sync found a K1-family board's box, the only CFS this agent knows
    // how to command. Other boards may publish a `box` object too, but none has been tried.
    std::atomic<bool> can_command_box{false};

    // Counts slot readings, so that one overtaken by a newer reading is dropped
    std::atomic<uint64_t> slot_read{0};

    // The printers running a Load or Unload this agent sent
    std::set<std::string> changing_filament;
    mutable std::mutex    changing_mutex;
};

} // namespace Slic3r

#endif
