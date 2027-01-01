#ifndef __I_PRINTER_AGENT_HPP__
#define __I_PRINTER_AGENT_HPP__

#include "bambu_networking.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "PrinterAgentErrors.hpp"
#include "IPrinterFileOperations.hpp"
#include "IPrinterUploadSession.hpp"
#include "PrinterTransport.hpp"
#include <string>
#include <string_view>
#include <memory>
#include <optional>
#include <vector>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <nlohmann/json.hpp>
#include <boost/format.hpp>

namespace Slic3r {

class ICloudServiceAgent;

// Upload directories are relative to the printer's storage, not local filesystem paths.
// Reject separators and characters that could escape the directory or a quoted G-code command.
inline bool valid_upload_directory(std::string_view directory)
{
    if (directory.empty())
        return true;
    if (directory.find_first_of("\\:\"#;*<>?|") != std::string_view::npos)
        return false;
    for (unsigned char c : directory)
        if (c < 32 || c == 127)
            return false;
    while (true) {
        const auto slash = directory.find('/');
        const auto part = directory.substr(0, slash);
        if (part.empty() || part == "." || part == ".." || part.front() == ' ' || part.back() == ' ')
            return false;
        if (slash == std::string_view::npos)
            return true;
        directory.remove_prefix(slash + 1);
    }
}

// Keep the remote directory out of the job name (and its filename sanitization).
inline bool split_upload_path(std::string& name, std::string& directory, bool supported)
{
    directory.clear();
    const auto slash = name.rfind('/');
    if (slash == std::string::npos)
        return true;
    if (!supported || slash == 0 || !valid_upload_directory(std::string_view(name).substr(0, slash)))
        return false;
    const auto filename = name.substr(slash + 1);
    if (filename.empty() || filename == "." || filename == ".." ||
        filename.front() == ' ' || filename.back() == ' ')
        return false;
    directory = name.substr(0, slash);
    name = filename;
    return true;
}

/**
 * AgentInfo - Metadata structure for printer agent information.
 *
 * Contains identification and descriptive information about a printer agent
 * implementation, used for discovery and selection purposes.
 */
struct AgentInfo {
    std::string id;         ///< Unique identifier for the agent, e.g. "orca", "bbl"
    std::string name;       ///< Human-readable agent name, e.g. "Orca", "Bambu Lab"
    std::string version;    ///< Agent version string, e.g. "1.0.0"
    std::string description; ///< Brief description of the agent's capabilities, e.g. "Orca printer agent"
};

// Printer-storage actions beyond the typed file operations: printing a file already stored on the
// printer, reading its print history, and checking or freeing timelapse storage space.
struct PrinterStorageActions {
    bool start_stored_file = false;
    bool print_history = false;
    bool timelapse_space = false;
    // How the Storage tab prints a model from the printer's storage: starting the stored file
    // itself (StoredPath) through start_stored_file, reading the model archive (ModelArchive)
    // through the legacy model-download path, or not printing it (NoPrint).
    StoredPrintMode stored_print = StoredPrintMode::NoPrint;
    // Whether the printer supports downloading a model from its storage. Agents whose file read
    // capability already covers model downloads leave this false.
    bool model_download = false;

    // The print mode to compose: an explicit mode wins; an agent that only sets
    // start_stored_file keeps StoredPath.
    StoredPrintMode effective_stored_print() const
    {
        if (stored_print != StoredPrintMode::NoPrint)
            return stored_print;
        return start_stored_file ? StoredPrintMode::StoredPath : StoredPrintMode::NoPrint;
    }
};

// Which device error is being looked up. The two kinds use different code widths and
// different vendor data in several protocols, so they stay distinct in the API.
enum class PrinterErrorKind {
    hms,
    dialog
};

// One per-device error lookup. The agent decides how to use the fields. `code` is the
// protocol's normalised lookup key (the legacy normalised HMS key or the eight-digit
// dialog code); `raw_code` is the exact OPCP key where that differs (the full sixteen
// hexadecimal HMS attr/code key). A generic caller does not interpret serial prefixes.
struct PrinterErrorQuery {
    std::string      dev_id;
    std::string      model_id;
    std::string      locale;
    PrinterErrorKind kind = PrinterErrorKind::dialog;
    std::string      code;
    std::string      raw_code;
    // False when policy forbids network access. The caller combines stealth mode with
    // the owning agent's allows_diagnostic_network() answer, so remote images and wiki
    // links must not be returned when this is false.
    bool             allow_network = false;
};

// What an agent found for one query. Every field is optional so "not found" and
// "found but empty" stay different: a present but empty message is a deliberate
// suppression and must not fall back to another source. A nullopt return from
// lookup_error() means the agent has nothing for this query.
struct PrinterErrorInfo {
    std::optional<std::string>      message;
    std::optional<std::string>      image;
    std::optional<std::vector<int>> buttons;
    std::optional<std::string>      wiki_url;
    bool                            internal = false;
};

struct PrinterConnectionParams
{
    std::string dev_id;
    std::string host; // host address, usually the IP address without the http/https protocol
    std::string port; // optional
    std::string username;
    std::string password;
    bool use_ssl = false; // indicates if http or https
    std::string ca_file;
};

// Sentinel stored as a LAN device's access code when the user has not supplied one, so the device
// stays registered (has_access_right() is !access_code.empty()). It is not a real credential: every
// printer agent must translate it back to an empty string before using/sending it on the wire.
inline constexpr const char* NO_API_KEY_SENTINEL = "*_{NO_API_KEY}_*";

// Returns an empty string when `code` is the "no API key" sentinel, otherwise `code` unchanged.
inline std::string normalize_access_code(const std::string& code)
{
    return code == NO_API_KEY_SENTINEL ? std::string() : code;
}

/**
 * FilamentSyncMode - Modes for filament data synchronization.
 *
 * Defines how filament information is obtained from the printer:
 * - Subscription: Real-time push updates (e.g., MQTT subscriptions)
 * - Pull: On-demand fetch via REST API (blocking call)
 * - None: Filament sync unavailable
 */
enum class FilamentSyncMode {
    none = 0,     ///< Filament synchronization not supported
    subscription, ///< Real-time push updates via subscription (e.g., MQTT)
    pull          ///< On-demand fetch via REST API (blocking call)
};

enum class CameraStreamMode {
    none = 0,
    http,  // LAN or Cloud
    https, // LAN or Cloud over TLS
    rtsp,  // LAN only
    webrtc, // Cloud only
    http_snapshot // HTTP endpoint returning one image per request
};

// A Cloud relay error: the Cloud refused a command itself and the printer never received
// it (`relay_code` is the Cloud's code, `command` the "<namespace>.<command>" it names).
using OnRelayErrorFn = std::function<void(std::string relay_code, std::string command)>;


// How a camera is mounted: its picture is turned clockwise by rotation degrees (0, 90, 180 or 270), then mirrored, as
// Moonraker's webcam settings and the web frontends have it
struct CameraOrientation {
    int  rotation        = 0;
    bool flip_horizontal = false;
    bool flip_vertical   = false;

    bool is_identity() const { return rotation == 0 && !flip_horizontal && !flip_vertical; }
    bool operator==(const CameraOrientation& other) const
    {
        return rotation == other.rotation && flip_horizontal == other.flip_horizontal && flip_vertical == other.flip_vertical;
    }
    bool operator!=(const CameraOrientation& other) const { return !(*this == other); }
};

// One of a printer's cameras, as an agent with several lists them
struct CameraInfo {
    std::string       name; // shown in the camera picker; empty for the picker to number it
    std::string       uid;  // stable across connections, to remember the user's choice, and never shown
    CameraStreamMode  mode = CameraStreamMode::none;
    std::string       url;
    CameraOrientation orientation;
};

/**
 * IPrinterAgent - Interface for printer operations.
 *
 * This interface encapsulates all printer-related functionality:
 * - Direct printer communication (LAN and cloud relay)
 * - Certificate management
 * - Device discovery (SSDP)
 * - Printer binding/unbinding
 * - Print job operations
 *
 * Implementations:
 * - OrcaPrinterAgent: Stub implementation (printer ops not yet supported)
 * - PrinterAgentPluginCapability: Python printer-agent plugin capability that
 *   implements IPrinterAgent directly and is handed out as the live agent
 * - BBLPrinterAgent: Wrapper around Bambu Lab's proprietary DLL
 *
 * Token Access:
 * Printer agents receive an ICloudServiceAgent instance via set_cloud_agent() to
 * access tokens for cloud-relay operations.
 */

class IPrinterAgent : public IPrinterFileOperations {
public:
    ~IPrinterAgent() override = default;

    // Cloud Agent Dependency
    // ========================================================================
    /**
     * Set the cloud agent used for token access.
     * Must be called before any cloud-relay operations.
     */
    virtual void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud) = 0;

    // ========================================================================
    // Communication
    // ========================================================================
    /**
     * Publish a JSON command to a printer through cloud relay.
     */
    virtual int send_message(std::string dev_id, std::string json_str, int qos, int flag) = 0;

    // Capability queries are per-device because one agent may own many printers.
    // Legacy agents keep their existing behavior unless they override these.
    virtual bool supports_command(const std::string& /*dev_id*/, const std::string& /*command*/) const { return true; }
    virtual bool supports_feature(const std::string& /*dev_id*/, const std::string& /*feature*/) const { return false; }
    // A credential the agent fetched through its own protocol for a printer, empty when it has none.
    virtual std::string access_code(const std::string& /*dev_id*/) const { return {}; }
    virtual void clear_access_code(const std::string& /*dev_id*/) {}
    // Storage actions beyond the typed file operations. Agents must answer from cached state
    // without network I/O.
    virtual PrinterStorageActions storage_actions(const std::string& dev_id) const
    {
        (void) dev_id;
        return {};
    }
    // Optional transport operations. Agents without a vendor transport keep the defaults:
    // unsupported endpoint plans, no upload session, no internal upload probe and no status
    // tunnel. No backend or filesystem factory belongs on this interface.
    virtual PrinterEndpointPlan plan_endpoint(const PrinterTransportContext& context, PrinterEndpointUse use)
    {
        (void) context;
        (void) use;
        return {};
    }
    virtual std::shared_ptr<IPrinterUploadSession> create_upload_session(const PrinterTransportContext& context)
    {
        (void) context;
        return {};
    }
    // Prepares the internal-storage upload probe for `context` without network I/O. The caller
    // invokes the returned callable once on its worker; it performs the native connectivity probe
    // and returns whether the internal-storage upload path is usable. The callable captures only
    // immutable endpoint data owned by the agent, never GUI objects. The default returns empty.
    virtual std::function<bool()> make_internal_upload_probe(const PrinterTransportContext& context)
    {
        (void) context;
        return {};
    }
    virtual bool uses_status_tunnel() const { return false; }
    // Seeds the trusted model identity from discovery/connection setup so the agent can load the
    // matching printer profile (camera/file transport, model-specific gates).
    virtual void set_device_identity(const std::string& /*dev_id*/, const std::string& /*reported_model*/) {}

    // Load or refresh whatever this agent needs before error lookups for one device.
    // Called before lookup_error() for the device's owning agent. A caller passes
    // allow_network=false when stealth mode or the device's owning agent forbids
    // downloads; the agent must still use local caches and bundled data.
    virtual void initialize_error_lookup(const std::string& /*dev_id*/, const std::string& /*model_id*/,
                                         const std::string& /*locale*/, bool /*allow_network*/)
    {}

    // The agent's own message for one device error. Returning nullopt means the agent
    // has no entry and the caller may try vendor and Orca catalogues. A returned
    // PrinterErrorInfo with a present but empty message is a deliberate suppression;
    // the caller must not fall back, and must not display the empty text as unknown.
    virtual std::optional<PrinterErrorInfo> lookup_error(const PrinterErrorQuery& /*query*/) const
    {
        return std::nullopt;
    }

    // Whether this agent serializes AMS lane selection into print.gcode_file's
    // per-print filament_mapping field. A dialect question, not a capability one:
    // the no-AMS external-spool normalization runs before capabilities are known.
    virtual bool uses_filament_mapping() const { return false; }

    // why: gcode is firmware dialect, not a waist concept - commands whose body is Bambu-dialect
    // gcode live on the agent that speaks it; the default is an honest refusal that MachineObject's
    // publish funnel turns into a dialog.
    virtual int command_ams_refresh_rfid(std::string, int, int, int, bool)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }
    /**
     * Whether the printer can re-read one slot through command_ams_refresh_rfid(). The device page
     * draws no refresh button on the slots of a printer that cannot.
     */
    virtual bool supports_ams_slot_refresh() const { return true; }
    virtual int command_ams_calibrate(std::string, int, int, bool)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }
    virtual int command_ams_select_tray(std::string, std::string, int, bool)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }
    virtual int command_get_auto_nozzle_mapping(std::string, const nlohmann::json&, int, bool)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }
    virtual int command_ams_switch_firmware(std::string, int, int, bool, nlohmann::json* = nullptr)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }
    virtual int command_ack_proceed(std::string, const nlohmann::json&, bool)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }
    virtual int command_dont_remind_next_time(std::string, const nlohmann::json&, bool)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }
    virtual int command_start_camera(std::string)
    { return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED; }

private:
    int publish_command_json(std::string dev_id, const nlohmann::json& j, bool lan_mode)
    {
        return lan_mode ? send_message_to_printer(dev_id, j.dump(), 0, 0)
                         : send_message(dev_id, j.dump(), 0, 0);
    }

public:
    virtual int command_xyz_abs(std::string dev_id, int sequence_id, bool lan_mode)
    {
        nlohmann::json j;
        j["print"]["command"]     = "gcode_line";
        j["print"]["param"]       = "G90 \n";
        j["print"]["sequence_id"] = std::to_string(sequence_id);
        return publish_command_json(dev_id, j, lan_mode);
    }
    virtual int command_auto_leveling(std::string dev_id, int sequence_id, bool lan_mode)
    {
        nlohmann::json j;
        j["print"]["command"]     = "gcode_line";
        j["print"]["param"]       = "G29 \n";
        j["print"]["sequence_id"] = std::to_string(sequence_id);
        return publish_command_json(dev_id, j, lan_mode);
    }
    virtual int command_go_home(std::string dev_id, bool is_printing, bool supports_mqtt_homing, int sequence_id, bool lan_mode)
    {
        nlohmann::json j;
        j["print"]["sequence_id"] = std::to_string(sequence_id);
        if (supports_mqtt_homing) {
            j["print"]["command"] = "back_to_center";
        } else {
            j["print"]["command"] = "gcode_line";
            j["print"]["param"]   = is_printing ? "G28 X\n" : "G28 \n";
        }
        return publish_command_json(dev_id, j, lan_mode);
    }
    virtual int command_set_bed(std::string dev_id, int temp, bool supports_mqtt_bed_ctrl, int sequence_id, bool lan_mode)
    {
        nlohmann::json j;
        j["print"]["sequence_id"] = std::to_string(sequence_id);
        if (supports_mqtt_bed_ctrl) {
            j["print"]["command"] = "set_bed_temp";
            j["print"]["temp"]    = temp;
        } else {
            j["print"]["command"] = "gcode_line";
            j["print"]["param"]   = (boost::format("M140 S%1%\n") % temp).str();
        }
        return publish_command_json(dev_id, j, lan_mode);
    }
    virtual int command_set_nozzle(std::string dev_id, int temp, int sequence_id, bool lan_mode)
    {
        nlohmann::json j;
        j["print"]["command"]     = "gcode_line";
        j["print"]["param"]       = (boost::format("M104 S%1%\n") % temp).str();
        j["print"]["sequence_id"] = std::to_string(sequence_id);
        return publish_command_json(dev_id, j, lan_mode);
    }

    virtual int command_axis_control(std::string dev_id, std::string axis, double unit, double input_val, int speed,
                                      bool is_core_xy, bool supports_mqtt_axis_control, int sequence_id, bool lan_mode)
    {
        (void) supports_mqtt_axis_control;

        // Z comes with its sign in G-code coordinates already.
        double value = input_val;
        if (!is_core_xy && axis == "Y")
            value = -input_val;

        std::string value_str = (boost::format("%.1f") % (value * unit)).str();
        std::string gcode;
        if (axis == "X" || axis == "Y" || axis == "Z") {
            gcode = (boost::format("G91 \nG1 %1%%2% F%3%\nG90 \n") % axis % value_str % speed).str();
        } else if (axis == "E") {
            gcode = (boost::format("M83 \nG0 %1%%2% F%3%\n") % axis % value_str % speed).str();
        } else {
            return -1;
        }

        nlohmann::json j;
        j["print"]["command"]     = "gcode_line";
        j["print"]["param"]       = gcode;
        j["print"]["sequence_id"] = std::to_string(sequence_id);
        return publish_command_json(dev_id, j, lan_mode);
    }

    /**
     * Default LAN account username for this agent's protocol, if it has a fixed one.
     * Returns an empty string if the agent has no fixed default (e.g. caller must supply one).
     */
    virtual std::string default_lan_username() const { return {}; }

    /**
     * Establish a direct LAN connection to a printer.
     */
    virtual int connect_printer(const PrinterConnectionParams& params) = 0;

    /**
     * Tear down the active LAN printer connection.
     */
    virtual int disconnect_printer() = 0;

    /**
     * Send a JSON command to a LAN printer (bypassing cloud).
     */
    virtual int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) = 0;

    // ========================================================================
    // Certificates
    // ========================================================================
    /**
     * Validate current user certificates for the printer.
     */
    virtual int check_cert() { return BAMBU_NETWORK_SUCCESS; }

    /**
     * Install or refresh device certificate for LAN TLS.
     */
    virtual void install_device_cert(std::string dev_id, bool lan_only)
    {
        (void) dev_id;
        (void) lan_only;
    }

    // ========================================================================
    // Discovery
    // ========================================================================
    /**
     * Start or stop SSDP discovery.
     */
    virtual bool start_discovery(bool start, bool sending) = 0;

    /**
     * Whether start_discovery() scans the LAN for printers, as opposed to reporting a host the
     * user already configured. Scanning agents are discovered in the background while they are not
     * the live agent; the others only report while they are live.
     */
    virtual bool discovers_on_lan() const { return false; }

    // ========================================================================
    // Binding
    // ========================================================================
    /**
     * Ping the binding endpoint to check printer readiness.
     */
    virtual int ping_bind(std::string ping_code)
    {
        (void) ping_code;
        return BAMBU_NETWORK_SUCCESS;
    }

    /**
     * Perform binding detection/handshake on a LAN printer.
     * Set detect.model_id only from a printer-reported model, never from a preset.
     */
    virtual int bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect) = 0;

    /**
     * Execute the multi-stage printer binding workflow.
     */
    virtual int bind(std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link,
                     std::string timezone, bool improved, OnUpdateStatusFn update_fn)
    {
        (void) dev_ip;
        (void) dev_id;
        (void) dev_model;
        (void) sec_link;
        (void) timezone;
        (void) improved;
        (void) update_fn;
        return BAMBU_NETWORK_SUCCESS;
    }

    /**
     * Remove the association between account and printer.
     */
    virtual int unbind(std::string dev_id)
    {
        (void) dev_id;
        return BAMBU_NETWORK_SUCCESS;
    }

    /**
     * Request a one-time bind ticket from the server.
     */
    virtual int request_bind_ticket(std::string* ticket)
    {
        if (ticket)
            *ticket = {};
        return BAMBU_NETWORK_SUCCESS;
    }

    /**
     * Fetch the cloud snapshot image captured at a print failure.
     * Returns 0 if the request was dispatched; the image body arrives via callback(body, http_status).
     */
    virtual int get_hms_snapshot(std::string dev_id, std::string file_name,
                                 std::function<void(std::string, int)> callback)
    {
        (void) dev_id;
        (void) file_name;
        (void) callback;
        return -1;
    }

    /**
     * Register callback for fatal HTTP errors.
     */
    virtual int set_server_callback(OnServerErrFn fn) = 0;

    // ========================================================================
    // Machine Selection
    // ========================================================================
    /**
     * Return the currently selected printer ID.
     */
    virtual std::string get_user_selected_machine() = 0;

    /**
     * Update the selected cloud machine preference.
     */
    virtual int set_user_selected_machine(std::string dev_id) = 0;

    // ========================================================================
    // Subscriptions
    // ========================================================================
    /**
     * Subscribe to a logical module (for example app- or tunnel-scoped streams).
     */
    virtual int start_subscribe(std::string module) { (void) module; return BAMBU_NETWORK_SUCCESS; }

    /**
     * Stop listening to a formerly subscribed module.
     */
    virtual int stop_subscribe(std::string module) { (void) module; return BAMBU_NETWORK_SUCCESS; }

    /**
     * Subscribe to push streams for specific device identifiers.
     */
    virtual int add_subscribe(std::vector<std::string> dev_list) { (void) dev_list; return BAMBU_NETWORK_SUCCESS; }

    /**
     * Remove device-level subscriptions.
     */
    virtual int del_subscribe(std::vector<std::string> dev_list) { (void) dev_list; return BAMBU_NETWORK_SUCCESS; }

    // ========================================================================
    // Print Job Operations
    // ========================================================================
    /**
     * Start a fully managed cloud print.
     */
    virtual int start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) = 0;

    /**
     * Start a local print with cloud record.
     */
    virtual int start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) = 0;

    /**
     * Upload gcode to the printer's storage without starting.
     */
    virtual int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) = 0;

    // Opt in to a user-selected, storage-relative directory in PrintParams::ftp_folder.
    // An empty directory means the storage root. Existing agents keep their previous behavior.
    virtual bool supports_upload_directories() const { return false; }

    /**
     * The name start_send_gcode_to_sdcard() stores `params`' file under on the printer, which the app
     * tells the user once the file is sent. An agent that stores it under params.project_name keeps
     * this default.
     */
    virtual std::string stored_file_name(const PrintParams& params) const { return params.project_name; }

    /**
     * Start a LAN-only print.
     */
    virtual int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) = 0;

    /**
     * Start a print from a file in the printer's storage.
     */
    virtual int start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) = 0;

    // ========================================================================
    // Callback Registration
    // ========================================================================
    /**
     * Register SSDP discovery callback.
     * Discovery dev_type must identify a model reported by the printer, or be empty when unknown.
     */
    virtual int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) = 0;

    /**
     * Register printer MQTT connection callback.
     */
    virtual int set_on_printer_connected_fn(OnPrinterConnectedFn fn) = 0;

    /**
     * Register subscription failure callback.
     */
    virtual int set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) = 0;

    /**
     * Register cloud device message callback.
     */
    virtual int set_on_message_fn(OnMessageFn fn) = 0;

    /**
     * Register user-scoped message callback.
     */
    virtual int set_on_user_message_fn(OnMessageFn fn) = 0;

    /**
     * Register LAN connection status callback.
     */
    virtual int set_on_local_connect_fn(OnLocalConnectedFn fn) = 0;

    /**
     * Register LAN message callback.
     */
    virtual int set_on_local_message_fn(OnMessageFn fn) = 0;

    /**
     * Register the Cloud relay error callback: a command the Cloud refused in the
     * printer's place. Agents without a relay leg leave this at the default no-op.
     */
    virtual int set_on_relay_error_fn(OnRelayErrorFn fn)
    {
        (void) fn;
        return BAMBU_NETWORK_SUCCESS;
    }

    /**
     * Provide main thread queue callback.
     */
    virtual int set_queue_on_main_fn(QueueOnMainFn fn) = 0;

    /**
     * Get agent information.
     */
    virtual AgentInfo get_agent_info() = 0;

    // ========================================================================
    // Filament Operations
    // ========================================================================
    /**
     * Get the filament synchronization mode for this agent.
     * 
     * @return FilamentSyncMode indicating how filament data is obtained:
     *         - subscription: Real-time push updates via MQTT (no fetch needed)
     *         - pull: On-demand fetch via REST API (call fetch_filament_info())
     *         - none: Filament synchronization not supported
     */
    virtual FilamentSyncMode get_filament_sync_mode() const { return FilamentSyncMode::none; }

    /**
     * Whether a LAN send must prove the access code with a dummy upload before the real one.
     * Bambu printers only answer over FTP and need the probe; agents that upload over HTTP
     * validate the credentials on the real transfer, so the probe would just leave a stray
     * "verify_job" file on the printer.
     */
    virtual bool requires_upload_check() const { return true; }

    /**
     * Whether a send dialog must ask the printer for status before waiting for it.
     * Pull-mode printers publish nothing until asked, and MachineObject::is_info_ready()
     * counts those pushes, so a dialog that waits first times out on a healthy printer.
     * Only integrations known to behave that way opt in.
     */
    virtual bool needs_status_pull_before_ready() const { return false; }

    /**
     * Get the camera stream mode for this agent. This value can be deterministic and derived at
     * runtime if the printer supports multiple camera stream modes. E.g. LAN => HTTP/HTTPS/RTSP, Cloud => WebRTC.
     *
     * @return CameraStreamMode indicating how the camera stream is obtained or used:
     */
    virtual CameraStreamMode get_camera_stream_mode() const { return CameraStreamMode::none; }

    // The orientation the printer applies to its camera image; an agent that cannot report it
    // leaves this default of false.
    virtual bool get_camera_orientation(bool& /*flip_horizontal*/, bool& /*flip_vertical*/, int& /*rotation*/) const { return false; }

    /**
     * Refresh filament info from the printer.
     *
     * When called with FilamentSyncMode::pull (which requires get_filament_sync_mode() to
     * return pull) this is a blocking, synchronous call: when it returns true the MachineObject's
     * DevFilaSystem has already been populated and the caller may read it immediately.
     *
     * When called with FilamentSyncMode::subscription — by an implementation's own status loop —
     * the refresh may be performed asynchronously: a true return then means the refresh was
     * scheduled (or is already in flight), and DevFilaSystem is updated later on the main thread.
     * Callers must not assume the data is ready on return.
     */
    virtual bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) { return false; }

    /**
     * Get the printer's material units and the tool each of their lanes feeds, in OPCP's shape, as last reported.
     * A lane whose tool the printer did not report has -1 in lane_feeds.
     *
     * @return Empty when the printer does not report them.
     */
    virtual std::vector<MachineTopology::MaterialUnit> material_units() const { return {}; }

    /**
     * Translate one filament id across the printer boundary.
     *
     * Orca content-addresses every system filament; a printer, its AMS and its vendor cloud
     * know only that vendor's own catalog ids. An agent whose printers already speak Orca's
     * ids leaves them alone, and so does an id with no mapping.
     */
    virtual std::string to_orca_filament_id(const std::string& printer_filament_id) const { return printer_filament_id; }
    virtual std::string from_orca_filament_id(const std::string& orca_filament_id) const { return orca_filament_id; }

    // Device tool IDs in physical display order. Empty means that the agent has no
    // layout information. This is not the preset's logical-to-physical tool map.
    // Implementations must use cached state and must not perform network I/O.
    virtual std::vector<int> tool_display_order(const std::string&, int) const { return {}; }

    /**
     * Get the current camera stream URL for this agent's active machine.
     * Only meaningful when get_camera_stream_mode() returns an HTTP, HTTPS, or RTSP mode.
     */
    virtual std::string get_camera_url() const { return {}; }

    /**
     * Whether `service_url` is the live virtual-camera service this agent started for `dev_id`.
     * Agents without a virtual camera keep false. The GUI passes the live service URL here
     * instead of interpreting vendor URL parameters.
     */
    virtual bool owns_virtual_camera_stream(const std::string& /*dev_id*/, const std::string& /*service_url*/) const
    {
        return false;
    }

    /**
     * Get how the camera of get_camera_url() is mounted, so its picture is shown the right way up.
     */
    virtual CameraOrientation get_camera_orientation() const { return {}; }

    /**
     * Get every camera of the connected printer, for a printer with several. get_camera_stream_mode(), get_camera_url()
     * and get_camera_orientation() describe the selected one. The default lists none, so no camera picker is shown.
     */
    virtual std::vector<CameraInfo> get_cameras() const { return {}; }
    // The index in get_cameras() of the camera the other camera getters describe
    virtual int get_selected_camera_index() const { return 0; }
    // Selects the camera at index of get_cameras(); returns whether the selection changed
    virtual bool select_camera(int /*index*/) { return false; }

    /**
     * Get the web interface URL of the printer with the given device id, for opening its own page.
     *
     * Returns a URL for the given printer, or an empty string when no web interface is available.
     * The default returns an empty string.
     */
    virtual std::string get_printer_web_url(const std::string& dev_id) const { (void) dev_id; return {}; }

    /**
     * Whether this agent's diagnostic sources for the device (error catalogues, remote
     * images and help links) may use the network.
     *
     * Stealth mode is a global policy the caller applies and is not repeated here. An
     * agent returns false to narrow that policy further, for example when its network
     * plug-in is disabled. It defaults to true, and local caches and bundled data must
     * stay available either way.
     */
    virtual bool allows_diagnostic_network(const std::string& dev_id) const
    {
        (void) dev_id;
        return true;
    }

    /**
     * Get the administration page URL for the given printer.
     * Returns an empty string when no administration page is available.
     */
    virtual std::string get_printer_admin_url(const std::string& dev_id) const { (void) dev_id; return {}; }
};

} // namespace Slic3r

#endif // __I_PRINTER_AGENT_HPP__
