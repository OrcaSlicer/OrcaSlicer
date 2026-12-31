#pragma once
#include "DevDefs.h"
#include "DevFirmware.h"

#include "libslic3r/CommonDefs.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>

#include "libslic3r/PrintConfig.hpp"
#include <string>
#include <utility>
#include <vector>
#include <optional>
#include <wx/string.h>
#include <map>
#include <memory>

// Device flow-type mapping note (nozzle rack): the device U_FLOW value maps to nvtTPUHighFlow
// (TPU High Flow), so a device-synced TPU-HF rack resolves to nvtTPUHighFlow and the H2C
// change_filament_gcode TPU-kit branch can activate. E_FLOW maps to nvtE3DHighFlow. nvtHybrid is a
// slicer-only sentinel with no device representation, so it stays out of these device flow-type
// conversions.
//
// GetExtruderNozzleInfo (and its ExtruderNozzleInfos aggregate) is intentionally omitted here;
// the SelectMachine slicing-vs-installed nozzle comparison collects its per-extruder NozzleDef
// entries itself (s_get_slicing_extuder_nozzles).

namespace Slic3r
{
    // Previous definitions
   class MachineObject;
   class DevNozzleRack;
using DevAmsSlotId = std::pair<int, int>; // same as DevDefs.h

// Position id of a rack hotend: this base plus its rack address (GetNozzlePosId(), GetNozzleByPosId()).
constexpr int RACK_NOZZLE_POS_BASE = 0x10;

   struct DevNozzle
   {
       friend class DevNozzleSystemParser;
       friend class DevNozzleRack;

   public:
       int             m_nozzle_id = -1;
       NozzleFlowType  m_nozzle_flow = NozzleFlowType::S_FLOW;// 0-common 1-high flow
       NozzleType      m_nozzle_type = NozzleType::ntUndefine;// 0-stainless_steel 1-hardened_steel 5-tungsten_carbide
       float           m_diameter = 0.0f;// unknown until reported by the printer

   public:
       // flow/volume conversions (Standard / High Flow / TPU High Flow / E3D High Flow)
       static NozzleFlowType       ToNozzleFlowType(const NozzleVolumeType& type);
       static NozzleVolumeType     ToNozzleVolumeType(const NozzleFlowType& type);

       static wxString             GetNozzleFlowTypeStr(NozzleFlowType type);
       static std::string          GetNozzleFlowTypeString(NozzleFlowType type);// untranslated literal ("High Flow"/"Standard"/"TPU High Flow"/"E3D High Flow") — the filament blacklist JSON matches these raw strings, so it must NOT use the translated GetNozzleFlowTypeStr (would break non-English locales)
       static std::string          ToNozzleFlowString(const NozzleFlowType& type);// untranslated "Standard"/"High Flow"/"TPU High Flow"/"E3D High Flow" ("" for none) — the raw literal serialized into the get_auto_nozzle_mapping payload
       static wxString             GetNozzleTypeStr(NozzleType type);

       // Orca: what kind of tool sits in this position, from the first letter of the reported type
       // ("H..." hotend, "C..." cutter, "CE.." pen), as Bambu Studio classifies it.
       enum class ToolKind : int
       {
           Unknown = -1,
           Hotend  = 0,
           Cutter  = 1,
           Pen     = 2,
       };

   public:
       // Present when the printer reports the nozzle entry.
       bool     IsExist() const { return m_is_exist && m_nozzle_id > -1; }
       bool     IsEmpty() const { return !IsExist(); }

       // Orca: a tool the holder still reports as connected (nozzle.hc bit) but whose exist bit is
       // clear has been detached by hand.
       bool     IsToolLostInHolder() const { return m_hc_state && !m_is_exist && m_nozzle_id > -1; }
       ToolKind GetToolKind() const { return m_tool_kind; }
       bool     IsHotend() const { return m_tool_kind == ToolKind::Hotend; }

       void     SetRack(const std::weak_ptr<DevNozzleRack>& rack) { m_nozzle_rack = rack; }

       int            GetNozzleId() const { return m_nozzle_id; }
       int            GetNozzlePosId() const;// physical position id: rack nozzle -> id + 0x10, else id
       NozzleType     GetNozzleType() const { return m_nozzle_type; }
       NozzleFlowType GetNozzleFlowType() const { return m_nozzle_flow; }
       // True only for a non-empty canonical flow_class outside the values this build knows.
       // Such a nozzle keeps NONE_FLOWTYPE but is treated as a flow wildcard when matching.
       bool           IsFlowUnfamiliar() const { return m_flow_unfamiliar; }
       // True when flow_class is absent and the type is material-only, so no flow was reported.
       bool           IsFlowNotReported() const { return m_flow_not_reported; }
       // Unfamiliar or unreported flow skips flow equality checks without accepting explicit NONE.
       bool           IsFlowWildcard() const { return m_flow_unfamiliar || m_flow_not_reported; }
       NozzleDiameterType GetNozzleDiameterType() const;
       float          GetNozzleDiameter() const { return m_diameter; }
       float          GetNozzleWear() const { return m_wear; }
       int            GetNozzlePrintTime() const { return m_nozzle_print_time; }
       std::optional<std::string> GetHomeRackId() const { return m_home_rack_id; }
       std::optional<int>         GetHomePositionId() const { return m_home_position_id; }
       // Canonical rack identity of a nozzle decoded from a live rack position: which rack and
       // kind (shared/direct) it occupies, and its position id within that rack. Kept separate
       // from the legacy position-indexed m_nozzle_id so multiple racks cannot collide.
       std::optional<std::string> GetRackId() const { return m_rack_id; }
       std::optional<std::string> GetRackKind() const { return m_rack_kind; }
       std::optional<int>         GetRackPositionId() const { return m_rack_position_id; }

       // firmware (rack hotend WTM / extruder nozzle firmware)
       DevFirmwareVersionInfo GetFirmwareInfo() const;

       // display
       wxString GetNozzleDiameterStr() const { return wxString::Format("%.1f mm", m_diameter); }
       wxString GetNozzleFlowTypeStr() const { return GetNozzleFlowTypeStr(m_nozzle_flow); }
       wxString GetNozzleTypeStr() const { return GetNozzleTypeStr(m_nozzle_type); }

       std::string GetFilamentId() const { return m_fila_id; }
       std::string GetFilamentColor() const { return m_filament_clr; }

       // location
       int  GetLogicExtruderId() const;// warning: logical extruder id, the printer preset's extruder index
       int  GetExtruderId() const;// warning: physical extruder id

       /* holder nozzle */
       bool IsOnRack() const { return m_on_rack; }
       bool IsInfoReliable() const;

       bool IsNormal() const;
       bool IsAbnormal() const;
       bool IsUnknown() const;

       void SetOnRack(bool on_rack) { m_on_rack = on_rack; }

       // direct-connected rack (ZMULTI_A / H3C) fields, ported from Bambu Studio
       enum class NozzleTempStatus : int { Idle = 0, Heating = 1, Keeping = 2, Cooling = 3 };
       // Canonical rack address: the rack position or the dock a mounted hotend came from.
       std::optional<int> GetAddrId() const
       {
           return m_rack_position_id ? m_rack_position_id : m_home_position_id;
       }
       bool IsToolConnected() const { return m_hc_state; }
       int  GetCurrentTemp() const { return m_current_temp; }
       int  GetTargetTemp() const { return m_target_temp; }
       std::optional<NozzleTempStatus> GetRackNozzleTempStatus() const { return m_temp_status; }
       bool HasFilamentAtNozzleInlet() const { return m_has_filament_in_nozzle; }
       std::optional<DevAmsSlotId> GetSlotNowId() const { return m_slot_now; }
       std::vector<int> GetBindAms() const { return m_bind_ams; }
       bool IsInBindAms(int ams_id) const { for (int id : m_bind_ams) { if (id == ams_id) return true; } return false; }
       int  GetSwitchCount() const { return m_nozzle_switch_count; }
       std::string GetSerialNumber() const;// the hotend's own "sn", else the one in its firmware info

   private:
       int  GetTotalExtruderCount() const;

   private:
       enum class NozzleCondition : int { Normal = 0, Abnormal = 1, Unknown = 2 };

       bool m_on_rack = false;
       bool m_is_exist = true; // canonical status lists existing nozzles; default present
       NozzleCondition m_condition = NozzleCondition::Normal;
       bool m_metadata_reliable = true;
       bool m_flow_unfamiliar = false;
       bool m_flow_not_reported = false;
       ToolKind m_tool_kind = ToolKind::Hotend;

       float m_wear = 0.0f;

       std::string m_fila_id;      // legacy vendor filament metadata; no canonical status field
       std::string m_filament_clr; // legacy vendor color metadata; no canonical status field

       std::weak_ptr<DevNozzleRack> m_nozzle_rack; // weak pointer to the nozzle rack
       int m_nozzle_print_time{0};
       std::optional<std::string> m_home_rack_id;
       std::optional<int> m_home_position_id;
       std::optional<std::string> m_rack_id;
       std::optional<std::string> m_rack_kind;
       std::optional<int> m_rack_position_id;

       bool m_hc_state = true;                  // legacy connection bit
       int  m_current_temp = -1;                // legacy packed temp
       int  m_target_temp  = -1;                // legacy packed temp
       std::optional<NozzleTempStatus> m_temp_status; // canonical thermal_state
       bool m_has_filament_in_nozzle = false;   // legacy nozzle inlet state
       std::optional<DevAmsSlotId> m_slot_now;  // legacy snow field
       std::vector<int> m_bind_ams;             // legacy bind_ams field
       int  m_nozzle_switch_count = -1;         // canonical c_t
       std::string m_sn;                        // "sn"
   };

   class DevNozzleSystem
   {
       friend class DevNozzleSystemParser;
   private:
       enum Status : int
       {
           NOZZLE_SYSTEM_IDLE = 0,
           NOZZLE_SYSTEM_REFRESHING = 1,
       };

   public:
       DevNozzleSystem(MachineObject* owner);
       ~DevNozzleSystem() = default;

   public:
       MachineObject* GetOwner() const { return m_owner; }

       // nozzle by position id: pos_id < 0x10 -> extruder nozzle, else rack nozzle at (pos_id - 0x10)
       DevNozzle                       GetNozzleByPosId(int pos_id) const { return pos_id < 0x10 ? GetExtNozzle(pos_id) : GetRackNozzle(pos_id - 0x10); }

       // nozzles on extruder
       bool                            ContainsExtNozzle(int id) const { return m_ext_nozzles.find(id) != m_ext_nozzles.end(); }
       DevNozzle                       GetExtNozzle(int id) const;
       const std::map<int, DevNozzle>& GetExtNozzles() const { return m_ext_nozzles; }
       int                             GetExtNozzleCount() const { return (int) m_ext_nozzles.size(); }

       // An OPCP printer's nozzles that no tool holds, such as the spares in a rack, by their OPCP id
       // (OPCP 04, Nozzle status). OPCP gives no place for a spare, so they stay out of the rack.
       const std::map<int, DevNozzle>& GetOpcpSpareNozzles() const { return m_opcp_spares; }
       // The validated entries of the last accepted device.nozzle, by OPCP id.
       const std::map<int, nlohmann::json>& GetOpcpNozzles() const { return m_opcp_nozzles; }
       // The distinct diameters of the nozzles an OPCP printer lists, mounted or spare, smallest first.
       std::vector<float>              GetOpcpNozzleDiameters() const;

       // nozzles on rack
       void  SetSupportNozzleRack(bool supported);
       void  SetNozzleRackDirect(bool direct);
       void  ParseOpcpRackTopology(const nlohmann::json& topology);
       std::shared_ptr<DevNozzleRack>  GetNozzleRack() const { return m_nozzle_rack; }
       // A direct-connected rack on a printer with one extruder holds every filament. The printer calls
       // that extruder the right one; Orca's filament grouping numbers it 0, the left one on two extruders.
       bool                            IsRackOnSoleExtruder() const;
       // The logical extruder whose nozzles are on the rack.
       int                             GetRackLogicExtruderId() const { return IsRackOnSoleExtruder() ? LOGIC_UNIQUE_EXTRUDER_ID : LOGIC_R_EXTRUDER_ID; }
       DevNozzle                       GetRackNozzle(int idx) const;
       const std::map<int, DevNozzle>& GetRackNozzles() const;

       // nozzles on extruder and rack
       bool IsRackMaximumInstalled() const;// true when the main extruder + all 6 rack slots hold nozzles

       // Whether the hotend at this rack address, docked or on the toolhead, is present and has this flow and
       // diameter. On a direct-connected rack the filament's slot picks the hotend, so a match elsewhere is no use.
       bool IsMatchingHotendAt(int addr_id, NozzleFlowType flow_type, float diameter) const;

       // grouping (drives the MultiNozzleSyncDialog options)
       const std::vector<DevNozzle> CollectNozzles(int ext_loc, NozzleFlowType flow_type, float diameter = -1.0f) const;
       std::vector<MultiNozzleUtils::NozzleGroupInfo> GetNozzleGroups() const;

       bool  IsIdle() const { return m_state_0_4 == NOZZLE_SYSTEM_IDLE; }
       bool  IsRefreshing() const { return m_state_0_4 == NOZZLE_SYSTEM_REFRESHING; }

       bool  HasUnreliableNozzles() const;// any extruder or rack nozzle whose reported info is not reliable
       bool  HasUnknownNozzles() const;   // any extruder or rack nozzle of unknown state

       /* reading */
        // lookups for the direct-connected rack (H3C)
        std::optional<DevNozzle>    GetNozzleByAddrId(int addr_id) const;   // rack or mounted nozzle at this address
        std::optional<DevAmsSlotId> GetBindAmsSlot(const DevNozzle& nozzle) const; // Studio sTraverseBindAmsSlot
        // The legacy dock address each lane of an AMS feeding a direct-connected rack maps to, one
        // per lane and -1 when none; the inverse of GetBindAmsSlot. Empty for a unit that does not
        // feed a direct-connected rack.
        std::vector<int>            GetRackLaneNozzles(int ams_id, int lane_count) const;
        std::optional<int>          GetRackPositionByBindSlot(const DevAmsSlotId& slot) const; // the rack position a slot feeds, with or without a hotend
        std::optional<int>          GetAddrIdByBindSlot(const DevAmsSlotId& slot) const; // the hotend a slot feeds
        std::optional<int>          GetMountedNozzleAddrId(int ext_id = 0) const;  // address of the nozzle on the toolhead
        // nozzle by the id code calibration uses ("nozzle_pos"): 0/1 the toolhead's, 0x10 + n rack nozzle n,
        // where n is the address on a direct-connected rack (Bambu Studio MachineObject::get_nozzle_by_id_code)
        DevNozzle                   GetNozzleByIdCode(int id_code) const;

        // One slot whose filament can reach a hotend of a direct-connected rack, for the Auto For Match grouping.
        struct RackHotendSlot
        {
            int          addr_id   = -1;    // the hotend's address
            DevAmsSlotId slot;              // AMS id and tray, or the external spool's id and 0
            bool         own_place = false; // a tray of a unit bound to this hotend alone, which takes a place of its own
        };
        // The slots each hotend of a direct-connected rack can print from without the filament being loaded by hand:
        // the slot feeding it now, its lane on the rack's own AMS, every tray of a unit bound to it, and its external
        // spool (255 - addr_id). Auto For Match puts a filament on a hotend that can already reach a matching spool,
        // so these are the spools it matches against. In address order; empty without a direct-connected rack.
        std::vector<RackHotendSlot> GetRackHotendSlots() const;

       int GetReadingIdx() const { return m_reading_idx; }
       int GetReadingCount() const { return m_reading_count; }

       /* firmware */
       void AddFirmwareInfoWTM(const DevFirmwareVersionInfo& info);// route a "wtm/<id>" module version to the rack nozzle, else to the extruder nozzle
       void ClearFirmwareInfoWTM();
       DevFirmwareVersionInfo GetExtruderNozzleFirmware() const { return m_ext_nozzle_firmware_info; }

       /* replace nozzle (device reports src/tar position while a rack nozzle stands in for the toolhead) */
       std::optional<int> GetReplaceNozzleSrc() const { return m_replace_nozzle_src; }
       std::optional<int> GetReplaceNozzleTar() const { return m_replace_nozzle_tar; }

   private:
       void ClearNozzles();

   private:
       MachineObject* m_owner = nullptr;

       int m_state_0_4 = 0;     //0-idle 1-refreshing

       std::optional<int> m_replace_nozzle_src; // replace nozzle source position (device-reported)
       std::optional<int> m_replace_nozzle_tar; // replace nozzle target position (device-reported)

       /* refreshing */
       int m_reading_idx = 0;
       int m_reading_count = 0;

       // nozzles on extruder
       std::map<int, DevNozzle> m_ext_nozzles;

       // An OPCP printer's nozzles, mounted and spare, by their OPCP id, from the last device.nozzle
       // that passed its checks. m_ext_nozzles holds the mounted ones by tool (DevNozzleSystemParser::MountOpcp).
       std::map<int, nlohmann::json> m_opcp_nozzles;
       std::map<int, DevNozzle>      m_opcp_spares; // the listed nozzles no tool's hnow names
       DevFirmwareVersionInfo m_ext_nozzle_firmware_info;

       // nozzles on rack
       std::shared_ptr<DevNozzleRack> m_nozzle_rack;
   };

   class DevNozzleSystemParser
   {
   public:
       // Reads an OPCP printer's device.nozzle (OPCP 04, Nozzle status): every nozzle it knows,
       // mounted or spare, by an id that says nothing about where the nozzle is. The block is
       // checked first: one that fails changes nothing and returns false, and the previous list
       // stays. MountOpcp then shows the list.
       static bool  ParseOpcp(const nlohmann::json& nozzle_json, DevNozzleSystem* system);

       // Forgets an OPCP printer's nozzles, listed and shown, as when its full report carries no
       // device.nozzle or it reconnects.
       static void  ClearOpcp(DevNozzleSystem* system);

       // Shows each tool's mounted nozzle, given as the OPCP id each tool's hnow names (-1 for none),
       // as Bambu's nozzle on that tool, id n on tool n, so the per-tool nozzle display, sync and
       // checks read it. A tool whose id names no listed nozzle has none, which shows as unknown.
       // Every other listed nozzle is a spare, kept apart under its OPCP id. Only canonical
       // device.nozzle fields are read from an OPCP printer.
       static void  MountOpcp(DevNozzleSystem* system, const std::vector<int>& mounted);

   private:
       static DevNozzle decode_entry(const nlohmann::json& njon, DevNozzleSystem* system,
                                     std::optional<int> id_override);
   };
};
