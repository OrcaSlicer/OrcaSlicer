#ifndef slic3r_MainFrame_hpp_
#define slic3r_MainFrame_hpp_

#include "libslic3r/PrintConfig.hpp"

#include <cstdint>
#include <memory>
#include "libslic3r/Config.hpp"
#include "slic3r/GUI/Lazy.hpp"
#include <wx/event.h>
#include <functional>
#include <cstddef>
#include <deque>
#include <wx/frame.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/filehistory.h>
#include <wx/timer.h>
#include <wx/dialog.h>
#include <wx/weakref.h>
#ifdef __APPLE__
#include <wx/taskbar.h>
#endif // __APPLE__

#include <string>
#include <map>
#include <utility>
#include <vector>

#include "GUI_Utils.hpp"
#include "Event.hpp"
#include "IdleScheduler.hpp"
#include "wxExtensions.hpp"
#include "CalibrationRegistry.hpp"


#include <boost/property_tree/ptree_fwd.hpp>


// Stable identifiers for MainFrame::m_tabpanel's built-in pages. These are
// names rather than positional indices so optional pages cannot shift them.
#define TAB_ID_HOME          "home"
#ifdef SLIC3R_CAD
#define TAB_ID_DESIGN        "design"
#endif
#define TAB_ID_PREPARE       "prepare"
#define TAB_ID_PREVIEW       "preview"
#define TAB_ID_MONITOR       "monitor"
// Printer-agents mode shows the legacy web page alongside the native Device tab, so it needs an
// id of its own: sharing TAB_ID_MONITOR makes every name lookup resolve to whichever of the two
// comes first, which silently defeats PluginPages' selection round-trip across a tab relayout.
#define TAB_ID_MONITOR_WEB   "monitor_web"
#define TAB_ID_MULTI_DEVICE  "multi_device"
#define TAB_ID_PROJECT       "project"
#define TAB_ID_CALIBRATION   "calibration"

#define ENABEL_PRINT_ALL 0

class Notebook;
class BBLTopbar;
class Button;
class SideButton;
class SidePopup;
class wxLogWindow;
class wxMenu;
class wxMenuBar;
class wxMenuItem;
class wxBookCtrlBase;
class wxProgressDialog;

namespace Slic3r {

class PluginPages;
class SnapmakerGateway;
struct PublishedSelection;

namespace GUI
{

class Tab;
class CodeEditorWindow;
class PrintHostQueueDialog;
class DiffPresetDialog;
class ParamsPanel;
class MonitorPanel;
class MultiMachinePage;
class ProjectPanel;
class CalibrationPanel;
class PrinterWebView;
class FilamentGroupPopup;
template <class Panel> class LazyPage;
class Plater;
#ifdef SLIC3R_CAD
class DesignPanel;
#endif
class MainFrame;
class WebViewPanel;
class ParamsDialog;
class RecordingIndicator;
enum class Shortcut : uint8_t;
struct KeyChord;
#ifdef __WXGTK__
class ResizeEdgePanel;
#endif

enum QuickSlice
{
    qsUndef = 0,
    qsReslice = 1,
    qsSaveAs = 2,
    qsExportSVG = 4,
    qsExportPNG = 8
};

struct PresetTab {
    std::string       name;
    Tab*              panel;
    PrinterTechnology technology;
};

// ----------------------------------------------------------------------------
// SettingsDialog
// ----------------------------------------------------------------------------

class SettingsDialog : public DPIDialog//DPIDialog
{
    //wxNotebook* m_tabpanel { nullptr };
    Notebook* m_tabpanel{ nullptr };
    wxMenuBar*      m_menubar{ nullptr };
public:
    SettingsDialog(MainFrame* mainframe);
    ~SettingsDialog() = default;
    //void set_tabpanel(wxNotebook* tabpanel) { m_tabpanel = tabpanel; }
    void set_tabpanel(Notebook* tabpanel) { m_tabpanel = tabpanel; }
    wxMenuBar* menubar() { return m_menubar; }

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;
};

class MainFrame : public DPIFrame
{
#ifdef __APPLE__
    bool     m_mac_fullscreen{false};
#endif
    bool     m_loaded {false};
    wxTimer* m_reset_title_text_colour_timer{ nullptr };
    IdleScheduler         m_idle;
    bool                  m_prebuild_started{ false };
    // Loads the Prepare canvas's GL resources while its page is hidden.
    class GLResourcesPrebuild : public LazyBase
    {
    public:
        explicit GLResourcesPrebuild(MainFrame& frame) : m_frame(frame) {}
        const std::string& name() const override { return m_name; }
        bool               built() const override;
        bool               pending() const override { return !m_failed && !built(); }
        bool               build_step() override;
        int                prebuild_order() const override { return 0; }

    private:
        MainFrame&  m_frame;
        std::string m_name{ "gl_resources" };
        int         m_step{ 0 };
        bool        m_failed{ false };
    } m_gl_prebuild{ *this };
    // Lays out the hidden Prepare page at the size the book gives its pages.
    class PrepareLayoutPrebuild : public LazyBase
    {
    public:
        explicit PrepareLayoutPrebuild(MainFrame& frame) : m_frame(frame) {}
        const std::string& name() const override { return m_name; }
        bool               built() const override;
        bool               build_step() override;
        int                prebuild_order() const override { return 0; }

    private:
        MainFrame&  m_frame;
        std::string m_name{ "prepare_layout" };
        wxSize      m_laid_out_size;
    } m_prepare_layout_prebuild{ *this };
    // Every built-in LazyPage, in and out of the book; prebuild_pages_when_idle() registers them.
    // Plugin pages stay out: PluginPages destroys them at runtime.
    std::vector<LazyBase*> m_lazy_pages;
    // The latest EVT_LOAD_PRINTER_URL, applied when the web Device view is built.
    wxString              m_printer_url;
    wxString              m_printer_api_key;
    bool                  m_printer_url_refresh_pending{false};
    void                  set_printer_url(wxString url, wxString apikey);
    // Serves the device page of the Snapmaker printers that have one. Started when the first of them is selected.
    std::unique_ptr<SnapmakerGateway> m_snapmaker_gateway;
    // The address of that page, empty while the gateway is starting.
    wxString              snapmaker_device_page();
    // Whether the Device tab is to show that page for the selected printer.
    static bool           wants_snapmaker_device_page();
    // Asks once per session whether to download the program behind the page, and does.
    void                  offer_snapmaker_device_page();
    bool                  m_snapmaker_device_page_offered{false};
    void                  refresh_printer_url();

    wxString    m_qs_last_input_file = wxEmptyString;
    wxString    m_qs_last_output_file = wxEmptyString;
    wxString    m_last_config = wxEmptyString;

    wxMenuBar*  m_menubar{ nullptr };
    //wxMenu* publishMenu{ nullptr };
    wxMenu *    m_calib_menu{nullptr};
    // A pending idle refresh of the Calibration menu, coalesced across registry changes.
    void        schedule_calibration_menu_refresh();
    void        retire_removed_calibration_dialogs();
    bool        m_calibration_menu_refresh_pending{false};
    bool        m_calibration_closing{false};
    bool        enable_multi_machine{ false };

#if 0
    wxMenuItem* m_menu_item_repeat { nullptr }; // doesn't used now
#endif
    wxMenuItem* m_menu_item_reslice_now { nullptr };
    wxSizer*    m_main_sizer{ nullptr };

    wxString    m_last_selected_tab;

    std::string     get_base_name(const wxString &full_name, const char *extension = nullptr) const;
    std::string     get_dir_name(const wxString &full_name) const;

    void on_presets_changed(SimpleEvent&);
    void on_value_changed(wxCommandEvent&);

    bool can_start_new_project() const;
    bool can_open_project() const;
    bool can_add_models() const;
    bool can_export_model() const;
    bool can_export_toolpaths() const;
    bool can_export_supports() const;
    bool can_export_gcode() const;
    bool can_export_all_gcode() const;
    bool can_print_3mf() const;
    bool can_send_gcode() const;
    //bool can_export_gcode_sd() const;
    //bool can_eject() const;
    bool can_slice() const;
    bool can_change_view() const;
    bool can_select() const;
    bool can_deselect() const;
    bool can_clone() const;
    bool can_delete() const;
    bool can_delete_all() const;
    bool can_reslice() const;
    DiffPresetDialog* make_diff_dialog();

    // BBS
    wxBoxSizer* create_side_tools();

    // MenuBar items changeable in respect to printer technology
    enum MenuItems
    {                   //   FFF                  SLA
        miExport = 0,   // Export G-code        Export
        miSend,         // Send G-code          Send to print
        miMaterialTab,  // Filament Settings    Material Settings
        miPrinterTab,   // Different bitmap for Printer Settings
    };

    // vector of a MenuBar items changeable in respect to printer technology
    std::vector<wxMenuItem*> m_changeable_menu_items;

    // Menu items whose label shows a key binding; update_shortcut_labels() rewrites them.
    struct ShortcutMenuItem
    {
        wxMenuItem* item;
        Shortcut    shortcut;
        wxString    label;
        bool        accelerator;   // false keeps the binding display-only on macOS, where the menu bar's accelerators are live
    };
    std::vector<ShortcutMenuItem> m_shortcut_menu_items;
    // Menu bar items whose label shows a fixed key as text after sep, and their label without it.
    std::vector<std::pair<const wxMenuItem*, wxString>> m_key_text_items;

    wxString shortcut_label(const wxString& label, Shortcut shortcut, bool accelerator);
    template<typename... Args>
    wxMenuItem* append_shortcut_item(wxMenu* menu, Shortcut shortcut, bool accelerator, const wxString& label, Args&&... args)
    {
        wxMenuItem* item = append_menu_item(menu, wxID_ANY, shortcut_label(label, shortcut, accelerator), std::forward<Args>(args)...);
        m_shortcut_menu_items.push_back({ item, shortcut, label, accelerator });
        return item;
    }
    // A check item showing the shortcut's key: display-only on macOS, a live accelerator elsewhere.
    wxMenuItem* append_shortcut_check_item(wxMenu* menu, Shortcut shortcut, const wxString& label, const wxString& description,
                                           std::function<void(wxCommandEvent&)> cb, std::function<bool()> enable,
                                           std::function<bool()> check)
    {
        wxMenuItem* item = append_menu_check_item(menu, wxID_ANY, shortcut_label(label, shortcut, false), description, std::move(cb), this,
                                                  std::move(enable), std::move(check), this);
        m_shortcut_menu_items.push_back({ item, shortcut, label, false });
        return item;
    }
    // Runs the Global shortcut bound to chord; false when the focused control should see the key as well.
    bool handle_global_shortcut(const KeyChord& chord);
    // Runs a canvas edit shortcut (cut, copy, paste, delete) pressed while the canvas lacks the focus.
    bool handle_canvas_edit_shortcut(const KeyChord& chord, bool repeat);
    // Sends a Save or Edit menu action to the code editor that has the focus; false when none has it.
    bool forward_to_editor(const char* action);
    // Cut ('x'), copy ('c') or paste ('v') in the code editor that has the focus; false when none has it.
    bool editor_clipboard(char command);
    void bind_code_editor_menu_rule();
    void add_common_view_menu_items(wxMenu* view_menu, std::function<bool(void)> can_change_view);
    wxMenu* generate_help_menu();

    struct FileHistory : wxFileHistory
    {
        FileHistory(int max) : wxFileHistory(max) {}
        std::wstring GetThumbnailUrl(int index) const;
        bool        GetPublished(int index) const;

        virtual void AddFileToHistory(const wxString &file);
        virtual void RemoveFileFromHistory(size_t i);
        size_t FindFileInHistory(const wxString &file);

        void LoadThumbnails();

        void SetMaxFiles(int max);
    private:
        std::deque<std::string> m_thumbnails;
        std::deque<bool>        m_published_files; // parallel to m_thumbnails: is it a published 3mf?
        bool m_load_called = false;
    };

    FileHistory m_recent_projects;

    enum class ESettingsLayout
    {
        //BBS GUI refactor: remove unused layout
        Unknown,
        Old,
        //New,
        //Dlg,
        GCodeViewer
    };

    ESettingsLayout m_layout{ ESettingsLayout::Unknown };

    enum SliceSelectType
    {
        eSliceAll = 0,
        eSlicePlate = 1,
    };

    //jump to editor under preview only mode
    bool preview_only_to_editor = false;

protected:
    virtual void on_dpi_changed(const wxRect &suggested_rect) override;
    virtual void on_sys_color_changed() override;

#ifdef __WXMSW__
    WXLRESULT MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

public:
    MainFrame();
    ~MainFrame();
#ifdef __APPLE__
    bool get_mac_full_screen() { return m_mac_fullscreen; }
#endif

    //BBS: add slice&&print status update logic
    enum SlicePrintEventType
    {
        eEventObjectUpdate = 0,
        eEventPlateUpdate = 1,
        eEventParamUpdate = 2,
        eEventSliceUpdate = 3,
        eEventPrintUpdate = 4
    };

    // BBS GUI refactor
    enum PrintSelectType {
        ePrintAll            = 0,
        ePrintPlate          = 1,
        eExportSlicedFile    = 2,
        eExportGcode         = 3,
        eSendGcode           = 4,
        eSendToPrinter       = 5,
        eSendToPrinterAll    = 6,
        eUploadGcode         = 7,
        eExportAllSlicedFile = 8,
        ePrintMultiMachine   = 9
    };

    void update_layout();

	// Called when closing the application and when switching the application language.
	void 		shutdown();

    Plater*     plater() { return m_plater; }

    // BBS
    BBLTopbar* topbar() { return m_topbar; }

    // for cali to update tab when save new preset
    void update_filament_tab_ui();

    void        update_title();
    void        set_max_recent_count(int max);

    void        show_publish_button(bool show);

	void        update_title_colour_after_set_title();
    void        show_option(bool show);
    // The tab bar's REC pill, shown while a recording runs.
    void        show_recording_indicator(bool show);
    void        init_tabpanel();
    void        create_preset_tabs();
    //BBS: GUI refactor
    void        add_created_tab(Tab* panel, const std::string& bmp_name = "");
    bool        is_active_and_shown_tab(wxPanel* panel);

    // Register Win32 RawInput callbacks (3DConnexion) and removable media insert / remove callbacks.
    // Called from wxEVT_ACTIVATE, as wxEVT_CREATE was not reliable (bug in wxWidgets?).
    void        register_win32_callbacks();
    void        init_menubar_as_editor();
    void        init_menubar_as_gcodeviewer();
    void        update_menubar();
    // Open item in menu by menu and item name (in actual language)
    void        open_menubar_item(const wxString& menu_name,const wxString& item_name);
#ifdef _WIN32
    void        show_tabs_menu(bool show);
#endif
    //BBS
    void        show_log_window();

    void        update_ui_from_settings();
    //BBS
    void        show_sync_dialog();
    void        update_side_preset_ui();
    void        on_select_default_preset(SimpleEvent& evt);

    bool        is_loaded() const { return m_loaded; }
    bool        is_last_input_file() const  { return !m_qs_last_input_file.IsEmpty(); }
    //BBS GUI refactor: remove unused layout new/dlg
    //bool        is_dlg_layout() const { return m_layout == ESettingsLayout::Dlg; }

    void        reslice_now();
    void        export_config();
    // Shows the Action Replay window, creating it the first time and raising the open one after.
    void        show_action_replay();
    // The code editor window (the Run Script panel, Action Replay) that has the focus, or nullptr.
    CodeEditorWindow* focused_code_editor() const;
    // Query user for the config file and open it.
    void        load_config_file();
    // Import preset files (.json, .zip, .orca_printer, .orca_filament, .orca_bundle) as the Import Configs
    // dialog does, then refresh the presets. `confirm` answers for each preset that exists already
    // (0 no, 1 yes, 2 no to all, 3 yes to all). Returns the files imported.
    std::vector<std::string> import_configs(std::vector<std::string> files, std::function<int(const std::string &)> confirm);
    // Open a config file. Return true if loaded.
    bool        load_config_file(const std::string &path);

    //BBS: export current config bundle as BBL default reference
    //void        export_current_configbundle();
    //BBS: export all the system preset configs to seperate files
    //void        export_system_configs();
    //void        export_configbundle(bool export_physical_printers = false);
    //void        load_configbundle(wxString file = wxEmptyString);
    void        load_config(const DynamicPrintConfig& config);
    //BBS: jump to monitor
    void        jump_to_monitor(std::string dev_id = "");
    void        jump_to_multipage();
    //BBS: hint when jump to 3Deditor under preview only mode
    bool        preview_only_hint();
    // Select tab in m_tabpanel
    // When tab == -1, will be selected last selected tab
    //BBS: GUI refactor
    void        select_tab(wxPanel* panel);
    void        select_tab(const wxString& id = wxString());
    void        request_select_tab(const wxString& id);
    // post_init() needs the plater's canvas on screen to initialize OpenGL; this pass does not
    // build the settings page.
    void        select_prepare_for_gl_init();
    // Builds the lazy tab pages while the user is idle; post_init() calls it once.
    void        prebuild_pages_when_idle();
    bool        prebuild_pending() const { return m_idle.pending(); }
    bool        Show(bool show = true) override;
    void        select_view(const std::string& direction);
    void        update_shortcut_labels();
    // A menu item's label without the key shown after it, the name automation gives the item. GetItemLabelText()
    // drops a key that follows "\t"; on macOS a key the menu bar must not take follows sep instead (shortcut_label()),
    // which it keeps, so for MainFrame's own items that label is the one the item was made with.
    wxString    menu_item_label(const wxMenuItem& item) const;
    // Propagate changed configuration from the Tab to the Plater and save changes to the AppConfig
    void        on_config_changed(DynamicPrintConfig* cfg) const ;
    void        set_print_button_to_default(PrintSelectType select_type);
    // Orca: the print/export actions the current printer offers, in the order the dropdown lists them.
    // The dropdown is built from this, and a remembered action is only restored if it appears here.
    std::vector<PrintSelectType> available_print_actions() const;
    // Orca: apply an action picked from the print dropdown to the print button
    void        select_print_action(PrintSelectType select_type);
    // Orca: remember the user's preferred print/export action across sessions (see "remember_print_action" preference)
    void        remember_print_select(PrintSelectType select_type);
    bool        get_remembered_print_select(PrintSelectType& out) const;

    bool can_save() const;
    bool can_save_as() const;
    //BBS
    bool can_upload() const;
    void save_project();
    bool save_project_as(const wxString& filename = wxString());
    // Open the Publish dialog and export the selected settings as a published 3MF. With `selection`
    // the file is written from those settings instead, and `path` writes it without the save dialog.
    // Returns the path written, empty when nothing was, and `error` says why when the write failed.
    std::string publish_project(const Slic3r::PublishedSelection* selection = nullptr, const std::string* path = nullptr,
                                std::string* error = nullptr);

    void        add_to_recent_projects(const wxString& filename);
    void        get_recent_projects(boost::property_tree::wptree &tree, int images);
    void        open_recent_project(size_t file_id, wxString const & filename);
    void        remove_recent_project(size_t file_id, wxString const &filename);

    void        technology_changed();

    // Opens a calibration wizard for `calibration_id`. Single source of truth for the wizard lifecycle:
    // the Calibration menu handlers and the Speed Dial native commands both call this. Cached wizards
    // reuse their dialog from m_calibration_dialogs; cornering and input shaping create and destroy a
    // fresh dialog each time. Call while the Prepare (3D) panel is shown (menu items are gated on
    // is_view3D_shown; the speed dial ensures it first). Returns whether the wizard or page opened.
    bool        run_calibration(const std::string& calibration_id);
    // Rebuilds the Calibration menu after the registry gains or loses an entry.
    void        refresh_calibration_menu();

    //BBS
    void        load_url(wxString url);
    void        load_printer_url(wxString url, wxString apikey = "");
    void        load_printer_url();
    bool        is_printer_view() const;
    void        refresh_plugin_tips();
    void RunScript(wxString js);

    //SoftFever
    void show_device(bool should_use_native);
    void fit_tab_labels(); // ORCA
    bool update_filament_group_btn(bool allowed); // ORCA: shows the button on printers that use filament grouping; true if it changed
    // True while either of the two tabs backed by m_plater is selected.
    bool is_prepare_or_preview_tab() const;
    PluginPages& plugin_pages() { return *m_plugin_pages; }

    // Modeless and owned by this frame; the weak ref clears when it is destroyed.
    wxWeakRef<wxDialog> m_action_replay;

    // Key by registration identity, not ID: an ID may be removed and registered again. Shared slots
    // stay valid while an open_ui call runs a nested event loop.
    std::map<std::weak_ptr<const CalibrationEntry>, std::shared_ptr<wxWeakRef<wxDialog>>,
             std::owner_less<std::weak_ptr<const CalibrationEntry>>> m_calibration_dialogs;
    // Keeps the Calibration menus in step with runtime registry changes; the subscription unsubscribes
    // when this frame is destroyed.
    CalibrationSubscription m_calibration_subscription;

    // BBS. Replace title bar and menu bar with top bar.
    BBLTopbar*            m_topbar{ nullptr };
    PrintHostQueueDialog* printhost_queue_dlg() { return m_printhost_queue_dlg; }
    Plater*               m_plater { nullptr };
    // Lazy pages, created once and kept for the frame's life; their panels are reached
    // through LazyInstance's statics, and show_device() only moves pages in and out of the book.
#ifdef SLIC3R_CAD
    LazyPage<DesignPanel>* m_design_page { nullptr };
    // The Design panel when its tab is the one on screen, else null. Edit > Undo/Redo act on
    // the tab that is shown: its own history when that is Design, the plater's otherwise.
    DesignPanel*           shown_design_panel() const;
#endif
    // The top bar's Undo/Redo, for a tab that keeps its own history (Design).
    void set_undo_redo_enabled(bool undo, bool redo);
    //BBS: GUI refactor
    LazyPage<MonitorPanel>* m_monitor_page{ nullptr };

    //AuxiliaryPanel*       m_auxiliary{ nullptr };
    LazyPage<MultiMachinePage>* m_multi_machine_page{ nullptr };
    LazyPage<ProjectPanel>* m_project_page{ nullptr };

    LazyPage<CalibrationPanel>* m_calibration_page{ nullptr };
    LazyPage<WebViewPanel>* m_home_page { nullptr };
    LazyPage<PrinterWebView>* m_printer_view_page{nullptr};
    std::unique_ptr<PluginPages> m_plugin_pages;
    wxLogWindow*          m_log_window { nullptr };
    // BBS
    //wxBookCtrlBase*       m_tabpanel { nullptr };
    Notebook*             m_tabpanel{ nullptr };
    wxBoxSizer*           m_side_tools{ nullptr };
    ParamsPanel*          m_param_panel{ nullptr };
    ParamsDialog*         m_param_dialog{ nullptr };
    //BBS
    SettingsDialog        m_settings_dialog;
    // The Compare presets dialog, built on first use or at idle through its holder.
    std::unique_ptr<Lazy<DiffPresetDialog>> m_diff_dialog;
    wxWindow*             m_plater_page{ nullptr };
    PrintHostQueueDialog* m_printhost_queue_dlg;

    
    mutable int m_print_select{ ePrintAll };
    mutable int m_slice_select{ eSliceAll };
    // Button* m_publish_btn{ nullptr };
    SideButton* m_slice_btn{ nullptr };
    SideButton* m_slice_option_btn{ nullptr };
    SideButton* m_print_btn{ nullptr };
    SideButton* m_print_option_btn{ nullptr };
    RecordingIndicator* m_recording{ nullptr };

    SidePopup*  m_slice_option_pop_up{ nullptr };

    FilamentGroupPopup* m_filament_group_popup{ nullptr };
    Button*             m_filament_group_btn{ nullptr }; // ORCA: opens m_filament_group_popup
    mutable bool          m_slice_enable{ true };
    mutable bool          m_print_enable{ true };
    bool get_enable_slice_status();
    bool get_enable_print_status();
    // Whether the Print button would be enabled for `action`: get_enable_print_status()'s rule, which it asks for the
    // button's selected action. The print commands ask it for the action they stand for.
    bool print_action_enabled(PrintSelectType action);
    //BBS
    void update_side_button_style();
    void update_slice_print_status(SlicePrintEventType event, bool can_slice = true, bool can_print = true);

#ifdef __APPLE__
    std::unique_ptr<wxTaskBarIcon> m_taskbar_icon;
#endif // __APPLE__

#ifdef _WIN32
    void*				m_hDeviceNotify { nullptr };
    uint32_t  			m_ulSHChangeNotifyRegister { 0 };
	static constexpr int WM_USER_MEDIACHANGED { 0x7FFF }; // WM_USER from 0x0400 to 0x7FFF, picking the last one to not interfere with wxWidgets allocation
#endif // _WIN32

#ifdef __WXGTK__
    friend class ResizeEdgePanel;
    ResizeEdgePanel* m_edge_bottom{nullptr};
    ResizeEdgePanel* m_edge_left{nullptr};
    ResizeEdgePanel* m_edge_right{nullptr};
    void update_edge_panels();
#endif // __WXGTK__
};

wxDECLARE_EVENT(EVT_HTTP_ERROR, wxCommandEvent);
wxDECLARE_EVENT(EVT_USER_LOGIN, wxCommandEvent);
wxDECLARE_EVENT(EVT_USER_LOGIN_HANDLE, wxCommandEvent);
wxDECLARE_EVENT(EVT_CHECK_PRIVACY_VER, wxCommandEvent);
wxDECLARE_EVENT(EVT_CHECK_PRIVACY_SHOW, wxCommandEvent);
wxDECLARE_EVENT(EVT_SHOW_IP_DIALOG, wxCommandEvent);
wxDECLARE_EVENT(EVT_UPDATE_MACHINE_LIST, wxCommandEvent);
wxDECLARE_EVENT(EVT_UPDATE_PRESET_CB, SimpleEvent);



} // GUI
} //Slic3r

#endif // slic3r_MainFrame_hpp_
