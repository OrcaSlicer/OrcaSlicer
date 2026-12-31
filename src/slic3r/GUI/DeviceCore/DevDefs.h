/**
* @file  DevDefs.h
* @brief Common definitions, macros, and constants for printer modules.
*        Enhance building and including.
*
* This file provides shared macros, constants, and enumerations for all printer-related
* modules, including printer types, status, binding states, connection types, and error codes.
* It is intended to be included wherever printer-specific definitions are required.
*/

#pragma once
#include <functional>
#include <cstddef>
#include <string>
#include <utility>
#include <unordered_map>

// Reserved for future usage
#define DEV_RESERVED_FOR_FUTURE(...) /* stripped */

// Previous definitions
namespace Slic3r
{
    class MachineObject;
}

enum PrinterArch
{
    ARCH_CORE_XY,// move hotbed
    ARCH_I3,//move z
};

enum PrinterSeries
{
    SERIES_X1 = 0,
    SERIES_P1P,
    SERIES_UNKNOWN,
};

namespace Slic3r
{

/*AMS*/
enum AmsStatusMain
{
    AMS_STATUS_MAIN_IDLE = 0x00,
    AMS_STATUS_MAIN_FILAMENT_CHANGE = 0x01,
    AMS_STATUS_MAIN_RFID_IDENTIFYING = 0x02,
    AMS_STATUS_MAIN_ASSIST = 0x03,
    AMS_STATUS_MAIN_CALIBRATION = 0x04,
    AMS_STATUS_MAIN_COLD_PULL = 0x07,
    AMS_STATUS_MAIN_SELF_CHECK = 0x10,
    AMS_STATUS_MAIN_DEBUG = 0x20,
    AMS_STATUS_MAIN_UNKNOWN = 0xFF,
};

enum DevAmsType : int
{
    EXT_SPOOL = 0,      // EXT
    AMS = 1,            // AMS1
    AMS_LITE = 2,       // AMS-Lite
    N3F = 3,            // N3F, AMS 2PRO
    N3S = 4,            // N3S, AMS HT
    ZMULTI_A = 6,       // rack AMS "AMS-3H" (H3C), 9 slots
    ZMULTI_B = 7,       // rack AMS "AMS-3P", 9 slots
};

enum DevFilamentStep
{
    STEP_IDLE = 0x00,
    STEP_PAUSE = 0x01,
    STEP_HEAT_NOZZLE = 0x02,
    STEP_CUT_FILAMENT = 0x03,
    STEP_PULL_CURR_FILAMENT = 0x04,
    STEP_PUSH_NEW_FILAMENT = 0x05,
    STEP_GRAB_NEW_FILAMENT = 0x06,
    STEP_PURGE_OLD_FILAMENT = 0x07,
    STEP_CHECK_POSITION = 0x08,
    STEP_SWITCH_EXTRUDER = 0x09,
    STEP_SWITCH_HOTEND = 0x0A,
    STEP_AMS_FILA_COOLING = 0x0B,
    STEP_PUSH_SWITCHER_FILA = 0x0C,
    STEP_PULL_SWITCHER_FILA = 0x0D,
    STEP_SWITCHER_SWITCH = 0x0E,
    STEP_CONFIRM_EXTRUDED = 0x08,
    STEP_COUNT,
};

// Slots and Tray
#define VIRTUAL_TRAY_MAIN_ID    255
#define VIRTUAL_TRAY_DEPUTY_ID  254

#define VIRTUAL_AMS_MAIN_ID_STR   "255"
#define VIRTUAL_AMS_DEPUTY_ID_STR "254"

#define INVALID_AMS_TEMPERATURE std::numeric_limits<float>::min()

/* Extruder*/
#define MAIN_EXTRUDER_ID          0
#define DEPUTY_EXTRUDER_ID        1
#define INVALID_EXTRUDER_ID       -1

// see PartPlate::get_physical_extruder_by_logical_extruder
#define LOGIC_L_EXTRUDER_ID       0
#define LOGIC_R_EXTRUDER_ID       1
#define LOGIC_UNIQUE_EXTRUDER_ID  0

// <ams_id, slot_id>
using DevAmsSlotId = std::pair<int, int>;

// An OPCP slot as one integer key, (ams_id << 8) | slot_id, the packing device.extruder's snow
// uses. Unit slots and spool holders never collide: units are 0-239 with lanes 0-63, and a spool
// holder 241-255 keys as its ams_id alone, except in filament_list_key().
inline int opcp_slot_key(int ams_id, int slot_id) { return (ams_id << 8) | slot_id; }

// A slot's key in PresetBundle::filament_ams_list, except a spool holder's with a preset that is not
// Bambu's. With a Bambu preset 0x10000 marks the slots of the main (right) extruder: the filament
// picker and PresetBundle::get_extruder_filament_info() tell left from right by it.
inline int filament_list_key(int ams_id, int slot_id, int tool, bool bambu_preset)
{
    return (bambu_preset && tool == MAIN_EXTRUDER_ID ? 0x10000 : 0) | opcp_slot_key(ams_id, slot_id);
}

/* Nozzle*/
enum NozzleFlowType : int
{
    NONE_FLOWTYPE,
    S_FLOW,
    H_FLOW,
    U_FLOW, // TPU 1.75 High Flow
    E_FLOW, // E3D High Flow
    T_FLOW, // TPU 2.85 mm
};
/* 0.2mm  0.4mm  0.6mm 0.8mm */
enum NozzleDiameterType : int
{
    NONE_DIAMETER_TYPE,
    NOZZLE_DIAMETER_0_2,
    NOZZLE_DIAMETER_0_4,
    NOZZLE_DIAMETER_0_6,
    NOZZLE_DIAMETER_0_8
};

/*Print speed*/
enum DevPrintingSpeedLevel
{
    SPEED_LEVEL_INVALID = 0,
    SPEED_LEVEL_SILENCE = 1,
    SPEED_LEVEL_NORMAL = 2,
    SPEED_LEVEL_RAPID = 3,
    SPEED_LEVEL_RAMPAGE = 4,
    SPEED_LEVEL_COUNT
};

/*Upgrade*/
enum class DevFirmwareUpgradeState : int
{
    DC = -1,
    UpgradingUnavaliable = 0,
    UpgradingAvaliable = 1,
    UpgradingInProgress = 2,
    UpgradingFinished = 3
};

// Orca: DeviceManager/UpgradePanel keep the Orca spelling of this enum; the alias to the
// reference name is a permanent compatibility surface.
using DevFirmwareUpgradingState = DevFirmwareUpgradeState;

class devPrinterUtil
{
public:
    devPrinterUtil() = delete;
    ~devPrinterUtil() = delete;

public:
    static bool IsVirtualSlot(int ams_id);
    static bool IsVirtualSlot(const std::string& ams_id);
};

namespace GUI
{
enum PrintFromType
{
    FROM_NORMAL,
    FROM_SDCARD_VIEW,
};
}

};// namespace Slic3r

struct NozzleDef
{
    float                  nozzle_diameter;
    Slic3r::NozzleFlowType nozzle_flow_type;

    bool operator==(const NozzleDef& other) const
    {
        return nozzle_diameter == other.nozzle_diameter && nozzle_flow_type == other.nozzle_flow_type;
    }
};

template<> struct std::hash<NozzleDef>
{
    std::size_t operator()(const NozzleDef& v) const noexcept
    {
        size_t h1 = std::hash<int>{}(v.nozzle_diameter * 1000);
        size_t h2 = std::hash<int>{}(v.nozzle_flow_type);
        return h1 ^ (h2 + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));
    };
};

// key(extruder_id) -> { key1(nozzle type info), val1( number of the nozzle type)}
using ExtruderNozzleInfos = std::unordered_map<int, std::unordered_map<NozzleDef, int>>;
