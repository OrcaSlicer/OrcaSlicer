#ifndef slic3r_GUI_App_hpp_
#define slic3r_GUI_App_hpp_

#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <atomic>
#include <boost/optional/optional.hpp>
#include <boost/thread/thread.hpp>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <future>
#include <map>
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Technologies.hpp"
#include "libslic3r/Semver.hpp"
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include "ConfigWizardTypes.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/WebPreprintDialog.hpp"
#include "libslic3r_version.h"
#include "slic3r/GUI/UserNotification.hpp"
#include "slic3r/GUI/GUI_Init.hpp"
#include "slic3r/GUI/Mcp/AutomationRuntimePtr.hpp"
#include "slic3r/Utils/CloudDeleteQueue.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/GatewayAccount.hpp"
#include "slic3r/Utils/GatewayService.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/UpdateChannel.hpp"

#include <thread>
#include <unordered_map>
#include <vector>
#include <utility>
#include <wx/app.h>
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/strconv.h>
#include <wx/setup.h>
#include <wx/intl.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <wx/snglinst.h>
#include <wx/msgdlg.h>

//#define BBL_HAS_FIRST_PAGE          1
#define STUDIO_INACTIVE_TIMEOUT     15*60*1000
#define LOG_FILES_MAX_NUM           30
#define TIMEOUT_CONNECT             15
#define TIMEOUT_RESPONSE            15

#define BE_UNACTED_ON               0x00200001
#define SHOW_BACKGROUND_BITMAP_PIXEL_THRESHOLD 80
#ifndef _MSW_DARK_MODE
    #define _MSW_DARK_MODE            1
#endif // _MSW_DARK_MODE

class wxMenuItem;
class wxMenuBar;
class wxTopLevelWindow;
class wxDataViewCtrl;
class wxTimer;
class wxTimerEvent;
class wxBookCtrlBase;
class wxGLCanvas;
class wxGLContext;
class wxWebView;
// BBS
class Notebook;
struct wxLanguageInfo;


namespace Slic3r {

class AppConfig;
class FilamentColorCodeQuery;
class PresetBundle;
class PresetUpdater;
class ModelObject;
class Model;
class UserManager;
class DeviceManager;
class MachineObject;
class NetworkAgent;
class IPrinterAgent;
class TaskManager;
class GLShaderProgram;
class PrintHostJobQueue;

// Same typedef as in bambu_networking.hpp, so this header need not include it.
typedef std::function<bool()> WasCancelledFn;

namespace GUI{

class RemovableDriveManager;
class OtherInstanceMessageHandler;
class ShortcutRegistry;
enum class ShortcutContext : uint8_t;
enum class PreferencesTab;
class MainFrame;
class ModelMallDialog;
class Sidebar;
class ObjectSettings;
class ObjectList;
class ObjectLayers;
class Plater;
class AgentActivityPanel;
class RunScriptPanel;
class ParamsPanel;
class NotificationManager;
class Downloader;
struct GUI_InitParams;
class ParamsDialog;
class HMSQuery;
namespace Ops {
class RefreshTicket;
}
class ModelMallDialog;
class PingCodeBindDialog;
class PresetBundleDialog;
class ZUserLogin;
class NetworkErrorDialog;
class PluginsDialog;
class SpeedDialWebDialog;
class TerminalDialog;
class ActionRegistry;
class HttpServer;
class ImGuiWrapper;
class OpenGLManager;
class UpgradeNetworkJob;
namespace Mcp {
class McpEndpoint;
}

typedef std::function<void(int status, int percent, bool& cancel)> InstallProgressFn;


enum FileType
{
    FT_STEP,
    FT_STL,
    FT_OBJ,
    FT_AMF,
    FT_3MF,
    FT_GCODE_3MF,
    FT_GCODE,
    FT_MODEL,
    FT_ZIP,
    FT_PROJECT,
    FT_GALLERY,

    FT_INI,
    FT_SVG,

    FT_TEX,

    FT_SL1,

    FT_DRC,

    FT_SIZE,
};

extern wxString file_wildcards(FileType file_type, const std::string &custom_extension = std::string{});

enum ConfigMenuIDs {
    //ConfigMenuWizard,
    //ConfigMenuSnapshots,
    //ConfigMenuTakeSnapshot,
    //ConfigMenuUpdate,
    //ConfigMenuDesktopIntegration,
    ConfigMenuPreferences,
    ConfigMenuPrinter,
    //ConfigMenuModeSimple,
    //ConfigMenuModeAdvanced,
    //ConfigMenuLanguage,
    //ConfigMenuFlashFirmware,
    ConfigMenuCnt,
};

enum OrcaSlicerMenuIDs {
  OrcaSlicerMenuAbout,
  OrcaSlicerMenuPreferences,
};

enum CameraMenuIDs {
    wxID_CAMERA_PERSPECTIVE,
    wxID_CAMERA_ORTHOGONAL,
    wxID_CAMERA_COUNT,
};


class Tab;
class ConfigWizard;
class GizmoObjectManipulation;

static wxString dots("...", wxConvUTF8);

// Does our wxWidgets version support markup?
#if wxUSE_MARKUP
    #define SUPPORTS_MARKUP
#endif


#define  VERSION_LEN    4
class VersionInfo
{
public:
    std::string version_str;
    std::string version_name;
    std::string description;
    std::string url;
    bool        force_upgrade{ false };
    int      ver_items[VERSION_LEN];  // AA.BB.CC.DD
    VersionInfo() {
        for (int i = 0; i < VERSION_LEN; i++) {
            ver_items[i] = 0;
        }
        force_upgrade = false;
        version_str = "";
    }

    void parse_version_str(std::string str) {
        version_str = str;
        std::vector<std::string> items;
        boost::split(items, str, boost::is_any_of("."));
        if (items.size() == VERSION_LEN) {
            try {
                for (int i = 0; i < VERSION_LEN; i++) {
                    ver_items[i] = stoi(items[i]);
                }
            }
            catch (...) {
                ;
            }
        }
    }
    static std::string convert_full_version(std::string short_version);
    static std::string convert_short_version(std::string full_version);
    static std::string get_full_version() {
        return convert_full_version(SLIC3R_VERSION);
    }

    /* return > 0, need update */
    int compare(std::string ver_str) {
        if (version_str.empty()) return -1;

        int      ver_target[VERSION_LEN];
        std::vector<std::string> items;
        boost::split(items, ver_str, boost::is_any_of("."));
        if (items.size() == VERSION_LEN) {
            try {
                for (int i = 0; i < VERSION_LEN; i++) {
                    ver_target[i] = stoi(items[i]);
                    if (ver_target[i] < ver_items[i]) {
                        return 1;
                    }
                    else if (ver_target[i] == ver_items[i]) {
                        continue;
                    }
                    else {
                        return -1;
                    }
                }
            }
            catch (...) {
                return -1;
            }
        }
        return -1;
    }
};

class GUI_App : public wxApp
{
public:

    //BBS: remove GCodeViewer as seperate APP logic
    enum class EAppMode : unsigned char
    {
        Editor,
        GCodeViewer
    };

private:
    bool            m_initialized { false };
    bool            m_post_initialized { false };
    bool            m_app_conf_exists{ false };
    EAppMode        m_app_mode{ EAppMode::Editor };
    bool            m_is_recreating_gui{ false };
    std::chrono::steady_clock::time_point m_last_input{ std::chrono::steady_clock::now() };
#ifdef __linux__
    bool            m_opengl_initialized{ false };
#endif
#if defined(__WINDOWS__)
    bool            m_is_arm64{false};
#endif

   
//#ifdef _WIN32
    wxColour        m_color_label_modified;
    wxColour        m_color_label_sys;
    wxColour        m_color_label_default;
    wxColour        m_color_window_default;
    wxColour        m_color_highlight_label_default;
    wxColour        m_color_hovered_btn_label;
    wxColour        m_color_default_btn_label;
    wxColour        m_color_highlight_default;
    wxColour        m_color_selected_btn_bg;
    bool            m_force_colors_update { false };
//#endif

    wxFont		    m_small_font;
    wxFont		    m_bold_font;
	wxFont			m_normal_font;
	wxFont			m_code_font;
    wxFont		    m_link_font;

    int             m_em_unit; // width of a "m"-symbol in pixels for current system font
                               // Note: for 100% Scale m_em_unit = 10 -> it's a good enough coefficient for a size setting of controls

    std::unique_ptr<wxLocale> 	  m_wxLocale;
    // System language, from locales, owned by wxWidgets.
    const wxLanguageInfo		 *m_language_info_system = nullptr;
    // Best translation language, provided by Windows or OSX, owned by wxWidgets.
    const wxLanguageInfo		 *m_language_info_best   = nullptr;
    wxString                    m_active_language_code;

    std::unique_ptr<OpenGLManager> m_opengl_mgr;
    std::unique_ptr<RemovableDriveManager> m_removable_drive_manager;

    std::unique_ptr<ImGuiWrapper> m_imgui;
    std::unique_ptr<ShortcutRegistry> m_shortcuts;
    std::unique_ptr<PrintHostJobQueue> m_printhost_job_queue;
	std::unique_ptr <OtherInstanceMessageHandler> m_other_instance_message_handler;
    std::unique_ptr <wxSingleInstanceChecker> m_single_instance_checker;
    std::string m_instance_hash_string;
	size_t m_instance_hash_int;

    std::unique_ptr<Downloader> m_downloader;

    //BBS
    std::atomic<bool> m_is_closing {false};

    // Snapmaker connection gateway (external snapmaker_control CLI process).
    mutable std::shared_ptr<Gateway::GatewayService> m_gateway_service;

    // Gateway state mirrored from notify.* frames and API polls.
    struct GatewayDeviceState {
        bool          connected             = false;
        std::string   serial_number;
        std::string   watched_serial_number;
        std::uint64_t generation            = 0;
        bool          objects_query_active  = false;
        bool          objects_refresh_pending = false;
    };
    mutable Gateway::AccountSnapshot       m_gateway_account {};
    std::atomic<std::uint64_t>             m_gateway_account_refresh_generation {0};
    std::vector<std::thread>               m_gateway_account_refresh_workers;
    GatewayDeviceState                     m_gateway_device;
    std::string                            m_gateway_loaded_base_url;

    // Model-station switch mirror: every toggle/reconnect push carries a generation;
    // workers re-check it under the mutex so only the newest value ever lands.
    std::mutex                             m_model_station_push_mutex;
    std::atomic<std::uint64_t>             m_model_station_push_generation {0};
    std::vector<std::thread>               m_model_station_push_workers;

    Slic3r::DeviceManager* m_device_manager { nullptr };
    Slic3r::UserManager* m_user_manager { nullptr };
    Slic3r::TaskManager* m_task_manager { nullptr };
    NetworkAgent* m_agent { nullptr };
    CloudDeleteQueue m_cloud_delete_queue; // cloud deletes of synced presets, sent by the preset sync thread
    std::vector<bool> m_create_preset_blocked { false, false, false, false, false, false }; // excceed limit
    std::vector<std::string> m_pending_conflict_setting_ids; // setting_id from the most recent 409 conflict
    bool m_networking_compatible { false };
    bool m_networking_need_update { false };
    bool m_networking_cancel_update { false };
    std::shared_ptr<UpgradeNetworkJob> m_upgrade_network_job;

    // ORCA: for installing vendors on the main thread when presets to be synced requires it
    // vendor structure is:
    // [vendor_name]: { model: variants, model: variants, ... }
    // filaments structure is:
    // [filament_name]: true/false, ...
    std::map<std::string, std::map<std::string, std::set<std::string>>> need_add_vendors;
    std::map<std::string, std::string> need_add_filaments;

    // login widget
    ZUserLogin*     login_dlg { nullptr };

    VersionInfo privacy_version_info;
    // What the last successful check resolved, shown by EVT_SLIC3R_VERSION_ONLINE.
    Slic3r::UpdateCandidate m_update_candidate;
    // Identity of the artifact whose background download was started, so it starts once.
    std::string m_prefetching_artifact;
    // Identity of an artifact whose background download failed, so an automatic check
    // offers the release instead of starting the same download again this session.
    std::string m_prefetch_failed_artifact;
    // Started at startup on Windows: the first extraction of a new updater helper copies
    // it and its libraries, and none of that needs the UI thread. Taken when an update
    // needs the helper; see on_init and extract_updater_helper().
    std::future<std::string> m_updater_helper_future;
    // Identity of the candidate the ready notification was already pushed for, so one
    // candidate notifies once per session.
    std::string m_update_notified_identity;
    // Polls the cache while a prefetch runs, so the notification follows without a restart.
    wxTimer*    m_update_ready_timer { nullptr };
    // True while show_update_dialog() is modal. A check that completes meanwhile must not
    // replace or clear the candidate the user is looking at.
    bool        m_update_dialog_open { false };
    static std::string version_display;
    HMSQuery    *hms_query { nullptr };
    FilamentColorCodeQuery* m_filament_color_code_query{ nullptr };

    boost::thread    m_sync_update_thread;
    // Startup cloud plugin sync; joined on logout, in OnExit(), CleanUp() and on macOS end session.
    boost::thread    m_startup_cloud_plugin_fetch_thread;
    std::function<void()> m_startup_cloud_report; // run by post_init() if the results came earlier
    std::shared_ptr<int> m_user_sync_token;
    std::atomic<bool>    m_restart_sync_pending {false};
    std::atomic<bool>    m_sync_user_preset_dlg_active {false}; // a manual "Sync Presets" progress dialog is on screen (see restart_sync_user_preset)
    std::atomic<bool>    m_sync_user_presets_now {false}; // request the sync loop to push user presets on its next tick
    std::atomic<bool>    m_subscriptions_fetch_requested {false}; // focus, the cloud pane or an unsubscribe asked the sync loop to fetch the subscribed bundles; requests coalesce and one fetch runs at most a minute
    bool                 m_user_preset_pull_pending {false}; // set when a sync thread starts, cleared once its pull is applied; a failed pull or a stopped sync leaves it set
    bool                 m_legacy_filament_check_due {false}; // the startup check waits for that pull
    bool                 m_legacy_filament_check_running {false}; // a check is in progress, its dialog may be open
    std::atomic<bool>    m_migration_retry_pending {false};
    bool             m_is_dark_mode{ false };
    bool             m_adding_script_handler { false };
    bool             m_side_popup_status{false};
    bool             m_show_http_error_msgdlg{false};
    std::chrono::steady_clock::time_point m_last_401_error_time;
    // OrcaCloud webview session handoff: the newest request_web_session state from the cloud pane
    // and a generation counter so a superseded mint/login result is dropped (guide §5, "only the
    // newest request counts").
    std::string      m_cloud_handoff_state;
    // The OrcaCloud path the open requests target, remembered so a login re-seed keeps the same page.
    std::string      m_cloud_open_path;
    uint64_t         m_cloud_handoff_gen { 0 };
    bool             m_show_error_msgdlg{false};
    wxString         m_info_dialog_content;
    std::unique_ptr<HttpServer> m_http_server;
    Mcp::AutomationRuntimePtr m_automation;
    // After the runtime, so it is destroyed first: it holds the runtime by reference. Null in a session that never
    // opened it.
    std::unique_ptr<Mcp::McpEndpoint> m_mcp_endpoint;
    std::unique_ptr<RunScriptPanel> m_run_script_panel;
    std::unique_ptr<AgentActivityPanel> m_agent_activity_panel;
    bool             m_show_gcode_window{true};
    boost::thread    m_check_network_thread;
public:
    //try again when subscription fails
    void            on_start_subscribe_again(std::string dev_id);
    void            reset_unsigned_plugin_warning() { m_unsigned_plugin_warning_shown = false; }
    std::string     get_local_models_path();
    bool            OnInit() override;
    int             OnExit() override;
    void            CleanUp() override;
    bool            initialized() const { return m_initialized; }
    // A --run launch, whose replay or script owns the session: the questions that are a person's, such as restoring
    // their unsaved project, wait for their next launch.
    bool launched_for_run() const { return this->init_params != nullptr && !this->init_params->mcp.run_file.empty(); }
    inline bool     is_enable_multi_machine() { return this->app_config&& this->app_config->get("enable_multi_machine") == "true"; }

    // Snapmaker connection gateway (ported from the fork). The CLI process
    // (resources/snapmaker_control_linux_x64) serves device pages over HTTP;
    // these expose its lifecycle and page URLs to the rest of the app.
    bool            start_gateway_service(bool restart = false);
    // Scan printer presets and auto-enable the cloud provider matching each vendor brand found.
    void            sync_cloud_providers_from_presets();
    // Open the provider-aware model mall browser (revived ModelMallDialog).
    void            show_model_mall_browser(const std::string& provider);
    ModelMallDialog* m_model_mall_dialog { nullptr };
    void            stop_gateway_service();
    wxString        gateway_web_url(const wxString& page_key) const;
    void            apply_gateway_account(const Gateway::AccountSnapshot& snapshot);
    void            refresh_gateway_account();
    std::string     gateway_locale() const;
    void            query_gateway_current_device();
    void            query_gateway_device_objects();
    void            clear_gateway_device();
    void            register_gateway_notifications();
    void            apply_gateway_machine_slots(std::vector<ConnectMachineInfo> slots);
    void            clear_gateway_machine_slots();
    void            refresh_gateway_machine_slots_ui();
    void            push_model_station_to_gateway();
    void            push_model_station_to_gateway_async(bool enabled);
    // Called by Preferences when the "Enable Snapmaker Space" toggle changes;
    // forwards straight to the async gateway push.
    void            model_station_notify(const bool& enabled);
    std::shared_ptr<Gateway::GatewayService> gateway_service() const { return m_gateway_service; }
#ifdef SLIC3R_CAD
    // the saved preference
    bool cad_feature_setting() const { return this->app_config && this->app_config->get_bool("enable_cad_feature"); }
    // in force: the preference, or --cad for this run
    bool is_enable_cad_feature() const { return cad_feature_setting() || cad_feature_set_for_run(); }
    bool cad_feature_set_for_run() const { return this->init_params != nullptr && this->init_params->cad; }
    inline bool     is_auto_close_sketch_loops() { return !this->app_config
        || this->app_config->get_bool("auto_close_sketch_loops"); }
#endif

    std::map<std::string, bool> test_url_state;

    //BBS: remove GCodeViewer as seperate APP logic
    explicit GUI_App();
    //explicit GUI_App(EAppMode mode = EAppMode::Editor);
    ~GUI_App() override;

    void show_message_box(std::string msg) { wxMessageBox(msg); }
    EAppMode get_app_mode() const { return m_app_mode; }
    Slic3r::DeviceManager* getDeviceManager() { return m_device_manager; }
    bool                   is_blocking_printing(MachineObject *obj_ = nullptr);
    bool                   is_blocking_printing(MachineObject *obj_, const std::string& source_model);
    Slic3r::TaskManager*   getTaskManager() { return m_task_manager; }
    HMSQuery* get_hms_query() { return hms_query; }
    NetworkAgent* getAgent() { return m_agent; }
    // Version that wrote the app config before this run; empty when there was no app config.
    const boost::optional<Semver>& last_config_version() const { return m_last_config_version; }

    // Reconcile the live printer agent with the stored preset selection.
    // No-op until the main window exists; the startup preset load installs the agent then.
    void switch_printer_agent();
    // Install the selected preset's agent if it is registered but not live, e.g. when its plugin
    // finishes loading after the startup preset was applied. Otherwise leave the live agent alone.
    void switch_printer_agent_if_pending();

    std::string resolve_printer_agent_id(const std::string& stored_id) const;
    // ORCA TODO: in the future, bbl presets should specify "bbl" printer agent id
    // then, all resolve and canonical would just be ORCA<->""
    std::string canonical_printer_agent_id(const std::string& picked_id);

    FilamentColorCodeQuery* get_filament_color_code_query();
    bool is_editor() const { return m_app_mode == EAppMode::Editor; }
    bool is_gcode_viewer() const { return m_app_mode == EAppMode::GCodeViewer; }
    bool is_recreating_gui() const { return m_is_recreating_gui; }
    // Milliseconds since the last mouse or keyboard event the app processed, or main window resize.
    int  input_idle_ms() const;
    int  FilterEvent(wxEvent& event) override;
    // The Preferences "Default page" choice, stored as its index: 0 Home, 1 Prepare.
    bool starts_on_prepare() const;
    std::string logo_name() const { return is_editor() ? "OrcaSlicer" : "OrcaSlicer-gcodeviewer"; }

    bool is_closing() const { return m_is_closing.load(std::memory_order_acquire); }
    void set_closing(bool closing) { m_is_closing.store(closing, std::memory_order_release); }
    // Called once closing can no longer be vetoed: ends the process if closing does not finish in time.
    void start_exit_watchdog();
    
    // SoftFever
    bool show_gcode_window() const { return m_show_gcode_window; }
    void toggle_show_gcode_window();

    bool show_3d_navigator() const { return app_config->get_bool("show_3d_navigator"); }
    void toggle_show_3d_navigator() const { app_config->set_bool("show_3d_navigator", !show_3d_navigator()); }

    bool show_plate_gridlines() const { return app_config->get_bool("show_plate_gridlines"); }
    void toggle_show_plate_gridlines() const { app_config->set_bool("show_plate_gridlines", !show_plate_gridlines()); }
    bool focus_mode() const { return app_config->get_bool("focus_mode"); }
    void toggle_focus_mode() const { app_config->set_bool("focus_mode", !focus_mode()); }

    bool show_canvas_zoom_button() const { return app_config->get_bool("show_canvas_zoom_button"); }
    void toggle_canvas_zoom_button() const { app_config->set_bool("show_canvas_zoom_button", !show_canvas_zoom_button()); }

    bool show_outline() const { return app_config->get_bool("show_outline"); }
    void toggle_show_outline() const { app_config->set_bool("show_outline", !show_outline()); }

    bool show_center_of_mass() const { return app_config->get_bool("show_center_of_mass"); }
    void toggle_show_center_of_mass() const { app_config->set_bool("show_center_of_mass", !show_center_of_mass()); }

    wxString get_inf_dialog_contect () {return m_info_dialog_content;};

    std::vector<std::string> split_str(std::string src, std::string separator);
    // To be called after the GUI is fully built up.
    // Process command line parameters cached in this->init_params,
    // load configs, STLs etc.
    void            post_init();
    void            shutdown();
    // If formatted for github, plaintext with OpenGL extensions enclosed into <details>.
    // Otherwise HTML formatted for the system info dialog.
    static std::string get_gl_info(bool for_github);
    wxGLContext*    init_glcontext(wxGLCanvas& canvas);
    bool            init_opengl();

    void            init_download_path();
#if wxUSE_WEBVIEW_EDGE
    void            init_webview_runtime();
#endif
    // Switches to the Home tab and opens the OrcaCloud pane beside the homepage on `next`, a
    // same-site OrcaCloud path (empty = the page's default). Work is deferred internally.
    void            open_orca_cloud(const std::string& next = std::string());
    static unsigned get_colour_approx_luma(const wxColour& colour);
    static bool     dark_mode();
    const wxColour  get_label_default_clr_system();
    const wxColour  get_label_default_clr_modified();
    void            init_label_colours();
    void            update_label_colours_from_appconfig();
    void            update_publish_status();
    bool            has_model_mall();
    void            update_label_colours();
    // update color mode for window
    void            UpdateDarkUI(wxWindow *window, bool highlited = false, bool just_font = false);
    void            UpdateDarkUIWin(wxWindow* win);
    void            Update_dark_mode_flag();
    // update color mode for whole dialog including all children
    void            UpdateDlgDarkUI(wxDialog* dlg);
    void            UpdateFrameDarkUI(wxFrame* dlg);
    // update color mode for DataViewControl
    void            UpdateDVCDarkUI(wxDataViewCtrl* dvc, bool highlited = false);
    // update color mode for panel including all static texts controls
    void            UpdateAllStaticTextDarkUI(wxWindow* parent);
    void            init_fonts();
	void            update_fonts(const MainFrame *main_frame = nullptr);
    void            set_label_clr_modified(const wxColour& clr);
    void            set_label_clr_sys(const wxColour& clr);
    //update side popup status
    bool            get_side_menu_popup_status();
    void            set_side_menu_popup_status(bool status);
    std::string     link_to_network_check(); // ORCA
    std::string     link_to_lan_only_wiki(); // ORCA

    const wxColour& get_label_clr_modified() { return m_color_label_modified; }
    const wxColour& get_label_clr_sys()     { return m_color_label_sys; }
    const wxColour& get_label_clr_default() { return m_color_label_default; }
    const wxColour& get_window_default_clr(){ return m_color_window_default; }

    // BBS
//#ifdef _WIN32
    const wxColour& get_label_highlight_clr()   { return m_color_highlight_label_default; }
    const wxColour& get_highlight_default_clr() { return m_color_highlight_default; }
    const wxColour& get_color_hovered_btn_label() { return m_color_hovered_btn_label; }
    const wxColour& get_color_selected_btn_bg() { return m_color_selected_btn_bg; }
    void            force_colors_update();
#ifdef _MSW_DARK_MODE
    void            force_menu_update();
#endif //_MSW_DARK_MODE
//#endif

    const wxFont&   small_font()            { return m_small_font; }
    const wxFont&   bold_font()             { return m_bold_font; }
    const wxFont&   normal_font()           { return m_normal_font; }
    const wxFont&   code_font()             { return m_code_font; }
    const wxFont&   link_font()             { return m_link_font; }
    int             em_unit() const         { return m_em_unit; }
    bool            tabs_as_menu() const;
    wxSize          get_min_size() const;
    float           toolbar_icon_scale(const bool is_limited = false) const;
    void            set_auto_toolbar_icon_scale(float scale) const;
    void            check_printer_presets();

    void            recreate_GUI(const wxString& message);
    void            keyboard_shortcuts(ShortcutContext page, wxWindow* parent = nullptr);   // the main frame when null
    void            troubleshoot();
    void            load_project(wxWindow *parent, wxString& input_file) const;
    void            import_model(wxWindow *parent, wxArrayString& input_files) const;
    void            import_zip(wxWindow* parent, wxString& input_file) const;
    void            load_gcode(wxWindow* parent, wxString& input_file) const;

    // Label of an AMS tray id. obj is the printer the tray belongs to, null if there is none: on a
    // direct-connected rack the rack's own feeds are labelled by the hotend they feed.
    wxString        transition_tridid(int trid_id, const MachineObject* obj) const;
    void            ShowUserGuide();
    void            ShowDownNetPluginDlg();
    void            ShowUserLogin(bool show = true, const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            ShowOnlyFilament();
    // Orca auth
    void            request_login(bool show_user_info = false, const std::string& provider = ORCA_CLOUD_PROVIDER);
    bool            check_login(const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            get_login_info(const std::string& provider = ORCA_CLOUD_PROVIDER);
    bool            is_user_login(const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string      get_printer_cloud_provider() const;

    void            request_user_login(int online_login = 0, const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            request_user_handle(int online_login = 0, const std::string& provider = ORCA_CLOUD_PROVIDER);
    // `user_initiated` distinguishes a user sign-out from the desktop losing its session on its
    // own (refresh failed, 401). Only an explicit sign-out also ends the cloud webview's own
    // session; an involuntary one leaves the webview alone (guide §8). Defaults to the safe
    // direction: a new caller that forgets the flag will not silently sign the webview out.
    void            request_user_logout(const std::string& provider = ORCA_CLOUD_PROVIDER, bool user_initiated = false);
    void            post_logout_to_webview(const std::string& provider);
    int             request_user_unbind(std::string dev_id, const std::string& provider = ORCA_CLOUD_PROVIDER);
    std::string     handle_web_request(std::string cmd);
    void            handle_script_message(std::string msg, const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            request_model_download(wxString url);
    void            download_project(std::string project_id);
    void            request_project_download(std::string project_id);
    void            request_open_project(std::string project_id);
    void            request_remove_project(std::string project_id);

    void            handle_http_error(unsigned int status, std::string body, const std::string& provider = "");
    void            on_http_error(wxCommandEvent &evt);
    void            on_update_machine_list(wxCommandEvent& evt);
    void            on_user_login(wxCommandEvent &evt);
    void            on_user_login_handle(wxCommandEvent& evt);
    // OrcaCloud webview session handoff (guide §5/§7). cloud_webview_handoff builds the cloud
    // pane's Start URL (with the desktop user_id while signed in). request_cloud_web_session is
    // called from the pane when the page asks for a session; it opens the desktop login dialog if
    // signed out, otherwise mints a one-time token on a worker thread and loads the Complete URL
    // in the same webview.
    wxString        cloud_webview_handoff(const std::string& next = std::string());
    void            request_cloud_web_session(const std::string& state);
    void            mint_cloud_web_session(const std::string& state, uint64_t gen);
    void            on_cloud_web_session_minted(const std::string& state, uint64_t gen, const std::string& token_hash);
    void            enable_user_preset_folder(bool enable);

    // BBS
    bool            is_studio_active();
    void            reset_to_active();
    bool            m_studio_active = true;
    std::chrono::system_clock::time_point  last_active_point;

    void            check_new_version_sf(int by_user = 0);
    // Hands the resolved update to the helper: writes the handoff, extracts and spawns the
    // helper, and closes the app. False when the install did not start, so the caller keeps
    // the candidate on offer.
    bool            start_in_app_update();
    // Offers the candidate: install in place or open the release page. Called by a manual
    // check and by the ready notification's action, never by the automatic check.
    void            show_update_dialog();
    // Pushes the persistent notification for the current candidate: "ready to install" once
    // its artifact is verified and this flavour installs in place, "available" otherwise. Its
    // action opens the update dialog either way, where Skip is offered.
    void            notify_update_ready(bool verified = true);
    // Starts the download the automatic check hands to the helper, without a dialog or a
    // lock; the notification follows once the artifact is verified. False when no helper was
    // started, so there is nothing to poll for.
    bool            prefetch_update();
    // Deletes a cached artifact the user no longer wants, unless a prefetch still writes it.
    void            drop_cached_update(const std::string& asset_name);
    // Clears the candidate on offer, stopping its poll and removing its notification.
    void            clear_update_candidate(bool keep_notified_identity = false);
    // Polls download_is_verified() while a prefetch runs and notifies when it is done.
    void            start_update_ready_timer();
    void            on_update_ready_timer(wxTimerEvent& event);
    // Cleans up after an install that happened while this build was being replaced.
    void            finish_pending_update();
    // Offers to migrate user filament presets made against an older release that lost printers their parent
    // listed then. At startup it asks on every start that finds such presets, unless the user chose not to be
    // reminded; while the user presets sync with the cloud, it waits until they have been pulled. by_user also
    // reports when there is nothing to migrate.
    void            check_legacy_user_filament_presets(bool by_user);
    bool            process_network_msg(std::string dev_id, std::string msg);
    void            set_skip_version(bool skip = true);
    void            no_new_version();
    // Answers a check on a build that has no update checker: the message lives in
    // GUI_App.cpp, a file the translation template reads.
    void            no_update_checker();
    static std::string format_display_version();
    std::string     format_IP(const std::string& ip);
    void            show_dialog(wxString msg);
    void            push_notification(const MachineObject* obj, wxString msg, wxString title = wxEmptyString, UserNotificationStyle style = UserNotificationStyle::UNS_NORMAL);
    // Returns false when the cloud presets could not be fetched, so nothing was reloaded.
    bool            reload_settings();
    void            remove_user_presets();

    bool            maybe_migrate_user_presets_on_login();

    // ORCA: functions for loading unloaded vendors to allow for proper inheritance when syncing user presets/bundles
    bool            check_preset_parent_available(const std::pair<std::string, std::map<std::string, std::string>>& preset_data);
    void            add_pending_vendor_preset(const std::pair<std::string, std::map<std::string, std::string>>& preset_data);
    void            load_pending_vendors();

    void            sync_preset(Preset* preset, bool force = false);
    void            start_sync_user_preset(bool with_progress_dlg = false);
    void            stop_sync_user_preset();
    void            restart_sync_user_preset();
    // Ask the sync loop to fetch the subscribed bundles, so a bundle subscribed on the web or in the cloud pane shows up
    // when the user comes back. The loop fetches at most once a minute.
    void            request_subscriptions_fetch() { m_subscriptions_fetch_requested.store(true, std::memory_order_release); }
    // Resolve a cloud sync 409 by force-pushing the conflicting preset: clears the "hold"
    // state the conflict left behind and queues it to be re-uploaded with force=true.
    void            force_push_conflicting_preset(const std::string& setting_id);
    void            on_stealth_mode_enter();

    // Bundle subscription sync
    void            check_bundle_updates();
    int             sync_bundle(std::string bundle_id, std::string version);
    bool            unsubscribe_bundle(const std::string& id);
    void            update_single_bundle(wxCommandEvent& evt);

    PresetBundleDialog* m_preset_bundle_dlg{nullptr};
    PluginsDialog* m_plugins_dlg{nullptr};
    SpeedDialWebDialog* m_speed_dial_dialog{nullptr};
    TerminalDialog* m_terminal_dlg{nullptr};
    std::unique_ptr<ActionRegistry> m_action_registry;


    void            start_http_server(const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            start_http_server(int port, const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            stop_http_server();

    // The automation runtime, ready for use: started, by this call if need be and without the MCP endpoint, and not
    // stopping. nullptr while OrcaSlicer closes or the runtime stops. UI thread.
    Mcp::AutomationRuntime* automation();
    // The runtime if something has started it, stopping or not. Never starts it. UI thread.
    Mcp::AutomationRuntime* automation_if_started();
    // The MCP endpoint, or nullptr before the first open. UI thread.
    Mcp::McpEndpoint* mcp_endpoint();
    // Opens the endpoint on the port of the command line, else of the preference, starting the runtime first.
    // Shows a notification when it cannot open and no other window holds the port. While OrcaSlicer closes it
    // opens nothing and only returns the error.
    bool open_mcp_endpoint(std::string* error = nullptr);
    // Closes the endpoint until the next open, as turning the server off in Preferences does. The runtime carries
    // on, since an MCP call may have opened Preferences. UI thread.
    void close_mcp_endpoint();
    // Moves the endpoint to the port set in Preferences, which replaces one given on the command line for the rest
    // of the session: an endpoint that serves, or waits for a port another window holds, reopens on it, and a later
    // open opens on it. UI thread.
    bool restart_mcp_endpoint(std::string* error = nullptr);
    // Closes the endpoint, then stops the runtime; both are kept, since a call may still be on the stack.
    void stop_automation();
    // Stops both and frees them once no thread is inside. Outside any event loop only (OnExit, CleanUp).
    void destroy_automation();
    // The Run Script panel's controller, built on first use and kept until the automation runtime, whose job hosts
    // its session, goes away.
    RunScriptPanel&  run_script_panel();
    RunScriptPanel*  run_script_panel_if_built() { return m_run_script_panel.get(); }
    // The Agent Activity pane's controller, built on first use and kept until the automation runtime, whose activity
    // log it shows, goes away.
    AgentActivityPanel& agent_activity_panel();
    AgentActivityPanel* agent_activity_panel_if_built() { return m_agent_activity_panel.get(); }

    void            on_show_check_privacy_dlg(int online_login = 0, const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            show_check_privacy_dlg(wxCommandEvent& evt);
    void            on_check_privacy_update(wxCommandEvent &evt);
    bool            check_privacy_update();
    void            check_privacy_version(int online_login = 0, const std::string& provider = ORCA_CLOUD_PROVIDER);
    void            check_track_enable();

    static bool     catch_error(std::function<void()> cb, const std::string& err);

    void            persist_window_geometry(wxTopLevelWindow *window, bool default_maximized = false);
    // Shared geometry storage for the main window and persistent dialogs.
    void            window_pos_save(wxTopLevelWindow* window, const std::string &name);
    bool            window_pos_restore(wxTopLevelWindow* window, const std::string &name, bool default_maximized = false);
    void            window_pos_sanitize(wxTopLevelWindow* window);
    void            update_ui_from_settings();

    bool            load_language(wxString language, bool initial);

    Tab*            get_tab(Preset::Type type);
    Tab*            get_plate_tab();
    Tab*            get_model_tab(bool part = false);
    Tab*            get_layer_tab();
    ConfigOptionMode get_saved_mode();
    ConfigOptionMode get_mode();
    std::string     get_saved_mode_str();
    std::string     get_mode_str();
    void            save_mode(const /*ConfigOptionMode*/int mode) ;
    // Switch to `mode` from the Speed Dial: a developer-mode override hides the saved mode
    // (get_mode returns comDevelop), so clear it first and persist the choice.
    void            set_mode(ConfigOptionMode mode);
    // Turn the developer-mode override on and refresh the UI (used before jumping to a Developer setting).
    void            enable_developer_mode();
    void            update_mode();
    void            update_internal_development();
    void            show_ip_address_enter_dialog(wxString title = wxEmptyString);
    void            show_ip_address_enter_dialog_handler(wxCommandEvent &evt);
    bool            show_modal_ip_address_enter_dialog(bool input_sn, wxString title = wxEmptyString);

    // BBS
    //void            add_config_menu(wxMenuBar *menu);
    //void            add_config_menu(wxMenu* menu);
    bool            has_unsaved_preset_changes() const;
    bool            has_current_preset_changes() const;
    void            update_saved_preset_from_current_preset();
    std::vector<std::pair<unsigned int, std::string>> get_selected_presets() const;
    bool            check_and_save_current_preset_changes(const wxString& caption, const wxString& header, bool remember_choice = true, bool use_dont_save_insted_of_discard = false);
    void            apply_keeped_preset_modifications();
    bool            check_and_keep_current_preset_changes(const wxString& caption, const wxString& header, int action_buttons, bool* postponed_apply_of_keeped_changes = nullptr);
    // The Discard of check_and_keep_current_preset_changes(): drops every modified preset's unsaved
    // changes and reloads the presets.
    void            discard_current_preset_changes();
    bool            can_load_project();
    bool            check_print_host_queue();
    bool            checked_tab(Tab* tab);
    //BBS: add preset combox re-active logic
    void            load_current_presets(bool active_preset_combox = false, bool check_printer_presets = true);
    void            process_delete_presets();
    // Queues the cloud delete of a user preset synced to the signed-in account; any other preset is ignored.
    void            delete_preset_from_cloud(const Preset& preset);
    void            scan_orphaned_info_files();
    // Changes whenever the signed-in account whose presets are loaded changes.
    uint64_t        user_preset_session() const { return m_cloud_delete_queue.generation(); }

    wxString        filter_string(wxString str);
	wxString        current_language_code() const { return m_active_language_code.empty() && m_wxLocale ? m_wxLocale->GetCanonicalName() : m_active_language_code; }
	// Translate the language code to a code, for which Prusa Research maintains translations. Defaults to "en_US".
    wxString 		current_language_code_safe() const;
    bool            is_localized() const { return m_wxLocale->GetLocale() != "English"; }

    void            open_preferences();   // on the General tab
    void            open_preferences(PreferencesTab tab, const std::string& highlight_option = std::string());
    void            open_presetbundledialog(size_t open_on_tab = 0, const std::string& highlight_option = std::string());
    void            open_plugins_dialog(size_t open_on_tab = 0, const std::string& highlight_option = std::string());
    // Called on the GUI thread after an audit prompt stores a grant outside the Plugins dialog.
    // Refreshes an existing dialog instance; never creates or raises it.
    void            notify_plugin_permissions_changed(const std::string& plugin_key);
    // Refresh Plugins, which needs no Plugins dialog: starts a run of Ops::start_plugin_refresh(), whose end a
    // notification reports, and returns its ticket. A refresh asked for while one waits or runs is a run of its own
    // after it, with a notification of its own. GUI thread.
    Ops::RefreshTicket refresh_plugins();
    // Shows the current plugin list in the Plugins dialog when it is open, after a change made outside it
    // (the speed dial's refresh or install, a plugin loading). GUI thread; never creates or raises it.
    void            update_plugins_dialog();
    void            open_terminal_dialog();
    void            open_speed_dial();
    ActionRegistry& action_registry() { return *m_action_registry; }
    void            open_exportpresetbundledialog(size_t open_on_tab = 0, const std::string& highlight_option = std::string());
    virtual bool OnExceptionInMainLoop() override;
    // Calls wxLaunchDefaultBrowser if user confirms in dialog.
    bool            open_browser_with_warning_dialog(const wxString& url, int flags = 0);
#ifdef __APPLE__
    void            OSXStoreOpenFiles(const wxArrayString &files);
    // wxWidgets override to get an event on open files.
    void            MacOpenFiles(const wxArrayString &fileNames) override;
    void            MacOpenURL(const wxString& url) override;
#endif /* __APPLE */

    Sidebar&             sidebar();
    GizmoObjectManipulation *obj_manipul();
    ObjectSettings*      obj_settings();
    ObjectList*          obj_list();
    ObjectLayers*        obj_layers();
    Plater*              plater();
    const Plater*        plater() const;
    ParamsPanel*         params_panel();
    ParamsDialog*        params_dialog();
    Model&      		 model();
    NotificationManager * notification_manager();
    Downloader*          downloader();


    std::string         m_mall_model_download_url;
    std::string         m_mall_model_download_name;
    ModelMallDialog*    m_mall_publish_dialog{ nullptr };
    PingCodeBindDialog* m_ping_code_binding_dialog{ nullptr };

    NetworkErrorDialog* m_server_error_dialog { nullptr };

    void            set_download_model_url(std::string url) {m_mall_model_download_url = url;}
    void            set_download_model_name(std::string name) {m_mall_model_download_name = name;}
    std::string     get_download_model_url() {return m_mall_model_download_url;}
    std::string     get_download_model_name() {return m_mall_model_download_name;}

#if defined(__WINDOWS__)
    bool            is_running_on_arm64() { return m_is_arm64; }
#endif

    void            load_url(wxString url);
    void            open_mall_page_dialog();
    void            open_publish_page_dialog();
    void            remove_mall_system_dialog();
    void            run_script(wxString js);
    bool            is_adding_script_handler() { return m_adding_script_handler; }
    void            set_adding_script_handler(bool status) { m_adding_script_handler = status; }

    char            from_hex(char ch);
    std::string     url_encode(std::string value);
    std::string     url_decode(std::string value);

    void            popup_ping_bind_dialog();
    void            remove_ping_bind_dialog();

    // Parameters extracted from the command line to be passed to GUI after initialization.
    GUI_InitParams* init_params { nullptr };

    AppConfig*      app_config{ nullptr };
    PresetBundle*   preset_bundle{ nullptr };
    PresetUpdater*  preset_updater{ nullptr };
    MainFrame*      mainframe{ nullptr };
    Plater*         plater_{ nullptr };

	PresetUpdater*  get_preset_updater() { return preset_updater; }

    Notebook*       tab_panel() const ;
    int             extruders_cnt() const;
    int             extruders_edited_cnt() const;

    // BBS
    int             filaments_cnt() const;
    PrintSequence   global_print_sequence() const;

    std::vector<Tab *>      tabs_list;
    std::vector<Tab *>      model_tabs_list;
    Tab*                    plate_tab;

	RemovableDriveManager* removable_drive_manager() { return m_removable_drive_manager.get(); }
	OtherInstanceMessageHandler* other_instance_message_handler() { return m_other_instance_message_handler.get(); }
    wxSingleInstanceChecker* single_instance_checker() {return m_single_instance_checker.get();}

	void        init_single_instance_checker(const std::string &name, const std::string &path);
	void        set_instance_hash (const size_t hash) { m_instance_hash_int = hash; m_instance_hash_string = std::to_string(hash); }
    std::string get_instance_hash_string ()           { return m_instance_hash_string; }
	size_t      get_instance_hash_int ()              { return m_instance_hash_int; }

    ImGuiWrapper* imgui() { return m_imgui.get(); }
    ShortcutRegistry& shortcuts() { return *m_shortcuts; }
    // Saves the bindings and refreshes every menu label, tooltip and accelerator table that shows one.
    void          on_shortcuts_changed();

    PrintHostJobQueue& printhost_job_queue() { return *m_printhost_job_queue.get(); }

    void            open_web_page_localized(const std::string &http_address);
    bool            may_switch_to_SLA_preset(const wxString& caption);
    bool            run_wizard(RunReason reason, StartPage start_page = StartPage::SP_WELCOME);
    void            show_desktop_integration_dialog();

#if ENABLE_THUMBNAIL_GENERATOR_DEBUG
    // temporary and debug only -> extract thumbnails from selected gcode and save them as png files
    void            gcode_thumbnails_debug();
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG

    OpenGLManager& get_opengl_manager() { return *m_opengl_mgr; }
    GLShaderProgram* get_shader(const std::string& shader_name);
    GLShaderProgram* get_current_shader();

    bool is_gl_version_greater_or_equal_to(unsigned int major, unsigned int minor) const;
    bool is_glsl_version_greater_or_equal_to(unsigned int major, unsigned int minor) const;
    int  GetSingleChoiceIndex(const wxString& message, const wxString& caption, const wxArrayString& choices, int initialSelection);

    // extend is stl/3mf/gcode/step etc 
    void            associate_files(std::wstring extend);
    void            disassociate_files(std::wstring extend);
    bool            check_url_association(std::wstring url_prefix, std::wstring& reg_bin);
    void            associate_url(std::wstring url_prefix);
    void            disassociate_url(std::wstring url_prefix);

    // URL download - PrusaSlicer gets system call to open prusaslicer:// URL which should contain address of download
    void            start_download(std::string url);

    std::string     get_plugin_url(std::string name, std::string country_code);
    int             download_plugin(std::string name, std::string package_name, InstallProgressFn pro_fn = nullptr, WasCancelledFn cancel_fn = nullptr);
    int             install_plugin(std::string name, std::string package_name, InstallProgressFn pro_fn = nullptr, WasCancelledFn cancel_fn = nullptr);
    std::string     get_http_url(std::string country_code, std::string path = {});
    std::string     get_model_http_url(std::string country_code);
    bool            use_legacy_network_plugin() const;
    bool            is_compatibility_version();
    bool            check_networking_version();
    void            cancel_networking_install();
    void            restart_networking();
    void            check_config_updates_from_updater() { check_updates(false); }

    void            show_network_plugin_download_dialog(bool is_update = false);
    // One-time normalization of an older full-version identity (config 02.08.01.53 + file
    // ..._02.08.01.53.dylib) to the AA.BB.CC series form, with no re-download. Runs at startup
    // before the plug-in is loaded.
    void            migrate_network_plugin_config();
    bool            hot_reload_network_plugin();
    bool            install_network_plugin_from_ota(bool& had_cache);
    std::string     get_latest_network_version() const;
    bool            has_network_update_available() const;
    // Orca: return the client version to report to Bambu servers. Pinned to
    // 01.10.01.50 when the legacy network plugin lacks get_my_token support
    // so the auth server stays on the ?access_token= redirect path.
    std::string     get_bbl_client_version();

private:
    int             updating_bambu_networking();
    bool            on_init_inner();
    void            copy_network_if_available();
    bool            on_init_network(bool try_backup = false);
    void            init_networking_callbacks();
    void            init_app_config();
    // GUI-side subscriptions to plugin loader events (dialog refresh,
    // network-agent registration, plate revalidation).
    void            init_plugin_gui_wiring();
    void            remove_old_networking_plugins();
    void            drain_pending_events(int timeout_ms);
    bool            wait_for_network_idle(int timeout_ms);
    bool            check_older_app_config(Semver current_version, bool backup);
    void            copy_older_config();
    void            window_pos_center(wxTopLevelWindow *window);

    // Dynamic printer agent selection - internal helpers for switch_printer_agent
    // and the plugin load/unload callbacks (init_plugin_gui_wiring).
    void refresh_printer_agent_dropdown();
    void set_live_printer_agent(std::shared_ptr<IPrinterAgent> agent); // null clears the selection

    bool            config_wizard_startup();
	void            check_updates(const bool verbose);
    // Answers a manual update check that failed: shows the try-again message on the UI
    // thread unless the update dialog is open. Callers gate on the check being manual.
    void            report_update_check_failed();

    // select or add MachineObject
    void            select_machine(const std::string& agent_id);

    // ---- Snapmaker cloud web-dialog cluster (ported from fork) ----
public:
    // Minimal port of the fork's Fltviews web-view registry. Tracks live
    // wxWebView instances and their URLs so views can be reloaded when a
    // gateway endpoint changes. WebViewPanel and PrinterWebView maps are
    // omitted until those dialogs are registered; add them then.
    class Fltviews
    {
    private:
        std::unordered_map<wxWebView*, wxString> webviews;

    public:
        void remove_view(wxWebView* view)
        {
            if (webviews.count(view))
                webviews.erase(view);
        }

        void add_view(wxWebView* view, const wxString& url)
        {
            webviews[view] = url;
        }
    };

    Fltviews&       fltviews() { return m_fltviews; }

    void                        set_web_preprint_dialog(WebPreprintDialog* obj) { web_preprint_dialog = obj; }
    wxDialog*                   get_web_preprint_dialog() { return web_preprint_dialog; }
    wxDialog*                   get_web_device_dialog() { return web_device_dialog; }
    // Public raw pointer: WebPreprintDialog nulls it directly before
    // destroying a leftover device dialog (see its constructor).
    wxDialog*                   web_device_dialog { nullptr };
    bool                        is_gateway_url(const wxString& url) const;

private:
    Fltviews                    m_fltviews;
    WebPreprintDialog*          web_preprint_dialog { nullptr };

    bool                    m_init_app_config_from_older { false };
    bool                    m_datadir_redefined { false };
    std::string             m_older_data_dir_path;
    bool                    m_unsigned_plugin_warning_shown { false };
    boost::optional<Semver> m_last_config_version;
    bool                    m_config_corrupted { false };
    std::string             m_open_method;
};

DECLARE_APP(GUI_App)
wxDECLARE_EVENT(EVT_CONNECT_LAN_MODE_PRINT, wxCommandEvent);
wxDECLARE_EVENT(EVT_UPDATE_PRESET_BUNDLE, wxCommandEvent);
wxDECLARE_EVENT(EVT_UPDATE_BUNDLE_COMPLETE, wxCommandEvent);


bool is_support_filament(int extruder_id, bool strict_check = true);
bool is_soluble_filament(int extruder_id);
// check if the filament for model is in the list
bool has_filaments(const std::vector<std::string>& model_filaments);
// Up direction of the edited printer's tilted build plate (+Z when untilted).
Vec3d build_plate_tilt_up_direction();
} // namespace GUI
} // Slic3r

#endif // slic3r_GUI_App_hpp_
