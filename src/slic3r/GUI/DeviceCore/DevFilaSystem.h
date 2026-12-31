#pragma once
#include "libslic3r/CommonDefs.hpp"
#include <nlohmann/json.hpp>

#include "DevDefs.h"
#include "DevFilaAmsSetting.h"
#include "DevFilaSwitch.h"
#include "DevUtil.h"

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <optional>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <wx/string.h>
#include <wx/colour.h>

#define HOLD_COUNT_MAX          3

namespace Slic3r
{
class DynamicPrintConfig;
class MachineObject;
struct DevFilamentDryingPreset;

/**
 * DevAmsTray - Represents a single filament tray/slot in an AMS unit or virtual tray.
 *
 * Data Population:
 * ================
 * This class is used in two contexts with different population paths:
 *
 * 1. AMS Trays (within DevFilaSystem):
 *    NetworkAgent → MachineObject::parse_json() → DevFilaSystemParser::ParseOpcp()
 *
 * 2. Virtual Trays (MachineObject::vt_slot for external/manual filament):
 *    NetworkAgent → MachineObject::parse_json() → MachineObject::parse_vt_tray()
 *
 * Key Fields Used by build_filament_ams_list():
 * - setting_id: Filament preset identifier (tray_info_idx from printer)
 * - tag_uid: RFID tag unique ID for identifying filament spools
 * - m_fila_type: Filament material type (e.g., "PLA", "ABS", "PETG")
 * - color: Hex color string without '#' prefix (e.g., "FF0000")
 * - cols: Multi-color component list for gradient/multi-color filaments
 * - ctype: Color type indicator
 * - is_exists: Whether filament is currently loaded in the tray
 */
class DevAmsTray
{
public:
    DevAmsTray(std::string tray_id)
    {
        is_bbl = false;
        id = tray_id;
    }

    std::string              id;
    std::string              tag_uid;             // tag_uid
    std::string              setting_id;          // tray_info_idx, map to the filament_id
    std::string              filament_setting_id; // setting_id
    std::string              m_fila_type;
    std::string              sub_brands;
    std::string              color;
    std::vector<std::string> cols;
    std::string              weight;
    std::string              diameter;
    std::string              temp;
    std::string              time;
    std::string              bed_temp_type;
    std::string              bed_temp;
    std::string              nozzle_temp_max;
    std::string              nozzle_temp_min;
    std::string              xcam_info;
    std::string              uuid;
    int                      ctype    = 0;
    float                    k        = 0.0f; // k range: 0 ~ 0.5
    float                    n        = 0.0f; // k range: 0.6 ~ 2.0
    int                      cali_idx = -1;   // - 1 means default

    wxColour        wx_color;
    bool            is_bbl;
    bool            is_exists = false;
    bool            is_empty = false;  // Explicitly reported as having no filament.
    bool            is_slot_placeholder = false;  // Orca: True for synthetic topology slots or empty reported trays
    // An OPCP printer's read of the slot's spool tag (rfid_state): "reading", "done", or "" before any.
    std::string     rfid_state;
    int             hold_count = 0;
    int             remain = 0;         // filament remain: 0 ~ 100
    bool            is_remain_measured = false; // Orca: the agent vouches for `remain` whatever the spool's tag

public:
    // operators
    bool operator==(DevAmsTray const& o) const
    {
        return id == o.id && m_fila_type == o.m_fila_type && filament_setting_id == o.filament_setting_id &&
               color == o.color && is_empty == o.is_empty;
    }
    bool operator!=(DevAmsTray const& o) const { return !operator==(o); }

    // setters
    void reset();
    void UpdateColorFromStr(const std::string& color);
    void UpdateEmptyState(bool material_fields_present, bool classify_empty);
    void set_hold_count() { hold_count = HOLD_COUNT_MAX; }

    // getter
    bool is_tray_info_ready() const;
    bool is_unset_third_filament() const;
    // A listed slot is present even when empty, so is_exists alone does not mean loaded.
    bool has_spool() const { return is_exists && !is_empty; }
    // Whether a filament sync leaves the project's filament at this slot's position.
    bool keeps_project_filament(bool is_bbl_vendor) const;
    // Writes both answers into the slot's config, as PresetBundle::sync_ams_list() reads them.
    void write_sync_flags(DynamicPrintConfig& slot_config, bool is_bbl_vendor) const;
    // Whether `remain` is a real reading. A Bambu printer only estimates it for a spool whose RFID
    // tag gives the spool's weight; any other spool needs an agent that declares its level measured.
    bool is_remain_known() const;

    wxColour    get_color()  const { return decode_color(color); };

    std::string get_display_filament_type() const;
    std::string get_filament_type();

    // static
    static wxColour decode_color(const std::string& color);

    std::optional<DevFilamentDryingPreset> get_ams_drying_preset() const;
};

/**
 * Ensure the virtual-tray vector can address the slot for a virtual tray id. The slot's index is
 * `VIRTUAL_TRAY_MAIN_ID - tray_id` and placeholder entries carry id = VIRTUAL_TRAY_MAIN_ID - index.
 * Existing entries are left untouched, so a slot already populated with reported filament data
 * keeps it; callers then assign the reported tray at index `VIRTUAL_TRAY_MAIN_ID - tray_id`.
 * Appended placeholders are marked `is_slot_placeholder`, so consumers can tell a synthetic
 * topology filler from a spool the printer actually reported (overwriting the entry clears it).
 */
void grow_virtual_tray_slots(std::vector<DevAmsTray>& slots, std::size_t tray_id);

/**
 * DevAms - Represents a single AMS (Automatic Material System) unit.
 *
 * An AMS unit is a physical hardware component that holds multiple filament trays.
 * Different printer models support different AMS variants with varying slot counts
 * and capabilities.
 *
 * Data Population:
 * ================
 * Populated by DevFilaSystemParser from printer JSON messages received via NetworkAgent.
 *
 * Key Properties:
 * - m_ams_id: Unique identifier for this AMS unit (string, typically "0", "1", etc.)
 * - m_ext_id: Which extruder this AMS is connected to (for multi-extruder setups)
 * - m_trays: Map of tray IDs to DevAmsTray pointers containing filament data
 *
 * AMS Type Variants:
 * - AMS (type 1): Standard 4-slot AMS with humidity control
 * - AMS_LITE (type 2): Simplified version
 * - N3F/N3S (types 3,4): Newer variants with different humidity/drying support
 */
class DevAms
{
    friend class DevFilaSystemParser;
public:
    using AmsType = DevAmsType;
    static constexpr AmsType EXT_SPOOL = DevAmsType::EXT_SPOOL;
    static constexpr AmsType AMS = DevAmsType::AMS;
    static constexpr AmsType AMS_LITE = DevAmsType::AMS_LITE;
    static constexpr AmsType N3F = DevAmsType::N3F;
    static constexpr AmsType N3S = DevAmsType::N3S;
    static constexpr AmsType ZMULTI_A = DevAmsType::ZMULTI_A;
    static constexpr AmsType ZMULTI_B = DevAmsType::ZMULTI_B;

public:

    enum class DryCtrlMode : int
    {
        Off = 0,
        OnTime = 1,
        OnHumidity = 2,
    };

    enum class DryStatus : char
    {
        Off = 0,
        Checking = 1,
        Drying = 2,
        Cooling = 3,
        Stopping = 4,
        Error = 5,
        CannotStopHeatOutofControl = 6,
        PrdTesting = 7,
    };

    enum class DrySubStatus
    {
        Off = 0,
        Heating = 1,
        Dehumidify = 2,
    };

    enum class DryFanStatus : char
    {
        Off = 0,
        On = 1,
    };

    enum class CannotDryReason : int
    {
        TaskOccupied = 0,
        InsufficientPower = 1,
        AmsBusy = 2,
        ConsumableAtAmsOutlet = 3,
        InitiatingAmsDrying = 4,
        NotSupportedIn2dMode = 5,
        DryingInProgress = 6,
        Upgrading = 7,
        InsufficientPowerNeedPluginPower = 8,
        FilamentAtAmsOutletManualUnload = 10,
    };

    struct DrySettings
    {
        std::string dry_filament;
        int dry_temp = -1; // -1 means invalid
        int dry_hour = -1; // -1 means invalid, hours
    };

public:
    DevAms(const std::string& ams_id, int extruder_id, AmsType type);
    DevAms(const std::string& ams_id, int nozzle_id, int type);
    ~DevAms();

public:
    std::string GetAmsId() const { return m_ams_id; }
    wxString    GetDisplayName() const; // display

    void     SetAmsType(int type) { m_ams_type = (AmsType)type; }
    void     SetAmsType(AmsType type) { m_ams_type = type; }
    AmsType  GetAmsType() const { return m_ams_type; }

    // exist or not
    bool  IsExist() const { return m_exist; }

    // rack AMS (H3C AMS-3H / AMS-3P)
    bool  IsRackAms() const { return m_ams_type == ZMULTI_A || m_ams_type == ZMULTI_B; }
    // bit index of a slot in tray_exist/reading/read_done bits (Bambu Studio DevAms::GetTrayId), -1 if unknown
    int   GetTrayId(int slot_id) const;

    // the rack's own AMS, whose slot n feeds hotend n: a rack AMS on the main extruder, or on 0xE with no
    // filament switch installed
    bool  IsRackConnected() const { return m_rack_connected; }

    // slots
    int   GetSlotCount() const;
    // The sidebar keeps four entries per ordinary AMS, but rack units can have more than four slots.
    int   GetSidebarTrayId(int slot_id) const { return IsRackAms() ? GetTrayId(slot_id) : std::stoi(m_ams_id) * 4 + slot_id; }
    DevAmsTray* GetTray(const std::string& tray_id) const;
    const std::map<std::string, DevAmsTray*>& GetTrays() const { return m_trays; }

    // installed on the extruder
    int   GetExtruderId() const { return m_ext_id; }

    // Extruders this AMS can currently feed. Without a Filament Track Switch installed this
    // is the single {m_ext_id}; with the switch installed the device binds it to both extruders.
    const std::set<int>& GetBindedExtruderSet() const { return m_binded_extruder_set; }

    // The bound extruder when exactly one is bound, empty otherwise. Used to attribute an AMS
    // to a single extruder on printers without the switch.
    std::optional<int> GetUniqueBindedExtruderId() const
    {
        return m_binded_extruder_set.size() == 1 ? std::optional<int>(*m_binded_extruder_set.begin()) : std::nullopt;
    }

    // The tools lane `slot_id` reaches. A unit described by an OPCP manifest names a tool per lane
    // when its lanes go to different tools; every other lane reaches the unit's bound extruders.
    std::set<int> GetLaneTools(int slot_id) const;

    // The one tool a slot's filament is filed under for slicing: its lane's tool, the route of a
    // switched unit when the lane reaches several, else the first it reaches. None while the unit's
    // tools are unknown, as for a unit an OPCP printer has not described yet.
    std::optional<int> GetSlotTool(int slot_id) const;

    // The nozzle each lane feeds as its tool's addr_id, one entry per lane, -1 for a lane that
    // reaches every nozzle of its tool; empty when no lane names a nozzle.
    const std::vector<int>& GetLaneNozzles() const { return m_lane_nozzles; }

    // For a unit behind a switch on an OPCP printer, the tool the switch routes it to now (tool_now).
    std::optional<int> GetRoutedTool() const { return m_routed_tool; }

    // Which switch input track (A/B) feeds this AMS, set only when a Filament Track Switch is installed.
    std::optional<DevFilaSwitch::SwitchPos> GetSwitcherPos() const { return m_binded_switcher_pos; }

    // temperature and humidity
    float GetCurrentTemperature() const { return m_current_temperature; }

    bool  SupportHumidity() const { return (m_ams_type == AMS) || (m_ams_type == N3F) || (m_ams_type == N3S);}
    int   GetHumidityLevel() const { return m_humidity_level; }
    int   GetHumidityPercent() const { return m_humidity_percent; }

    bool  SupportDrying() const { // Studio DevAms::SupportDrying - a rack AMS dries when one of its zones can
        if (m_ams_type == DevAmsType::N3F || m_ams_type == DevAmsType::N3S) return true;
        if (m_ams_type == DevAmsType::ZMULTI_A || m_ams_type == DevAmsType::ZMULTI_B) {
            for (const auto& kv : m_zones) { if (kv.second.SupportDrying()) return true; }
        }
        return false;
    }
    int   GetLeftDryTime() const { return m_left_dry_time.value_or(0); }
    // Whether the unit reported dry_time at all: a Printer may dry without a countdown
    // (OPCP 06, Units).
    bool  HasDryTime() const { return m_left_dry_time.has_value(); }

    // Studio devAmsTypeUtil::CanAutoRetract - an external spool or a rack AMS cannot pull its filament back out
    bool  CanAutoRetract() const { return m_ams_type != EXT_SPOOL && !IsRackAms(); }

    // remote drying control
    bool IsSupportRemoteDry(const MachineObject* obj) const;
    // The drying temperatures the unit takes, lowest and highest in °C: an OPCP unit's from its
    // manifest entry, a Bambu dryer's from its model; none for a unit that does not dry.
    std::optional<std::pair<int, int>> GetDryTempRange() const;
    // The Bambu model whose drying presets suggest a temperature and time for this unit. An OPCP
    // dryer has no model of its own and takes the AMS 2 Pro's, a dryer of 45 to 65 °C, held within
    // its own range.
    DevAmsType GetDryPresetType() const;
    std::optional<DryStatus> GetDryStatus() const { return m_dry_status; };
    std::optional<DrySubStatus> GetDrySubStatus() const { return m_dry_sub_status; }
    std::optional<DryFanStatus> GetFan1Status() const { return m_dry_fan1_status; }
    std::optional<DryFanStatus> GetFan2Status() const { return m_dry_fan2_status; }
    std::optional<std::vector<CannotDryReason>> GetCannotDryReason() const { return m_dry_cannot_reasons; }
    std::optional<DrySettings> GetDrySettings() const { return m_dry_settings; };
    // Whether Stop is offered for the unit's drying: an OPCP unit's while it checks, dries or has failed
    // (its dry_status, OPCP 06, Units), every other unit's whenever it is not off or cooling down.
    bool CanStopDrying(const MachineObject* obj) const;

    // The hardware serial an OPCP printer's topology gives the unit, empty when it has none. The
    // same ams_id with another serial is another unit (OPCP 06, Units).
    const std::string& GetSerial() const { return m_serial; }

    bool AmsIsDrying();

    // per-zone environment / dryer info ("zone_info"), ported from Bambu Studio DevAms::DevAmsZone
    struct DevAmsZone
    {
        int zone_id = -1;
        std::set<int> zone_slots;
        float current_temperature = INVALID_AMS_TEMPERATURE;
        int humidity_level = -1;   // 0-5, larger means drier
        int humidity_percent = -1; // 0-100, -1 invalid
        int left_dry_time = 0;     // minutes
        std::optional<DryStatus> dry_status;
        std::optional<DrySubStatus> dry_sub_status;
        std::optional<DryFanStatus> dry_fan1_status;
        std::optional<DryFanStatus> dry_fan2_status;
        std::optional<std::vector<CannotDryReason>> dry_cannot_reasons;
        std::optional<DrySettings> dry_settings;
        std::string info;
        bool SupportDrying() const { return zone_slots.size() == 2; } // Studio: a dryer zone holds two slots
    };
    const std::map<int, DevAmsZone>& GetZones() const { return m_zones; }
    const DevAmsZone* FindZoneBySlot(int slot_id) const;
    const DevAmsZone* FindDryZone() const; // the first drying zone
    const DevAmsZone* FindEnvZone() const; // the first non-drying zone (the ambient sensor)

private:
    AmsType       m_ams_type = AmsType::AMS;
    std::string   m_ams_id;
    std::string   m_display_name; // Orca: set by printer agents for their own units, replaces the type-based name
    int           m_ext_id;//extruder id
    // Orca: pull-mode / multi-vendor agent model — keeps the legacy single m_ext_id for existing
    // consumers and carries the switch-aware binding alongside it. Without a Filament Track Switch
    // the set is {m_ext_id}; with one installed the device binds both extruders and records which
    // input track (A/B) feeds this AMS.
    std::set<int> m_binded_extruder_set;
    std::optional<DevFilaSwitch::SwitchPos> m_binded_switcher_pos;
    std::vector<int>   m_lane_tools;  // one tool per lane, from an OPCP manifest's lane_feeds; empty otherwise
    std::vector<int>   m_lane_nozzles; // one nozzle addr_id per lane, from an OPCP manifest's lane_nozzles; empty otherwise
    std::optional<int> m_routed_tool; // an OPCP switched unit's tool_now
    std::string        m_serial;      // an OPCP unit's topology sn
    bool          m_exist = false;
    bool          m_rack_connected = false; // see IsRackConnected()

    // slots and trays
    std::map<std::string, DevAmsTray*> m_trays;//id -> DevAmsTray*

    // temperature and humidity
    float  m_current_temperature = INVALID_AMS_TEMPERATURE; // the temperature
    int    m_humidity_level = 5; // AmsType::AMS
    int    m_humidity_percent = -1; // N3F N3S, the percentage, -1 means invalid. eg. 100 means 100%
    std::optional<int> m_left_dry_time;

    // see is_support_remote_dry
    std::optional<DryStatus> m_dry_status;
    std::optional<DrySubStatus> m_dry_sub_status;
    std::optional<DryFanStatus> m_dry_fan1_status;
    std::optional<DryFanStatus> m_dry_fan2_status;
    std::optional<std::vector<CannotDryReason>> m_dry_cannot_reasons;
    std::optional<DrySettings> m_dry_settings;
    std::map<int, DevAmsZone> m_zones;
    // An OPCP unit whose topology entry has dryer true: its dry_temp_min and dry_temp_max.
    std::optional<std::pair<int, int>> m_opcp_dry_range;
};

// A unit as an OPCP printer's manifest topology describes it (OPCP 06, Units): what the unit is and
// which tools it reaches. The unit's entry in status ams says what is in it now.
struct DevTopologyUnit
{
    int              ams_id     = -1;
    std::string      sn;         // the hardware serial, empty when the unit has none
    std::string      model;
    std::string      unit_name;
    int              lane_count = 0;
    std::vector<int> feeds;      // the tools the unit reaches
    std::vector<int> lane_feeds; // a tool per lane when the lanes go to different tools, else empty
    // The addr_id each lane feeds on its tool, one entry per lane, with -1 for a lane that reaches every
    // nozzle of its tool; empty when no lane names a nozzle.
    std::vector<int> lane_nozzles;
    // A unit that dries its filament, with the drying temperatures it takes in °C.
    bool             dryer        = false;
    int              dry_temp_min = 0;
    int              dry_temp_max = 0;
    bool             rfid         = false; // the unit reads spool tags
};

/**
 * DevFilaSystem - Central manager for all AMS-related data on a printer.
 *
 * This class owns and manages the hierarchy of AMS units (DevAms) and their trays (DevAmsTray).
 * It provides the primary interface for querying filament/AMS state used by the GUI.
 *
 * Data Flow Architecture:
 * =======================
 *   Printer Device (sends status via MQTT/LAN)
 *       ↓
 *   NetworkAgent (receives JSON, invokes registered callbacks)
 *       ↓
 *   MachineObject::parse_json() (delegates to DevFilaSystemParser)
 *       ↓
 *   DevFilaSystemParser::ParseOpcp() (populates this DevFilaSystem instance)
 *       ↓
 *   GUI functions like build_filament_ams_list() read from here
 *
 * Key Methods:
 * - GetAmsList(): Returns map of all AMS units (ams_id -> DevAms*)
 * - GetAmsTray(): Retrieves specific tray by AMS ID and tray ID
 * - HasAms(): Checks if any AMS units are connected
 *
 * Ownership:
 * - Owned by MachineObject (m_fila_system member)
 * - Owns all DevAms instances which in turn own DevAmsTray instances
 *
 * Note: This class does NOT directly communicate with NetworkAgent.
 * It is a passive data store populated by the parsing layer.
 */
class DevFilaSystem
{
    friend class DevFilaSystemParser;
public:
    DevFilaSystem(MachineObject* owner) { m_owner = owner;};
    ~DevFilaSystem();

public:
    MachineObject* GetOwner() const { return m_owner; }

    bool        HasAms() const { return !amsList.empty(); }
    bool        IsAmsSettingUp() const;

    /* ams */
    DevAms*                         GetAmsById(const std::string& ams_id) const;
    std::map<std::string, DevAms*, NumericStrCompare>& GetAmsList() { return amsList; }
    int                             GetAmsCount() const { return amsList.size(); }

    /* tray*/
    DevAmsTray* GetAmsTray(const std::string& ams_id, const std::string& tray_id) const;
    void        CollectAmsColors(std::vector<wxColour>& ams_colors) const;

    // Map a slot's key -> {ams_id, slot_id}: a spool holder's virtual tray id, or opcp_slot_key() of a
    // unit's slot.
    std::map<int, DevAmsSlotId> GetTrayIndexMap();
    // reverse of GetTrayIndexMap; -1 when not found
    int GetTrayIdByAmsSlotId(int ams_id, int slot_id);
    int GetCalibrationTrayId(int ams_id, int slot_id);

    // extruder
    int  GetExtruderIdByAmsId(const std::string& ams_id) const;

    // nozzle: untranslated flow-type string of the extruder bound to this ams (for blacklist matching)
    std::string GetNozzleFlowStringByAmsId(const std::string& ams_id) const;

    /* AMS settings*/
    DevAmsSystemSetting& GetAmsSystemSetting() { return m_ams_system_setting; }
    std::optional<bool>  IsDetectOnInsertEnabled() const { return m_ams_system_setting.IsDetectOnInsertEnabled(); };
    bool                 IsDetectOnPowerupEnabled() const { return m_ams_system_setting.IsDetectOnPowerupEnabled(); }
    bool                 IsDetectRemainEnabled() const { return m_ams_system_setting.IsDetectRemainEnabled(); }
    bool                 IsAutoRefillEnabled() const { return m_ams_system_setting.IsAutoRefillEnabled(); }

    std::weak_ptr<DevAmsSystemFirmwareSwitch> GetAmsFirmwareSwitch() const { return m_ams_firmware_switch;}

    // filament change steps
    // The exact change-step sequence reported by the AMS (ams.cfs). Empty on current firmware,
    // which leaves the legacy hardcoded/ams_status_sub step handling in effect.
    const std::vector<DevFilamentStep>& GetFilamentChangeSteps() const { return m_filament_change_steps; }

    // OPCP: the units the latest manifest's topology describes, by ams_id. The printer sends a new
    // manifest before any status that depends on it (OPCP 06, Topology changes).
    void SetTopologyUnits(std::map<int, DevTopologyUnit> units) { m_topology_units = std::move(units); }
    const DevTopologyUnit* GetTopologyUnit(int ams_id) const;
    const std::map<int, DevTopologyUnit>& GetTopologyUnits() const { return m_topology_units; }

    // Canonical ams.backup_groups: refill candidate slots by tool index (0 = T0). The slots are
    // unordered hints; an empty map means no candidate groups are reported (or they were cleared).
    const std::map<int, std::vector<DevAmsSlotId>>& GetBackupGroups() const { return m_backup_groups; }
    bool HasBackupGroups() const { return !m_backup_groups.empty(); }

    // A slot's name by its unit's position among the printer's units: a letter and the lane number
    // for each of the first 26 units (A5), then the unit's number and the lane (27-3). Empty when no
    // unit has `ams_id`. Non-Bambu printers name their slots this way, whatever a unit's width.
    wxString GetSlotLabelByPosition(int ams_id, int slot_id) const;
    // The unit's own part of those names: its letter (A), or its number past the 26th unit (27).
    wxString GetUnitLabelByPosition(int ams_id) const;

public:
    // ctrls
    int  CtrlAmsReset() const;

    // crtl
    int  CtrlAmsStartDryingHour(int ams_id, std::string filament_type, int tag_temp, int tag_duration_hour, bool rotate_tray, int cooling_temp, bool close_power_conflict = false,
                                std::optional<int> zone_id = std::nullopt) const; // zone_id (Studio DevDryer::FillCommandTarget)
    int  CtrlAmsStopDrying(int ams_id) const;

public:
    static bool IsBBL_Filament(std::string tag_uid);

    // For a printer that reports an external spool per hotend (spools besides main and deputy, e.g. 247 to 255 on a
    // direct-connected rack): the ids of the spools that feed a hotend now, by the feed the printer reports for each
    // hotend, highest id first (255 belongs to hotend 1). A spool no hotend is fed from is left out, as Bambu Studio
    // does. A printer without a direct-connected rack that still reports extra spools gets all of them.
    // std::nullopt when the printer reports only main and deputy spools.
    std::optional<std::vector<std::string>> GetMappableExtSpoolIds() const;

private:
    MachineObject* m_owner;

    /* ams properties */
    int  m_ams_cali_stat = 0;

    // Change-step sequence reported by the AMS (ams.cfs); empty when firmware doesn't send it.
    std::vector<DevFilamentStep> m_filament_change_steps;

    std::map<int, DevTopologyUnit> m_topology_units;

    // Canonical ams.backup_groups, keyed by tool index (0 = T0).
    std::map<int, std::vector<DevAmsSlotId>> m_backup_groups;

    std::map<std::string, DevAms*, NumericStrCompare> amsList;// key: ams[id], start with 0

    DevAmsSystemSetting m_ams_system_setting{ this };
    std::shared_ptr<DevAmsSystemFirmwareSwitch> m_ams_firmware_switch = DevAmsSystemFirmwareSwitch::Create(this);
};// class DevFilaSystem


/**
 * DevFilaSystemParser - Parses printer JSON messages to populate DevFilaSystem.
 *
 * This is the bridge between NetworkAgent's raw JSON data and the structured
 * DevFilaSystem/DevAms/DevAmsTray hierarchy.
 *
 * Called from MachineObject::parse_json() when AMS-related fields are present
 * in printer status messages received via MQTT or LAN communication.
 *
 * @see MachineObject::parse_json() - Entry point for JSON parsing
 * @see DevFilaSystem - Target data structure
 */
class DevFilaSystemParser
{
public:
    // Reads the units of an OPCP manifest's capabilities.topology (OPCP 06, Topology). Anything but an
    // object describes no unit.
    static void ParseTopology(const nlohmann::json& topology, DevFilaSystem* system);
    static void ParseOpcpDrying(const nlohmann::json& unit_json, DevAms* curr_ams);

    // An OPCP printer's units and slots (OPCP 06).
    static void ParseOpcp(const nlohmann::json& print_json, MachineObject* obj, DevFilaSystem* system, bool key_field_only,
                          bool consume_tray_holds = true);

private:
    static void ParseOpcpTrays(const nlohmann::json& trays_json, DevAms* curr_ams, const std::string& ams_id,
                               int lane_count, bool consume_tray_holds = true);
};

struct DevFilamentDryingPreset
{
    std::string filament_id;

    std::unordered_set<DevAmsType> ams_limitations; // only use ams types in the set
    std::unordered_map<DevAmsType, float> filament_dev_ams_drying_time_on_idle; // hour
    std::unordered_map<DevAmsType, float> filament_dev_ams_drying_temperature_on_idle;
    std::unordered_map<DevAmsType, float> filament_dev_ams_drying_time_on_print; // hour
    std::unordered_map<DevAmsType, float> filament_dev_ams_drying_temperature_on_print;
    float filament_dev_drying_cooling_temperature = 0.0f;
    float filament_dev_drying_softening_temperature = 0.0f;
    float filament_dev_ams_drying_heat_distortion_temperature = 0.0f;
};

}// namespace Slic3r
