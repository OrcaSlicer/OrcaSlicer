#pragma once
#include "libslic3r/CommonDefs.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include <nlohmann/json.hpp>

#include "DevNozzleSystem.h"
#include "DevFirmware.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

// wx
#include <string>
#include <wx/string.h>
#include <wx/event.h>

wxDECLARE_EVENT(DEV_RACK_EVENT_READING_FINISHED, wxCommandEvent);

namespace Slic3r
{
    // Previous definitions
class DevNozzleSystem;

class DevNozzleRack: public wxEvtHandler
{
public:
    // Values as the printer reports them (holder.stat), matching Bambu Studio 2.9.
    enum RackStatus : int
    {
        RACK_STATUS_UNKNOWN = -1,
        RACK_STATUS_IDLE = 0,
        RACK_STATUS_HOTEND_CENTRE = 1,
        RACK_STATUS_TOOLHEAD_CENTRE = 2,
        RACK_STATUS_CALIBRATE_HOTEND_RACK = 3,
        RACK_STATUS_WAIT_HOTEND_HEATING = 4,
        RACK_STATUS_CUT_MATERIAL = 5,
        RACK_STATUS_UNLOCK_HOTEND = 6,
        RACK_STATUS_LIFT_HOTEND_RACK = 7,
        RACK_STATUS_PLACE_HOTEND = 8,
        RACK_STATUS_PICK_HOTEND = 9,
        RACK_STATUS_LOCK_HOTEND = 10,
        RACK_STATUS_MOVE = 11,
        RACK_STATUS_HOTEND_INFO_REFRESH = 12,
        RACK_STATUS_END,
    };

    enum RackPos : int
    {
        RACK_POS_UNKNOWN = 0,
        RACK_POS_A_TOP = 1,
        RACK_POS_B_TOP = 2,
        RACK_POS_CENTRE = 3,
        RACK_POS_END,
    };

    enum RackCaliStatus
    {
        Rack_CALI_UNKNOWN = -1,
        Rack_CALI_NOT = 0,
        Rack_CALI_OK = 1,
    };

    // One live physical rack position from canonical device.nozzle.racks[].positions[].
    struct OpcpRackPosition
    {
        int                  id = -1;
        bool                 occupied = false;
        std::optional<int>   nozzle_id; // canonical device.nozzle.info id when identified
        std::optional<bool>  connected; // electrical continuity, distinct from occupancy
    };

    // One live physical rack from canonical device.nozzle.racks[].
    struct OpcpRackState
    {
        std::string                          id;
        std::string                          kind; // canonical topology kind: shared/direct when known
        bool                                 direct = false;
        RackPos                              position = RACK_POS_UNKNOWN;
        RackStatus                           status = RACK_STATUS_UNKNOWN;
        RackCaliStatus                       cali_status = Rack_CALI_UNKNOWN;
        std::map<int, OpcpRackPosition>      positions;
        std::map<int, DevNozzle>             nozzles; // by rack position id, legacy/UI parity
    };

    // One physical position from canonical capabilities.topology.nozzle_racks[].
    struct TopologyRackPosition
    {
        int              id = -1;
        std::vector<int> tools; // tool indices the position can serve
    };

    // One static rack from canonical capabilities.topology.nozzle_racks[].
    struct TopologyRack
    {
        std::string                            id;
        bool                                   direct = false;
        std::map<int, TopologyRackPosition>    positions;
    };

public:
    DevNozzleRack(DevNozzleSystem* nozzle_system);
    ~DevNozzleRack() = default;

public:
    // Is supported by the printer
    bool IsSupported() const { return m_is_supported; };
    // Each rack hotend is fed by its own AMS slot (P3C), so the slot also picks the hotend.
    bool IsDirectConnectedRack() const;
    void SetSupported(bool supported) { m_is_supported = supported; }
    void SetDirectConnected(bool direct) { m_direct_connected = direct; }

    // getters
    DevNozzleSystem* GetNozzleSystem() const { return m_nozzle_system; }

    RackPos     GetPosition() const { return m_position; }
    RackStatus  GetStatus() const { return m_status; }
    RackCaliStatus GetCaliStatus() const { return m_cali_status;}

    // The complete canonical live racks and static topology racks, by id, so printers with more
    // than one rack or position keep all of them; the single-rack getters reflect the first
    // reported rack for existing UI.
    const std::map<std::string, OpcpRackState>& GetOpcpRacks() const { return m_opcp_racks; }
    const OpcpRackState* FindOpcpRack(const std::string& id) const;
    const std::map<std::string, TopologyRack>& GetTopologyRacks() const { return m_topology_racks; }
    const TopologyRack* FindTopologyRack(const std::string& id) const;
    std::optional<DevNozzle> GetOpcpRackNozzle(const std::string& rack_id, int position_id) const;

    int      GetTotalRackNozzleCount() const; // one per external spool for a direct-connected rack, 0 until they are reported

    // Orca: docking calibration per rack position (holder.info2 bit 5 + addr_id), H3C
    bool        IsHotendDockingCalibrated(int addr_id) const;
    bool        HasHotendSlotDockingCalibrated() const;// any position calibrated

    DevNozzle GetNozzle(int idx) const;
    const std::map<int, DevNozzle>& GetRackNozzles() const { return m_rack_nozzles; }

    // status
    bool HasUnreliableNozzles() const;
    bool HasUnknownNozzles() const;
    int GetKnownNozzleCount() const;

    // refreshing
    int GetReadingIdx() const { return m_nozzle_system->GetReadingIdx(); }
    int GetReadingCount() const { return m_nozzle_system->GetReadingCount(); }
    void SendReadingFinished();

    // firmware
    void AddNozzleFirmwareInfo(int nozzle_id, const DevFirmwareVersionInfo& info) { m_rack_nozzles_firmware[nozzle_id] = info; }
    void ClearNozzleFirmwareInfo() { m_rack_nozzles_firmware.clear(); }
    DevFirmwareVersionInfo GetNozzleFirmwareInfo(int nozzle_id) const;

    // setters
    void  Reset();
    void  AddRackNozzle(DevNozzle& nozzle) { nozzle.SetOnRack(true); m_rack_nozzles[nozzle.m_nozzle_id] = nozzle; };
    void  ClearRackNozzles() { m_rack_nozzles.clear(); }

public:
    // Live rack state from device.nozzle.racks[], which OPCP does not define.
    void ParseOpcp(const nlohmann::json& nozzle_json);
    // Static physical racks from capabilities.topology.nozzle_racks[].
    void ParseOpcpTopology(const nlohmann::json& topology);
    // Shows the canonical rack position nozzles decoded from device.nozzle.info, per rack id.
    void SetOpcpRackNozzles(const std::map<std::string, std::map<int, DevNozzle>>& nozzles);
    // Clears the live rack state (not the manifest topology).
    void ClearOpcpState();

    void CtrlRackPosMove(RackPos new_pos) const;
    void CtrlRackPosGoHome() const;

    void CtrlRackConfirmNozzle(int rack_nozzle_id) const;
    void CtrlRackConfirmAll() const;

    void CrtlRackReadNozzle(int rack_nozzle_id) const;
    void CtrlRackReadAll(bool gui_check = false) const;
    bool CtrlCanReadAll() const;

    // the upgrade is not supported
    // the GUI interface is removed
    int CtrlRackUpgradeExtruderNozzle() const;
    int CtrlRackUpgradeRackNozzle(int rack_nozzle_id) const;;
    int CtrlRackUpgradeAll() const;;
    bool CtrlCanUpdateAll() const;

private:
    int CtrlRackUpgrade(const std::string& module_str) const;

    // The rack's commands are not OPCP commands (OPCP 12, Reserved): a protocol printer answers each
    // -19, so none is sent to one.
    bool IsOpcp() const;

    bool CheckRackMoveWarningDlg() const;

private:
    DevNozzleSystem* m_nozzle_system = nullptr;

    bool m_is_supported = false; // Indicates if the nozzle rack is supported by the printer
    bool m_direct_connected = false; // From canonical topology nozzle_racks[].kind == direct
    RackPos m_position = RACK_POS_UNKNOWN;
    RackStatus m_status = RACK_STATUS_UNKNOWN;
    RackCaliStatus m_cali_status = Rack_CALI_UNKNOWN;
    std::string m_primary_opcp_rack_id;
    int m_rack_cali_detail_bits = 0; // holder.info2 as reported

    std::map<std::string, OpcpRackState> m_opcp_racks;
    std::map<std::string, TopologyRack>  m_topology_racks;

    std::map<int, DevNozzle> m_rack_nozzles; // Map of position id to DevNozzle objects for the primary rack
    std::map<int, DevFirmwareVersionInfo> m_rack_nozzles_firmware;
};
};