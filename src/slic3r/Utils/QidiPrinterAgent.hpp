#ifndef __QIDI_PRINTER_AGENT_HPP__
#define __QIDI_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "bambu_networking.hpp"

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
    ~QidiPrinterAgent() override { shutdown(); }

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    // Override filament sync (Qidi-specific implementation)
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    static bool parse_slot_response(const std::string& response_body,
                                    nlohmann::json&    status,
                                    nlohmann::json&    variables,
                                    std::string&       error);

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

    // The heater M141 sets, up to the temperature that macro limits it to on most models. Set through the macro, which on
    // the X-Max 4 also stops the chamber circulation fan.
    static DeviceHeater qidi_chamber_heater() { return {"heater_generic chamber", 65, 0, "M141 S"}; }
    // The first Qidi Box's heater, up to the highest temperature the Box takes
    static DeviceHeater qidi_box_heater() { return {"heater_generic heater_box1", 65}; }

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
    // Saves the Box config picked in the print dialog, then starts the print through Moonraker. Only the LAN print
    // path uploads and starts a print; the cloud/record/sdcard variants are inherited and return
    // ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
    bool print_uploaded_file(const PrintParams& params, const std::string& filename) override;
    std::string chamber_light() const override { return "output_pin caselight"; }
    DeviceHeater              chamber_heater() const override { return qidi_chamber_heater(); }
    std::vector<DeviceHeater> filament_box_heaters() const override { return {qidi_box_heater()}; }
    std::string ams_unit_name(int ams_id) const override { return "Qidi Box " + std::to_string(ams_id + 1); }

private:
    struct QidiFilamentDict
    {
        std::map<int, std::string> colors;
        std::map<int, std::string> filaments;
    };
    // The filament a Box slot reports by name on newer firmware, matched to a preset on the main thread
    struct BoxSlotFilament
    {
        std::string name; // Vendor and product, e.g. "QIDI PETG Tough"
        std::string type; // Raw type before normalize_filament_type, e.g. "PETG-CF"
    };

    // Qidi-specific methods
    bool fetch_slot_info(const ConnectionSettings& connection,
                         const QidiFilamentDict&   dict,
                         const std::string&        series_id,
                         std::vector<AmsTrayData>& trays,
                         std::optional<AmsTrayData>& external_spool,
                         std::optional<BoxSlotFilament>& external_spool_filament,
                         int&                      box_count,
                         std::map<int, BoxSlotFilament>& slot_filaments, // Keyed by slot index
                         std::string&              error);
    bool fetch_filament_dict(const ConnectionSettings& connection, QidiFilamentDict& dict, std::string& error) const;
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
