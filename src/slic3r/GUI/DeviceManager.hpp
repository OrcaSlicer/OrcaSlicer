#ifndef slic3r_DeviceManager_hpp_
#define slic3r_DeviceManager_hpp_

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <atomic>
#include <tuple>
#include <set>
#include <utility>
#include <vector>
#include <string>
#include <memory>
#include <chrono>
#include <set>
#include <unordered_set>
#include <optional>
#include <boost/thread.hpp>
#include <boost/nowide/fstream.hpp>
#include "nlohmann/json.hpp"
#include "libslic3r/ProjectTask.hpp"
#include "slic3r/Utils/json_diff.hpp"
#include "boost/bimap/bimap.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"
#include "slic3r/Utils/PrinterNetworkTypes.hpp"
#include "slic3r/Utils/PrinterSequenceIds.hpp"

#include "DeviceCore/DevDefs.h"
#include "DeviceCore/DevConfigUtil.h"
#include "DeviceCore/DevFirmware.h"
#include "DeviceCore/DevCalib.h" // Orca: adopt DeviceCore split (defines DevCalib, CalibStatus, ManualPaCaliMethod)
#include "DeviceErrorDialog.hpp"

#include <wx/object.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/colour.h>

#define USE_LOCAL_SOCKET_BIND 0

#define DISCONNECT_TIMEOUT      30000.f     // milliseconds
#define PUSHINFO_TIMEOUT        15000.f     // milliseconds
#define TIMEOUT_FOR_STRAT       20000.f     // milliseconds
#define TIMEOUT_FOR_KEEPALIVE   5* 60 * 1000.f     // milliseconds
#define REQUEST_PUSH_MIN_TIME   3000.f     // milliseconds
#define REQUEST_START_MIN_TIME  15000.f     // milliseconds
#define EXTRUSION_OMIT_TIME     20000.f     // milliseconds
#define HOLD_TIMEOUT            10000.f     // milliseconds

#define BED_TEMP_LIMIT          120

#define HOLD_COUNT_MAX          3
#define HOLD_COUNT_CAMERA       6

#define HOLD_TIME_3SEC     3 // 3 seconds
#define HOLD_TIME_6SEC     6 // 6 seconds

#define GET_VERSION_RETRYS      10
#define RETRY_INTERNAL          2000

#define SUBSCRIBE_RETRY_COUNT   5

namespace Slic3r {

namespace GUI
{
class DeviceErrorDialog; // Previous definitions
}

class NetworkAgent;
// Orca: ManualPaCaliMethod now provided by DeviceCore/DevCalib.h (enum class)
class PresetBundle;
class Preset;
struct PrinterErrorInfo;

#define UpgradeNoError          0
#define UpgradeDownloadFailed   -1
#define UpgradeVerfifyFailed    -2
#define UpgradeFlashFailed      -3
#define UpgradePrinting         -4

// Previous definitions
class DevAms;
class DevAmsTray;
class DevAxis;      // Orca: adopt DeviceCore split
class DevBed;
class DevChamber;   // Orca: adopt DeviceCore split
class DevConfig;
class DevCtrl;
class DevExtensionTool;
class DevExtderSystem;
class DevFan;
class DevFilaSystem;
class DevFilaSwitch;
class DevPrintOptions;
class DevHMS;
class DevLamp;
class DevNozzleSystem;
class DevNozzleMappingCtrl;
class DeviceManager;
class DevStatus;    // Orca: adopt DeviceCore split
class DevStorage;
class DevUpgrade;   // Orca: adopt DeviceCore split
struct DevPrintTaskRatingInfo;

// Returns true when filament_id (e.g. "GFA11", "GFU00") is on the stringing-prone list for the
// given nozzle diameter (mm), bucketed per nozzle size to mirror the printer firmware.
bool is_stringing_prone_filament(const std::string& filament_id, float nozzle_diameter);
bool is_stringing_prone_filament(const std::string& filament_id, float nozzle_diameter,
                                 const NetworkAgent* agent);

// The printer model filament presets are matched against for a connected machine. OrcaSonar's
// model id is optional, so a device with no installed vendor model falls back to the selected
// printer profile rather than resolving to no filament list at all.
std::string resolve_filament_printer_model(const std::string& printer_type, PresetBundle* preset_bundle);
// The installed system printer preset of the model resolve_filament_printer_model() gives, for
// nozzle_diameter_str. Its extruders pick a filament's per-nozzle values, its temperature range among them;
// nullptr when no such preset is installed.
const Preset* resolve_filament_printer_preset(const std::string& printer_type, const std::string& nozzle_diameter_str,
                                              PresetBundle* preset_bundle);

constexpr bool is_opcp_notice(uint32_t code) noexcept
{
    return (code & 0x0000F000u) == 0x0000D000u;
}

class OpcpNoticeState {
public:
    [[nodiscard]] bool begin_status(uint32_t code, bool eligible) noexcept;
    void status_attempted() noexcept { pending_status = true; }
    [[nodiscard]] bool take_reply(uint32_t code) noexcept;
private:
    uint32_t handled_status = 0;
    uint32_t pending_reply = 0;
    bool pending_status = false;
};

struct OpcpNotice {
    enum class Kind { Generic, Filament, ChamberTarget };
    wxString text;
    Kind kind = Kind::Generic;
};

enum class OpcpReplyFeedback { Fallback, Covered, Notice };

OpcpNotice compose_opcp_reply_notice(const nlohmann::json& reply, bool print_namespace, const PrinterErrorInfo& info);

class MachineObject
{
private:
    NetworkAgent *    m_agent{nullptr};
    DeviceManager*    m_manager{ nullptr };
    std::shared_ptr<int> m_token = std::make_shared<int>(1);
    std::unique_ptr<wxTimer> m_version_retry_timer;
    bool schedule_version_retry();

    /* properties */
    std::string dev_id;
    std::string dev_name;
    std::string dev_ip;
    std::string access_code;
    // Sequence ids of outstanding system.get_access_code requests; only a reply matching one may
    // supply a credential, so unsolicited replies on the report topic are ignored.
    std::set<int> m_access_code_requests;
    std::string ca_file;
    bool m_access_revoked = false;

    // type, time stamp, delay
    std::vector<std::tuple<std::string, uint64_t, uint64_t>> message_delay;

    /*parts*/
    DevLamp*          m_lamp;
    std::shared_ptr<DevExtensionTool> m_extension_tool;
    DevExtderSystem*  m_extder_system = nullptr;
    DevNozzleSystem*  m_nozzle_system = nullptr;
    std::shared_ptr<DevFilaSystem> m_fila_system;
    DevFilaSwitch*    m_fila_switch;
    DevFan*           m_fan;
    DevBed *          m_bed;
    DevStorage*       m_storage;

    /* Orca: adopt DeviceCore split — axis/calib/chamber/status/upgrade modules alongside
       MachineObject's inline handling of these concerns, which stays authoritative here (Orca keeps
       the inline model permanently; the split modules coexist with it via accessors). */
    std::shared_ptr<DevAxis>    m_axis;
    std::shared_ptr<DevChamber> m_chamber;
    DevCalib*                   m_calib{ nullptr };
    DevStatus*                  m_status{ nullptr };
    std::shared_ptr<DevUpgrade> m_upgrade;

    /*Ctrl*/
    DevCtrl* m_ctrl;

    /*Print Options/Speed*/
    DevPrintOptions* m_print_options;

    /*HMS*/
    DevHMS* m_hms_system = nullptr;

    /*Config*/
    DevConfig* m_config;

    /* print-dispatch nozzle mapping (H2C hotend rack). Created unconditionally in the ctor so
       get_nozzle_mapping_result() is always valid; stays empty (no result attached) for every
       non-rack printer. */
    std::shared_ptr<DevNozzleMappingCtrl> m_nozzle_mapping_ptr;

public:
    MachineObject(DeviceManager* manager, NetworkAgent* agent, std::string name, std::string id, std::string ip);
    ~MachineObject();

    void set_agent(NetworkAgent* agent) { m_agent = agent; }
    NetworkAgent* get_agent() const { return m_agent; } // Orca: needed by DeviceCore modules
    const std::vector<std::tuple<std::string, uint64_t, uint64_t>>& get_message_delay() const { return message_delay; }

    // Orca: these DeviceCore module accessors are unwired on the read side — axis/chamber/status
    // are fed every MQTT push but no GUI consumer reads them yet, and for calib/upgrade the inline
    // parse in DeviceManager.cpp remains authoritative. Do not wire DevUpgrade naively: its parser
    // would duplicate the inline block's dis_state==3 -> command_get_version CallAfter side effect.
    std::shared_ptr<DevAxis>    GetAxis() const { return m_axis; }
    std::shared_ptr<DevChamber> GetChamber() const { return m_chamber; }
    DevCalib*                   GetCalib() const { return m_calib; }
    DevStatus*                  GetStatus() const { return m_status; }
    std::weak_ptr<DevUpgrade>   GetUpgrade() const { return m_upgrade; }

public:
    enum ActiveState {
        NotActive,
        Active,
        UpdateToDate
    };

    enum PrintOption {
        PRINT_OP_AUTO_RECOVERY = 0,
        PRINT_OP_MAX,
    };

public:

    /* static members and functions */
    // The process-wide counter, kept under its old name so `m_sequence_id++` still numbers a command.
    static inline PrinterSequenceIds& m_sequence_id = PrinterSequenceIds::shared();

    /* properties */
    std::string get_dev_name() const { return dev_name; }
    void set_dev_name(std::string val) { dev_name = val; }

    std::string get_dev_ip() const { return dev_ip; }
    void set_dev_ip(std::string ip) { dev_ip = ip;  }
    // The address of the printer's web interface, for when the printer preset has no print host.
    std::string get_web_ui_host() const;

    std::string get_dev_id() const { return dev_id; }
    void set_dev_id(std::string val) { dev_id = val; }

    // Generate consistent dev_id from host address and optional port
    // Returns "host:port" or "host" if port is empty
    static std::string dev_id_from_address(const std::string& host, const std::string& port = "");

    bool        local_use_ssl { true };
    bool        local_use_ssl_for_ftp { true };
    std::string get_ftp_folder();

    int         subscribe_counter{3};

    std::string dev_connection_type;    /* lan | cloud */
    std::string connection_type() const { return dev_connection_type; }
    bool is_lan_mode_printer() const { return dev_connection_type == "lan"; }
    bool is_cloud_mode_printer() const { return dev_connection_type == "cloud"; }

    std::chrono::system_clock::time_point last_cloud_msg_time_;
    std::chrono::system_clock::time_point last_lan_msg_time_;

    bool HasRecentCloudMessage();
    bool HasRecentLanMessage();

    std::string dev_connection_name;    /* lan | eth */

    /*access code*/
    bool has_access_right() const;
    bool is_access_revoked() const { return m_access_revoked; }
    void clear_access_revocation() { m_access_revoked = false; }
    void revoke_access();
    std::string get_access_code() const;
    void set_access_code(std::string code, bool only_refresh = true);
    // CA certificate the user chose for this LAN printer (see BBLocalMachine::ca_file).
    std::string get_ca_file() const { return ca_file; }
    void set_ca_file(std::string path, bool only_refresh = true);

    //PRINTER_TYPE printer_type = PRINTER_3DPrinter_UKNOWN;
    std::string printer_type;       /* model_id */
    // Runtime provenance: true only when printer_type came from a model the printer itself
    // advertised, not from a preset or a manual entry. Saved types load unverified.
    bool printer_model_advertised = false;
    bool has_advertised_printer_model() const { return printer_model_advertised && !printer_type.empty(); }
    // The model id the printer itself last reported, as reported, whether or not an installed vendor knows it (when
    // none does, printer_type stays empty); empty when it reported none. A sync can offer to install its vendor.
    std::string reported_printer_model;

    // id of the IPrinterAgent that was used to discover or bind this device (IPrinterAgent::get_agent_info().id,
    // e.g. "bbl"), stamped at creation time — not derived from get_agent(), since m_agent is a single
    // process-wide NetworkAgent shared by every MachineObject and gets repointed on agent swap
    // (see DeviceManager::set_agent()), so it can't tell which agent originally found this device.
    // We persist this as well so that when the printer agent is swapped, we don't show unrelated devices,
    // e.g. if the current printer agent is elegoo, we shouldn't show printers connected by BBL printer agent
    // under local machines.
    std::string printer_agent_id;

    std::string   get_show_printer_type() const;
    PrinterSeries get_printer_series() const;
    PrinterArch get_printer_arch() const;
    std::string get_printer_ams_type() const;
    wxString get_printer_type_display_str() const;
    std::string get_auto_pa_cali_thumbnail_img_str() const;

    // check printer device series
    std::string get_printer_series_str() const;

    static bool is_series_n(const std::string& series_str);
    static bool is_series_p(const std::string& series_str);
    static bool is_series_x(const std::string& series_str);
    static bool is_series_o(const std::string& series_str);

    bool is_series_n() const;
    bool is_series_p() const;
    bool is_series_x() const;
    bool is_series_o() const;
    bool can_use_emmc_print() const;

    void reload_printer_settings();
    std::string get_printer_thumbnail_img_str() const;

    std::string dev_product_name;       // set by iot service, get /user/print

    std::string bind_user_name;
    std::string bind_user_id;
    std::string bind_sec_link;
    std::string bind_ssdp_version;
    std::string bind_state;     /* free | occupied */
    bool is_avaliable() { return bind_state == "free"; }

    time_t last_alive;
    bool m_is_online;
    bool m_lan_mode_connection_state{false};
    bool m_set_ctt_dlg{ false };
    bool m_unsupported_dlg_shown{ false };
    void set_lan_mode_connection_state(bool state) {m_lan_mode_connection_state = state;};
    bool get_lan_mode_connection_state() {return m_lan_mode_connection_state;};
    void set_ctt_dlg( wxString text);
    void show_unsupported_dlg(int code);
    int  parse_msg_count = 0;
    int  keep_alive_count = 0;
    std::chrono::system_clock::time_point   last_update_time;   /* last received print data from machine */
    std::chrono::system_clock::time_point   last_utc_time;   /* last received print data from machine */
    std::chrono::system_clock::time_point   last_keep_alive;    /* last received print data from machine */
    std::chrono::system_clock::time_point   last_push_time;     /* last received print push from machine */
    std::chrono::system_clock::time_point   last_request_push;  /* last received print push from machine */
    std::chrono::system_clock::time_point   last_request_start; /* last received print push from machine */

    bool device_cert_installed = false;

    int m_active_state = 0; // 0 - not active, 1 - active, 2 - update-to-date
    bool is_tunnel_mqtt = false;

    //AmsTray vt_tray;                        // virtual tray
    // 64-bit: on Windows `long` is 32-bit and newer printers (e.g. H3C) report bits above 31.
    long long ams_exist_bits = 0;
    long long tray_exist_bits = 0;
    long long tray_is_bbl_bits = 0;
    long long tray_read_done_bits = 0;
    long long tray_reading_bits = 0;
    bool  ams_air_print_status { false };
    time_t ams_air_print_hold_start = 0; // when the user last changed it: an OPCP report waits 3 s to change it back
    /** Whether this printer supports virtual trays (external/manual filament loading).
     *  When true, vt_slot data is used by build_filament_ams_list() to include external filaments. */
    bool  ams_support_virtual_tray { true };
    time_t ams_user_setting_start = 0;
    time_t ams_switch_filament_start = 0;
    AmsStatusMain ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_IDLE;
    int   ams_status_sub = 0;
    int   ams_version = 0;

    int extrusion_cali_hold_count = 0;
    std::chrono::system_clock::time_point last_extrusion_cali_start_time;
    int extrusion_cali_set_tray_id = -1;
    std::chrono::system_clock::time_point extrusion_cali_set_hold_start;
    std::string  extrusion_cali_filament_name;

    bool is_in_extrusion_cali();
    bool is_extrusion_cali_finished();

    /* AMS */
    DevAms*     get_curr_Ams();
    DevAmsTray* get_curr_tray();
    DevAmsTray* get_ams_tray(std::string ams_id, std::string tray_id);;
    /* External (virtual tray) slot carrying the given virtual tray id, or nullptr if none does.
       Look up by id instead of a fixed pair index so any extruder count is supported. */
    DevAmsTray* get_external_virtual_tray(const std::string& ams_id);

    std::string  get_filament_id(std::string ams_id, std::string tray_id) const;
    std::string  get_filament_type(const std::string& ams_id, const std::string& tray_id) const;
    std::string  get_filament_display_type(const std::string& ams_id, const std::string& tray_id) const;

    // parse amsStatusMain and ams_status_sub
    void _parse_ams_status(int ams_status);

    bool is_target_slot_unload() const;
    bool can_unload_filament();

    void get_ams_colors(std::vector<wxColour>& ams_colors);

    /*extruder*/
    bool is_main_extruder_on_left() const { return false;  } // only means the extruder is on the left hand when extruder id is 0
    // Physical display order is distinct from the preset's logical-to-physical map.
    int display_index_for_device_tool(int tool_id) const;
    int device_tool_for_display_index(int display_index) const;
    // The name the Device tab's tool buttons give tool `tool` on a printer with more than two tools:
    // "T1" for tool 0.
    static wxString tool_display_name(int tool);
    // The entries of a tool picker on a printer with more than two tools: one per tool, in tool order,
    // named as the Device tab names the tools, so entry n is tool n. Empty with two tools or fewer,
    // whose pickers keep their left and right choice.
    [[nodiscard]] std::vector<wxString> tool_picker_names() const;
    bool is_multi_extruders() const;
    int  get_extruder_id_by_ams_id(const std::string& ams_id);
    // Orca: the printer preset's extruder index of device extruder extder_id
    int  get_preset_extruder_index(int extder_id) const;

    /* E3D has extra nozzle flow type info */
    bool has_extra_flow_type{false};

    // The device reported a nozzle type that names a flow variant (the "S"/"H" in
    // HS00/HH00).
    bool has_nozzle_flow_type_info{false};

    [[nodiscard]] bool is_nozzle_flow_type_supported() const;

    // True when the printer is connected through the Orca printer agent, which speaks OPCP. The
    // translated BBL stream uses the same canonical report grammar through its own agent, so
    // is_enable_np marks that canonical modern grammar while is_opcp stays tied to the Orca
    // agent's command dialect. is_enable_ams_np stays a separate legacy capability flag and is not
    // a report-grammar marker or a capacity limit.
    [[nodiscard]] bool is_opcp() const;
    // Whether the printer reports its tools, with each one's slots and loading state, in the per-tool
    // device.extruder block: Bambu's multi-tool format or OPCP's.
    [[nodiscard]] bool reports_tool_block() const { return is_enable_np || is_opcp(); }
    [[nodiscard]] bool supports_per_tool_commands() const;
    [[nodiscard]] bool supports_addressed_ams_commands() const;
    // Whether a silent printer is sent the pushing.start probe. An OPCP printer publishes at least
    // every 10 s (OPCP 02, Keep-alive and liveness), so it never is; another printer is until it
    // reports support_mqtt_alive, in its status or its agent's features.
    [[nodiscard]] bool probed_when_silent() const
    {
        return !is_opcp() && !is_support_mqtt_alive && !printer_supports_feature("support_mqtt_alive");
    }
    // The agent this printer belongs to: its own, or for a machine saved before agent ids existed, the
    // agent that connects it now. Empty when neither is known.
    [[nodiscard]] std::string effective_printer_agent_id() const;

    // OPCP slot addressing (OPCP 06, Slot identity and Units). Tool n's spool holder is ams_id
    // 255 - n for every tool the printer reports; a unit's lane reaches the tools its manifest
    // entry names for it.
    [[nodiscard]] bool          is_opcp_spool_holder(int ams_id) const;
    [[nodiscard]] std::set<int> opcp_slot_tools(int ams_id, int slot_id) const;
    // The tool a load of the slot goes to, always one the printer reports, and the tool holding the
    // slot that an unload of it empties; -1 for none. The wire unloads a tool, not a lane, so a slot
    // no tool holds has nothing to unload.
    [[nodiscard]] int           opcp_load_tool(int ams_id, int slot_id) const;
    [[nodiscard]] int           opcp_unload_tool(int ams_id, int slot_id) const;
    // The tool a box slot's filament is synced under: the one its unit files it under, or, when that is
    // a tool the printer does not report, as on a printer with more than 15 tools, the lowest reported
    // tool the lane reaches. None when the lane reaches no reported tool (OPCP 04, More than 15 tools).
    [[nodiscard]] std::optional<int> opcp_sync_tool(int ams_id, int slot_id) const;
    // Whether the user may ask the unit to read its spool tags: the printer takes print.ams_get_rfid
    // (support_fms) and the unit's topology entry has rfid true. No spool holder qualifies (OPCP 06,
    // print.ams_get_rfid).
    [[nodiscard]] bool          opcp_unit_reads_tags(int ams_id) const;
    // The curr_temp and tar_temp hints of a load of the slot, each the midpoint of a slot's nozzle
    // range: from a spool holder both its own, from a box slot the current tool's slot and the target;
    // both -1 when a slot they come from has no range (OPCP 06, print.ams_change_filament).
    [[nodiscard]] std::pair<int, int> opcp_load_temp_hints(int ams_id, int slot_id);
    [[nodiscard]] wxString get_nozzle_replace_url() const;

    /*online*/
    bool   online_rfid;
    bool   online_ahb;
    int    online_version = -1;
    int    last_online_version = -1;

    /* temperature */
    float  chamber_temp;
    float  chamber_temp_target;
    float  frame_temp;
    // Whether an OPCP printer has reported chamber_temper, its chamber's current temperature.
    bool   chamber_temp_reported = false;
    // Whether the Device tab shows the chamber's current temperature: on the X1 series, and on an OPCP
    // printer once it has reported one (OPCP 04, Temperatures).
    [[nodiscard]] bool shows_chamber_temp() const;

    /* signals */
    std::string wifi_signal;
    std::string link_th;
    std::string link_ams;
    bool        network_wired { false };

    /* parts */
    DevExtderSystem* GetExtderSystem() const { return m_extder_system; }
    std::weak_ptr<DevExtensionTool> GetExtensionTool() const { return m_extension_tool; }

    DevNozzleSystem* GetNozzleSystem() const { return m_nozzle_system;}

    /* print-dispatch nozzle mapping (H2C hotend rack); result stays empty for non-rack printers */
    std::shared_ptr<DevNozzleMappingCtrl> get_nozzle_mapping_result() const { return m_nozzle_mapping_ptr; }
    void clear_auto_nozzle_mapping();// defined in DevMappingNozzle.cpp

    std::shared_ptr<DevFilaSystem>   GetFilaSystem() const { return m_fila_system;}
    DevFilaSwitch*   GetFilaSwitch() const { return m_fila_switch;}
    bool             HasAms() const;

    DevLamp*         GetLamp() const { return m_lamp; }
    DevFan*          GetFan() const { return m_fan; }
    DevBed *         GetBed() const { return m_bed; };
    DevStorage      *GetStorage() const { return m_storage; }

    DevCtrl*   GetCtrl() const { return m_ctrl; }       /* ctrl*/
    DevHMS*    GetHMS() const { return m_hms_system; }   /* hms*/
    DevConfig* GetConfig() const { return m_config; } /* config*/

    DevPrintOptions*      GetPrintOptions() const { return m_print_options; } /* print options */
    DevPrintingSpeedLevel GetPrintingSpeedLevel() const; /* print speed */

    /* upgrade */
    bool upgrade_force_upgrade { false };
    bool upgrade_new_version { false };
    bool upgrade_consistency_request { false };
    DevFirmwareUpgradingState upgrade_display_state { DevFirmwareUpgradingState::UpgradingUnavaliable };
    int upgrade_display_hold_count = 0;
    PrinterFirmwareType       firmware_type; // engineer|production
    PrinterFirmwareType       lifecycle { PrinterFirmwareType::FIRMWARE_TYPE_PRODUCTION };
    std::string upgrade_progress;
    std::string upgrade_message;
    std::string upgrade_status;
    std::string upgrade_module;
    std::string ams_new_version_number;
    std::string ota_new_version_number;
    std::string ahb_new_version_number;
    int get_version_retry = 0;

    DevFirmwareVersionInfo air_pump_version_info;
    DevFirmwareVersionInfo laser_version_info;
    DevFirmwareVersionInfo cutting_module_version_info;
    DevFirmwareVersionInfo extinguish_version_info;
    DevFirmwareVersionInfo rotary_version_info;
    DevFirmwareVersionInfo exhaustfan_version_info;
    DevFirmwareVersionInfo amshub_version_info;
    DevFirmwareVersionInfo filatrack_version_info;
    std::map<std::string, DevFirmwareVersionInfo> module_vers;
    std::map<std::string, DevFirmwareVersionInfo> new_ver_list;
    bool    m_new_ver_list_exist = false;
    int upgrade_err_code = 0;
    std::vector<FirmwareInfo> firmware_list;

    std::string get_firmware_type_str();
    std::string get_lifecycle_type_str();
    bool is_in_upgrading() const;
    bool is_upgrading_avalable();
    int get_upgrade_percent() const;
    std::string get_ota_version();
    bool check_version_valid();
    wxString get_upgrade_result_str(int upgrade_err_code);
    // key: ams_id start as 0,1,2,3
    std::map<int, DevFirmwareVersionInfo> get_ams_version();

    void clear_version_info();
    void store_version_info(const DevFirmwareVersionInfo& info);

    /* printing */
    std::string print_type;
    //float   nozzle { 0.0f };        // default is 0.0f as initial value
    bool    is_220V_voltage { false };
    // True once a canonical device.power.input_voltage_v measurement set is_220V_voltage. An X1
    // with no measured voltage keeps the conservative 110 °C limit rather than assuming 120 V.
    bool    is_220V_voltage_measured { false };

    int     mc_print_stage;
    int     mc_print_sub_stage;
    int     mc_print_error_code;
    // Diagnostic text associated with the current print_error.
    std::string m_opcp_error_message;
    int     mc_print_line_number;
    int     mc_print_percent;       /* left print progess in percent */
    int     mc_left_time;           /* left time in seconds */
    // The gcode_state an OPCP printer last reported, whose change ends its built-in calibration
    // (parse_state_changed_event()).
    std::string last_opcp_print_status;
    // The axes an OPCP printer reports homed (homed_axes), "" when none is; unset for a
    // printer that has not sent the field, which is treated as every axis homed.
    std::optional<std::string> m_homed_axes;
    // The outcome of an OPCP printer's print.home (home_state): "homing", "idle" or "failed";
    // unset for a printer that has not sent the field.
    std::optional<std::string> m_home_state;
    int     hw_switch_state;
    bool    is_system_printing();

    uint32_t print_error;
    // A print_error that is not a valid uint32 keeps its text here instead of being
    // folded into a numeric code. Empty means print_error alone identifies the error.
    std::string m_print_error_raw;
    // Counts every change of the reported print_error identity (a clear included), so a
    // fault that clears and comes back as the same code is still a new fault to present.
    std::uint64_t m_print_error_episode = 0;
    bool has_print_error() const { return print_error != 0 || !m_print_error_raw.empty(); }
    // Whether print_error names a fault to show. An OPCP printer reports a cancelled job as FAILED
    // with the cancel code 0x0300400C, which is no fault (OPCP 04, Print state machine); a raw
    // text identity is still a visible fault.
    [[nodiscard]] bool print_error_is_fault() const;
    [[nodiscard]] bool print_error_needs_dialog() const;
    [[nodiscard]] std::uint64_t print_error_episode() const { return m_print_error_episode; }
    std::string m_print_error_img_id;
    static std::string get_error_code_str(uint32_t error_code);
    std::string get_print_error_str() const { return MachineObject::get_error_code_str(this->print_error); }

    std::unordered_set<GUI::DeviceErrorDialog*> m_command_error_code_dlgs;
    // Returns false when the catalogue entry suppresses the dialog, so the caller can
    // still surface the reply's request failure.
    bool  add_command_error_code_dlg(uint32_t command_err, nlohmann::json action_json = nlohmann::json{},
                                    const std::string& detail = std::string{});

    int     curr_layer = 0;
    int     total_layers = 0;
    bool    is_support_layer_num { false };
    bool    nozzle_blob_detection_enabled{ false };
    time_t  nozzle_blob_detection_hold_start = 0;

    bool    is_support_new_auto_cali_method{false};
    int last_cali_version = -1;
    int cali_version = -1;
    // Records a changed cali_version and says whether the pressure-advance table must be read again for
    // it. An OPCP printer keeps the table only while it reports a cali_version of 0 or more (OPCP 05,
    // Calibration), so a change to a negative one asks for nothing.
    bool take_cali_version_change();
    float                      cali_selected_nozzle_dia { 0.0 };
    // 1: record when start calibration in preset page
    // 2: reset when start calibration in start page
    // 3: save tray_id, filament_id, setting_id, and name, nozzle_dia
    std::vector<CaliPresetInfo> selected_cali_preset;
    float                      cache_flow_ratio { 0.0 };
    bool                       cali_finished = true;
    FlowRatioCalibrationType   flow_ratio_calibration_type = FlowRatioCalibrationType::COMPLETE_CALIBRATION;

    ManualPaCaliMethod         manual_pa_cali_method = ManualPaCaliMethod::PA_LINE;
    bool                       has_get_pa_calib_tab{ false };
    bool                       request_tab_from_bbs { false };
    // The sequence ids of the extrusion_cali_get requests whose replies an OPCP printer's table read
    // still awaits, and whether one of its replies so far succeeded.
    std::set<int>              pa_tab_reads;
    bool                       pa_tab_read_succeeded { false };
    // An OPCP printer's table is read whole, by the request numbered pa_tab_whole_read. One whose table does not
    // fit a reply is read once per nozzle diameter instead (pa_tab_by_diameter), each diameter read kept in
    // hundredths of a millimetre, so that a diameter fitted later is read too.
    int                        pa_tab_whole_read { -1 };
    bool                       pa_tab_by_diameter { false };
    std::set<long>             pa_tab_diameters;
    // Full-table extrusion_cali_get filters, keyed by the request sequence id so concurrent reads do
    // not overwrite each other. -1 diameter / -1 extruder means no filter on that field.
    struct PaTabFilter
    {
        float nozzle_diameter = -1.0f;
        bool  use_extruder_id = false;
        int   extruder_id     = -1;
    };
    std::map<int, PaTabFilter> pa_tab_filters;
    std::vector<PACalibResult> pa_calib_tab;
    bool                       get_pa_calib_result { false };
    std::vector<PACalibResult> pa_calib_results;
    bool                       get_flow_calib_result { false };
    std::vector<FlowRatioCalibResult> flow_ratio_results;
    void reset_pa_cali_history_result()
    {
        has_get_pa_calib_tab = false;
        pa_calib_tab.clear();
    }

    void reset_pa_cali_result() {
        get_pa_calib_result = false;
        pa_calib_results.clear();
    }

    void reset_flow_rate_cali_result() {
        get_flow_calib_result = false;
        flow_ratio_results.clear();
    }

    bool check_pa_result_validation(PACalibResult& result);

    std::vector<int> stage_list_info;
    int stage_curr = 0;
    int stage_remaining_seconds = 0; 
    int m_push_count = 0;
    int m_full_msg_count = 0; /*the full message count, there are full or diff messages from network*/
    bool calibration_done { false };

    bool is_axis_at_home(std::string axis);

    bool is_filament_at_extruder();

    wxString get_curr_stage();
    int get_curr_stage_idx();
    int get_stage_remaining_seconds() const { return stage_remaining_seconds; }

    bool is_in_calibration();
    bool is_calibration_running();
    bool is_calibration_done();

    // The console's log: what it sent and the refusals the replies brought, oldest first. It keeps
    // the latest kConsoleLogLines lines; console_lines_logged counts every line ever logged, so the
    // console window can tell which lines it has yet to show.
    struct ConsoleLine
    {
        enum class Kind { Sent, Error };
        Kind        kind = Kind::Sent;
        std::string text;
    };
    static constexpr std::size_t kConsoleLogLines = 2000;
    std::deque<ConsoleLine>      console_log;
    std::size_t                  console_lines_logged = 0;

    void parse_state_changed_event();
    void parse_opcp_printer_state(const nlohmann::json& print);
    void parse_opcp_tools(const nlohmann::json& print);
    void parse_opcp_topology(const nlohmann::json& topology);
    void parse_opcp_message(nlohmann::json& j, bool key_field_only, bool full_snapshot = false);
    // Reads the private vendor transport/profile state the printer agent keeps outside canonical
    // status. It never enters serialized status/replies/logs.
    void refresh_private_transport_state();
    OpcpReplyFeedback present_opcp_reply_condition(const nlohmann::json& reply, bool key_field_only, bool print_namespace);
    bool parse_opcp_info(nlohmann::json& info);
    void parse_opcp_capability_flags(const nlohmann::json& print);
    void parse_opcp_command_notices(nlohmann::json& print, const std::string& command, int sequence_id, bool key_field_only,
                                    OpcpReplyFeedback feedback);
    void parse_opcp_system_reply(const nlohmann::json& system);
    void parse_opcp_status(nlohmann::json& print, bool key_field_only, bool full_snapshot = false);
    void parse_opcp_upgrade_state(nlohmann::json& print);
    void parse_opcp_camera_state(nlohmann::json& print);
    void parse_opcp_print_reply(nlohmann::json& print, const std::string& command, bool key_field_only,
                                OpcpReplyFeedback feedback);
    void handle_ams_filament_setting_ack(const nlohmann::json& reply);
    void handle_legacy_xcam_control_echo(const nlohmann::json& reply);
    static bool fill_pa_calibration_common(const nlohmann::json& row, PACalibResult& result,
                                           float default_diameter, float default_k, float default_n);
    void parse_opcp_camera_reply(nlohmann::json& camera);
    void parse_opcp_upgrade_reply(nlohmann::json& upgrade);
    // A print.gcode_line reply to the console's request: a refusal goes to the log.
    void parse_opcp_console_reply(const nlohmann::json& print);
    void log_console(ConsoleLine::Kind kind, const std::string& text);

    /* printing status */
    std::string print_status;      /* enum string: FINISH, SLICING, RUNNING, PAUSE, INIT, FAILED */
    // Goes up with each job that starts, and with one found running after reset(), so that two jobs of the
    // same file are told apart.
    int         job_start_count = 0;
    int queue_number = 0;
    std::string iot_print_status;  /* iot */
    int                printing_speed_mag = 100;
    int get_bed_temperature_limit();
    bool is_filament_installed();

    /* camera */
    bool has_ipcam { false };
    bool camera_recording { false };
    bool camera_recording_when_printing { false };
    bool camera_timelapse { false };
    time_t  camera_recording_ctl_start = 0;
    int  camera_timelapse_hold_count = 0;
    // The latest camera.ipcam_timelapse this client sent and the setting before it, which a refusal
    // puts back at once instead of after the hold.
    int  camera_timelapse_sequence_id = -1;
    bool camera_timelapse_before_request = false;
    int  camera_resolution_hold_count = 0;
    std::string camera_resolution            = "";
    std::vector<std::string> camera_resolution_supported;
    bool xcam_first_layer_inspector { false };
    time_t  xcam_first_layer_hold_start = 0;
    std::string local_rtsp_url;
    std::string webcam_stream_url;
    std::string tutk_state;
    LiveviewLocal liveview_local{ LiveviewLocal::LVL_None };
    LiveviewRemote liveview_remote{ LiveviewRemote::LVR_None};
    FileLocal file_local{ FileLocal::FL_None };
    FileRemote file_remote{ FileRemote::FR_None };

    enum PlateMakerDectect : int
    {
        POS_CHECK      = 1,
        TYPE_POS_CHECK = 2,
    };

    enum DoorOpenCheckState : int
    {
        DOOR_OPEN_CHECK_DISABLE            = 0,/*do nothing*/
        DOOR_OPEN_CHECK_ENABLE_WARNING     = 1,/*warning*/
        DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT = 2,/*pause print*/
    };

    enum DeviceMode : unsigned int
    {
        DEVICE_MODE_FDM   = 0x00000001,
        DEVICE_MODE_LASER = 0x00000010,
        DEVICE_MODE_CUT   = 0x00000100,
    };

    bool        file_model_download{false};
    bool        virtual_camera{false};
    bool        m_has_timelapse_kit{false};

    bool xcam_ai_monitoring{ false };
    bool xcam_disable_ai_detection_display{false};
    bool xcam_spaghetti_detection{false};
    bool xcam_purgechutepileup_detection{false};
    bool xcam_nozzleclumping_detection{false};
    bool xcam_airprinting_detection{false};

    time_t xcam_ai_monitoring_hold_start = 0;
    std::string xcam_ai_monitoring_sensitivity;
    std::string xcam_spaghetti_detection_sensitivity;
    std::string xcam_purgechutepileup_detection_sensitivity;
    std::string xcam_nozzleclumping_detection_sensitivity;
    std::string xcam_airprinting_detection_sensitivity;

    bool xcam_buildplate_marker_detector{ false };
    time_t  xcam_buildplate_marker_hold_start = 0;
    bool xcam_auto_recovery_step_loss{ false };
    bool xcam_allow_prompt_sound{ false };
    bool xcam_filament_tangle_detect{ false };
    time_t  xcam_auto_recovery_hold_start = 0;
    time_t  xcam_prompt_sound_hold_start = 0;
    time_t  xcam_filament_tangle_detect_hold_start = 0;

    // part skip
    std::vector<int> m_partskip_ids;

    /*target from Studio-SwitchBoard, default to INVALID_NOZZLE_ID if no switching control from PC*/
    int targ_nozzle_id_from_pc = INVALID_EXTRUDER_ID;
    // Whether a job keeps the Device tab from switching tools. An OPCP printer refuses a switch while a
    // job is in progress, paused included (OPCP 05, print.select_extruder); another printer takes one
    // while its job is paused.
    [[nodiscard]] bool job_blocks_tool_switch();
    // Whether the Device tab offers to switch tools: an OPCP printer takes print.select_extruder only
    // when its manifest says support_tool_select.
    [[nodiscard]] bool offers_tool_switch() const;
    // Whether a slot's filament may be set while a job runs: an OPCP printer takes
    // print.ams_filament_setting at any time once it reports support_filament_slots; another printer
    // says so in its own flag.
    [[nodiscard]] bool allows_slot_edit_while_printing() const;
    //supported features

    bool is_support_build_plate_marker_detect{false};
    PlateMakerDectect m_plate_maker_detect_type{ POS_CHECK };

    /*PA flow calibration is using in sending print*/
    bool is_support_pa_calibration{false};
    bool is_support_flow_calibration{false};

    bool is_support_send_to_sdcard {false};

    bool is_support_filament_backup{false};
    bool is_support_timelapse{false};
    bool is_support_update_remain{false};
    int  is_support_bed_leveling = 0;/*0: false; 1; on/off 2: auto/on/off*/
    bool is_support_auto_recovery_step_loss{false};
    bool is_support_ams_humidity {false};
    bool is_support_prompt_sound{false};
    bool is_support_filament_tangle_detect{false};
    bool is_support_1080dpi {false};
    bool is_support_cloud_print_only {false};
    bool is_support_command_ams_switch{false};
    bool is_support_mqtt_alive {false};
    bool is_support_tunnel_mqtt{false};
    bool is_support_motor_noise_cali{false};
    bool is_support_wait_sending_finish{false};
    bool is_support_user_preset{false};
    bool is_support_nozzle_blob_detection{false};
    bool is_support_air_print_detection{false};
    // An OPCP printer's purification after a print, as its manifest's support_air_purification says: 0 none,
    // 1 filtered inside, 2 also exhausted outside.
    int  opcp_air_purification{0};
    // An OPCP printer's flow dynamics and nozzle offset calibrations, as its flags say: 0 none, 1 on or off,
    // 2 also left to the printer. A print's own options offer them at that level (OPCP 07, Job options).
    int  opcp_pa_calibration{0};
    int  opcp_nozzle_offset_calibration{0};
    bool is_support_agora{false};
    bool is_support_upgrade_kit{false};
    bool is_support_zone_drying{false};
    bool is_support_consistency_recovery{false};
    bool is_support_remote_liveview{false};
    bool is_support_remote_file_transfer{false};
    bool is_support_model_download{false};
    bool is_support_filament_setting_inprinting{false};
    bool is_support_internal_timelapse { false };
    bool m_support_mqtt_homing { false };
    bool is_support_brtc{false};
    bool is_support_ext_change_assist{false};
    bool is_support_partskip{false};
    bool is_support_skip_objects{false}; // OPCP manifest support_skip_objects
    bool is_support_files_batch{false};  // OPCP manifest support_files_batch
    bool is_support_print_history_delete{false}; // OPCP manifest support_print_history_delete
    bool is_support_refresh_nozzle{false};

      // refine printer function options
    bool is_support_spaghetti_detection{false};
    bool is_support_purgechutepileup_detection{false};
    bool is_support_nozzleclumping_detection{false};
    bool is_support_airprinting_detection{false};
    bool is_support_idelheadingprotect_detection{false};

    // timelapse storage check result (temp state from MQTT response)
    std::atomic<bool> timelapse_storage_check_done { false };
    int timelapse_storage_check_result { -1 };
    bool timelapse_storage_is_enough { true };
    int timelapse_storage_file_count { 0 };
    // An OPCP printer's replies to the check and to the deletion of the oldest videos echo no
    // sub_command, so they are matched by the sequence ids of the requests (OPCP 08, Timelapse storage).
    int timelapse_check_sequence_id { -1 };
    int timelapse_delete_sequence_id { -1 };
    std::atomic<bool> timelapse_delete_done { false };
    // The free and total room of an OPCP printer's timelapse storage in KiB, from status
    // device.cam; unset while the printer does not report them.
    std::optional<std::uint64_t> timelapse_free_kb;
    std::optional<std::uint64_t> timelapse_total_kb;

    // capability / job-option flags
    bool is_support_print_with_emmc{false};
    bool is_support_remote_dry = false;
    bool is_support_check_track_switch_match_slice_printer{false};
    bool is_support_pa_mode{false};
    bool is_support_filament_manual_multi_color{false};
    std::optional<bool> m_firmware_support_print_tpu_left;

    bool installed_upgrade_kit{false};
    int  bed_temperature_limit = -1;

    /*nozzle temp range*/
    std::vector<int>    nozzle_temp_range;

    /*temp temp range*/
    std::vector<int>    bed_temp_range;



    /* machine mqtt apis */
    int connect();
    int disconnect();

    json_diff print_json;

    /* Project Task and Sub Task */
    std::string  project_id_;
    std::string  profile_id_;
    std::string  task_id_;
    std::string  subtask_id_;
    std::string  job_id_;
    std::string  last_subtask_id_;
    // note: printer-agent-supplied thumbnail url, empty when the agent supplies none.
    std::string  m_agent_thumbnail_url;
    BBLSliceInfo* slice_info {nullptr};
    boost::thread* get_slice_info_thread { nullptr };
    boost::thread* get_model_task_thread { nullptr };

    bool any_loaded_filament_is_stringing_prone() const;

    /* job attr */
    int jobState_ = 0;

    /* key: sequence id, value: callback */

    bool is_makeworld_subtask();

    /* device type */
    DeviceMode  m_device_mode{ DEVICE_MODE_FDM };
    inline bool is_fdm_type() const { return m_device_mode == DEVICE_MODE_FDM; }

    int m_plate_index { -1 };
    std::string m_gcode_file;
    int gcode_file_prepare_percent = 0;
    BBLSubTask* subtask_;
    BBLModelTask *model_task { nullptr };
    DevPrintTaskRatingInfo*  rating_info { nullptr };
    int           request_model_result             = 0;
    bool          get_model_mall_result_need_retry = false;

    std::string obj_subtask_id;     // subtask_id == 0 for sdcard
    std::string subtask_name;
    bool is_sdcard_printing();
    bool is_timelapse();
    bool is_recording_enable();
    bool is_recording();


    int get_liveview_remote();
    int get_file_remote();

    std::string parse_version();
    void parse_version_func();
    bool is_studio_cmd(int seq);

    /* quick check*/
    bool canEnableTimelapse(wxString& error_message) const;
    bool is_timelapse_storage_low(const std::string& storage) const;

    /* command commands */
    int command_get_version(bool with_retry = true);
    int command_request_push_all(bool request_now = false);
    // A new session of the printer's transport starts its status stream anew. An OPCP printer's diffs
    // merge only into a full snapshot of the same session, which the session's pushall brings, so the
    // stored copy is dropped (OPCP 04, Full snapshots and diffs); another printer keeps it. The commands
    // the printer answered "unsupported command" are offered again, since a new session may be
    // another firmware's.
    void start_status_session();
    int command_pushing(std::string cmd);
    int command_clean_print_error(std::string task_id, uint32_t print_error);
    int command_clean_print_error_uiop(uint32_t print_error);
    // Whether an OPCP printer may be sent an error-dialog command for `error_code`: only while it
    // reports a nonzero numeric fault that `error_code` matches (OPCP 05, Error dialog). Every other
    // printer may.
    [[nodiscard]] bool error_dialog_command_allowed(uint32_t error_code) const;
    int command_set_printer_nozzle(std::string nozzle_type, float diameter);
    int command_set_printer_nozzle2(int id, std::string nozzle_type, float diameter);
    int command_get_access_code();
    int command_start_camera();
    int command_ack_proceed(nlohmann::json& proceed);
    // Whether the user may stop the chamber-air purification an OPCP printer runs after a print: it
    // reports stage 66 and lists print.close_air_filt (OPCP 05, print.close_air_filt).
    bool can_skip_air_purification() const;
    int command_purification_disable();
    int command_dont_remind_next_time(nlohmann::json& mqtt_guard_json);

    /* command upgrade */
    int command_upgrade_confirm();
    int command_consistency_upgrade_confirm();
    int command_upgrade_firmware(FirmwareInfo info);
    int command_upgrade_module(std::string url, std::string module_type, std::string version);

    /* control apis */
    int command_xyz_abs();
    int command_auto_leveling();
    int command_go_home();

    int command_task_abort();
    /* cancelled the job_id */
    int command_task_partskip(std::vector<int> part_ids);
    int command_task_cancel(std::string job_id);
    int command_task_pause();
    int command_task_resume();

    // The Device tab's controls of an OPCP printer that no other printer offers (OPCP 05). Each is
    // offered while offers_command() holds for its command.
    int command_emergency_stop();
    int command_motors_off();
    // Whether the printer takes print.motors_off now: not while a job is preparing, printing or paused,
    // since a paused job could not resume at its place (OPCP 05, print.motors_off).
    [[nodiscard]] bool can_turn_motors_off() const;
    // Sends what a person typed into the console as one print.gcode_line, its lines ending with "\n",
    // and logs it; -1 when the text holds no command.
    int command_console_gcode(const std::string& typed);
    // Whether the Device tab offers the OPCP control that sends `command` ("print.motors_off"): an
    // OPCP printer offers it until it answers the command -19 "unsupported command", for the rest of
    // the session (start_status_session()).
    [[nodiscard]] bool offers_command(const std::string& command) const;
    // Records that the printer answered `command` ("print.motors_off") -19 "unsupported command", which
    // offers_command() then refuses. True when the app hides that command's control instead of telling
    // the refusal.
    bool opcp_note_unsupported(const std::string& command, int failure, const std::string& reason);

    // The OPCP extensions of the printer (OPCP 12, The extensions object): the latest capability
    // manifest lists every extension by name with its capabilities, and status carries its live
    // state. A manifest that stops listing an extension drops both.
    struct OpcpExtensionReply
    {
        bool            ok     = false;
        int             result = 0;
        std::string     name;
        std::string     action;
        std::string     reason;
        nlohmann::json extension = nlohmann::json::object();
    };
    struct OpcpExtensionRequest
    {
        std::string name;
        std::string action;
    };
    std::vector<std::string>         opcp_extension_names() const;
    std::optional<nlohmann::json>    opcp_extension_capabilities(const std::string& name) const;
    std::optional<nlohmann::json>    opcp_extension_state(const std::string& name) const;
    std::optional<OpcpExtensionReply> opcp_extension_reply(const std::string& name) const;
    // Sends system.ext_cmd for an extension the latest manifest lists (OPCP 05, system.ext_cmd).
    // -1 for an invalid name, action or parameters; ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED when the
    // manifest does not list the extension.
    int command_opcp_extension(const std::string& name, const std::string& action,
                                const nlohmann::json& params = nlohmann::json::object());

    // The print history of an OPCP printer, which the Storage tab's History view shows (OPCP 05,
    // info.get_print_history). It is read only while the view needs it: command_get_print_history()
    // asks for its query's page, and a page from offset 0 replaces what an earlier one gave while a
    // later page is appended.
    enum class PrintHistoryState { None, Waiting, Ready, Failed };
    static constexpr int                       kPrintHistoryLimit   = 50;
    static constexpr std::chrono::seconds      kPrintHistoryTimeout{15};
    int command_get_print_history(const OPCP::info::PrintHistoryQuery& query = OPCP::info::PrintHistoryQuery{});
    // Asks for the next page of the latest query, from the number of jobs received so far.
    int command_more_print_history();
    // Waiting reads Failed once the request has gone unanswered for kPrintHistoryTimeout.
    [[nodiscard]] PrintHistoryState print_history_state(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;
    std::vector<OPCP::PrintJob> print_history;
    bool                        print_history_truncated = false;
    // The reply's `total`: how many jobs match the query, or nullopt from a printer that gave none.
    std::optional<std::int64_t> print_history_total;
    // How many jobs this query's pages have received, which the next page's offset counts past.
    int                         print_history_received = 0;
    // The printer's reason for refusing the latest request, when it gave one.
    std::string                 print_history_failure;
    // Counts the requests sent and the replies taken, so a view redraws only when either changed.
    int                         print_history_updates = 0;

    // Deleting jobs of an OPCP printer's history, by ids, by a started_time range or all (OPCP 05,
    // info.delete_print_history), while its manifest reports support_print_history_delete.
    enum class PrintHistoryDeleteState { None, Waiting, Ready, Failed };
    [[nodiscard]] bool supports_print_history_delete() const;
    int command_delete_print_history_ids(const std::vector<std::string>& ids);
    int command_delete_print_history_range(std::optional<std::int64_t> since, std::optional<std::int64_t> until);
    int command_delete_print_history_all();
    // Waiting reads Failed once the request has gone unanswered for kPrintHistoryTimeout.
    [[nodiscard]] PrintHistoryDeleteState print_history_delete_state(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;
    OPCP::PrintHistoryDeleteOutcome print_history_delete;
    // Counts the requests sent and the replies taken, so a view redraws only when either changed.
    int                              print_history_delete_updates = 0;

    // Whether a print an OPCP printer starts first has its timelapse storage checked, with the delete-oldest
    // question when it lacks room: while the printer reports support_timelapse and the print records one, by
    // its own timelapse option or, a print without one, by the printer's setting (OPCP 08, Timelapse storage).
    [[nodiscard]] bool checks_timelapse_storage(std::optional<bool> timelapse = std::nullopt) const;
    // Whether the latest check of an OPCP printer's timelapse storage answered that it lacks room for the
    // print's video and holds videos whose deletion would make some.
    [[nodiscard]] bool timelapse_storage_lacks_room() const;

    int command_hms_idle_ignore(const std::string &error_str, int type);
    int command_hms_resume(const std::string& error_str, const std::string& job_id);
    int command_hms_ignore(const std::string& error_str, const std::string& job_id);
    int command_hms_stop(const std::string &error_str, const std::string &job_id);
    // Silences the buzzer from the error dialog that shows `error_code`; an OPCP printer only while it
    // reports a fault matching it (error_dialog_command_allowed).
    int command_stop_buzzer(uint32_t error_code);

    /* temp*/
    bool m_support_mqtt_bet_ctrl = false;
    int command_set_bed(int temp);
    int command_set_nozzle(int temp);
    int command_set_nozzle_new(int nozzle_id, int temp);
    int command_refresh_nozzle();
    int command_set_chamber(int temp);
    // Whether the job may be resumed only at the printer, as certain processing tasks (such as laser) are:
    // check_resume_condition()'s rule, which it tells the person in a dialog.
    bool resume_only_at_printer() const;
    int check_resume_condition();
    bool printer_supports_command(const char* command) const;
    bool printer_supports_feature(const char* feature) const;
    bool printer_uses_filament_mapping() const;
    // The per-tray flow-dynamics K/N records are a Bambu firmware feature. Other
    // agents have no printer-side calibration to read or write, so the AMS UI must
    // not offer K/N for them.
    bool supports_extrusion_cali() const;
    // Whether the slot dialog offers the entries of the printer's pressure-advance table and sends the
    // one picked for a slot: a Bambu printer's, or an OPCP printer's while it keeps a table
    // (cali_version, OPCP 05 print.extrusion_cali_sel).
    [[nodiscard]] bool selects_pa_entry() const { return (supports_extrusion_cali() || is_opcp()) && cali_version >= 0; }
    // Whether the job panel offers to skip objects of the job: a Bambu printer's when it says it can, an OPCP
    // printer's while it can and the job is a sliced project, whose objects a plain G-code lacks. Whether
    // the job's plate labels its objects is known only from the project, which the skip dialog reads
    // (OPCP 07, Objects of a job).
    [[nodiscard]] bool offers_part_skip() const;
    // Whether an entry of a pressure-advance table is for the nozzle tool `extruder_id` holds
    // now: the entry's tool, diameter and flow. An entry that names no nozzle fits any flow, and
    // a nozzle that reports none takes an entry of any (OPCP 05, Calibration).
    [[nodiscard]] bool pa_entry_fits_tool(const PACalibResult& entry, int extruder_id) const;
    // Whether this printer speaks Bambu's protocol and layout (AMS ids, external slots, nozzles,
    // camera). With printer agents on, its own agent decides; otherwise, or while its agent is
    // unknown, the printer preset's vendor does, as it always has.
    bool is_bbl_agent_printer() const;
    // Whether is_bbl_agent_printer() answers from this printer's own agent, not the preset.
    bool knows_own_agent() const;
    // ams controls
    //int command_ams_switch(int tray_index, int old_temp = 210, int new_temp = 210);
    int command_ams_change_filament(bool load, std::string ams_id, std::string slot_id, int old_temp = 210, int new_temp = 210, std::optional<int> extruder_id = std::nullopt);
    int command_ams_user_settings(bool start_read_opt, bool tray_read_opt, bool remain_flag = false);
    int command_ams_switch_filament(bool switch_filament);
    int command_ams_air_print_detect(bool air_print_detect);
    int command_ams_calibrate(int ams_id);
    int command_ams_filament_settings(int ams_id, int slot_id, std::string filament_id, std::string setting_id, std::string tray_color, std::string tray_type, int nozzle_temp_min, int nozzle_temp_max, const std::vector<std::string>& tray_colors = {}, int tray_ctype = 2);
    int command_ams_select_tray(std::string tray_id);
    int command_ams_refresh_rfid(int ams_id, int slot_id);
    int command_ams_control(std::string action);
    int command_ams_drying_stop();
    int command_start_extrusion_cali(int tray_index, int nozzle_temp, int bed_temp, float max_volumetric_speed, std::string setting_id = "");
    int command_stop_extrusion_cali();
    int command_extrusion_cali_set(int tray_index, std::string setting_id, std::string name, float k, float n, int bed_temp = -1, int nozzle_temp = -1, float max_volumetric_speed = -1);

    // set printing speed
    int command_set_printing_speed(DevPrintingSpeedLevel lvl);

    //set prompt sound
    int command_set_prompt_sound(bool prompt_sound);

    //set fliament tangle detect
    int command_set_filament_tangle_detect(bool fliament_tangle_detect);


    // set print option
    int command_set_printing_option(bool auto_recovery);

    int command_nozzle_blob_detect(bool nozzle_blob_detect);

    // axis string is X, Y, Z, E
    bool m_support_mqtt_axis_control = false;
    int command_axis_control(std::string axis, double unit = 1.0f, double input_val = 1.0f, int speed = 3000);

    int command_extruder_control(int nozzle_id, double val);
    // calibration printer
    bool is_support_command_calibration();
    int command_start_calibration(bool vibration, bool bed_leveling, bool xcam_cali, bool motor_noise, bool nozzle_cali, bool bed_cali, bool clumppos_cali);

    // PA calibration
    int command_start_pa_calibration(const X1CCalibInfos& pa_data, int mode = 0);  // 0: automatic mode; 1: manual mode. default: automatic mode
    int command_set_pa_calibration(const std::vector<PACalibResult>& pa_calib_values, bool is_auto_cali);
    int command_delete_pa_calibration(const PACalibIndexInfo& pa_calib);
    int command_get_pa_calibration_tab(const PACalibExtruderInfo& calib_info);
    // Reads an OPCP printer's whole pressure-advance table: one extrusion_cali_get for every filament
    // of each distinct nozzle diameter it lists in device.nozzle, or of tool 0's while it lists none.
    // Each reply holds one diameter's entries, and the replies of one read merge into pa_calib_tab.
    int command_get_opcp_pa_table();
    // Reads the table for the nozzle diameters of an OPCP printer not read yet, while its table is read by
    // diameter; nothing otherwise.
    int command_get_new_opcp_pa_diameters();
    bool supports_full_pa_calib_table() const;
    int command_get_pa_calibration_result(float nozzle_diameter);
    int commnad_select_pa_calibration(const PACalibIndexInfo& pa_calib_info);

    // flow ratio calibration
    int command_start_flow_ratio_calibration(const X1CCalibInfos& calib_data);
    int command_get_flow_ratio_calibration_result(float nozzle_diameter);

    // camera control
    // Whether the camera settings offer the recording switch: a printer with a camera, and an OPCP one
    // only while it reports storage, which camera.ipcam_record_set needs (OPCP 05, Summary). A Bambu
    // printer without storage is offered it and told to insert one.
    [[nodiscard]] bool offers_camera_recording() const;
    int command_ipcam_record(bool on_off);
    int command_ipcam_timelapse(bool on_off);
    int command_ipcam_resolution_set(std::string resolution);
    int command_ipcam_check_timelapse_storage(const std::string& storage, int total_layer);
    int command_ipcam_delete_oldest_timelapse(const std::string& storage, int total_layer);
    int command_xcam_control(std::string module_name, bool on_off, std::string lvl = "");

    //refine printer
    int command_xcam_control_ai_monitoring(bool on_off, std::string lvl);
    int command_xcam_control_spaghetti_detection(bool on_off, std::string lvl);
    int command_xcam_control_purgechutepileup_detection(bool on_off, std::string lvl);
    int command_xcam_control_nozzleclumping_detection(bool on_off, std::string lvl);
    int command_xcam_control_airprinting_detection(bool on_off, std::string lvl);

    int command_xcam_control_first_layer_inspector(bool on_off, bool print_halt);
    int command_xcam_control_buildplate_marker_detector(bool on_off);
    int command_xcam_control_auto_recovery_step_loss(bool on_off);
    int command_xcam_control_allow_prompt_sound(bool on_off);
    int command_xcam_control_filament_tangle_detect(bool on_off);

    /* common apis */
    inline bool is_local() { return !get_dev_ip().empty(); }
    void set_bind_status(std::string status);
    std::string get_bind_str();
    bool can_print();
    bool can_resume();
    bool can_pause();
    bool can_abort();
    bool is_in_printing();
    bool is_in_printing_pause() const;
    bool is_in_prepare();
    bool is_printing_finished();
    bool is_core_xy();
    void reset_update_time();
    void reset();
    static bool is_in_printing_status(std::string status);

    void set_print_state(std::string status);
    void update_print_progress(const nlohmann::json& value);

    bool is_connected();
    bool is_connecting();
    // Emits DeviceOnline or DeviceOffline only when the reachability state changes.
    void set_online_state(bool on_off);
    bool is_online() { return m_is_online; }
    bool is_info_ready(bool check_version = true) const;
    bool is_security_control_ready() const;
    bool is_camera_busy_off();

    std::vector<std::string> get_resolution_supported();
    std::vector<std::string> get_compatible_machine() const;

    /* Msg for display MsgFn */
    typedef std::function<void(std::string topic, std::string payload)> MsgFn;
    int publish_json(const nlohmann::json& json_item, int qos = 0, int flag = 0) ;
    int publish_json(const std::string& json_str, int qos = 0, int flag = 0) = delete;
    int cloud_publish_json(std::string json_str, int qos = 0, int flag = 0);
    int local_publish_json(std::string json_str, int qos = 0, int flag = 0);
    // A printer's OPCP report or reply, accepted and reconstructed from the connection's native
    // OPCP stream. This is the single production entry.
    int parse_json(const std::string& tunnel, std::string payload, bool key_field_only = false);
    int publish_gcode(std::string gcode_str);
    void update_device_cert_state(bool ready);

    static std::string setting_id_to_type(std::string setting_id, std::string tray_type);
    BBLSubTask* get_subtask();
    BBLModelTask* get_modeltask();
    void set_modeltask(BBLModelTask* task);

    void update_model_task();

    void free_slice_info();
    void update_slice_info(std::string project_id, std::string profile_id, std::string subtask_id, int plate_idx);

    bool m_firmware_valid { false };
    bool m_firmware_thread_started { false };
    void get_firmware_info();
    bool is_firmware_info_valid();

    /*for more extruder*/
    bool                        is_enable_np{ false };
    bool                        is_enable_ams_np{ false };
    bool                        is_support_fila_change_abort{ false }; // filament-change Stop button
    bool                        is_support_ext_change_assist_old{ false }; // A/P-series multi-color external change assist

    /**
     * Virtual Tray (vt_slot) - External/manual filament loading slots.
     *
     * Data Flow: Populated from printer JSON via parse_vt_tray() during report parsing.
     * Used by: Sidebar::build_filament_ams_list() when ams_support_virtual_tray is true.
     *
     * Virtual trays represent filament that is manually loaded into the extruder
     * rather than fed through an AMS unit. This supports printers without AMS
     * or scenarios where users want to bypass the AMS.
     */
    // Layout: [0] = main (255), [1] = deputy (254) when reported, then any further virtual slots the
    // printer reports (e.g. H3C 247..253), ordered by descending id. Prefer get_vt_slot() over indexing.
    std::vector<DevAmsTray> vt_slot;
    DevAmsTray parse_vt_tray(nlohmann::json vtray);

    /**
     * Give every live device extruder an external virtual tray slot (non-Bambu printers only).
     *
     * Slots are addressed by VIRTUAL_TRAY_MAIN_ID - extruder_id, so a slot already reported for an
     * extruder keeps its tray metadata and sparse/out-of-order reports never shift the slot ->
     * extruder association. Only missing topology slots are added, so the call is idempotent across
     * refreshes. Bambu keeps its existing fixed pair reported through vir_slot/vt_tray.
     */
    void ensure_external_virtual_tray_slots();
    // Virtual slot lookup by id (main, deputy and extra ids); nullptr when not reported.
    DevAmsTray*       get_vt_slot(const std::string& vt_id);
    const DevAmsTray* get_vt_slot(const std::string& vt_id) const;
    // main/deputy ids, or any extra virtual slot id currently reported
    bool              is_vt_slot_id(const std::string& id) const;

    /*get ams slot info*/
    bool    contains_tray(const std::string &ams_id, const std::string &tray_id) const;
    DevAmsTray get_tray(const std::string &ams_id, const std::string &tray_id) const;/*use contains_tray() check first*/

    /*for parse new info*/
    void apply_capability_manifest(const nlohmann::json& info);
    void parse_opcp_manifest(const nlohmann::json& capabilities);
    // The top-level `extensions` object of a usable capability manifest, and the status extension
    // state of a push_status report (OPCP 12, The extensions object).
    void parse_opcp_extensions(const nlohmann::json& info);
    void parse_opcp_extension_status(const nlohmann::json& print, bool full_snapshot);
    void parse_opcp_extension_reply(const nlohmann::json& system);
    // Hook for forks and extension implementations after a system.ext_cmd reply has been parsed.
    void handle_opcp_extension_reply(const nlohmann::json& system);
    void prune_opcp_extensions();
    void reset_opcp_extensions();
    int  get_flag_bits(std::string str, int start, int count = 1) const;
    uint32_t get_flag_bits_no_border(std::string str, int start_idx, int count = 1) const;
    int get_flag_bits(int num, int start, int count = 1, int base = 10) const;

    /* Device Filament Check */
    struct FilamentData
    {
        std::set<std::string>                      checked_filament;
        std::string                                printer_preset_name;
        // filament_id, pair<min temps, max temps>, one per filament variant
        std::map<std::string, std::pair<std::vector<int>, std::vector<int>>> filament_list;
    };
    std::map<std::string, FilamentData> m_nozzle_filament_data;
    void update_filament_list();
    void update_printer_preset_name();
    void check_ams_filament_valid();



    /* xcam door open check*/
    bool               support_door_open_check() const { return is_support_door_open_check;};
    DoorOpenCheckState get_door_open_check_state() const { return xcam_door_open_check;};
    void               command_set_door_open_check(DoorOpenCheckState state);

    /* xcam save remove print file to local*/
    bool get_save_remote_print_file_to_storage() const { return xcam__save_remote_print_file_to_storage; };
    void command_set_save_remote_print_file_to_storage(bool save);

    // The modules an OPCP printer marks visible that the Update tab shows no row of its own for: every
    // one but ota, which is the printer's own firmware, and the accessories it shows by name.
    [[nodiscard]] std::vector<DevFirmwareVersionInfo> visible_extra_modules() const;

    // Tells the user that the printer refused a command, as a notification of the running app, or with
    // a `title` as a warning the user confirms. The latest notice and the number of presented reply
    // notices are kept, for the Device tab's tests to read.
    void notify_command_refused(const wxString& text, const wxString& title = wxEmptyString,
                                OpcpReplyFeedback feedback = OpcpReplyFeedback::Fallback);
    wxString last_command_refusal;
    int      command_notice_presentations = 0;
    uint32_t last_requested_command_error_code = 0;

private:
    void update_utc_timing(const nlohmann::json& incoming_frame);
    void parse_status_tools_nozzles(const nlohmann::json& print);
    void parse_status_ams(const nlohmann::json& print, bool key_field_only, bool consume_tray_holds = true);
    void parse_external_slots(const nlohmann::json& print, bool key_field_only);
    void apply_manifest_info(const nlohmann::json& info);
    bool parse_version_info(const nlohmann::json& info);
    bool apply_advertised_printer_model(const std::string& reported_model, const char* source);
    int command_with_dialog(int cmd_result);
    // Shared canonical OPCP status/device readers.
    void parse_status_additional(const nlohmann::json& jj);
    void parse_device_additional(const nlohmann::json& device);
    void parse_project_prepare_ack(const nlohmann::json& jj);
    // Sends one info.delete_print_history request and records its pending state.
    int send_print_history_delete_request(int sequence_id, const nlohmann::json& request);
    // Sends one extrusion_cali_get; an OPCP printer's reply is then awaited by its sequence id.
    int publish_pa_tab_read(const PACalibExtruderInfo& calib_info);
    /* xcam door open check*/
    bool is_support_door_open_check = false;
    DoorOpenCheckState xcam_door_open_check  = DoorOpenCheckState::DOOR_OPEN_CHECK_DISABLE;
    time_t xcam_door_open_check_start_time   = 0;
    // The latest system.set_door_stat this client sent and the setting before it, which a refusal puts
    // back: an OPCP printer reports the door setting in no status field (OPCP 05, system.set_door_stat).
    int                door_stat_sequence_id  = -1;
    DoorOpenCheckState door_stat_before_request = DoorOpenCheckState::DOOR_OPEN_CHECK_DISABLE;

    /* xcam save remove print file to local*/
    bool xcam__save_remote_print_file_to_storage      = false;
    time_t xcam__save_remote_print_file_to_storage_start_time = 0;
    // The latest system.print_cache_set this client sent and the setting before it, which a refusal
    // puts back: an OPCP printer reports the setting in no status field (OPCP 05, system.print_cache_set).
    int  print_cache_set_sequence_id = -1;
    bool print_cache_before_request  = false;
    // The commands ("print.motors_off") the printer answered -19 "unsupported command" in this session.
    std::set<std::string> m_opcp_unsupported_commands;
    OpcpNoticeState m_opcp_notices;
    // Whether a native OPCP manifest has been accepted in this session; manifest-only gates stay
    // owned by it once present.
    bool m_opcp_manifest_received = false;
    // Set when a native device.extruder block was present but rejected; flat readers must not
    // fall through over the retained tools for the rest of that status.
    bool m_tools_block_rejected = false;
    // OPCP extensions: the latest manifest's entries, the live state merged from status, the
    // replies to the Slicer's own system.ext_cmd requests, and those requests by sequence id.
    std::map<std::string, nlohmann::json> m_opcp_extension_capabilities;
    json_diff                              m_opcp_extension_state;
    std::map<int, OpcpExtensionRequest>    m_opcp_extension_requests;
    std::map<std::string, OpcpExtensionReply> m_opcp_extension_replies;
    // The sequence ids of the console's print.gcode_line requests whose reply has yet to come.
    std::set<int> m_console_requests;
    // The latest info.get_print_history request, which alone a reply answers, and when it went.
    int                                   m_print_history_sequence_id = -1;
    int                                   m_print_history_pending_offset = 0;
    bool                                  m_print_history_append         = false;
    OPCP::info::PrintHistoryQuery         m_print_history_query;
    PrintHistoryState                     m_print_history_state       = PrintHistoryState::None;
    std::chrono::steady_clock::time_point m_print_history_requested_at;
    // The latest info.delete_print_history request and when it went.
    int                                   m_print_history_delete_sequence_id = -1;
    PrintHistoryDeleteState               m_print_history_delete_state       = PrintHistoryDeleteState::None;
    std::chrono::steady_clock::time_point m_print_history_delete_requested_at;
};

// What the Device tab tells the user when an OPCP printer refuses `command` ("print.xyz_ctrl"), one the
// user asked for, with the printer's `reason` when it gave one (OPCP 03, Reply fields). Empty for a
// command whose refusal is told elsewhere or needs no notice, such as one the client sends by itself.
wxString opcp_refusal_notice(const std::string& command, const std::string& reason);

// obj->is_bbl_agent_printer(), or the printer preset's vendor when there is no printer.
bool is_bbl_agent_printer(const MachineObject* obj);
// is_bbl_agent_printer() of the printer the Device page shows.
bool is_bbl_agent_selected_printer();

// change the opacity
void change_the_opacity(wxColour& colour);
wxString get_stage_string(int stage);

}; // namespace Slic3r

#endif //  slic3r_DeviceManager_hpp_
