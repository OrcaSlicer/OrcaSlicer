#include "TabletPaintDialog.hpp"
#include "MainFrame.hpp"
#include "ModelLibraryPanel.hpp"
#include "ToolbarCustomizeDialog.hpp"
#include "slic3r/plugin/host/PluginPages.hpp"

#include <wx/event.h>
#include "slic3r/GUI/Event.hpp"
#include <wx/gdicmn.h>
#include <wx/dcclient.h>
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include <wx/filehistory.h>
#include "slic3r/GUI/BBLTopbar.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include <boost/lexical_cast.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <optional>
#include "slic3r/GUI/GLToolbar.hpp"
#include "libslic3r/Preset.hpp"
#include <functional>
#include <iterator>
#include <memory>
#include <set>
#include <wx/busycursor.h>
#include <cstddef>
#include "slic3r/GUI/Project.hpp"
#include <wx/bookctrl.h>
#include "slic3r/GUI/LazyPage.hpp"
#include "PrinterScanDialog.hpp"
#include "slic3r/GUI/Monitor.hpp"
#include "slic3r/GUI/PrinterWebView.hpp"
#include "slic3r/GUI/MultiMachinePage.hpp"
#include "slic3r/GUI/CalibrationPanel.hpp"
#include "slic3r/GUI/ReleaseNote.hpp"
#include "slic3r/GUI/GUI.hpp"
#include <vector>
#include "libslic3r/PublishSettings.hpp"
#include "libslic3r/Config.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <wx/colour.h>
#include "slic3r/GUI/FilamentGroupPopup.hpp"
#include "slic3r/GUI/Widgets/SideMenuPopup.hpp"
#include <utility>
#include "libslic3r/libslic3r.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <wx/dirdlg.h>
#include <exception>
#include <wx/filedlg.h>
#include "slic3r/GUI/Lazy.hpp"
#include <wx/filefn.h>
#include <string>
#include <sstream>
#include <wx/base64.h>
#include <ctime>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include "slic3r/GUI/calib_dlg.hpp"
#include "slic3r/GUI/ParamsPanel.hpp"
#include "slic3r/GUI/UnsavedChangesDialog.hpp"
#include "slic3r/GUI/Widgets/SideButton.hpp"
#include <wx/panel.h>
#include <wx/settings.h>
#include <wx/textentry.h>
#include <wx/spinctrl.h>
#include <wx/notebook.h>
#include <wx/listbook.h>
#include <wx/simplebook.h>
#include <wx/icon.h>
#include <wx/sizer.h>
#include <wx/menu.h>
#include <wx/control.h>
#include <wx/weakref.h>
#include <wx/timer.h>
#include <wx/string.h>
#include <wx/progdlg.h>
#include <wx/tooltip.h>
#include <wx/glcanvas.h>
#include <wx/filename.h>
#include <wx/debug.h>
#include <wx/toplevel.h>
#include <wx/utils.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <boost/property_tree/ptree.hpp>
#include <wx/webview.h>

#include "libslic3r/Print.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/PresetBundle.hpp"

#include "Tab.hpp"
#include "ProgressStatusBar.hpp"
#include "3DScene.hpp"
#include "ParamsDialog.hpp"
#include "PrintHostDialogs.hpp"
#include "ProductionPanel.hpp"
#include "RecordingIndicator.hpp"
#include "ActionReplayDialog.hpp"
#include "AgentActivityPanel.hpp"
#include "RunScriptPanel.hpp"
#include "CodeEditorWindow.hpp"
#include "NativeCommands.hpp"
#include "libslic3r_version.h"
#include "wxExtensions.hpp"
#include "GUI_ObjectList.hpp"
#include "Mouse3DController.hpp"
//#include "RemovableDriveManager.hpp"
#include "InstanceCheck.hpp"
#include "I18N.hpp"
#include "format.hpp"
#include "GLCanvas3D.hpp"
#include "Plater.hpp"
#ifdef SLIC3R_CAD
#include "slic3r/GUI/CAD/DesignPanel.hpp"
#endif
#include "WebViewDialog.hpp"
#include "../Utils/Process.hpp"
// BBS
#include "PartPlate.hpp"
#include "Preferences.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/ProgressDialog.hpp"
#include "Widgets/StaticBox.hpp"
#include "BindDialog.hpp"
#include "../Utils/MacDarkMode.hpp"
#include "../Utils/NetworkAgentFactory.hpp"
#include "../Utils/PresetUpdater.hpp"
#include "../Utils/PrintHost.hpp"

#include "GUI_App.hpp"
#include "Mcp/AutomationRuntime.hpp"
#include "ImGuiWrapper.hpp"
#include "OpenGLManager.hpp"
#include "Shortcuts.hpp"
#include "UnsavedChangesDialog.hpp"
#include "PublishSettingsDialog.hpp"
#include "MsgDialog.hpp"
#include "Notebook.hpp"
#include "GUI_Factories.hpp"
#include "NotificationManager.hpp"
#include "MarkdownTip.hpp"
#include "NetworkTestDialog.hpp"
#include "SceneBenchmark.hpp"
#include "ConfigWizard.hpp"
#include "Widgets/WebView.hpp"
#include "DailyTips.hpp"
#include "FilamentMapDialog.hpp"

#include "DeviceCore/DevManager.h"

#ifdef _WIN32
#include <dbt.h>
#include <shlobj.h>
#include <shellapi.h>
#endif // _WIN32

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif // __WXGTK__
#include <slic3r/GUI/CreatePresetsDialog.hpp>
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Model.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/IdleScheduler.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"
#include "slic3r/GUI/KeyChord.hpp"
#include "slic3r/GUI/ParamsPanel.hpp"
#include "slic3r/GUI/Tabbook.hpp"
#include "slic3r/GUI/Widgets/SideButton.hpp"
#include "slic3r/plugin/host/PluginPages.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include <wx/defs.h>
#include <cassert>
#include <wx/display.h>
#include <wx/window.h>
#include <wx/wupdlock.h>


using json = nlohmann::json;

namespace Slic3r {
namespace GUI {

wxDEFINE_EVENT(EVT_SELECT_TAB, wxCommandEvent);
wxDEFINE_EVENT(EVT_HTTP_ERROR, wxCommandEvent);
wxDEFINE_EVENT(EVT_USER_LOGIN, wxCommandEvent);
wxDEFINE_EVENT(EVT_USER_LOGIN_HANDLE, wxCommandEvent);
wxDEFINE_EVENT(EVT_CHECK_PRIVACY_VER, wxCommandEvent);
wxDEFINE_EVENT(EVT_CHECK_PRIVACY_SHOW, wxCommandEvent);
wxDEFINE_EVENT(EVT_SHOW_IP_DIALOG, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPDATE_MACHINE_LIST, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPDATE_PRESET_CB, SimpleEvent);



// BBS: backup
wxDEFINE_EVENT(EVT_BACKUP_POST, wxCommandEvent);
wxDEFINE_EVENT(EVT_LOAD_URL, wxCommandEvent);
wxDEFINE_EVENT(EVT_LOAD_PRINTER_URL, LoadPrinterViewEvent);

enum class ERescaleTarget
{
    Mainframe,
    SettingsDialog
};

namespace {

bool focus_is_text_field(wxWindow* focus)
{
    if (dynamic_cast<wxTextEntryBase*>(focus) || dynamic_cast<wxWebView*>(focus))
        return true; // a web page can have its own text fields
    if (dynamic_cast<wxSpinCtrl*>(focus) || dynamic_cast<wxSpinCtrlDouble*>(focus))
        return true; // the native Windows spin control is not a wxTextEntry
    return false;
}

// Only a scene canvas draws ImGui, and a hidden one can keep the wx focus after a tab switch.
const ImGuiWrapper* focused_canvas_imgui(wxWindow* focus)
{
    if (!OpenGLManager::is_scene_canvas(focus) || !focus->IsShownOnScreen())
        return nullptr;
    return wxGetApp().imgui();
}

// Space opens the speed dial, but it is the activation key for buttons, checkboxes and other
// controls, so only take Space when the focused window has no keyboard-activation meaning of its
// own. Canvases (GLCanvas3D) and panels are not controls and fall through to "open"; the Notebook
// itself does too, so Space still opens the dial on any page.
bool focus_keeps_space(wxWindow* focus)
{
    if (!focus)
        return false;
    if (dynamic_cast<::Button*>(focus))
        return true; // custom button: Space clicks it (it is a wxWindow, not a wxControl)
    if (dynamic_cast<StaticBox*>(focus))
        return true; // custom composites (ComboBox, SpinInput, ...) activate with Space and are wxWindow
    if (dynamic_cast<wxControl*>(focus) && !dynamic_cast<Notebook*>(focus))
        return true; // stock button/checkbox/choice/list/etc. keep Space
    return false;
}

bool focus_keeps_select_all(wxWindow* focus)
{
    for (auto* window = focus; window; window = window->GetParent())
        if (dynamic_cast<wxTextEntryBase*>(window) || dynamic_cast<wxWebView*>(window))
            return true;
    return false;
}

} // namespace

#ifdef __WXGTK__
// A thin transparent panel placed at a window edge to handle resize.
// Works regardless of underlying content (GLCanvas3D, wxWebView, etc.)
// because these panels are Raise()'d above all siblings, so their GDK
// windows receive pointer events even over WebKit2GTK or GL surfaces.
class ResizeEdgePanel : public wxPanel
{
public:
    enum Edge { Bottom, Left, Right };

    static constexpr int BORDER_PX = 5;

    ResizeEdgePanel(MainFrame* frame, Edge edge)
        : wxPanel(frame, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                  wxBORDER_NONE)
        , m_frame(frame)
        , m_edge(edge)
    {
        SetBackgroundStyle(wxBG_STYLE_TRANSPARENT);
        Bind(wxEVT_MOTION,       &ResizeEdgePanel::OnCursorUpdate, this);
        Bind(wxEVT_ENTER_WINDOW, &ResizeEdgePanel::OnCursorUpdate, this);
        Bind(wxEVT_LEFT_DOWN,    &ResizeEdgePanel::OnLeftDown,     this);
        Bind(wxEVT_LEAVE_WINDOW, &ResizeEdgePanel::OnLeave,        this);
        Bind(wxEVT_PAINT,        &ResizeEdgePanel::OnPaint,        this);
    }

private:
    void OnPaint(wxPaintEvent&)
    {
        wxPaintDC dc(this);
        // Transparent — draw nothing
    }

    GdkWindowEdge get_gdk_edge(const wxPoint& pos) const
    {
        wxSize size = GetSize();
        switch (m_edge) {
        case Bottom:
            if (pos.x < BORDER_PX)           return GDK_WINDOW_EDGE_SOUTH_WEST;
            if (pos.x > size.x - BORDER_PX)  return GDK_WINDOW_EDGE_SOUTH_EAST;
            return GDK_WINDOW_EDGE_SOUTH;
        case Left:
            if (pos.y < BORDER_PX)            return GDK_WINDOW_EDGE_NORTH_WEST;
            if (pos.y > size.y - BORDER_PX)   return GDK_WINDOW_EDGE_SOUTH_WEST;
            return GDK_WINDOW_EDGE_WEST;
        case Right:
            if (pos.y < BORDER_PX)            return GDK_WINDOW_EDGE_NORTH_EAST;
            if (pos.y > size.y - BORDER_PX)   return GDK_WINDOW_EDGE_SOUTH_EAST;
            return GDK_WINDOW_EDGE_EAST;
        }
        return GDK_WINDOW_EDGE_SOUTH;
    }

    void OnCursorUpdate(wxMouseEvent& evt)
    {
        GdkWindowEdge edge = get_gdk_edge(evt.GetPosition());
        const char* name;
        switch (edge) {
        case GDK_WINDOW_EDGE_NORTH:       name = "n-resize";  break;
        case GDK_WINDOW_EDGE_SOUTH:       name = "s-resize";  break;
        case GDK_WINDOW_EDGE_WEST:        name = "w-resize";  break;
        case GDK_WINDOW_EDGE_EAST:        name = "e-resize";  break;
        case GDK_WINDOW_EDGE_NORTH_WEST:  name = "nw-resize"; break;
        case GDK_WINDOW_EDGE_NORTH_EAST:  name = "ne-resize"; break;
        case GDK_WINDOW_EDGE_SOUTH_WEST:  name = "sw-resize"; break;
        case GDK_WINDOW_EDGE_SOUTH_EAST:  name = "se-resize"; break;
        default:                          name = "s-resize";  break;
        }
        if (name == m_last_cursor_name) return;
        m_last_cursor_name = name;

        GdkDisplay* display = gtk_widget_get_display(m_widget);
        GdkCursor*  cursor  = gdk_cursor_new_from_name(display, name);
        if (cursor) {
            gdk_window_set_cursor(gtk_widget_get_window(m_widget), cursor);
            g_object_unref(cursor);
        }
    }

    void OnLeave(wxMouseEvent&)
    {
        m_last_cursor_name = nullptr;
        gdk_window_set_cursor(gtk_widget_get_window(m_widget), nullptr);
    }

    void OnLeftDown(wxMouseEvent& evt)
    {
        if (m_frame->IsMaximized() || m_frame->IsFullScreen())
            return;

        GdkWindowEdge edge = get_gdk_edge(evt.GetPosition());
        wxPoint mouse = ClientToScreen(evt.GetPosition());

        gtk_window_begin_resize_drag(
            GTK_WINDOW(m_frame->m_widget),
            edge,
            1,  // left button
            mouse.x, mouse.y,
            gtk_get_current_event_time());
    }

    MainFrame*    m_frame;
    Edge          m_edge;
    const char*   m_last_cursor_name{nullptr};
};
#endif // __WXGTK__

#ifdef __APPLE__
class OrcaSlicerTaskBarIcon : public wxTaskBarIcon
{
public:
    OrcaSlicerTaskBarIcon(wxTaskBarIconType iconType = wxTBI_DEFAULT_TYPE) : wxTaskBarIcon(iconType) {}
    wxMenu *CreatePopupMenu() override {
        wxMenu *menu = new wxMenu;
        if (wxGetApp().app_config->get("single_instance") == "false") {
            // Only allow opening a new PrusaSlicer instance on OSX if "single_instance" is disabled,
            // as starting new instances would interfere with the locking mechanism of "single_instance" support.
            append_menu_item(menu, wxID_ANY, _L("New Window"), _L("Open a new window"),
            [](wxCommandEvent&) { start_new_slicer(); }, "", nullptr);
        }
//        append_menu_item(menu, wxID_ANY, _L("G-code Viewer") + dots, _L("Open G-code Viewer"),
//            [](wxCommandEvent&) { start_new_gcodeviewer_open_file(); }, "", nullptr);
        return menu;
    }
};
/*class GCodeViewerTaskBarIcon : public wxTaskBarIcon
{
public:
    GCodeViewerTaskBarIcon(wxTaskBarIconType iconType = wxTBI_DEFAULT_TYPE) : wxTaskBarIcon(iconType) {}
    wxMenu *CreatePopupMenu() override {
        wxMenu *menu = new wxMenu;
        append_menu_item(menu, wxID_ANY, _L("Open PrusaSlicer"), _L("Open a new PrusaSlicer"),
            [](wxCommandEvent&) { start_new_slicer(nullptr, true); }, "", nullptr);
        //append_menu_item(menu, wxID_ANY, _L("G-code Viewer") + dots, _L("Open new G-code Viewer"),
        //    [](wxCommandEvent&) { start_new_gcodeviewer_open_file(); }, "", nullptr);
        return menu;
    }
};*/
#endif // __APPLE__

// Load the icon either from the exe, or from the ico file.
static wxIcon main_frame_icon(GUI_App::EAppMode app_mode)
{
#if _WIN32
    std::wstring path(size_t(MAX_PATH), wchar_t(0));
    int len = int(::GetModuleFileName(nullptr, path.data(), MAX_PATH));
    if (len > 0 && len < MAX_PATH) {
        path.erase(path.begin() + len, path.end());
        //BBS: remove GCodeViewer as seperate APP logic
        /*if (app_mode == GUI_App::EAppMode::GCodeViewer) {
            // Only in case the slicer was started with --gcodeviewer parameter try to load the icon from prusa-gcodeviewer.exe
            // Otherwise load it from the exe.
            for (const std::wstring_view exe_name : { std::wstring_view(L"prusa-slicer.exe"), std::wstring_view(L"prusa-slicer-console.exe") })
                if (boost::iends_with(path, exe_name)) {
                    path.erase(path.end() - exe_name.size(), path.end());
                    path += L"prusa-gcodeviewer.exe";
                    break;
                }
        }*/
    }
    return wxIcon(path, wxBITMAP_TYPE_ICO);
#else // _WIN32
    return wxIcon(Slic3r::var("Porca_128px.png"), wxBITMAP_TYPE_PNG);
#endif // _WIN32
}

// BBS
#ifndef __APPLE__
#define BORDERLESS_FRAME_STYLE (wxRESIZE_BORDER | wxMINIMIZE_BOX | wxMAXIMIZE_BOX | wxCLOSE_BOX)
#else
#define BORDERLESS_FRAME_STYLE (wxMINIMIZE_BOX | wxMAXIMIZE_BOX | wxCLOSE_BOX)
#endif


MainFrame::~MainFrame() = default;

MainFrame::MainFrame() :
DPIFrame(NULL, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, BORDERLESS_FRAME_STYLE, "mainframe")
    , m_plugin_pages(std::make_unique<PluginPages>())
    , m_printhost_queue_dlg(new PrintHostQueueDialog(this))
    // BBS
    , m_recent_projects(18)
    , m_settings_dialog(this)
    , m_idle([] { return wxGetApp().input_idle_ms(); })
    , m_diff_dialog(std::make_unique<Lazy<DiffPresetDialog>>("compare_presets", 100, [this] { return make_diff_dialog(); }))
{
#ifdef __WXOSX__
    set_miniaturizable(GetHandle());
#endif

#ifdef __WXGTK__
    m_gdkDecor = 0;

    m_edge_bottom = new ResizeEdgePanel(this, ResizeEdgePanel::Bottom);
    m_edge_left   = new ResizeEdgePanel(this, ResizeEdgePanel::Left);
    m_edge_right  = new ResizeEdgePanel(this, ResizeEdgePanel::Right);
#endif

#ifdef __WXMSW__
    if (HWND hWnd = GetHandle(); hWnd != nullptr) {
        LONG_PTR style = GetWindowLongPtr(hWnd, GWL_STYLE);
        if ((style & WS_CAPTION) != 0) {
            SetWindowLongPtr(hWnd, GWL_STYLE, style & ~WS_CAPTION);
            SetWindowPos(hWnd, nullptr, 0, 0, 0, 0,
                         SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        }
    }
#endif

    if (!wxGetApp().app_config->has("user_mode")) {
        wxGetApp().app_config->set("user_mode", "simple");
        wxGetApp().app_config->set_bool("developer_mode", false);
        wxGetApp().app_config->save();
    }

    wxGetApp().app_config->set_bool("internal_developer_mode", false);

    wxString max_recent_count_str = wxGetApp().app_config->get("max_recent_count");
    long max_recent_count = 18;
    if (max_recent_count_str.ToLong(&max_recent_count))
        set_max_recent_count((int)max_recent_count);

    //reset log level
    auto loglevel = wxGetApp().app_config->get("log_severity_level");
    Slic3r::set_logging_level(Slic3r::level_string_to_boost(loglevel));

    // BBS
    m_recent_projects.SetMenuPathStyle(wxFH_PATH_SHOW_ALWAYS);
    MarkdownTip::Recreate(this);

    // Fonts were created by the DPIFrame constructor for the monitor, on which the window opened.
    wxGetApp().update_fonts(this);

#ifndef __APPLE__
    m_topbar         = new BBLTopbar(this);
#else
    auto panel_topbar = new wxPanel(this, wxID_ANY);
    panel_topbar->SetBackgroundColour(wxColour(38, 46, 48));
    auto sizer_tobar = new wxBoxSizer(wxVERTICAL);
    panel_topbar->SetSizer(sizer_tobar);
    panel_topbar->Layout();
#endif

    //wxAuiToolBar* toolbar = new wxAuiToolBar();
/*
#ifndef __WXOSX__ // Don't call SetFont under OSX to avoid name cutting in ObjectList
    this->SetFont(this->normal_font());
#endif
    // Font is already set in DPIFrame constructor
*/

#ifdef __APPLE__
	m_reset_title_text_colour_timer = new wxTimer();
	m_reset_title_text_colour_timer->SetOwner(this);
	Bind(wxEVT_TIMER, [this](auto& e) {
		set_title_colour_after_set_title(GetHandle());
		m_reset_title_text_colour_timer->Stop();
	}, m_reset_title_text_colour_timer->GetId());
	this->Bind(wxEVT_FULLSCREEN, [this](wxFullScreenEvent& e) {
		set_tag_when_enter_full_screen(e.IsFullScreen());
		if (!e.IsFullScreen()) {
            if (m_reset_title_text_colour_timer) {
                m_reset_title_text_colour_timer->Stop();
                m_reset_title_text_colour_timer->Start(500);
            }
            m_mac_fullscreen = false;
        } else {
            m_mac_fullscreen = true;
        }
        auto int_event = new IntEvent(EVT_NOTICE_FULL_SCREEN_CHANGED, e.IsFullScreen() ? 1 : 0);
        wxQueueEvent(wxGetApp().plater(), int_event);
		e.Skip();
	});
#endif

#ifdef __APPLE__
    // Initialize the docker task bar icon.
    switch (wxGetApp().get_app_mode()) {
    default:
    case GUI_App::EAppMode::Editor:
        m_taskbar_icon = std::make_unique<OrcaSlicerTaskBarIcon>(wxTBI_DOCK);
        m_taskbar_icon->SetIcon(wxIcon(Slic3r::var("Porca.ico"), wxBITMAP_TYPE_ICO), "Porca");
        break;
    case GUI_App::EAppMode::GCodeViewer:
        break;
    }
#endif // __APPLE__

    // Load the icon either from the exe, or from the ico file.
    SetIcon(main_frame_icon(wxGetApp().get_app_mode()));

    // initialize tabpanel and menubar
    init_tabpanel();
    if (wxGetApp().is_gcode_viewer())
        init_menubar_as_gcodeviewer();
    else
        init_menubar_as_editor();

    // BBS
#if 0
    // This is needed on Windows to fake the CTRL+# of the window menu when using the numpad
    wxAcceleratorEntry entries[6];
    entries[0].Set(wxACCEL_CTRL, WXK_NUMPAD1, wxID_HIGHEST + 1);
    entries[1].Set(wxACCEL_CTRL, WXK_NUMPAD2, wxID_HIGHEST + 2);
    entries[2].Set(wxACCEL_CTRL, WXK_NUMPAD3, wxID_HIGHEST + 3);
    entries[3].Set(wxACCEL_CTRL, WXK_NUMPAD4, wxID_HIGHEST + 4);
    entries[4].Set(wxACCEL_CTRL, WXK_NUMPAD5, wxID_HIGHEST + 5);
    entries[5].Set(wxACCEL_CTRL, WXK_NUMPAD6, wxID_HIGHEST + 6);
    wxAcceleratorTable accel(6, entries);
    SetAcceleratorTable(accel);
#endif // _WIN32

    // BBS
    //wxAcceleratorEntry entries[13];
    //int index = 0;
    //entries[index++].Set(wxACCEL_CTRL, (int)'N', wxID_HIGHEST + wxID_NEW);
    //entries[index++].Set(wxACCEL_CTRL, (int)'O', wxID_HIGHEST + wxID_OPEN);
    //entries[index++].Set(wxACCEL_CTRL, (int)'S', wxID_HIGHEST + wxID_SAVE);
    //entries[index++].Set(wxACCEL_CTRL | wxACCEL_SHIFT, (int)'S', wxID_HIGHEST + wxID_SAVEAS);
    //entries[index++].Set(wxACCEL_CTRL, (int)'X', wxID_HIGHEST + wxID_CUT);
    ////entries[index++].Set(wxACCEL_CTRL, (int)'I', wxID_HIGHEST + wxID_ADD);
    //entries[index++].Set(wxACCEL_CTRL, (int)'A', wxID_HIGHEST + wxID_SELECTALL);
    //entries[index++].Set(wxACCEL_NORMAL, (int)27 /* escape */, wxID_HIGHEST + wxID_CANCEL);
    //entries[index++].Set(wxACCEL_CTRL, (int)'Z', wxID_HIGHEST + wxID_UNDO);
    //entries[index++].Set(wxACCEL_CTRL, (int)'Y', wxID_HIGHEST + wxID_REDO);
    //entries[index++].Set(wxACCEL_CTRL, (int)'C', wxID_HIGHEST + wxID_COPY);
    //entries[index++].Set(wxACCEL_CTRL, (int)'V', wxID_HIGHEST + wxID_PASTE);
    //entries[index++].Set(wxACCEL_CTRL, (int)'P', wxID_HIGHEST + wxID_PREFERENCES);
    //entries[index++].Set(wxACCEL_CTRL, (int)'I', wxID_HIGHEST + wxID_FILE6);
    //wxAcceleratorTable accel(sizeof(entries) / sizeof(entries[0]), entries);
    //SetAcceleratorTable(accel);

    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->new_project(); }, wxID_HIGHEST + wxID_NEW);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->load_project(); }, wxID_HIGHEST + wxID_OPEN);
    //// BBS: close save project
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { if (m_plater) m_plater->save_project(); }, wxID_HIGHEST + wxID_SAVE);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { if (m_plater) m_plater->save_project(true); }, wxID_HIGHEST + wxID_SAVEAS);
    ////Bind(wxEVT_MENU, [this](wxCommandEvent&) { if (m_plater) m_plater->add_model(); }, wxID_HIGHEST + wxID_ADD);
    ////Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->remove_selected(); }, wxID_HIGHEST + wxID_DELETE);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    //        if (!can_add_models())
    //            return;
    //        if (m_plater) {
    //            m_plater->add_model();
    //        }
    //    }, wxID_HIGHEST + wxID_FILE6);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->select_all(); }, wxID_HIGHEST + wxID_SELECTALL);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->deselect_all(); }, wxID_HIGHEST + wxID_CANCEL);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    //    if (m_plater->is_view3D_shown())
    //        m_plater->undo();
    //    }, wxID_HIGHEST + wxID_UNDO);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    //    if (m_plater->is_view3D_shown())
    //        m_plater->redo();
    //    }, wxID_HIGHEST + wxID_REDO);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->copy_selection_to_clipboard(); }, wxID_HIGHEST + wxID_COPY);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->paste_from_clipboard(); }, wxID_HIGHEST + wxID_PASTE);
    //Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_plater->cut_selection_to_clipboard(); }, wxID_HIGHEST + wxID_CUT);
    Bind(wxEVT_SIZE, [this](wxSizeEvent&) {
            BOOST_LOG_TRIVIAL(trace) << "mainframe: size changed, is maximized = " << this->IsMaximized();
#ifndef __APPLE__
            if (this->IsMaximized()) {
                m_topbar->SetWindowSize();
            } else {
                m_topbar->SetMaximizedSize();
            }
#endif
        Refresh();
        Layout();
#ifdef __WXGTK__
        update_edge_panels();
#endif
        wxQueueEvent(wxGetApp().plater(), new SimpleEvent(EVT_NOTICE_CHILDE_SIZE_CHANGED));

        fit_tab_labels(); // ORCA on resize
        // Restarts the idle build so a hidden Prepare page is laid out at the new size.
        if (m_prebuild_started)
            m_idle.start();
    });

    //BBS
    Bind(EVT_SELECT_TAB, [this](wxCommandEvent& evt) {
        m_tabpanel->SelectPageByName(evt.GetString());
    });


//    Bind(wxEVT_MENU,
//        [this](wxCommandEvent&)
//        {
//            PreferencesDialog dlg(this);
//            dlg.ShowModal();
//#if ENABLE_GCODE_LINES_ID_IN_H_SLIDER
//            if (dlg.seq_top_layer_only_changed() || dlg.seq_seq_top_gcode_indices_changed())
//#else
//            if (dlg.seq_top_layer_only_changed())
//#endif // ENABLE_GCODE_LINES_ID_IN_H_SLIDER
//                plater()->refresh_print();
//        }, wxID_HIGHEST + wxID_PREFERENCES);


    // set default tooltip timer in msec
    // SetAutoPop supposedly accepts long integers but some bug doesn't allow for larger values
    // (SetAutoPop is not available on GTK.)
    wxToolTip::SetAutoPop(32767);

    m_loaded = true;

    // initialize layout
    m_main_sizer = new wxBoxSizer(wxVERTICAL);
    wxSizer* sizer = new wxBoxSizer(wxVERTICAL);
#ifndef __APPLE__
     sizer->Add(m_topbar, 0, wxEXPAND);
#else
     sizer->Add(panel_topbar, 0, wxEXPAND);
#endif // __WINDOWS__


    sizer->Add(m_main_sizer, 1, wxEXPAND);
    SetSizerAndFit(sizer);
    // initialize layout from config
    update_layout();
    sizer->SetSizeHints(this);

    #ifdef __WXMSW__
    // SetMaximize causes the window to overlap the taskbar, due to the fact this window has wxMAXIMIZE_BOX off
    // https://forums.wxwidgets.org/viewtopic.php?t=50634
    // Fix it here
    this->Bind(wxEVT_MAXIMIZE, [this](auto &e) {
        wxDisplay display(this);
        auto      size = display.GetClientArea().GetSize();
        auto      pos  = display.GetClientArea().GetPosition();
        HWND      hWnd = GetHandle();
        RECT      borderThickness;
        SetRectEmpty(&borderThickness);
        AdjustWindowRectEx(&borderThickness, GetWindowLongPtr(hWnd, GWL_STYLE), FALSE, 0);
        const auto max_size = size + wxSize{-borderThickness.left + borderThickness.right, -borderThickness.top + borderThickness.bottom};
        const auto current_size = GetSize();
        SetSize({std::min(max_size.x, current_size.x), std::min(max_size.y, current_size.y)});
        Move(pos + wxPoint{borderThickness.left, borderThickness.top});
        e.Skip();
    });

#endif // __WXMSW__
 

    // BBS
    Fit();

    const wxSize min_size = wxGetApp().get_min_size(); //wxSize(76*wxGetApp().em_unit(), 49*wxGetApp().em_unit());

    SetMinSize(min_size/*wxSize(760, 490)*/);
    SetSize(wxSize(FromDIP(1200), FromDIP(800)));

    Layout();

    update_title();

    // declare events
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& event) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< ": mainframe received close_widow event";
        if (event.CanVeto() && m_plater->get_view3D_canvas3D()->get_gizmos_manager().is_in_editing_mode(true)) {
            // prevents to open the save dirty project dialog
            event.Veto();
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< "cancelled by gizmo in editing";
            return;
        }

        //BBS:
        //if (event.CanVeto() && !wxGetApp().check_and_save_current_preset_changes(_L("Application is closing"), _L("Closing Application while some presets are modified."))) {
        //    event.Veto();
        //    return;
        //}
        auto check = [](bool yes_or_no) {
            if (yes_or_no)
                return true;
            return wxGetApp().check_and_save_current_preset_changes(_L("Closing application"), _L("Closing Application while some presets are modified."));
        };

        // The Run Script panel's unsaved script is asked about before the project.
        if (RunScriptPanel* panel = wxGetApp().run_script_panel_if_built(); event.CanVeto() && panel != nullptr && !panel->confirm_close()) {
            event.Veto();
            return;
        }

        // BBS: close save project
        int result;
        if (event.CanVeto() && (m_project_tabs ? !m_project_tabs->confirm_quit() :
            ((result = m_plater->close_with_confirm(check)) == wxID_CANCEL))) {
            event.Veto();
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< "cancelled by close_with_confirm selection";
            return;
        }
        if (event.CanVeto() && !wxGetApp().check_print_host_queue()) {
            event.Veto();
            return;
        }

    #if 0 // BBS
        //if (m_plater != nullptr) {
        //    int saved_project = m_plater->save_project_if_dirty(_L("Closing Application. Current project is modified."));
        //    if (saved_project == wxID_CANCEL) {
        //        event.Veto();
        //        return;
        //    }
        //    // check unsaved changes only if project wasn't saved
        //    else if (plater()->is_project_dirty() && saved_project == wxID_NO && event.CanVeto() &&
        //             (plater()->is_presets_dirty() && !wxGetApp().check_and_save_current_preset_changes(_L("Application is closing"), _L("Closing Application while some presets are modified.")))) {
        //        event.Veto();
        //        return;
        //    }
        //}
    #endif

        MarkdownTip::ExitTip();
        // Prevent queued selection/UI refresh work from running as normal during reset.
        wxGetApp().set_closing(true);
        wxGetApp().start_exit_watchdog();
        // The preset sync threads use the plater, which is deleted with this window.
        if (PresetUpdater* updater = wxGetApp().get_preset_updater())
            updater->stop();

        if (!m_project_tabs) m_plater->reset();
        this->shutdown();
        // propagate event

        wxGetApp().remove_mall_system_dialog();
        event.Skip();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< ": mainframe finished process close_widow event";
    });

    //FIXME it seems this method is not called on application start-up, at least not on Windows. Why?
    // The same applies to wxEVT_CREATE, it is not being called on startup on Windows.
    Bind(wxEVT_ACTIVATE, [this](wxActivateEvent& event) {
        if (m_plater != nullptr && event.GetActive())
            m_plater->on_activate();
        if (event.GetActive())
            wxGetApp().request_subscriptions_fetch();
        event.Skip();
    });

// OSX specific issue:
// When we move application between Retina and non-Retina displays, The legend on a canvas doesn't redraw
// So, redraw explicitly canvas, when application is moved
//FIXME maybe this is useful for __WXGTK3__ as well?
#if __APPLE__
    Bind(wxEVT_MOVE, [](wxMoveEvent& event) {
        wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
        wxGetApp().plater()->get_current_canvas3D()->request_extra_frame();
        event.Skip();
    });
#endif

    update_ui_from_settings();    // FIXME (?)

    if (m_plater != nullptr) {
        // BBS
        update_slice_print_status(eEventSliceUpdate, true, true);

        // BBS: backup project
        if (wxGetApp().app_config->get("backup_switch") == "true") {
            std::string backup_interval;
            if (!wxGetApp().app_config->get("app", "backup_interval", backup_interval))
                backup_interval = "10";
            Slic3r::set_backup_interval(boost::lexical_cast<long>(backup_interval));
        } else {
            Slic3r::set_backup_interval(0);
        }
        Slic3r::set_backup_callback([this](int action) {
            if (action == 0) {
                wxPostEvent(this, wxCommandEvent(EVT_BACKUP_POST));
            }
            else if (action == 1) {
                if (m_project_tabs) {
                    m_project_tabs->checkpoint_async(m_plater);
                } else if (!m_plater->up_to_date(false, true)) {
                    m_plater->export_3mf(m_plater->model().get_backup_path() + "/.3mf", SaveStrategy::Backup);
                    m_plater->up_to_date(true, true);
                }
            }
         });
        m_backup_retry_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { run_backup_ui_tasks_when_idle(); }, m_backup_retry_timer.GetId());
        Bind(EVT_BACKUP_POST, [this](wxCommandEvent&) { run_backup_ui_tasks_when_idle(); });
;    }
    this->Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent &evt) {
#ifdef __APPLE__
        if (evt.CmdDown() && (evt.GetKeyCode() == 'H')) {
            //call parent_menu hide behavior
            return;}
        if (evt.CmdDown() && (!evt.ShiftDown()) && (evt.GetKeyCode() == 'M')) {
            this->Iconize();
            return;
        }
        if (evt.CmdDown() && evt.RawControlDown() && evt.GetKeyCode() == 'F') {
            EnableFullScreenView(true);
            if (IsFullScreen()) {
                ShowFullScreen(false);
            } else {
                ShowFullScreen(true);
            }
            return;}
#endif
        // A key in the Run Script panel goes to its page, past the global shortcuts, apart from the toggle's.
        if (focused_code_editor() != nullptr) {
            const KeyChord chord = KeyChord::from_event(evt);
            if (chord.valid() && chord == wxGetApp().shortcuts().binding(Shortcut::ToggleRunScript)) {
                wxGetApp().run_script_panel().toggle();
                return;
            }
            evt.Skip();
            return;
        }
        const KeyChord chord = KeyChord::from_event(evt);
        if (handle_global_shortcut(chord) || handle_canvas_edit_shortcut(chord, evt.IsAutoRepeat()))
            return;
        // Selecting in the sidebar or project overview must use the same gesture
        // as the viewport. Leave actual text selection to its focused editor.
        if (can_select() && !focus_keeps_select_all(wxWindow::FindFocus()) &&
            wxGetApp().shortcuts().lookup(ShortcutContext::Plater, chord) == Shortcut::SelectAll) {
            auto* canvas = m_plater->get_view3D_canvas3D()->get_wxglcanvas();
            if (wxWindow::FindFocus() != canvas) {
                canvas->SetFocus();
                wxKeyEvent forwarded(evt);
                forwarded.SetEventType(wxEVT_KEY_DOWN);
                forwarded.SetEventObject(canvas);
                forwarded.SetId(canvas->GetId());
                canvas->ProcessWindowEvent(forwarded);
                return;
            }
        }
        evt.Skip();
    });

    Bind(wxEVT_SHOW, [](wxShowEvent &evt) {
        DeviceManager *manger = wxGetApp().getDeviceManager();
        if (manger) {
            evt.IsShown() ? manger->start_refresher() : manger->stop_refresher();
        }
    });

#ifdef _MSW_DARK_MODE
    wxGetApp().UpdateDarkUIWin(this);
#endif // _MSW_DARK_MODE

    wxGetApp().persist_window_geometry(this, true);
    wxGetApp().persist_window_geometry(&m_settings_dialog, true);
}

bool MainFrame::handle_global_shortcut(const KeyChord& chord)
{
    // CHAR_HOOK runs before the focused window, so leave text-editing keys to a focused text field and
    // the keys ImGui owns to the focused canvas.
    wxWindow* const focus = wxWindow::FindFocus();
    if (chord.edits_text() && focus_is_text_field(focus))
        return false;
    if (const ImGuiWrapper* imgui = focused_canvas_imgui(focus); imgui != nullptr && imgui->owns_key(chord))
        return false;

    const std::optional<Shortcut> shortcut = wxGetApp().shortcuts().lookup(ShortcutContext::Global, chord);
    if (!shortcut.has_value())
        return false;

    switch (*shortcut) {
    case Shortcut::GoToHome:    m_tabpanel->SelectPageByName(TAB_ID_HOME); break;
#ifdef SLIC3R_CAD
    case Shortcut::GoToDesign:  m_tabpanel->SelectPageByName(TAB_ID_DESIGN); break;
#endif
    case Shortcut::GoToPrepare: m_tabpanel->SelectPageByName(TAB_ID_PREPARE); break;
    case Shortcut::GoToPreview: m_tabpanel->SelectPageByName(TAB_ID_PREVIEW); break;
    case Shortcut::GoToDevice:
        if (!m_tabpanel->SelectPageByName(TAB_ID_MONITOR))
            m_tabpanel->SelectPageByName(TAB_ID_MONITOR_WEB);
        break;
    case Shortcut::GoToMultiDevice: m_tabpanel->SelectPageByName(TAB_ID_MULTI_DEVICE); break;
    case Shortcut::GoToProject:     m_tabpanel->SelectPageByName(TAB_ID_PROJECT); break;
    case Shortcut::GoToCalibration: m_tabpanel->SelectPageByName(TAB_ID_CALIBRATION); break;
    case Shortcut::TabNext:
    case Shortcut::TabPrevious: {
        // Cycle through the tab bar, wrapping around at either end
        const int count = int(m_tabpanel->GetPageCount());
        int       sel   = m_tabpanel->GetSelection();
        if (count > 1 && sel != wxNOT_FOUND) {
            const int step = (*shortcut == Shortcut::TabNext) ? 1 : count - 1;
            // Skip a tab that vetoes the switch, such as Device without the network plug-in
            for (int tried = 1; tried < count; ++tried) {
                sel = (sel + step) % count;
                m_tabpanel->SetSelection(size_t(sel));
                if (m_tabpanel->GetSelection() == sel)
                    break;
            }
            // Focus the tab bar on any page but the canvases, since CHAR_HOOK gets no keys while a web page has focus
            wxWindow* const page = m_tabpanel->GetCurrentPage();
            bool keeps_focus = page == m_plater;
#ifdef SLIC3R_CAD
            keeps_focus = keeps_focus || page == m_design_page;
#endif
            if (!keeps_focus)
                m_tabpanel->GetBtnsListCtrl()->SetFocus();
        }
        break;
    }
    case Shortcut::SlicePlate:
        if (!m_plater->slice_batch_running() && !m_plater->is_background_process_slicing() &&
            !m_plater->only_gcode_mode() && !m_plater->using_exported_file()) {
            wxGetApp().plater()->update(true, true);
            wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_SLICE_PLATE));
            m_tabpanel->SelectPageByName(TAB_ID_PREVIEW);
        }
        break;
    case Shortcut::PrintPlate:
        m_plater->apply_background_progress();
        m_print_enable = get_enable_print_status();
        m_print_btn->Enable(m_print_enable);
        if (m_print_enable) {
            if (wxGetApp().preset_bundle->use_bbl_network() || wxGetApp().app_config->get_bool("use_printer_agents"))
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_PRINT_PLATE));
            else
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_SEND_GCODE));
        }
        return false;
    case Shortcut::ExportSlicedFile:
        if (can_export_gcode())
            wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_EXPORT_SLICED_FILE));
        return false;
    case Shortcut::PrintHostQueue: m_printhost_queue_dlg->Show(); break;
    case Shortcut::ToggleRunScript: wxGetApp().run_script_panel().toggle(); break;
    case Shortcut::SpeedDial:
        if (!wxGetApp().app_config->get_bool("enable_speed_dial") || (chord == KeyChord{ WXK_SPACE } && focus_keeps_space(wxWindow::FindFocus())))
            return false;
        // Deferred out of the native key-event stack: open_speed_dial() may create a WebView and run script.
        CallAfter([] { wxGetApp().open_speed_dial(); });
        break;
    case Shortcut::NewProject: m_plater->new_project(); break;
    case Shortcut::OpenProject: m_plater->load_project(); break;
    case Shortcut::CloseProject: if (m_project_tabs) m_project_tabs->close_active(); break;
    case Shortcut::NextProject: if (m_project_tabs) m_project_tabs->next(1); break;
    case Shortcut::PreviousProject: if (m_project_tabs) m_project_tabs->next(-1); break;
    case Shortcut::SaveAllProjects: if (m_project_tabs) m_project_tabs->save_all(); break;
    case Shortcut::SaveProjectAs:
        if (can_save_as())
            m_plater->save_project(true);
        break;
    case Shortcut::SaveProject:
        if (can_save())
            m_plater->save_project();
        break;
    case Shortcut::Search:
        if (m_plater && is_prepare_or_preview_tab())
            m_plater->sidebar().can_search();
        return false;
    case Shortcut::Preferences:
        // Orca: Use GUI_App::open_preferences instead of direct call so windows associations are updated on exit
        wxGetApp().open_preferences();
        plater()->get_current_canvas3D()->force_set_focus();
        break;
    case Shortcut::ImportModel:
        if (can_add_models() && m_plater)
            m_plater->add_file();
        break;
    case Shortcut::Publish3mf:
        if (can_export_model())
            publish_project();
        break;
    case Shortcut::Quit:
        Close(false);
        break;
    case Shortcut::ShowLabels:
        if (m_plater && m_plater->is_view3D_shown()) {
            m_plater->show_view3D_labels(!m_plater->are_view3D_labels_shown());
            m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
        }
        break;
    case Shortcut::ShowCollisionVolumes:
        if (m_plater && m_plater->is_view3D_shown() && m_plater->printer_technology() == ptFFF)
            m_plater->show_collision_volumes(!m_plater->are_collision_volumes_shown());
        break;
    case Shortcut::ViewDefault:
        if (m_plater) {
            select_view("plate");
            m_plater->get_current_canvas3D()->zoom_to_bed();
        }
        break;
    case Shortcut::ViewTop:    select_view("top"); break;
    case Shortcut::ViewBottom: select_view("bottom"); break;
    case Shortcut::ViewFront:  select_view("front"); break;
    case Shortcut::ViewRear:   select_view("rear"); break;
    case Shortcut::ViewLeft:   select_view("left"); break;
    case Shortcut::ViewRight:  select_view("right"); break;
    case Shortcut::ViewPlate:
        if (m_plater)
            m_plater->get_current_canvas3D()->select_plate();
        break;
    default: return false;
    }
    return true;
}

bool MainFrame::handle_canvas_edit_shortcut(const KeyChord& chord, bool repeat)
{
#ifdef __APPLE__
    // The macOS Edit menu runs these from anywhere through its key equivalents.
    return false;
#else
    // Off macOS the Edit menu lives in the topbar dropdown, which registers no accelerator, so these
    // shortcuts only run while the canvas holds the keyboard focus, and GTK drops that focus silently
    // (#10268). Text fields and the sidebar (object list included) give these keys their own meaning.
    if (m_plater == nullptr || !is_prepare_or_preview_tab())
        return false;
    GLCanvas3D* const canvas = m_plater->get_current_canvas3D();
    wxWindow* const   focus  = wxWindow::FindFocus();
    if (canvas == nullptr || focus == canvas->get_wxglcanvas() || focus_is_text_field(focus) || m_plater->sidebar().IsDescendant(focus))
        return false;
    switch (wxGetApp().shortcuts().lookup(ShortcutContext::Plater, chord).value_or(Shortcut::Count)) {
    case Shortcut::Cut:
    case Shortcut::Copy:
    case Shortcut::Paste:
    case Shortcut::DeleteSelected: return canvas->handle_forwarded_shortcut(chord, repeat);
    default: return false;
    }
#endif
}

DiffPresetDialog* MainFrame::make_diff_dialog()
{
    auto* dialog = new DiffPresetDialog(this);

    auto get_tab = [](Preset::Type type) {
        Tab* null_tab = nullptr;
        for (Tab* tab : wxGetApp().tabs_list)
            if (tab->type() == type)
                return tab;
        return null_tab;
    };

    auto transfer = [dialog, get_tab](Preset::Type type) {
        get_tab(type)->transfer_options(dialog->get_left_preset_name(type),
                                        dialog->get_right_preset_name(type),
                                        dialog->get_selected_options(type));
    };

    auto process_options = [dialog](std::function<void(Preset::Type)> process) {
        const Preset::Type diff_dlg_type = dialog->view_type();
        if (diff_dlg_type == Preset::TYPE_INVALID) {
            for (const Preset::Type& type : dialog->types_list() )
                process(type);
        }
        else
            process(diff_dlg_type);
    };

    dialog->Bind(EVT_DIFF_DIALOG_TRANSFER, [process_options, transfer](SimpleEvent&) { process_options(transfer); });
    return dialog;
}


#ifdef __WXMSW__

// Orca: Fix maximized window overlaps taskbar when taskbar auto hide is enabled (#8085)
// Adopted from https://gist.github.com/MortenChristiansen/6463580
static void AdjustWorkingAreaForAutoHide(const HWND hWnd, MINMAXINFO* mmi)
{
    const auto taskbarHwnd = FindWindowA("Shell_TrayWnd", nullptr);
    if (!taskbarHwnd) {
        return;
    }
    const auto monitorContainingApplication = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONULL);
    const auto monitorWithTaskbarOnIt = MonitorFromWindow(taskbarHwnd, MONITOR_DEFAULTTONULL);
    if (monitorContainingApplication != monitorWithTaskbarOnIt) {
        return;
    }
    APPBARDATA abd;
    abd.cbSize = sizeof(APPBARDATA);
    abd.hWnd   = taskbarHwnd;

    // Find if task bar has auto-hide enabled
    const auto uState = (UINT) SHAppBarMessage(ABM_GETSTATE, &abd);
    if ((uState & ABS_AUTOHIDE) != ABS_AUTOHIDE) {
        return;
    }

    RECT borderThickness;
    SetRectEmpty(&borderThickness);
    AdjustWindowRectEx(&borderThickness, GetWindowLongPtr(hWnd, GWL_STYLE) & ~WS_CAPTION, FALSE, 0);

    // Determine taskbar position
    SHAppBarMessage(ABM_GETTASKBARPOS, &abd);
    const auto& rc = abd.rc;
    if (rc.top == rc.left && rc.bottom > rc.right) {
        // Left
        const auto offset = borderThickness.left + 2;
        mmi->ptMaxPosition.x += offset;
        mmi->ptMaxTrackSize.x -= offset;
        mmi->ptMaxSize.x -= offset;
    } else if (rc.top == rc.left && rc.bottom < rc.right) {
        // Top
        const auto offset = borderThickness.top + 2;
        mmi->ptMaxPosition.y += offset;
        mmi->ptMaxTrackSize.y -= offset;
        mmi->ptMaxSize.y -= offset;
    } else if (rc.top > rc.left) {
        // Bottom
        const auto offset = borderThickness.bottom + 2;
        mmi->ptMaxSize.y -= offset;
        mmi->ptMaxTrackSize.y -= offset;
    } else {
        // Right
        const auto offset = borderThickness.right + 2;
        mmi->ptMaxSize.x -= offset;
        mmi->ptMaxTrackSize.x -= offset;
    }
}

WXLRESULT MainFrame::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam)
{
    HWND hWnd = GetHandle();
    /* When we have a custom titlebar in the window, we don't need the non-client area of a normal window
     * to be painted. In order to achieve this, we handle the "WM_NCCALCSIZE" which is responsible for the
     * size of non-client area of a window and set the return value to 0. Also we have to tell the
     * application to not paint this area on activate and deactivation events so we also handle
     * "WM_NCACTIVATE" message. */
    switch (nMsg) {
    case WM_NCACTIVATE: {
        /* Returning 0 from this message disable the window from receiving activate events which is not
        desirable. However When a visual style is not active (?) for this window, "lParam" is a handle to an
        optional update region for the nonclient area of the window. If this parameter is set to -1,
        DefWindowProc does not repaint the nonclient area to reflect the state change. */
        lParam = -1;
        break;
    }
    /* To remove the standard window frame, you must handle the WM_NCCALCSIZE message, specifically when
    its wParam value is TRUE and the return value is 0 */
    case WM_NCCALCSIZE:
        if (wParam) {
            WINDOWPLACEMENT wPos;
            // GetWindowPlacement fail if this member is not set correctly.
            wPos.length = sizeof(wPos);
            GetWindowPlacement(hWnd, &wPos);
            NCCALCSIZE_PARAMS *sz = reinterpret_cast<NCCALCSIZE_PARAMS *>(lParam);
            RECT borderThickness;
            SetRectEmpty(&borderThickness);
            // Use & ~WS_CAPTION to get only the border thickness, not the caption height.
            // wxWidgets 3.3 adds WS_CAPTION when wxMINIMIZE_BOX/wxMAXIMIZE_BOX/wxCLOSE_BOX is set,
            // but we use a custom titlebar so we must exclude the caption from NC area calculations.
            AdjustWindowRectEx(&borderThickness, GetWindowLongPtr(hWnd, GWL_STYLE) & ~WS_CAPTION, FALSE, NULL);
            borderThickness.left *= -1;
            borderThickness.top *= -1;
            if (wPos.showCmd != SW_SHOWMAXIMIZED) {
                // Add 1 pixel to the top border to make the window resizable from the top border
                sz->rgrc[0].top += 1;
            } else {
                // When maximized, Windows extends the window beyond the screen by the border thickness.
                // Strip the full border overshoot so the client area matches the work area.
                sz->rgrc[0].top += borderThickness.top;
            }
            sz->rgrc[0].left += borderThickness.left;
            sz->rgrc[0].right -= borderThickness.right;
            sz->rgrc[0].bottom -= borderThickness.bottom;
            return 0;
        }
        break;

    case WM_NCHITTEST: {
        if (IsMaximized()) {
            // When maximized, no resize border
            return HTCAPTION;
        }

        // Allow resizing from top of the title bar
        wxPoint mouse_pos = ::wxGetMousePosition();
        if (m_topbar->GetScreenRect().GetBottom() >= mouse_pos.y) {
            RECT borderThickness;
            SetRectEmpty(&borderThickness);
            AdjustWindowRectEx(&borderThickness, GetWindowLongPtr(hWnd, GWL_STYLE) & ~WS_CAPTION, FALSE, NULL);
            borderThickness.left *= -1;
            borderThickness.top *= -1;
            wxPoint client_pos = this->ScreenToClient(mouse_pos);

            bool on_top_border = client_pos.y <= borderThickness.top;

            // And to allow diagonally resizing, we check if mouse is at window corner
            if (client_pos.x <= borderThickness.left) {
                return on_top_border ? HTTOPLEFT : HTLEFT;
            } else if (client_pos.x >= GetClientSize().x - borderThickness.right) {
                return on_top_border ? HTTOPRIGHT : HTRIGHT;
            }

            return on_top_border ? HTTOP : HTCAPTION;
        }
        break;
    }

    case WM_GETMINMAXINFO: {
        auto mmi = (MINMAXINFO*) lParam;
        HandleGetMinMaxInfo(mmi);
        AdjustWorkingAreaForAutoHide(hWnd, mmi);
        return 0;
    }
    }
    return wxFrame::MSWWindowProc(nMsg, wParam, lParam);
}

#endif

void  MainFrame::show_log_window()
{
    m_log_window = new wxLogWindow(this, _L("Logging"), true, false);
    m_log_window->Show();
}

//BBS GUI refactor: remove unused layout new/dlg
void MainFrame::update_layout()
{
    auto restore_to_creation = [this]() {
        auto clean_sizer = [](wxSizer* sizer) {
            while (!sizer->GetChildren().IsEmpty()) {
                sizer->Detach(0);
            }
        };

        // On Linux m_plater needs to be removed from m_tabpanel before to reparent it
        int plater_page_id = m_tabpanel->FindPage(m_plater);
        if (plater_page_id != wxNOT_FOUND)
            m_tabpanel->RemovePage(plater_page_id);

        if (m_plater->GetParent() != this)
            m_plater->Reparent(this);

        if (m_tabpanel->GetParent() != this)
            m_tabpanel->Reparent(this);

        plater_page_id = (m_plater_page != nullptr) ? m_tabpanel->FindPage(m_plater_page) : wxNOT_FOUND;
        if (plater_page_id != wxNOT_FOUND) {
            m_tabpanel->DeletePage(plater_page_id);
            m_plater_page = nullptr;
        }

        clean_sizer(m_main_sizer);
        clean_sizer(m_settings_dialog.GetSizer());

        if (m_settings_dialog.IsShown())
            m_settings_dialog.Close();

        m_tabpanel->Hide();
        m_plater->Hide();

        Layout();
    };

    //BBS GUI refactor: remove unused layout new/dlg
    //ESettingsLayout layout = wxGetApp().is_gcode_viewer() ? ESettingsLayout::GCodeViewer : ESettingsLayout::Old;
    ESettingsLayout layout =  ESettingsLayout::Old;

    if (m_layout == layout)
        return;

    wxBusyCursor busy;

    // While the main frame is being created nothing is on screen, and a freeze would only walk
    // every child window to block redraws that cannot happen.
    wxWindowUpdateLocker no_updates;
    if (IsShownOnScreen())
        no_updates.Lock(this);

    // Remove old settings
    if (m_layout != ESettingsLayout::Unknown)
        restore_to_creation();

    ESettingsLayout old_layout = m_layout;
    m_layout = layout;

    // From the very beginning the Print settings should be selected
    //m_last_selected_tab = m_layout == ESettingsLayout::Dlg ? TAB_ID_HOME : TAB_ID_PREPARE;
    m_last_selected_tab = TAB_ID_PREPARE;

    // Set new settings
    switch (m_layout)
    {
    case ESettingsLayout::Old:
    {
        m_plater->Reparent(m_tabpanel);
        // Right after Home — or first, when there is no Home tab (PositionAfter() would
        // append instead, and by now the other built-in tabs are already in place).
        const int home_idx = m_tabpanel->FindPageByName(TAB_ID_HOME);
        size_t prepare_pos = (home_idx == wxNOT_FOUND) ? 0 : static_cast<size_t>(home_idx) + 1;
#ifdef SLIC3R_CAD
        // Design sits between Home and Prepare, so it goes in first and pushes Prepare along.
        // The page only exists when the experimental CAD feature is enabled.
        if (m_design_page != nullptr) {
            m_design_page->Reparent(m_tabpanel);
            m_tabpanel->InsertPage(prepare_pos++, TAB_ID_DESIGN, m_design_page, _L("Design"), "tab_design_active");
        }
#endif
        m_tabpanel->InsertPage(prepare_pos, TAB_ID_PREPARE, m_plater, _L("Prepare"), "tab_3d_active");
        m_tabpanel->InsertPage(prepare_pos + 1, TAB_ID_PREVIEW, m_plater, _L("Preview"), "tab_preview_active");
        if (m_project_tabs) m_main_sizer->Add(m_project_tabs->window(), 0, wxEXPAND);
        m_main_sizer->Add(m_tabpanel, 1, wxEXPAND | wxTOP, 0);

        m_tabpanel->Bind(wxCUSTOMEVT_NOTEBOOK_SEL_CHANGED, [this](wxCommandEvent& evt)
        {
            // jump to 3deditor under preview_only mode
            if (evt.GetId() == m_tabpanel->FindPageByName(TAB_ID_PREPARE)) {
                Sidebar& sidebar = GUI::wxGetApp().sidebar();
                if (sidebar.need_auto_sync_after_connect_printer()) {
                    sidebar.set_need_auto_sync_after_connect_printer(false);
                    sidebar.sync_extruder_list();
                }

                m_plater->update(true);

                if (!preview_only_hint())
                    return;
            }
            evt.Skip();
        });

        m_plater->Show();
        m_tabpanel->Show();

        break;
    }
    case ESettingsLayout::GCodeViewer:
    {
        m_main_sizer->Add(m_plater, 1, wxEXPAND);
        //BBS: add bed exclude area
        m_plater->set_bed_shape({{0.0, 0.0}, {200.0, 0.0}, {200.0, 200.0}, {0.0, 200.0}}, {}, {}, 0.0, {}, {}, {}, {}, true);
        m_plater->get_collapse_toolbar().set_enabled(false);
        m_plater->enable_sidebar(false);
        m_plater->Show();
        break;
    }
    default:
        break;
    }

    //BBS GUI refactor: remove unused layout new/dlg
//#ifdef __APPLE__
//    // Using SetMinSize() on Mac messes up the window position in some cases
//    // cf. https://groups.google.com/forum/#!topic/wx-users/yUKPBBfXWO0
//    // So, if we haven't possibility to set MinSize() for the MainFrame,
//    // set the MinSize() as a half of regular  for the m_plater and m_tabpanel, when settings layout is in slNew mode
//    // Otherwise, MainFrame will be maximized by height
//    if (m_layout == ESettingsLayout::New) {
//        wxSize size = wxGetApp().get_min_size();
//        size.SetHeight(int(0.5 * size.GetHeight()));
//        m_plater->SetMinSize(size);
//        m_tabpanel->SetMinSize(size);
//    }
//#endif

#ifdef __APPLE__
    m_plater->sidebar().change_top_border_for_mode_sizer(m_layout != ESettingsLayout::Old);
#endif

    Layout();
}

#ifdef __WXGTK__
void MainFrame::update_edge_panels()
{
    if (!m_edge_bottom) return;

    bool hide = IsMaximized() || IsFullScreen();
    m_edge_bottom->Show(!hide);
    m_edge_left->Show(!hide);
    m_edge_right->Show(!hide);
    if (hide) return;

    constexpr int B = ResizeEdgePanel::BORDER_PX;
    wxSize cs = GetClientSize();
    m_edge_bottom->SetSize(0, cs.y - B, cs.x, B);
    m_edge_left->SetSize(0, 0, B, cs.y);
    m_edge_right->SetSize(cs.x - B, 0, B, cs.y);

    m_edge_bottom->Raise();
    m_edge_left->Raise();
    m_edge_right->Raise();
}
#endif

void MainFrame::run_backup_ui_tasks_when_idle()
{
    if (!m_loaded || wxGetApp().is_closing()) return;
    const auto* canvas = m_plater ? m_plater->get_current_canvas3D() : nullptr;
    if (canvas && (canvas->is_workspace_dragging() || canvas->is_dragging() || canvas->is_mouse_dragging())) {
        // Capture the committed or canceled placement, never an intermediate
        // gesture state, even though archive writing now runs on a worker.
        m_backup_retry_timer.StartOnce(150);
        return;
    }
    m_backup_retry_timer.Stop();
    Slic3r::run_backup_ui_tasks();
}

// Called when closing the application and when switching the application language.
void MainFrame::shutdown()
{
    m_loaded = false;
    m_backup_retry_timer.Stop();
    if (m_project_tabs) m_project_tabs->shutdown();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "MainFrame::shutdown enter";
    // Automation calls must not reach panels that are about to go away. A language change rebuilds the
    // frame, so the runtime only pauses until GUI_App::recreate_GUI() resumes it, and the MCP endpoint stays open.
    if (wxGetApp().is_recreating_gui()) {
        if (Mcp::AutomationRuntime* runtime = wxGetApp().automation_if_started())
            runtime->suspend();
    } else
        wxGetApp().stop_automation();
    m_idle.stop();
    if (ProjectPanel* project = ProjectPanel::if_built())
        project->shutdown();
    m_plugin_pages->shutdown();
    if (RunScriptPanel* panel = wxGetApp().run_script_panel_if_built())
        panel->main_window_closing();
    if (AgentActivityPanel* panel = wxGetApp().agent_activity_panel_if_built())
        panel->main_window_closing();
    if (m_plater != nullptr)
        m_plater->remove_dock_panes();
#ifdef SLIC3R_CAD
    if (DesignPanel* design = DesignPanel::if_built())
        design->shutdown();
#endif
#ifdef __WXGTK__
    // Edge panels are child windows — wxWidgets destroys them automatically.
    m_edge_bottom = nullptr;
    m_edge_left   = nullptr;
    m_edge_right  = nullptr;
#endif
    // BBS: backup
    Slic3r::set_backup_callback(nullptr);
#ifdef _WIN32
	if (m_hDeviceNotify) {
		::UnregisterDeviceNotification(HDEVNOTIFY(m_hDeviceNotify));
		m_hDeviceNotify = nullptr;
	}
 	if (m_ulSHChangeNotifyRegister) {
        SHChangeNotifyDeregister(m_ulSHChangeNotifyRegister);
        m_ulSHChangeNotifyRegister = 0;
 	}
#endif // _WIN32

    if (m_plater != nullptr) {
        m_plater->get_ui_job_worker().cancel_all();

        // Unbinding of wxWidgets event handling in canvases needs to be done here because on MAC,
        // when closing the application using Command+Q, a mouse event is triggered after this lambda is completed,
        // causing a crash
        m_plater->unbind_canvas_event_handlers();

        // Cleanup of canvases' volumes needs to be done here or a crash may happen on some Linux Debian flavours
        m_plater->reset_canvas_volumes();
    }

    // Weird things happen as the Paint messages are floating around the windows being destructed.
    // Avoid the Paint messages by hiding the main window.
    // Also the application closes much faster without these unnecessary screen refreshes.
    // In addition, there were some crashes due to the Paint events sent to already destructed windows.
    this->Show(false);

    if (m_settings_dialog.IsShown())
        // call Close() to trigger call to lambda defined into GUI_App::persist_window_geometry()
        m_settings_dialog.Close();

    if (m_plater != nullptr) {
        // Stop the background thread (Windows and Linux).
        // Disconnect from a 3DConnextion driver (OSX).
        if (!m_project_tabs) m_plater->get_mouse3d_controller().shutdown();
        // Store the device parameter database back to appconfig.
        m_plater->get_mouse3d_controller().save_config(*wxGetApp().app_config);
    }

    // stop agent
    NetworkAgent* agent = wxGetApp().getAgent();
    if (agent)
        agent->track_enable(false);

    // Stop the background thread of the removable drive manager, so that no new updates will be sent to the Plater.
    //wxGetApp().removable_drive_manager()->shutdown();
	//stop listening for messages from other instances
	wxGetApp().other_instance_message_handler()->shutdown(this);
    // Save the slic3r.ini.Usually the ini file is saved from "on idle" callback,
    // but in rare cases it may not have been called yet.
    if(wxGetApp().app_config->dirty())
        wxGetApp().app_config->save();
//         if (m_plater)
//             m_plater->print = undef;
//         Slic3r::GUI::deregister_on_request_update_callback();

    // set to null tabs and a plater
    // to avoid any manipulations with them from App->wxEVT_IDLE after of the mainframe closing
    wxGetApp().tabs_list.clear();
    wxGetApp().model_tabs_list.clear();
    wxGetApp().shutdown();
    // BBS: why clear ?
    //wxGetApp().plater_ = nullptr;

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "MainFrame::shutdown exit";
}

void MainFrame::update_filament_tab_ui()
{
    wxGetApp().get_tab(Preset::Type::TYPE_FILAMENT)->reload_config();
    wxGetApp().get_tab(Preset::Type::TYPE_FILAMENT)->update_dirty();
    wxGetApp().get_tab(Preset::Type::TYPE_FILAMENT)->update_tab_ui();
}

void MainFrame::update_title()
{
    return;
}

void MainFrame::show_publish_button(bool show)
{
    // m_publish_btn->Show(show);
    // Layout();
}

void MainFrame::show_recording_indicator(bool show)
{
    if (m_recording->Show(show)) {
        m_recording->GetParent()->Layout();
        fit_tab_labels(); // ORCA on the REC pill showing or going
    }
}

void MainFrame::update_title_colour_after_set_title()
{
#ifdef __APPLE__
    set_title_colour_after_set_title(GetHandle());
#endif
}

void MainFrame::show_option(bool show)
{
    if (m_slice_cancel_btn)
        m_slice_cancel_btn->Show(show && m_plater->slice_batch_running());
    if (!show) {
        if (m_slice_btn->IsShown()) {
            m_slice_btn->Hide();
            m_print_btn->Hide();
            m_slice_option_btn->Hide();
            m_print_option_btn->Hide();
            Layout();
        }
    } else {
        if (!m_slice_btn->IsShown()) {
            m_slice_btn->Show();
            m_print_btn->Show();
            m_slice_option_btn->Show();
            m_print_option_btn->Show();
            Layout();
        }
    }
}

void MainFrame::set_undo_redo_enabled(bool undo, bool redo)
{
#ifndef __APPLE__
    m_topbar->EnableUndoRedo(undo, redo);
#else
    (void) undo; (void) redo;   // macOS has no top bar; Edit asks the tab when it opens
#endif
}

#ifdef SLIC3R_CAD
DesignPanel* MainFrame::shown_design_panel() const
{
    DesignPanel* design = DesignPanel::if_built();
    return (design != nullptr && m_design_page != nullptr && m_design_page->IsShownOnScreen()) ? design : nullptr;
}
#endif

void MainFrame::init_tabpanel() {
    // wxNB_NOPAGETHEME: Disable Windows Vista theme for the Notebook background. The theme performance is terrible on
    // Windows 10 with multiple high resolution displays connected.
    // BBS
    wxBoxSizer *side_tools = create_side_tools();
    m_tabpanel = new Notebook(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, side_tools,
                              wxNB_TOP | wxTAB_TRAVERSAL | wxNB_NOPAGETHEME);
    m_tabpanel->SetBackgroundColour(*wxWHITE);

#ifndef __WXOSX__ // Don't call SetFont under OSX to avoid name cutting in ObjectList
    m_tabpanel->SetFont(Slic3r::GUI::wxGetApp().normal_font());
#endif
    m_tabpanel->Hide();
    m_settings_dialog.set_tabpanel(m_tabpanel);

#ifdef __WXMSW__
    m_tabpanel->Bind(wxEVT_BOOKCTRL_PAGE_CHANGED, [this](wxBookCtrlEvent& e) {
#else
    m_tabpanel->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxBookCtrlEvent& e) {
#endif
        // A page's own book (the Calibration page's Tabbook) emits the same event, and it propagates
        // up here. Treating it as a main tab change resets the selected tab and the undo/redo state,
        // and the SetFocus() below re-activates the main window on wxGTK, which dismisses the Speed
        // Dial when the page is built in the background while the dial is open.
        if (e.GetEventObject() != m_tabpanel) {
            e.Skip();
            return;
        }
        //BBS
        wxWindow* panel = m_tabpanel->GetCurrentPage();
        //wxString page_text = m_tabpanel->GetPageText(sel);
        // Leaving the Home tab with the cloud pane open: a bundle subscribed there never took the focus from
        // the main window, so ask for it here. The old page comes from the event: the Home page shown at
        // startup is never recorded in m_last_selected_tab.
        if (const int old_sel = e.GetOldSelection(); old_sel != wxNOT_FOUND && m_tabpanel->GetPageName(size_t(old_sel)) == TAB_ID_HOME)
            if (WebViewPanel* home = WebViewPanel::if_built(); home && home->cloud_mode_active())
                wxGetApp().request_subscriptions_fetch();
        m_last_selected_tab = m_tabpanel->GetSelectedPageName();
        if (panel == m_plater) {
            if (m_last_selected_tab == TAB_ID_PREPARE) {
                wxPostEvent(m_plater, SimpleEvent(EVT_GLVIEWTOOLBAR_3D));
                m_param_panel->OnActivate();
            }
            else if (m_last_selected_tab == TAB_ID_PREVIEW) {
                m_plater->reset_check_status();
                if (!m_plater->check_ams_status(m_slice_select == eSliceAll))
                    return;
                wxPostEvent(m_plater, SimpleEvent(EVT_GLVIEWTOOLBAR_PREVIEW));
                m_param_panel->OnActivate();
            }
            fit_tab_labels(); // ORCA on switching prepare / preview
        }
        //else if (panel == m_param_panel)
        //    m_param_panel->OnActivate();
#ifdef SLIC3R_CAD
        else if (m_design_page != nullptr && panel == m_design_page) {
            // Re-sync the Design bed to the active printer: the panel is built before the
            // printer profile is fully applied, so its bed must refresh on activation or the
            // grid (true bed) spills past the stale default bed quad.
            DesignPanel::ensure()->on_tab_shown();
        }
#endif
        else if (panel == m_monitor_page) {
            //monitor
        }
#ifdef SLIC3R_CAD
        // Any page that is not Design takes the Design status line down with it — see
        // DesignPanel::on_tab_hidden for why the popup does not follow the page on its own.
        if (DesignPanel* design = DesignPanel::if_built(); design != nullptr && panel != m_design_page)
            design->on_tab_hidden();
#endif
#ifndef __APPLE__
        if (m_last_selected_tab == TAB_ID_PREPARE) {
            m_topbar->EnableUndoRedoItems();
        }
        else {
            m_topbar->DisableUndoRedoItems();
        }
#endif
#ifdef SLIC3R_CAD
        // Design keeps its own history, and the top bar's Undo/Redo drive it while it is shown.
        if (m_design_page != nullptr && panel == m_design_page)
            DesignPanel::ensure()->update_undo_redo_buttons();
#endif

        // A page with a 3D view gives the keyboard to the view. The page's own SetFocus() would give it to
        // its first focusable child, a sidebar control, which keeps Space (the Speed Dial) and the view's
        // other keys until the pointer enters the view. A view switch posted above focuses the view it
        // shows in turn.
        if (panel == m_plater) {
            if (GLCanvas3D* canvas = m_plater->get_current_canvas3D())
                canvas->force_set_focus();
        }
#ifdef SLIC3R_CAD
        else if (m_design_page != nullptr && panel == m_design_page)
            DesignPanel::ensure()->focus_viewport();
#endif
        else if (panel)
            panel->SetFocus();
    });

    if (wxGetApp().is_editor()) {
        m_home_page = new LazyPage<WebViewPanel>(m_tabpanel, TAB_ID_HOME, 10);
        m_lazy_pages.push_back(m_home_page);
        Bind(EVT_LOAD_URL, [this](wxCommandEvent &evt) {
            wxString url = evt.GetString();
            select_tab(TAB_ID_HOME);
            WebViewPanel::ensure()->load_url(url);
        });
        m_tabpanel->AddPage(TAB_ID_HOME, m_home_page, "", "tab_home_active");
        m_param_panel = new ParamsPanel(m_tabpanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBK_LEFT | wxTAB_TRAVERSAL);
    }

    m_plater = new Plater(this, this);
    m_plater->SetBackgroundColour(*wxWHITE);
    m_plater->Hide();

    wxGetApp().plater_ = m_plater;

#ifdef SLIC3R_CAD
    // The experimental feature is off by default, and when it is off the page is never
    // created, so the tab does not appear at all (the preference takes effect on the next
    // start, like the other feature toggles). Nor in the G-code viewer, which has no Design tab to put
    // it in.
    if (wxGetApp().is_enable_cad_feature() && wxGetApp().is_editor()) {
        // Experimental and heavy enough that building it unasked would cost more than it saves.
        m_design_page = new LazyPage<DesignPanel>(this, TAB_ID_DESIGN, -1);
        m_lazy_pages.push_back(m_design_page);
    }
#endif

    create_preset_tabs();

        //BBS add pages
    m_monitor_page = new LazyPage<MonitorPanel>(m_tabpanel, TAB_ID_MONITOR, 20);
    m_lazy_pages.push_back(m_monitor_page);
    if (wxGetApp().app_config->get_bool("independent_plate_setups")) {
        auto* devices = new LazyPage<wxPanel>(m_tabpanel, TAB_ID_MONITOR, 20, [this](wxWindow* parent) {
            return create_scanned_devices_page(parent, m_monitor_page);
        });
        m_lazy_pages.push_back(devices);
        m_tabpanel->AddPage(TAB_ID_MONITOR, devices, _L("Devices"), "tab_monitor_active");
        start_scanned_printer_connections(this);
    } else {
        auto* fleet = new LazyPage<wxPanel>(m_tabpanel, saved_printer_fleet_tab, -1, [this](wxWindow* parent) {
            return create_scanned_devices_page(parent, m_monitor_page, true);
        });
        m_lazy_pages.push_back(fleet);
        m_tabpanel->AddPage(saved_printer_fleet_tab, fleet, _L("Devices"), "tab_monitor_active");
        m_tabpanel->AddPage(TAB_ID_MONITOR, m_monitor_page, _L("Device"), "tab_monitor_active");
    }

    m_printer_view_page = new LazyPage<PrinterWebView>(m_tabpanel, TAB_ID_MONITOR_WEB, 50, [this](wxWindow* parent) {
        auto* view = new PrinterWebView(parent);
        if (!m_printer_url.empty())
            view->load_url(m_printer_url, m_printer_api_key);
        return view;
    });
    m_lazy_pages.push_back(m_printer_view_page);
    Bind(EVT_LOAD_PRINTER_URL, [this](LoadPrinterViewEvent &evt) {
        set_printer_url(evt.GetString(), evt.GetAPIkey());
    });

    m_multi_machine_page = new LazyPage<MultiMachinePage>(m_tabpanel, TAB_ID_MULTI_DEVICE, 40);
    m_lazy_pages.push_back(m_multi_machine_page);
    if (wxGetApp().is_enable_multi_machine()) {
        // TODO: change the bitmap
        m_tabpanel->AddPage(TAB_ID_MULTI_DEVICE, m_multi_machine_page, _L("Multi-device"), "tab_multi_active");
    }

    if (wxGetApp().is_editor()) {
        m_library_page = new LazyPage<ModelLibraryPanel>(m_tabpanel, TAB_ID_LIBRARY, 70);
        m_lazy_pages.push_back(m_library_page);
        // Keep Library out of the tab bar for now; unlisted lazy pages are not prebuilt.
    }

    m_project_page = new LazyPage<ProjectPanel>(m_tabpanel, TAB_ID_PROJECT, 60);
    m_lazy_pages.push_back(m_project_page);
    m_tabpanel->AddPage(TAB_ID_PROJECT, m_project_page, _L("Project"), "tab_auxiliary_active");

    m_production_page = new LazyPage<ProductionPanel>(m_tabpanel, TAB_ID_PRODUCTION, 65);
    m_lazy_pages.push_back(m_production_page);
    m_tabpanel->AddPage(TAB_ID_PRODUCTION, m_production_page, _L("Production"), "tab_auxiliary_active");

    // show_device() removes this tab for printers without the Bambu device tab, and the page
    // then never builds its panel.
    m_calibration_page = new LazyPage<CalibrationPanel>(m_tabpanel, TAB_ID_CALIBRATION, 30);
    m_lazy_pages.push_back(m_calibration_page);
    m_tabpanel->AddPage(TAB_ID_CALIBRATION, m_calibration_page, _L("Calibration"), "tab_calibration_active");

    // Plugin pages are appended after the built-in tabs; their ids are namespaced
    // (plugin.<plugin_key>.<name>) so they can't collide with the built-in TAB_ID_* constants.
    m_plugin_pages->initialize(m_tabpanel);

    if (m_plater) {
        // load initial config
        auto full_config = wxGetApp().preset_bundle->full_config();
        m_plater->on_config_change(full_config);

        // Show a correct number of filament fields.
        // nozzle_diameter is undefined when SLA printer is selected
        // BBS
        if (full_config.has("filament_colour")) {
            m_plater->on_filament_count_change(full_config.option<ConfigOptionStrings>("filament_colour")->values.size());
        }
    }
    if (wxGetApp().is_editor()) m_project_tabs = std::make_unique<ProjectTabs>(*this);
}

// SoftFever
void MainFrame::show_device(bool should_use_native) {
    if (wxGetApp().app_config->get_bool("independent_plate_setups")) {
        fit_tab_labels();
        return;
    }
    auto idx = -1;

    const bool use_printer_agents = wxGetApp().app_config->get_bool("use_printer_agents");

    if (MonitorPanel* monitor = MonitorPanel::if_built())
        monitor->update_web_tab();

    if (use_printer_agents) {
        if (!m_monitor_page->in_book()) {
            if ((idx = m_tabpanel->FindPage(m_printer_view_page)) != wxNOT_FOUND) {
                m_printer_view_page->Show(false);
                m_tabpanel->RemovePage(idx);
            }
            m_monitor_page->Show(false);
            m_tabpanel->InsertPage(m_tabpanel->PositionAfter({TAB_ID_PREVIEW}), TAB_ID_MONITOR, m_monitor_page,
                                   _L("Device"), "tab_monitor_active");
        }

        if (wxGetApp().is_enable_multi_machine()) {
            // TODO: change the bitmap
            if (!m_multi_machine_page->in_book()) {
                m_multi_machine_page->Show(false);
                m_tabpanel->InsertPage(m_tabpanel->PositionAfter({TAB_ID_MONITOR}),
                                       TAB_ID_MULTI_DEVICE, m_multi_machine_page, _L("Multi-device"), "tab_multi_active");
            }
        }
        if (!m_calibration_page->in_book()) {
            m_calibration_page->Show(false);
            m_tabpanel->InsertPage(m_tabpanel->PositionAfter({TAB_ID_PRODUCTION, TAB_ID_PROJECT}), TAB_ID_CALIBRATION, m_calibration_page,
                                   _L("Calibration"), "tab_calibration_active");
        }
#ifdef _MSW_DARK_MODE
        wxGetApp().UpdateDarkUIWin(this);
#endif // _MSW_DARK_MODE

        fit_tab_labels(); // ORCA on printer change
        m_plugin_pages->relayout(); // re-sync plugin tabs against the native tabs just mutated above
        if (m_prebuild_started)
            m_idle.start();
        return;
    }

    if (should_use_native) {
        if (m_monitor_page->in_book()) {
            fit_tab_labels(); // ORCA on printer change - same button layout
            return;
        }
        // Remove printer view
        if ((idx = m_tabpanel->FindPage(m_printer_view_page)) != wxNOT_FOUND) {
            m_printer_view_page->Show(false);
            m_tabpanel->RemovePage(idx);
        }

        // Insert monitor page
        m_monitor_page->Show(false);
        m_tabpanel->InsertPage(m_tabpanel->PositionAfter({TAB_ID_PREVIEW}), TAB_ID_MONITOR, m_monitor_page,
                               _L("Device"), "tab_monitor_active");

        if (wxGetApp().is_enable_multi_machine()) {
            // TODO: change the bitmap
            m_multi_machine_page->Show(false);
            m_tabpanel->InsertPage(m_tabpanel->PositionAfter({TAB_ID_MONITOR}), TAB_ID_MULTI_DEVICE, m_multi_machine_page,
                                   _L("Multi-device"), "tab_multi_active");
        }
        m_calibration_page->Show(false);
        // Last of the built-in tabs, but plugin tabs already sit past it — anchor rather than
        // append, so its position doesn't depend on the relayout() below running afterwards.
        m_tabpanel->InsertPage(m_tabpanel->PositionAfter({TAB_ID_PRODUCTION, TAB_ID_PROJECT}), TAB_ID_CALIBRATION, m_calibration_page,
                               _L("Calibration"), "tab_calibration_active");

#ifdef _MSW_DARK_MODE
        wxGetApp().UpdateDarkUIWin(this);
#endif // _MSW_DARK_MODE

    } else {
        if (m_printer_view_page->in_book()) {
            fit_tab_labels(); // ORCA on printer change - same button layout
            return;
        }
        if ((idx = m_tabpanel->FindPage(m_calibration_page)) != wxNOT_FOUND) {
            m_calibration_page->Show(false);
            m_tabpanel->RemovePage(idx);
        }
        if ((idx = m_tabpanel->FindPage(m_multi_machine_page)) != wxNOT_FOUND) {
            m_multi_machine_page->Show(false);
            m_tabpanel->RemovePage(idx);
        }
        if ((idx = m_tabpanel->FindPage(m_monitor_page)) != wxNOT_FOUND) {
            m_monitor_page->Show(false);
            m_tabpanel->RemovePage(idx);
        }
        m_printer_view_page->Show(false);
        m_tabpanel->InsertPage(m_tabpanel->PositionAfter({TAB_ID_PREVIEW}), TAB_ID_MONITOR, m_printer_view_page,
                               _L("Device"), "tab_monitor_active");
    }
    fit_tab_labels(); // ORCA on printer change
    m_plugin_pages->relayout(); // re-sync plugin tabs against the native tabs just mutated above
    if (m_prebuild_started)
        m_idle.start();
}

bool MainFrame::is_prepare_or_preview_tab() const
{
    const wxString tab = m_tabpanel->GetSelectedPageName();
    return tab == TAB_ID_PREPARE || tab == TAB_ID_PREVIEW;
}

void MainFrame::fit_tab_labels()
{
    if (!m_tabpanel || !m_slice_btn || !m_recording) // ignore layout change while the side tools are not built
        return;

    auto* ctrl  = m_tabpanel->GetBtnsListCtrl();
    auto* sizer = ctrl->GetBtnsSizer();
    int   count = sizer->GetItemCount();

    // Restore all
    for (size_t i = 1; i < count; ++i)
        ctrl->SetCompact(i, false);
    m_tabpanel->Refresh();
    Layout();

    // The side tools start at the REC pill while it shows, else at the slice button.
    const wxWindow* side = m_slice_btn;
    if (m_recording->IsShown())
        side = m_recording;

    // Compact (last to first)
    for (size_t i = count - 1; i >= 1; --i) {
        int right = ScreenToClient(side->ClientToScreen({})).x;
        int left  = sizer->GetSize().GetWidth();
        // The overflow button sits between the tab buttons and the side tools, so it is not free space.
        if (const wxWindow* overflow = ctrl->GetOverflowButton())
            left += overflow->GetSize().GetWidth();
        if (right - left - FromDIP(15) > 0) return;
        ctrl->SetCompact(i, true);
        m_tabpanel->Refresh();
        Layout();
    }
}

bool MainFrame::preview_only_hint()
{
    if (m_plater && (m_plater->only_gcode_mode() || (m_plater->using_exported_file()))) {
        BOOST_LOG_TRIVIAL(info) << boost::format("skipped tab switch from %1% to %2% in preview mode")%m_tabpanel->GetSelectedPageName() %wxString(TAB_ID_PREPARE);

        ConfirmBeforeSendDialog confirm_dlg(this, wxID_ANY, _L("Warning"));
        confirm_dlg.Bind(EVT_SECONDARY_CHECK_CONFIRM, [this](wxCommandEvent& e) {
            preview_only_to_editor = true;
        });
        confirm_dlg.update_btn_label(_L("Yes"), _L("No"));
        auto filename = m_plater->get_preview_only_filename();

        // TRN %s is a file name.
        confirm_dlg.update_text(wxString::Format(_L("%s will be closed before creating a new model. Do you want to continue?"), from_u8(filename)));
        confirm_dlg.on_show();
        if (preview_only_to_editor) {
            m_plater->new_project();
            preview_only_to_editor = false;
        }

        return false;
    }

    return true;
}

#ifdef WIN32
void MainFrame::register_win32_callbacks()
{
    //static GUID GUID_DEVINTERFACE_USB_DEVICE  = { 0xA5DCBF10, 0x6530, 0x11D2, 0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED };
    //static GUID GUID_DEVINTERFACE_DISK        = { 0x53f56307, 0xb6bf, 0x11d0, 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b };
    //static GUID GUID_DEVINTERFACE_VOLUME      = { 0x71a27cdd, 0x812a, 0x11d0, 0xbe, 0xc7, 0x08, 0x00, 0x2b, 0xe2, 0x09, 0x2f };
    static GUID GUID_DEVINTERFACE_HID           = { 0x4D1E55B2, 0xF16F, 0x11CF, { 0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };

    // Register USB HID (Human Interface Devices) notifications to trigger the 3DConnexion enumeration.
    DEV_BROADCAST_DEVICEINTERFACE NotificationFilter = { 0 };
    NotificationFilter.dbcc_size = sizeof(DEV_BROADCAST_DEVICEINTERFACE);
    NotificationFilter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    NotificationFilter.dbcc_classguid = GUID_DEVINTERFACE_HID;
    m_hDeviceNotify = ::RegisterDeviceNotification(this->GetHWND(), &NotificationFilter, DEVICE_NOTIFY_WINDOW_HANDLE);

// or register for file handle change?
//      DEV_BROADCAST_HANDLE NotificationFilter = { 0 };
//      NotificationFilter.dbch_size = sizeof(DEV_BROADCAST_HANDLE);
//      NotificationFilter.dbch_devicetype = DBT_DEVTYP_HANDLE;

    // Using Win32 Shell API to register for media insert / removal events.
    LPITEMIDLIST ppidl;
    if (SHGetSpecialFolderLocation(this->GetHWND(), CSIDL_DESKTOP, &ppidl) == NOERROR) {
        SHChangeNotifyEntry shCNE;
        shCNE.pidl       = ppidl;
        shCNE.fRecursive = TRUE;
        // Returns a positive integer registration identifier (ID).
        // Returns zero if out of memory or in response to invalid parameters.
        m_ulSHChangeNotifyRegister = SHChangeNotifyRegister(this->GetHWND(),        // Hwnd to receive notification
            SHCNE_DISKEVENTS,                                                       // Event types of interest (sources)
            SHCNE_MEDIAINSERTED | SHCNE_MEDIAREMOVED,
            //SHCNE_UPDATEITEM,                                                     // Events of interest - use SHCNE_ALLEVENTS for all events
            WM_USER_MEDIACHANGED,                                                   // Notification message to be sent upon the event
            1,                                                                      // Number of entries in the pfsne array
            &shCNE);                                                                // Array of SHChangeNotifyEntry structures that
                                                                                    // contain the notifications. This array should
                                                                                    // always be set to one when calling SHChnageNotifyRegister
                                                                                    // or SHChangeNotifyDeregister will not work properly.
        assert(m_ulSHChangeNotifyRegister != 0);    // Shell notification failed
    } else {
        // Failed to get desktop location
        assert(false);
    }

    {
        static constexpr int device_count = 1;
        RAWINPUTDEVICE devices[device_count] = {};
        // multi-axis mouse (SpaceNavigator, etc.)
        devices[0].usUsagePage = 0x01;
        devices[0].usUsage = 0x08;
        if (! RegisterRawInputDevices(devices, device_count, sizeof(RAWINPUTDEVICE)))
            BOOST_LOG_TRIVIAL(error) << "RegisterRawInputDevices failed";
    }
}
#endif // _WIN32

void MainFrame::create_preset_tabs()
{
    wxGetApp().update_label_colours_from_appconfig();

    //BBS: GUI refactor
    //m_param_panel = new ParamsPanel(m_tabpanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBK_LEFT | wxTAB_TRAVERSAL);
    m_param_dialog = new ParamsDialog(m_plater);

    add_created_tab(new TabPrint(m_param_panel), "cog");
    add_created_tab(new TabPrintPlate(m_param_panel), "cog");
    add_created_tab(new TabPrintObject(m_param_panel), "cog");
    add_created_tab(new TabPrintPart(m_param_panel), "cog");
    add_created_tab(new TabPrintLayer(m_param_panel), "cog");
    add_created_tab(new TabFilament(m_param_dialog->panel()), "spool");
    /* BBS work around to avoid appearance bug */
    //add_created_tab(new TabSLAPrint(m_param_panel));
    //add_created_tab(new TabSLAMaterial(m_param_panel));
    add_created_tab(new TabPrinter(m_param_dialog->panel()), "printer");

    m_param_panel->rebuild_panels();
    m_param_dialog->panel()->rebuild_panels();
    // Each project owns its sidebar and search index. Populate it after all
    // preset pages have registered their settings, including for new projects.
    m_plater->sidebar().update_searcher();
    //m_tabpanel->AddPage(m_param_panel, "Parameters", "notebook_presets_active");
    //m_tabpanel->InsertPage(tpSettings, m_param_panel, _L("Parameters"), std::string("cog"));
}

void MainFrame::add_created_tab(Tab* panel,  const std::string& bmp_name /*= ""*/)
{
    panel->create_preset_tab();

    if (panel->type() == Preset::TYPE_PLATE) {
        wxGetApp().tabs_list.pop_back();
        wxGetApp().plate_tab = panel;
    }
    // BBS: model config
    if (panel->type() == Preset::TYPE_MODEL) {
        wxGetApp().tabs_list.pop_back();
        wxGetApp().model_tabs_list.push_back(panel);
    }
}

bool MainFrame::is_active_and_shown_tab(wxPanel* panel)
{
    if (panel == m_param_panel)
        panel = m_plater;
    else
        return m_param_dialog->IsShown();

    if (m_tabpanel->GetCurrentPage() != panel)
        return false;
    return true;
}

bool MainFrame::can_start_new_project() const
{
    /*return m_plater && (!m_plater->get_project_filename(".3mf").IsEmpty() ||
                        GetTitle().StartsWith('*')||
                        wxGetApp().has_current_preset_changes() ||
                        !m_plater->model().objects.empty());*/
    return m_plater && (m_project_tabs || !m_plater->is_background_process_slicing());
}

bool MainFrame::can_open_project() const
{
    return m_plater && (m_project_tabs || !m_plater->is_background_process_slicing());
}

bool  MainFrame::can_add_models() const
{
    return (m_plater && !m_plater->is_background_process_slicing() && !m_plater->only_gcode_mode() && !m_plater->using_exported_file());
}

bool MainFrame::can_save() const
{
    return (m_plater != nullptr) &&
        !m_plater->get_view3D_canvas3D()->get_gizmos_manager().is_in_editing_mode(false) &&
        m_plater->is_project_dirty() && !m_plater->using_exported_file() && !m_plater->only_gcode_mode();
}

bool MainFrame::can_save_as() const
{
    return (m_plater != nullptr) &&
        !m_plater->get_view3D_canvas3D()->get_gizmos_manager().is_in_editing_mode(false) && !m_plater->using_exported_file() && !m_plater->only_gcode_mode();
}

void MainFrame::save_project()
{
    save_project_as(m_plater->get_project_filename(".3mf"));
}

bool MainFrame::save_project_as(const wxString& filename)
{
    if (!m_plater) return false;
    if (filename.empty()) return m_plater->save_project(true) == wxID_YES;
    if (m_project_tabs && !m_project_tabs->confirm_save(filename, m_plater)) return false;
    ProductionPanel::restore_journal(*m_plater);
    const bool ret = m_plater->export_3mf(into_path(filename)) == 0;
    if (ret) {
//        wxGetApp().update_saved_preset_from_current_preset();
        m_plater->set_project_filename(filename);
        m_plater->reset_project_dirty_after_save();
        if (m_project_tabs) m_project_tabs->saved(m_plater);
    }
    return ret;
}

std::string MainFrame::publish_project(const Slic3r::PublishedSelection* selection, const std::string* path, std::string* error)
{
    if (m_plater == nullptr)
        return {};
    Slic3r::PublishedSelection chosen;
    if (selection == nullptr) {
        // Seed the dialog from the session selection (a remembered state or a freshly loaded
        // published 3MF); a null pointer means "fresh", keeping the dirty defaults.
        std::vector<std::string> pending_keys;
        std::vector<Slic3r::PublishedMaterialEntry> pending_material;
        bool pending_legacy_process = false;
        const bool has_prior = m_plater->get_pending_published(pending_keys, pending_material, pending_legacy_process);
        PublishSettingsDialog dlg(this, has_prior ? &pending_keys : nullptr, has_prior ? &pending_material : nullptr,
                                  pending_legacy_process);
        if (dlg.ShowModal() != wxID_OK)
            return {};
        chosen.keys      = dlg.GetPublishedKeys();
        chosen.materials = dlg.GetPublishedMaterialKeys();
        m_plater->set_pending_published(chosen.keys, chosen.materials);
    } else {
        chosen = *selection;
    }
    if (path != nullptr)
        return m_plater->export_published_3mf_to(*path, chosen, error) == 0 ? *path : std::string();
    return m_plater->export_published_3mf(chosen, error);
}

bool MainFrame::can_upload() const
{
    return true;
}

bool MainFrame::can_export_model() const
{
    return (m_plater != nullptr) && !m_plater->model().objects.empty();
}

bool MainFrame::can_export_toolpaths() const
{
    return (m_plater != nullptr) && (m_plater->printer_technology() == ptFFF) && m_plater->is_preview_shown() && m_plater->is_preview_loaded() && m_plater->has_toolpaths_to_export();
}

bool MainFrame::can_export_supports() const
{
    if ((m_plater == nullptr) || (m_plater->printer_technology() != ptSLA) || m_plater->model().objects.empty())
        return false;

    bool can_export = false;
    const PrintObjects& objects = m_plater->sla_print().objects();
    for (const SLAPrintObject* object : objects)
    {
        if (object->has_mesh(slaposPad) || object->has_mesh(slaposSupportTree))
        {
            can_export = true;
            break;
        }
    }
    return can_export;
}

bool MainFrame::can_export_gcode() const
{
    if (m_plater == nullptr)
        return false;

    if (m_plater->model().objects.empty())
        return false;

    if (m_plater->is_export_gcode_scheduled())
        return false;

    // TODO:: add other filters
    PartPlateList &part_plate_list = m_plater->get_partplate_list();
    PartPlate *current_plate = part_plate_list.get_curr_plate();
    if (!current_plate->is_slice_result_ready_for_print())
        return false;

    return true;
}

bool MainFrame::can_export_all_gcode() const
{
    if (m_plater == nullptr)
        return false;

    if (m_plater->model().objects.empty())
        return false;

    if (m_plater->is_export_gcode_scheduled())
        return false;

    // TODO:: add other filters
    PartPlateList& part_plate_list = m_plater->get_partplate_list();
    return part_plate_list.is_all_slice_results_ready_for_print();
}

bool MainFrame::can_print_3mf() const
{
    if (m_plater && !m_plater->model().objects.empty()) {
        //
    }
    return true;
}

bool MainFrame::can_send_gcode() const
{
    if (m_plater && !m_plater->model().objects.empty())
    {
        auto cfg = wxGetApp().preset_bundle->printers.get_edited_preset().config;

        const auto *print_host_opt = cfg.option<ConfigOptionString>("print_host");
        if (! print_host_opt) return false;
        else return !print_host_opt->value.empty();
    }
    return true;
}

/*bool MainFrame::can_export_gcode_sd() const
{
    if (m_plater == nullptr)
        return false;

    if (m_plater->model().objects.empty())
        return false;

    if (m_plater->is_export_gcode_scheduled())
        return false;

    // TODO:: add other filters

    return wxGetApp().removable_drive_manager()->status().has_removable_drives;
}

bool MainFrame::can_eject() const
{
	return wxGetApp().removable_drive_manager()->status().has_eject;
}*/

bool MainFrame::can_slice() const
{
#ifdef SUPPORT_BACKGROUND_PROCESSING
    bool bg_proc = wxGetApp().app_config->get("background_processing") == "1";
    return (m_plater != nullptr) ? !m_plater->model().objects.empty() && !bg_proc : false;
#else
    return (m_plater != nullptr) ? !m_plater->model().objects.empty() : false;
#endif
}

bool MainFrame::can_change_view() const
{
    switch (m_layout)
    {
    default:                   { return false; }
    //BBS GUI refactor: remove unused layout new/dlg
    case ESettingsLayout::Old: {
        int page_id = m_tabpanel->GetSelection();
        return page_id != wxNOT_FOUND && dynamic_cast<const Slic3r::GUI::Plater*>(m_tabpanel->GetPage((size_t)page_id)) != nullptr;
    }
    case ESettingsLayout::GCodeViewer: { return true; }
    }
}

bool MainFrame::can_clone() const {
    return can_select() && !m_plater->is_selection_empty();
}

bool MainFrame::can_select() const
{
    return (m_plater != nullptr) && (m_tabpanel->GetSelectedPageName() == TAB_ID_PREPARE) && !m_plater->model().objects.empty();
}

bool MainFrame::can_deselect() const
{
    return (m_plater != nullptr) && (m_tabpanel->GetSelectedPageName() == TAB_ID_PREPARE) && !m_plater->is_selection_empty();
}

bool MainFrame::can_delete() const
{
    return (m_plater != nullptr) && (m_tabpanel->GetSelectedPageName() == TAB_ID_PREPARE) && !m_plater->is_selection_empty();
}

bool MainFrame::can_delete_all() const
{
    return (m_plater != nullptr) && (m_tabpanel->GetSelectedPageName() == TAB_ID_PREPARE) && !m_plater->model().objects.empty();
}

bool MainFrame::can_reslice() const
{
    return (m_plater != nullptr) && !m_plater->model().objects.empty();
}

namespace {
// Orca: stable key persisted by the "remember last print action" preference. Reordering PrintSelectType
// must not silently remap a saved preference, so the key never derives from the enum value.
const char* print_select_type_key(MainFrame::PrintSelectType type)
{
    switch (type) {
    case MainFrame::ePrintAll:            return "print_all";
    case MainFrame::ePrintStage:          return "print_stage";
    case MainFrame::ePrintPlate:          return "print_plate";
    case MainFrame::eExportSlicedFile:    return "export_sliced_file";
    case MainFrame::eExportAllSlicedFile: return "export_all_sliced_file";
    case MainFrame::eExportGcode:         return "export_gcode";
    case MainFrame::eSendGcode:           return "send_gcode";
    case MainFrame::eSendToPrinter:       return "send_to_printer";
    case MainFrame::eSendToPrinterAll:    return "send_to_printer_all";
    case MainFrame::ePrintMultiMachine:   return "print_multi_machine";
    case MainFrame::eUploadGcode:         break; // Orca: no dropdown entry, never selectable
    }
    return "";
}

// Orca: single source for the print button and print dropdown labels
wxString print_select_type_label(MainFrame::PrintSelectType type)
{
    switch (type) {
    case MainFrame::ePrintAll:            return _L("Print project");
    case MainFrame::ePrintStage:          return _L("Print stage");
    case MainFrame::ePrintPlate:          return _L("Print plate");
    case MainFrame::eExportSlicedFile:    return _L("Export plate sliced file");
    case MainFrame::eExportAllSlicedFile: return _L("Export all sliced file");
    case MainFrame::eExportGcode:         return _L("Export G-code file");
    case MainFrame::eSendGcode:           return _L_CONTEXT("Print", "Verb");
    case MainFrame::eSendToPrinter:       return _L("Send");
    case MainFrame::eSendToPrinterAll:    return _L("Send all");
    case MainFrame::ePrintMultiMachine:   return _L("Send to Multi-device");
    case MainFrame::eUploadGcode:         break; // Orca: no dropdown entry, never selectable
    }
    return _L("Print plate");
}
} // namespace

std::vector<MainFrame::PrintSelectType> MainFrame::available_print_actions() const
{
    std::vector<PrintSelectType> actions;
    const auto preset_bundle      = wxGetApp().preset_bundle;
    const bool use_printer_agents = wxGetApp().app_config->get_bool("use_printer_agents");

    const bool independent = m_plater && m_plater->get_partplate_list().independent_setups() &&
        !m_plater->only_gcode_mode();
    if (independent) {
        actions.push_back(ePrintAll);
        if (!m_plater->get_partplate_list().get_curr_plate()->stage_id().empty())
            actions.push_back(ePrintStage);
    }

    if (preset_bundle && !preset_bundle->is_bbl_vendor() && !use_printer_agents) {
        // ThirdParty actions
        actions.push_back(eSendGcode);
        // Orca: when the printer accepts a .gcode.3mf (the "Support 3MF as gcode" option),
        // also offer exporting the sliced .gcode.3mf bundle
        const auto* use_3mf_opt = preset_bundle->printers.get_edited_preset().config.option<ConfigOptionBool>("use_3mf");
        if (use_3mf_opt != nullptr && use_3mf_opt->value)
            actions.push_back(eExportSlicedFile);
        actions.push_back(eExportGcode);
        return actions;
    }

    // Orca Slicer actions
    bool support_send      = true;
    bool support_print_all = true;
    if (preset_bundle && !preset_bundle->use_bbl_network() && !use_printer_agents) {
        support_send = false; // All 3rd print hosts do not have the send options

        const auto& cfg           = preset_bundle->printers.get_edited_preset().config;
        const auto* host_type_opt = cfg.option<ConfigOptionEnum<PrintHostType>>("host_type");
        // Only simply print support uploading all plates
        support_print_all = host_type_opt != nullptr && host_type_opt->value == PrintHostType::htSimplyPrint;
    }

    actions.push_back(ePrintPlate);
    if (support_print_all && !independent)
        actions.push_back(ePrintAll);
    if (support_send) {
        actions.push_back(eSendToPrinter);
        actions.push_back(eSendToPrinterAll);
    }
    if (enable_multi_machine)
        actions.push_back(ePrintMultiMachine);
    actions.push_back(eExportSlicedFile);
    actions.push_back(eExportAllSlicedFile);
    actions.push_back(eExportGcode);
    return actions;
}

void MainFrame::select_print_action(PrintSelectType select_type)
{
    m_print_btn->SetLabel(print_select_type_label(select_type));
    m_print_select = select_type;
    remember_print_select(select_type);
    m_print_enable = get_enable_print_status();
    m_print_btn->Enable(m_print_enable);
    this->Layout();
    fit_tab_labels(); // ORCA on label change
}

void MainFrame::remember_print_select(PrintSelectType select_type)
{
    if (!wxGetApp().app_config->get_bool("remember_print_action"))
        return;
    // AppConfig is marked dirty here and flushed by the regular autosave
    wxGetApp().app_config->set("last_print_action", print_select_type_key(select_type));
}

bool MainFrame::get_remembered_print_select(PrintSelectType& out) const
{
    if (!wxGetApp().app_config->get_bool("remember_print_action"))
        return false;
    const std::string saved = wxGetApp().app_config->get("last_print_action");
    if (saved.empty())
        return false;
    // Orca: only restore an action the current printer actually offers in the dropdown
    for (PrintSelectType type : available_print_actions()) {
        if (saved == print_select_type_key(type)) {
            out = type;
            return true;
        }
    }
    return false;
}

wxBoxSizer* MainFrame::create_side_tools()
{
    enable_multi_machine = wxGetApp().is_enable_multi_machine();
    int em = em_unit();
    wxBoxSizer* sizer = new wxBoxSizer(wxHORIZONTAL);

    m_slice_select = eSlicePlate;
    m_print_select = ePrintPlate;

    auto slice_panel = new wxPanel(this,wxID_ANY,wxDefaultPosition,wxDefaultSize);
    auto print_panel = new wxPanel(this,wxID_ANY,wxDefaultPosition,wxDefaultSize);
    slice_panel->SetBackgroundColour(StateColor::darkModeColorFor(wxColour("#3B4446")));
    print_panel->SetBackgroundColour(StateColor::darkModeColorFor(wxColour("#3B4446")));

    m_slice_btn = new SideButton(slice_panel, _L("Slice plate"), "");
    m_slice_option_btn = new SideButton(slice_panel, "", "sidebutton_dropdown", 0, 14);
    m_slice_option_btn->SetToolTip(_L("Choose what to slice"));
    m_slice_cancel_btn = new ::Button(slice_panel, _L("Cancel"));
    m_slice_cancel_btn->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
    m_slice_cancel_btn->Hide();
    m_slice_cancel_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
        event.Skip();
        m_plater->cancel_slice_batch();
        update_slice_print_status(eEventSliceUpdate);
    });
    m_print_btn = new SideButton(print_panel, _L("Print plate"), "");
    m_print_option_btn = new SideButton(print_panel, "", "sidebutton_dropdown", 0, 14);

    // Orca: restore the last used print/export action if the user opted to remember it
    PrintSelectType remembered_print_select;
    if (get_remembered_print_select(remembered_print_select)) {
        m_print_select = remembered_print_select;
        m_print_btn->SetLabel(print_select_type_label(remembered_print_select));
        fit_tab_labels(); // ORCA on label change
    }

    auto slice_sizer = new wxBoxSizer(wxHORIZONTAL);
    slice_sizer->Add(m_slice_btn, 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(1));
    slice_sizer->Add(m_slice_option_btn, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(1));
    slice_sizer->Add(m_slice_cancel_btn, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(8));
    slice_panel->SetSizer(slice_sizer);

    auto print_sizer = new wxBoxSizer(wxHORIZONTAL);
    print_sizer->Add(m_print_option_btn, 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(1));
    print_sizer->Add(m_print_btn, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(1));
    print_panel->SetSizer(print_sizer);

    update_side_button_style();
    m_slice_option_btn->Enable();
    m_print_option_btn->Enable();
    //sizer->Add(FromDIP(15), 0, 0, 0, 0);
    m_recording = new RecordingIndicator(this);
    m_recording->Hide();
    sizer->Add(m_recording, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(15));
    sizer->Add(slice_panel);
    sizer->Add(FromDIP(15), 0, 0, 0, 0);
    sizer->Add(print_panel);
    sizer->Add(FromDIP(19), 0, 0, 0, 0);

    sizer->Layout();

    m_filament_group_popup = new FilamentGroupPopup(m_slice_btn);

    auto try_hover_pop_up = [this]() {
#ifdef __APPLE__
        if (!IsActive()) {
            return;
        }
#endif
        wxPoint pos = m_slice_btn->ClientToScreen(wxPoint(0, 0));
        pos.y += m_slice_btn->GetRect().height * 1.25;
        pos.x -= (m_slice_option_btn->GetRect().width + FromDIP(380) * 0.6);
        auto curr_plate = this->m_plater->get_partplate_list().get_curr_plate();
        m_filament_group_popup->SetPosition(pos);
        m_filament_group_popup->tryPopup(m_plater, curr_plate, m_slice_select == eSliceAll);
        };

#ifndef __linux__
// in linux plateform, the pop up will taker over the mouse event and make the slice button cannot handle click event
    // this pannel is used to trigger hover when button is disabled
    slice_panel->Bind(wxEVT_ENTER_WINDOW, [this,try_hover_pop_up](auto& event) {
        if (!m_slice_menu_open)
            try_hover_pop_up();
        });

    slice_panel->Bind(wxEVT_LEAVE_WINDOW, [this](auto& event) {
        m_filament_group_popup->tryClose();
        });

    m_slice_btn->Bind(wxEVT_ENTER_WINDOW, [this, try_hover_pop_up](auto& event) {
        if (!m_slice_menu_open)
            try_hover_pop_up();
        });

    m_slice_btn->Bind(wxEVT_LEAVE_WINDOW, [this](auto& event) {
        m_filament_group_popup->tryClose();
        });
#endif

    m_slice_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
        event.Skip();
        if (!get_enable_slice_status()) return;
        m_plater->exit_gizmo();
        m_plater->update(true, true);
        // Preserve the existing single-plate filament grouping prompt. Batch
        // validation belongs to each queued plate's own setup, not the active palette.
        if (m_plater->slice_scope() == Plater::SliceScope::Plate) {
            auto* plate = m_plater->get_partplate_list().get_curr_plate();
#ifdef __linux__
            auto* preset = wxGetApp().preset_bundle;
            const bool force_grouping = preset && preset->is_bbl_vendor() && preset->get_printer_extruder_count() == 2;
#else
            const bool force_grouping = false;
#endif
            if (!try_pop_up_before_slice(false, m_plater, plate, force_grouping)) return;
        }
        m_plater->slice_selected_scope();
        update_slice_print_status(eEventSliceUpdate);
    });

    m_print_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event)
        {
            event.Skip();
            if (m_plater->slice_batch_running()) return;
            //this->m_plater->select_view_3D("Preview");
            if (m_print_select == ePrintAll || m_print_select == ePrintStage || m_print_select == ePrintPlate || m_print_select == ePrintMultiMachine)
            {
                m_plater->apply_background_progress();
                // check valid of print
                m_print_enable = get_enable_print_status();
                m_print_btn->Enable(m_print_enable);
                if (m_print_enable) {
                    if (m_print_select == ePrintAll)
                        wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_PRINT_ALL));
                    if (m_print_select == ePrintStage) {
                        const auto stage = m_plater->get_partplate_list().get_curr_plate()->stage_id();
                        wxWeakRef<Plater> weak(m_plater);
                        m_plater->CallAfter([weak, stage] {
                            if (weak && !weak->IsBeingDeleted() && !wxGetApp().is_closing())
                                weak->print_scope(Plater::SliceScope::Stage, stage);
                        });
                    }
                    if (m_print_select == ePrintPlate)
                        wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_PRINT_PLATE));
                    if(m_print_select == ePrintMultiMachine)
                         wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_PRINT_MULTI_MACHINE));
                }
            }
            else if (m_print_select == eExportGcode)
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_EXPORT_GCODE));
            else if (m_print_select == eSendGcode)
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_SEND_GCODE));
            else if (m_print_select == eUploadGcode)
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_UPLOAD_GCODE));
            else if (m_print_select == eExportSlicedFile)
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_EXPORT_SLICED_FILE));
            else if (m_print_select == eExportAllSlicedFile)
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_EXPORT_ALL_SLICED_FILE));
            else if (m_print_select == eSendToPrinter)
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_SEND_TO_PRINTER));
            else if (m_print_select == eSendToPrinterAll)
                wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_SEND_TO_PRINTER_ALL));
            /* else if (m_print_select == ePrintMultiMachine)
                 wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_PRINT_MULTI_MACHINE));*/
        });

    m_slice_option_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
        event.Skip();
        if (m_plater->slice_batch_running() || m_plater->is_background_process_slicing()) return;
        wxWeakRef<MainFrame> weak(this);
        const auto defer = [weak](std::function<void(MainFrame&)> action) {
            if (weak && !weak->IsBeingDeleted()) weak->CallAfter([weak, action = std::move(action)]() {
                if (weak && !weak->IsBeingDeleted()) action(*weak);
            });
        };
        wxMenu menu;
        const auto choose = [defer](Plater::SliceScope scope, const std::string& stage_id = std::string()) {
            defer([scope, stage_id](MainFrame& frame) {
                frame.m_plater->set_slice_scope(scope, stage_id);
                frame.update_slice_print_status(eEventPlateUpdate);
            });
        };
        auto* plate = append_menu_check_item(&menu, wxID_ANY, _L("Slice plate"), _L("Slice the active plate"),
            [choose](wxCommandEvent&) { choose(Plater::SliceScope::Plate); }, &menu, []() { return true; },
            [weak]() { return weak && weak->m_plater->slice_scope() == Plater::SliceScope::Plate; });
        plate->Check(m_plater->slice_scope() == Plater::SliceScope::Plate);
        auto* stages = new wxMenu();
        wxInfoDC menu_dc(m_slice_option_btn);
        menu_dc.SetFont(m_slice_option_btn->GetFont());
        for (const auto& stage : m_plater->get_partplate_list().stages()) {
            wxString name = wxControl::Ellipsize(from_u8(stage.name), menu_dc, wxELLIPSIZE_END, FromDIP(320));
            name.Replace("&", "&&");
            auto* item = append_menu_check_item(stages, wxID_ANY, name, from_u8(stage.name),
                [choose, id = stage.id](wxCommandEvent&) { choose(Plater::SliceScope::Stage, id); }, stages, []() { return true; },
                [weak, id = stage.id]() { return weak && weak->m_plater->slice_scope() == Plater::SliceScope::Stage &&
                    weak->m_plater->slice_scope_stage_id() == id; });
            item->Check(m_plater->slice_scope() == Plater::SliceScope::Stage && m_plater->slice_scope_stage_id() == stage.id);
        }
        auto* stage_choice = menu.AppendSubMenu(stages, _L("Slice stage"));
        stage_choice->Enable(!m_plater->get_partplate_list().stages().empty());
        auto* project = append_menu_check_item(&menu, wxID_ANY, _L("Slice project"), _L("Slice every plate in this project"),
            [choose](wxCommandEvent&) { choose(Plater::SliceScope::Project); }, &menu, []() { return true; },
            [weak]() { return weak && weak->m_plater->slice_scope() == Plater::SliceScope::Project; });
        project->Check(m_plater->slice_scope() == Plater::SliceScope::Project);
        menu.AppendSeparator();
        if (m_plater->printer_technology() == ptFFF && !m_plater->only_gcode_mode() && !m_plater->using_exported_file()) {
            const wxString reslice_label = m_plater->slice_scope() == Plater::SliceScope::Plate ? _L("Reslice plate") :
                m_plater->slice_scope() == Plater::SliceScope::Stage ? _L("Reslice stage") : _L("Reslice everything");
            auto* reslice = append_menu_item(&menu, wxID_ANY, reslice_label,
                _L("Recalculate these plates, including their current results"),
                [defer](wxCommandEvent&) { defer([](MainFrame& frame) { frame.m_plater->slice_selected_scope(true); }); }, "", &menu);
            reslice->Enable(m_plater->can_slice_scope(true));
            append_menu_item(&menu, wxID_ANY, _L("Filament needed…"), _L("See the filament needed for this choice"),
                [defer](wxCommandEvent&) { defer([](MainFrame& frame) { frame.m_plater->show_filament_usage_report(); }); }, "", &menu);
        }
        m_filament_group_popup->tryClose();
        m_slice_menu_open = true;
        m_slice_option_btn->PopupMenu(&menu, wxPoint(0, m_slice_option_btn->GetSize().y));
        if (weak && !weak->IsBeingDeleted()) m_slice_menu_open = false;
    });

    m_print_option_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event)
        {
            event.Skip();
            if (m_plater->slice_batch_running()) return;
            SidePopup* p = new SidePopup(this);
            for (PrintSelectType type : available_print_actions()) {
                SideButton* btn = new SideButton(p, print_select_type_label(type), "");
                btn->SetCornerRadius(0);
                btn->Bind(wxEVT_BUTTON, [this, p, type](wxCommandEvent&) {
                    select_print_action(type);
                    p->Dismiss();
                    });
                p->append_button(btn);
            }
            p->Popup(m_print_btn);
        }
    );

    /*
    Button * aux_btn = new Button(this, _L("Auxiliary"));
    aux_btn->SetBackgroundColour(0x3B4446);
    aux_btn->Bind(wxEVT_BUTTON, [](auto e) {
        wxGetApp().sidebar().show_auxiliary_dialog();
    });
    sizer->Add(aux_btn, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, 1 * em / 10);
    */
    sizer->Add(FromDIP(19), 0, 0, 0, 0);

    return sizer;
}

bool MainFrame::get_enable_slice_status()
{
    if (!m_plater || m_plater->slice_batch_running() || m_plater->is_background_process_slicing() ||
        m_plater->only_gcode_mode() || m_plater->using_exported_file()) return false;
    return m_plater->can_slice_scope();
}

bool MainFrame::get_enable_print_status()
{
    const bool enable = print_action_enabled(PrintSelectType(m_print_select));
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": m_print_select %1%, enable= %2% ")%m_print_select %enable;
    return enable;
}

bool MainFrame::print_action_enabled(PrintSelectType action)
{
    if (m_plater->slice_batch_running()) return false;
    bool enable = true;

    PartPlateList &part_plate_list = m_plater->get_partplate_list();
    PartPlate *current_plate = part_plate_list.get_curr_plate();
    bool is_all_plates = wxGetApp().plater()->get_preview_canvas3D()->is_all_plates_selected();
    if (action == ePrintStage)
        return m_plater->can_print_scope(Plater::SliceScope::Stage, current_plate->stage_id());
    if (action == ePrintAll && part_plate_list.independent_setups() && !m_plater->only_gcode_mode())
        return m_plater->can_print_scope(Plater::SliceScope::Project);
    if (action == ePrintAll)
    {
        if (!part_plate_list.is_all_slice_results_ready_for_print())
        {
            enable = false;
        }
    }
    else if (action == ePrintPlate)
    {
        if (!current_plate->is_slice_result_ready_for_print())
        {
            enable = false;
        }
        enable = enable && !is_all_plates;
    }
    else if (action == eExportGcode)
    {
        if (!current_plate->is_slice_result_valid())
        {
            enable = false;
        }
        enable = enable && !is_all_plates;
    }
    else if (action == eSendGcode)
    {
        if (!current_plate->is_slice_result_valid())
            enable = false;
        if (!can_send_gcode())
            enable = false;
        enable = enable && !is_all_plates;
    }
    else if (action == eUploadGcode)
    {
        if (!current_plate->is_slice_result_valid())
            enable = false;
        if (!can_send_gcode())
            enable = false;
        enable = enable && !is_all_plates;
    }
    else if (action == eExportSlicedFile)
    {
        if (!current_plate->is_slice_result_ready_for_export())
        {
            enable = false;
        }
        enable = enable && !is_all_plates;
	}
	else if (action == eSendToPrinter)
	{
		if (!current_plate->is_slice_result_ready_for_print())
		{
			enable = false;
		}
        enable = enable && !is_all_plates;
	}
    else if (action == eSendToPrinterAll)
    {
        if (!part_plate_list.is_all_slice_results_ready_for_print())
        {
            enable = false;
        }
    }
    else if (action == eExportAllSlicedFile)
    {
        if (!part_plate_list.is_all_slice_result_ready_for_export())
        {
            enable = false;
        }
    }
    else if (action == ePrintMultiMachine)
    {
        if (!current_plate->is_slice_result_ready_for_print())
        {
            enable = false;
        }
        enable = enable && !is_all_plates;
    }

    return enable;
}

void MainFrame::update_side_button_style()
{
    // BBS
    int em = em_unit();

    /*m_slice_btn->SetLayoutStyle(1);
    m_slice_btn->SetTextLayout(SideButton::EHorizontalOrientation::HO_Center, FromDIP(15));
    m_slice_btn->SetMinSize(wxSize(-1, FromDIP(24)));
    m_slice_btn->SetCornerRadius(FromDIP(12));
    m_slice_btn->SetExtraSize(wxSize(FromDIP(38), FromDIP(10)));
    m_slice_btn->SetBottomColour(wxColour(0x3B4446));*/
    StateColor m_btn_bg_enable = StateColor(
        std::pair<wxColour, int>(wxColour(0, 137, 123), StateColor::Pressed),
        std::pair<wxColour, int>(wxColour(48, 221, 112), StateColor::Hovered),
        std::pair<wxColour, int>(wxColour("#009688"), StateColor::Normal)
    );

    // m_publish_btn->SetMinSize(wxSize(FromDIP(125), FromDIP(24)));
    // m_publish_btn->SetCornerRadius(FromDIP(12));
    // m_publish_btn->SetBackgroundColor(m_btn_bg_enable);
    // m_publish_btn->SetBorderColor(m_btn_bg_enable);
    // m_publish_btn->SetBackgroundColour(wxColour(59,68,70));
    // m_publish_btn->SetTextColor(StateColor::darkModeColorFor("#FFFFFE"));

    m_slice_btn->SetTextLayout(SideButton::EHorizontalOrientation::HO_Left, FromDIP(15));
    m_slice_btn->SetLayoutStyle(2);
    m_slice_btn->SetCornerRadius(FromDIP(12));
    m_slice_btn->SetExtraSize(wxSize(FromDIP(38), FromDIP(10)));
    m_slice_btn->SetMinSize(wxSize(-1, FromDIP(24)));

    m_slice_option_btn->SetTextLayout(SideButton::EHorizontalOrientation::HO_Center);
    m_slice_option_btn->SetLayoutStyle(2);
    m_slice_option_btn->SetCornerRadius(FromDIP(12));
    m_slice_option_btn->SetExtraSize(wxSize(FromDIP(10), FromDIP(10)));
    m_slice_option_btn->SetIconOffset(FromDIP(2));
    m_slice_option_btn->SetMinSize(wxSize(FromDIP(24), FromDIP(24)));

    m_print_btn->SetTextLayout(SideButton::EHorizontalOrientation::HO_Left, FromDIP(15));
    m_print_btn->SetCornerRadius(FromDIP(12));
    m_print_btn->SetExtraSize(wxSize(FromDIP(38), FromDIP(10)));
    m_print_btn->SetMinSize(wxSize(-1, FromDIP(24)));

    m_print_option_btn->SetTextLayout(SideButton::EHorizontalOrientation::HO_Center);
    m_print_option_btn->SetCornerRadius(FromDIP(12));
    m_print_option_btn->SetExtraSize(wxSize(FromDIP(10), FromDIP(10)));
    m_print_option_btn->SetIconOffset(FromDIP(2));
    m_print_option_btn->SetMinSize(wxSize(FromDIP(24), FromDIP(24)));

    // Keep panel backgrounds in sync with SideButton's darkModeColorFor(#3B4446) bottom strip
    auto bg = StateColor::darkModeColorFor(wxColour("#3B4446"));
    m_slice_btn->GetParent()->SetBackgroundColour(bg);
    m_print_btn->GetParent()->SetBackgroundColour(bg);
}

void MainFrame::update_slice_print_status(SlicePrintEventType event, bool can_slice, bool can_print)
{
    if (!m_plater || !m_slice_btn || !m_print_btn) return;
    const auto scope = m_plater->slice_scope();
    m_slice_select = scope == Plater::SliceScope::Project ? eSliceAll :
        scope == Plater::SliceScope::Stage ? eSliceStage : eSlicePlate;
    const bool running = m_plater->slice_batch_running();
    const wxString full_label = running ? m_plater->slice_batch_label() :
        scope == Plater::SliceScope::Plate ? _L("Slice plate") :
        scope == Plater::SliceScope::Project ? _L("Slice project") : format_wxstr(_L("Slice %1%"), m_plater->slice_scope_label());
    wxInfoDC dc(m_slice_btn);
    dc.SetFont(m_slice_btn->GetFont());
    const wxString label = wxControl::Ellipsize(full_label, dc, running ? wxELLIPSIZE_MIDDLE : wxELLIPSIZE_END, FromDIP(250));
    const bool label_changed = m_slice_btn->GetLabel() != label;
    if (label_changed) m_slice_btn->SetLabel(label);
    m_slice_btn->SetToolTip(full_label);
    const bool cancel_changed = m_slice_cancel_btn && m_slice_cancel_btn->IsShown() != (running && m_slice_btn->IsShown());
    if (m_slice_cancel_btn) m_slice_cancel_btn->Show(running && m_slice_btn->IsShown());
    if (m_slice_option_btn) m_slice_option_btn->Enable(!running && !m_plater->is_background_process_slicing());
    bool enable_print = true, enable_slice = true;

    if (!can_slice)
    {
        if (m_slice_select == eSlicePlate)
            enable_slice = false;
    }
    if (!can_print)
        enable_print = false;


    //process print logic
    if (enable_print)
    {
        enable_print = get_enable_print_status();
    }

    //process slice logic
    if (enable_slice)
    {
        enable_slice = get_enable_slice_status();
    }

    bool old_slice_status = m_slice_btn->IsEnabled();

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(" m_slice_select %1%: can_slice= %2%, can_print %3%, enable_slice %4%, enable_print %5% ")%m_slice_select % can_slice %can_print %enable_slice %enable_print;
    m_print_btn->Enable(enable_print);
    m_slice_btn->Enable(enable_slice);
    m_print_option_btn->Enable(!running);
    m_slice_enable = enable_slice;
    m_print_enable = enable_print;

    if (!old_slice_status && enable_slice)
        m_plater->reset_check_status();

    if (label_changed || cancel_changed) {
        m_slice_btn->GetParent()->Layout();
        Layout();
        fit_tab_labels();
    }

    if (wxGetApp().mainframe)
        wxGetApp().plater()->update_title_dirty_status();
}


void MainFrame::on_dpi_changed(const wxRect& suggested_rect)
{
    ModelLibraryPanel::when_built([](ModelLibraryPanel& library) { library.msw_rescale(); });
    wxGetApp().update_fonts(this);
    this->SetFont(this->normal_font());

#ifdef _MSW_DARK_MODE
    // update common mode sizer
    if (!wxGetApp().tabs_as_menu())
        dynamic_cast<Notebook*>(m_tabpanel)->Rescale();
#endif

#ifndef __APPLE__
    // BBS
    m_topbar->Rescale();
#endif

    m_tabpanel->Rescale();

    update_side_button_style();

    m_slice_btn->Rescale();
    m_print_btn->Rescale();
    m_slice_option_btn->Rescale();
    if (m_slice_cancel_btn) m_slice_cancel_btn->Rescale();
    m_print_option_btn->Rescale();

    // update Plater
    wxGetApp().plater()->msw_rescale();

    // update Tabs
    //BBS GUI refactor: remove unused layout new/dlg
    //if (m_layout != ESettingsLayout::Dlg) // Do not update tabs if the Settings are in the separated dialog
    m_param_panel->msw_rescale();
    // A panel mid-build gets the pass once it is complete.
    ProjectPanel::when_built([](ProjectPanel& project) { project.msw_rescale(); });
    MonitorPanel::when_built([](MonitorPanel& monitor) { monitor.msw_rescale(); });
    MultiMachinePage::when_built([](MultiMachinePage& multi_machine) { multi_machine.msw_rescale(); });
    CalibrationPanel::when_built([](CalibrationPanel& calibration) { calibration.msw_rescale(); });
#ifdef SLIC3R_CAD
    DesignPanel::when_built([](DesignPanel& design) { design.msw_rescale(); });
#endif

    // BBS
#if 0
    for (size_t id = 0; id < m_menubar->GetMenuCount(); id++)
        msw_rescale_menu(m_menubar->GetMenu(id));
#endif

    // Workarounds for correct Window rendering after rescale

    /* Even if Window is maximized during moving,
     * first of all we should imitate Window resizing. So:
     * 1. cancel maximization, if it was set
     * 2. imitate resizing
     * 3. set maximization, if it was set
     */
    const bool is_maximized = this->IsMaximized();
    if (is_maximized)
        this->Maximize(false);

    /* To correct window rendering (especially redraw of a status bar)
     * we should imitate window resizing.
     */
    const wxSize& sz = this->GetSize();
    this->SetSize(sz.x + 1, sz.y + 1);
    this->SetSize(sz);

    this->Maximize(is_maximized);

    fit_tab_labels(); // ORCA
}

void MainFrame::on_sys_color_changed()
{
    ModelLibraryPanel::when_built([](ModelLibraryPanel& library) { library.sys_color_changed(); });
    wxBusyCursor wait;

    // update label colors in respect to the system mode
    wxGetApp().init_label_colours();

#ifndef __WINDOWS__
    wxGetApp().force_colors_update();
    wxGetApp().update_ui_from_settings();
#endif //__APPLE__

#ifdef __WXMSW__
    wxGetApp().UpdateDarkUI(m_tabpanel);
 //   m_statusbar->update_dark_ui();
#ifdef _MSW_DARK_MODE
    // update common mode sizer
    if (!wxGetApp().tabs_as_menu())
        dynamic_cast<Notebook*>(m_tabpanel)->Rescale();
#endif
#endif

    if (DiffPresetDialog* dialog = DiffPresetDialog::if_built())
        dialog->on_sys_color_changed();

    // BBS
    m_tabpanel->Rescale();
    m_param_panel->msw_rescale();

    // update Plater
    wxGetApp().plater()->sys_color_changed();
    MonitorPanel::when_built([](MonitorPanel& monitor) { monitor.on_sys_color_changed(); });
    CalibrationPanel::when_built([](CalibrationPanel& calibration) { calibration.on_sys_color_changed(); });
#ifdef SLIC3R_CAD
    DesignPanel::when_built([](DesignPanel& design) { design.on_sys_color_changed(); });
#endif
    // update Tabs
    for (auto tab : wxGetApp().tabs_list)
        tab->sys_color_changed();
    for (auto tab : wxGetApp().model_tabs_list)
        tab->sys_color_changed();
    wxGetApp().plate_tab->sys_color_changed();

    MenuFactory::sys_color_changed(m_menubar);

    WebView::RecreateAll();

    this->Refresh();
}

// On macOS, we use system menu bar, which handles the key accelerators automatically and breaks key handling in normal typing
// See https://github.com/OrcaSlicer/OrcaSlicer/issues/8152
// So we disable some of the accelerators on macOS, by replacing the accelerator seperator to a hyphen.
#ifdef __APPLE__
static const wxString sep = " - ";
#else
static const wxString sep = "\t";
#endif

wxString MainFrame::shortcut_label(const wxString& label, Shortcut shortcut, bool accelerator)
{
    const ShortcutRegistry& shortcuts = wxGetApp().shortcuts();
    if (accelerator) {
        const std::string accel = shortcuts.accelerator(shortcut);
        if (!accel.empty())
            return label + "	" + from_u8(accel);
    }
    const std::string text = shortcuts.display(shortcut);
    return text.empty() ? label : label + sep + from_u8(text);
}

void MainFrame::update_shortcut_labels()
{
    for (const ShortcutMenuItem& entry : m_shortcut_menu_items)
        entry.item->SetItemLabel(shortcut_label(entry.label, entry.shortcut, entry.accelerator));
    if (RunScriptPanel* panel = wxGetApp().run_script_panel_if_built())
        panel->shortcuts_changed();
}

wxString MainFrame::menu_item_label(const wxMenuItem& item) const
{
#ifdef __APPLE__
    for (const ShortcutMenuItem& entry : m_shortcut_menu_items)
        if (entry.item == &item)
            return wxMenuItem::GetLabelText(entry.label);
    for (const auto& [shown, label] : m_key_text_items)
        if (shown == &item)
            return wxMenuItem::GetLabelText(label);
#endif
    return item.GetItemLabelText();
}

CodeEditorWindow* MainFrame::focused_code_editor() const
{
    const wxWindow* focus = wxWindow::FindFocus();
    if (RunScriptPanel* panel = wxGetApp().run_script_panel_if_built(); panel != nullptr && panel->owns_focus(focus))
        return panel;
    if (auto* replay = dynamic_cast<ActionReplayDialog*>(m_action_replay.get()); replay != nullptr && replay->owns_focus(focus))
        return replay;
    return nullptr;
}

bool MainFrame::forward_to_editor(const char* action)
{
    CodeEditorWindow* editor = focused_code_editor();
    if (editor == nullptr)
        return false;
    editor->forward_action(action);
    return true;
}

bool MainFrame::editor_clipboard(char command)
{
    CodeEditorWindow* editor = focused_code_editor();
    if (editor == nullptr)
        return false;
    // Through the web view, whose clipboard events the editor takes.
    if (wxWebView* web = editor->web_view()) {
        if (command == 'x')
            web->Cut();
        else if (command == 'c')
            web->Copy();
        else
            web->Paste();
    }
    return true;
}

// While a code editor has the focus, a shortcut menu item whose key the editor takes is disabled, so the key reaches the
// editor: a chord the page reported its editor binds, or a key with no modifier other than Shift. Save, the Edit items the
// editor takes over and File › Run Script stay. The chords are compared, so this follows a rebinding.
void MainFrame::bind_code_editor_menu_rule()
{
    static const std::set<Shortcut> kept{Shortcut::SaveProject, Shortcut::SaveProjectAs, Shortcut::Undo,  Shortcut::Redo,
                                         Shortcut::Cut,         Shortcut::Copy,          Shortcut::Paste, Shortcut::SelectAll,
                                         Shortcut::ToggleRunScript};
    for (const ShortcutMenuItem& entry : m_shortcut_menu_items) {
        if (kept.count(entry.shortcut) != 0)
            continue;
        // Bound after the item's own handler, so it runs first; an item it leaves alone goes on to that handler.
        Bind(wxEVT_UPDATE_UI, [this, shortcut = entry.shortcut](wxUpdateUIEvent& evt) {
            const CodeEditorWindow* editor = focused_code_editor();
            const KeyChord          chord  = wxGetApp().shortcuts().binding(shortcut);
            if (editor != nullptr && chord.valid() &&
                ((chord.modifiers & ~wxMOD_SHIFT) == 0 || editor->editor_keys().count(chord.to_string()) != 0)) {
                evt.Enable(false);
                return;
            }
            evt.Skip();
        }, entry.item->GetId());
    }
}

wxMenu* MainFrame::generate_help_menu()
{
    wxMenu* helpMenu = new wxMenu();

    // shortcut key
    append_shortcut_item(helpMenu, Shortcut::KeyboardShortcuts, false, _L("Keyboard Shortcuts"), _L("Show the list of keyboard shortcuts"),
        [](wxCommandEvent&) { wxGetApp().keyboard_shortcuts(ShortcutContext::Global); });
    // Show Beginner's Tutorial
    append_menu_item(helpMenu, wxID_ANY, _L("Setup Wizard"), _L("Setup Wizard"), [](wxCommandEvent &) {wxGetApp().ShowUserGuide();});

    helpMenu->AppendSeparator();

    // Open Config Folder
    append_menu_item(helpMenu, wxID_ANY, _L("Show Configuration Folder"), _L("Show Configuration Folder"),
        [](wxCommandEvent&) { Slic3r::GUI::desktop_open_datadir_folder(); });

    append_menu_item(helpMenu, wxID_ANY, _L("Migrate Filament Presets"),
        _L("Bring back filament presets that a profile update removed from printers they were made for"),
        [](wxCommandEvent&) { wxGetApp().check_legacy_user_filament_presets(true); });

    helpMenu->AppendSeparator();

    // Troubleshoot center
    append_menu_item(helpMenu, wxID_ANY, _L("Troubleshoot Center"), "",
        [](wxCommandEvent&) { wxGetApp().troubleshoot(); });

    append_menu_item(helpMenu, wxID_ANY, _L("Open Network Test"), _L("Open Network Test"), [](wxCommandEvent&) {
            NetworkTestDialog dlg(wxGetApp().mainframe);
            dlg.ShowModal();
        });

    if (wxGetApp().is_editor()) {
        append_menu_item(helpMenu, wxID_ANY, _L("Benchmark Current Preview"), _L("Measure navigation and moving through layers in the open sliced preview"),
            [](wxCommandEvent&) { run_scene_benchmark(true); });
        append_menu_item(helpMenu, wxID_ANY, _L("Benchmark 3D Scene"), _L("Measure how fast the 3D scene renders in Prepare and Preview"),
            [](wxCommandEvent&) { run_scene_benchmark(); });
    }

    // Screenshots and recordings of the app, for a bug report or a how-to; the Speed Dial has them too.
    if (wxGetApp().is_editor()) {
        helpMenu->AppendSeparator();
        append_menu_item(helpMenu, wxID_ANY, _L("Take Screenshot"), _L("Save a picture of the main window"),
            [](wxCommandEvent&) { NativeCommands::notify_result(NativeCommands::run("window_save_screenshot")); });
        append_menu_item(helpMenu, wxID_ANY, _L("Start Recording") + dots, _L("Record a video of the main window"),
            [](wxCommandEvent&) { NativeCommands::notify_result(NativeCommands::run("recording_start")); }, "", nullptr,
            []() { return !NativeCommands::recording_active(); }, this);
        append_menu_item(helpMenu, wxID_ANY, _L("Stop Recording"), _L("Stop the recording and save it"),
            [](wxCommandEvent&) { NativeCommands::notify_result(NativeCommands::run("recording_stop")); }, "", nullptr,
            []() { return NativeCommands::recording_active(); }, this);
    }

    helpMenu->AppendSeparator();

    append_menu_item(helpMenu, wxID_ANY, _L("Show Tip of the Day"), _L("Show Tip of the Day"), [](wxCommandEvent&) {
        wxGetApp().plater()->get_dailytips()->open();
        wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
        });

    // Report a bug
    //append_menu_item(helpMenu, wxID_ANY, _L("Report Bug(TODO)"), _L("Report a bug of Porca"),
    //    [](wxCommandEvent&) {
    //        //TODO
    //    });
    // Check New Version
    append_menu_item(helpMenu, wxID_ANY, _L("Porca Release Notes"),
        _L("See what changed in Porca"), [](wxCommandEvent&) {
            const auto path = (boost::filesystem::path(resources_dir()) / "porca-release-notes.txt").string();
            boost::nowide::ifstream input(path);
            std::string notes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            MessageDialog dialog(wxGetApp().mainframe,
                notes.empty() ? _L("Porca release notes are unavailable.") : from_u8(notes),
                _L("Porca Release Notes"), wxOK);
            dialog.ShowModal();
        });
    append_menu_item(helpMenu, wxID_ANY, _L("Check for Updates"), _L("Check for Updates"),
        [](wxCommandEvent&) {
            wxGetApp().check_new_version_sf(true, 1);
        }, "", nullptr, []() {
            return true;
        });

    // About
#ifndef __APPLE__
    wxString about_title = wxString::Format(_L("&About %s"), "Porca");
    append_menu_item(helpMenu, wxID_ANY, about_title, about_title,
            [](wxCommandEvent&) { Slic3r::GUI::about(); });
#endif

    return helpMenu;
}


static void add_common_publish_menu_items(wxMenu* publish_menu, MainFrame* mainFrame)
{
#ifndef __WINDOWS__
    append_menu_item(publish_menu, wxID_ANY, _L("Upload Models"), _L("Upload Models"),
        [](wxCommandEvent&) {
            if (!wxGetApp().getAgent()) {
                BOOST_LOG_TRIVIAL(info) << "publish: no agent";
                return;
            }

            json j;
            NetworkAgent* agent = GUI::wxGetApp().getAgent();

            //if (GUI::wxGetApp().plater()->model().objects.empty()) return;
            wxGetApp().open_publish_page_dialog();
        });

    append_menu_item(publish_menu, wxID_ANY, _L("Download Models"), _L("Download Models"),
        [](wxCommandEvent&) {
            if (!wxGetApp().getAgent()) {
                BOOST_LOG_TRIVIAL(info) << "publish: no agent";
                return;
}

            //if (GUI::wxGetApp().plater()->model().objects.empty()) return;
            wxGetApp().open_mall_page_dialog();
        });
#endif
}

void MainFrame::add_common_view_menu_items(wxMenu* view_menu, std::function<bool(void)> can_change_view)
{
    if (wxGetApp().app_config->get_bool("independent_plate_setups")) {
        // Native menu navigation also exposes these custom-drawn tabs to assistive tools.
        append_menu_item(view_menu, wxID_ANY, _L("Prepare"), wxEmptyString,
            [this](wxCommandEvent&) { select_tab(TAB_ID_PREPARE); });
    }
    append_menu_item(view_menu, wxID_ANY, _L("Devices"), wxEmptyString,
        [](wxCommandEvent&) { open_printer_devices(); });
    view_menu->AppendSeparator();
    auto can_switch_plate = [this]() {
        return m_plater && !m_plater->is_loading_project() &&
               m_plater->get_partplate_list().independent_setups() &&
               m_plater->get_partplate_list().get_plate_count() > 1;
    };
    for (const int direction : {-1, 1}) {
        append_menu_item(view_menu, wxID_ANY,
            direction < 0 ? _L("Previous plate") : _L("Next plate"), wxEmptyString,
            [this, direction](wxCommandEvent&) {
                auto& plates = m_plater->get_partplate_list();
                const int count = plates.get_plate_count();
                if (count > 1)
                    m_plater->select_plate((plates.get_curr_plate_index() + direction + count) % count);
            }, "", this, can_switch_plate);
    }
    view_menu->AppendSeparator();
    append_shortcut_item(view_menu, Shortcut::ViewDefault, true, _L("Default View"), _L("Default View"), [this](wxCommandEvent&) {
        select_view("plate");
        plater()->get_current_canvas3D()->zoom_to_bed();
        },
        "", nullptr, [can_change_view]() { return can_change_view(); }, this);
    //view_menu->AppendSeparator();
    //TRN To be shown in the main menu View->Top
    append_shortcut_item(view_menu, Shortcut::ViewTop, true, _L_CONTEXT("Top", "Camera View"), _L("Top View"), [this](wxCommandEvent&) { select_view("top"); },
        "", nullptr, [can_change_view]() { return can_change_view(); }, this);
    //TRN To be shown in the main menu View->Bottom
    append_shortcut_item(view_menu, Shortcut::ViewBottom, true, _L_CONTEXT("Bottom", "Camera View"), _L("Bottom View"), [this](wxCommandEvent&) { select_view("bottom"); },
        "", nullptr, [can_change_view]() { return can_change_view(); }, this);
    append_shortcut_item(view_menu, Shortcut::ViewFront, true, _L_CONTEXT("Front", "Camera View"), _L("Front View"), [this](wxCommandEvent&) { select_view("front"); },
        "", nullptr, [can_change_view]() { return can_change_view(); }, this);
    append_shortcut_item(view_menu, Shortcut::ViewRear, true, _L_CONTEXT("Rear", "Camera View"), _L("Rear View"), [this](wxCommandEvent&) { select_view("rear"); },
        "", nullptr, [can_change_view]() { return can_change_view(); }, this);
    append_shortcut_item(view_menu, Shortcut::ViewLeft, true, _L_CONTEXT("Left", "Camera View"), _L("Left View"), [this](wxCommandEvent &) { select_view("left"); },
        "", nullptr, [can_change_view]() { return can_change_view(); }, this);
    append_shortcut_item(view_menu, Shortcut::ViewRight, true, _L_CONTEXT("Right", "Camera View"), _L("Right View"), [this](wxCommandEvent &) { select_view("right"); },
        "", nullptr, [can_change_view]() { return can_change_view(); }, this);
}

void MainFrame::init_menubar_as_editor()
{
#ifdef __APPLE__
    m_menubar = new wxMenuBar();
#endif

    // File menu
    wxMenu* fileMenu = new wxMenu;
    {
#ifdef __APPLE__
        // New Window
        append_menu_item(fileMenu, wxID_ANY, _L("New Window"), _L("Start a new window"),
                         [](wxCommandEvent&) { start_new_slicer(); }, "", nullptr,
                         [this] { return m_plater != nullptr && wxGetApp().app_config->get("app", "single_instance") == "false"; }, this);
#endif
        // New Project
        append_shortcut_item(fileMenu, Shortcut::NewProject, true, _L("New Project"), _L("Start a new project"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->new_project(); }, "", nullptr,
            [this](){return can_start_new_project(); }, this);
        // Open Project

#ifndef __APPLE__
        append_shortcut_item(fileMenu, Shortcut::OpenProject, true, _L("Open Project") + dots, _L("Open a project file"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->load_project(); }, "menu_open", nullptr,
            [this](){return can_open_project(); }, this);
#else
        append_shortcut_item(fileMenu, Shortcut::OpenProject, true, _L("Open Project") + dots, _L("Open a project file"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->load_project(); }, "", nullptr,
            [this](){return can_open_project(); }, this);
#endif

        // Recent Project
        wxMenu* recent_projects_menu = new wxMenu();
        wxMenuItem* recent_projects_submenu = append_submenu(fileMenu, recent_projects_menu, wxID_ANY, _L("Recent files"), "");
        m_recent_projects.UseMenu(recent_projects_menu);
        Bind(wxEVT_MENU, [this](wxCommandEvent& evt) {
            size_t file_id = evt.GetId() - wxID_FILE1;
            wxString filename = m_recent_projects.GetHistoryFile(file_id);
                open_recent_project(file_id, filename);
            }, wxID_FILE1, wxID_FILE1 + 49); // [5050, 5100)

        std::vector<std::string> recent_projects = wxGetApp().app_config->get_recent_projects();
        std::reverse(recent_projects.begin(), recent_projects.end());
        for (const std::string& project : recent_projects)
        {
            m_recent_projects.AddFileToHistory(from_u8(project));
        }
        m_recent_projects.LoadThumbnails();

        Bind(wxEVT_UPDATE_UI, [this](wxUpdateUIEvent& evt) { evt.Enable(can_open_project() && (m_recent_projects.GetCount() > 0)); }, recent_projects_submenu->GetId());

        // BBS: close save project
#ifndef __APPLE__
        append_shortcut_item(fileMenu, Shortcut::SaveProject, true, _L("Save Project"), _L("Save current project to file"),
            [this](wxCommandEvent&) { if (!forward_to_editor("save") && m_plater) m_plater->save_project(); }, "menu_save", nullptr,
            [this](){return focused_code_editor() != nullptr || (m_plater != nullptr && can_save()); }, this);
#else
        append_shortcut_item(fileMenu, Shortcut::SaveProject, true, _L("Save Project"), _L("Save current project to file"),
            [this](wxCommandEvent&) { if (!forward_to_editor("save") && m_plater) m_plater->save_project(); }, "", nullptr,
            [this](){return focused_code_editor() != nullptr || (m_plater != nullptr && can_save()); }, this);
#endif

#ifndef __APPLE__
        append_shortcut_item(fileMenu, Shortcut::SaveProjectAs, true, _L("Save Project as") + dots, _L("Save current project as"),
            [this](wxCommandEvent&) { if (!forward_to_editor("save_as") && m_plater) m_plater->save_project(true); }, "menu_save", nullptr,
            [this](){return focused_code_editor() != nullptr || (m_plater != nullptr && can_save_as()); }, this);
#else
        append_shortcut_item(fileMenu, Shortcut::SaveProjectAs, true, _L("Save Project as") + dots, _L("Save current project as"),
            [this](wxCommandEvent&) { if (!forward_to_editor("save_as") && m_plater) m_plater->save_project(true); }, "", nullptr,
            [this](){return focused_code_editor() != nullptr || (m_plater != nullptr && can_save_as()); }, this);
#endif

        append_shortcut_item(fileMenu, Shortcut::SaveAllProjects, true, _L("Save All Projects"), wxEmptyString,
            [this](wxCommandEvent&) { if (m_project_tabs) m_project_tabs->save_all(); });
        append_shortcut_item(fileMenu, Shortcut::CloseProject, true, _L("Close Project"), wxEmptyString,
            [this](wxCommandEvent&) { if (m_project_tabs) m_project_tabs->close_active(); });

        // BBS: publish
        fileMenu->AppendSeparator();
        auto publish_handler = [this](wxCommandEvent&) { publish_project(); };

#ifndef __APPLE__
        append_shortcut_item(fileMenu, Shortcut::Publish3mf, true, _L("Publish 3MF") + dots, _L("Export a 3MF file with the selected settings embedded"),
            publish_handler, "menu_publish", nullptr,
            [this](){return can_export_model(); }, this);
#else
        append_shortcut_item(fileMenu, Shortcut::Publish3mf, true, _L("Publish 3MF") + dots, _L("Export a 3MF file with the selected settings embedded"),
            publish_handler, "", nullptr,
            [this](){return can_export_model(); }, this);
#endif


        fileMenu->AppendSeparator();

        // BBS
        wxMenu *import_menu = new wxMenu();
#ifndef __APPLE__
        append_shortcut_item(import_menu, Shortcut::ImportModel, true, _L("Import 3MF/STL/STEP/SVG/OBJ/AMF") + dots, _L("Load a model"),
            [this](wxCommandEvent&) { if (m_plater) {
            m_plater->add_file();
        } }, "menu_import", nullptr,
            [this](){return can_add_models(); }, this);
#else
        append_shortcut_item(import_menu, Shortcut::ImportModel, true, _L("Import 3MF/STL/STEP/SVG/OBJ/AMF") + dots, _L("Load a model"),
            [this](wxCommandEvent&) { if (m_plater) { m_plater->add_file(); } }, "", nullptr,
            [this](){return can_add_models(); }, this);
#endif
        append_menu_item(import_menu, wxID_ANY, _L("Import ZIP Archive") + dots, _L("Load models contained within a ZIP archive"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->import_zip_archive(); }, "menu_import", nullptr,
            [this]() { return can_add_models(); });
        append_menu_item(import_menu, wxID_ANY, _L("Import Configs") + dots /*+ "\t" + ctrl + "I"*/, _L("Load configs"),
            [this](wxCommandEvent&) { load_config_file(); }, "menu_import", nullptr,
            [](){return true; }, this);

        append_submenu(fileMenu, import_menu, wxID_ANY, _L("Import"), "");


        wxMenu* export_menu = new wxMenu();
        // BBS export as STL
        append_menu_item(export_menu, wxID_ANY, _L("Export all objects as one STL") + dots, _L("Export all objects as one STL"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->export_stl(); }, "menu_export_stl", nullptr,
            [this](){return can_export_model(); }, this);
        append_menu_item(export_menu, wxID_ANY, _L("Export all objects as STLs") + dots, _L("Export all objects as STLs"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->export_stl(false, false, true); }, "menu_export_stl", nullptr,
            [this](){return can_export_model(); }, this);
        append_menu_item(export_menu, wxID_ANY, _L("Export all objects as one DRC") + dots, _L("Export all objects as one DRC"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->export_stl(false, false, false, FT_DRC); }, "menu_export_stl", nullptr,
            [this](){return can_export_model(); }, this);
        append_menu_item(export_menu, wxID_ANY, _L("Export all objects as DRCs") + dots, _L("Export all objects as DRCs"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->export_stl(false, false, true, FT_DRC); }, "menu_export_stl", nullptr,
            [this](){return can_export_model(); }, this);
        append_menu_item(export_menu, wxID_ANY, _L("Export Generic 3MF") + dots/* + "\t" + ctrl + "G"*/, _L("Export 3MF file without using some 3mf-extensions"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->export_core_3mf(); }, "menu_export_sliced_file", nullptr,
            [this](){return can_export_model(); }, this);
        // BBS export .gcode.3mf
        append_shortcut_item(export_menu, Shortcut::ExportSlicedFile, true, _L("Export plate sliced file") + dots, _L("Export current sliced file"),
            [this](wxCommandEvent&) { if (m_plater) wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_EXPORT_SLICED_FILE)); }, "menu_export_sliced_file", nullptr,
            [this](){return can_export_gcode(); }, this);

        append_menu_item(export_menu, wxID_ANY, _L("Export all plate sliced file") + dots/* + "\t" + ctrl + "G"*/, _L("Export all plate sliced file"),
            [this](wxCommandEvent&) { if (m_plater) wxPostEvent(m_plater, SimpleEvent(EVT_GLTOOLBAR_EXPORT_ALL_SLICED_FILE)); }, "menu_export_sliced_file", nullptr,
            [this]() {return can_export_all_gcode(); }, this);

        append_menu_item(export_menu, wxID_ANY, _L("Export G-code") + dots/* + "\t" + ctrl + "G"*/, _L("Export current plate as G-code"),
            [this](wxCommandEvent&) { if (m_plater) m_plater->export_gcode(false); }, "menu_export_gcode", nullptr,
            [this]() {return can_export_gcode(); }, this);

        append_menu_item(export_menu, wxID_ANY, _L("Export toolpaths as OBJ") + dots, _L("Export toolpaths as OBJ"),
            [this](wxCommandEvent&) { if (m_plater != nullptr) m_plater->export_toolpaths_to_obj(); }, "menu_export_toolpaths", nullptr,
            [this]() {return can_export_toolpaths(); }, this);

        append_menu_item(
            export_menu, wxID_ANY, _L("Export Preset Bundle") + dots /* + "\t" + ctrl + "E"*/, _L("Export current configuration to files"),
            [this](wxCommandEvent &) { export_config(); },
            "menu_export_config", nullptr,
            []() { return true; }, this);

        append_submenu(fileMenu, export_menu, wxID_ANY, _L("Export"), "");

        append_shortcut_check_item(fileMenu, Shortcut::ToggleRunScript, _L("Run Script"), _L("Show or hide the Run Script panel"),
            [](wxCommandEvent&) { wxGetApp().run_script_panel().toggle(); }, []() { return true; },
            []() { RunScriptPanel* panel = wxGetApp().run_script_panel_if_built(); return panel != nullptr && panel->on_screen(); });
        append_menu_item(fileMenu, wxID_ANY, _L("Action Replay") + dots, _L("Open a replay file and replay its steps"),
            [this](wxCommandEvent&) { show_action_replay(); }, "", nullptr, []() { return true; }, this);

        fileMenu->AppendSeparator();

#ifndef __APPLE__
        append_shortcut_item(fileMenu, Shortcut::Quit, false, _L("Quit"), wxString::Format(_L("Quit")),
            [this](wxCommandEvent&) { Close(false); }, "menu_exit", nullptr);
#else
        append_menu_item(fileMenu, wxID_EXIT, _L("Quit"), wxString::Format(_L("Quit")),
            [this](wxCommandEvent&) { Close(false); }, "", nullptr);
#endif
    }

    // Edit menu
    wxMenu* editMenu = nullptr;
    if (m_plater != nullptr)
    {
        editMenu = new wxMenu();

    // Feeds the key to ImGui instead when ImGui has the focused canvas's keyboard, since the menu
    // handles its key equivalents before the canvas receives the key.
    auto handle_key_event = [](wxKeyEvent& evt) {
        const ImGuiWrapper* imgui = focused_canvas_imgui(wxWindow::FindFocus());
        if (imgui == nullptr || !imgui->owns_keyboard())
            return false;
        wxGetApp().imgui()->update_key_data(evt);
        wxGetApp().plater()->get_current_canvas3D()->render();
        return true;
    };
#ifndef __APPLE__
        // BBS undo
        append_shortcut_item(editMenu, Shortcut::Undo, true, _L("Undo"),
            _L("Undo"), [this](wxCommandEvent&) {
                if (forward_to_editor("undo"))
                    return;
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) { dp->menu_undo_redo(false); return; }
#endif
                m_plater->undo(); },
            "menu_undo", nullptr, [this](){
                if (focused_code_editor() != nullptr)
                    return true;
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) return dp->menu_can_undo_redo(false);
#endif
                return m_plater->can_undo(); }, this);
        // BBS redo
        append_shortcut_item(editMenu, Shortcut::Redo, true, _L("Redo"),
            _L("Redo"), [this](wxCommandEvent&) {
                if (forward_to_editor("redo"))
                    return;
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) { dp->menu_undo_redo(true); return; }
#endif
                m_plater->redo(); },
            "menu_redo", nullptr, [this](){
                if (focused_code_editor() != nullptr)
                    return true;
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) return dp->menu_can_undo_redo(true);
#endif
                return m_plater->can_redo(); }, this);
        editMenu->AppendSeparator();
        // BBS Cut TODO
        append_shortcut_item(editMenu, Shortcut::Cut, true, _L("Cut"),
            _L("Cut selection to clipboard"), [this](wxCommandEvent&) { if (!editor_clipboard('x')) m_plater->cut_selection_to_clipboard(); },
            "menu_cut", nullptr, [this]() {return focused_code_editor() != nullptr || m_plater->can_copy_to_clipboard(); }, this);
        // BBS Copy
        append_shortcut_item(editMenu, Shortcut::Copy, true, _L("Copy"),
            _L("Copy selection to clipboard"), [this](wxCommandEvent&) { if (!editor_clipboard('c')) m_plater->copy_selection_to_clipboard(); },
            "menu_copy", nullptr, [this](){return focused_code_editor() != nullptr || m_plater->can_copy_to_clipboard(); }, this);
        // BBS Paste
        append_shortcut_item(editMenu, Shortcut::Paste, true, _L("Paste"),
            _L("Paste clipboard"), [this](wxCommandEvent&) { if (!editor_clipboard('v')) m_plater->paste_from_clipboard(); },
            "menu_paste", nullptr, [this](){return focused_code_editor() != nullptr || m_plater->can_paste_from_clipboard(); }, this);
        // BBS Delete selected
        append_shortcut_item(editMenu, Shortcut::DeleteSelected, true, _L("Delete Selected"),
            _L("Deletes the current selection"),[this](wxCommandEvent&) { m_plater->remove_selected(); },
            "menu_remove", nullptr, [this](){return can_delete(); }, this);
        //BBS: delete all
        append_shortcut_item(editMenu, Shortcut::DeleteAll, true, _L("Delete All"),
            _L("Deletes all objects"),[this](wxCommandEvent&) { m_plater->delete_all_objects_from_model(); },
            "menu_remove", nullptr, [this](){return can_delete_all(); }, this);
        editMenu->AppendSeparator();
        // BBS Clone Selected
        append_shortcut_item(editMenu, Shortcut::CloneSelected, true, _L("Clone Selected"),
            _L("Clone copies of selections"),[this](wxCommandEvent&) {
                m_plater->clone_selection();
            },
            "menu_remove", nullptr, [this](){return can_clone(); }, this);
        editMenu->AppendSeparator();
        append_menu_item(editMenu, wxID_ANY, _L("Duplicate Current Plate"),
            _L("Duplicate the current plate"),[this](wxCommandEvent&) {
                m_plater->duplicate_plate();
            },
            "menu_remove", nullptr, [](){return true;}, this);
        editMenu->AppendSeparator();
#else
        // BBS undo
        append_shortcut_item(editMenu, Shortcut::Undo, false, _L("Undo"),
            _L("Undo"), [this, handle_key_event](wxCommandEvent&) {
                if (forward_to_editor("undo"))
                    return;
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'Z';
                if (handle_key_event(e)) {
                    return;
                }
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) { dp->menu_undo_redo(false); return; }
#endif
                m_plater->undo(); },
            "", nullptr, [this](){
                if (focused_code_editor() != nullptr)
                    return true;
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) return dp->menu_can_undo_redo(false);
#endif
                return m_plater->can_undo(); }, this);
        // BBS redo
        append_shortcut_item(editMenu, Shortcut::Redo, false, _L("Redo"),
            _L("Redo"), [this, handle_key_event](wxCommandEvent&) {
                if (forward_to_editor("redo"))
                    return;
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'Y';
                if (handle_key_event(e)) {
                    return;
                }
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) { dp->menu_undo_redo(true); return; }
#endif
                m_plater->redo(); },
            "", nullptr, [this](){
                if (focused_code_editor() != nullptr)
                    return true;
#ifdef SLIC3R_CAD
                if (DesignPanel* dp = shown_design_panel()) return dp->menu_can_undo_redo(true);
#endif
                return m_plater->can_redo(); }, this);
        editMenu->AppendSeparator();
        // BBS Cut TODO
        append_shortcut_item(editMenu, Shortcut::Cut, false, _L("Cut"),
            _L("Cut selection to clipboard"), [this, handle_key_event](wxCommandEvent&) {
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'X';
                if (handle_key_event(e)) {
                    return;
                }
                if (!editor_clipboard('x'))
                    m_plater->cut_selection_to_clipboard(); },
            "", nullptr, [this]() {return focused_code_editor() != nullptr || m_plater->can_copy_to_clipboard(); }, this);
        // BBS Copy
        append_shortcut_item(editMenu, Shortcut::Copy, false, _L("Copy"),
            _L("Copy selection to clipboard"), [this, handle_key_event](wxCommandEvent&) {
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'C';
                if (handle_key_event(e)) {
                    return;
                }
                if (!editor_clipboard('c'))
                    m_plater->copy_selection_to_clipboard(); },
            "", nullptr, [this](){return focused_code_editor() != nullptr || m_plater->can_copy_to_clipboard(); }, this);
        // BBS Paste
        append_shortcut_item(editMenu, Shortcut::Paste, false, _L("Paste"),
            _L("Paste clipboard"), [this, handle_key_event](wxCommandEvent&) {
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'V';
                if (handle_key_event(e)) {
                    return;
                }
                if (!editor_clipboard('v'))
                    m_plater->paste_from_clipboard(); },
            "", nullptr, [this](){return focused_code_editor() != nullptr || m_plater->can_paste_from_clipboard(); }, this);
#if 0
        // BBS Delete selected
        append_shortcut_item(editMenu, Shortcut::DeleteSelected, true, _L("Delete Selected"),
            _L("Deletes the current selection"),[this](wxCommandEvent&) {
                m_plater->remove_selected();
            },
            "", nullptr, [this](){return can_delete(); }, this);
#endif
        //BBS: delete all
        append_shortcut_item(editMenu, Shortcut::DeleteAll, true, _L("Delete All"),
            _L("Deletes all objects"),[this, handle_key_event](wxCommandEvent&) {
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'D';
                if (handle_key_event(e)) {
                    return;
                }
                m_plater->delete_all_objects_from_model(); },
            "", nullptr, [this](){return can_delete_all(); }, this);
        editMenu->AppendSeparator();
        // BBS Clone Selected
        append_shortcut_item(editMenu, Shortcut::CloneSelected, true, _L("Clone Selected"),
            _L("Clone copies of selections"),[this, handle_key_event](wxCommandEvent&) {
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'M';
                if (handle_key_event(e)) {
                    return;
                }
                m_plater->clone_selection();
            },
            "", nullptr, [this](){return can_clone(); }, this);
        editMenu->AppendSeparator();
        append_menu_item(editMenu, wxID_ANY, _L("Duplicate Current Plate"),
            _L("Duplicate the current plate"),[this](wxCommandEvent&) {
                m_plater->duplicate_plate();
            },
            "", nullptr, [](){return true;}, this);
        editMenu->AppendSeparator();

#endif

        append_menu_item(editMenu, wxID_ANY, _L("Paint on iPad…"),
            _L("Paint the selected model with your Apple Pencil"),
            [this](wxCommandEvent&) { paint_on_tablet(*m_plater); }, "", nullptr,
            [this]() { return can_paint_on_tablet(*m_plater); }, this);

        // BBS Select All
        append_shortcut_item(editMenu, Shortcut::SelectAll, false, _L("Select All"),
            _L("Select models on the current plate. Repeat quickly to select models on all plates."), [this, handle_key_event](wxCommandEvent& event) {
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.SetControlDown(true);
                e.m_keyCode = 'A';
                if (handle_key_event(e)) {
                    return;
                }
                if (!forward_to_editor("select_all"))
                    m_plater->get_view3D_canvas3D()->select_all_from_shortcut(event.GetTimestamp()); },
            "", nullptr, [this](){return focused_code_editor() != nullptr || can_select(); }, this);
        // BBS Deslect All
        wxMenuItem* deselect_all = append_menu_item(editMenu, wxID_ANY, _L("Deselect All") + sep + _L_CONTEXT("Esc", "Keyboard Shortcut"),
            _L("Deselects all objects"), [this, handle_key_event](wxCommandEvent&) {
                wxKeyEvent e;
                e.SetEventType(wxEVT_KEY_DOWN);
                e.m_keyCode = WXK_ESCAPE;
                if (handle_key_event(e)) {
                    return;
                }
                m_plater->deselect_all(); },
            "", nullptr, [this](){return can_deselect(); }, this);
        m_key_text_items.emplace_back(deselect_all, _L("Deselect All"));
        //editMenu->AppendSeparator();
        //append_menu_check_item(editMenu, wxID_ANY, _L("Show Model Mesh(TODO)"),
        //    _L("Display triangles of models."), [this](wxCommandEvent& evt) {
        //        wxGetApp().app_config->set_bool("show_model_mesh", evt.GetInt() == 1);
        //    }, nullptr, [this]() {return can_select(); }, [this]() { return wxGetApp().app_config->get("show_model_mesh").compare("true") == 0; }, this);
        //append_menu_check_item(editMenu, wxID_ANY, _L("Show Model Shadow(TODO)"), _L("Display shadow of objects."),
        //    [this](wxCommandEvent& evt) {
        //        wxGetApp().app_config->set_bool("show_model_shadow", evt.GetInt() == 1);
        //    }, nullptr, [this]() {return can_select(); }, [this]() { return wxGetApp().app_config->get("show_model_shadow").compare("true") == 0; }, this);
        //editMenu->AppendSeparator();
        //append_menu_check_item(editMenu, wxID_ANY, _L("Show Printable Box(TODO)"), _L("Display printable box."),
        //    [this](wxCommandEvent& evt) {
        //        wxGetApp().app_config->set_bool("show_printable_box", evt.GetInt() == 1);
        //    }, nullptr, [this]() {return can_select(); }, [this]() { return wxGetApp().app_config->get("show_printable_box").compare("true") == 0; }, this);
    }

    // BBS

    //publish menu

    /*if (m_plater) {
        publishMenu = new wxMenu();
        add_common_publish_menu_items(publishMenu, this);
        publishMenu->AppendSeparator();
    }*/

    // View menu
    wxMenu* viewMenu = nullptr;
    if (m_plater) {
        viewMenu = new wxMenu();
        append_shortcut_item(viewMenu, Shortcut::NextProject, true, _L("Next Project"), wxEmptyString,
            [this](wxCommandEvent&) { if (m_project_tabs) m_project_tabs->next(1); });
        append_shortcut_item(viewMenu, Shortcut::PreviousProject, true, _L("Previous Project"), wxEmptyString,
            [this](wxCommandEvent&) { if (m_project_tabs) m_project_tabs->next(-1); });
        viewMenu->AppendSeparator();
        add_common_view_menu_items(viewMenu, std::bind(&MainFrame::can_change_view, this));
        append_menu_item(viewMenu, wxID_ANY, _L("Compare slices…"), _L("Compare completed slices without changing either plate"),
            [](wxCommandEvent&) {
                wxGetApp().CallAfter([] {
                    if (!wxGetApp().is_closing())
                        if (auto* plater = wxGetApp().plater()) plater->show_slice_comparison();
                });
            }, "", nullptr, [this] { return m_plater && m_plater->can_compare_slices(); }, this);
        viewMenu->AppendSeparator();

        //BBS perspective view
        wxWindowID camera_id_base = wxWindow::NewControlId(int(wxID_CAMERA_COUNT));
        auto perspective_item = append_menu_radio_item(viewMenu, wxID_CAMERA_PERSPECTIVE + camera_id_base, _L("Use Perspective View"), _L("Use Perspective View"),
            [](wxCommandEvent&) {
                wxGetApp().app_config->set_bool("use_perspective_camera", true);
                wxGetApp().update_ui_from_settings();
            }, nullptr);
        //BBS orthogonal view
        auto orthogonal_item = append_menu_radio_item(viewMenu, wxID_CAMERA_ORTHOGONAL + camera_id_base, _L("Use Orthogonal View"), _L("Use Orthogonal View"),
            [](wxCommandEvent&) {
                wxGetApp().app_config->set_bool("use_perspective_camera", false);
                wxGetApp().update_ui_from_settings();
            }, nullptr);
        this->Bind(wxEVT_UPDATE_UI, [viewMenu, camera_id_base](wxUpdateUIEvent& evt) {
                if (wxGetApp().app_config->get("use_perspective_camera").compare("true") == 0)
                    viewMenu->Check(wxID_CAMERA_PERSPECTIVE + camera_id_base, true);
                else
                    viewMenu->Check(wxID_CAMERA_ORTHOGONAL + camera_id_base, true);
            }, perspective_item->GetId());
        append_menu_check_item(viewMenu, wxID_ANY, _L("Auto Perspective"), _L("Automatically switch between orthographic and perspective when changing from top/bottom/side views."),
            [this](wxCommandEvent&) {
                wxGetApp().app_config->set_bool("auto_perspective", !wxGetApp().app_config->get_bool("auto_perspective"));
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            },
            this, [this]() { return is_prepare_or_preview_tab(); },
            []() { return wxGetApp().app_config->get_bool("auto_perspective"); }, this);

        viewMenu->AppendSeparator();
        wxMenuItem* gcode_window = append_menu_check_item(viewMenu, wxID_ANY, shortcut_label(_L("Show &G-code Window"), Shortcut::ToggleGcodeWindow, true), _L("Show G-code window in Preview scene."),
            [this](wxCommandEvent &) {
                wxGetApp().toggle_show_gcode_window();
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            },
            this, [this]() { return m_tabpanel->GetSelectedPageName() == TAB_ID_PREVIEW; },
            []() { return wxGetApp().show_gcode_window(); }, this);
        m_shortcut_menu_items.push_back({ gcode_window, Shortcut::ToggleGcodeWindow, _L("Show &G-code Window"), true });

        wxMenuItem* focus_mode = append_menu_check_item(viewMenu, wxID_ANY,
            shortcut_label(_L("Focus mode"), Shortcut::ToggleFocusMode, false),
            _L("Hide other plates while you work on the current plate"),
            [this](wxCommandEvent&) { m_plater->get_view3D_canvas3D()->toggle_focus_mode(); },
            this, [this]() { return m_tabpanel->GetSelectedPageName() == TAB_ID_PREPARE; },
            []() { return wxGetApp().focus_mode(); }, this);
        m_shortcut_menu_items.push_back({ focus_mode, Shortcut::ToggleFocusMode, _L("Focus mode"), false });

        append_menu_check_item(
            viewMenu, wxID_ANY, _L("Show 3D Navigator"), _L("Show 3D navigator in Prepare and Preview scene."),
            [this](wxCommandEvent&) {
                wxGetApp().toggle_show_3d_navigator();
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            },
            this, [this]() { return is_prepare_or_preview_tab(); },
            []() { return wxGetApp().show_3d_navigator(); }, this);

        append_menu_check_item(viewMenu, wxID_ANY, _L("Show Gridlines"), _L("Show Gridlines on plate"),
            [this](wxCommandEvent&) {
                wxGetApp().toggle_show_plate_gridlines();
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            }, this,
            [this]() { return is_prepare_or_preview_tab(); },
            []() { return wxGetApp().show_plate_gridlines(); }, this);

        // IDEX/IQEX: toggle the per-carriage toolhead representation that appears during
        // G-code preview playback. Today this is the symbolic footprint box; if a future
        // change adds true toolhead model support (cf. printer bed models) this same toggle
        // governs that. Only relevant on Preview, and only meaningful when the active
        // printer is IDEX/IQEX — gated to keep the menu uncluttered for everyone else.
        append_menu_check_item(viewMenu, wxID_ANY, _L("Show IDEX/IQEX Toolhead"),
            _L("Show the IDEX/IQEX toolhead representation around each active nozzle in the G-code preview."),
            [this](wxCommandEvent&) {
                const bool current = wxGetApp().app_config->get("show_imex_toolhead_boxes") != "false";
                wxGetApp().app_config->set("show_imex_toolhead_boxes", current ? "false" : "true");
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            },
            this,
            [this]() {
                if (m_tabpanel->GetSelectedPageName() != TAB_ID_PREVIEW) return false;
                if (auto* pb = wxGetApp().preset_bundle) {
                    auto* o = pb->printers.get_edited_preset().config.option<ConfigOptionBool>("is_imex");
                    return o && o->value;
                }
                return false;
            },
            []() { return wxGetApp().app_config->get("show_imex_toolhead_boxes") != "false"; },
            this);

        append_menu_check_item(
            viewMenu, wxID_ANY, _L("Agent Activity"), _L("Show or hide the Agent Activity pane, which lists what automation does in the app"),
            [](wxCommandEvent&) { wxGetApp().agent_activity_panel().toggle(); }, this, []() { return true; },
            []() {
                AgentActivityPanel* panel = wxGetApp().agent_activity_panel_if_built();
                return panel != nullptr && panel->on_screen();
            },
            this);

        append_menu_item(
            viewMenu, wxID_ANY, _L("Customize Toolbar..."), _L("Choose which toolbar icons are shown and in what order."),
            [this](wxCommandEvent&) { show_toolbar_customize_dialog(this); }, "", this,
            [this]() { return m_plater != nullptr && m_plater->is_view3D_shown(); }, this);

        append_menu_item(
            viewMenu, wxID_ANY, _L("Reset Window Layout"), _L("Reset to default window layout"),
            [this](wxCommandEvent&) { m_plater->reset_window_layout(); }, "", this,
            [this]() {
#ifdef SLIC3R_CAD
                if (shown_design_panel() != nullptr)
                    return true;
#endif
                return is_prepare_or_preview_tab() && m_plater->is_sidebar_enabled();
            },
            this);

        viewMenu->AppendSeparator();
        wxMenuItem* mouse3d_settings = append_menu_check_item(viewMenu, wxID_ANY, shortcut_label(_L("Show 3Dconnexion Settings"), Shortcut::Mouse3DSettings, true),
            _L("Show/Hide 3Dconnexion devices settings dialog"),
            [this](wxCommandEvent&) {
                Mouse3DController& controller = m_plater->get_mouse3d_controller();
                controller.show_settings_dialog(!controller.is_settings_dialog_shown());
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            },
            this, [this]() { return is_prepare_or_preview_tab() && m_plater->get_mouse3d_controller().can_show_settings_dialog(); },
            [this]() { return m_plater->get_mouse3d_controller().is_settings_dialog_shown(); }, this);
        m_shortcut_menu_items.push_back({ mouse3d_settings, Shortcut::Mouse3DSettings, _L("Show 3Dconnexion Settings"), true });

        viewMenu->AppendSeparator();
        wxMenuItem* show_labels = append_menu_check_item(viewMenu, wxID_ANY, shortcut_label(_L("Show &Labels"), Shortcut::ShowLabels, true), _L("Show object labels in 3D scene."),
            [this](wxCommandEvent&) { m_plater->show_view3D_labels(!m_plater->are_view3D_labels_shown()); m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT)); }, this,
            [this]() { return m_plater->is_view3D_shown(); }, [this]() { return m_plater->are_view3D_labels_shown(); }, this);
        m_shortcut_menu_items.push_back({ show_labels, Shortcut::ShowLabels, _L("Show &Labels"), true });

        wxMenuItem* show_collision_volumes = append_menu_check_item(
            viewMenu, wxID_ANY, shortcut_label(_L("Show all collision volumes"), Shortcut::ShowCollisionVolumes, true),
            _L("Show the full height of every configured collision volume, including on an empty bed."),
            [this](wxCommandEvent&) { m_plater->show_collision_volumes(!m_plater->are_collision_volumes_shown()); }, this,
            [this]() { return m_plater->is_view3D_shown() && m_plater->printer_technology() == ptFFF; },
            [this]() { return m_plater->are_collision_volumes_shown(); }, this);
        m_shortcut_menu_items.push_back({ show_collision_volumes, Shortcut::ShowCollisionVolumes, _L("Show all collision volumes"), true });

        append_menu_check_item(viewMenu, wxID_ANY, _L("Show &Overhang"), _L("Show object overhang highlight in 3D scene."),
            [this](wxCommandEvent &) {
                m_plater->show_view3D_overhang(!m_plater->is_view3D_overhang_shown());
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            },
            this, [this]() { return m_plater->is_view3D_shown(); }, [this]() { return m_plater->is_view3D_overhang_shown(); }, this);

        append_menu_check_item(
            viewMenu, wxID_ANY, _L("Show Selected Outline (beta)"), _L("Show outline around selected object in 3D scene."),
            [this](wxCommandEvent&) {
                wxGetApp().toggle_show_outline();
                m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
            },
            this, [this]() { return m_tabpanel->GetSelectedPageName() == TAB_ID_PREPARE; },
            []() { return wxGetApp().show_outline(); }, this);

        /*viewMenu->AppendSeparator();
        append_menu_check_item(viewMenu, wxID_ANY, _L("Show &Wireframe") + "\t" + ctrl + shift + _L("Enter"), _L("Show wireframes in 3D scene."),
            [this](wxCommandEvent&) { m_plater->toggle_show_wireframe(); m_plater->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT)); }, this,
            [this]() { return m_plater->is_wireframe_enabled(); }, [this]() { return m_plater->is_show_wireframe(); }, this);*/

        //viewMenu->AppendSeparator();
        ////BBS orthogonal view
        //append_menu_check_item(viewMenu, wxID_ANY, _L("Show Edges(TODO)"), _L("Show Edges."),
        //    [this](wxCommandEvent& evt) {
        //        wxGetApp().app_config->set("show_build_edges", evt.GetInt() == 1 ? "true" : "false");
        //    }, nullptr, [this]() {return can_select(); }, [this]() {
        //        std::string show_build_edges = wxGetApp().app_config->get("show_build_edges");
        //        return show_build_edges.compare("true") == 0;
        //    }, this);
    }

    wxWindowID config_id_base = wxWindow::NewControlId(int(ConfigMenuCnt));
    //TODO remove
    //auto config_wizard_name = _(ConfigWizard::name(true) + "(Debug)");
    //const auto config_wizard_tooltip = from_u8((boost::format(_utf8(L("Run %s"))) % config_wizard_name).str());
    //auto config_item = new wxMenuItem(m_topbar->GetTopMenu(), ConfigMenuWizard + config_id_base, config_wizard_name, config_wizard_tooltip);
#ifdef __APPLE__
    wxWindowID bambu_studio_id_base = wxWindow::NewControlId(int(2));
    wxMenu* parent_menu = m_menubar->OSXGetAppleMenu();
    //auto preference_item = new wxMenuItem(parent_menu, OrcaSlicerMenuPreferences + bambu_studio_id_base, _L("Preferences") + "\t" + ctrl + ",", "");
#else
    wxMenu* parent_menu = m_topbar->GetTopMenu();
#endif

#ifdef __APPLE__
    wxString about_title = wxString::Format(_L("&About %s"), "Porca");
    append_menu_item(
        parent_menu, wxID_ANY, _L(about_title), "",
        [](wxCommandEvent &) { Slic3r::GUI::about();},
        "", nullptr, []() { return true; }, this, 0);
    append_shortcut_item(
        parent_menu, Shortcut::Preferences, true, _L("Preferences"), "",
        [](wxCommandEvent &) {
            wxGetApp().open_preferences();
        },
        "", nullptr, []() { return true; }, this, 1);
    //parent_menu->Insert(1, preference_item);
#endif
    // Help menu
    auto helpMenu = generate_help_menu();

#ifndef __APPLE__
    m_topbar->SetFileMenu(fileMenu);
    if (editMenu)
        m_topbar->AddDropDownSubMenu(editMenu, _L_CONTEXT("Edit", "Menu"));
    if (viewMenu)
        m_topbar->AddDropDownSubMenu(viewMenu, _L("View"));
    //BBS add Preference

    append_shortcut_item(
        m_topbar->GetTopMenu(), Shortcut::Preferences, true, _L("Preferences"), "",
        [](wxCommandEvent &) {
            // Orca: Use GUI_App::open_preferences instead of direct call so windows associations are updated on exit
            wxGetApp().open_preferences();
        },
        "", nullptr, []() { return true; }, this);

    auto top_menu = m_topbar->GetTopMenu();
    top_menu->AppendSeparator();

    append_shortcut_item(
        top_menu, Shortcut::SpeedDial, false, _L("Open Speed Dial"), "",
        [](wxCommandEvent &) { wxGetApp().open_speed_dial(); },
        "", nullptr, []() { return true; }, this);
    top_menu->AppendSeparator();

    append_menu_item(
        top_menu, wxID_ANY, _L("Preset Bundle") + "\t", "",
        [this](wxCommandEvent &) {
            // Orca: Use GUI_App::open_preferences instead of direct call so windows associations are updated on exit
            wxGetApp().open_presetbundledialog();
            plater()->get_current_canvas3D()->force_set_focus();
        },
        "", nullptr, []() { return true; }, this);


    top_menu->AppendSeparator();
    append_menu_item(
        top_menu, wxID_ANY, _L("Plugins") + "\t", "",
        [](wxCommandEvent &) {
            wxGetApp().open_plugins_dialog();
        },
        "", nullptr, []() { return true; }, this);

    //m_topbar->AddDropDownMenuItem(preference_item);
    //m_topbar->AddDropDownMenuItem(printer_item);
    //m_topbar->AddDropDownMenuItem(language_item);
    //m_topbar->AddDropDownMenuItem(config_item);
    top_menu->AppendSeparator();
    m_topbar->AddDropDownSubMenu(helpMenu, _L("Help"));

    // SoftFever calibrations

    // Temperature
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("Temperature"), _L("Temperature Calibration"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::Temperature); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Max Volumetric Speed
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("Max flowrate"), _L("Max flowrate"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::MaxVolumetric); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Pressure Advance
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("Pressure advance"), _L("Pressure advance"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::PressureAdvance); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Flow rate (Wizard Dialog)
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("Flow ratio"), _L("Flow Rate Calibration"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::FlowRatio); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Retraction
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("Retraction"), _L("Retraction"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::Retraction); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Cornering
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("Cornering"), _L("Cornering calibration"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::Cornering); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Input Shaping (with submenu)
    auto input_shaping_menu = new wxMenu();
    append_menu_item(
        input_shaping_menu, wxID_ANY, _L("Input Shaping Frequency"), _L("Input Shaping Frequency"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::InputShapingFreq); },
        "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);
    append_menu_item(
        input_shaping_menu, wxID_ANY, _L("Input Shaping Damping/zeta factor"), _L("Input Shaping Damping/zeta factor"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::InputShapingDamp); },
        "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);
    m_topbar->GetCalibMenu()->AppendSubMenu(input_shaping_menu, _L("Input Shaping"));

    // VFA
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("VFA"), _L("VFA"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::VFA); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // help
    append_menu_item(m_topbar->GetCalibMenu(), wxID_ANY, _L("Calibration Guide"), _L("Calibration Guide"), [](wxCommandEvent &)
                     { wxLaunchDefaultBrowser("https://www.orcaslicer.com/wiki/calibration_guide", wxBROWSER_NEW_WINDOW); }, "", nullptr, [this]()
                     {return m_plater->is_view3D_shown();; }, this);

#else
    // On Mac, the Apple menu ignores non-standard custom items, so add Preset Bundle to the File menu
    fileMenu->AppendSeparator();
    append_shortcut_item(
        fileMenu, Shortcut::SpeedDial, false, _L("Open Speed Dial"), "",
        [](wxCommandEvent&) { wxGetApp().open_speed_dial(); },
        "", nullptr, []() { return true; }, this);
    append_menu_item(
        fileMenu, wxID_ANY, _L("Preset Bundle"), "",
        [this](wxCommandEvent&) {
            wxGetApp().open_presetbundledialog();
            plater()->get_current_canvas3D()->force_set_focus();
        },
        "", nullptr, []() { return true; }, this);


    fileMenu->AppendSeparator();
    append_menu_item(
        fileMenu, wxID_ANY, _L("Plugins"), "", [](wxCommandEvent&) { wxGetApp().open_plugins_dialog(); }, "", nullptr,
        []() { return true; }, this);

    fileMenu->AppendSeparator();

    m_menubar->Append(fileMenu, wxString::Format("&%s", _L("File")));
    if (editMenu)
        m_menubar->Append(editMenu, wxString::Format("&%s", _L_CONTEXT("Edit", "Menu")));
    if (viewMenu)
        m_menubar->Append(viewMenu, wxString::Format("&%s", _L("View")));
    /*if (publishMenu)
        m_menubar->Append(publishMenu, wxString::Format("&%s", _L("3D Models")));*/

    // SoftFever calibrations
    auto calib_menu = new wxMenu();

    // Temperature
    append_menu_item(calib_menu, wxID_ANY, _L("Temperature"), _L("Temperature"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::Temperature); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Max Volumetric Speed
    append_menu_item(calib_menu, wxID_ANY, _L("Max flowrate"), _L("Max flowrate"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::MaxVolumetric); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Pressure Advance
    append_menu_item(calib_menu, wxID_ANY, _L("Pressure advance"), _L("Pressure advance"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::PressureAdvance); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Flowrate (with submenu)
    // ORCA: Flow rate (Wizard Dialog)
    append_menu_item(calib_menu, wxID_ANY, _L("Flow ratio"), _L("Flow Rate Calibration"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::FlowRatio); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Retraction
    append_menu_item(calib_menu, wxID_ANY, _L("Retraction"), _L("Retraction"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::Retraction); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Cornering
    append_menu_item(calib_menu, wxID_ANY, _L("Cornering"), _L("Cornering calibration"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::Cornering); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    // Input Shaping (with submenu)
    auto input_shaping_menu = new wxMenu();
    append_menu_item(
        input_shaping_menu, wxID_ANY, _L("Input Shaping Frequency"), _L("Input Shaping Frequency"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::InputShapingFreq); },
        "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);
    append_menu_item(
        input_shaping_menu, wxID_ANY, _L("Input Shaping Damping/zeta factor"), _L("Input Shaping Damping/zeta factor"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::InputShapingDamp); },
        "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);
    calib_menu->AppendSubMenu(input_shaping_menu, _L("Input Shaping"));

    // VFA
    append_menu_item(calib_menu, wxID_ANY, _L("VFA"), _L("VFA"),
        [this](wxCommandEvent&) { run_calibration(CalibKind::VFA); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);
    // help
    append_menu_item(calib_menu, wxID_ANY, _L("Calibration Guide"), _L("Calibration Guide"),
        [](wxCommandEvent&) { wxLaunchDefaultBrowser("https://www.orcaslicer.com/wiki/calibration_guide", wxBROWSER_NEW_WINDOW); }, "", nullptr,
        [this]() {return m_plater->is_view3D_shown();; }, this);

    m_menubar->Append(calib_menu,wxString::Format("&%s", _L("Calibration")));
    if (helpMenu)
        m_menubar->Append(helpMenu, wxString::Format("&%s", _L("Help")));
    SetMenuBar(m_menubar);

#endif

#ifdef _MSW_DARK_MODE
    if (wxGetApp().tabs_as_menu())
        m_menubar->EnableTop(6, false);
#endif

#ifdef __APPLE__
    // This fixes a bug on Mac OS where the quit command doesn't emit window close events
    // wx bug: https://trac.wxwidgets.org/ticket/18328
    wxMenu* apple_menu = m_menubar->OSXGetAppleMenu();
    if (apple_menu != nullptr) {
        apple_menu->Bind(wxEVT_MENU, [this](wxCommandEvent &) {
            Close();
        }, wxID_EXIT);
    }
#endif // __APPLE__
    bind_code_editor_menu_rule();
}

void MainFrame::set_max_recent_count(int max)
{
    max = max < 0 ? 0 : max > 999 ? 999 : max;
    size_t count = m_recent_projects.GetCount();
    m_recent_projects.SetMaxFiles(max);
    if (count != m_recent_projects.GetCount()) {
        count = m_recent_projects.GetCount();
        std::vector<std::string> recent_projects;
        for (size_t i = 0; i < count; ++i) {
            recent_projects.push_back(into_u8(m_recent_projects.GetHistoryFile(i)));
        }
        wxGetApp().app_config->set_recent_projects(recent_projects);
        wxGetApp().app_config->save();
        if (WebViewPanel* home = WebViewPanel::if_built())
            home->SendRecentList(-1);
    }
}

void MainFrame::open_menubar_item(const wxString& menu_name,const wxString& item_name)
{
    if (m_menubar == nullptr)
        return;
    // Get menu object from menubar
    int     menu_index = m_menubar->FindMenu(menu_name);
    wxMenu* menu       = m_menubar->GetMenu(menu_index);
    if (menu == nullptr) {
        BOOST_LOG_TRIVIAL(error) << "Mainframe open_menubar_item function couldn't find menu: " << menu_name;
        return;
    }
    // Get item id from menu
    int     item_id   = menu->FindItem(item_name);
    if (item_id == wxNOT_FOUND)
    {
        // try adding three dots char
        item_id = menu->FindItem(item_name + dots);
    }
    if (item_id == wxNOT_FOUND)
    {
        BOOST_LOG_TRIVIAL(error) << "Mainframe open_menubar_item function couldn't find item: " << item_name;
        return;
    }
    // wxEVT_MENU will trigger item
    wxPostEvent((wxEvtHandler*)menu, wxCommandEvent(wxEVT_MENU, item_id));
}

void MainFrame::init_menubar_as_gcodeviewer()
{
    //BBS do not show gcode viewer mebu
#if 0
    wxMenu* fileMenu = new wxMenu;
    {
        append_menu_item(fileMenu, wxID_ANY, _L("&Open G-code") + dots + "\t" + ctrl + "O", _L("Open a G-code file"),
            [this](wxCommandEvent&) { if (m_plater != nullptr) m_plater->load_gcode(); }, "open", nullptr,
            [this]() {return m_plater != nullptr; }, this);
#ifdef __APPLE__
        append_menu_item(fileMenu, wxID_ANY, _L("Re&load from Disk") + dots + "\t" + ctrl + shift + "R",
            _L("Reload the plater from disk"), [this](wxCommandEvent&) { m_plater->reload_gcode_from_disk(); },
            "", nullptr, [this]() { return !m_plater->get_last_loaded_gcode().empty(); }, this);
#else
        append_menu_item(fileMenu, wxID_ANY, _L("Re&load from Disk") + sep + "F5",
            _L("Reload the plater from disk"), [this](wxCommandEvent&) { m_plater->reload_gcode_from_disk(); },
            "", nullptr, [this]() { return !m_plater->get_last_loaded_gcode().empty(); }, this);
#endif // __APPLE__
        fileMenu->AppendSeparator();
        append_menu_item(fileMenu, wxID_ANY, _L("Export &Toolpaths as OBJ") + dots, _L("Export toolpaths as OBJ"),
            [this](wxCommandEvent&) { if (m_plater != nullptr) m_plater->export_toolpaths_to_obj(); }, "export_plater", nullptr,
            [this]() {return can_export_toolpaths(); }, this);
        append_menu_item(fileMenu, wxID_ANY, _L("Open &Slicer") + dots, _L("Open Slicer"),
            [](wxCommandEvent&) { start_new_slicer(); }, "", nullptr,
            []() {return true; }, this);
        fileMenu->AppendSeparator();
        append_menu_item(fileMenu, wxID_EXIT, _L("&Quit"), wxString::Format(_L("Quit %s"), "Porca"),
            [this](wxCommandEvent&) { Close(false); });
    }

    // View menu
    wxMenu* viewMenu = nullptr;
    if (m_plater != nullptr) {
        viewMenu = new wxMenu();
        add_common_view_menu_items(viewMenu, std::bind(&MainFrame::can_change_view, this));
    }

    // helpmenu
    auto helpMenu = generate_help_menu();

    m_menubar = new wxMenuBar();
    m_menubar->Append(fileMenu, _L("&File"));
    if (viewMenu != nullptr) m_menubar->Append(viewMenu, _L("&View"));
    // Add additional menus from C++
    wxGetApp().add_config_menu(m_menubar);
    m_menubar->Append(helpMenu, _L("&Help"));
    SetMenuBar(m_menubar);

#ifdef __APPLE__
    // This fixes a bug on Mac OS where the quit command doesn't emit window close events
    // wx bug: https://trac.wxwidgets.org/ticket/18328
    wxMenu* apple_menu = m_menubar->OSXGetAppleMenu();
    if (apple_menu != nullptr) {
        apple_menu->Bind(wxEVT_MENU, [this](wxCommandEvent&) {
            Close();
            }, wxID_EXIT);
    }
#endif // __APPLE__
#endif
}

void MainFrame::update_menubar()
{
    if (wxGetApp().is_gcode_viewer())
        return;

    const bool is_fff = plater()->printer_technology() == ptFFF;
}

void MainFrame::reslice_now()
{
    if (m_plater)
        m_plater->reslice();
}

struct ConfigsOverwriteConfirmDialog : MessageDialog
{
    ConfigsOverwriteConfirmDialog(wxWindow *parent, wxString name, bool exported)
        : MessageDialog(parent,
                        wxString::Format(exported ? _L("A file exists with the same name: %s. Do you want to overwrite it\?") :
                                                  _L("A config exists with the same name: %s. Do you want to overwrite it\?"),
                                         name),
                        exported ? _L("Overwrite file") : _L("Overwrite config"),
                        wxYES_NO | wxNO_DEFAULT)
    {
        add_button(wxID_YESTOALL, false, _L("Yes to All"));
        add_button(wxID_NOTOALL, false, _L("No to All"));
    }
};

void MainFrame::show_action_replay()
{
    if (!m_action_replay)
        m_action_replay = new ActionReplayDialog(this);
    m_action_replay->Show();
    m_action_replay->Raise();
}

void MainFrame::export_config()
{
    ExportConfigsDialog export_configs_dlg(nullptr);
    export_configs_dlg.ShowModal();
    return;

    // Generate a cummulative configuration for the selected print, filaments and printer.
    wxDirDialog dlg(this, _L("Choose a directory"),
        from_u8(!m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir()), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    wxString path;
    if (dlg.ShowModal() == wxID_OK)
        path = dlg.GetPath();
    if (!path.IsEmpty()) {
        // Export the config bundle.
        wxGetApp().app_config->update_config_dir(into_u8(path));
        try {
            auto files = wxGetApp().preset_bundle->export_current_configs(into_u8(path), [this](std::string const & name) {
                    ConfigsOverwriteConfirmDialog dlg(this, from_u8(name), true);
                    int res = dlg.ShowModal();
                    int ids[]{wxID_NO, wxID_YES, wxID_NOTOALL, wxID_YESTOALL};
                    return std::find(ids, ids + 4, res) - ids;
            }, false);
            if (!files.empty())
                m_last_config = from_u8(files.back());
            MessageDialog dlg(this, wxString::Format(_L_PLURAL("There is %d config exported. (Only non-system configs)",
                "There are %d configs exported. (Only non-system configs)", files.size()), files.size()),
                              _L("Export Result"), wxOK);
            dlg.ShowModal();
        } catch (const std::exception &ex) {
            show_error(this, ex.what());
        }
    }
}

// Load a config file containing a Print, Filament & Printer preset.
void MainFrame::load_config_file()
{
    //BBS do not load config file
 //   if (!wxGetApp().check_and_save_current_preset_changes(_L("Loading profile file"), "", false))
 //       return;
    wxFileDialog dlg(this, _L("Select profile to load:"),
        from_u8(!m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir()),
        "config.json", _L("Config files (*.json;*.zip;*.orca_printer;*.orca_bundle;*.orca_filament)|*.json;*.zip;*.orca_printer;*.orca_bundle;*.orca_filament"), wxFD_OPEN | wxFD_MULTIPLE | wxFD_FILE_MUST_EXIST);
     wxArrayString files;
    if (dlg.ShowModal() != wxID_OK)
        return;
    dlg.GetPaths(files);
    std::vector<std::string> cfiles;
    for (auto file : files) {
        cfiles.push_back(into_u8(file));
        m_last_config = file;
    }
    cfiles = import_configs(cfiles, [this](std::string const & name) {
            ConfigsOverwriteConfirmDialog dlg(this, from_u8(name), false);
            int           res = dlg.ShowModal();
            int           ids[]{wxID_NO, wxID_YES, wxID_NOTOALL, wxID_YESTOALL};
            return std::find(ids, ids + 4, res) - ids;
        });
    auto msg = wxString::Format(_L_PLURAL("There is %d config imported. (Only non-system and compatible configs)",
        "There are %d configs imported. (Only non-system and compatible configs)", cfiles.size()), cfiles.size());
    if(cfiles.empty())
        msg += _L("\nHint: Make sure you have added the corresponding printer before importing the configs.");
    MessageDialog dlg2(this,msg ,
                        _L("Import result"), wxOK);
    dlg2.ShowModal();
}

std::vector<std::string> MainFrame::import_configs(std::vector<std::string> files, std::function<int(const std::string &)> confirm)
{
    wxGetApp().preset_bundle->import_presets(files, confirm, ForwardCompatibilitySubstitutionRule::Enable, *wxGetApp().app_config);
    if (!files.empty()) {
        wxGetApp().app_config->update_config_dir(get_dir_name(files.back()));
        wxGetApp().load_current_presets();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " presets has been import,and size is" << files.size();
        NetworkAgent* agent = wxGetApp().getAgent();
        if (agent) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " user is: " << agent->get_user_id();
        }
    }
    wxGetApp().preset_bundle->update_compatible(PresetSelectCompatibleType::Always);
    update_side_preset_ui();
    return files;
}

// Load a config file containing a Print, Filament & Printer preset from command line.
bool MainFrame::load_config_file(const std::string &path)
{
    try {
        ConfigSubstitutions config_substitutions = wxGetApp().preset_bundle->load_config_file(path, ForwardCompatibilitySubstitutionRule::Enable);
        if (!config_substitutions.empty())
            show_substitutions_info(config_substitutions, path);
    } catch (const std::exception &ex) {
        show_error(this, ex.what());
        return false;
    }
    wxGetApp().load_current_presets();
    if (Plater *plater = wxGetApp().plater())
        plater->normalize_bed_types(false);
    return true;
}

//BBS: export current config bundle as BBL default reference
//void MainFrame::export_current_configbundle()
//{
    // BBS do not export profile
   // if (!wxGetApp().check_and_save_current_preset_changes(_L("Exporting current profile bundle"),
   //     _L("Some presets are modified and the unsaved changes will not be exported into profile bundle."), false, true))
   //     return;

   // // validate current configuration in case it's dirty
   // auto err = wxGetApp().preset_bundle->full_config().validate();
   // if (! err.empty()) {
   //     show_error(this, err);
   //     return;
   // }
   // // Ask user for a file name.
   // wxFileDialog dlg(this, _L("Save BBL Default bundle as:"),
   //     !m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir(),
   //     "BBL_config_bundle.ini",
   //     file_wildcards(FT_INI), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
   // wxString file;
   // if (dlg.ShowModal() == wxID_OK)
   //     file = dlg.GetPath();
   // if (!file.IsEmpty()) {
   //     // Export the config bundle.
   //     wxGetApp().app_config->update_config_dir(get_dir_name(file));
   //     try {
   //         wxGetApp().preset_bundle->export_current_configbundle(file.ToUTF8().data());
   //     } catch (const std::exception &ex) {
			//show_error(this, ex.what());
   //     }
   // }
//}

//BBS: export all the system preset configs to seperate files
/*void MainFrame::export_system_configs()
{
    // Ask user for a file name.
    wxDirDialog dlg(this, _L("choose a directory"),
        !m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir(), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    wxString path;
    if (dlg.ShowModal() == wxID_OK)
        path = dlg.GetPath();
    if (!path.IsEmpty()) {
        // Export the config bundle.
        wxGetApp().app_config->update_config_dir(path.ToStdString());
        try {
            wxGetApp().preset_bundle->export_system_configs(path.ToUTF8().data());
        } catch (const std::exception &ex) {
            show_error(this, ex.what());
        }
    }
}*/

//void MainFrame::export_configbundle(bool export_physical_printers /*= false*/)
//{
////    ; //BBS do not export config bundle
//}

// Loading a config bundle with an external file name used to be used
// to auto - install a config bundle on a fresh user account,
// but that behavior was not documented and likely buggy.
//void MainFrame::load_configbundle(wxString file/* = wxEmptyString, const bool reset_user_profile*/)
//{
//    ; //BBS do not import config bundle
//}

// Load a provied DynamicConfig into the Print / Filament / Printer tabs, thus modifying the active preset.
// Also update the plater with the new presets.
void MainFrame::load_config(const DynamicPrintConfig& config)
{
	PrinterTechnology printer_technology = wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology();
	const auto       *opt_printer_technology = config.option<ConfigOptionEnum<PrinterTechnology>>("printer_technology");
	if (opt_printer_technology != nullptr && opt_printer_technology->value != printer_technology) {
		printer_technology = opt_printer_technology->value;
		this->plater()->set_printer_technology(printer_technology);
	}
#if 0
	for (auto tab : wxGetApp().tabs_list)
		if (tab->supports_printer_technology(printer_technology)) {
			if (tab->type() == Slic3r::Preset::TYPE_PRINTER)
				static_cast<TabPrinter*>(tab)->update_pages();
			tab->load_config(config);
		}
    if (m_plater)
        m_plater->on_config_change(config);
#else
	// Load the currently selected preset into the GUI, update the preset selection box.
    //FIXME this is not quite safe for multi-extruder printers,
    // as the number of extruders is not adjusted for the vector values.
    // (see PresetBundle::update_multi_material_filament_presets())
    // Better to call PresetBundle::load_config() instead?
    for (auto tab : wxGetApp().tabs_list)
        if (tab->supports_printer_technology(printer_technology)) {
            // Only apply keys, which are present in the tab's config. Ignore the other keys.
			for (const std::string &opt_key : tab->get_config()->diff(config))
				// Ignore print_settings_id, printer_settings_id, filament_settings_id etc.
				if (! boost::algorithm::ends_with(opt_key, "_settings_id"))
					tab->get_config()->option(opt_key)->set(config.option(opt_key));
        }

    wxGetApp().load_current_presets();
#endif
}

//BBS: GUI refactor
void MainFrame::select_tab(wxPanel* panel)
{
    if (!panel)
        return;
    if (panel == m_param_panel) {
        panel = m_plater;
    } else if (dynamic_cast<ParamsPanel*>(panel)) {
        wxGetApp().params_dialog()->Popup();
        return;
    }
    // Not panel->GetName(): Prepare and Preview share the single m_plater window, so the
    // window has no one correct name. The slot -> id lookup is the only correct resolution.
    int page_idx = m_tabpanel->FindPage(panel);
    wxString page_name = (page_idx == wxNOT_FOUND) ? wxString() : m_tabpanel->GetPageName(static_cast<size_t>(page_idx));
    if (page_name == TAB_ID_PREPARE && m_tabpanel->GetSelectedPageName() == TAB_ID_PREVIEW)
        return;
    //BBS GUI refactor: remove unused layout new/dlg
    /*if (page_idx != wxNOT_FOUND && m_layout == ESettingsLayout::Dlg)
        page_idx++;*/
    select_tab(page_name);
}

// Selects the Prepare page without the page-changed event, so the GL canvas is on screen
// and nothing else is built for the pass.
void MainFrame::select_prepare_for_gl_init()
{
    m_tabpanel->ChangeSelection(m_tabpanel->FindPageByName(TAB_ID_PREPARE));
}

// The book shows its first page as it is inserted, while the frame is hidden and nothing
// may build; the first show completes that page.
bool MainFrame::Show(bool show)
{
    const bool changed = DPIFrame::Show(show);
    if (show && changed && m_tabpanel != nullptr)
        if (wxWindow* page = m_tabpanel->GetCurrentPage())
            page->Show(true);
    return changed;
}

bool MainFrame::GLResourcesPrebuild::built() const
{
    return m_frame.m_plater != nullptr && m_frame.m_plater->canvas3D()->is_initialized() &&
           m_frame.m_plater->get_partplate_list().icon_textures_loaded();
}

bool MainFrame::GLResourcesPrebuild::build_step()
{
    GLCanvas3D* canvas = m_frame.m_plater->canvas3D();
#ifdef __WXGTK__
    // wx creates a GTK canvas's GL surface when the widget is realized, so the context can be
    // made current on it while hidden.
    gtk_widget_realize(canvas->get_wxglcanvas()->GetHandle());
#endif
    if (!canvas->make_current_for_postinit()) {
        // The first render of the canvas loads everything instead.
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": cannot make the GL context current on the hidden canvas";
        m_failed = true;
        return false;
    }
    switch (m_step) {
    case 0:
        m_failed = !wxGetApp().init_opengl();
        break;
    case 1: {
        const Size size = canvas->get_canvas_size();
        wxGetApp().imgui()->set_display_size(float(std::max(1, size.get_width())), float(std::max(1, size.get_height())));
        canvas->set_imgui_scaling();
        // Builds the font atlas without leaving a frame open at the hidden canvas's size.
        wxGetApp().imgui()->new_frame();
        wxGetApp().imgui()->end_frame();
        break;
    }
    case 2:
        // One texture per unit until none remain.
        if (m_frame.m_plater->get_partplate_list().load_next_plate_texture())
            return true;
        break;
    case 3:
        m_failed = !canvas->init();
        break;
    default:
        // Runs after init(), which sets the color mode the icons are drawn for.
        m_frame.m_plater->get_partplate_list().load_icon_textures();
        return false;
    }
    ++m_step;
    return !m_failed;
}

bool MainFrame::PrepareLayoutPrebuild::built() const
{
    // The book lays out the page it shows.
    const wxWindow* page = m_frame.m_tabpanel != nullptr ? m_frame.m_tabpanel->GetCurrentPage() : nullptr;
    return page == nullptr || page == m_frame.m_plater || page->GetSize() == m_laid_out_size;
}

bool MainFrame::PrepareLayoutPrebuild::build_step()
{
    // Sized as the book sizes the page it selects, so the selection finds nothing to lay out.
    const wxWindow* page = m_frame.m_tabpanel->GetCurrentPage();
    m_laid_out_size      = page->GetSize();
    m_frame.m_plater->SetSize(page->GetRect());
    return false;
}

// A page out of the book stays registered and is passed over; a negative order is never
// registered.
void MainFrame::prebuild_pages_when_idle()
{
    m_idle.clear();
    m_idle.add(m_gl_prebuild);
    if (m_param_panel)
        m_idle.add(m_param_panel->settings_page_prebuild());
    m_idle.add(m_prepare_layout_prebuild);
    for (LazyBase* page : m_lazy_pages)
        if (page->prebuild_order() >= 0)
            m_idle.add(*page);
    m_idle.add(*m_diff_dialog);
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": prebuild queue: " << m_idle.names();
    m_idle.start();
    m_prebuild_started = true;
}

//BBS
void MainFrame::jump_to_monitor(std::string dev_id)
{
    if (wxGetApp().app_config->get_bool("independent_plate_setups") || printer_has_fleet_entry(dev_id)) {
        open_printer_devices(PrinterDevicesAction::browse, dev_id);
        return;
    }
    m_tabpanel->SelectPageByName(TAB_ID_MONITOR);
    if (!dev_id.empty()) {
        MonitorPanel::ensure()->select_machine(dev_id);
    }
}

void MainFrame::jump_to_multipage()
{
    if (!m_multi_machine_page->in_book())
        return;
    m_tabpanel->SelectPageByName(TAB_ID_MULTI_DEVICE);
    if (MultiMachinePage* page = m_multi_machine_page->ensure())
        page->jump_to_send_page();
}


//BBS GUI refactor: remove unused layout new/dlg
void MainFrame::select_tab(const wxString& id/* = wxString()*/)
{
    //bool tabpanel_was_hidden = false;

    // Controls on page are created on active page of active tab now.
    // We should select/activate tab before its showing to avoid an UI-flickering
    auto select = [this, id](bool was_hidden) {
        // when id is empty, it means we should show the last selected tab
        //BBS GUI refactor: remove unused layout new/dlg
        //size_t new_selection = tab == (size_t)(-1) ? m_last_selected_tab : (m_layout == ESettingsLayout::Dlg && tab != 0) ? tab - 1 : tab;
        wxString new_selection = id.empty() ? m_last_selected_tab : id;

        if (m_tabpanel->GetSelectedPageName() != new_selection)
            m_tabpanel->SelectPageByName(new_selection);
#ifdef _MSW_DARK_MODE
        /*if (wxGetApp().tabs_as_menu()) {
            if (Tab* cur_tab = dynamic_cast<Tab*>(m_tabpanel->GetPage(new_selection)))
                update_marker_for_tabs_menu((m_layout == ESettingsLayout::Old ? m_menubar : m_settings_dialog.menubar()), cur_tab->title(), m_layout == ESettingsLayout::Old);
            else if (tab == 0 && m_layout == ESettingsLayout::Old)
                m_plater->get_current_canvas3D()->render();
        }*/
#endif
        // Intentionally `id`, not `new_selection`: the fallback-to-last-tab path must not
        // trigger this render even when the last selected tab was Prepare.
        if (id == TAB_ID_PREPARE && m_layout == ESettingsLayout::Old)
            m_plater->canvas3D()->render();
        else if (was_hidden) {
            Tab* cur_tab = dynamic_cast<Tab*>(m_tabpanel->GetPageByName(new_selection));
            if (cur_tab)
                cur_tab->OnActivate();
        }
    };

    select(false);
}

void MainFrame::request_select_tab(const wxString& id)
{
    wxCommandEvent* evt = new wxCommandEvent(EVT_SELECT_TAB);
    evt->SetString(id);
    wxQueueEvent(this, evt);
}

int MainFrame::get_calibration_curr_tab() {
    if (CalibrationPanel* calibration = CalibrationPanel::if_built())
        return calibration->get_tabpanel()->GetSelection();
    return -1;
}

// Set a camera direction, zoom to all objects.
void MainFrame::select_view(const std::string& direction)
{
     if (m_plater)
         m_plater->select_view(direction);
}

// #ys_FIXME_to_delete
void MainFrame::on_presets_changed(SimpleEvent &event)
{
    auto *tab = dynamic_cast<Tab*>(event.GetEventObject());
    wxASSERT(tab != nullptr);
    if (tab == nullptr) {
        return;
    }

    // Update preset combo boxes(Print settings, Filament, Material, Printer) from their respective tabs.
    auto presets = tab->get_presets();
    if (m_plater != nullptr && presets != nullptr) {

        // FIXME: The preset type really should be a property of Tab instead
        Slic3r::Preset::Type preset_type = tab->type();
        if (preset_type == Slic3r::Preset::TYPE_INVALID) {
            wxASSERT(false);
            return;
        }

        m_plater->on_config_change(*tab->get_config());

        m_plater->sidebar().update_presets(preset_type);
    }
}

// #ys_FIXME_to_delete
void MainFrame::on_value_changed(wxCommandEvent& event)
{
    auto *tab = dynamic_cast<Tab*>(event.GetEventObject());
    wxASSERT(tab != nullptr);
    if (tab == nullptr)
        return;

    auto opt_key = event.GetString();
    if (m_plater) {
        m_plater->on_config_change(*tab->get_config()); // propagate config change events to the plater
        if (opt_key == "extruders_count") {
            auto value = event.GetInt();
            m_plater->on_filament_count_change(value);
        }
    }
}

void MainFrame::on_config_changed(DynamicPrintConfig* config) const
{
    if (m_plater)
        m_plater->on_config_change(*config); // propagate config change events to the plater
}

void MainFrame::set_print_button_to_default(PrintSelectType select_type)
{
    // Orca: keep the user's remembered print/export action instead of resetting it to the computed
    // default. get_remembered_print_select() already rejects anything this printer does not offer.
    PrintSelectType remembered;
    if (get_remembered_print_select(remembered))
        select_type = remembered;

    if (select_type == eUploadGcode)
        return; // unsupported: no dropdown entry exists for this action

    m_print_btn->SetLabel(print_select_type_label(select_type));
    m_print_select = select_type;
    // get_enable_print_status() already applies can_send_gcode() to the actions that need it
    if (m_print_enable)
        m_print_enable = get_enable_print_status();
    m_print_btn->Enable(m_print_enable);
    this->Layout();
}

void MainFrame::add_to_recent_projects(const wxString& filename)
{
    if (wxFileExists(filename))
    {
        m_recent_projects.AddFileToHistory(filename);
        std::vector<std::string> recent_projects;
        size_t count = m_recent_projects.GetCount();
        for (size_t i = 0; i < count; ++i)
        {
            recent_projects.push_back(into_u8(m_recent_projects.GetHistoryFile(i)));
        }
        wxGetApp().app_config->set_recent_projects(recent_projects);
        if (WebViewPanel* home = WebViewPanel::if_built())
            home->SendRecentList(0);
    }
}

std::wstring MainFrame::FileHistory::GetThumbnailUrl(int index) const
{
    if (m_thumbnails[index].empty()) return L"";
    std::wstringstream wss;
    wss << L"data:image/png;base64,";
    wss << wxBase64Encode(m_thumbnails[index].data(), m_thumbnails[index].size());
    return wss.str();
}

bool MainFrame::FileHistory::GetPublished(int index) const
{
    return index >= 0 && index < static_cast<int>(m_published_files.size()) && m_published_files[index];
}

namespace {
boost::filesystem::path recent_preview_cache(const wxString& file)
{
    // The full path is checked inside the record as well, so a hash collision
    // is a cache miss rather than another project's preview.
    return boost::filesystem::path(data_dir()) / "cache" / "recent-project-previews" /
        (std::to_string(std::hash<std::string>{}(into_u8(file))) + ".json");
}

void cache_recent_preview(const wxString& file, const std::string& thumbnail, bool published)
{
    const auto path = recent_preview_cache(file);
    try {
        boost::filesystem::create_directories(path.parent_path());
        const auto encoded = wxBase64Encode(thumbnail.data(), thumbnail.size()).utf8_string();
        const auto contents = nlohmann::json{{"version", 1}, {"source", into_u8(file)},
            {"thumbnail", encoded}, {"published", published}}.dump();
        save_string_file(path.string() + ".tmp", contents);
        rename_file(path.string() + ".tmp", path.string());
    } catch (const std::exception&) { /* Recent previews are optional. */ }
}
}

void MainFrame::FileHistory::AddFileToHistory(const wxString &file)
{
    if (this->m_fileMaxFiles == 0)
        return;
    wxFileHistory::AddFileToHistory(file);
    if (m_load_called) {
        m_thumbnails.push_front(bbs_3mf_get_thumbnail(into_u8(file).c_str()));
        m_published_files.push_front(bbs_3mf_is_published(into_u8(file)));
        cache_recent_preview(file, m_thumbnails.front(), m_published_files.front());
    } else {
        m_thumbnails.push_front("");
        m_published_files.push_front(false);
    }
}

void MainFrame::FileHistory::RemoveFileFromHistory(size_t i)
{
    if (i >= m_thumbnails.size()) // FIX zero max
        return;
    wxFileHistory::RemoveFileFromHistory(i);
    m_thumbnails.erase(m_thumbnails.begin() + i);
    m_published_files.erase(m_published_files.begin() + i);
}

size_t MainFrame::FileHistory::FindFileInHistory(const wxString & file)
{
    return m_fileHistory.Index(file);
}

void MainFrame::FileHistory::LoadThumbnails()
{
    // Reopening recent source files here can block startup on an unavailable
    // volume, cloud hydration or a file-access prompt. Load only our own cache;
    // a successful project open/save refreshes it from the actual archive.
    for (size_t i = 0; i < GetCount(); ++i) {
        const auto file = GetHistoryFile(i);
        const auto path = recent_preview_cache(file);
        boost::system::error_code ec;
        const auto size = boost::filesystem::file_size(path, ec);
        if (ec || size > 1024 * 1024) continue;
        try {
            std::string contents;
            load_string_file(path, contents);
            const auto cached = nlohmann::json::parse(contents);
            if (cached.value("version", 0) != 1 || cached.value("source", std::string()) != into_u8(file)) continue;
            const auto thumbnail = wxBase64Decode(from_u8(cached.value("thumbnail", std::string())));
            if (thumbnail.GetDataLen()) m_thumbnails[i].assign(static_cast<const char*>(thumbnail.GetData()), thumbnail.GetDataLen());
            m_published_files[i] = cached.value("published", false);
        } catch (const std::exception&) { /* Keep an empty preview on a cache miss. */ }
    }
    m_load_called = true;
}

inline void MainFrame::FileHistory::SetMaxFiles(int max)
{
    m_fileMaxFiles  = max;
    size_t numFiles = m_fileHistory.size();
    while (numFiles > m_fileMaxFiles)
        RemoveFileFromHistory(--numFiles);
}

void MainFrame::get_recent_projects(boost::property_tree::wptree &tree, int images)
{
    for (size_t i = 0; i < m_recent_projects.GetCount(); ++i) {
        boost::property_tree::wptree item;
        std::wstring proj = m_recent_projects.GetHistoryFile(i).ToStdWstring();
        item.put(L"project_name", proj.substr(proj.find_last_of(L"/\\") + 1));
        item.put(L"path", proj);
        item.put(L"published", m_recent_projects.GetPublished(i) ? L"1" : L"0");
        boost::system::error_code ec;
        std::time_t t = boost::filesystem::last_write_time(proj, ec);
        if (!ec) {
            std::wstring time = wxDateTime(t).FormatISOCombined(' ').ToStdWstring();
            item.put(L"time", time);
            if (i <= images) {
                auto thumbnail = m_recent_projects.GetThumbnailUrl(i);
                if (!thumbnail.empty()) item.put(L"image", thumbnail);
            }
        } else {
            item.put(L"time", _L("File is missing"));
        }
        tree.push_back({L"", item});
    }
}

void MainFrame::open_recent_project(size_t file_id, wxString const & filename)
{
    if (file_id == size_t(-1)) {
        file_id = m_recent_projects.FindFileInHistory(filename);
    }
    if (wxFileExists(filename)) {
        CallAfter([this, filename] {
            if (wxGetApp().can_load_project())
                m_plater->load_project(filename);
        });
    }
    else
    {
        MessageDialog msg(this, _L("The project is no longer available."), _L("Error"), wxOK | wxYES_DEFAULT);
        if (msg.ShowModal() == wxID_YES)
        {
            m_recent_projects.RemoveFileFromHistory(file_id);
            std::vector<std::string> recent_projects;
            size_t count = m_recent_projects.GetCount();
            for (size_t i = 0; i < count; ++i)
            {
                recent_projects.push_back(into_u8(m_recent_projects.GetHistoryFile(i)));
            }
            wxGetApp().app_config->set_recent_projects(recent_projects);
            if (WebViewPanel* home = WebViewPanel::if_built())
                home->SendRecentList(-1);
        }
    }
}

void MainFrame::remove_recent_project(size_t file_id, wxString const &filename)
{
    if (file_id == size_t(-1)) {
        if (filename.IsEmpty())
            while (m_recent_projects.GetCount() > 0)
                m_recent_projects.RemoveFileFromHistory(0);
        else
            file_id = m_recent_projects.FindFileInHistory(filename);
    }
    if (file_id != size_t(-1))
        m_recent_projects.RemoveFileFromHistory(file_id);
    std::vector<std::string> recent_projects;
    size_t count = m_recent_projects.GetCount();
    for (size_t i = 0; i < count; ++i)
    {
        recent_projects.push_back(into_u8(m_recent_projects.GetHistoryFile(i)));
    }
    wxGetApp().app_config->set_recent_projects(recent_projects);
    if (WebViewPanel* home = WebViewPanel::if_built())
        home->SendRecentList(-1);
}

void MainFrame::load_url(wxString url)
{
    BOOST_LOG_TRIVIAL(trace) << "load_url:" << url;
    auto evt = new wxCommandEvent(EVT_LOAD_URL, this->GetId());
    evt->SetString(url);
    wxQueueEvent(this, evt);
}

void MainFrame::load_printer_url(wxString url, wxString apikey)
{
    BOOST_LOG_TRIVIAL(trace) << "load_printer_url:" << url;
    auto evt = new LoadPrinterViewEvent(EVT_LOAD_PRINTER_URL, this->GetId());
    evt->SetString(url);
    evt->SetAPIkey(apikey);
    wxQueueEvent(this, evt);
}

void MainFrame::load_printer_url()
{
    // Resolve on the GUI thread, after queued agent/machine changes. Do not queue a
    // snapshot of the outgoing agent's URL for delivery after the switch.
    if (m_printer_url_refresh_pending)
        return;
    m_printer_url_refresh_pending = true;
    CallAfter([this] {
        m_printer_url_refresh_pending = false;
        if (!wxGetApp().is_closing())
            refresh_printer_url();
    });
}

void MainFrame::set_printer_url(wxString url, wxString apikey)
{
    m_printer_url = std::move(url);
    m_printer_api_key = std::move(apikey);
    if (PrinterWebView* view = PrinterWebView::if_built())
        view->load_url(m_printer_url, m_printer_api_key);
}

void MainFrame::refresh_printer_url()
{
    const bool use_printer_agents = wxGetApp().app_config->get_bool("use_printer_agents");
    if (MonitorPanel* monitor = MonitorPanel::if_built())
        monitor->update_web_tab();
    if (use_printer_agents)
        return;

    PresetBundle &preset_bundle = *wxGetApp().preset_bundle;
    if (preset_bundle.use_bbl_device_tab())
        return;

    auto     cfg = preset_bundle.printers.get_edited_preset().config;
    if (cfg.opt_string("print_host").empty()) {
        if (auto *device_manager = wxGetApp().getDeviceManager()) {
            const std::string agent_id = device_manager->get_current_printer_agent_id();
            auto *machine = device_manager->get_selected_machine();
            if (!machine) {
                auto machines = device_manager->get_my_machine_list(agent_id);
                if (machines.size() == 1)
                    machine = machines.begin()->second;
            }
            if (machine && !machine->get_dev_ip().empty())
                cfg.opt_string("print_host") = machine->get_dev_ip();
        }
    }
    wxString url = from_u8(PrintHost::get_print_host_webui(&cfg));
    wxString apikey;
    const auto host_type = cfg.option<ConfigOptionEnum<PrintHostType>>("host_type")->value;
    if (cfg.has("printhost_apikey") && host_type != htSimplyPrint)
        apikey = cfg.opt_string("printhost_apikey");
    if (!url.empty()) {
        set_printer_url(url, apikey);
    }
}

bool MainFrame::is_printer_view() const { return m_tabpanel->GetSelectedPageName() == TAB_ID_MONITOR; }


void MainFrame::refresh_plugin_tips()
{
    if (WebViewPanel* home = WebViewPanel::if_built())
        home->ShowNetpluginTip();
}

void MainFrame::RunScript(wxString js)
{
    if (WebViewPanel* home = WebViewPanel::if_built())
        home->RunScript(js);
}

void MainFrame::technology_changed()
{
    // update menu titles
    PrinterTechnology pt = plater()->printer_technology();
    if (int id = m_menubar->FindMenu(pt == ptFFF ? _omitL("Material Settings") : _L("Filament settings")); id != wxNOT_FOUND)
        m_menubar->SetMenuLabel(id, pt == ptSLA ? _omitL("Material Settings") : _L("Filament settings"));
}

// Opens the calibration wizard for `calib_kind`. Single source of truth for the wizard lifecycle:
// the Calibration menu handlers and the Speed Dial native commands both call it. Most wizards are
// cached members reused across launches; cornering/input-shaping build a fresh transient dialog.
// Call while the Prepare (3D) panel is shown.
void MainFrame::run_calibration(CalibKind calib_kind)
{
    switch (calib_kind) {
    case CalibKind::Temperature: {
        if (!m_temp_calib_dlg)
            m_temp_calib_dlg = new Temp_Calibration_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        m_temp_calib_dlg->ShowModal();
        break;
    }
    case CalibKind::MaxVolumetric: {
        if (!m_vol_test_dlg)
            m_vol_test_dlg = new MaxVolumetricSpeed_Test_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        m_vol_test_dlg->ShowModal();
        break;
    }
    case CalibKind::PressureAdvance: {
        if (!m_pa_calib_dlg)
            m_pa_calib_dlg = new PA_Calibration_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        m_pa_calib_dlg->ShowModal();
        break;
    }
    case CalibKind::FlowRatio: {
        if (!m_plater)
            break;
        if (!m_flow_rate_calib_dlg)
            m_flow_rate_calib_dlg = new FlowRateCalibrationDialog((wxWindow*) this, wxID_ANY, m_plater);
        m_flow_rate_calib_dlg->ShowModal();
        break;
    }
    case CalibKind::Retraction: {
        if (!m_retraction_calib_dlg)
            m_retraction_calib_dlg = new Retraction_Test_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        m_retraction_calib_dlg->ShowModal();
        break;
    }
    case CalibKind::Cornering: {
        auto dlg = new Cornering_Test_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        dlg->ShowModal();
        dlg->Destroy();
        break;
    }
    case CalibKind::InputShapingFreq: {
        auto dlg = new Input_Shaping_Freq_Test_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        dlg->ShowModal();
        dlg->Destroy();
        break;
    }
    case CalibKind::InputShapingDamp: {
        auto dlg = new Input_Shaping_Damp_Test_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        dlg->ShowModal();
        dlg->Destroy();
        break;
    }
    case CalibKind::VFA: {
        if (!m_vfa_test_dlg)
            m_vfa_test_dlg = new VFA_Test_Dlg((wxWindow*) this, wxID_ANY, m_plater);
        m_vfa_test_dlg->ShowModal();
        break;
    }
    }
}


//
// Called after the Preferences dialog is closed and the program settings are saved.
// Update the UI based on the current preferences.
void MainFrame::update_ui_from_settings()
{
    if (m_plater)
        m_plater->update_ui_from_settings();
    for (auto tab: wxGetApp().tabs_list)
        tab->update_ui_from_settings();
}


void MainFrame::update_side_preset_ui()
{
    // select last preset
    for (auto tab : wxGetApp().tabs_list) {
        tab->update_tab_ui();
    }

    //BBS: update the preset
    m_plater->sidebar().update_presets(Preset::TYPE_PRINTER);
    m_plater->sidebar().update_presets(Preset::TYPE_FILAMENT);


    //take off multi machine
    if (MultiMachinePage* multi_machine = MultiMachinePage::if_built())
        multi_machine->clear_page();
}

std::string MainFrame::get_base_name(const wxString &full_name, const char *extension) const
{
    boost::filesystem::path filename = boost::filesystem::path(full_name.wx_str()).filename();
    if (extension != nullptr)
		filename = filename.replace_extension(extension);
    return filename.string();
}

std::string MainFrame::get_dir_name(const wxString &full_name) const
{
    return boost::filesystem::path(into_u8(full_name)).parent_path().string();
}


// ----------------------------------------------------------------------------
// SettingsDialog
// ----------------------------------------------------------------------------

SettingsDialog::SettingsDialog(MainFrame* mainframe)
:DPIDialog(NULL, wxID_ANY, wxString("Porca") + " - " + _L("Settings"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_FRAME_STYLE, "settings_dialog")
//: DPIDialog(mainframe, wxID_ANY, wxString("Porca") + " - " + _L("Settings"), wxDefaultPosition, wxDefaultSize,
//        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMINIMIZE_BOX | wxMAXIMIZE_BOX, "settings_dialog"),
{
    if (wxGetApp().is_gcode_viewer())
        return;

#if defined(__WXMSW__)
    // ys_FIXME! temporary workaround for correct font scaling
    // Because of from wxWidgets 3.1.3 auto rescaling is implemented for the Fonts,
    // From the very beginning set dialog font to the wxSYS_DEFAULT_GUI_FONT
    this->SetFont(wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT));
#else
    this->SetFont(wxGetApp().normal_font());
    this->SetBackgroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW));
#endif // __WXMSW__

    // Load the icon either from the exe, or from the ico file.
#if _WIN32
    {
        TCHAR szExeFileName[MAX_PATH];
        GetModuleFileName(nullptr, szExeFileName, MAX_PATH);
        SetIcon(wxIcon(szExeFileName, wxBITMAP_TYPE_ICO));
    }
#else
    SetIcon(wxIcon(var("Porca_128px.png"), wxBITMAP_TYPE_PNG));
#endif // _WIN32

    //just hide the Frame on closing
    this->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& evt) { this->Hide(); });

#ifdef _MSW_DARK_MODE
    if (wxGetApp().tabs_as_menu()) {
        // menubar
        //m_menubar = new wxMenuBar();
        //add_tabs_as_menu(m_menubar, mainframe, this);
        //this->SetMenuBar(m_menubar);
    }
#endif

    // initialize layout
    auto sizer = new wxBoxSizer(wxVERTICAL);
    sizer->SetSizeHints(this);
    SetSizer(sizer);
    Fit();

    const wxSize min_size = wxSize(85 * em_unit(), 50 * em_unit());
#ifdef __APPLE__
    // Using SetMinSize() on Mac messes up the window position in some cases
    // cf. https://groups.google.com/forum/#!topic/wx-users/yUKPBBfXWO0
    SetSize(min_size);
#else
    SetMinSize(min_size);
    SetSize(GetMinSize());
#endif
    Layout();
}

void SettingsDialog::on_dpi_changed(const wxRect& suggested_rect)
{
    if (wxGetApp().is_gcode_viewer())
        return;

    const int& em = em_unit();
    const wxSize& size = wxSize(85 * em, 50 * em);

    // BBS
    m_tabpanel->Rescale();

    // update Tabs
    for (auto tab : wxGetApp().tabs_list)
        tab->msw_rescale();

    SetMinSize(size);
    Fit();
    Refresh();
}


} // GUI
} // Slic3r
