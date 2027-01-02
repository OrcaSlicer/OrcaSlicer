#pragma once
#include "DevDefs.h"
#include "DevFirmware.h"

#include "libslic3r/CommonDefs.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include <nlohmann/json.hpp>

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

   public:
       int             m_nozzle_id = -1;
       NozzleFlowType  m_nozzle_flow = NozzleFlowType::S_FLOW;// 0-common 1-high flow
       NozzleType      m_nozzle_type = NozzleType::ntUndefine;// 0-stainless_steel 1-hardened_steel 5-tungsten_carbide
       float           m_diameter = 0.0f;// unknown until reported by the printer

   public:
       // flow/volume conversions (Standard / High Flow / TPU High Flow / TPU285 / E3D High Flow)
       static NozzleFlowType       ToNozzleFlowType(const NozzleVolumeType& type);
       static NozzleVolumeType     ToNozzleVolumeType(const NozzleFlowType& type);

       static wxString             GetNozzleFlowTypeStr(NozzleFlowType type);
       static std::string          GetNozzleFlowTypeString(NozzleFlowType type);// untranslated literal ("High Flow"/"Standard"/"TPU High Flow"/"E3D High Flow") — the filament blacklist JSON matches these raw strings, so it must NOT use the translated GetNozzleFlowTypeStr (would break non-English locales)
       static std::string          ToNozzleFlowString(const NozzleFlowType& type);
       // The filament's "nozzle_v" in a V0 get_auto_nozzle_mapping request. As before, everything but High Flow
       // goes as "Standard", except a TPU285 filament, which asks for the TPU285 hotend under the same name the
       // request's nozzle_info gives that hotend.
       static std::string          ToV0FilamentNozzleVolumeString(const NozzleVolumeType& type);// untranslated "Standard"/"High Flow"/"TPU High Flow"/"E3D High Flow" ("" for none) — the raw literal serialized into the get_auto_nozzle_mapping payload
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
       // Present when the printer reports the hotend and its "exist" bit is set, as in Bambu Studio.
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
       NozzleDiameterType GetNozzleDiameterType() const;
       float          GetNozzleDiameter() const { return m_diameter; }
       float          GetNozzleWear() const { return m_wear; }
       int            GetNozzlePrintTime() const { return m_nozzle_print_time; }

       // firmware (rack hotend WTM / extruder nozzle firmware)
       DevFirmwareVersionInfo GetFirmwareInfo() const;

       // display
       wxString GetNozzleDiameterStr() const { return wxString::Format("%.1f mm", m_diameter); }
       wxString GetNozzleFlowTypeStr() const { return GetNozzleFlowTypeStr(m_nozzle_flow); }
       wxString GetNozzleTypeStr() const { return GetNozzleTypeStr(m_nozzle_type); }

       std::string GetFilamentId() const { return m_fila_id; }
       std::string GetFilamentColor() const { return m_filament_clr; }

       // location
       bool AtLeftExtruder() const;
       bool AtRightExtruder() const;

       int  GetLogicExtruderId() const;// warning: logical extruder id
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
       // The address the printer reports for this hotend ("addr_id"), which is its dock number minus one, also while
       // the hotend is on the toolhead.
       std::optional<int> GetAddrId() const { return m_addr_id; }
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
       void SetStatus(int stat) { m_stat = stat; }

       // P3C (Bambu Studio 2.9.2): the hotend's rack address, whether docked or on the toolhead, the AMS slot
       // feeding it now ("snow"), and the AMS units bound to it ("bind_ams"). Other printers don't send them.

   private:
       int  GetTotalExtruderCount() const;

   private:
       bool m_on_rack = false;
       bool m_is_exist = true; // the hotend's bit in the "exist" mask; true when the printer sends no mask
       ToolKind m_tool_kind = ToolKind::Hotend;


       int   m_stat = 0;
       float m_wear = 0.0f;

       std::string m_fila_id;      // main material
       std::string m_filament_clr; // main color

       std::weak_ptr<DevNozzleRack> m_nozzle_rack; // weak pointer to the nozzle rack
       int m_nozzle_print_time{0};

       std::optional<int> m_addr_id;            // rack address 0..8 (H3C), also set on the mounted nozzle
       bool m_hc_state = true;                  // "hc" bit per addr: tool connected
       int  m_current_temp = -1;                // "temp" bits 0-15
       int  m_target_temp  = -1;                // "temp" bits 16-31
       std::optional<NozzleTempStatus> m_temp_status; // "stat" bits 3-4 (direct-connected rack only)
       bool m_has_filament_in_nozzle = false;   // "stat" bit 5 or bits 6-8
       std::optional<DevAmsSlotId> m_slot_now;  // "snow": low byte slot, high byte ams id, 0xff = none
       std::vector<int> m_bind_ams;             // "bind_ams"
       int  m_nozzle_switch_count = -1;         // "c_t"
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

       // nozzles on rack
       void  SetSupportNozzleRack(bool supported);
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
        std::optional<int>          GetRackPositionByBindSlot(const DevAmsSlotId& slot) const; // the rack position a slot feeds, with or without a hotend
        std::optional<int>          GetAddrIdByBindSlot(const DevAmsSlotId& slot) const; // the hotend a slot feeds
        std::optional<DevNozzle>    GetNozzleByBindSlot(const DevAmsSlotId& slot) const; // the hotend a slot feeds, the one fed from it now if several can be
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

       int m_extder_exist = 0;  //0- none exist 1-exist, unused
       int m_state_0_4 = 0;     //0-idle 1-refreshing

       std::optional<int> m_replace_nozzle_src; // replace nozzle source position (device-reported)
       std::optional<int> m_replace_nozzle_tar; // replace nozzle target position (device-reported)

       /* refreshing */
       int m_reading_idx = 0;
       int m_reading_count = 0;

       // nozzles on extruder
       std::map<int, DevNozzle> m_ext_nozzles;
       DevFirmwareVersionInfo m_ext_nozzle_firmware_info;

       // nozzles on rack
       std::shared_ptr<DevNozzleRack> m_nozzle_rack;
   };

   class DevNozzleSystemParser
   {
   public:
       static void  ParseV1_0(const nlohmann::json& nozzletype_json, const nlohmann::json& diameter_json, DevNozzleSystem* system, std::optional<int> flag_e3d);
       static void  ParseV2_0(const nlohmann::json& device_json, DevNozzleSystem* system);
   };
};
