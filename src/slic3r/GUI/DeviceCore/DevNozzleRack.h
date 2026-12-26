#pragma once
#include "libslic3r/CommonDefs.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include <nlohmann/json.hpp>

#include "DevNozzleSystem.h"
#include "DevFirmware.h"

#include <map>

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

    // Rack type from holder.info2 bits 1-4 (Bambu Studio DevNozzleRack.h)
    enum RackType : int
    {
        RackType_Unknown = -1,
        RackType_AB = 0,
        RackType_A = 1, // DevAmsType::ZMULTI_A (H3C)
        RackType_B = 2, // DevAmsType::ZMULTI_B
        RackType_C = 3,
    };

    enum RackCaliStatus
    {
        Rack_CALI_UNKNOWN = -1,
        Rack_CALI_NOT = 0,
        Rack_CALI_OK = 1,
    };

public:
    DevNozzleRack(DevNozzleSystem* nozzle_system);
    ~DevNozzleRack() = default;

public:
    // Is supported by the printer
    bool IsSupported() const { return m_is_supported; };
    // Each rack hotend is fed by its own AMS slot (H3C), so the slot also picks the hotend.
    bool IsDirectConnectedRack() const;
    void SetSupported(bool supported) { m_is_supported = supported; }

    // getters
    DevNozzleSystem* GetNozzleSystem() const { return m_nozzle_system; }

    RackPos     GetPosition() const { return m_position; }
    RackStatus  GetStatus() const { return m_status; }
    RackCaliStatus GetCaliStatus() const { return m_cali_status;}

    RackType GetRackType() const { return m_rack_type; }
    int      GetTotalRackNozzleCount() const; // 6 for A/B rack, one per external spool for a direct-connected rack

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
    void ParseRackInfo(const nlohmann::json& rack_info);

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
    void ParseRackInfoV1_0(const nlohmann::json& rack_info);

    int CtrlRackUpgrade(const std::string& module_str) const;

    bool CheckRackMoveWarningDlg() const;

private:
    DevNozzleSystem* m_nozzle_system = nullptr;

    bool m_is_supported = false; // Indicates if the nozzle rack is supported by the printer
    RackPos m_position = RACK_POS_UNKNOWN;
    RackStatus m_status = RACK_STATUS_UNKNOWN;
    RackCaliStatus m_cali_status = Rack_CALI_UNKNOWN;
    RackType m_rack_type = RackType_Unknown;
    int m_rack_cali_detail_bits = 0; // holder.info2 as reported

    std::map<int, DevNozzle> m_rack_nozzles; // Map of nozzle ID to DevNozzle objects
    std::map<int, DevFirmwareVersionInfo> m_rack_nozzles_firmware;
};
};