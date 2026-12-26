#pragma once
#include <cassert>
#include <optional>
#include <string>
#include <unordered_map>
#include "libslic3r/CommonDefs.hpp"

#include <nlohmann/json.hpp>
#include <vector>
#include <wx/string.h>

#include "DevDefs.h"
#include <cmath>

namespace Slic3r
{

//Previous definitions
class MachineObject;
class DevExtderSystem;

struct DevAmsSlotInfo
{
    std::string ams_id;
    std::string slot_id;

public:
    bool operator!=(const DevAmsSlotInfo& other) const { return !(*this == other); }
    bool operator==(const DevAmsSlotInfo& other) const { return ams_id == other.ams_id && slot_id == other.slot_id;}
};

enum DevExtderSwitchState
{
    ES_IDLE = 0,
    ES_BUSY,
    ES_SWITCHING,
    ES_SWITCHING_FAILED
};

class DevExtder
{
    friend class MachineObject;
    friend class ExtderSystemParser;
public:
    DevExtder(DevExtderSystem* owner/*should not be nullptr*/, int id = -1) : system(owner), m_ext_id(id){};

public:
    // Ext
    int  GetExtId() const { return m_ext_id; }

    // display
    wxString GetDisplayLoc() const;
    wxString GetDisplayName() const;

    // installed nozzle info
    bool           HasNozzleInstalled() const = delete;//{ return m_has_nozzle; }

    int            GetNozzleId() const { return m_current_nozzle_id; }
    int            GetTargetNozzleId() const = delete;//{ return m_target_nozzle_id; }
    NozzleType     GetNozzleType()     const;
    NozzleFlowType GetNozzleFlowType() const;
    float          GetNozzleDiameter() const;

    // temperature
    float GetCurrentTemp() const { return m_cur_temp; }
    float GetTargetTemp() const { return m_target_temp; }

    // filament
    bool             HasFilamentInExt() const { return m_ext_has_filament; }
    bool             HasFilamentInBuffer() const = delete; //{ return m_buffer_has_filament; }  
    bool             HasFilamBackup() const { return !m_filam_bak.empty(); }
    std::vector<int> GetFilamBackup() const { return m_filam_bak; }

    // Decode a filament-backup bit group into { tray_id -> valid }. Bits 0-15 map directly to tray ids,
    // bits 16-23 to single-AMS tray ids 128+, bits 24-27 to AMS-Lite-mixed (N9) tray ids 24-27.
    static std::unordered_map<int, bool> GetBackupStatus(unsigned int fila_back_group);

    // ams binding on current extruder
    const DevAmsSlotInfo& GetSlotPre() const { return m_spre; }
    const DevAmsSlotInfo& GetSlotNow() const { return m_snow; }
    const DevAmsSlotInfo& GetSlotTarget() const { return m_star; }

private:
    void SetExtId(int val) { m_ext_id = val; }

private:
    DevExtderSystem* system = nullptr;

    // extruder id
    int m_ext_id; // 0-right 1-left

    // current nozzle
    bool   m_has_nozzle = false;
    int    m_current_nozzle_id = 0;  // nozzle id now. for some machine, the extruder may have serveral nozzles
    int    m_target_nozzle_id = 0; // target nozzle id

    // temperature
    float  m_cur_temp = 0.0f;
    float  m_target_temp = 0.0f;

    // filament
    bool             m_ext_has_filament = false;
    bool             m_buffer_has_filament = false;
    std::vector<int> m_filam_bak;// the refill filam

    // binded ams
    DevAmsSlotInfo m_spre; // tray_pre
    DevAmsSlotInfo m_snow; // current slot
    DevAmsSlotInfo m_star; // target slot

};

// ExtderSystem is the extruder management system for the device.
// It consists of multiple extruders (Extder) and nozzles. 
// Each extruder can be associated with different nozzles, and the number of extruders 
// does not necessarily equal the number of nozzles. 
// Note: The IDs of extruders and nozzles may not match or correspond one-to-one.
class DevExtderSystem
{
    friend class MachineObject;
    friend class ExtderSystemParser;
public:
    DevExtderSystem(MachineObject* obj);
    ~DevExtderSystem() = default;

public:
    MachineObject* Owner() const { return m_owner; }

    // access extder info
    int GetTotalExtderCount() const { assert(m_extders.size() == m_total_extder_count); return m_total_extder_count; }
    int GetTotalExtderSize() const { return static_cast<int>(m_extders.size()); }
    int GetCurrentExtderId() const { return m_current_extder_id; }
    int GetTargetExtderId() const = delete;//{ return m_target_extder_id; }

    // switching
    DevExtderSwitchState GetSwitchState() const { return m_switch_extder_state; }
    bool IsSwitching() const { return m_switch_extder_state  == DevExtderSwitchState::ES_SWITCHING;};
    bool IsSwitchingFailed() const { return m_switch_extder_state == DevExtderSwitchState::ES_SWITCHING_FAILED; };
    bool CanQuitSwitching() const;
    bool CanRetrySwitching() const { return IsSwitchingFailed(); };

    int CtrlRetrySwitching();
    int CtrlQuitSwitching();

    std::optional<DevExtder> GetCurrentExtder() const;
    std::optional<DevExtder> GetLoadingExtder() const;
    std::optional<DevExtder> GetExtderById(int extder_id) const;
    const std::vector<DevExtder>&  GetExtruders() const { return m_extders;};

    // The OPCP id of the nozzle mounted on each tool, -1 for a tool without one, from the last
    // device.extruder block that passed its checks.
    const std::vector<int>& GetOpcpMountedNozzles() const { return m_opcp_mounted_nozzles; }

    // get nozzle info which is installed on the extruder
    NozzleType     GetNozzleType(int extder_id)     const { return GetExtderById(extder_id) ? GetExtderById(extder_id)->GetNozzleType() : NozzleType::ntUndefine; }
    NozzleFlowType GetNozzleFlowType(int extder_id) const { return GetExtderById(extder_id) ? GetExtderById(extder_id)->GetNozzleFlowType() : NozzleFlowType::NONE_FLOWTYPE;; }
    float          GetNozzleDiameter(int extder_id) const { return GetExtderById(extder_id) ? GetExtderById(extder_id)->GetNozzleDiameter() : 0.0; }
    float          GetNozzleTempCurrent(int extder_id) const { return GetExtderById(extder_id) ? GetExtderById(extder_id)->GetCurrentTemp() : 0.0f; }
    float          GetNozzleTempTarget(int extder_id) const { return GetExtderById(extder_id) ? GetExtderById(extder_id)->GetTargetTemp() : 0.0f; }
    bool           NozzleDiameterMatchesOrUnknown(int extder_id, float target_diameter) const
    {
        float diameter = GetNozzleDiameter(extder_id);
        if (diameter == 0.0f) {
            return true;
        } else {
            return std::fabs(diameter - target_diameter) < 1e-3;
        }
    }

    // get slot info which is connected to the extruder
    std::string GetCurrentAmsId() const;
    std::string GetCurrentSlotId() const;
    std::string GetTargetAmsId() const;

    // filament
    bool IsBusyLoading() const { return m_current_busy_for_loading; }
    int  GetLoadingExtderId() const { return m_current_loading_extder_id; }
    bool HasFilamentBackup() const;
    bool HasFilamentInExt(int exter_id) { return GetExtderById(exter_id) ? GetExtderById(exter_id)->HasFilamentInExt() : false; }

    // Refill candidate groups for one tool: canonical ams.backup_groups when reported, else the
    // legacy per-extruder fila_bak bit groups. Each inner vector is one unordered candidate group.
    std::vector<std::vector<DevAmsSlotId>> GetBackupGroupsForTool(int ext_id) const;

    // List the other AMS slots that back up the given slot within the same filament-backup group,
    // across all extruders. Uses DevFilaSystem::GetTrayIndexMap() to translate backup bits (incl. the
    // A2L/N9 AMS-Lite-mixed trays 24-27) into ams/slot ids.
    std::vector<DevAmsSlotId> GetBackupAmsSlotInGroup(const DevAmsSlotId& ams_slot_id);

protected:
    void  AddExtder(const DevExtder& ext) { m_extders[ext.GetExtId()] = ext; };

private:
    MachineObject* m_owner = nullptr;

    // extruders
    int m_total_extder_count = 1;
    std::vector<DevExtder> m_extders;

    // current extruder and swtching info
    int m_current_extder_id = MAIN_EXTRUDER_ID;

    // switching
    DevExtderSwitchState m_switch_extder_state = DevExtderSwitchState::ES_IDLE;
    int m_target_extder_id = MAIN_EXTRUDER_ID;

    // loading extruder
    bool m_current_busy_for_loading{ false };
    int m_current_loading_extder_id = INVALID_EXTRUDER_ID;

    // The tools come from an OPCP device.extruder block, so the flat status fields only refine
    // tool 0's temperatures (ParseOpcpFlatTemps).
    bool m_tools_from_opcp_block{ false };
    // Each OPCP tool's hnow while bit 3 of its info says a nozzle is mounted, else -1. The tools
    // themselves carry their own number as their nozzle id (ExtderSystemParser::ParseOpcp).
    std::vector<int> m_opcp_mounted_nozzles;
};

// Orca: the toolheads of a printer agent other than Bambu's (a Moonraker toolchanger or IDEX printer), from the
// status report's "toolheads". The extruder system keeps one extruder for these printers, so the send dialog maps
// filaments to a single pool; this only feeds the Device tab's toolhead temperatures and selector.
struct DevToolheadTemp
{
    int id          = 0; // the agent's toolhead index, which set_nozzle_temp and select_extruder take
    int cur_temp    = 0;
    int target_temp = 0;
};

struct DevAgentToolheads
{
    // The most toolheads a report lists and the Device tab shows
    static constexpr int MAX_TOOLHEADS = 15;

    std::vector<DevToolheadTemp> list;
    int                          active_id    = -1;
    DevExtderSwitchState         switch_state = ES_IDLE;

    // Empty when the report has no toolheads
    static DevAgentToolheads Parse(const nlohmann::json& print_json);
    // Whether a switch the PC asked for has ended between two reports: the toolhead changed, the switch stopped, or it failed
    static bool SwitchEnded(const DevAgentToolheads& before, const DevAgentToolheads& after);
};

class ExtderSystemParser
{
public:
    // Reads an OPCP printer's device.extruder (OPCP 04, Tool status). The block is checked first:
    // one that fails changes nothing and returns false, and the previous tools stay. OPCP numbers
    // nozzles freely while a Bambu nozzle id is a place (0x0n on tool n, 0x1n in the rack), so each
    // tool keeps its hnow aside and numbers its own tool: the tool's nozzle is then the nozzle
    // system's entry n, which DevNozzleSystemParser::MountOpcp fills.
    static bool ParseOpcp(const nlohmann::json& extruder_json, DevExtderSystem* system);
    // Tool 0's nozzle temperatures with their decimals from an OPCP report's flat fields, once
    // device.extruder has given the tools.
    static void ParseOpcpFlatTemps(const nlohmann::json& print_json, DevExtderSystem* system);

    // Returns the system to the single tool of a printer that reports no device.extruder, so the
    // flat status fields describe tool 0 again.
    static void ResetToSingleTool(DevExtderSystem* system);
};

};