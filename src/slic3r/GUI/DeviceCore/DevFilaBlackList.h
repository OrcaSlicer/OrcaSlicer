#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>
#include <wx/string.h>
#include <nlohmann/json.hpp>

namespace Slic3r
{
class MachineObject;
struct FilamentBaseInfo;
class DevFilaBlacklist
{
public:
    // Struct-in / struct-out check API that accumulates all matching rules,
    // replacing the earlier out-param, first-match overloads.
    // The per-nozzle dimensions (extruder_id/nozzle_flow/nozzle_diameter), calib_mode and
    // has_filament_switch are currently left unset, so the engine behaves exactly as the
    // old first-match parser for the shipping rule set.
    struct CheckFilamentInfo
    {
        std::string dev_id;
        std::string model_id;

        std::string fila_id;
        std::string fila_type;
        std::string fila_name;
        std::string fila_vendor;

        std::string calib_mode;
        bool has_filament_switch = false;

        std::optional<bool> used_for_print_support;// optional
        std::optional<bool> used_for_print_object;// optional

        int ams_id;
        int slot_id;

        std::optional<int> extruder_id;// optional
        std::optional<std::string> nozzle_flow;// optional
        std::optional<float> nozzle_diameter;// optional

        bool calib_mode_rules_only = false; // check only the rules that name a calib_mode
    };

    struct CheckResultItem
    {
        std::string action;// warning/prohibition
        wxString    info_msg;
        wxString    wiki_url;
    };

    struct CheckResult
    {
        std::map<std::string, std::vector<CheckResultItem>> action_items;
        std::vector<CheckResultItem> get_items_by_action(const std::string& action) const
        {
            auto it = action_items.find(action);
            if (it != action_items.end()) {
                return it->second;
            }
            return std::vector<CheckResultItem>();
        }
    };

public:
    // The config index of the extruder to check a filament against: the one it is sliced for
    // (info.extruder_id), else the one its AMS feeds. An AMS behind a Filament Track Switch feeds both, so
    // the one that suits the filament best is used. physical_extruder_map: config index -> physical id.
    static int get_extruder_idx_to_check(const CheckFilamentInfo& info, const MachineObject& obj,
                                         const std::vector<int>& physical_extruder_map, const FilamentBaseInfo& filament);

    static bool load_filaments_blacklist_config();
    static CheckResult check_filaments_in_blacklist(const CheckFilamentInfo& info);

    struct AutoFlowCaliFilament
    {
        std::string type;
        std::string name;
        std::string vendor;
    };

    // The reason automatic flow dynamics calibration can't run for a print on a printer model, from the
    // prohibitions with calib_mode "auto_pa" (Bambu Studio checks them on its calibration page). Empty unless
    // every filament of the print matches one: with PLA and TPU, the PLA can still be calibrated.
    static wxString GetAutoFlowCaliProhibition(const std::string& model_id, const std::vector<AutoFlowCaliFilament>& filaments);

public:
    static nlohmann::json filaments_blacklist;
};// class DevFilaBlacklist

}// namespace Slic3r
