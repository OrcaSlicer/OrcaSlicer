#ifndef __QIDI_PRINTER_AGENT_HPP__
#define __QIDI_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "bambu_networking.hpp"

#include <atomic>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r {

class PresetCollection;

class QidiPrinterAgent : public MoonrakerPrinterAgent
{
public:
    explicit QidiPrinterAgent(std::string log_dir);
    ~QidiPrinterAgent() override = default;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    // Override filament sync (Qidi-specific implementation)
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    int connect_printer(const PrinterConnectionParams& params) override;
    // Refuses to start while the printer is busy, then prints through the Moonraker base
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    std::vector<PrinterSendOption> get_send_options(const std::string& dev_id) const override;

    // Whether a print may be started while Klipper's print_stats is in this state
    static bool is_ready_to_print(const std::string& print_state);
    // The G-code script sent before print start: the Box mapping from build_tool_slot_script(), then the bed leveling
    // and polar cooler options. has_leveling_macros says whether the printer defines the G31 and G32 macros, and
    // has_polar_cooler whether its firmware can drive a polar cooler, fitted or not
    static std::string build_print_script(const PrintParams& params, bool has_leveling_macros, bool has_polar_cooler);
    // The printer's own polar cooler setting from a notify_proc_stat_update, or nothing when the message has none
    static std::optional<bool> polar_cooler_setting(const nlohmann::json& stats);

    // Builds the SAVE_VARIABLE lines that turn the printer's Use QIDI Box on or off for the print dialog's mapping
    // and make each T<n> macro load the Box slot picked for filament n.
    // ams_mapping holds each filament's Box slot, ams_mapping2 the ams_id and slot_id that mark the external spool
    static std::string build_tool_slot_script(const std::string& ams_mapping, const std::string& ams_mapping2);
    // Builds the body of Moonraker's print start for an uploaded file, naming the plate to print when it is a 3MF
    static nlohmann::json print_start_request(const PrintParams& params, const std::string& filename);
    // True when a preset name without its "@<printer>" suffix is the filament name a Box slot reports (e.g. "QIDI PETG Tough")
    // and the preset's filament_type is the slot's raw type (e.g. "PETG-CF")
    static bool preset_matches_slot(const std::string& preset_name,
                                    const std::string& preset_type,
                                    const std::string& slot_name,
                                    const std::string& slot_type);
    // The filament_id of the visible preset for a spool, or "" if none: the preset named after its filament, then the
    // Qidi setting id, then a preset of its raw type (e.g. "PETG-CF"), then one of its normalized type (e.g. "PETG")
    static std::string find_filament_id(const PresetCollection& filaments,
                                        const std::string&      filament_name,
                                        const std::string&      raw_type,
                                        const std::string&      type,
                                        const std::string&      setting_id);

    // The filament newer firmware reports for the external spool
    struct ExternalSpool
    {
        std::string              name;   // Vendor and product, e.g. "QIDI ABS Rapido"; empty when either is missing
        std::string              type;   // Raw type, e.g. "ABS" or "PETG-CF"
        std::vector<std::string> colors; // "#RRGGBB" values, in order
    };
    // Reads the external spool from a printer objects query that includes multi_color_controller's "extra" object.
    // Returns false when the firmware reports no external spool or no material for it.
    static bool parse_external_spool(const nlohmann::json& status, ExternalSpool& spool);

protected:
    // Sends build_print_script() and the timelapse choice, then starts the print through Moonraker
    bool print_uploaded_file(const PrintParams& params, const std::string& filename, const WasCancelledFn& cancel_fn) override;
    void add_print_capabilities(nlohmann::json& print) const override;
    void on_proc_stats(const nlohmann::json& stats) override;
    std::string chamber_light() const override { return "output_pin caselight"; }
    std::string ams_unit_name(int ams_id) const override { return "Qidi Box " + std::to_string(ams_id + 1); }

private:
    bool set_timelapse_enabled(bool enabled, std::string& error, const WasCancelledFn& cancel_fn) const;

    // The printer's polar cooler setting, refreshed by the status stream and read from the UI thread. The cooler is an
    // accessory the firmware can't detect, so this setting is the only sign of whether to offer it
    std::atomic<bool> m_polar_cooler_enabled{false};
    // Printer capabilities, refreshed by the filament sync and read from the UI thread
    std::atomic<bool> m_polar_cooler{false};
    std::atomic<bool> m_leveling_macros{false};
    std::atomic<bool> m_timelapse{false};

    struct QidiFilamentDict
    {
        std::map<int, std::string> colors;
        std::map<int, std::string> filaments;
    };

    // Qidi-specific methods
    bool fetch_slot_info(const std::string&          base_url,
                         const std::string&          api_key,
                         const QidiFilamentDict&     dict,
                         const std::string&          series_id,
                         std::vector<AmsTrayData>&   trays,
                         std::optional<AmsTrayData>& external_spool,
                         int&                        box_count,
                         std::string&                error);
    // find_filament_id in the loaded presets, falling back to the generic preset of the spool's type
    std::string resolve_filament_id(const std::string& filament_name,
                                    const std::string& raw_type,
                                    const std::string& type,
                                    const std::string& setting_id) const;
    bool fetch_filament_dict(const std::string& base_url, const std::string& api_key, QidiFilamentDict& dict, std::string& error) const;
    std::string normalize_filament_type(const std::string& filament_type);
    std::string infer_series_id(const std::string& model_id, const std::string& dev_name);
    std::string normalize_model_key(std::string value);

    // Static helpers
    static void parse_ini_section(const std::string& content, const std::string& section_name, std::map<int, std::string>& result);
    static void parse_filament_sections(const std::string& content, std::map<int, std::string>& result);
    static std::string map_filament_type_to_setting_id(const std::string& filament_type);
};

} // namespace Slic3r

#endif
