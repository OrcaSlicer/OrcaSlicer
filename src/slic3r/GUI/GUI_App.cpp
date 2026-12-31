#include "CloudProvider.hpp"
#include "ExportPresetBundleDialog.hpp"
#include "ICloudServiceAgent.hpp"
#include "IPrinterAgent.hpp"
#include "OrcaCloudServiceAgent.hpp"
#include "libslic3r/Technologies.hpp"
#include "libslic3r/Platform.hpp"
#include <future>
#include "libslic3r/Memory.hpp"
#include "GUI_App.hpp"
#ifdef __APPLE__
#include "MacUpdater.hpp"
#endif
#include "BBLTopbar.hpp"
#include "Shortcuts.hpp"
#include "DeviceCore/DevConfigUtil.h"
#include "BindDialog.hpp"
#include "DeviceManager.hpp"
#include "HMS.hpp"
#include "PresetBundleDialog.hpp"
#include "WebUserLoginDialog.hpp"
#include "WebViewDialog.hpp"
#include "slic3r/Utils/BBLCloudServiceAgent.hpp"
#include "slic3r/Utils/CloudDeleteQueue.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "GUI_Init.hpp"
#include "GUI_ObjectList.hpp"
#include "slic3r/GUI/UserManager.hpp"
#include "slic3r/GUI/TaskManager.hpp"
#include "format.hpp"
#include "libslic3r_version.h"
#include "BuildCommit.hpp"
#include "Downloader.hpp"
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/assert/source_location.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <atomic>
#include <boost/asio/ip/basic_endpoint.hpp>
#include <boost/chrono/duration.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/directory.hpp>
#include <boost/format/exceptions.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/exception.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <boost/log/detail/native_typeof.hpp>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <cassert>
#include <filesystem>
#include <ctime>
#include "libslic3r/AppConfig.hpp"
#include <ios>
#include <chrono>
#include <functional>
#include <boost/optional/optional.hpp>
#include <fstream>
#include <boost/none.hpp>
#include <cstring>
#include <cmath>
#include <climits>
#include <cctype>
#include <cstdio>
#include <libslic3r/Config.hpp>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <ostream>
#include <new>
#include "libslic3r/Exception.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include <memory>
#include "slic3r/GUI/Jobs/UpgradeNetworkJob.hpp"
#include "slic3r/GUI/Jobs/SendJob.hpp"
#include "slic3r/GUI/Printer/BambuCameraBackend.hpp"
#include "slic3r/GUI/Printer/ICameraPlaybackBackend.hpp"
#include "slic3r/GUI/Printer/StaticBambuLib.hpp"
#include <miniz.h>
#include "slic3r/GUI/Monitor.hpp"
#include "slic3r/GUI/OpenGLManager.hpp"
#include "slic3r/GUI/Operations/PluginOps.hpp"
#include "slic3r/GUI/Operations/PreferenceOps.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include <optional>
#include "slic3r/GUI/UserNotification.hpp"
#include <map>
#include "libslic3r/Preset.hpp"
#include <set>
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/PrinterWebView.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <slic3r/plugin/PythonPluginInterface.hpp>
#include <string>
#include <vector>
#include <initializer_list>
#include <sstream>
#include <wx/dcclient.h>
#include <wx/chartype.h>
#include <utility>
#include <wx/app.h>
#include <wx/busycursor.h>
#include <wx/debug.h>
#include <wx/anybutton.h>
#include <wx/clntdata.h>
#include <unordered_set>
#include <stdio.h>
#include <wx/arrstr.h>
#include <wx/event.h>
#include <wx/strconv.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <wx/frame.h>
#include <wx/filename.h>
#include <wx/translation.h>
#include <wx/msgdlg.h>
#include <wx/setup.h>
#include <wx/timer.h>
#include <wx/snglinst.h>
#include <wx/image.h>
#include <wx/settings.h>
#include <wx/font.h>
#include <wx/platinfo.h>
#include <wx/language.h>
#include <wx/localedefs.h>
#include <wx/eventfilter.h>
#include <wx/toplevel.h>
#include <wx/window.h>
#include <wx/process.h>

#ifdef _WIN32
#include <windows.h>
#endif

// Localization headers: include libslic3r version first so everything in this file
// uses the slic3r/GUI version (the macros will take precedence over the functions).
// Also, there is a check that the former is not included from slic3r module.
// This is the only place where we want to allow that, so define an override macro.
#define SLIC3R_ALLOW_LIBSLIC3R_I18N_IN_SLIC3R
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#undef SLIC3R_ALLOW_LIBSLIC3R_I18N_IN_SLIC3R
#include "slic3r/GUI/I18N.hpp"

#include <algorithm>
#include <iterator>
#include <exception>
#include <cstddef>
#include <cstdlib>
#include <cwchar>
#include <mutex>
#include <regex>
#include <system_error>
#include <thread>
#include <string_view>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string.hpp>
#include <boost/format.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/log/sources/record_ostream.hpp>
#include <boost/log/sources/severity_feature.hpp>
#include <boost/log/sources/severity_logger.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/beast/core/detail/base64.hpp>

#include <wx/stdpaths.h>
#include <wx/imagpng.h>
#include <wx/display.h>
#include <wx/menu.h>
#include <wx/menuitem.h>
#include <wx/filedlg.h>
#include <wx/progdlg.h>
#include <wx/busyinfo.h>
#include <wx/dir.h>
#include <wx/wupdlock.h>
#include <wx/filefn.h>
#include <wx/sysopt.h>
#include <wx/richmsgdlg.h>
#include <wx/log.h>
#include <wx/intl.h>

#include <wx/dialog.h>
#include <wx/textctrl.h>
#include <wx/splash.h>
#include <wx/weakref.h>
#include <wx/fontutil.h>
#include <wx/glcanvas.h>
#include <wx/utils.h>
#include <openssl/hmac.h>
#include <openssl/evp.h>

#include "libslic3r/Utils.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/InstanceLock.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "slic3r/plugin/host/PluginHostUi.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"

#include "GUI.hpp"
#include "GUI_Utils.hpp"
#include "3DScene.hpp"
#include "MainFrame.hpp"
#include "Plater.hpp"
#include "AgentActivityPanel.hpp"
#include "RunScriptPanel.hpp"
#include "GLCanvas3D.hpp"
#include "EncodedFilament.hpp"
#include "GeneratedConfig.hpp"

#include "DeviceCore/DevAgentOrder.h"
#include "DeviceCore/DevManager.h"
#include "DeviceCore/DevPresetHost.h"

#include "../Utils/PresetUpdater.hpp"
#include "../Utils/PrintHost.hpp"
#include "../Utils/Process.hpp"
#include "../Utils/wxInspectorPlugins/Registration.hpp"
#include "../Utils/Http.hpp"
#include "../Utils/CrealityHostDiscovery.hpp"
#include "../Utils/CrealityPrint.hpp"
#include "../Utils/InstanceID.hpp"
#include "../Utils/UndoRedo.hpp"
#include "slic3r/Config/Snapshot.hpp"
#include "Preferences.hpp"
#include "Tab.hpp"
#include "UpdateDialogs.hpp"
#include "Mouse3DController.hpp"
#include "RemovableDriveManager.hpp"
#include "InstanceCheck.hpp"
#ifdef __APPLE__
#include "../Utils/MacDarkMode.hpp"
#include "DeepLinkHandlerMac.h"
#endif
#include "NotificationManager.hpp"
#include "UnsavedChangesDialog.hpp"
#include "SavePresetDialog.hpp"
#include "PrintHostDialogs.hpp"
#include "NetworkPluginDialog.hpp"
#include "DesktopIntegrationDialog.hpp"
#include "KBShortcutsDialog.hpp"
#include "DownloadProgressDialog.hpp"
#include "TroubleshootDialog.hpp"

#include "BitmapCache.hpp"
#include "Notebook.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/SplashScreen.hpp"
#include "Widgets/ProgressDialog.hpp"

//BBS: DailyTip and UserGuide Dialog
#include "WebGuideDialog.hpp"
#include "ReleaseNote.hpp"
#include "PrivacyUpdateDialog.hpp"
#include "ModelMall.hpp"
#include "HintNotification.hpp"

#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/BBLNetworkPlugin.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "slic3r/Utils/PrinterCommLogger.hpp"

#include "PluginsDialog.hpp"
#include "SpeedDialDialog.hpp"
#include "TerminalDialog.hpp"
#include "libslic3r/Format/STEP.hpp"
#include "libslic3r/Semver.hpp"
#include "slic3r/GUI/ActionRegistry.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "slic3r/GUI/ConfigWizard.hpp"
#include "slic3r/GUI/ConfigWizardTypes.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/HttpServer.hpp"
#include "slic3r/GUI/Mcp/AutomationRuntime.hpp"
#include "slic3r/GUI/Mcp/LaunchRun.hpp"
#include "slic3r/GUI/Mcp/McpEndpoint.hpp"
#include "slic3r/GUI/Mcp/McpOptions.hpp"
#include "slic3r/GUI/Mcp/McpPluginCaller.hpp"
#include "slic3r/GUI/Mcp/PythonScriptsDialog.hpp"
#include "slic3r/GUI/NativeCommands.hpp"
#include "slic3r/plugin/PluginOperations.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/ParamsDialog.hpp"
#include "slic3r/GUI/ParamsPanel.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/TextureLibrary.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/plugin/host/PluginPages.hpp"
#include "slic3r/plugin/host/PluginPrinterAssets.hpp"
#include "slic3r/plugin/host/PluginResourceTextures.hpp"
#include <wx/defs.h>
#include "slic3r/GUI/Widgets/WebView.hpp"
#include <cwchar>
#include <wx/dataview.h>
#include <wx/itemattr.h>
#include <wx/version.h>

//#ifdef WIN32
//#include "BaseException.h"
//#endif


#ifdef __WXMSW__
#include <dbt.h>
#include <shlobj.h>

#ifdef __WINDOWS__
#ifdef _MSW_DARK_MODE
#include "dark_mode.hpp"
#include "wx/headerctrl.h"
#include "wx/msw/headerctrl.h"

typedef BOOL (WINAPI *LPFN_ISWOW64PROCESS2)(
    HANDLE hProcess,
    USHORT *pProcessMachine,
    USHORT *pNativeMachine
);

#endif // _MSW_DARK_MODE
#endif // __WINDOWS__

#endif
#include <nlohmann/json.hpp>
#include "libslic3r/UpdateChannel.hpp"
#include "libslic3r/UpdateHandoff.hpp"
#ifdef _WIN32
#include <boost/dll/runtime_symbol_info.hpp>
#include <direct.h>
#endif

#ifdef WIN32
#include "dev-utils/BaseException.h"
#endif

#if ENABLE_THUMBNAIL_GENERATOR_DEBUG
#include <boost/beast/core/detail/base64.hpp>
#include <boost/nowide/fstream.hpp>
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG

#ifdef __WXGTK__
#include "LinuxDisplayBackend.hpp"
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
#include <locale.h>
#endif

// Needed for forcing menu icons back under gtk2 and gtk3
#if defined(__WXGTK20__) || defined(__WXGTK3__)
    #include <gtk/gtk.h>
#endif

namespace fs = boost::filesystem;
using namespace std::literals;
namespace pt = boost::property_tree;
using json = nlohmann::json;

namespace Slic3r {
namespace GUI {

class MainFrame;

namespace {
// Copies the updater helper into its cache; defined with the updater below. Declared
// here so on_init can start it on a worker thread.
std::string extract_updater_helper();
std::string extract_updater_helper_from(const fs::path& exe_dir, const fs::path& helper_dir);

// The updater's paths depend on where the app is installed: the helper writes into
// <cache>/downloads/<install id>. Set them before anything reads them.
void set_updater_paths()
{
    set_updater_cache_dir(update_cache_dir());
    set_updater_install_root(app_install_root());
}
} // namespace

// The OrcaCloud agent behind the shared NetworkAgent, or null when networking/OrcaCloud is not
// available (e.g. stealth mode or the network plugin still loading).
static std::shared_ptr<OrcaCloudServiceAgent> get_orca_cloud_agent(NetworkAgent* agent)
{
    return agent ? std::dynamic_pointer_cast<OrcaCloudServiceAgent>(agent->get_cloud_agent()) : nullptr;
}

// Full {web} page URL for a same-site OrcaCloud path, or empty when it cannot be built. An already
// open cloud pane is navigated straight to it, without re-running the session handoff.
static wxString cloud_page_url(NetworkAgent* agent, const std::string& path)
{
    if (path.empty())
        return {};
    auto orca = get_orca_cloud_agent(agent);
    if (!orca)
        return {};
    std::string base = orca->get_cloud_base_url();
    while (!base.empty() && base.back() == '/')
        base.pop_back();
    if (base.empty())
        return {};
    return from_u8(base + path);
}

void start_ping_test()
{
    return;
    wxArrayString output;
    wxExecute("ping www.amazon.com", output, wxEXEC_NODISABLE);

    wxString output_i;
    std::string output_temp;

    for (int i = 0; i < output.size(); i++) {
        output_i = output[i].To8BitData();
        output_temp = output_i.ToStdString(wxConvUTF8);
        BOOST_LOG_TRIVIAL(info) << "ping amazon:" << output_temp;

    }
    wxExecute("ping www.apple.com", output, wxEXEC_NODISABLE);
    for (int i = 0; i < output.size(); i++) {
        output_i = output[i].To8BitData();
        output_temp = output_i.ToStdString(wxConvUTF8);
        BOOST_LOG_TRIVIAL(info) << "ping www.apple.com:" << output_temp;
    }
    wxExecute("ping www.bambulab.com", output, wxEXEC_NODISABLE);
    for (int i = 0; i < output.size(); i++) {
        output_i = output[i].To8BitData();
        output_temp = output_i.ToStdString(wxConvUTF8);
        BOOST_LOG_TRIVIAL(info) << "ping bambulab:" << output_temp;
    }
    //Get GateWay IP
    wxExecute("ping 192.168.0.1", output, wxEXEC_NODISABLE);
    for (int i = 0; i < output.size(); i++) {
        output_i = output[i].To8BitData();
        output_temp = output_i.ToStdString(wxConvUTF8);
        BOOST_LOG_TRIVIAL(info) << "ping 192.168.0.1:" << output_temp;
    }
}

std::string VersionInfo::convert_full_version(std::string short_version)
{
    std::string result = "";
    std::vector<std::string> items;
    boost::split(items, short_version, boost::is_any_of("."));
    if (items.size() == VERSION_LEN) {
        for (int i = 0; i < VERSION_LEN; i++) {
            std::stringstream ss;
            ss << std::setw(2) << std::setfill('0') << items[i];
            result += ss.str();
            if (i != VERSION_LEN - 1)
                result += ".";
        }
        return result;
    }
    return result;
}

std::string VersionInfo::convert_short_version(std::string full_version)
{
    full_version.erase(std::remove(full_version.begin(), full_version.end(), '0'), full_version.end());
    return full_version;
}

#ifdef _WIN32
bool is_associate_files(std::wstring extend)
{
    wchar_t app_path[MAX_PATH];
    ::GetModuleFileNameW(nullptr, app_path, sizeof(app_path));

    std::wstring prog_id             = L" Orca.Slicer.1";
    std::wstring reg_base            = L"Software\\Classes";
    std::wstring reg_extension       = reg_base + L"\\." + extend;

    wchar_t szValueCurrent[1000];
    DWORD   dwType;
    DWORD   dwSize = sizeof(szValueCurrent);

    int iRC = ::RegGetValueW(HKEY_CURRENT_USER, reg_extension.c_str(), nullptr, RRF_RT_ANY, &dwType, szValueCurrent, &dwSize);

    bool bDidntExist = iRC == ERROR_FILE_NOT_FOUND;

    if (!bDidntExist && ::wcscmp(szValueCurrent, prog_id.c_str()) == 0)
        return true;

    return false;
}
#endif

// The splash art, at the size the window uses.
static wxBitmap splash_logo(const char* key, const wxSize& size)
{
    BitmapCache     bmp_cache;
    const wxBitmap* logo = bmp_cache.load_svg(key, size.GetWidth(), size.GetHeight());
    return logo != nullptr ? *logo : wxBitmap();
}

// The variant the application's own theme needs. The updater's window picks its variant from
// the system theme instead, which is why both are written out below.
static const char* splash_logo_key()
{
    const bool dark_mode = StateColor::darkModeColorFor(wxColour("#6B6A6A")) != wxColour("#6B6A6A");
    return dark_mode ? "splash_logo_dark" : "splash_logo";
}

// Scales a font for the display the window is on: the generic scaling in Font.cpp uses
// the primary display. Without this the version line is wrong on a second monitor.
static void splash_scale_font(wxFont& font, float scale, const wxWindow* window)
{
#ifdef __WXMSW__
    wxNativeFontInfo nfi = *font.GetNativeFontInfo();
    const float      point_size_new = scale * font.GetPointSize();
    nfi.lf.lfHeight                 = nfi.GetLogFontHeightAtPPI(point_size_new, get_dpi_for_window(window));
    nfi.pointSize                   = point_size_new;
    font                            = wxFont(nfi);
#else
    (void) window;
    font.Scale(scale);
#endif
}

// The helper's window paints the startup splash, so it needs the same art, in both theme
// variants: the helper follows the system theme, which need not be the application's. Written
// beside the extracted helper, because a separate process cannot read the bitmap cache.
static void write_updater_splash_logo()
{
    const wxSize logo_size = wxWindow::FromDIP(wxSize(480, 480), nullptr);
    for (const char* key : { "splash_logo", "splash_logo_dark" }) {
        const wxBitmap logo = splash_logo(key, logo_size);
        if (!logo.IsOk())
            continue;
        const std::string path = (fs::path(updater_helper_dir()) / (std::string(key) + ".png")).string();
        if (!logo.ConvertToImage().SaveFile(wxString::FromUTF8(path), wxBITMAP_TYPE_PNG))
            BOOST_LOG_TRIVIAL(warning) << "Could not write the updater's splash art to " << path;
    }
}

#ifdef __linux__
static void migrate_flatpak_legacy_datadir(const boost::filesystem::path &data_dir_path)
{
    if (!is_running_in_flatpak())
        return; // Not running as a Flatpak, nothing to migrate.
    
    namespace fs = boost::filesystem;

    if (fs::exists(data_dir_path)){
        std::cerr << "New Flatpak data dir: " << data_dir_path << std::endl;
        return;
    }
    std::cerr << "Migrating Flatpak data dir: " << data_dir_path << std::endl;

    std::string legacy_data_dir_str = data_dir_path.string();
    boost::replace_first(legacy_data_dir_str, "com.orcaslicer.OrcaSlicer", "io.github.softfever.OrcaSlicer");
    const fs::path legacy_data_dir(legacy_data_dir_str);

    std::cerr << "Legacy Flatpak data dir: " << legacy_data_dir << std::endl;

    if ( ! fs::exists(legacy_data_dir) || ! fs::is_directory(legacy_data_dir))
        return;
    std::cerr << "Legacy Flatpak data dir exists: " << legacy_data_dir << std::endl;

    try {
        std::cerr << "Migrating Flatpak data dir from " << legacy_data_dir << " to " << data_dir_path << std::endl;
        copy_directory_recursively(legacy_data_dir, data_dir_path);
    } catch (const std::exception &ex) {
        std::cerr << "Failed to migrate Flatpak data dir from " << legacy_data_dir << " to " << data_dir_path << ": " << ex.what() << std::endl;
    }
}

bool static check_old_linux_datadir(const wxString& app_name) {
    // If we are on Linux and the datadir does not exist yet, look into the old
    // location where the datadir was before version 2.3. If we find it there,
    // tell the user that he might wanna migrate to the new location.
    // (https://github.com/prusa3d/PrusaSlicer/issues/2911)
    // To be precise, the datadir should exist, it is created when single instance
    // lock happens. Instead of checking for existence, check the contents.

    namespace fs = boost::filesystem;

    std::string new_path = Slic3r::data_dir();

    std::string default_path = xdg_config_dir(app_name.ToUTF8().data());

    if (new_path != default_path) {
        // This happens when the user specifies a custom --datadir.
        // Do not show anything in that case.
        return true;
    }

    fs::path data_dir = fs::path(new_path);
    if (! fs::is_directory(data_dir))
        return true; // This should not happen.

    int file_count = std::distance(fs::directory_iterator(data_dir), fs::directory_iterator());

    if (file_count <= 1) { // just cache dir with an instance lock
        // BBS
    } else {
        // If the new directory exists, be silent. The user likely already saw the message.
    }
    return true;
}
#endif

struct FileWildcards {
    const char*                 title_id;
    std::vector<std::string_view> file_extensions;
};

static const FileWildcards file_wildcards_by_type[FT_SIZE] = {
    /* FT_STEP */    { L("STEP files"),      { ".stp"sv, ".step"sv } },
    /* FT_STL */     { L("STL files"),       { ".stl"sv } },
    /* FT_OBJ */     { L("OBJ files"),       { ".obj"sv } },
    /* FT_AMF */     { L("AMF files"),       { ".amf"sv, ".zip.amf"sv, ".xml"sv } },
    /* FT_3MF */     { L("3MF files"),       { ".3mf"sv } },
    /* FT_GCODE_3MF */ {L("G-code 3MF files"), {".gcode.3mf"sv}},
    /* FT_GCODE */   { L("G-code files"),    { ".gcode"sv} },
#ifdef __APPLE__
    /* FT_MODEL */
    {L("Supported files"), {".3mf"sv, ".stl"sv, ".oltp"sv, ".stp"sv, ".step"sv, ".svg"sv, ".amf"sv, ".obj"sv, ".gltf"sv, ".glb"sv, ".fbx"sv, ".usd"sv, ".usda"sv, ".usdc"sv, ".usdz"sv, ".abc"sv, ".ply"sv, ".drc"sv}},
#else
    /* FT_MODEL */
    {L("Supported files"), {".3mf"sv, ".stl"sv, ".oltp"sv, ".stp"sv, ".step"sv, ".svg"sv, ".amf"sv, ".obj"sv, ".gltf"sv, ".glb"sv, ".fbx"sv, ".drc"sv}},
#endif
    /* FT_ZIP */     { L("ZIP files"),       { ".zip"sv } },
    /* FT_PROJECT */ { L("Project files"),   { ".3mf"sv} },
    /* FT_GALLERY */ { L("Known files"),     { ".stl"sv, ".obj"sv } },

    /* FT_INI */     { L("INI files"),       { ".ini"sv } },
    /* FT_SVG */     { L("SVG files"),       { ".svg"sv } },
    /* FT_TEX */     { L("Texture"),         { ".png"sv, ".svg"sv } },
    /* FT_SL1 */     { L("Masked SLA files"), { ".sl1"sv, ".sl1s"sv } },
    /* FT_DRC */     { L("Draco files"),     { ".drc"sv } },
};

// This function produces a Win32 file dialog file template mask to be consumed by wxWidgets on all platforms.
// The function accepts a custom extension parameter. If the parameter is provided, the custom extension
// will be added as a fist to the list. This is important for a "file save" dialog on OSX, which strips
// an extension from the provided initial file name and substitutes it with the default extension (the first one in the template).
wxString file_wildcards(FileType file_type, const std::string &custom_extension)
{
    const FileWildcards& data = file_wildcards_by_type[file_type];
    std::string title;
    std::string mask;
    std::string custom_ext_lower;

    if (! custom_extension.empty()) {
        // Generate an extension into the title mask and into the list of extensions.
        custom_ext_lower = boost::to_lower_copy(custom_extension);
        const std::string custom_ext_upper = boost::to_upper_copy(custom_extension);
        if (custom_ext_lower == custom_extension) {
            // Add a lower case version.
            title = std::string("*") + custom_ext_lower;
            mask = title;
            // Add an upper case version.
            mask  += ";*";
            mask  += custom_ext_upper;
        } else if (custom_ext_upper == custom_extension) {
            // Add an upper case version.
            title = std::string("*") + custom_ext_upper;
            mask = title;
            // Add a lower case version.
            mask += ";*";
            mask += custom_ext_lower;
        } else {
            // Add the mixed case version only.
            title = std::string("*") + custom_extension;
            mask = title;
        }
    }

    for (const std::string_view &ext : data.file_extensions)
        // Only add an extension if it was not added first as the custom extension.
        if (ext != custom_ext_lower) {
            if (title.empty()) {
                title = "*";
                title += ext;
                mask  = title;
            } else {
                title += ", *";
                title += ext;
                mask  += ";*";
                mask  += ext;
            }
            mask += ";*";
            mask += boost::to_upper_copy(std::string(ext));
        }
    const wxString translated_title = Slic3r::GUI::I18N::translate(data.title_id);
    return GUI::format_wxstr("%s (%s)|%s", translated_title, title, mask);
}

static std::string libslic3r_translate_callback(const char *s) { return wxGetTranslation(wxString(s, wxConvUTF8)).utf8_str().data(); }

#ifdef WIN32
static GUID GUID_DEVINTERFACE_HID = { 0x4D1E55B2, 0xF16F, 0x11CF, { 0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };

static void register_win32_device_notification_event()
{
    wxWindow::MSWRegisterMessageHandler(WM_DEVICECHANGE, [](wxWindow *win, WXUINT /* nMsg */, WXWPARAM wParam, WXLPARAM lParam) {
        // Some messages are sent to top level windows by default, some messages are sent to only registered windows, and we explictely register on MainFrame only.
        auto main_frame = dynamic_cast<MainFrame*>(win);
        auto plater = (main_frame == nullptr) ? nullptr : main_frame->plater();
        if (plater == nullptr)
            // Maybe some other top level window like a dialog or maybe a pop-up menu?
            return true;
		PDEV_BROADCAST_HDR lpdb = (PDEV_BROADCAST_HDR)lParam;
        switch (wParam) {
        case DBT_DEVICEARRIVAL:
			if (lpdb->dbch_devicetype == DBT_DEVTYP_VOLUME)
		        plater->GetEventHandler()->AddPendingEvent(VolumeAttachedEvent(EVT_VOLUME_ATTACHED));
			else if (lpdb->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE) {
				PDEV_BROADCAST_DEVICEINTERFACE lpdbi = (PDEV_BROADCAST_DEVICEINTERFACE)lpdb;
//				if (lpdbi->dbcc_classguid == GUID_DEVINTERFACE_VOLUME) {
//					printf("DBT_DEVICEARRIVAL %d - Media has arrived: %ws\n", msg_count, lpdbi->dbcc_name);
				if (lpdbi->dbcc_classguid == GUID_DEVINTERFACE_HID)
			        plater->GetEventHandler()->AddPendingEvent(HIDDeviceAttachedEvent(EVT_HID_DEVICE_ATTACHED, boost::nowide::narrow(lpdbi->dbcc_name)));
			}
            break;
		case DBT_DEVICEREMOVECOMPLETE:
			if (lpdb->dbch_devicetype == DBT_DEVTYP_VOLUME)
                plater->GetEventHandler()->AddPendingEvent(VolumeDetachedEvent(EVT_VOLUME_DETACHED));
			else if (lpdb->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE) {
				PDEV_BROADCAST_DEVICEINTERFACE lpdbi = (PDEV_BROADCAST_DEVICEINTERFACE)lpdb;
//				if (lpdbi->dbcc_classguid == GUID_DEVINTERFACE_VOLUME)
//					printf("DBT_DEVICEARRIVAL %d - Media was removed: %ws\n", msg_count, lpdbi->dbcc_name);
				if (lpdbi->dbcc_classguid == GUID_DEVINTERFACE_HID)
        			plater->GetEventHandler()->AddPendingEvent(HIDDeviceDetachedEvent(EVT_HID_DEVICE_DETACHED, boost::nowide::narrow(lpdbi->dbcc_name)));
			}
			break;
        default:
            break;
        }
        return true;
    });

    wxWindow::MSWRegisterMessageHandler(MainFrame::WM_USER_MEDIACHANGED, [](wxWindow *win, WXUINT /* nMsg */, WXWPARAM wParam, WXLPARAM lParam) {
        // Some messages are sent to top level windows by default, some messages are sent to only registered windows, and we explictely register on MainFrame only.
        auto main_frame = dynamic_cast<MainFrame*>(win);
        auto plater = (main_frame == nullptr) ? nullptr : main_frame->plater();
        if (plater == nullptr)
            // Maybe some other top level window like a dialog or maybe a pop-up menu?
            return true;
        wchar_t sPath[MAX_PATH];
        if (lParam == SHCNE_MEDIAINSERTED || lParam == SHCNE_MEDIAREMOVED) {
            struct _ITEMIDLIST* pidl = *reinterpret_cast<struct _ITEMIDLIST**>(wParam);
            if (! SHGetPathFromIDList(pidl, sPath)) {
                BOOST_LOG_TRIVIAL(error) << "MediaInserted: SHGetPathFromIDList failed";
                return false;
            }
        }
        switch (lParam) {
        case SHCNE_MEDIAINSERTED:
        {
            //printf("SHCNE_MEDIAINSERTED %S\n", sPath);
            plater->GetEventHandler()->AddPendingEvent(VolumeAttachedEvent(EVT_VOLUME_ATTACHED));
            break;
        }
        case SHCNE_MEDIAREMOVED:
        {
            //printf("SHCNE_MEDIAREMOVED %S\n", sPath);
            plater->GetEventHandler()->AddPendingEvent(VolumeDetachedEvent(EVT_VOLUME_DETACHED));
            break;
        }
	    default:
//          printf("Unknown\n");
            break;
	    }
        return true;
    });

    wxWindow::MSWRegisterMessageHandler(WM_INPUT, [](wxWindow *win, WXUINT /* nMsg */, WXWPARAM wParam, WXLPARAM lParam) {
        auto main_frame = dynamic_cast<MainFrame*>(Slic3r::GUI::find_toplevel_parent(win));
        auto plater = (main_frame == nullptr) ? nullptr : main_frame->plater();
//        if (wParam == RIM_INPUTSINK && plater != nullptr && main_frame->IsActive()) {
        if (wParam == RIM_INPUT && plater != nullptr && main_frame->IsActive()) {
        RAWINPUT raw;
			UINT rawSize = sizeof(RAWINPUT);
			::GetRawInputData((HRAWINPUT)lParam, RID_INPUT, &raw, &rawSize, sizeof(RAWINPUTHEADER));
			if (raw.header.dwType == RIM_TYPEHID && plater->get_mouse3d_controller().handle_raw_input_win32(raw.data.hid.bRawData, raw.data.hid.dwSizeHid))
				return true;
		}
        return false;
    });

	wxWindow::MSWRegisterMessageHandler(WM_COPYDATA, [](wxWindow* win, WXUINT /* nMsg */, WXWPARAM wParam, WXLPARAM lParam) {
		COPYDATASTRUCT* copy_data_structure = { 0 };
		copy_data_structure = (COPYDATASTRUCT*)lParam;
		if (copy_data_structure->dwData == 1) {
			LPCWSTR arguments = (LPCWSTR)copy_data_structure->lpData;
			Slic3r::GUI::wxGetApp().other_instance_message_handler()->handle_message(boost::nowide::narrow(arguments));
		}
		return true;
		});
}
#endif // WIN32

static void generic_exception_handle()
{
    // Note: Some wxWidgets APIs use wxLogError() to report errors, eg. wxImage
    // - see https://docs.wxwidgets.org/3.1/classwx_image.html#aa249e657259fe6518d68a5208b9043d0
    //
    // wxLogError typically goes around exception handling and display an error dialog some time
    // after an error is logged even if exception handling and OnExceptionInMainLoop() take place.
    // This is why we use wxLogError() here as well instead of a custom dialog, because it accumulates
    // errors if multiple have been collected and displays just one error message for all of them.
    // Otherwise we would get multiple error messages for one missing png, for example.
    //
    // If a custom error message window (or some other solution) were to be used, it would be necessary
    // to turn off wxLogError() usage in wx APIs, most notably in wxImage
    // - see https://docs.wxwidgets.org/trunk/classwx_image.html#aa32e5d3507cc0f8c3330135bc0befc6a
/*#ifdef WIN32
    //LPEXCEPTION_POINTERS exception_pointers = nullptr;
    __try {
        throw;
    }
    __except (CBaseException::UnhandledExceptionFilter2(GetExceptionInformation()), EXCEPTION_EXECUTE_HANDLER) {
    //__except (exception_pointers = GetExceptionInformation(), EXCEPTION_EXECUTE_HANDLER) {
    //    if (exception_pointers) {
    //        CBaseException::UnhandledExceptionFilter(exception_pointers);
    //    }
    //    else
            throw;
    }
#else*/
    try {
        throw;
    } catch (const std::bad_alloc& ex) {
        // bad_alloc in main thread is most likely fatal. Report immediately to the user (wxLogError would be delayed)
        // and terminate the app so it is at least certain to happen now.
        BOOST_LOG_TRIVIAL(error) << boost::format("std::bad_alloc exception: %1%") % ex.what();
        flush_logs();
        wxString errmsg = wxString::Format(_L("OrcaSlicer will terminate because of running out of memory. "
                                              "It may be a bug. It will be appreciated if you report the issue to our team."));
        wxMessageBox(errmsg + "\n\n" + wxString(ex.what()), _L("Fatal error"), wxOK | wxICON_ERROR);

        std::terminate();
        //throw;
     } catch (const boost::io::bad_format_string& ex) {
     	BOOST_LOG_TRIVIAL(error) << boost::format("Uncaught exception: %1%") % ex.what();
        	flush_logs();
        wxString errmsg = _L("OrcaSlicer will terminate because of a localization error. "
                             "It will be appreciated if you report the specific scenario this issue happened.");
        wxMessageBox(errmsg + "\n\n" + wxString(ex.what()), _L("Critical error"), wxOK | wxICON_ERROR);
        std::terminate();
        //throw;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << boost::format("Uncaught exception: %1%") % ex.what();
        flush_logs();
        wxLogError(format_wxstr(_L("OrcaSlicer got an unhandled exception: %1%"), ex.what()));
        throw;
    }
//#endif
}

void GUI_App::toggle_show_gcode_window()
{
    m_show_gcode_window = !m_show_gcode_window;
    app_config->set_bool("show_gcode_window", m_show_gcode_window);
}

std::vector<std::string> GUI_App::split_str(std::string src, std::string separator)
{
    std::string::size_type pos;
    std::vector<std::string> result;
    src += separator;
    int size = src.size();

    for (int i = 0; i < size; i++)
    {
        pos = src.find(separator, i);
        if (pos < size)
        {
            std::string s = src.substr(i, pos - i);
            result.push_back(s);
            i = pos + separator.size() - 1;
        }
    }
    return result;
}

void GUI_App::post_init()
{
    assert(initialized());
    if (! this->initialized())
        throw Slic3r::RuntimeError("Calling post_init() while not yet initialized");

#if wxUSE_WEBVIEW_EDGE
    // Ensure the Microsoft WebView2 runtime is installed before any WebView is
    // created. The setup wizard and several dialogs render entirely through
    // WebView2; without the runtime they come up blank. This runs here (not in the
    // constructor) so that wxWidgets is fully initialized and the event loop is
    // running, and so it precedes the first WebView creation (the setup wizard).
    init_webview_runtime();
#endif

    m_open_method = "double_click";
    bool switch_to_3d = false;

    if (!this->init_params->input_files.empty()) {

        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", init with input files, size %1%, input_gcode %2%")
            %this->init_params->input_files.size() %this->init_params->input_gcode;

        switch_to_3d = true;

        const auto first_url = this->init_params->input_files.front();
        if (this->init_params->input_files.size() == 1 && is_supported_open_protocol(first_url)) {
            start_download(first_url);
            m_open_method = "url";
        } else {
            if (this->init_params->input_gcode) {
                mainframe->select_tab(TAB_ID_PREPARE);
                plater_->select_view_3D("3D");
                this->plater()->load_gcode(from_u8(this->init_params->input_files.front()));
                m_open_method = "gcode";
            } else {
                mainframe->select_tab(TAB_ID_PREPARE);
                plater_->select_view_3D("3D");
                wxArrayString input_files;
                for (auto& file : this->init_params->input_files) {
                    input_files.push_back(wxString::FromUTF8(file));
                }
                this->plater()->set_project_filename(_L("Untitled"));
                this->plater()->load_files(input_files);
                try {
                    if (!input_files.empty()) {
                        std::string           file_path = input_files.front().ToStdString();
                        std::filesystem::path path(file_path);
                        m_open_method = "file_" + path.extension().string();
                    }
                } catch (...) {
                    BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ", file path exception!";
                    m_open_method = "file";
                }
            }
        }
    }

//#if BBL_HAS_FIRST_PAGE
    bool slow_bootup = false;
    if (app_config->get("slow_bootup") == "true") {
        slow_bootup = true;
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", slow bootup, won't render gl here.";
    }
    // Starting on Home, the GL resources load at idle so Home paints first and Prepare is never
    // shown.
    const bool gl_at_idle = !starts_on_prepare() && is_editor();
    if (!switch_to_3d && gl_at_idle) {
        plater_->select_view_3D("3D");
    } else if (!switch_to_3d) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", begin load_gl_resources";
#ifndef __linux__
        mainframe->Freeze();
#endif
        plater_->canvas3D()->enable_render(false);
        mainframe->select_prepare_for_gl_init();
        plater_->select_view_3D("3D");
        //BBS init the opengl resource here
        if (!plater_->canvas3D()->get_wxglcanvas()->IsShownOnScreen() ||
            !plater_->canvas3D()->make_current_for_postinit()) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": glcontext not ready, postpone init";
            plater_->canvas3D()->enable_render(true);
            plater_->canvas3D()->set_as_dirty();
#ifdef __linux__
            // Wayland/EGL may not have committed the GL surface yet; ask the
            // idle loop to retry post_init when the canvas is actually mapped.
            // Without this, GL function pointers stay null and the first
            // Preview focus crashes in Camera::apply_viewport.
            m_post_initialized = false;
            return;
#endif
        } else {
            Size canvas_size = plater_->canvas3D()->get_canvas_size();
            wxGetApp().imgui()->set_display_size(static_cast<float>(canvas_size.get_width()), static_cast<float>(canvas_size.get_height()));
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", start to init opengl";
            wxGetApp().init_opengl();

            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", finished init opengl";
            plater_->canvas3D()->init();

            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", finished init canvas3D";
            wxGetApp().imgui()->new_frame();

            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", finished init imgui frame";
            plater_->canvas3D()->enable_render(true);

            if (!slow_bootup) {
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", start to render a first frame for test";
                plater_->canvas3D()->render(false);
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", finished rendering a first frame for test";
            }
        }
        if (starts_on_prepare())
            mainframe->select_tab(TAB_ID_PREPARE);
#ifndef __linux__
        mainframe->Thaw();
#endif
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", end load_gl_resources";
    }

    plater_->trigger_restore_project(1);
    //#endif
    mainframe->prebuild_pages_when_idle();

    //BBS: remove GCodeViewer as seperate APP logic
    /*if (this->init_params->start_as_gcodeviewer) {
        if (! this->init_params->input_files.empty())
            this->plater()->load_gcode(wxString::FromUTF8(this->init_params->input_files[0].c_str()));
    }
    else
    {
        if (! this->init_params->preset_substitutions.empty())
            show_substitutions_info(this->init_params->preset_substitutions);

#if 0
        // Load the cummulative config over the currently active profiles.
        //FIXME if multiple configs are loaded, only the last one will have an effect.
        // We need to decide what to do about loading of separate presets (just print preset, just filament preset etc).
        // As of now only the full configs are supported here.
        if (!m_print_config.empty())
            this->gui->mainframe->load_config(m_print_config);
#endif
        if (! this->init_params->load_configs.empty())
            // Load the last config to give it a name at the UI. The name of the preset may be later
            // changed by loading an AMF or 3MF.
            //FIXME this is not strictly correct, as one may pass a print/filament/printer profile here instead of a full config.
            this->mainframe->load_config_file(this->init_params->load_configs.back());
        // If loading a 3MF file, the config is loaded from the last one.
        if (!this->init_params->input_files.empty()) {
            const std::vector<size_t> res = this->plater()->load_files(this->init_params->input_files);
            if (!res.empty() && this->init_params->input_files.size() == 1) {
                // Update application titlebar when opening a project file
                const std::string& filename = this->init_params->input_files.front();
                //BBS: remove amf logic as project
                if (boost::algorithm::iends_with(filename, ".3mf"))
                    this->plater()->set_project_filename(filename);
            }
        }
        if (! this->init_params->extra_config.empty())
            this->mainframe->load_config(this->init_params->extra_config);
    }*/

    // BBS: to be checked
#if 1
    // show "Did you know" notification
    if (app_config->get("show_hints") == "true" && !is_gcode_viewer()) {
        plater_->get_notification_manager()->push_hint_notification(false);
    }
#endif

    hms_query = new HMSQuery();

    m_show_gcode_window = app_config->get_bool("show_gcode_window");
    if (m_networking_need_update) {
        show_network_plugin_download_dialog(false);
    }

    // Start preset sync after project opened, otherwise we could have preset change during project opening which could cause crash 
    if (app_config->get("sync_user_preset") == "true") {
        // BBS loading user preset
        // Always async, not such startup step
        // BOOST_LOG_TRIVIAL(info) << "Loading user presets...";
        // scrn->SetText(_L("Loading user presets..."));
        if (m_agent) {
            start_sync_user_preset();
        }
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " sync_user_preset: true";
    } else {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " sync_user_preset: false";
    }

    // Restore a backup and consume this install's installed record before anything else: the
    // G-code viewer never runs the block below, so it would otherwise never finish an
    // interrupted install.
    CallAfter([this] {
        this->finish_pending_update();

        // An automatic update shows no dialog when it fails; the helper leaves a message here.
        // The notification is translated, the helper's English detail goes to the log.
        std::string failure;
        if (this->plater_ != nullptr && read_update_failure(failure)) {
            BOOST_LOG_TRIVIAL(warning) << "The background update failed: " << failure;
            this->plater_->get_notification_manager()->push_notification(
                NotificationType::CustomNotification, NotificationManager::NotificationLevel::WarningNotificationLevel,
                _u8L("The update could not be downloaded."));
            remove_update_failure();
        }
    });

    // The extra CallAfter() is needed because of Mac, where this is the only way
    // to popup a modal dialog on start without screwing combo boxes.
    // This is ugly but I honestly found no better way to do it.
    // Neither wxShowEvent nor wxWindowCreateEvent work reliably.
    if (this->preset_updater) { // G-Code Viewer does not initialize preset_updater.
        CallAfter([this] {
            bool cw_showed = this->config_wizard_startup();

            if (!app_config->get_stealth_mode()) {
                std::string http_url = get_http_url(app_config->get_country_code());
                std::string language = GUI::into_u8(current_language_code());
                std::string network_ver = Slic3r::NetworkAgent::get_version();
                bool        sys_preset  = app_config->get("sync_system_preset") == "true";
                this->preset_updater->sync(http_url, language, network_ver, sys_preset ? preset_bundle : nullptr);

                // The check starts a background download of the new build, so it stays offline
                // in stealth mode with the rest. Help > Check for Updates still works.
                this->check_new_version_sf();
            }
            if (!cw_showed)
                this->check_legacy_user_filament_presets(false);
            const auto cloud_provider = get_printer_cloud_provider();
            if (is_user_login(cloud_provider) && !app_config->get_stealth_mode()) {
              // this->check_privacy_version(0);
              request_user_handle(0, cloud_provider);
            }
        });
    }

    // Orca: notify users upgrading from a pre-2.4.0 version that profile syncing
    // moved from Bambu Cloud to Orca Cloud.
    if (is_editor() && m_last_config_version && m_last_config_version->valid()
        && *m_last_config_version < Semver(2, 4, 0)) {
        CallAfter([] {
            const wxString wiki_url = "https://www.orcaslicer.com/wiki/user_profiles/user_profiles.html#profiles-missing-after-updating-from-bambu-cloud";
            MessageDialog dlg(nullptr,
                _L("Since version 2.4.0, OrcaSlicer syncs user profiles through Orca Cloud instead of Bambu Cloud.\n\n"
                   "To migrate your existing profiles, log in to Orca Cloud and they will be transferred automatically. "
                   "To learn more about how OrcaSlicer stores and syncs your profiles, or to migrate your presets manually, check out our wiki.\n\n"
                   "If you did not use Bambu Cloud to sync profiles, this change does not affect you and you can safely ignore this message."),
                _L("Profile syncing change"),
                wxOK,
                "",
                _L("Learn more"),
                [wiki_url](const wxString &) { wxLaunchDefaultBrowser(wiki_url); });
            // Hack: the "Learn more" link renders the message in a wxHtmlWindow whose
            // height is underestimated for multi-paragraph text, leaving a scrollbar.
            // The html sits in a proportion-1 sizer chain, so grow the dialog (never
            // shrink it below its content width) to give the text enough room.
            const wxSize sz = dlg.GetSize();
            dlg.SetSize(std::max(sz.x, dlg.FromDIP(280)), std::max(sz.y, dlg.FromDIP(200)));
            dlg.CenterOnParent();
            dlg.ShowModal();
        });
    }

    if(!m_networking_need_update && m_agent) {
        m_agent->set_on_discovery_fn(
            [this](const std::string& agent_id, std::string json_str) {
                // connect_type in this payload is the only source of dev_connection_type, which
                // is in turn the sole input to every LAN-vs-cloud routing decision in the app.
                PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("discovery", "ssdp", nlohmann::json::parse(json_str, nullptr, false)));
                if (!is_closing() && m_device_manager)
                    m_device_manager->on_machine_alive(std::move(json_str), agent_id);
            }
        );
        m_agent->set_on_http_error_fn([this](CloudEvent event, unsigned int status, std::string body) {
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
                "cloud", "http_error",
                {{"provider", event.provider}, {"status", status}, {"body", PrinterCommLogger::body_for_log(body, 8192)}}));
            this->handle_http_error(status, body, event.provider);
        });
        refresh_discovery_agents();
    }

    //update the plugin tips
    CallAfter([this] {
            mainframe->refresh_plugin_tips();
        });

    // remove old log files over LOG_FILES_MAX_NUM
    std::string log_addr = data_dir();
    if (!log_addr.empty()) {
        auto log_folder = boost::filesystem::path(log_addr) / "log";
        boost::system::error_code log_folder_ec;
        if (boost::filesystem::is_directory(log_folder, log_folder_ec)) {
           std::vector<std::pair<time_t, std::string>> files_vec;
           // An empty range when the folder cannot be listed.
           for (auto& it : boost::filesystem::directory_iterator(log_folder, log_folder_ec)) {
               auto temp_path = it.path();
               try {
                   if (it.status().type() == boost::filesystem::regular_file) {
                       std::time_t lw_t = boost::filesystem::last_write_time(temp_path) ;
                       files_vec.push_back({ lw_t, temp_path.filename().string() });
                   }
               } catch (const std::exception &) {
               }
           }
           std::sort(files_vec.begin(), files_vec.end(), [](
               std::pair<time_t, std::string> &a, std::pair<time_t, std::string> &b) {
               return a.first > b.first;
           });

           while (files_vec.size() > LOG_FILES_MAX_NUM) {
               auto full_path = log_folder / boost::filesystem::path(files_vec[files_vec.size() - 1].second);
               BOOST_LOG_TRIVIAL(info) << "delete log file over " << LOG_FILES_MAX_NUM << ", filename: "<< files_vec[files_vec.size() - 1].second;
               try {
                   boost::filesystem::remove(full_path);
               }
               catch (const std::exception& ex) {
                   BOOST_LOG_TRIVIAL(error) << "failed to delete log file: "<< files_vec[files_vec.size() - 1].second << ". Error: " << ex.what();
               }
               files_vec.pop_back();
           }
        }
    }
    if (m_startup_cloud_report)
        std::exchange(m_startup_cloud_report, nullptr)();

    if (m_automation)
        m_automation->mark_ready();

    BOOST_LOG_TRIVIAL(info) << "finished post_init";
//BBS: remove the single instance currently
#ifdef _WIN32
    // Sets window property to mainframe so other instances can indentify it.
    OtherInstanceMessageHandler::init_windows_properties(mainframe, m_instance_hash_int);
#endif //WIN32
}

wxDEFINE_EVENT(EVT_SHOW_NO_NEW_VERSION, wxCommandEvent);
wxDEFINE_EVENT(EVT_SHOW_DIALOG, wxCommandEvent);
wxDEFINE_EVENT(EVT_CONNECT_LAN_MODE_PRINT, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPDATE_PRESET_BUNDLE, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPDATE_BUNDLE_COMPLETE, wxCommandEvent);

IMPLEMENT_APP(GUI_App)

//BBS: remove GCodeViewer as seperate APP logic
//GUI_App::GUI_App(EAppMode mode)
GUI_App::GUI_App()
    : wxApp()
    //, m_app_mode(mode)
    , m_app_mode(EAppMode::Editor)
    , m_em_unit(10)
    , m_opengl_mgr(std::make_unique<OpenGLManager>())
    , m_imgui(new ImGuiWrapper())
	, m_removable_drive_manager(std::make_unique<RemovableDriveManager>())
    , m_downloader(std::make_unique<Downloader>())
	, m_other_instance_message_handler(std::make_unique<OtherInstanceMessageHandler>())
    , m_http_server(std::make_unique<HttpServer>())
    , m_action_registry(std::make_unique<ActionRegistry>())
{
	//app config initializes early becasuse it is used in instance checking in OrcaSlicer.cpp
    this->init_app_config();
    m_shortcuts = std::make_unique<ShortcutRegistry>();
    m_shortcuts->load(*app_config);
    this->init_download_path();
    // Note: the WebView2 runtime check (init_webview_runtime) used to run here, but
    // the constructor executes before wxWidgets is fully initialized and before the
    // event loop starts, so its modal prompt/installer could silently fail to appear.
    // It now runs in post_init(), before the first WebView (the setup wizard) is created.

    reset_to_active();
}

GLShaderProgram* GUI_App::get_shader(const std::string& shader_name) { return m_opengl_mgr->get_shader(shader_name); }
GLShaderProgram* GUI_App::get_current_shader() { return m_opengl_mgr->get_current_shader(); }

bool GUI_App::is_gl_version_greater_or_equal_to(unsigned int major, unsigned int minor) const { return m_opengl_mgr->get_gl_info().is_version_greater_or_equal_to(major, minor); }
bool GUI_App::is_glsl_version_greater_or_equal_to(unsigned int major, unsigned int minor) const { return m_opengl_mgr->get_gl_info().is_glsl_version_greater_or_equal_to(major, minor); }

namespace {
constexpr int MEDIA_SUSPEND_TIMEOUT_MS         = 3000;
constexpr int NATIVE_LEASE_RELEASE_TIMEOUT_MS  = 3000;

// MonitorPanel::if_built() only reports an already constructed panel; it never builds one.
// LazyInstance clears the pointer when the old mainframe destroys its pages, so this is safe
// across GUI recreation and after the frame is gone (then it is simply null).
bool suspend_monitor_media(std::chrono::steady_clock::time_point deadline)
{
    MonitorPanel* monitor = MonitorPanel::if_built();
    return !monitor || monitor->SuspendMediaForReload(deadline);
}

void resume_monitor_media()
{
    if (MonitorPanel* monitor = MonitorPanel::if_built())
        monitor->ResumeMediaAfterReload();
}

// Terminal shutdown drain. close_and_wait permanently closes admission and only returns
// true once active native sessions have drained and Deinit has run. On failure the agent
// and plug-in must stay loaded; the exit watchdog/OS handles a genuinely stuck session.
bool drain_native_sessions_for_shutdown(const char* where)
{
    const auto native_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(NATIVE_LEASE_RELEASE_TIMEOUT_MS);
    if (StaticBambuLib::close_and_wait(native_deadline))
        return true;
    BOOST_LOG_TRIVIAL(error) << where << ": native Bambu sessions still active; leaving network agent and plug-in loaded";
    return false;
}
} // namespace

void GUI_App::shutdown()
{
    BOOST_LOG_TRIVIAL(info) << "GUI_App::shutdown enter";

	if (m_removable_drive_manager) {
		removable_drive_manager()->shutdown();
	}

    // destroy login dialog
    if (login_dlg != nullptr) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": destroy login dialog");
        delete login_dlg;
        login_dlg = nullptr;
    }

    // On GUI recreation the agent and plugin stay loaded, so the old frame's panels stop
    // their own media while they are destroyed; only the real shutdown drains native leases.
    if (m_is_recreating_gui) return;

    {
        const auto media_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(MEDIA_SUSPEND_TIMEOUT_MS);
        if (!suspend_monitor_media(media_deadline))
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": media did not stop before shutdown";
    }
    const bool native_drained = drain_native_sessions_for_shutdown("GUI_App::shutdown");

    if (m_idle_memory_trim_timer) {
        m_idle_memory_trim_timer->Stop();
        delete m_idle_memory_trim_timer;
        m_idle_memory_trim_timer = nullptr;
    }
    stop_http_server();
    set_closing(true);
    Slic3r::PluginManager::instance().set_shutting_down();

    if (native_drained) {
        if (m_agent) {
            m_agent->set_printer_agent(nullptr);
            m_agent->stop_all_discovery(BBL_PRINTER_AGENT_ID);
        }
        NetworkAgentFactory::clear_printer_agent_cache();
    }

    BOOST_LOG_TRIVIAL(info) << "GUI_App::shutdown exit";
}

void GUI_App::start_exit_watchdog()
{
    // Last resort for code that never returns while the app closes (plugins, vendor libraries,
    // network calls). The app config is saved on idle and again in MainFrame::shutdown, so ending
    // the process loses little; static destructors and atexit handlers are skipped too, as they may
    // be what is stuck.
    constexpr auto grace = std::chrono::seconds(30);
    try {
        // Made now: by the time the watchdog fires, static destruction may be under way. The logger
        // holds its own reference, which keeps boost::log's core and sinks alive.
        boost::log::sources::severity_logger_mt<boost::log::trivial::severity_level> logger;
        std::thread([grace, logger]() mutable {
            std::this_thread::sleep_for(grace);
            try {
                BOOST_LOG_SEV(logger, boost::log::trivial::error)
                    << "OrcaSlicer did not finish closing within " << grace.count() << " s; ending the process";
            } catch (...) {
                // A failing log sink must not stop the exit.
            }
            std::_Exit(EXIT_FAILURE);
        }).detach();
    } catch (const std::system_error& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Could not start the exit watchdog: " << ex.what();
    }
}


std::string GUI_App::get_http_url(std::string country_code, std::string path)
{
    std::string url;
    if (country_code == "US") {
        url = "https://api.bambulab.com/";
    }
    else if (country_code == "CN") {
        url = "https://api.bambulab.cn/";
    }
    else if (country_code == "ENV_CN_DEV") {
        url = "https://api-dev.bambu-lab.com/";
    }
    else if (country_code == "ENV_CN_QA") {
        url = "https://api-qa.bambu-lab.com/";
    }
    else if (country_code == "ENV_CN_PRE") {
        url = "https://api-pre.bambu-lab.com/";
    }
    else {
        url = "https://api.bambulab.com/";
    }

    url += path.empty() ? "v1/iot-service/api/slicer/resource" : path;
    return url;
}

std::string GUI_App::get_model_http_url(std::string country_code)
{
    std::string url;
    if (country_code == "US") {
        url = "https://makerworld.com/";
    }
    else if (country_code == "CN") {
        url = "https://makerworld.com/";
    }
    else if (country_code == "ENV_CN_DEV") {
        url = "https://makerhub-dev.bambu-lab.com/";
    }
    else if (country_code == "ENV_CN_QA") {
        url = "https://makerhub-qa.bambu-lab.com/";
    }
    else if (country_code == "ENV_CN_PRE") {
        url = "https://makerhub-pre.bambu-lab.com/";
    }
    else {
        url = "https://makerworld.com/";
    }

    return url;
}


std::string GUI_App::get_plugin_url(std::string name, std::string country_code)
{
    std::string url = get_http_url(country_code);

    std::string curr_version;
    if (use_legacy_network_plugin()) {
        curr_version = BAMBU_NETWORK_AGENT_VERSION_LEGACY;
    } else if (name == "plugins" && app_config) {
        std::string user_version = app_config->get_network_plugin_version();
        curr_version = user_version.empty() ? get_latest_network_version() : user_version;
    } else {
        curr_version = get_latest_network_version();
    }

    // The cloud endpoint is series-keyed and serves the series' newest build: AA.BB.CC.00.
    // Build it from the series so an 8-char series string (02.08.01) works too.
    std::string using_version = use_legacy_network_plugin()
        ? curr_version.substr(0, 9) + "00"
        : network_plugin_series(curr_version) + ".00";
    if (name == "cameratools")
        using_version = curr_version.substr(0, 6) + "00.00";
    url += (boost::format("?slicer/%1%/cloud=%2%") % name % using_version).str();
    return url;
}

static std::string decode(std::string const& extra, std::string const& path = {}) {
    char const* p = extra.data();
    char const* e = p + extra.length();
    while (p + 4 < e) {
        boost::uint16_t len = ((boost::uint16_t)p[2]) | ((boost::uint16_t)p[3] << 8);
        if (p[0] == '\x75' && p[1] == '\x70' && len >= 5 && p + 4 + len < e && p[4] == '\x01') {
            return std::string(p + 9, p + 4 + len);
        }
        else {
            p += 4 + len;
        }
    }
    return Slic3r::decode_path(path.c_str());
}

int GUI_App::download_plugin(std::string name, std::string package_name, InstallProgressFn pro_fn, WasCancelledFn cancel_fn)
{
    int result = 0;
    json j;
    std::string err_msg;

    // get country_code
    AppConfig* app_config = wxGetApp().app_config;
    if (!app_config) {
        j["result"] = "failed";
        j["error_msg"] = "app_config is nullptr";
        return -1;
    }

    BOOST_LOG_TRIVIAL(info) << "[download_plugin]: enter";
    m_networking_cancel_update = false;
    // get temp path
    fs::path target_file_path = (fs::temp_directory_path() / package_name);
    fs::path tmp_path = target_file_path;
    tmp_path += format(".%1%%2%", get_current_pid(), ".tmp");

    // Determine OS type for plugin download (must be set per-request since global
    // extra headers are no longer initialised on this branch).
#if defined(__WINDOWS__)
    std::string os_type = (is_running_on_arm64() && !use_legacy_network_plugin()) ? "windows_arm" : "windows";
#elif defined(__APPLE__)
    std::string os_type = "macos";
#elif defined(__linux__)
    std::string os_type = "linux";
#else
    std::string os_type = "windows";
#endif

    // get_url
    std::string  url = get_plugin_url(name, app_config->get_country_code());
    std::string download_url;
    Slic3r::Http http_url = Slic3r::Http::get(url);
    BOOST_LOG_TRIVIAL(info) << "[download_plugin]: check the plugin from " << url;
    http_url.timeout_connect(TIMEOUT_CONNECT)
        .timeout_max(TIMEOUT_RESPONSE)
        .header("X-BBL-OS-Type", os_type)
        .on_complete(
        [&download_url](std::string body, unsigned status) {
            try {
                json j = json::parse(body);
                std::string message = j["message"].get<std::string>();

                if (message == "success") {
                    json resource = j.at("resources");
                    if (resource.is_array()) {
                        for (auto iter = resource.begin(); iter != resource.end(); iter++) {
                            Semver version;
                            std::string version_str;
                            std::string url;
                            std::string type;
                            std::string vendor;
                            std::string description;
                            for (auto sub_iter = iter.value().begin(); sub_iter != iter.value().end(); sub_iter++) {
                                if (boost::iequals(sub_iter.key(), "type")) {
                                    type = sub_iter.value();
                                    BOOST_LOG_TRIVIAL(info) << "[download_plugin]: get version of settings's type, " << sub_iter.value();
                                }
                                else if (boost::iequals(sub_iter.key(), "version")) {
                                    version_str = sub_iter.value();
                                    version = *(Semver::parse(version_str));
                                }
                                else if (boost::iequals(sub_iter.key(), "description")) {
                                    description = sub_iter.value();
                                }
                                else if (boost::iequals(sub_iter.key(), "url")) {
                                    url = sub_iter.value();
                                }
                            }
                            BOOST_LOG_TRIVIAL(info) << "[download_plugin 1]: get type " << type << ", version " << version.to_string() << ", url " << url;
                            download_url = url;
                        }
                    }
                }
                else {
                    BOOST_LOG_TRIVIAL(info) << "[download_plugin 1]: get version of plugin failed, body=" << body;
                }
            }
            catch (...) {
                BOOST_LOG_TRIVIAL(error) << "[download_plugin 1]: catch unknown exception";
                ;
            }
        }).on_error(
            [&result, &err_msg](std::string body, std::string error, unsigned int status) {
                BOOST_LOG_TRIVIAL(error) << "[download_plugin 1] on_error: " << error<<", body = " << body;
                err_msg += "[download_plugin 1] on_error: " + error + ", body = " + body;
                result = -1;
        }).perform_sync();

    bool cancel = false;
    if (result < 0) {
        j["result"] = "failed";
        j["error_msg"] = err_msg;
        if (pro_fn) pro_fn(InstallStatusDownloadFailed, 0, cancel);
        return result;
    }


    if (download_url.empty()) {
        BOOST_LOG_TRIVIAL(info) << "[download_plugin 1]: no available plugin found for this app version: " << SLIC3R_VERSION;
        if (pro_fn) pro_fn(InstallStatusDownloadFailed, 0, cancel);
        j["result"] = "failed";
        j["error_msg"] = "[download_plugin 1]: no available plugin found for this app version: " + std::string(SLIC3R_VERSION);
        return -1;
    }
    else if (pro_fn) {
        pro_fn(InstallStatusNormal, 5, cancel);
    }

    if (m_networking_cancel_update || cancel) {
        BOOST_LOG_TRIVIAL(info) << boost::format("[download_plugin 1]: %1%, cancelled by user") % __LINE__;
        j["result"] = "failed";
        j["error_msg"] = (boost::format("[download_plugin 1]: %1%, cancelled by user") % __LINE__).str();
        return -1;
    }
    BOOST_LOG_TRIVIAL(info) << "[download_plugin] get_url = " << download_url;

    // download
    Slic3r::Http http = Slic3r::Http::get(download_url);
    int reported_percent = 0;
    http.header("X-BBL-OS-Type", os_type)
        .on_progress(
        [this, &pro_fn, cancel_fn, &result, &reported_percent, &err_msg](Slic3r::Http::Progress progress, bool& cancel) {
            int percent = 0;
            if (progress.dltotal != 0)
                percent = progress.dlnow * 50 / progress.dltotal;
            bool was_cancel = false;
            if (pro_fn && ((percent - reported_percent) >= 10)) {
                pro_fn(InstallStatusNormal, percent, was_cancel);
                reported_percent = percent;
                BOOST_LOG_TRIVIAL(info) << "[download_plugin 2] progress: " << reported_percent;
            }
            cancel = m_networking_cancel_update || was_cancel;
            if (cancel_fn)
                if (cancel_fn())
                    cancel = true;

            if (cancel) {
                err_msg += "[download_plugin] cancel";
                result = -1;
            }
        })
        .on_complete([&pro_fn, tmp_path, target_file_path](std::string body, unsigned status) {
            BOOST_LOG_TRIVIAL(info) << "[download_plugin 2] completed";
            bool cancel = false;
            int percent = 0;
            fs::fstream file(tmp_path, std::ios::out | std::ios::binary | std::ios::trunc);
            file.write(body.c_str(), body.size());
            file.close();
            fs::rename(tmp_path, target_file_path);
            if (pro_fn) pro_fn(InstallStatusDownloadCompleted, 80, cancel);
            })
        .on_error([&pro_fn, &result, &err_msg](std::string body, std::string error, unsigned int status) {
            bool cancel = false;
            if (pro_fn) pro_fn(InstallStatusDownloadFailed, 0, cancel);
            BOOST_LOG_TRIVIAL(error) << "[download_plugin 2] on_error: " << error<<", body = " << body;
            err_msg += "[download_plugin 2] on_error: " + error + ", body = " + body;
            result = -1;
        });
    http.perform_sync();

    // No version adoption: the stored identity is the AA.BB.CC series, so install_plugin() names
    // the library after the configured series regardless of which build the series-keyed endpoint
    // served (02.08.01.53). The series config never diverges from the file name, so there is
    // nothing to adopt.
    j["result"] = result < 0 ? "failed" : "success";
    j["error_msg"] = err_msg;
    return result;
}

int GUI_App::install_plugin(std::string name, std::string package_name, InstallProgressFn pro_fn, WasCancelledFn cancel_fn)
{
    bool cancel = false;
    std::string target_file_path = (fs::temp_directory_path() / package_name).string();

    BOOST_LOG_TRIVIAL(info) << "[install_plugin] enter";
    // get plugin folder
    std::string data_dir_str = data_dir();
    boost::filesystem::path data_dir_path(data_dir_str);
    auto plugin_folder = data_dir_path / name;
    //auto plugin_folder = boost::filesystem::path(wxStandardPaths::Get().GetUserDataDir().ToUTF8().data()) / "plugins";
    auto backup_folder = plugin_folder/"backup";
    if (!boost::filesystem::exists(plugin_folder)) {
        BOOST_LOG_TRIVIAL(info) << "[install_plugin] will create directory "<<plugin_folder.string();
        boost::filesystem::create_directory(plugin_folder);
    }
    if (!boost::filesystem::exists(backup_folder)) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", will create directory %1%")%backup_folder.string();
        boost::filesystem::create_directory(backup_folder);
    }

    if (m_networking_cancel_update) {
        BOOST_LOG_TRIVIAL(info) << boost::format("[install_plugin]: %1%, cancelled by user")%__LINE__;
        return -1;
    }
    if (pro_fn) {
        pro_fn(InstallStatusNormal, 50, cancel);
    }
    // unzip
    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!open_zip_reader(&archive, target_file_path)) {
        BOOST_LOG_TRIVIAL(error) << boost::format("[install_plugin]: %1%, open zip file failed")%__LINE__;
        if (pro_fn) pro_fn(InstallStatusDownloadFailed, 0, cancel);
        return InstallStatusUnzipFailed;
    }

    boost::filesystem::path legacy_lib_path, legacy_lib_backup;
    bool had_existing_legacy = false;
    if (name == "plugins") {
#if defined(_MSC_VER) || defined(_WIN32)
        legacy_lib_path = plugin_folder / (std::string(BAMBU_NETWORK_LIBRARY) + ".dll");
#elif defined(__WXMAC__)
        legacy_lib_path = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + ".dylib");
#else
        legacy_lib_path = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + ".so");
#endif
        legacy_lib_backup = legacy_lib_path;
        legacy_lib_backup += ".backup";

        if (boost::filesystem::exists(legacy_lib_path)) {
            had_existing_legacy = true;
            boost::system::error_code ec;
            boost::filesystem::rename(legacy_lib_path, legacy_lib_backup, ec);
            if (ec) {
                BOOST_LOG_TRIVIAL(warning) << "[install_plugin] failed to backup existing legacy library: " << ec.message();
                had_existing_legacy = false;
            } else {
                BOOST_LOG_TRIVIAL(info) << "[install_plugin] backed up existing legacy library";
            }
        }
    }

    mz_uint num_entries = mz_zip_reader_get_num_files(&archive);
    mz_zip_archive_file_stat stat;
    BOOST_LOG_TRIVIAL(error) << boost::format("[install_plugin]: %1%, got %2% files")%__LINE__ %num_entries;
    for (mz_uint i = 0; i < num_entries; i++) {
        if (m_networking_cancel_update || cancel) {
            BOOST_LOG_TRIVIAL(info) << boost::format("[install_plugin]: %1%, cancelled by user")%__LINE__;
            return -1;
        }
        if (mz_zip_reader_file_stat(&archive, i, &stat)) {
            if (stat.m_uncomp_size > 0) {
                std::string dest_file;
                if (stat.m_is_utf8) {
                    dest_file = stat.m_filename;
                }
                else {
                    std::string extra(1024, 0);
                    size_t n = mz_zip_reader_get_extra(&archive, stat.m_file_index, extra.data(), extra.size());
                    dest_file = decode(extra.substr(0, n), stat.m_filename);
                }
                if (!is_path_within_root(dest_file, plugin_folder)) {
                    BOOST_LOG_TRIVIAL(error) << "[install_plugin] entry " << dest_file << " resolves outside " << plugin_folder.string();
                    close_zip_reader(&archive);
                    if (pro_fn) { pro_fn(InstallStatusUnzipFailed, 0, cancel); }
                    return InstallStatusUnzipFailed;
                }
                auto dest_path = plugin_folder / dest_file;
#ifndef WIN32
                // Validate a symlink's target before anything at the destination is replaced.
                const bool is_link = S_ISLNK(stat.m_external_attr >> 16);
                std::string link;
                if (is_link) {
                    link.assign(stat.m_uncomp_size, 0);
                    if (!mz_zip_reader_extract_to_mem(&archive, stat.m_file_index, link.data(), stat.m_uncomp_size, 0) ||
                        !is_symlink_target_within_root(dest_file, link, plugin_folder)) {
                        BOOST_LOG_TRIVIAL(error) << "[install_plugin] link " << dest_file << " -> " << link << " is unreadable or resolves outside " << plugin_folder.string();
                        close_zip_reader(&archive);
                        if (pro_fn) { pro_fn(InstallStatusUnzipFailed, 0, cancel); }
                        return InstallStatusUnzipFailed;
                    }
                }
#endif
                try {
                    boost::filesystem::create_directories(dest_path.parent_path());
                    // symlink_status so that an existing symlink, dangling or not, is replaced rather than written through.
                    if (fs::exists(fs::symlink_status(dest_path))) {
                        boost::system::error_code ec;
                        fs::remove(dest_path, ec);
                        if (ec) {
                            // On Windows a currently-loaded DLL (e.g. BambuSource.dll, or the
                            // networking library in legacy mode) cannot be deleted or overwritten
                            // in place, which failed the whole install with "The plug-in file may
                            // be in use" (issue #14373). It CAN however be renamed aside: the
                            // running module keeps mapping the renamed file while we write the new
                            // one. The stale ".old" copy is cleared on the next install/launch.
                            boost::filesystem::path aside = dest_path;
                            aside += ".old";
                            boost::system::error_code ec2;
                            fs::remove(aside, ec2);
                            fs::rename(dest_path, aside, ec2);
                            if (ec2) {
                                close_zip_reader(&archive);
                                BOOST_LOG_TRIVIAL(error) << "[install_plugin] cannot replace in-use file "
                                                         << dest_path.string() << ": " << ec2.message();
                                if (pro_fn) { pro_fn(InstallStatusUnzipFailed, 0, cancel); }
                                return InstallStatusUnzipFailed;
                            }
                            BOOST_LOG_TRIVIAL(warning) << "[install_plugin] " << dest_path.filename().string()
                                                       << " was in use, renamed aside to .old";
                        }
                    }
                    mz_bool res = 0;
#ifndef WIN32
                    if (is_link) {
                        res = 1;
                        try {
                            boost::filesystem::create_symlink(link, dest_path);
                        } catch (const std::exception &e) {
                            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " create_symlink:" << e.what();
                        }
                    } else {
#endif
                        res = extract_zip_entry_to_file(&archive, stat.m_file_index, dest_path);
#ifndef WIN32
                    }
#endif
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", extract  %1% from plugin zip %2%\n") % dest_file % stat.m_filename;
                    if (res == 0) {
                        mz_zip_error zip_error = mz_zip_get_last_error(&archive);
                        BOOST_LOG_TRIVIAL(error) << "[install_plugin]Archive read error:" << mz_zip_get_error_string(zip_error) << std::endl;
                        close_zip_reader(&archive);
                        if (pro_fn) { pro_fn(InstallStatusUnzipFailed, 0, cancel); }
                        return InstallStatusUnzipFailed;
                    }
                }
                catch (const std::exception& e)
                {
                    // ensure the zip archive is closed and rethrow the exception
                    close_zip_reader(&archive);
                    BOOST_LOG_TRIVIAL(error) << "[install_plugin]Archive read exception:"<<e.what();
                    if (pro_fn) {
                        pro_fn(InstallStatusUnzipFailed, 0, cancel);
                    }
                    return InstallStatusUnzipFailed;
                }
            }
        }
        else {
            BOOST_LOG_TRIVIAL(error) << boost::format("[install_plugin]: %1%, mz_zip_reader_file_stat for file %2% failed")%__LINE__%i;
        }
    }

    close_zip_reader(&archive);

    if (name == "plugins") {
        std::string config_version = app_config->get_network_plugin_version();
        if (config_version.empty()) {
            config_version = get_latest_network_version();
            BOOST_LOG_TRIVIAL(info) << "[install_plugin] config_version was empty, using latest: " << config_version;
            app_config->set_network_plugin_version(config_version);
            GUI::wxGetApp().CallAfter([this] {
                if (app_config)
                    app_config->save();
            });
        }
        if (!config_version.empty() && boost::filesystem::exists(legacy_lib_path)) {
#if defined(_MSC_VER) || defined(_WIN32)
            auto versioned_lib = plugin_folder / (std::string(BAMBU_NETWORK_LIBRARY) + "_" + config_version + ".dll");
#elif defined(__WXMAC__)
            auto versioned_lib = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_" + config_version + ".dylib");
#else
            auto versioned_lib = plugin_folder / (std::string("lib") + std::string(BAMBU_NETWORK_LIBRARY) + "_" + config_version + ".so");
#endif
            BOOST_LOG_TRIVIAL(info) << "[install_plugin] renaming newly extracted " << legacy_lib_path.string() << " to " << versioned_lib.string();
            boost::system::error_code ec;
            if (boost::filesystem::exists(versioned_lib)) {
                boost::filesystem::remove(versioned_lib, ec);
            }
            boost::filesystem::rename(legacy_lib_path, versioned_lib, ec);
            if (ec) {
                BOOST_LOG_TRIVIAL(error) << "[install_plugin] failed to rename to versioned: " << ec.message();
            }
        }

        if (had_existing_legacy && boost::filesystem::exists(legacy_lib_backup)) {
            BOOST_LOG_TRIVIAL(info) << "[install_plugin] restoring backed up legacy library";
            boost::system::error_code ec;
            boost::filesystem::rename(legacy_lib_backup, legacy_lib_path, ec);
            if (ec) {
                BOOST_LOG_TRIVIAL(warning) << "[install_plugin] failed to restore legacy library backup: " << ec.message();
            }
        }
    }

    {
        fs::path dir_path(plugin_folder);
        if (fs::exists(dir_path) && fs::is_directory(dir_path)) {
            int file_count = 0, file_index = 0;
            for (fs::directory_iterator it(dir_path); it != fs::directory_iterator(); ++it) {
                if (fs::is_regular_file(it->status())) { ++file_count; }
            }
            for (fs::directory_iterator it(dir_path); it != fs::directory_iterator(); ++it) {
                BOOST_LOG_TRIVIAL(info) << " current path:" << it->path().string();
                if (it->path().string() == backup_folder) {
                    continue;
                }
                auto dest_path = backup_folder.string() + "/" + it->path().filename().string();
                if (fs::is_regular_file(it->status())) {
                    BOOST_LOG_TRIVIAL(info) << " copy file:" << it->path().string() << "," << it->path().filename();
                    try {
                        if (pro_fn) { pro_fn(InstallStatusNormal, 50 + file_index / file_count, cancel); }
                        file_index++;
                        if (fs::exists(dest_path)) { fs::remove(dest_path); }
                        std::string    error_message;
                        CopyFileResult cfr = copy_file(it->path().string(), dest_path, error_message, false);
                        if (cfr != CopyFileResult::SUCCESS) { BOOST_LOG_TRIVIAL(error) << "Copying to backup failed(" << cfr << "): " << error_message; }
                    } catch (const std::exception &e) {
                        BOOST_LOG_TRIVIAL(error) << "Copying to backup failed: " << e.what();
                    }
                } else {
                    BOOST_LOG_TRIVIAL(info) << " copy framework:" << it->path().string() << "," << it->path().filename();
                    copy_framework(it->path().string(), dest_path);
                }
            }
        }
    }


    if (pro_fn)
        pro_fn(InstallStatusInstallCompleted, 100, cancel);
    if (name == "plugins")
        app_config->set_bool("installed_networking", true);
    BOOST_LOG_TRIVIAL(info) << "[install_plugin] success";
    return 0;
}

void GUI_App::restart_networking()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(" enter, mainframe %1%")%mainframe;
    // on_init_network() replaces m_agent and the deselect after it reaches only the new one, so a printer
    // of an agent other than the preset's is disconnected through its own agent, still live, first.
    if (m_device_manager && m_agent && preset_bundle && m_device_manager->cross_agent_selection()) {
        if (MachineObject* sel = m_device_manager->get_selected_machine(); sel && sel->printer_agent_id != preset_printer_agent_id())
            m_device_manager->disconnect_machine(*sel);
    }
    const bool init_ok = on_init_network(true);
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": on_init_network returned " << init_ok;
    // on_init_network() resolves the fresh BambuSource table after the plugin loads.
    if(m_agent) {
        init_networking_callbacks();
        m_agent->set_on_discovery_fn(
            [this](const std::string& agent_id, std::string json_str) {
                // connect_type in this payload is the only source of dev_connection_type, which
                // is in turn the sole input to every LAN-vs-cloud routing decision in the app.
                PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("discovery", "ssdp", nlohmann::json::parse(json_str, nullptr, false)));
                if (!is_closing() && m_device_manager)
                    m_device_manager->on_machine_alive(std::move(json_str), agent_id);
            }
        );
        m_agent->set_on_http_error_fn([this](CloudEvent event, unsigned int status, std::string body) {
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
                "cloud", "http_error",
                {{"provider", event.provider}, {"status", status}, {"body", PrinterCommLogger::body_for_log(body, 8192)}}));
            this->handle_http_error(status, body, event.provider);
        });
        // on_init_network() rebuilt m_agent with no printer agent and no discovering agents.
        // Re-establish the printer agent for the active preset, then discover on every scanning
        // agent (the plug-in may have just been loaded or unloaded), otherwise LAN discovery
        // stays dead after a plugin hot reload until the user next changes a preset/tab.
        switch_printer_agent();
        refresh_discovery_agents();
        if (mainframe)
            mainframe->refresh_plugin_tips();
        if (plater_)
            plater_->get_notification_manager()->bbl_close_plugin_install_notification();

        if (m_agent->is_user_login()) {
            remove_user_presets();
            enable_user_preset_folder(true);
            preset_bundle->load_user_presets(m_agent->get_user_id(), ForwardCompatibilitySubstitutionRule::Enable);
            mainframe->update_side_preset_ui();
        }

        if (app_config->get("sync_user_preset") == "true") {
            start_sync_user_preset();
        }
        // if (mainframe && this->app_config->get("staff_pick_switch") == "true") {
        //     if (mainframe->m_webview) { mainframe->m_webview->SendDesignStaffpick(has_model_mall()); }
        // }
    }
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(" exit, m_agent=%1%")%m_agent;
}

// Network plugin hot reload timeout constants (in milliseconds)
namespace {
    constexpr int CALLBACK_DRAIN_TIMEOUT_MS   = 200;  // Time to drain pending CallAfter callbacks
    constexpr int NETWORK_IDLE_TIMEOUT_MS     = 500;  // Max wait for network operations to complete
    constexpr int FINAL_DRAIN_TIMEOUT_MS      = 100;  // Final event processing before destruction
    constexpr int POLL_INTERVAL_MS            = 50;   // Polling interval for state checks
    constexpr int MAX_YIELD_ITERATIONS        = 20;   // Maximum wxYield calls per drain cycle

    // Page the update dialog opens for the Flatpak build.
    constexpr const char* flathub_app_url = "https://flathub.org/apps/com.orcaslicer.OrcaSlicer";

    // Where an installation that cannot update in place gets the release: the Microsoft Store
    // for the MSIX package, Flathub for the Flatpak, and the asset itself for a download-only
    // install. An install without a verifiable asset falls back to the release page rather
    // than pointing at a URL the helper would refuse.
    void open_update_page(const UpdateCandidate& candidate)
    {
        const InstallFlavour flavour = current_install_flavour();
        if (is_running_in_msix())
            open_ms_store_product_page();
        else if (flavour == InstallFlavour::Flatpak)
            wxLaunchDefaultBrowser(from_u8(flathub_app_url));
        else if (is_download_only(flavour) && is_release_download_url(candidate.asset.url, candidate.asset.name))
            wxLaunchDefaultBrowser(from_u8(candidate.asset.url));
        else
            wxLaunchDefaultBrowser(from_u8(candidate.release_url));
    }

    // The Orca agent's health check reports into GUI_App from a worker thread, and the agent can
    // outlive GUI_App's use of it (the plugin service keeps a reference), so stop the check before
    // the agent is deleted or replaced. The cast is null when no Orca agent is attached.
    void stop_orca_health_check(NetworkAgent* agent)
    {
        if (!agent)
            return;
        if (auto orca_agent = std::dynamic_pointer_cast<OrcaCloudServiceAgent>(agent->get_cloud_agent()))
            orca_agent->stop_health_check();
    }
}

// Process pending wx events with bounded iteration count
void GUI_App::drain_pending_events(int timeout_ms)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    int yield_count = 0;

    while (std::chrono::steady_clock::now() < deadline) {
        // Process pending events
        if (wxTheApp) {
            wxTheApp->ProcessPendingEvents();
        }

        // Bounded wxYield to prevent infinite loops
        if (yield_count < MAX_YIELD_ITERATIONS) {
            wxYield();
            ++yield_count;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(POLL_INTERVAL_MS));
    }
}

// Wait for network operations to complete with state verification
bool GUI_App::wait_for_network_idle(int timeout_ms)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);

    while (std::chrono::steady_clock::now() < deadline) {
        if (!m_agent) {
            return true;  // Agent already gone
        }

        // Verify all operations completed
        bool server_disconnected = !m_agent->is_server_connected();

        if (server_disconnected) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": network is idle";
            return true;
        }

        // Process events while waiting
        if (wxTheApp) {
            wxTheApp->ProcessPendingEvents();
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(POLL_INTERVAL_MS));
    }

    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": timeout after " << timeout_ms
                                << "ms, server_connected=" << (m_agent ? m_agent->is_server_connected() : false);
    return false;
}

void GUI_App::migrate_network_plugin_config()
{
    if (!app_config)
        return;

    const std::string cfg = app_config->get_network_plugin_version();
    if (!is_series_managed_version(cfg) || !is_supported_network_version(cfg))
        return; // empty / legacy / custom-named / unsupported old series -> nothing to migrate here
                // (an unsupported old config is handled by the fallback in on_init_network)

    const std::string series = network_plugin_series(cfg);
    if (cfg != series) {
        app_config->set_network_plugin_version(series);
        app_config->save();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": network_plugin_version " << cfg << " -> " << series;
    }

    // Consolidate the on-disk files onto the series name. Runs at startup before the plug-in is
    // loaded, so the rename is safe even on Windows (nothing holds the file open yet). If it is
    // skipped or fails, resolve_library_path() still loads the specific build for this series.
    std::string newest;
    for (const auto& v : BBLNetworkPlugin::scan_plugin_versions())
        if (is_series_managed_version(v) && network_plugin_series(v) == series && (newest.empty() || v > newest))
            newest = v;
    if (newest.empty())
        return;

    boost::system::error_code ec;
    const boost::filesystem::path series_path(BBLNetworkPlugin::get_versioned_library_path(series));
    if (newest != series) {
        // Make the newest same-series build the series file. Safe here (pre-load); if the rename
        // fails, resolve_library_path() still loads the specific build for this series.
        boost::filesystem::remove(series_path, ec);
        boost::filesystem::rename(BBLNetworkPlugin::get_versioned_library_path(newest), series_path, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": rename " << newest << " -> " << series
                                       << " failed (" << ec.message() << "), loader will resolve it";
    }

    // Tidy strictly-older same-series managed builds (best-effort; never touch custom/legacy).
    for (const auto& v : BBLNetworkPlugin::scan_plugin_versions()) {
        if (v == series || !is_series_managed_version(v) || network_plugin_series(v) != series)
            continue;
        boost::filesystem::remove(BBLNetworkPlugin::get_versioned_library_path(v), ec);
    }
}

bool GUI_App::hot_reload_network_plugin()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": starting hot reload";

    wxBusyCursor busy;
    wxBusyInfo info(_L("Reloading network plug-in..."), mainframe);
    wxYield();
    wxWindowDisabler disabler;

    if (mainframe) {
        wxString current_tab = mainframe->m_tabpanel->GetSelectedPageName();
        if (current_tab == TAB_ID_MONITOR) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": navigating away from Monitor tab before unload";
            mainframe->m_tabpanel->SelectPageByName(TAB_ID_PREPARE);
        }
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": suspending camera and storage media before unload";
    {
        const auto media_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(MEDIA_SUSPEND_TIMEOUT_MS);
        if (!suspend_monitor_media(media_deadline)) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": media did not stop in time, aborting hot reload";
            resume_monitor_media();
            return false;
        }
        // Drain native BambuSource leases before the agent is deleted and the plugin unloaded.
        const auto native_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(NATIVE_LEASE_RELEASE_TIMEOUT_MS);
        if (!StaticBambuLib::release_until(native_deadline)) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": native Bambu sessions did not close in time, aborting hot reload";
            resume_monitor_media();
            return false;
        }
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": stopping sync thread before unload";
    if (m_user_sync_token) {
        m_user_sync_token.reset();
    }
    if (m_sync_update_thread.joinable()) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": waiting for sync thread to finish";
        m_sync_update_thread.join();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": sync thread finished";
    }

    if (m_agent) {
        // Stop the health check first: a result it posts after the Phase 2 drain would run while
        // m_agent is null or replaced.
        stop_orca_health_check(m_agent);

        // Phase 1: Clear all callbacks (stops new invocations)
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Phase 1 - clearing callbacks";
        m_agent->set_on_discovery_fn(nullptr);
        m_agent->set_on_printer_connected_fn(nullptr);
        m_agent->set_on_server_connected_fn(nullptr);
        m_agent->set_on_http_error_fn(nullptr);
        m_agent->set_on_subscribe_failure_fn(nullptr);
        m_agent->set_on_message_fn(nullptr);
        m_agent->set_on_user_message_fn(nullptr);
        m_agent->set_on_local_connect_fn(nullptr);
        m_agent->set_on_local_message_fn(nullptr);
        m_agent->set_on_relay_error_fn(nullptr);
        m_agent->set_queue_on_main_fn(nullptr);

        // Phase 2: Drain pending CallAfter callbacks (bounded)
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Phase 2 - draining callbacks";
        drain_pending_events(CALLBACK_DRAIN_TIMEOUT_MS);

        // Phase 3: Stop operations and verify return values
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Phase 3 - stopping operations";
        // Every discovering agent runs its own scan, not only the live one.
        m_agent->stop_all_discovery();
        int disconnect_result = m_agent->disconnect_printer();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": discovery stopped, disconnect_result=" << disconnect_result;

        // Phase 4: Wait for idle with state verification
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Phase 4 - waiting for idle";
        bool became_idle = wait_for_network_idle(NETWORK_IDLE_TIMEOUT_MS);
        if (!became_idle) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": proceeding despite timeout";
        }

        // Phase 5: Final bounded drain before destruction
        drain_pending_events(FINAL_DRAIN_TIMEOUT_MS);

        // Phase 6: Destroy agent
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Phase 6 - destroying agent";
        delete m_agent;
        m_agent = nullptr;
    }

    // Phase 7: Unload module
    if (Slic3r::NetworkAgent::is_network_module_loaded()) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Phase 7 - unloading module";
        drain_pending_events(FINAL_DRAIN_TIMEOUT_MS);
        int unload_result = Slic3r::NetworkAgent::unload_network_module();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": unload_result=" << unload_result;
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": calling restart_networking";
    restart_networking();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": restart_networking returned";
    // The new plugin has published its BambuSource table; resume the panels without auto-playing.
    resume_monitor_media();

    std::string loaded_version = Slic3r::NetworkAgent::get_version();
    const bool native_ready = StaticBambuLib::is_ready();
    auto& plugin = BBLNetworkPlugin::instance();
    const bool native_agent_ready = !plugin.is_loaded() || plugin.has_agent();
    bool success = m_agent != nullptr && !loaded_version.empty() && loaded_version != "00.00.00.00" &&
                   m_networking_compatible && !m_networking_need_update && native_ready && native_agent_ready;
    bool user_logged_in = m_agent && m_agent->is_user_login();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": after restart_networking, is_user_login = " << user_logged_in
                            << ", m_agent = " << (m_agent ? "valid" : "null")
                            << ", version = " << loaded_version
                            << ", native_ready = " << native_ready
                            << ", native_agent_ready = " << native_agent_ready
                            << ", compatible = " << m_networking_compatible
                            << ", need_update = " << m_networking_need_update;

    if (success && m_agent && m_device_manager && !app_config->get_stealth_mode()) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": connecting to cloud server";
        m_agent->connect_server();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": re-subscribing to cloud printers";
        m_device_manager->add_user_subscribe();
    }

    if (MonitorPanel* monitor = MonitorPanel::if_built()) {
        monitor->update_network_version_footer();
        monitor->set_default();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": reset monitor panel";
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": hot reload " << (success ? "successful" : "failed");
    return success;
}

std::string GUI_App::get_latest_network_version() const
{
    return Slic3r::get_latest_network_version();
}

bool GUI_App::has_network_update_available() const
{
    std::string current = Slic3r::NetworkAgent::get_version();
    std::string latest = get_latest_network_version();

    if (current.empty() || current == "00.00.00.00")
        return false;

    return current.substr(0, 8) != latest.substr(0, 8);
}

void GUI_App::show_network_plugin_download_dialog(bool is_update)
{
    auto load_error = Slic3r::NetworkAgent::get_load_error();

    NetworkPluginDownloadDialog::Mode mode;
    if (load_error.has_error) {
        mode = NetworkPluginDownloadDialog::Mode::CorruptedPlugin;
    } else if (is_update) {
        mode = NetworkPluginDownloadDialog::Mode::UpdateAvailable;
    } else {
        mode = NetworkPluginDownloadDialog::Mode::MissingPlugin;
    }

    std::string current_version = Slic3r::NetworkAgent::get_version();

    NetworkPluginDownloadDialog dlg(mainframe, mode, current_version,
        load_error.message, load_error.technical_details);

    int result = dlg.ShowModal();

    switch (result) {
    case NetworkPluginDownloadDialog::RESULT_DOWNLOAD:
        {
            std::string selected = dlg.get_selected_version();
            app_config->set_network_plugin_version(selected);
            app_config->save();

            DownloadProgressDialog download_dlg(_L("Downloading Network Plug-in"));
            download_dlg.ShowModal();
        }
        break;

    case NetworkPluginDownloadDialog::RESULT_REMIND_LATER:
        app_config->set_remind_network_update_later(true);
        app_config->save();
        break;

    case NetworkPluginDownloadDialog::RESULT_SKIP_VERSION:
        {
            std::string latest = get_latest_network_version();
            app_config->add_skipped_network_version(latest);
            app_config->save();
        }
        break;

    case NetworkPluginDownloadDialog::RESULT_DONT_ASK:
        app_config->set_network_update_prompt_disabled(true);
        app_config->save();
        break;

    case NetworkPluginDownloadDialog::RESULT_SKIP:
    default:
        break;
    }
}

void GUI_App::remove_old_networking_plugins()
{
    std::string data_dir_str = data_dir();
    boost::filesystem::path data_dir_path(data_dir_str);
    auto plugin_folder = data_dir_path / "plugins";
    //auto plugin_folder = boost::filesystem::path(wxStandardPaths::Get().GetUserDataDir().ToUTF8().data()) / "plugins";
    if (boost::filesystem::exists(plugin_folder)) {
        BOOST_LOG_TRIVIAL(info) << "[remove_old_networking_plugins] remove the directory "<<plugin_folder.string();
        try {
            fs::remove_all(plugin_folder);
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "Failed  removing the plugins directory " << plugin_folder.string();
        }
    }
}

int GUI_App::updating_bambu_networking()
{
    DownloadProgressDialog dlg(_L("Downloading Bambu Network Plug-in"));
    dlg.ShowModal();
    return 0;
}

bool GUI_App::check_networking_version()
{
    std::string network_ver = Slic3r::NetworkAgent::get_version();
    if (!network_ver.empty()) {
        BOOST_LOG_TRIVIAL(info) << "get_network_agent_version=" << network_ver;
    }

    std::string studio_ver;
    if (use_legacy_network_plugin()) {
        studio_ver = BAMBU_NETWORK_AGENT_VERSION_LEGACY;
    } else if (app_config) {
        std::string user_version = app_config->get_network_plugin_version();
        studio_ver = user_version.empty() ? get_latest_network_version() : user_version;
    } else {
        studio_ver = get_latest_network_version();
    }

    BOOST_LOG_TRIVIAL(info) << "check_networking_version: network_ver=" << network_ver << ", expected=" << studio_ver;

    // A configured version outside the whitelisted series must never pass as compatible,
    // even if it matches the loaded library - its ABI does not match this build.
    if (!use_legacy_network_plugin() && !is_supported_network_version(studio_ver)) {
        m_networking_compatible = false;
        return false;
    }

    if (network_ver.length() >= 8 && studio_ver.length() >= 8) {
        if (network_ver.substr(0,8) == studio_ver.substr(0,8)) {
            m_networking_compatible = true;
            return true;
        }
    }

    m_networking_compatible = false;
    return false;
}

bool GUI_App::use_legacy_network_plugin() const
{
    return app_config && BBLNetworkPlugin::is_legacy_version(app_config->get_network_plugin_version());
}

bool GUI_App::is_compatibility_version()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": m_networking_compatible=%1%")%m_networking_compatible;
    return m_networking_compatible;
}

void GUI_App::cancel_networking_install()
{
    m_networking_cancel_update = true;
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": plugin install cancelled!");
}

void GUI_App::init_networking_callbacks()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": enter, m_agent=%1%")%m_agent;
    if (m_agent) {
        //set callbacks
        m_agent->set_server_callback([](std::string url, int status) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(": server_callback, url=%1%, status=%2%") % url % status;
            //CallAfter([this]() {
            //    if (!m_server_error_dialog) {
            //        /*m_server_error_dialog->EndModal(wxCLOSE);
            //        m_server_error_dialog->Destroy();
            //        m_server_error_dialog = nullptr;*/
            //        m_server_error_dialog = new NetworkErrorDialog(mainframe);
            //    }
            //
            //    if(plater()->get_select_machine_dialog() && plater()->get_select_machine_dialog()->IsShown()){
            //        return;
            //    }
            //
            //    if (m_server_error_dialog->m_show_again) {
            //        return;
            //    }
            //
            //    if (m_server_error_dialog->IsShown()) {
            //        return;
            //    }
            //
            //    m_server_error_dialog->ShowModal();
            //});
        });


        m_agent->set_on_server_connected_fn([this](CloudEvent event, int return_code, int reason_code) {
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
                "lifecycle", "server_connected",
                {{"provider", event.provider}, {"return_code", return_code}, {"reason_code", reason_code}}));
            if (is_closing()) {
                return;
            }
            if (return_code == 5) {
                GUI::wxGetApp().CallAfter([this, provider = event.provider] {
                    BOOST_LOG_TRIVIAL(info) << "logout: login expired";
                    // Involuntary: the desktop lost its session on its own. Leave the webview's
                    // own session alone (guide §8).
                    this->request_user_logout(provider, /*user_initiated=*/false);
                    MessageDialog msg_dlg(nullptr, _L("Login information expired. Please login again."), "", wxAPPLY | wxOK);
                    if (msg_dlg.ShowModal() == wxOK) {
                        return;
                    }
                });
                return;
            }
            GUI::wxGetApp().CallAfter([this, provider = event.provider] {
                if (is_closing())
                    return;
                BOOST_LOG_TRIVIAL(trace) << "static: server connected";
                if (provider != this->get_printer_cloud_provider()) {
                    return;
                }
                if (m_device_manager)
                    m_device_manager->reselect_cloud_machine();
                if (this->is_enable_multi_machine()) {
                    auto evt = new wxCommandEvent(EVT_UPDATE_MACHINE_LIST);
                    wxQueueEvent(this, evt);
                }
                if (m_device_manager)
                    m_device_manager->reselect_cloud_machine();
                if (m_agent->is_user_login(provider)) {

                    /*disconnect lan*/
                    DeviceManager* dev = this->getDeviceManager();
                    if (!dev) return;

                    MachineObject *obj = dev->get_selected_machine();
                    if (!obj) return;

                    /* resubscribe the cache dev list */
                    if (this->is_enable_multi_machine()) {

                        if (!dev->subscribe_list_cache.empty()) {
                            dev->subscribe_device_list(dev->subscribe_list_cache);
                        }
                    }
                }
            });
        });

        m_agent->set_on_printer_connected_fn([this](std::string dev_id) {
            if (is_closing()) {
                return;
            }
            GUI::wxGetApp().CallAfter([this, dev_id] {
                if (is_closing())
                    return;
                PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("lifecycle", "printer_connected", {{"topic", dev_id}}));
                bool tunnel = boost::algorithm::starts_with(dev_id, "tunnel/");
                /* request_pushing */
                MachineObject* obj = m_device_manager->get_my_machine(tunnel ? dev_id.substr(7) : dev_id);
                if (obj) {
                    obj->is_tunnel_mqtt = tunnel;
                    obj->start_status_session();
                    // The Orca agent sends its own connect requests on the Cloud leg, and a
                    // connected relay does not mean the printer is online.
                    if (!obj->is_opcp() || obj->is_lan_mode_printer()) {
                        obj->command_request_push_all(true);
                        obj->command_get_version();
                        // OPCP defines no system.get_access_code: a protocol printer answers it -19, and
                        // the access code came from the user anyway.
                        if (!obj->is_opcp())
                            obj->command_get_access_code();
                        if (m_agent)
                            m_agent->install_device_cert(obj->get_dev_id(), obj->is_lan_mode_printer());

                        obj->set_online_state(true);
                    }
                }
                });
            });

        m_agent->set_get_country_code_fn([this]() {
            if (app_config)
                return app_config->get_country_code();
            return std::string();
            }
        );

        m_agent->set_on_subscribe_failure_fn([this](std::string dev_id) {
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("lifecycle", "subscribe_failure", {{"topic", dev_id}}));
            CallAfter([this, dev_id] {
                on_start_subscribe_again(dev_id);
            });
        });

        m_agent->set_on_local_connect_fn(
            [this](int state, std::string dev_id, std::string msg) {
                if (is_closing()) {
                    return;
                }
                CallAfter([this, state, dev_id, msg] {
                    if (is_closing()) {
                        return;
                    }
                    // Orca: ends the connect a selection started; with the selection logs this shows
                    // whether a later selection landed while that connect was in flight.
                    BOOST_LOG_TRIVIAL(info) << "local connect result: dev_id=" << dev_id << ", state=" << state
                                            << ", msg=" << msg;
                    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
                        "lifecycle", "local_connect",
                        {{"dev_id", dev_id},
                         {"state", state},
                         {"state_name", state == ConnectStatus::ConnectStatusOk       ? "ok" :
                                        state == ConnectStatus::ConnectStatusFailed   ? "failed" :
                                        state == ConnectStatus::ConnectStatusLost     ? "lost" : "other"},
                         {"msg", msg}}));
                    /* request_pushing */
                    MachineObject* obj = m_device_manager->get_my_machine(dev_id);
                    wxCommandEvent event(EVT_CONNECT_LAN_MODE_PRINT);

                    if (obj) {

                        if (obj->is_lan_mode_printer()) {
                            if (state == ConnectStatus::ConnectStatusOk || state == ConnectStatus::ConnectStatusFailed ||
                                state == ConnectStatus::ConnectStatusLost)
                                m_device_manager->on_printer_connect_result(dev_id, state == ConnectStatus::ConnectStatusOk);
                            if (state == ConnectStatus::ConnectStatusOk) {
                                obj->start_status_session();
                                if (m_device_manager->is_restoring_printer(dev_id))
                                    m_device_manager->clear_restoring_printer();
                                obj->command_request_push_all(true);
                                obj->command_get_version();
                                event.SetInt(0);
                                event.SetString(obj->get_dev_id());

                                obj->set_online_state(true);
                            } else if (state == ConnectStatus::ConnectStatusFailed) {
                                // Orca: only update status if same device id
                                if (m_device_manager->selected_machine != dev_id) return;

                                // The deselect ends the restore, so ask first.
                                const bool restore_failed = m_device_manager->is_restoring_printer(dev_id);
                                m_device_manager->set_selected_machine("");
                                if (restore_failed)
                                    fall_back_to_preset_printer();
                                wxString text;
                                if (msg == "5") {
                                    obj->set_access_code("");
                                    text = wxString::Format(_L("Incorrect password"));
                                    wxGetApp().show_dialog(text);
                                } else if (msg == "-1") {
                                    text = wxString::Format(_L("Connect %s failed! [SN:%s, code=%s]"), from_u8(obj->get_dev_name()), obj->get_dev_id(), msg);
                                    text += L"\n\u2022 " + _L("Check that the printer is on the same network as this computer and that its IP address is correct.");
                                    text += L"\n\u2022 " + _L("If the connection still fails, try a different network plug-in version in Preferences.");
                                    text += L"\n\u2022 " + _L("A missing or damaged TLS/CA certificate in 'printer.cer' can also cause this error.");
                                    wxGetApp().show_dialog(text);
                                } else {
                                    text = wxString::Format(_L("Connect %s failed! [SN:%s, code=%s]"), from_u8(obj->get_dev_name()), obj->get_dev_id(), msg);
                                    wxGetApp().show_dialog(text);
                                }
                                event.SetInt(-1);

                                obj->set_online_state(false);
                            } else if (state == ConnectStatus::ConnectStatusLost) {
                                // Orca: only update status if same device id
                                if (m_device_manager->selected_machine != dev_id) return;

                                // The Orca agent's worker keeps retrying a dropped LAN session, and the
                                // session it reaches again is the one a command or a running send needs.
                                // Only this agent: the Bambu plug-in has given up when it reports a loss.
                                // Deselecting here calls disconnect_printer(), which stops that worker
                                // for good, so a print job past its upload could never start afterwards.
                                if (obj->printer_agent_id == ORCA_PRINTER_AGENT_ID) {
                                    BOOST_LOG_TRIVIAL(info) << "set_on_local_connect_fn: state = lost, the agent retries the LAN session, so the printer stays selected";
                                } else {
                                    // The deselect ends the restore, so ask first.
                                    const bool restore_failed = m_device_manager->is_restoring_printer(dev_id);
                                    m_device_manager->set_selected_machine("");
                                    if (restore_failed)
                                        fall_back_to_preset_printer();
                                    BOOST_LOG_TRIVIAL(info) << "set_on_local_connect_fn: state = lost";
                                }
                                event.SetInt(-1);

                                obj->set_online_state(false);
                            } else {
                                event.SetInt(-1);
                                BOOST_LOG_TRIVIAL(info) << "set_on_local_connect_fn: state = " << state;
                            }

                            obj->set_lan_mode_connection_state(false);
                        }
                        else {
                            if (state == ConnectStatus::ConnectStatusOk) {
                                event.SetInt(1);
                                event.SetString(obj->get_dev_id());
                            }
                            else if(msg == "5") {
                                event.SetInt(5);
                                event.SetString(obj->get_dev_id());
                            }
                            else {
                                event.SetInt(-2);
                                event.SetString(obj->get_dev_id());
                            }
                        }
                    }
                    if (wxGetApp().plater()->get_select_machine_dialog()) {
                        wxPostEvent(wxGetApp().plater()->get_select_machine_dialog(), event);
                    }
                });
            }
        );

        auto message_arrive_fn = [this](std::string dev_id, std::string msg) {
            if (is_closing()) {
                return;
            }
            CallAfter([this, dev_id, msg] {
                if (is_closing())
                    return;

                if (PRINTER_COMM_RESULT(process_network_msg(dev_id, msg),
                                        PrinterCommLogger::instance().log_mqtt_raw("cloud-mqtt", dev_id, msg, rc))) {
                    return;
                }

                const std::string provider = this->get_printer_cloud_provider();
                if (MachineObject* obj = this->m_device_manager->get_user_machine(dev_id, provider)) {
                    auto sel = this->m_device_manager->get_selected_machine();
                    if (sel && sel->get_dev_id() == dev_id) {
                        obj->parse_json("cloud", msg);
                        GUI::wxGetApp().sidebar().load_ams_list(obj);
                    } else {
                        obj->parse_json("cloud", msg, true);
                    }
                }

                if (GUI::wxGetApp().plater())
                    GUI::wxGetApp().plater()->update_machine_sync_status();
            });
        };

        m_agent->set_on_message_fn(message_arrive_fn);

        auto user_message_arrive_fn = [this](std::string user_id, std::string msg) {
            if (is_closing()) {
                return;
            }
            CallAfter([this, user_id, msg] {
                if (is_closing())
                    return;

                //check user
                PRINTER_COMM_LOG(PrinterCommLogger::instance().log_mqtt_raw("user-mqtt", user_id, msg, false));
                if (user_id == m_agent->get_user_id(get_printer_cloud_provider())) {
                    this->m_user_manager->parse_json(msg);
                }

            });
        };

        m_agent->set_on_user_message_fn(user_message_arrive_fn);


        auto lan_message_arrive_fn = [this](std::string dev_id, std::string msg) {
            if (is_closing()) {
                return;
            }
            CallAfter([this, dev_id, msg] {
                if (is_closing())
                    return;

                if (PRINTER_COMM_RESULT(this->process_network_msg(dev_id, msg),
                                        PrinterCommLogger::instance().log_mqtt_raw("lan-mqtt", dev_id, msg, rc))) {
                    return;
                }

                if (MachineObject* obj = m_device_manager->get_my_machine(dev_id)) {
                    obj->parse_json("lan", msg);
                    // Orca: skip it if it doesn't support subscription based filament sync
                    if (this->m_device_manager->get_selected_machine() == obj &&
                        m_agent->get_filament_sync_mode() == FilamentSyncMode::subscription) {
                        GUI::wxGetApp().sidebar().load_ams_list(obj);
                    }
                }

                if (GUI::wxGetApp().plater())
                    GUI::wxGetApp().plater()->update_machine_sync_status();
                });
        };
        m_agent->set_on_local_message_fn(lan_message_arrive_fn);

        // A command the Cloud refused in the printer's place never reached the printer. Show it:
        // a Pause that silently did nothing is the bug this reports. VALIDATION_ERROR means the
        // app sent a command the Cloud's policy rejects, which is ours to fix, not the user's.
        m_agent->set_on_relay_error_fn([this](std::string relay_code, std::string command) {
            if (is_closing())
                return;
            CallAfter([this, relay_code, command] {
                if (is_closing())
                    return;
                wxString text;
                if (relay_code == "CONNECTOR_OFFLINE")
                    text = _L("The printer is offline. The command was not sent.");
                else if (relay_code == "FORBIDDEN")
                    text = _L("You do not have permission to control this printer.");
                else if (relay_code == "RATE_LIMITED")
                    text = _L("Too many requests. Please wait a moment and try again.");
                else {
                    BOOST_LOG_TRIVIAL(warning) << "cloud relay error: unhandled relay_code=" << relay_code << " command=" << command;
                    return;
                }
                Plater* plater = this->plater();
                if (!plater)
                    return;
                plater->get_notification_manager()->push_notification(
                    NotificationType::CustomNotification, NotificationManager::NotificationLevel::RegularNotificationLevel,
                    into_u8(text));
            });
        });

        m_agent->set_queue_on_main_fn([this](std::function<void()> callback) {
            CallAfter(callback);
        });
    }
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": exit, m_agent=%1%")%m_agent;
}

GUI_App::~GUI_App()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": enter");

    // Native sessions borrow the BambuSource table, so drain before any agent or plug-in
    // teardown can unload the module. Idempotent after an earlier successful drain.
    const bool native_drained = drain_native_sessions_for_shutdown("~GUI_App");

    if (m_update_ready_timer != nullptr) {
        delete m_update_ready_timer;
        m_update_ready_timer = nullptr;
    }

    if (native_drained) {
        if (m_agent) {
            m_agent->set_printer_agent(nullptr);
            m_agent->stop_all_discovery(BBL_PRINTER_AGENT_ID);
        }
        NetworkAgentFactory::clear_printer_agent_cache();
    }

    // PluginManager's static destructor locks hook state that is already gone once the
    // process is exiting, so its shutdown must not wait for the native drain.
    Slic3r::PluginManager::instance().shutdown();
    Slic3r::PythonInterpreter::instance().shutdown();

    if (native_drained) {
        if (app_config != nullptr) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": destroy app_config");
            delete app_config;
        }

        if (preset_bundle != nullptr) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": destroy preset_bundle");
            delete preset_bundle;
        }

        if (preset_updater != nullptr) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": destroy preset updater");
            delete preset_updater;
        }

        BBLNetworkPlugin::shutdown();
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": exit");
    shutdown_console_logging();
}

bool GUI_App::is_blocking_printing(MachineObject *obj_)
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    const std::string source_model = preset_bundle
        ? preset_bundle->printers.get_edited_preset().get_printer_type(preset_bundle)
        : std::string();
    return is_blocking_printing(obj_, source_model);
}

bool GUI_App::is_blocking_printing(MachineObject *obj_, const std::string& source_model)
{
    DeviceManager *dev = getDeviceManager();
    if (!dev) return true;
    if (obj_ == nullptr)
        obj_ = dev->get_selected_machine();
    if (!obj_)
        return false;

    return !DevPrinterConfigUtil::is_printer_model_compatible(source_model, *obj_);
}

// If formatted for github, plaintext with OpenGL extensions enclosed into <details>.
// Otherwise HTML formatted for the system info dialog.
std::string GUI_App::get_gl_info(bool for_github)
{
    return OpenGLManager::get_gl_info().to_string(for_github);
}

wxGLContext* GUI_App::init_glcontext(wxGLCanvas& canvas)
{
    return m_opengl_mgr->init_glcontext(canvas, init_params != nullptr ? init_params->opengl_version : std::make_pair(0, 0),
        init_params != nullptr ? init_params->opengl_compatibility_profile : false, init_params != nullptr ? init_params->opengl_debug : false);
}

bool GUI_App::init_opengl()
{
#ifdef __linux__
    bool status = m_opengl_mgr->init_gl();
    if (status)
        m_opengl_initialized = true;
    return status;
#else
    return m_opengl_mgr->init_gl();
#endif
}

// gets path to PrusaSlicer.ini, returns semver from first line comment
static boost::optional<Semver> parse_semver_from_ini(std::string path)
{
    std::ifstream stream(path);
    std::stringstream buffer;
    buffer << stream.rdbuf();
    std::string body = buffer.str();
    size_t start = body.find("OrcaSlicer ");
    if (start == std::string::npos) {
        start = body.find("OrcaSlicer ");
        if (start == std::string::npos)
            return boost::none;
    }
    body = body.substr(start + 12);
    size_t end = body.find_first_of(" \n");
    if (end < body.size())
        body.resize(end);
    return Semver::parse(body);
}

void GUI_App::init_download_path()
{
    std::string down_path = app_config->get("download_path");

    if (down_path.empty()) {
        std::string user_down_path = wxStandardPaths::Get().GetUserDir(wxStandardPaths::Dir_Downloads).ToUTF8().data();
        app_config->set("download_path", user_down_path);
    }
    else {
        fs::path dp(down_path);
        // ORCA: non-throwing probe; ec is deliberately unread, a download_path that cannot be
        //       probed falls back to the default like a missing one instead of failing startup.
        boost::system::error_code ec;
        if (!fs::exists(dp, ec)) {

            std::string user_down_path = wxStandardPaths::Get().GetUserDir(wxStandardPaths::Dir_Downloads).ToUTF8().data();
            app_config->set("download_path", user_down_path);
        }
    }
}

#if wxUSE_WEBVIEW_EDGE
void GUI_App::init_webview_runtime()
{
    // Check whether the Microsoft WebView2 runtime is already present.
    if (WebView::CheckWebViewRuntime()) {
        BOOST_LOG_TRIVIAL(info) << "WebView2 runtime detected.";
        return;
    }

    BOOST_LOG_TRIVIAL(warning) << "WebView2 runtime not found; prompting user to install.";
    int nRet = wxMessageBox(_L("Orca Slicer requires the Microsoft WebView2 Runtime to operate certain features.\nClick Yes to install it now."),
                            _L("WebView2 Runtime"), wxYES_NO);
    if (nRet != wxYES) {
        BOOST_LOG_TRIVIAL(warning) << "User declined WebView2 runtime installation.";
        return;
    }

    // The bootstrapper auto-detects the device architecture (x64/x86/ARM64) and
    // installs the matching runtime. The install is synchronous, and because this
    // runs before the first WebView is created, a successful install takes effect
    // in this same process without a restart.
    bool installed = WebView::DownloadAndInstallWebViewRuntime();

    // Re-check: the install can still fail (declined UAC elevation, no network,
    // etc.). Without the runtime the setup wizard and other WebView dialogs render
    // blank, so surface an explicit message rather than failing silently.
    if (installed && WebView::CheckWebViewRuntime()) {
        BOOST_LOG_TRIVIAL(info) << "WebView2 runtime installed successfully.";
    } else {
        BOOST_LOG_TRIVIAL(error) << "WebView2 runtime installation failed or still not detected.";
        wxMessageBox(format_wxstr(_L("The Microsoft WebView2 Runtime could not be installed.\n"
                                     "Some features, including the setup wizard, may appear blank until it is installed.\n"
                                     "Please install it manually from %1% and restart Orca Slicer."),
                                  "https://developer.microsoft.com/microsoft-edge/webview2/"),
                     _L("WebView2 Runtime"), wxOK | wxICON_WARNING);
    }
}
#endif

void GUI_App::init_app_config()
{
	// Profiles for the alpha are stored into the PrusaSlicer-alpha directory to not mix with the current release.
    SetAppName(SLIC3R_APP_KEY);
//	SetAppName(SLIC3R_APP_KEY "-alpha");
//  SetAppName(SLIC3R_APP_KEY "-beta");
//	SetAppDisplayName(SLIC3R_APP_NAME);

	// Set the Slic3r data directory at the Slic3r XS module.
	// Unix: ~/ .Slic3r
	// Windows : "C:\Users\username\AppData\Roaming\Slic3r" or "C:\Documents and Settings\username\Application Data\Slic3r"
	// Mac : "~/Library/Application Support/Slic3r"

    if (data_dir().empty()) {
#ifdef __linux__
        // The same lookup the start-up code performs before GUI_App exists, so both read one file.
        const boost::filesystem::path data_dir_path(default_data_dir());
        migrate_flatpak_legacy_datadir(data_dir_path);
        set_data_dir(data_dir_path.string());
        boost::system::error_code data_dir_ec;
        boost::filesystem::create_directories(data_dir_path, data_dir_ec);
        if (data_dir_ec)
            throw Slic3r::RuntimeError(GUI::format(_u8L("Unable to create the data directory %1%: %2%"),
                                                   data_dir_path.string(), data_dir_ec.message()));
#else
        // Orca: check if data_dir folder exists in application folder use it if it exists
        // Note:wxStandardPaths::Get().GetExecutablePath() return following paths
        // Unix: /usr/local/bin/exename
        // Windows: "C:\Programs\AppFolder\exename.exe"
        // Mac: /Applications/exename.app/Contents/MacOS/exename
        // TODO: have no idea what to do with Linux bundles
        auto _app_folder = boost::filesystem::path(wxStandardPaths::Get().GetExecutablePath().ToUTF8().data()).parent_path();
#ifdef __APPLE__
        // On macOS, the executable is inside the .app bundle.
        _app_folder = _app_folder.parent_path().parent_path().parent_path();
#endif
        boost::filesystem::path app_data_dir_path = _app_folder / "data_dir";
        if (boost::filesystem::exists(app_data_dir_path)) {
            set_data_dir(app_data_dir_path.string());
        }
        else{
            std::string data_dir = wxStandardPaths::Get().GetUserDataDir().ToUTF8().data();
            //BBS create folder if not exists
            boost::filesystem::path data_dir_path(data_dir);
            set_data_dir(data_dir);
            boost::system::error_code data_dir_ec;
            boost::filesystem::create_directories(data_dir_path, data_dir_ec);
            if (data_dir_ec)
                throw Slic3r::RuntimeError(GUI::format(_u8L("Unable to create the data directory %1%: %2%"),
                                                       data_dir_path.string(), data_dir_ec.message()));
        }
#endif

        // Change current dirtory of application

#ifdef _WIN32
    [[maybe_unused]] auto unused_result = _chdir(encode_path((Slic3r::data_dir() + "/log").c_str()).c_str());
#else
    [[maybe_unused]] auto unused_result = chdir(encode_path((Slic3r::data_dir() + "/log").c_str()).c_str());
#endif

    } else {
        m_datadir_redefined = true;
    }

    // start log here
    std::time_t       t        = std::time(0);
    std::tm *         now_time = std::localtime(&t);
    std::stringstream buf;
    buf << std::put_time(now_time, "debug_%a_%b_%d_%H_%M_%S_");
    buf << get_current_pid() << ".log";
    std::string log_filename = buf.str();
#if !BBL_RELEASE_TO_PUBLIC
    set_log_path_and_level(log_filename, command_line_logging_level(5));
#else
    set_log_path_and_level(log_filename, command_line_logging_level(3));
#endif

    BOOST_LOG_TRIVIAL(info) << boost::format("gui mode, Current OrcaSlicer Version %1% build %2%") % SoftFever_VERSION % build_commit_label;

    //BBS: remove GCodeViewer as seperate APP logic
	if (!app_config)
        app_config = new AppConfig();
        //app_config = new AppConfig(is_editor() ? AppConfig::EAppMode::Editor : AppConfig::EAppMode::GCodeViewer);

    m_config_corrupted = false;
	// load settings
	m_app_conf_exists = app_config->exists();
	if (m_app_conf_exists) {
        std::string error = app_config->load();
        if (!error.empty()) {
            // Orca: if the config file is corrupted, we will show a error dialog and create a default config file.
            m_config_corrupted = true;

        }
        // Save orig_version here, so its empty if no app_config existed before this run.
        m_last_config_version = app_config->orig_version();//parse_semver_from_ini(app_config->config_path());
    }
    else {
#ifdef _WIN32
        // update associate files from registry information
        if (is_associate_files(L"3mf")) {
            app_config->set("associate_3mf", "true");
        }
        if (is_associate_files(L"stl")) {
            app_config->set("associate_stl", "true");
        }
        if (is_associate_files(L"step") && is_associate_files(L"stp")) {
            app_config->set("associate_step", "true");
        }
#endif // _WIN32
    }
    // Speed Dial opens on a bare Space from any page by default. Seed the flag so Preferences and the
    // MainFrame shortcut read the same value; an existing config (true or false) is left untouched.
    if (app_config->get("enable_speed_dial").empty())
        app_config->set_bool("enable_speed_dial", true);
    if (app_config->get("mcp_port").empty())
        app_config->set("mcp_port", std::to_string(Mcp::kDefaultPort));
    const unsigned int preference = Slic3r::level_string_to_boost(app_config->get("log_severity_level"));
    set_logging_level(command_line_logging_level(preference));

    // A build with ORCA_PRINTER_COMM_LOG records all printer and cloud traffic, redacted so the
    // capture can be shared.
    PRINTER_COMM_LOG(PrinterCommLogger::instance().initialize(Slic3r::data_dir() + "/log"));
}

// returns true if found newer version and user agreed to use it
bool GUI_App::check_older_app_config(Semver current_version, bool backup)
{
    //BBS: current no need these logic
    return false;
}

void GUI_App::copy_older_config()
{
    preset_bundle->copy_files(m_older_data_dir_path);
}

std::string GUI_App::get_bbl_client_version()
{
    if (BBLNetworkPlugin::instance().get_get_my_token() == nullptr) {
        return "01.10.01.50";
    }
    return VersionInfo::convert_full_version(SLIC3R_VERSION);
}

void GUI_App::on_start_subscribe_again(std::string dev_id)
{
    auto start_subscribe_timer = new wxTimer(this, wxID_ANY);
    Bind(wxEVT_TIMER, [start_subscribe_timer, dev_id](auto& e) {
        start_subscribe_timer->Stop();
        Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
        if (!dev) return;
        MachineObject* obj = dev->get_selected_machine();
        if (!obj) return;

        if ( (dev_id == obj->get_dev_id()) && obj->is_connecting() && obj->subscribe_counter > 0) {
            obj->subscribe_counter--;
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": dev_id=" << obj->get_dev_id();
        }
    }, start_subscribe_timer->GetId());
    start_subscribe_timer->Start(5000, wxTIMER_ONE_SHOT);
}

std::string GUI_App::get_local_models_path()
{
    std::string local_path = "";
    if (data_dir().empty()) {
        return local_path;
    }

    auto models_folder = (boost::filesystem::path(data_dir()) / "models");
    local_path = models_folder.string();

    if (!fs::exists(models_folder)) {
        if (!fs::create_directory(models_folder)) {
            local_path = "";
        }
        BOOST_LOG_TRIVIAL(info) << "create models folder:" << models_folder.string();
    }
    return local_path;
}

void GUI_App::init_single_instance_checker(const std::string &name, const std::string &path)
{
    BOOST_LOG_TRIVIAL(debug) << "init wx instance checker " << name << " "<< path;
    m_single_instance_checker = std::make_unique<wxSingleInstanceChecker>(boost::nowide::widen(name), boost::nowide::widen(path));
}

bool GUI_App::OnInit()
{
    try {
        return on_init_inner();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(fatal) << "OnInit Got Fatal error: " << e.what();
        generic_exception_handle();
        return false;
    }
}

int GUI_App::OnExit()
{
    PRINTER_COMM_LOG(PrinterCommLogger::instance().flush());
    destroy_automation();
    stop_http_server();
    stop_sync_user_preset();
    // Also stopped when the main window closes. Its threads read the app config, which ~GUI_App deletes before the updater.
    if (preset_updater != nullptr)
        preset_updater->stop();
    if (m_startup_cloud_plugin_fetch_thread.joinable())
        m_startup_cloud_plugin_fetch_thread.join();

    {
        const auto media_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(MEDIA_SUSPEND_TIMEOUT_MS);
        if (!suspend_monitor_media(media_deadline))
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": media did not stop before exit";
    }
    const bool native_drained = drain_native_sessions_for_shutdown("GUI_App::OnExit");
    if (m_agent)
        stop_orca_health_check(m_agent);

    if (native_drained) {
        if (m_device_manager) {
            delete m_device_manager;
            m_device_manager = nullptr;
        }

        if (m_user_manager) {
            delete m_user_manager;
            m_user_manager = nullptr;
        }

        // Stop the scanning agents' threads before the cache is cleared, so they do not outlive it.
        // The Bambu plug-in scan is left to the Windows-only stop below.
        if (m_agent)
            m_agent->stop_all_discovery(BBL_PRINTER_AGENT_ID);

        // Clear the printer agent cache before destroying the NetworkAgent.
        // This disconnects all cached agents and releases their shared_ptrs,
        // ensuring clean thread shutdown before the agent is deleted.
        NetworkAgentFactory::clear_printer_agent_cache();

        if (m_agent) {
            // BBS avoid a crash on mac platform: only Windows stops the Bambu plug-in scan here
#ifdef __WINDOWS__
            m_agent->stop_all_discovery();
#endif
            delete m_agent;
            m_agent = nullptr;
        }
    }

    // Orca: clean up encrypted bbl network log file if plugin is used
    // No point to keep them as they are encrypted and can't be used for debugging
    try {
        auto              log_folder  = boost::filesystem::path(data_dir()) / "log";
        const std::string filePattern = R"(debug_network_.*\.log\.enc)";
        std::regex        pattern(filePattern);
        if (boost::filesystem::exists(log_folder)) {
            std::vector<boost::filesystem::path> network_logs;
            for (auto& it : boost::filesystem::directory_iterator(log_folder)) {
                auto temp_path = it.path();
                if (boost::filesystem::is_regular_file(temp_path) && std::regex_match(temp_path.filename().string(), pattern)) {
                    network_logs.push_back(temp_path.filename());
                }
            }
            for (auto f : network_logs) {
                boost::filesystem::remove(f);
            }
        }
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Failed to clean up encrypt bbl network log file";
    }

    return wxApp::OnExit();
}

void GUI_App::CleanUp()
{
    // OnExit() does not run when OnInit() fails, and m_agent is then still set. Stop the check before
    // wxApp::CleanUp() resets wxTheApp, which a result posted from the worker would still be using.
    stop_orca_health_check(m_agent);
    if (m_startup_cloud_plugin_fetch_thread.joinable())
        m_startup_cloud_plugin_fetch_thread.join();
    // Same reason: the automation runtime and the MCP endpoint start before the first startup dialog, so an
    // initialization that failed after them never reaches OnExit().
    destroy_automation();
    wxApp::CleanUp();
}

class wxBoostLog : public wxLog
{
    void DoLogText(const wxString &msg) override {

        BOOST_LOG_TRIVIAL(warning) << msg.ToUTF8().data();
    }
    ~wxBoostLog() override
    {
        // This is a hack. Prevent thread logs from going to wxGuiLog on app quit.
        auto t = wxLog::SetActiveTarget(this);
        wxLog::FlushActive();
        wxLog::SetActiveTarget(t);
    }
};

std::string get_system_info()
{
    std::stringstream out;

    std::string b_start  = "";
    std::string b_end    = "";
    std::string line_end = "\n";

    out << b_start << "Operating System:    " << b_end << wxPlatformInfo::Get().GetOperatingSystemFamilyName() << line_end;
    out << b_start << "System Architecture: " << b_end << wxPlatformInfo::Get().GetBitnessName() << line_end;
    out << b_start <<
#if defined _WIN32
        "Windows Version:     "
#else
        // Hopefully some kind of unix / linux.
        "System Version:      "
#endif
        << b_end << wxPlatformInfo::Get().GetOperatingSystemDescription() << line_end;
    out << b_start << "Total RAM size [MB]: " << b_end << Slic3r::format_memsize_MB(Slic3r::total_physical_memory());

    return out.str();
}

// wx/app-level plugin wiring, kept in one place: subscriptions to plugin
// loader events that drive GUI policy (plugins dialog refresh, network-agent
// registration, plate revalidation). The libslic3r dispatch hooks are NOT
// wired here -- PluginManager::initialize() installs those via
// plugin_hooks::install().
void GUI_App::init_plugin_gui_wiring()
{
    PluginManager& plugin_mgr = PluginManager::instance();

    auto refresh_plugins_dialog = [] {
        if (!wxTheApp)
            return;

        GUI_App* app = &GUI::wxGetApp();
        if (app->is_closing())
            return;

        app->CallAfter([app] { app->update_plugins_dialog(); });
    };

    // why: a newly loaded plugin only adds a selectable agent
    // refresh the dropdown and leave the live agent alone, unless it brought a printer connection
    // the selected preset may be waiting for: plugins load asynchronously and can register their
    // agent after the startup preset is applied
    auto refresh_printer_agent_after_load = [](bool provides_printer_connection)
    {
        if (!wxTheApp)
            return;

        GUI_App* app = &GUI::wxGetApp();
        if (app->is_closing())
            return;

        app->CallAfter([app, provides_printer_connection]
        {
            if (app->is_closing())
                return;

            if (provides_printer_connection) {
                app->switch_printer_agent_if_pending();
                app->refresh_discovery_agents();
            }
            app->refresh_printer_agent_dropdown();
        });
    };

    // why: the unloaded plugin may have been the provider of the live agent
    // re-run selection, where a now-missing agent will be cleared
    // refresh dropdown after
    auto switch_printer_agent_after_unload = [](const std::string&)
    {
        if (!wxTheApp)
            return;

        GUI_App* app = &GUI::wxGetApp();
        if (app->is_closing())
            return;

        app->CallAfter([app] {
            if (app->is_closing())
                return;

            app->switch_printer_agent();
            app->refresh_discovery_agents();
            app->refresh_printer_agent_dropdown();
        });
    };

    plugin_mgr.subscribe_on_unload_callback(PluginHostUi::close_windows_for_plugin);
    Mcp::install_plugin_tool_caller();
    // A plugin loaded again may make tool calls again.
    plugin_mgr.subscribe_on_load_callback([](const std::string& plugin_key) {
        if (wxTheApp != nullptr)
            wxGetApp().CallAfter([plugin_key] {
                if (Mcp::AutomationRuntime* runtime = wxGetApp().automation_if_started())
                    runtime->plugin_loaded(plugin_key);
            });
    });
    plugin_mgr.subscribe_on_unload_callback([](const std::string& plugin_key) {
        PluginOperations::instance().remove_plugin(plugin_key);
        // What the plugin's tool calls left behind (rules, a recording, a held press) ends with it.
        if (wxTheApp != nullptr)
            wxGetApp().CallAfter([plugin_key] {
                if (Mcp::AutomationRuntime* runtime = wxGetApp().automation_if_started())
                    runtime->end_plugin_scope(plugin_key);
            });
    });
    plugin_mgr.subscribe_on_load_callback([refresh_plugins_dialog](const std::string&) { refresh_plugins_dialog(); });
    plugin_mgr.subscribe_on_unload_callback([refresh_plugins_dialog](const std::string&) { refresh_plugins_dialog(); });
    plugin_mgr.subscribe_on_load_callback(NetworkAgentFactory::register_python_plugin);
    plugin_mgr.subscribe_on_unload_callback(NetworkAgentFactory::deregister_python_plugin);
    plugin_mgr.subscribe_on_load_callback([](const std::string& plugin_key) {
        if (wxTheApp == nullptr || wxGetApp().is_closing() || wxGetApp().mainframe == nullptr)
            return;
        wxGetApp().mainframe->plugin_pages().on_plugin_register(plugin_key);
    });
    plugin_mgr.subscribe_on_unload_callback([](const std::string& plugin_key) {
        if (wxTheApp == nullptr || wxGetApp().is_closing() || wxGetApp().mainframe == nullptr)
            return;
        wxGetApp().mainframe->plugin_pages().on_plugin_deregister(plugin_key);
    });
    plugin_mgr.subscribe_on_load_callback([refresh_printer_agent_after_load](const std::string& plugin_key) {
        refresh_printer_agent_after_load(!PluginManager::instance()
                                              .get_plugin_capabilities(plugin_key, PluginCapabilityType::PrinterConnection,
                                                                       /*only_enabled=*/true)
                                              .empty());
    });
    plugin_mgr.subscribe_on_unload_callback(switch_printer_agent_after_unload);
    plugin_mgr.subscribe_on_capability_load_callback(
        [refresh_plugins_dialog, refresh_printer_agent_after_load](const PluginCapabilityId& capability) {
            if (capability.type == PluginCapabilityType::PrinterConnection)
                NetworkAgentFactory::register_python_printer_agent(capability.plugin_key, capability.name);
            refresh_plugins_dialog();
            refresh_printer_agent_after_load(capability.type == PluginCapabilityType::PrinterConnection);
            // A newly loaded capability may satisfy a missing-plugin notification; re-validate the
            // current plate (on the UI thread) so the notification clears once its plugin is available.
            if (wxTheApp && !wxGetApp().is_closing())
                wxGetApp().CallAfter([]() {
                    if (Plater* plater = wxGetApp().plater())
                        plater->revalidate_current_plate_if_plugins_missing();
                });
            if (capability.type == PluginCapabilityType::Pages && wxTheApp && !wxGetApp().is_closing() && wxGetApp().mainframe)
                wxGetApp().mainframe->plugin_pages().on_cap_register(capability);
        });
    plugin_mgr.subscribe_on_capability_unload_callback(
        [refresh_plugins_dialog, switch_printer_agent_after_unload](const PluginCapabilityId& capability) {
            if (capability.type == PluginCapabilityType::PrinterConnection)
                NetworkAgentFactory::deregister_python_printer_agent(capability.plugin_key, capability.name);
            if (capability.type == PluginCapabilityType::Pages && wxTheApp && !wxGetApp().is_closing() && wxGetApp().mainframe)
                wxGetApp().mainframe->plugin_pages().on_cap_deregister(capability);
            refresh_plugins_dialog();
            switch_printer_agent_after_unload(capability.plugin_key);
        });
    // A plugin that finished loading, or went away, can resolve or raise a missing-plugin notice. A fresh
    // load fires no capability-load callback, and nothing above re-checks on unload or disable.
    const auto refresh_missing_plugin_notifications = []() {
        if (wxTheApp == nullptr || wxGetApp().is_closing())
            return;
        wxGetApp().CallAfter([]() {
            if (wxGetApp().is_closing())
                return;
            if (Plater* plater = wxGetApp().plater())
                plater->refresh_missing_plugin_notifications();
        });
    };
    plugin_mgr.subscribe_on_load_callback([refresh_missing_plugin_notifications](const std::string&) { refresh_missing_plugin_notifications(); });
    plugin_mgr.subscribe_on_unload_callback([refresh_missing_plugin_notifications](const std::string&) { refresh_missing_plugin_notifications(); });
    plugin_mgr.subscribe_on_capability_unload_callback(
        [refresh_missing_plugin_notifications](const PluginCapabilityId&) { refresh_missing_plugin_notifications(); });
    // A printer asset pack came or went: redraw the bed, which may refer to it. Callbacks can fire on worker
    // threads, so the redraw runs on the UI thread.
    auto refresh_bed_for_asset_packs = [](bool packs_changed) {
        if (!packs_changed || wxTheApp == nullptr || wxGetApp().is_closing())
            return;
        wxGetApp().CallAfter([]() {
            if (wxGetApp().is_closing() || wxGetApp().plater() == nullptr)
                return;
            wxGetApp().plater()->set_bed_shape();
            // A texture-only change does not mark the canvas dirty, so ask for a frame.
            if (GLCanvas3D* canvas = wxGetApp().plater()->get_current_canvas3D())
                canvas->request_extra_frame();
        });
    };
    plugin_mgr.subscribe_on_load_callback([refresh_bed_for_asset_packs](const std::string& plugin_key) {
        if (wxTheApp == nullptr || wxGetApp().is_closing())
            return;
        PluginResourceTextures::instance().on_plugin_register(plugin_key);
        Slic3r::GUI::bump_texture_library_generation();
        refresh_bed_for_asset_packs(PluginPrinterAssets::instance().on_plugin_register(plugin_key));
    });
    plugin_mgr.subscribe_on_unload_callback([refresh_bed_for_asset_packs](const std::string& plugin_key) {
        if (wxTheApp == nullptr || wxGetApp().is_closing())
            return;
        PluginResourceTextures::instance().on_plugin_deregister(plugin_key);
        Slic3r::GUI::bump_texture_library_generation();
        refresh_bed_for_asset_packs(PluginPrinterAssets::instance().on_plugin_deregister(plugin_key));
    });
    plugin_mgr.subscribe_on_capability_load_callback([refresh_bed_for_asset_packs](const PluginCapabilityId& capability) {
        if (wxTheApp == nullptr || wxGetApp().is_closing())
            return;
        if (capability.type == PluginCapabilityType::ResourceTexture) {
            PluginResourceTextures::instance().on_cap_register(capability);
            Slic3r::GUI::bump_texture_library_generation();
        } else if (capability.type == PluginCapabilityType::ResourcePrinterAsset) {
            refresh_bed_for_asset_packs(PluginPrinterAssets::instance().on_cap_register(capability));
        }
    });
    plugin_mgr.subscribe_on_capability_unload_callback([refresh_bed_for_asset_packs](const PluginCapabilityId& capability) {
        if (wxTheApp == nullptr || wxGetApp().is_closing())
            return;
        if (capability.type == PluginCapabilityType::ResourceTexture) {
            PluginResourceTextures::instance().on_cap_deregister(capability);
            Slic3r::GUI::bump_texture_library_generation();
        } else if (capability.type == PluginCapabilityType::ResourcePrinterAsset) {
            refresh_bed_for_asset_packs(PluginPrinterAssets::instance().on_cap_deregister(capability));
        }
    });
    // Packs already loaded before this wiring, or in tests where no callback fires.
    PluginResourceTextures::instance().initial_sweep();
    Slic3r::GUI::bump_texture_library_generation();
    PluginPrinterAssets::instance().initial_sweep();
}

bool GUI_App::on_init_inner()
{
    wxLog::SetActiveTarget(new wxBoostLog());

#ifdef __APPLE__
    // Override wxWidgets' kAEGetURL handler so orcaslicer:// deep links keep
    // working after the wxWidgets 3.3.2 upgrade on macOS (#13119).
    register_mac_deep_link_handler();
    pause_window_animations_while_screens_sleep();
#endif
#if BBL_RELEASE_TO_PUBLIC
    wxLog::SetLogLevel(wxLOG_Message);
#endif

    ::Label::initSysFont();

    // Register wxInspector plugins for Orca custom controls
    RegisterOrcaInspectorPlugins();

    // Set initialization of image handlers before any UI actions - See GH issue #7469
    wxInitAllImageHandlers();
#ifdef NDEBUG
    wxImage::SetDefaultLoadFlags(0); // ignore waring in release build
#endif

#if defined(_WIN32) && ! defined(_WIN64)
    // BBS: remove 32bit build prompt
    // Win32 32bit build.
#endif // _WIN64

    // Forcing back menu icons under gtk2 and gtk3. Solution is based on:
    // https://docs.gtk.org/gtk3/class.Settings.html
    // see also https://docs.wxwidgets.org/3.0/classwx_menu_item.html#a2b5d6bcb820b992b1e4709facbf6d4fb
    // TODO: Find workaround for GTK4
#if defined(__WXGTK20__) || defined(__WXGTK3__)
    g_object_set (gtk_settings_get_default (), "gtk-menu-images", TRUE, NULL);
#endif

#ifdef __WXGTK3__
    // ORCA: wx sends no DPI change when the text scaling changes (GNOME "Large Text", text scaling factor, Xft.dpi),
    // so text is drawn with the new font resolution while every size stays measured with the old one and gets clipped.
    // Rescale every window as on a DPI change, after GTK has updated the widgets' Pango contexts.
    g_signal_connect(gtk_settings_get_default(), "notify::gtk-xft-dpi", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer) {
        wxGetApp().CallAfter([] {
            if (wxGetApp().is_closing())
                return;
            auto rescale = [](auto* win) {
                win->enable_force_rescale();
                win->WXNotifyDPIChange(win->scale_factor(), win->scale_factor());
            };
            for (wxWindow* win : wxTopLevelWindows) {
                if (win->IsBeingDeleted())
                    continue;
                if (auto* frame = dynamic_cast<DPIFrame*>(win))
                    rescale(frame);
                else if (auto* dialog = dynamic_cast<DPIDialog*>(win))
                    rescale(dialog);
            }
        });
    }), nullptr);
#endif

#if defined(__WXGTK20__) || defined(__WXGTK3__)
    // Suppress harmless GTK critical warnings from the GTK3/wxWidgets interaction.
    // These include widget allocation on hidden widgets, events on unrealized widgets,
    // and style context operations during widget construction (SetBackgroundColour
    // before GTK widget realization).
    g_log_set_handler("Gtk", G_LOG_LEVEL_CRITICAL,
        [](const gchar *log_domain, GLogLevelFlags log_level, const gchar *message, gpointer user_data) {
            if (message && (strstr(message, "gtk_widget_set_allocation") ||
                            strstr(message, "WIDGET_REALIZED_FOR_EVENT") ||
                            strstr(message, "gtk_widget_get_style_context") ||
                            strstr(message, "gtk_style_context_add_provider")))
                return;
            g_log_default_handler(log_domain, log_level, message, user_data);
        }, nullptr);
#endif

#ifdef WIN32
    //BBS set crash log folder
    CBaseException::set_log_folder(data_dir());
#endif

    wxGetApp().Bind(wxEVT_QUERY_END_SESSION, [this](auto & e) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< "received wxEVT_QUERY_END_SESSION";
        if (mainframe) {
            wxCloseEvent e2(wxEVT_CLOSE_WINDOW);
            e2.SetCanVeto(true);
            mainframe->GetEventHandler()->ProcessEvent(e2);
            if (e2.GetVeto()) {
                e.Veto();
                return;
            }
        }
        for (auto d : dialogStack)
            d->EndModal(wxID_ABORT);
    });

#ifdef __APPLE__
    // A quit request from the Dock, a logout or a restart ends with AppKit calling exit() right after this event, so
    // OnExit() and ~GUI_App() never run. Shut the plugins and Python down here as ~GUI_App() does. Left to
    // PluginManager's static destructor, the shutdown locks hook state that has already been destroyed and aborts.
    // Unload the Bambu network plugin too. Its static destructors abort if its agent's threads are still running.
    // Stop the Orca Cloud health check as OnExit() does, so no request is in flight while exit() tears down.
    wxGetApp().Bind(wxEVT_END_SESSION, [this](wxCloseEvent &e) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "received wxEVT_END_SESSION";
        stop_automation();
        stop_sync_user_preset();
        stop_orca_health_check(m_agent);
        // Before the plugin manager and network module go away.
        if (m_startup_cloud_plugin_fetch_thread.joinable())
            m_startup_cloud_plugin_fetch_thread.join();
        {
            const auto media_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(MEDIA_SUSPEND_TIMEOUT_MS);
            if (!suspend_monitor_media(media_deadline))
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << "media did not stop before end session";
        }
        const bool native_drained = drain_native_sessions_for_shutdown("GUI_App::end_session");
        if (native_drained)
            Slic3r::NetworkAgent::unload_network_module();
        Slic3r::PluginManager::instance().shutdown();
        Slic3r::PythonInterpreter::instance().shutdown();
        e.Skip();
    });
#endif

    // Verify resources path
    const wxString resources_dir = from_u8(Slic3r::resources_dir());
    wxCHECK_MSG(wxDirExists(resources_dir), false,
        wxString::Format(_L("Resources path does not exist or is not a directory: %s"), resources_dir));

#ifdef __linux__
    if (! check_old_linux_datadir(GetAppName())) {
        std::cerr << "Quitting, user chose to move their data to new location." << std::endl;
        return false;
    }
#endif

    BOOST_LOG_TRIVIAL(info) << get_system_info();

// initialize label colors and fonts
    init_label_colours();
    init_fonts();
    wxGetApp().Update_dark_mode_flag();
    
#if defined(__WINDOWS__)
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    m_is_arm64 = false;
    if (hKernel32) {
        auto fnIsWow64Process2 = (LPFN_ISWOW64PROCESS2)GetProcAddress(hKernel32, "IsWow64Process2");
        if (fnIsWow64Process2) {
            USHORT processMachine = 0;
            USHORT nativeMachine = 0;
            if (fnIsWow64Process2(GetCurrentProcess(), &processMachine, &nativeMachine)) {
                if (nativeMachine == IMAGE_FILE_MACHINE_ARM64) {//IMAGE_FILE_MACHINE_ARM64
                    m_is_arm64 = true;
                }
                BOOST_LOG_TRIVIAL(info) << boost::format("processMachine architecture %1%, nativeMachine %2% m_is_arm64 %3%")%(int)(processMachine) %(int) nativeMachine %m_is_arm64;
            }
            else {
                BOOST_LOG_TRIVIAL(info) << boost::format("IsWow64Process2 failed, set m_is_arm64 to %1%") %m_is_arm64;
            }
        }
        else {
            BOOST_LOG_TRIVIAL(info) << boost::format("can not find IsWow64Process2, set m_is_arm64 to %1%") %m_is_arm64;
        }
    }
    else {
        BOOST_LOG_TRIVIAL(info) << boost::format("can not find kernel32, set m_is_arm64 to %1%") %m_is_arm64;
    }
#endif
    // Enable this to get the default Win32 COMCTRL32 behavior of static boxes.
//    wxSystemOptions::SetOption("msw.staticbox.optimized-paint", 0);
    // Enable this to disable Windows Vista themes for all wxNotebooks. The themes seem to lead to terrible
    // performance when working on high resolution multi-display setups.
//    wxSystemOptions::SetOption("msw.notebook.themed-background", 0);

//     Slic3r::debugf "wxWidgets version %s, Wx version %s\n", wxVERSION_STRING, wxVERSION;
    // The command catalog, before anything that runs or lists a command: the automation runtime below and the
    // Speed Dial's action registry. Then the Python scripts setting's value in force, before the endpoint opens and
    // the command line's run starts, so that app_state and the first script read it. Each value in force is the
    // preference, or the command line's flag (--cad, --unrestricted-scripts). The CAD feature's is read here from the
    // config and the launch parameters, since is_enable_cad_feature() is in a CAD build only.
    const bool cad_in_force = app_config->get_bool("enable_cad_feature") || (init_params != nullptr && init_params->cad);
    NativeCommands::build({is_editor() && cad_in_force, is_editor()});
    Mcp::set_python_scripts_for_run(init_params != nullptr && init_params->unrestricted_scripts);
    Mcp::apply_python_scripts_setting(*app_config);

    // The MCP endpoint opens before the first startup dialog (the TLS prompt below, the setup wizard)
    // so an agent can see and answer it; tools that need the main window report not-ready until
    // post_init() has run. A --run alone starts the runtime without the endpoint.
    if (init_params != nullptr) {
        if (init_params->mcp.enable || app_config->get_bool("mcp_enabled"))
            open_mcp_endpoint();
        if (!init_params->mcp.run_file.empty())
            if (Mcp::AutomationRuntime* runtime = automation())
                Mcp::start_launch_run(*runtime, init_params->mcp);
    }
    if (is_editor()) {
        std::string msg = Slic3r::Http::tls_global_init();
        std::string ssl_cert_store = app_config->get("tls_accepted_cert_store_location");
        bool ssl_accept = app_config->get("tls_cert_store_accepted") == "yes" && ssl_cert_store == Slic3r::Http::tls_system_cert_store();

        if (!msg.empty() && !ssl_accept) {
            RichMessageDialog
                dlg(nullptr,
                    wxString::Format(_L("%s\nDo you want to continue?"), msg),
                    "OrcaSlicer", wxICON_QUESTION | wxYES_NO);
            dlg.ShowCheckBox(_L("Remember my choice"));
            if (dlg.ShowModal() != wxID_YES) return false;

            app_config->set("tls_cert_store_accepted",
                dlg.IsCheckBoxChecked() ? "yes" : "no");
            app_config->set("tls_accepted_cert_store_location",
                dlg.IsCheckBoxChecked() ? Slic3r::Http::tls_system_cert_store() : "");
        }
    }

    // !!! Initialization of UI settings as a language, application color mode, fonts... have to be done before first UI action.
    // Like here, before the show InfoDialog in check_older_app_config()

    // If load_language() fails, the application closes.
    load_language(wxString(), true);
#ifdef _MSW_DARK_MODE

#ifndef __WINDOWS__
    // The label colours and the dark mode flag were set above from the saved mode. When the system theme
    // differs from it, refresh them, or dialogs that map their colours stay in the old mode for this session.
    const bool saved_dark_mode = dark_mode();
    wxSystemAppearance app = wxSystemSettings::GetAppearance();
    GUI::wxGetApp().app_config->set("dark_color_mode", app.IsDark() ? "1" : "0");
    GUI::wxGetApp().app_config->save();
    if (dark_mode() != saved_dark_mode) {
        init_label_colours();
        Update_dark_mode_flag();
    }
#endif // __APPLE__


    bool init_dark_color_mode = dark_mode();
    bool init_sys_menu_enabled = app_config->get("sys_menu_enabled") == "1";
#ifdef __WINDOWS__
     // Inform wxWidgets 3.3's dark mode system so it tracks NppDarkMode's state.
     // Must be called before NppDarkMode::InitDarkMode() so that NppDarkMode's
     // SetPreferredAppMode(ForceDark) overrides the AllowDark state set here.
     // Orca: todo switch to native dark mode support in wxWidgets and remove NppDarkMode
     MSWEnableDarkMode(DarkMode_Auto);
     NppDarkMode::InitDarkMode(init_dark_color_mode, init_sys_menu_enabled);
#endif // __WINDOWS__

#endif


#ifdef _MSW_DARK_MODE
    // app_config can be updated in check_older_app_config(), so check if dark_color_mode and sys_menu_enabled was changed
    if (bool new_dark_color_mode = dark_mode();
        init_dark_color_mode != new_dark_color_mode) {

#ifdef __WINDOWS__
        NppDarkMode::SetDarkMode(new_dark_color_mode);
#endif // __WINDOWS__

        init_label_colours();
        //update_label_colours_from_appconfig();
    }
    if (bool new_sys_menu_enabled = app_config->get("sys_menu_enabled") == "1";
        init_sys_menu_enabled != new_sys_menu_enabled) {
#ifdef __WINDOWS__
        NppDarkMode::SetSystemMenuForApp(new_sys_menu_enabled);
#endif
    }
#endif

    // Orca: we allow user to pin the version of plugin, so we don't need to remove old networking plugins when the app version is updated
    //
    // if (m_last_config_version) {
    //     int last_major = m_last_config_version->maj();
    //     int last_minor = m_last_config_version->min();
    //     int last_patch = m_last_config_version->patch()/100;
    //     std::string studio_ver = SLIC3R_VERSION;
    //     int cur_major = atoi(studio_ver.substr(0,2).c_str());
    //     int cur_minor = atoi(studio_ver.substr(3,2).c_str());
    //     int cur_patch = atoi(studio_ver.substr(6,2).c_str());
    //     BOOST_LOG_TRIVIAL(info) << boost::format("last app version {%1%.%2%.%3%}, current version {%4%.%5%.%6%}")
    //         %last_major%last_minor%last_patch%cur_major%cur_minor%cur_patch;
    //     if ((last_major != cur_major)
    //         ||(last_minor != cur_minor)
    //         ||(last_patch != cur_patch)) {
    //         remove_old_networking_plugins();
    //     }
    // }

    //Orca: write OrcaSlicer version
    if(app_config->get("version") != SoftFever_VERSION) {
        app_config->set("version", SoftFever_VERSION);
    }

    // Orca: use wxWeakRef to provent wild pointer.
    wxWeakRef<SplashScreen> scrn = nullptr;
    if (app_config->get("show_splash_screen") == "true") {
        // Detect position (display) to show the splash screen
        // Now this position is equal to the mainframe position
        wxPoint splashscreen_pos = wxDefaultPosition;
        if (app_config->has("window_mainframe")) {
            auto metrics = WindowMetrics::deserialize(app_config->get("window_mainframe"));
            if (metrics)
                splashscreen_pos = metrics->get_rect().GetPosition();
        }

        BOOST_LOG_TRIVIAL(info) << "begin to show the splash screen...";
        //BBS use BBL splashScreen
        const wxSize splash_size = wxWindow::FromDIP(wxSize(480, 480), nullptr);
        SplashArt    art;
        art.logo                        = splash_logo(splash_logo_key(), splash_size);
        art.palette.background          = StateColor::darkModeColorFor(wxColour("#FFFFFF"));
        art.palette.text                = StateColor::darkModeColorFor(wxColour("#6B6A6A"));
        art.palette.progress_background = StateColor::darkModeColorFor(wxColour("#DFDFDF"));
        art.palette.progress            = StateColor::darkModeColorFor(wxColour("#009688"));
        art.version_text                = wxString::FromUTF8(GUI_App::format_display_version());
        art.action_text                 = _L("Loading configuration") + dots;
        art.version_font                = Label::Body_16;
        art.action_font                 = Label::Body_16;
        art.scaler                      = &splash_scale_font;
        art.progress_h                  = 6;
        scrn = new SplashScreen(splash_size, art, splashscreen_pos);
        wxYield();
        scrn->SetText(_L("Loading configuration") + dots, 5);
    }

    BOOST_LOG_TRIVIAL(info) << "loading systen presets...";
    preset_bundle = new PresetBundle();

    // just checking for existence of Slic3r::data_dir is not enough : it may be an empty directory
    // supplied as argument to --datadir; in that case we should still run the wizard
    preset_bundle->setup_directories();

    // The folder the user copies environment maps to, read by Ops::env_map_files(). The app runs without it.
    boost::system::error_code env_maps_ec;
    boost::filesystem::create_directory(boost::filesystem::path(data_dir()) / "env_maps", env_maps_ec);
    if (env_maps_ec)
        BOOST_LOG_TRIVIAL(warning) << "Unable to create the env_maps folder: " << env_maps_ec.message();

    if (m_init_app_config_from_older)
        copy_older_config();

    if (is_editor()) {
#ifdef __WXMSW__
        if (app_config->get("associate_3mf") == "true")
            associate_files(L"3mf");
        if (app_config->get("associate_stl") == "true")
            associate_files(L"stl");
        if (app_config->get("associate_step") == "true") {
            associate_files(L"step");
            associate_files(L"stp");
        }
        associate_url(L"orcaslicer");

        if (app_config->get("associate_gcode") == "true")
            associate_files(L"gcode");
#endif // __WXMSW__

        preset_updater = new PresetUpdater();
        // The updater's paths depend on where the app is installed: the helper writes into
        // <cache>/downloads/<install id>. Set them before anything reads them, or the
        // readiness check below looks in the shared directory and never finds the artifact
        // a previous session downloaded.
        set_updater_paths();
#ifdef _WIN32
        // The first extraction after an update copies the helper and the libraries it
        // imports. None of that needs the UI thread, so do it while the window is coming
        // up; the update paths take the result. Later starts find the copy in place.
        try {
            // The paths are captured: the cache directory globals are set again later
            // on the UI thread, and the worker must not read them while that happens.
            const std::string updater_exe   = app_exe_path();
            const std::string updater_cache = updater_helper_dir();
            m_updater_helper_future        = std::async(std::launch::async, [updater_exe, updater_cache] {
                return extract_updater_helper_from(fs::path(updater_exe).parent_path(), fs::path(updater_cache));
            });
        } catch (const std::exception& e) {
            // The paths below extract it themselves; the background copy is only a head start.
            BOOST_LOG_TRIVIAL(warning) << "Could not prepare the updater helper in the background: " << e.what();
        }
#endif
        Bind(EVT_SLIC3R_VERSION_ONLINE, [this](const wxCommandEvent& evt) {
            // The dialog is modal and owns the candidate it shows, but queued events still
            // run in its nested loop: one queued before it opened must not clear it.
            if (this->plater_ == nullptr || !m_update_candidate.available || m_update_dialog_open)
                return;

            // Readiness needs the helper's verified marker, not just the artifact's name:
            // fetch_artifact() renames before it verifies.
            const bool in_app = can_install_in_app(m_update_candidate, current_install_flavour());
            const bool ready  = in_app && download_is_verified(updater_download_dir(), m_update_candidate.asset.name,
                                                               m_update_candidate.asset.digest,
                                                               m_update_candidate.asset.size);

            UpdateRequest request;
            request.available      = m_update_candidate.available;
            request.skipped        = update_is_skipped(m_update_candidate, app_config->get("skip_version"));
            request.user_initiated = evt.GetInt() != 0;
            request.download_ready = ready;
            request.downgrade      = m_update_candidate.is_downgrade;
            request.same_version   = m_update_candidate.same_version;

            switch (update_action(request)) {
            case UpdateAction::None:
                // Skip means "do not tell me about this build", so a cached artifact of a
                // skipped candidate goes too. A manual check of a skipped version still reaches
                // the dialog through Prefetch or NotifyReady.
                BOOST_LOG_TRIVIAL(info) << "Update " << m_update_candidate.version_label << ": nothing to do";
                if (request.skipped)
                    drop_cached_update(m_update_candidate.asset.name);
                clear_update_candidate();
                return;
            case UpdateAction::NotifyReady:
                // A click deserves an immediate answer; the automatic check posts the
                // persistent notification instead.
                if (request.user_initiated)
                    show_update_dialog();
                else
                    notify_update_ready();
                return;
            case UpdateAction::Prefetch:
                // A click is answered at once: the dialog's install starts the helper, which
                // downloads whatever is not cached yet.
                if (request.user_initiated) {
                    show_update_dialog();
                    return;
                }
                // The automatic check never shows a dialog: it downloads quietly and the
                // notification follows once the artifact is verified.
                if (!in_app || !prefetch_update()) {
                    // A flavour that cannot install in place, or a helper that could not even
                    // start: offer the release through the dialog instead, or the user would
                    // never hear of it and could not skip it.
                    notify_update_ready(false);
                    return;
                }
                BOOST_LOG_TRIVIAL(info) << "Update " << m_update_candidate.version_label << ": downloading in the background";
                start_update_ready_timer();
                return;
            }
            });

        Bind(EVT_SHOW_NO_NEW_VERSION, [](const wxCommandEvent& evt) {
            wxString msg = _L("This is the newest version.");
            InfoDialog dlg(nullptr, _L("Info"), msg);
            dlg.ShowModal();
        });

        Bind(EVT_SHOW_DIALOG, [this](const wxCommandEvent& evt) {
            wxString msg = evt.GetString();
            InfoDialog dlg(this->mainframe, _L("Info"), msg);
            dlg.Bind(wxEVT_DESTROY, [this](auto& e) {
                m_info_dialog_content = wxEmptyString;
            });
            dlg.ShowModal();
        });
    }
    else {
#ifdef __WXMSW__
        if (app_config->get("associate_gcode") == "true")
            associate_files(L"gcode");
#endif // __WXMSW__
    }

    // Suppress the '- default -' presets.
    preset_bundle->set_default_suppressed(true);

    preset_bundle->backup_user_folder();

    Bind(EVT_UPDATE_MACHINE_LIST, &GUI_App::on_update_machine_list, this);
    Bind(EVT_USER_LOGIN, &GUI_App::on_user_login, this);
    Bind(EVT_USER_LOGIN_HANDLE, &GUI_App::on_user_login_handle, this);
    Bind(EVT_CHECK_PRIVACY_VER, &GUI_App::on_check_privacy_update, this);
    Bind(EVT_CHECK_PRIVACY_SHOW, &GUI_App::show_check_privacy_dlg, this);

    Bind(EVT_SHOW_IP_DIALOG, &GUI_App::show_ip_address_enter_dialog_handler, this);



    // Orca: select network plugin version based on configured version string
    std::string configured_version = app_config->get_network_plugin_version();
    BOOST_LOG_TRIVIAL(info) << "Network plugin mode: "
        << (use_legacy_network_plugin() ? ("legacy (version: " + std::string(BAMBU_NETWORK_AGENT_VERSION_LEGACY) + ")") : ("modern (version: " + configured_version + ")"));
    // Force legacy network plugin if debugger attached
    // See https://github.com/bambulab/BambuStudio/issues/6726
    /* if (!NetworkAgent::use_legacy_network) {
        bool debugger_attached = false;
#if defined(__WINDOWS__)
        debugger_attached = IsDebuggerPresent();
#elif defined(__WXOSX__) || defined(__linux__)
        debugger_attached = is_debugger_present();
#endif
        if (debugger_attached) {
            NetworkAgent::use_legacy_network = true;
            wxMessageBox("Force using legacy bambu networking plugin because debugger is attached! If the app terminates itself immediately, please delete installed plugin and try again!");
        }
    } */


    if (scrn) {
        scrn->SetText(_L("Loading Plugins") + dots, 20);
        wxYield();
    }

    // initialize() installs the libslic3r hooks (capability resolver, slicing-pipeline dispatcher)
    // through plugin_hooks::install(), so per-capability wiring does not belong here.
    PluginManager& plugin_mgr = PluginManager::instance();
    plugin_mgr.initialize();

    // Set cloud plugin directory from previous session so cloud-installed
    // plugins are discovered even before the network agent is ready.
    const std::string preset_folder = app_config->get("preset_folder");
    if (!preset_folder.empty()) {
        plugin_mgr.set_cloud_user(preset_folder);
    }

    plugin_mgr.discover_plugins(false, true);

    init_plugin_gui_wiring();

    // Subscribe to the plugin loader and enumerate current actions (UI thread, once).
    m_action_registry->init();

    copy_network_if_available();
    on_init_network();

    if (m_agent)
        plugin_mgr.set_cloud_agent(std::dynamic_pointer_cast<OrcaCloudServiceAgent>(m_agent->get_cloud_agent()));

    if (m_agent && m_agent->is_user_login()) {
        enable_user_preset_folder(true);
        const std::string cloud_user_id = m_agent->get_user_id();
        plugin_mgr.set_cloud_user(cloud_user_id);
        // Sync cloud plugin metadata off the UI thread; the network round trips took ~2 s of startup.
        m_startup_cloud_plugin_fetch_thread = Slic3r::create_thread([this, cloud_user_id] {
            std::vector<std::string> not_found, unauthorized;
            try {
                PluginManager::instance().fetch_plugins_from_cloud(&not_found, &unauthorized);
            } catch (const std::exception& ex) {
                BOOST_LOG_TRIVIAL(error) << "Startup cloud plugin fetch failed: " << ex.what();
                return;
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "Startup cloud plugin fetch failed";
                return;
            }
            auto report = [this, cloud_user_id, not_found = std::move(not_found), unauthorized = std::move(unauthorized)] {
                if (is_closing())
                    return;
                if (m_plugins_dlg)
                    m_plugins_dlg->update_plugin_dialog_ui();
                Plater* plater = this->plater();
                if (plater == nullptr || m_agent == nullptr || !m_agent->is_user_login() ||
                    m_agent->get_user_id() != cloud_user_id)
                    return; // logged out or switched account meanwhile
                for (const auto& uuid : not_found) {
                    plater->get_notification_manager()->push_notification(
                        NotificationType::CustomNotification,
                        NotificationManager::NotificationLevel::RegularNotificationLevel,
                        format(_L("Plugin %s is no longer available."), uuid));
                }
                for (const auto& uuid : unauthorized) {
                    plater->get_notification_manager()->push_notification(
                        NotificationType::CustomNotification,
                        NotificationManager::NotificationLevel::RegularNotificationLevel,
                        format(_L("Plugin %s access is unauthorized."), uuid));
                }

                // If the fetch finished before the plater existed, PluginManager could not deliver
                // its update notice. Deliver it here from post_init(). update_available is only set
                // by a successful fetch, so this remains success-only, and reading it now keeps the
                // notice fresh if updates were installed while the report was deferred.
                NotificationManager* notifications = plater->get_notification_manager();
                if (notifications != nullptr &&
                    !notifications->has_notification_of_type(NotificationType::OrcaCloudPluginUpdateAvailable)) {
                    const std::vector<PluginDescriptor> descriptors = PluginManager::instance().get_plugin_descriptors();
                    const bool has_update = std::any_of(descriptors.begin(), descriptors.end(),
                                                        [](const PluginDescriptor& descriptor) { return descriptor.has_update_available(); });
                    if (has_update)
                        notifications->push_notification(NotificationType::OrcaCloudPluginUpdateAvailable);
                }
            };
            // This can run in a splash wxYield() before the main window exists.
            CallAfter([this, report = std::move(report)]() mutable {
                if (m_post_initialized)
                    report();
                else
                    m_startup_cloud_report = std::move(report);
            });
        });
    } else {
        enable_user_preset_folder(false);
        plugin_mgr.set_cloud_user("");
    }

    // BBS if load user preset failed
    // Let the libslic3r know the callback, which will translate messages on demand.
    // Installed before the presets load so that their load errors are translated too.
    Slic3r::I18N::set_translate_callback(libslic3r_translate_callback);

    //if (loaded_preset_result != 0) {
        try {
            // Enable all substitutions (in both user and system profiles), but log the substitutions in user profiles only.
            // If there are substitutions in system profiles, then a "reconfigure" event shall be triggered, which will force
            // installation of a compatible system preset, thus nullifying the system preset substitutions.
            if (scrn) { scrn->SetText(_L("Loading printer & filament profiles") + dots, 30); wxYield(); }
            init_params->preset_substitutions = preset_bundle->load_presets(*app_config, ForwardCompatibilitySubstitutionRule::EnableSystemSilent);
        }
        catch (const std::exception& ex) {
            show_error(nullptr, ex.what());
        }
    //}

    // Register installed vendor models on the GUI thread. Model reports from workers only do a
    // registry lookup; they never touch wx or the preset bundle.
    if (preset_bundle)
        DevPrinterConfigUtil::set_installed_printer_models(*preset_bundle);

#ifdef WIN32
    register_win32_device_notification_event();
#endif // WIN32

#if defined(__WXGTK__) && wxHAS_EGL
    // Configure GL backend before any wxGLCanvas is created.
    // On X11, prefer GLX for maximum driver compatibility.
    // On Wayland, EGL is used by default (only option).
    if (Slic3r::GUI::is_running_on_x11()) {
        wxGLCanvas::PreferGLX();
        BOOST_LOG_TRIVIAL(info) << "X11 detected, using GLX for OpenGL context";
    } else if (Slic3r::GUI::is_running_on_wayland()) {
        BOOST_LOG_TRIVIAL(info) << "Wayland detected, using EGL for OpenGL context";
    } else {
        BOOST_LOG_TRIVIAL(warning) << "Unknown display backend, defaulting to EGL";
    }
#endif

    if (scrn) {
        const auto scrn_txt = _L("Creating main window") + dots;
        scrn->SetText(scrn_txt, 70);
        wxYield();
    }
    BOOST_LOG_TRIVIAL(info) << "create the main window";
    mainframe = new MainFrame();
    // The first render can happen as soon as the frame is shown, before the queued
    // new_project() sets the same view.
    plater_->get_camera().select_view("topfront");
    plater_->get_camera().requires_zoom_to_bed = true;
    if (is_editor()) {
        if (starts_on_prepare()) {
            mainframe->select_tab(TAB_ID_PREPARE);
        } else {
            mainframe->select_tab(TAB_ID_HOME);
        }
    }

    sidebar().obj_list()->init();
    //sidebar().aux_list()->init_auxiliary();

//     update_mode(); // !!! do that later
    SetTopWindow(mainframe);

    plater_->init_notification_manager();

    m_printhost_job_queue.reset(new PrintHostJobQueue(mainframe->printhost_queue_dlg()));

    if (is_gcode_viewer()) {
        mainframe->update_layout();
        if (plater_ != nullptr)
            // ensure the selected technology is ptFFF
            plater_->set_printer_technology(ptFFF);
    }
    else {
        if (scrn) { scrn->SetText(_L("Loading current preset") + dots, 85); wxYield(); }
        load_current_presets();
    }

    if (plater_ != nullptr) {
        plater_->reset_project_dirty_initial_presets();
        plater_->update_project_dirty_from_presets();
        plater_->get_partplate_list().set_filament_count(preset_bundle->filament_presets.size());
    }

    // Plugin code runs on the load thread and may read the presets, so start the loads only once
    // the presets are loaded and selected.
    for (const std::string& plugin_key : plugin_mgr.get_enabled_plugin_keys()) {
        if (!plugin_mgr.is_plugin_loaded(plugin_key)) {
            plugin_mgr.load_plugin(plugin_key, false);
            BOOST_LOG_TRIVIAL(info) << "Auto-loading plugin on startup: " << plugin_key;
        }
    }

    // BBS:
#ifdef __WINDOWS__
    mainframe->topbar()->SaveNormalRect();
#endif
    if (scrn) { scrn->SetText(_L("Showing main window") + dots, 95); wxYield(); }
    mainframe->Show(true);
    // Close the splash now that the main UI is visible.
    if (scrn) { scrn->SetText(_L("Showing main window") + dots, 100); scrn->Destroy(); scrn = nullptr; }
    BOOST_LOG_TRIVIAL(info) << "main frame firstly shown";

//#if BBL_HAS_FIRST_PAGE
    //BBS: set tp3DEditor firstly
    /*plater_->canvas3D()->enable_render(false);
    mainframe->select_tab(size_t(MainFrame::tp3DEditor));
    scrn->SetText(_L("Loading Opengl resourses..."));
    plater_->select_view_3D("3D");
    //BBS init the opengl resource here
    Size canvas_size = plater_->canvas3D()->get_canvas_size();
    wxGetApp().imgui()->set_display_size(static_cast<float>(canvas_size.get_width()), static_cast<float>(canvas_size.get_height()));
    wxGetApp().init_opengl();
    plater_->canvas3D()->init();
    wxGetApp().imgui()->new_frame();
    plater_->canvas3D()->enable_render(true);
    plater_->canvas3D()->render();
    if (is_editor())
        mainframe->select_tab(size_t(0));*/
//#else
    //plater_->trigger_restore_project(1);
//#endif

    obj_list()->set_min_height();

    update_mode(); // update view mode after fix of the object_list size

#ifdef __APPLE__
   other_instance_message_handler()->bring_instance_forward();
#endif //__APPLE__

    Bind(EVT_HTTP_ERROR, &GUI_App::on_http_error, this);


    Bind(wxEVT_IDLE, [this](wxIdleEvent& event)
    {
        // The handlers bound before this one, such as the MCP inspector's, need the event too.
        event.Skip();

        bool curr_studio_active = this->is_studio_active();
        if (m_studio_active != curr_studio_active) {
            if (curr_studio_active) {
                BOOST_LOG_TRIVIAL(info) << "studio is active, start to subscribe";
                if (m_agent) {
                    json j = json::object();
                    m_agent->start_subscribe("app");
                }
            } else {
                BOOST_LOG_TRIVIAL(info) << "studio is inactive, stop to subscribe";
                if (m_agent) {
                    json j = json::object();
                    m_agent->stop_subscribe("app");
                }
            }
            m_studio_active = curr_studio_active;
        }


        if (! plater_)
            return;

        // BBS
        //this->obj_manipul()->update_if_dirty();

        //use m_post_initialized instead
        //static bool update_gui_after_init = true;

        // An ugly solution to GH #5537 in which GUI_App::init_opengl (normally called from events wxEVT_PAINT
        // and wxEVT_SET_FOCUS before GUI_App::post_init is called) wasn't called before GUI_App::post_init and OpenGL wasn't initialized.
//#ifdef __linux__
//        if (!m_post_initialized && m_opengl_initialized) {
//#else
        if (!m_post_initialized && !m_adding_script_handler) {
//#endif
            m_post_initialized = true;
#ifdef WIN32
            this->mainframe->register_win32_callbacks();
#endif
            this->post_init();

            update_publish_status();
        }

        if (m_post_initialized && app_config->dirty() && app_config->save_due())
            app_config->save();

    });

    m_idle_memory_trim_timer = new wxTimer();
    m_idle_memory_trim_timer->Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (m_post_initialized && this->input_idle_ms() >= 10000) {
            if (!plater_ || !plater_->is_slicing_any()) {
                Slic3r::trim_process_memory();
            }
        }
    });
    m_idle_memory_trim_timer->Start(30000);

    m_initialized = true;

    flush_logs();

    BOOST_LOG_TRIVIAL(info) << "finished the gui app init";
    if (m_config_corrupted) {
        m_config_corrupted = false;
        show_error(nullptr,
                   _u8L(
                       "The OrcaSlicer configuration file may be corrupted and cannot be parsed.\nOrcaSlicer has attempted to recreate the "
                       "configuration file.\nPlease note, application settings will be lost, but printer profiles will not be affected."));
    }
    return true;
}

void GUI_App::copy_network_if_available()
{
    if (app_config->get("update_network_plugin") != "true")
        return;

    bool had_cache = false;
    bool installed = install_network_plugin_from_ota(had_cache);
    // Success consumes the cache and a missing cache leaves nothing to do; only a
    // failed copy keeps the flag so the install is retried on the next launch.
    if (installed || !had_cache)
        app_config->set("update_network_plugin", "false");
}

// Installs the OTA-downloaded plug-in files from ota/plugins into the plugins folder
// (network library under its versioned name, and the configured version updated to
// match). Returns true when everything was installed; had_cache reports whether a
// usable download was present at all.
bool GUI_App::install_network_plugin_from_ota(bool& had_cache)
{
    had_cache = false;

    std::string data_dir_str = data_dir();
    boost::filesystem::path data_dir_path(data_dir_str);
    auto plugin_folder = data_dir_path / "plugins";
    auto cache_folder = data_dir_path / "ota" / "plugins";
    std::string changelog_file = cache_folder.string() + "/network_plugins.json";

    std::string cached_version;
    if (boost::filesystem::exists(changelog_file)) {
        try {
            boost::nowide::ifstream ifs(changelog_file);
            json j;
            ifs >> j;
            if (j.contains("version"))
                cached_version = j["version"];
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": cached_version = " << cached_version;
        } catch (nlohmann::detail::parse_error& err) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": parse " << changelog_file << " failed: " << err.what();
        }
    }

    if (cached_version.empty()) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": no version found in changelog, nothing to install";
        return false;
    }
    had_cache = true;

    std::string network_library, player_library, live555_library, network_library_dst, player_library_dst, live555_library_dst;
#if defined(_MSC_VER) || defined(_WIN32)
    network_library = cache_folder.string() + "/bambu_networking.dll";
    player_library = cache_folder.string() + "/BambuSource.dll";
    live555_library = cache_folder.string() + "/live555.dll";
    network_library_dst = plugin_folder.string() + "/" + std::string(BAMBU_NETWORK_LIBRARY) + "_" + cached_version + ".dll";
    player_library_dst = plugin_folder.string() + "/BambuSource.dll";
    live555_library_dst = plugin_folder.string() + "/live555.dll";
#elif defined(__WXMAC__)
    network_library = cache_folder.string() + "/libbambu_networking.dylib";
    player_library = cache_folder.string() + "/libBambuSource.dylib";
    live555_library = cache_folder.string() + "/liblive555.dylib";
    network_library_dst = plugin_folder.string() + "/lib" + std::string(BAMBU_NETWORK_LIBRARY) + "_" + cached_version + ".dylib";
    player_library_dst = plugin_folder.string() + "/libBambuSource.dylib";
    live555_library_dst = plugin_folder.string() + "/liblive555.dylib";
#else
    network_library = cache_folder.string() + "/libbambu_networking.so";
    player_library = cache_folder.string() + "/libBambuSource.so";
    live555_library = cache_folder.string() + "/liblive555.so";
    network_library_dst = plugin_folder.string() + "/lib" + std::string(BAMBU_NETWORK_LIBRARY) + "_" + cached_version + ".so";
    player_library_dst = plugin_folder.string() + "/libBambuSource.so";
    live555_library_dst = plugin_folder.string() + "/liblive555.so";
#endif

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": checking network_library " << network_library << ", player_library " << player_library;
    if (!boost::filesystem::exists(plugin_folder)) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": create directory " << plugin_folder.string();
        boost::filesystem::create_directory(plugin_folder);
    }

    // Replace a destination even while the running process still maps it: an in-use
    // file cannot be deleted or overwritten on Windows, but it can be renamed aside;
    // the stale ".old" copy is swept on the next launch (see on_init_network).
    auto install_file = [](const std::string& src, const std::string& dst) -> bool {
        boost::system::error_code ec;
        if (boost::filesystem::exists(dst, ec)) {
            boost::filesystem::remove(dst, ec);
            if (ec) {
                boost::filesystem::path aside(dst);
                aside += ".old";
                boost::system::error_code ec2;
                boost::filesystem::remove(aside, ec2);
                boost::filesystem::rename(dst, aside, ec2);
                if (ec2) {
                    BOOST_LOG_TRIVIAL(error) << "install_network_plugin_from_ota: cannot replace in-use file " << dst << ": " << ec2.message();
                    return false;
                }
            }
        }
        std::string error_message;
        CopyFileResult cfr = copy_file(src, dst, error_message, false);
        if (cfr != CopyFileResult::SUCCESS) {
            BOOST_LOG_TRIVIAL(error) << "install_network_plugin_from_ota: copying " << src << " failed(" << cfr << "): " << error_message;
            return false;
        }
        static constexpr const auto perms = fs::owner_read | fs::owner_write | fs::group_read | fs::others_read;
        fs::permissions(dst, perms);
        boost::filesystem::remove(src, ec);
        return true;
    };

    if (boost::filesystem::exists(network_library)) {
        if (!install_file(network_library, network_library_dst))
            return false;
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Copying network library from " << network_library << " to " << network_library_dst << " successfully.";

        app_config->set_network_plugin_version(cached_version);
        app_config->save();
    }

    if (boost::filesystem::exists(player_library)) {
        if (!install_file(player_library, player_library_dst))
            return false;
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Copying player library from " << player_library << " to " << player_library_dst << " successfully.";
    }

    if (boost::filesystem::exists(live555_library)) {
        if (!install_file(live555_library, live555_library_dst))
            return false;
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Copying live555 library from " << live555_library << " to " << live555_library_dst << " successfully.";
    }
    // All cached files consumed - drop the whole ota/plugins cache folder.
    try {
        if (boost::filesystem::exists(cache_folder))
            fs::remove_all(cache_folder);
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": failed to remove the plugin cache folder " << cache_folder.string();
    }
    return true;
}

bool GUI_App::on_init_network(bool try_backup)
{
    // Clean up stale ".old" files left by install_plugin() when it had to rename an in-use
    // DLL aside (see the rename-aside path in install_plugin). This runs before the plug-in
    // is (re)loaded - at startup nothing is mapped yet, and on a hot reload the previous
    // module has already been unloaded - so the previously locked files can now be removed.
    {
        boost::filesystem::path plugin_folder = boost::filesystem::path(data_dir()) / "plugins";
        boost::system::error_code ec;
        if (boost::filesystem::is_directory(plugin_folder, ec)) {
            for (boost::filesystem::directory_iterator it(plugin_folder, ec), end; !ec && it != end; it.increment(ec)) {
                if (it->path().extension() == ".old") {
                    boost::system::error_code rm_ec;
                    boost::filesystem::remove(it->path(), rm_ec);
                    if (rm_ec)
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": could not remove stale " << it->path().filename().string()
                                                << " (" << rm_ec.message() << "), will retry next launch";
                }
            }
        }
    }

    auto should_load_networking_plugin = app_config->get_bool("installed_networking");
    // Reset per-attempt state so a previous failed init or hot reload cannot make this
    // attempt report success or skip creating the plug-in agent.
    m_networking_compatible = false;
    m_networking_need_update = false;

    // Normalize an older full-version identity to the AA.BB.CC series before it drives loading.
    migrate_network_plugin_config();

    std::string config_version = app_config->get_network_plugin_version();

    if (should_load_networking_plugin) {
        // A version outside the whitelisted series (e.g. 02.03.00.62 configured by an older
        // Orca release) must not be loaded - its ABI no longer matches this build. Fall back
        // to the latest supported build if it is already on disk; otherwise clear the
        // configured version so the normal empty-version download flow takes over (the
        // download URL and install adoption both derive from the configured version, so it
        // must not keep pointing at the unsupported build).
        if (!config_version.empty() && !is_supported_network_version(config_version)) {
            std::string latest = get_latest_network_version();
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": configured plugin version " << config_version
                                       << " is no longer supported, falling back to " << latest;
            config_version = BBLNetworkPlugin::versioned_library_exists(latest) ? latest : "";
            app_config->set_network_plugin_version(config_version);
            app_config->save();
        }

        if (config_version.empty()) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": no version configured, need to download";
            m_networking_need_update = true;
        } else {
            int load_agent_dll = Slic3r::NetworkAgent::initialize_network_module(false, config_version);
        __retry:
            if (!load_agent_dll) {
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": on_init_network, load dll ok";

                std::string loaded_version = Slic3r::NetworkAgent::get_version();
                if (app_config && !loaded_version.empty() && loaded_version != "00.00.00.00") {
                    // Self-heal only when a genuinely different series loaded than configured (e.g. the
                    // configured build was unavailable and a fallback loaded). Within a series the
                    // loaded build (02.08.01.53) differs from the series config (02.08.01) by design, so
                    // compare series, not the raw string, and store the managed series form - a custom
                    // config (02.08.01_custom) keeps its own name.
                    std::string config_version = app_config->get_network_plugin_version();
                    std::string loaded_series  = network_plugin_series(loaded_version);
                    if (network_plugin_series(config_version) != loaded_series) {
                        std::string synced = is_series_managed_version(loaded_version) ? loaded_series : loaded_version;
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": syncing config version from " << config_version
                                                << " to loaded " << loaded_version << " (stored as " << synced << ")";
                        app_config->set_network_plugin_version(synced);
                        app_config->save();
                    }
                }

                if (check_networking_version()) {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": on_init_network, compatibility version";
                    // Resolve the current plugin's BambuSource handle into a fresh function table.
                    if (!StaticBambuLib::initialize()) {
                        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": can not get bambu source module!";
                        m_networking_compatible = false;
                        if (should_load_networking_plugin) {
                            m_networking_need_update = true;
                        }
                    }
                } else {
                    if (try_backup) {
                        const auto native_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(NATIVE_LEASE_RELEASE_TIMEOUT_MS);
                        if (StaticBambuLib::release_until(native_deadline)) {
                            int result = Slic3r::NetworkAgent::unload_network_module();
                            BOOST_LOG_TRIVIAL(info) << "on_init_network, version mismatch, unload_network_module, result = " << result;
                            load_agent_dll = Slic3r::NetworkAgent::initialize_network_module(true, config_version);
                            try_backup     = false;
                            goto __retry;
                        }
                        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": native Bambu sessions did not close; skipping backup retry";
                    }
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": on_init_network, version dismatch, need upload network module";
                    if (should_load_networking_plugin) {
                        m_networking_need_update = true;
                    }
                }
            } else {
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": on_init_network, load dll failed";
                // A failed install can leave the config naming a build that never made it to disk;
                // fall back to the installed latest instead of dropping the user into the re-download
                // flow. Only when the configured library is genuinely absent, though - a pinned series
                // that is on disk but failed to load once must keep its pin, not be rewritten for good.
                std::string latest = get_latest_network_version();
                if (config_version != latest && !BBLNetworkPlugin::versioned_library_exists(config_version)
                    && BBLNetworkPlugin::versioned_library_exists(latest)) {
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": falling back to installed " << latest;
                    config_version = latest;
                    app_config->set_network_plugin_version(latest);
                    app_config->save();
                    load_agent_dll = Slic3r::NetworkAgent::initialize_network_module(false, config_version);
                    goto __retry;
                }
                if (should_load_networking_plugin) {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": on_init_network, need upload network module";
                    m_networking_need_update = true;
                }
            }
        }
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", create network agent...");
    //std::string data_dir = wxStandardPaths::Get().GetUserDataDir().ToUTF8().data();
    std::string data_directory = data_dir();

    // Register the built-in camera playback backends before any stream can open.
    register_bambu_camera_playback_backend(camera_playback_registry());

    // Register all printer agents before creating the network agent
    Slic3r::NetworkAgentFactory::register_all_agents();

    // m_agent = new Slic3r::NetworkAgent(data_directory);
    std::unique_ptr<Slic3r::NetworkAgent> agent_ptr = Slic3r::create_agent_from_config(data_directory, app_config);
    // A direct restart_networking() replaces m_agent without deleting it, so a health check in flight
    // on the old agent would still report into the GUI.
    stop_orca_health_check(m_agent);
    m_agent = agent_ptr.release();

    // Every printer agent exists from here on, so any that scans can discover before it is selected.
    // A rebuilt m_agent has new cloud agents, which the cached agents are handed again.
    if (m_agent) {
        Slic3r::NetworkAgentFactory::create_printer_agents(
            [this](const std::string& agent_id) {
                return m_agent->get_cloud_agent(agent_id == BBL_PRINTER_AGENT_ID ? BBL_CLOUD_PROVIDER : ORCA_CLOUD_PROVIDER);
            },
            data_directory);
    }

    // Lets the device manager make the agent that owns a selected printer live, whatever the preset names.
    m_agent->set_printer_agent_resolver([this](const std::string& agent_id) {
        return NetworkAgentFactory::create_printer_agent_by_id(
            agent_id, m_agent->get_cloud_agent(agent_id == BBL_PRINTER_AGENT_ID ? BBL_CLOUD_PROVIDER : ORCA_CLOUD_PROVIDER), data_dir());
    });
    m_agent->set_on_printer_agent_changed_fn([this]() {
        refresh_discovery_agents();
        if (plater_)
            sidebar().update_all_preset_comboboxes(mainframe == nullptr || mainframe->IsShown());
    });

    if (!m_device_manager) {
        m_device_manager = new Slic3r::DeviceManager(m_agent);
        set_device_manager_preset_agent();
    } else
        m_device_manager->set_agent(m_agent);

    if (!m_user_manager)
        m_user_manager = new Slic3r::UserManager(m_agent);
    else
        m_user_manager->set_agent(m_agent);

    // A hot reload deletes the agent the task manager was built with. It lives until restart, so repoint it
    // even if multi-device has since been turned off.
    if (m_task_manager)
        m_task_manager->set_agent(m_agent);

    if (this->is_enable_multi_machine()) {
        if (!m_task_manager) {
            m_task_manager = new Slic3r::TaskManager(m_agent);
            m_task_manager->start();
        }

        m_device_manager->EnableMultiMachine(true);
    } else {
        m_device_manager->EnableMultiMachine(false);
    }

    //BBS set config dir
    if (m_agent) {
        m_agent->set_config_dir(data_directory);
    }
    //BBS start http log
    if (m_agent) {
        m_agent->init_log();
    }

    //BBS set cert dir
    if (m_agent)
        m_agent->set_cert_file(resources_dir() + "/cert", "slicer_base64.cer");

    if (m_agent) {
        init_networking_callbacks();
        std::string country_code = app_config->get_country_code();
        m_agent->set_country_code(country_code);
        // Orca: disable Bambu telemetry before starting the agents (and any login) so it never starts.
        check_track_enable();
        const int start_result = m_agent->start();
        if (start_result != 0) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": network agent start failed: " << start_result;
            if (m_agent->get_cloud_agent(BBL_CLOUD_PROVIDER)) {
                // Do not leave a half-started BBL native agent that readiness checks would count as ready.
                BBLNetworkPlugin::instance().destroy_agent();
            }
        }
        // Seed the flag for a restored session, so post_init() can queue its login event.
        app_config->set_cloud_logged_in(m_agent->is_user_login(ORCA_CLOUD_PROVIDER));
    }

    // When using Orca cloud alongside the BBL network plugin, the BBL DLL agent still
    // needs to be created and configured (config dir, certs, country, start) so that
    // BBLPrinterAgent can use it for LAN discovery and printer communication. When
    // BBL_CLOUD_PROVIDER is registered, m_agent above has already configured and started
    // that same native agent once.
    if (should_load_networking_plugin && !m_networking_need_update) {
        auto& plugin = BBLNetworkPlugin::instance();
        const bool started_through_cloud = m_agent && m_agent->get_cloud_agent(BBL_CLOUD_PROVIDER) != nullptr;
        if (!started_through_cloud) {
            if (plugin.is_loaded() && !plugin.has_agent()) {
                if (!plugin.create_agent(data_directory))
                    BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": BBL network agent creation failed";
            }
            if (plugin.has_agent()) {
                BBLCloudServiceAgent bbl;
                bbl.set_config_dir(data_directory);
                bbl.init_log();
                bbl.set_cert_file(resources_dir() + "/cert", "slicer_base64.cer");
                bbl.set_country_code(app_config->get_country_code());
                // Orca: disable Bambu telemetry before start() so the DLL never spins up tracking
                // workers. This covers the case where the BBL plugin is loaded for LAN discovery
                // but the user has not registered BBL_CLOUD_PROVIDER (so m_agent->track_enable
                // would not reach this DLL instance).
                bbl.track_enable(false);
                bbl.track_remove_files();
                const int start_result = bbl.start();
                if (start_result != 0) {
                    BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": BBL network agent start failed: " << start_result;
                    // Do not leave a half-started agent that readiness checks would count as ready.
                    plugin.destroy_agent();
                }
            } else {
                BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": BBL network agent unavailable";
            }
        }
    }

    if (!should_load_networking_plugin) {
        const auto native_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(NATIVE_LEASE_RELEASE_TIMEOUT_MS);
        if (StaticBambuLib::release_until(native_deadline)) {
            int result = Slic3r::NetworkAgent::unload_network_module();
            BOOST_LOG_TRIVIAL(info) << "on_init_network, unload_network_module, result = " << result;
        } else {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": native Bambu sessions did not close; leaving network module loaded";
        }

        if (!m_device_manager) {
            m_device_manager = new Slic3r::DeviceManager();
            set_device_manager_preset_agent();
        }

        if (!m_user_manager)
            m_user_manager = new Slic3r::UserManager();
    }

    // A version pinned to something other than the latest series is a deliberate choice, so it
    // is exempt from the upgrade prompt the same way the legacy pin already is - otherwise the
    // dialog reappears on every launch for as long as the pin is held.
    const std::string pinned_version = app_config->get_network_plugin_version();
    const bool pinned_to_older_series = !pinned_version.empty() &&
        network_plugin_series(pinned_version) != network_plugin_series(get_latest_network_version());

    if (should_load_networking_plugin && m_networking_compatible && !pinned_to_older_series) {
        app_config->clear_remind_network_update_later();

        if (has_network_update_available()) {
            std::string latest = get_latest_network_version();

            bool should_prompt = !app_config->is_network_update_prompt_disabled()
                && !app_config->is_network_version_skipped(latest)
                && !app_config->should_remind_network_update_later();

            if (should_prompt) {
                CallAfter([this]() {
                    show_network_plugin_download_dialog(true);
                });
            }
        }
    }

    const bool native_ready = StaticBambuLib::is_ready();
    const bool native_agent_ready = !should_load_networking_plugin || BBLNetworkPlugin::instance().has_agent();
    const bool init_ok = !should_load_networking_plugin ||
                         (m_networking_compatible && !m_networking_need_update && native_ready && native_agent_ready);
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": native_ready=" << native_ready
                            << ", native_agent_ready=" << native_agent_ready
                            << ", compatible=" << m_networking_compatible
                            << ", need_update=" << m_networking_need_update
                            << ", init_ok=" << init_ok;
    return init_ok;
}

unsigned GUI_App::get_colour_approx_luma(const wxColour &colour)
{
    double r = colour.Red();
    double g = colour.Green();
    double b = colour.Blue();

    return std::round(std::sqrt(
        r * r * .241 +
        g * g * .691 +
        b * b * .068
        ));
}

void GUI_App::refresh_printer_agent_dropdown()
{
    if (Tab* tab = get_tab(Preset::TYPE_PRINTER))
    {
        if (auto* printer_tab = dynamic_cast<TabPrinter*>(tab))
            printer_tab->refresh_printer_agent_dropdown();
    }
}

void GUI_App::set_live_printer_agent(std::shared_ptr<IPrinterAgent> agent)
{
    if (!m_agent)
        return;

    // why: tearing down the old machine selection is only ever the prefix of setting the live
    // agent (to a new one, or to null when the selection is missing) - so it lives here, not as
    // a standalone helper. Pass nullptr to clear the selection.
    if (DeviceManager* dev = getDeviceManager())
    {
        // why: the swap tears the connection down, it is not the user leaving that printer, so it
        // stays remembered under the outgoing agent and reconnects when that agent is live again
        dev->deselect_for_agent_swap();
        m_agent->set_user_selected_machine("");
        // note: belt-and-suspenders (precedent: DeviceManagerRefresher::on_timer)
        dev->OnSelectedMachineLost(); // why: clear stale sidebar sync-status / AMS
        // why: retain agent-owned LAN discoveries so agents without automatic discovery (for
        // example the Moonraker-based Qidi/Snapmaker agents) can reuse them after a switch.
        dev->clear_other_devices();
    }

    m_agent->set_printer_agent(agent);
    // A hostless preset may have resolved to the outgoing agent's selected machine.
    if (mainframe && app_config->get_bool("use_printer_agents"))
        mainframe->load_printer_url();
    // Before mainframe is shown this runs from load_current_presets(), right after
    // printer refilled the filament combos; no printer is connected yet, so they would not change
    sidebar().update_all_preset_comboboxes(mainframe == nullptr || mainframe->IsShown());
}

std::string GUI_App::resolve_printer_agent_id(const std::string& stored_id) const
{
    if (!stored_id.empty())
        return stored_id;
    return (preset_bundle && preset_bundle->is_bbl_vendor()) ? BBL_PRINTER_AGENT_ID : ORCA_PRINTER_AGENT_ID;
}

void GUI_App::set_device_manager_preset_agent()
{
    m_device_manager->set_preset_printer_agent_fn([this] { return preset_bundle ? preset_printer_agent_id() : std::string(); });
}

std::string GUI_App::preset_printer_agent_id() const
{
    return resolve_printer_agent_id(preset_bundle->printers.get_edited_preset().config.opt_string("printer_agent"));
}

wxString GUI_App::printer_agent_display_name(const std::string& agent_id)
{
    const PrinterAgentInfo* info = NetworkAgentFactory::get_printer_agent_info(agent_id);
    return from_u8(info ? info->display_name : agent_id);
}

wxString GUI_App::printer_agent_mismatch_warning(const MachineObject& obj) const
{
    if (!m_device_manager || !m_device_manager->cross_agent_selection())
        return wxString();
    const std::string preset_agent = preset_printer_agent_id();
    if (!printer_agent_mismatch(preset_agent, obj.printer_agent_id))
        return wxString();
    // TRN %1% is the printer's name, %2% the printer connection it was found through, %3% the one the current printer preset uses.
    return format_wxstr(_L("%1% is connected through %2%, but the current printer preset uses %3%. The sliced file may not suit this printer."),
                        from_u8(obj.get_dev_name()), printer_agent_display_name(obj.printer_agent_id), printer_agent_display_name(preset_agent));
}

void GUI_App::refresh_discovery_agents()
{
    // Once closing, shutdown has stopped discovery (leaving Bambu's scan to the plug-in) and cleared the
    // agents; a late refresh, such as a printer picker closing, must not stop or restart anything.
    if (!m_agent || !app_config || is_closing())
        return;
    if (app_config->get_bool("use_printer_agents"))
        // The factory's cached instances, so the live agent and the discovering one are the same object.
        m_agent->sync_discovery(NetworkAgentFactory::get_discovery_candidates(), app_config->get_disabled_discovery_agents());
    else
        m_agent->sync_discovery({}, {}, /*every_agent=*/false, should_start_ssdp_discovery());
}

bool GUI_App::should_start_ssdp_discovery()
{
    // Non-Orca agents (BBL, plugins) keep their own discovery; OrcaSonar only scans in the
    // background when one of its machines is already configured, otherwise the popup drives it.
    if (!preset_bundle || preset_printer_agent_id() != ORCA_PRINTER_AGENT_ID)
        return true;
    return m_device_manager && !m_device_manager->get_my_machine_list(ORCA_PRINTER_AGENT_ID).empty();
}

std::vector<std::pair<std::string, std::string>> GUI_App::lan_discovery_agents()
{
    std::vector<std::pair<std::string, std::string>> agents;
    if (!m_agent)
        return agents;
    for (const std::shared_ptr<IPrinterAgent>& agent : NetworkAgentFactory::get_discovery_candidates()) {
        if (!agent || !agent->discovers_on_lan())
            continue;
        const std::string id = agent->get_agent_info().id;
        if (id.empty())
            continue;
        const PrinterAgentInfo* info = NetworkAgentFactory::get_printer_agent_info(id);
        agents.emplace_back(id, info ? info->display_name : id);
    }
    return agents;
}

std::string GUI_App::canonical_printer_agent_id(const std::string& picked_id)
{
    return picked_id == resolve_printer_agent_id("") ? std::string() : picked_id;
}

void GUI_App::switch_printer_agent()
{
    if (!m_agent) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": no agent exists";
        return;
    }

    // why: installing an agent updates the sidebar and the main frame's print button; until the
    // main window exists, load_current_presets() has not run Tab::on_presets_changed(), which
    // installs the selected preset's agent once the window is up
    if (!mainframe || !plater_)
        return;

    const DynamicPrintConfig& config = preset_bundle->printers.get_edited_preset().config;
    const std::string effective_agent_id = preset_printer_agent_id();

    // The preset's host is applied when it changes, not on every edit of the preset, so a printer picked
    // on the Device page survives edits and plugin events.
    const std::string host_target = preset_host_target(effective_agent_id, config.opt_string("print_host"),
                                                       config.opt_string("printhost_port"), config.opt_string("printhost_apikey"));

    // At startup the printer connected when the app last ran comes back first, whichever agent owns it;
    // the preset's own selection is the fallback. Once it is back, the preset's host counts as applied.
    const bool restored = restore_last_connected_printer_once(effective_agent_id);

    // With printer agents on, the connected printer stays connected when the preset changes: its agent
    // stays live. A live agent that is no longer registered (plugin unloaded) is torn down below as usual.
    if (restored || (m_device_manager && app_config->get_bool("use_printer_agents") && m_device_manager->get_selected_machine() &&
                     NetworkAgentFactory::get_printer_agent_info(m_agent->get_printer_agent_id()))) {
        const bool apply = !host_target.empty() && host_target != m_applied_preset_host &&
                           effective_agent_id != BBL_PRINTER_AGENT_ID && NetworkAgentFactory::get_printer_agent_info(effective_agent_id);
        if (apply || host_target.empty() || restored)
            m_applied_preset_host = host_target;
        if (apply && !restored)
            select_machine(effective_agent_id);
        return;
    }

    // Check if agent is registered
    const PrinterAgentInfo* agent_info_ptr = NetworkAgentFactory::get_printer_agent_info(effective_agent_id);
    if (!agent_info_ptr) {
        // why: the selected agent's provider is gone (e.g. plugin unloaded); leaving the old
        // live agent up would keep talking to a machine the user can no longer select.
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": agent ID '" << effective_agent_id
                                << "' is unregistered; clearing live printer agent";
        set_live_printer_agent(nullptr);
        refresh_discovery_agents();
        return;
    }
    const PrinterAgentInfo agent_info = *agent_info_ptr;

    std::string log_dir        = data_dir();
    std::string cloud_agent_id = agent_info.id == BBL_PRINTER_AGENT_ID ? BBL_CLOUD_PROVIDER : ORCA_CLOUD_PROVIDER;
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " " << agent_info.id;
    std::shared_ptr<ICloudServiceAgent> cloud_agent = m_agent->get_cloud_agent(cloud_agent_id);

    // Create new printer agent via registry
    std::shared_ptr<IPrinterAgent> new_printer_agent =
        NetworkAgentFactory::create_printer_agent_by_id(effective_agent_id, cloud_agent, log_dir);

    if (!new_printer_agent) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": failed to create agent '" << effective_agent_id
                                   << "'; clearing live printer agent";
        set_live_printer_agent(nullptr);
        refresh_discovery_agents();
        return;
    }

    // Compare the registered IDs, not only the implementation pointer. Different registry IDs
    // may intentionally be backed by the same implementation object (especially for plugins).
    const auto current_printer_agent = m_agent->get_printer_agent();
    if (current_printer_agent && current_printer_agent->get_agent_info().id == effective_agent_id) {
        // Orca: the agent type is unchanged (e.g. switching between two Moonraker/Klipper
        // printer presets), so the selected machine and the agent's cached device_info still
        // point at the previously active printer preset. Re-select the machine when the new
        // preset targets a different host, otherwise filament sync keeps hitting the old
        // printer. (#12506)
        if (effective_agent_id != BBL_PRINTER_AGENT_ID && m_device_manager && preset_bundle) {
            const std::string print_host = config.opt_string("print_host");
            if (!print_host.empty()) {
                const std::string dev_id = MachineObject::dev_id_from_address(print_host, config.opt_string("printhost_port"));
                MachineObject* sel = m_device_manager->get_selected_machine();
                const bool access_code_changed = effective_agent_id == MOONRAKER_PRINTER_AGENT_ID && sel &&
                                                 sel->get_access_code() != config.opt_string("printhost_apikey");
                if (!sel || sel->get_dev_id() != dev_id || access_code_changed) {
                    m_applied_preset_host = host_target;
                    select_machine(effective_agent_id);
                }
            }
        }
        return;
    }

    // Swap the agent; set_live_printer_agent resets the device selection so the new
    // agent starts clean (#124).
    set_live_printer_agent(new_printer_agent);

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": printer agent switched to " << effective_agent_id;

    // The new live agent reports its configured host; the scanning agents keep running untouched.
    refresh_discovery_agents();

    m_applied_preset_host = host_target;
    // Auto-switch MachineObject (new agent has empty device_info, so always re-select)
    select_machine(effective_agent_id);
}

bool GUI_App::restore_last_connected_printer_once(const std::string& preset_agent_id)
{
    // The first call spends the chance, so a later preset change never reconnects a printer.
    if (m_last_connected_printer_restored || !m_device_manager)
        return false;
    m_last_connected_printer_restored = true;
    return m_device_manager->restore_last_connected_printer(preset_agent_id);
}

void GUI_App::fall_back_to_preset_printer()
{
    // Deferred: the caller still uses the printer, and the preset's selection may swap the agent.
    CallAfter([this] {
        if (!is_closing() && m_device_manager && !m_device_manager->get_selected_machine())
            switch_printer_agent();
    });
}

void GUI_App::switch_printer_agent_if_pending()
{
    if (!m_agent || !preset_bundle)
        return;

    const std::string wanted_agent_id = resolve_printer_agent_id(preset_bundle->printers.get_edited_preset().config.opt_string("printer_agent"));
    const auto        live_agent      = m_agent->get_printer_agent();
    if (live_agent && live_agent->get_agent_info().id == wanted_agent_id)
        return;
    if (!NetworkAgentFactory::get_printer_agent_info(wanted_agent_id))
        return;

    switch_printer_agent();
}

void GUI_App::select_machine(const std::string& agent_id)
{
    if (!m_device_manager || !preset_bundle) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": no device manager or preset bundle";
        return;
    }

    // A vendor installed after startup becomes recognizable without a restart.
    DevPrinterConfigUtil::set_installed_printer_models(*preset_bundle);

    // Orca: Bambu printers are not tied to the preset's print_host. Reconnect the one the user last
    // selected, as BambuStudio does at startup: a saved LAN printer now, a cloud printer once the
    // account's machine list arrives. Directly, not through the Device tab's selection flow, which
    // would also queue a nozzle sync for the next visit to Prepare.
    if (agent_id == BBL_PRINTER_AGENT_ID) {
        m_device_manager->restore_last_machine();
        return;
    }

    // Get config source (preset or physical printer)
    const auto& preset = preset_bundle->printers.get_edited_preset();
    const DynamicPrintConfig* host_cfg = &preset.config;

    // Hands the machine to the Device tab's full selection flow (UI updates, callbacks, etc.).
    auto select_dev = [this](const std::string& dev_id) {
        if (MonitorPanel* monitor = MonitorPanel::if_built()) {
            monitor->select_machine(dev_id);
            BOOST_LOG_TRIVIAL(info) << "GUI_App::select_machine" << ": triggered select_machine for dev_id=" << dev_id;
        } else if (m_device_manager->set_selected_machine(dev_id)) {
            // The Device tab's own state is set when the tab is built.
            MonitorPanel::on_machine_selected(m_device_manager->get_selected_machine());
            BOOST_LOG_TRIVIAL(info) << "GUI_App::select_machine" << ": set_selected_machine dev_id=" << dev_id;
        }
    };

    std::string print_host = host_cfg->opt_string("print_host");
    if (print_host.empty()) {
        // Orca: a printer bound from the Device tab is kept as a device of the agent rather than in
        // the preset's print_host. Select it when it is the agent's only one, as
        // MainFrame::load_printer_url() does; otherwise nothing is selected until the print dialog
        // picks it, and filament sync has no printer to read from.
        const auto machines = m_device_manager->get_my_machine_list(agent_id);
        if (machines.size() == 1 && machines.begin()->second)
            select_dev(machines.begin()->second->get_dev_id());
        return;
    }
    std::string port = host_cfg->opt_string("printhost_port");
    std::string access_code = host_cfg->opt_string("printhost_apikey");
    if (access_code.empty() && agent_id != MOONRAKER_PRINTER_AGENT_ID)
        access_code = "88888888";

    // Generate dev_id from host and port
    std::string dev_id = MachineObject::dev_id_from_address(print_host, port);

    // The entry saved for this print host, which may update dev_id to the entry's own. A removed
    // entry is not a match: it should not come back until the user binds it again or a scan finds it.
    MachineObject* existing = m_device_manager->find_local_machine_for_host(agent_id, dev_id);
    bool           removed  = existing && existing->is_access_revoked();
    if (removed)
        existing = nullptr;

    // Orca: the print dialog blocks a printer whose type differs from the preset's model id, so the
    // type must be that id, not the model name. A model no vendor profile lists has no id; the
    // dialog accepts any printer then, and the name stays.
    const std::string model_id = preset_bundle->printers.get_edited_preset().get_printer_type(preset_bundle);

    // An agent that scans the LAN connects only to a printer it has already found: a print_host
    // alone is not a printer. A printer the user removed is not brought back by its preset either.
    // Keep a selected printer, or restore the last selected one; otherwise let the user connect
    // on the Device page.
    if (!existing) {
        const auto preset_agent = NetworkAgentFactory::find_cached_printer_agent(agent_id);
        if (removed || (preset_agent && preset_agent->discovers_on_lan())) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << (removed ? ": removed printer at " : ": no printer found at ")
                                    << dev_id << " for agent " << agent_id;
            const std::string previous = m_device_manager->get_user_last_machine();
            if (!m_device_manager->get_selected_machine() && !previous.empty() &&
                m_device_manager->get_selectable_machine_list().count(previous) != 0)
                select_dev(previous);
            return;
        }
    }

    // LAN discovery recorded the firmware's own model code ("F012") for this host; keep it on
    // the printer record so the agent can recognise the hardware family without matching names.
    std::string model_code;
    if (agent_id == CREALITYPRINT_PRINTER_AGENT_ID) {
        const std::string host = Http::get_host_from_url(print_host);
        if (!host.empty())
            model_code = CrealityHostDiscovery::model_code_for_ip(host);
        if (model_code.empty())
            model_code = CrealityPrint::model_code_for(model_id.empty() ? preset.config.opt_string("printer_model") : model_id);
    }

    // If machine doesn't exist, create it first, or move it to the active agent
    if (!existing || DeviceManager::local_machine_needs_rebind(*existing, agent_id)) {
        BBLocalMachine machine;
        machine.dev_id = dev_id;
        // We use dev_id as dev_ip to store the address (host:port)
        machine.dev_ip = dev_id;
        machine.dev_name = dev_id;
        machine.printer_type = model_id.empty() ? preset.config.opt_string("printer_model") : model_id;
        auto access_code = preset.config.opt_string("printhost_apikey");
        // Orca expect non empty access code
        if (access_code.empty()) {
            access_code = NO_API_KEY_SENTINEL;
        }
        machine.model_code   = model_code;

        existing = m_device_manager->insert_local_device(
            machine, "lan", "free", "", access_code, false, agent_id);

        if (!existing) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": failed to create machine dev_id=" << dev_id;
            return;
        }
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": created or adopted machine dev_id=" << dev_id;
    } else if (agent_id == MOONRAKER_PRINTER_AGENT_ID && existing->printer_agent_id == agent_id &&
               (!existing->has_access_right() || existing->get_access_code() != access_code)) {
        existing->set_access_code(access_code);
    }
    m_device_manager->migrate_local_machine_model(*existing, agent_id, preset.config.opt_string("printer_model"), model_id);
    if (!model_code.empty() && existing->model_code != model_code) {
        existing->model_code = model_code;
        m_device_manager->update_local_machine(*existing);
    }
    existing->local_use_ssl = boost::istarts_with(print_host, "https://");
    select_dev(existing->get_dev_id());
}

bool GUI_App::dark_mode()
{
#ifdef SUPPORT_DARK_MODE
#if __APPLE__
    // The check for dark mode returns false positive on 10.12 and 10.13,
    // which allowed setting dark menu bar and dock area, which is
    // is detected as dark mode. We must run on at least 10.14 where the
    // proper dark mode was first introduced.
    return wxPlatformInfo::Get().CheckOSVersion(10, 14) && mac_dark_mode();
#else
    // When the user has explicitly chosen a mode, honour it directly.
    // Falling through to check_dark_mode() for an explicit "0" would query
    // wxSystemSettings::GetAppearance().IsDark(), which is contaminated by
    // wxWidgets 3.3's MSWEnableDarkMode(DarkMode_Auto) and can return true
    // even though the user asked for light mode.
    const auto &val = wxGetApp().app_config->get("dark_color_mode");
    if (val == "1") return true;
    if (val == "0") return false;
    return check_dark_mode();
#endif
#else
    //BBS disable DarkUI mode
    return false;
#endif
}

const wxColour GUI_App::get_label_default_clr_system()
{
    return dark_mode() ? wxColour(115, 220, 103) : wxColour(26, 132, 57);
}

const wxColour GUI_App::get_label_default_clr_modified()
{
    return dark_mode() ? wxColour(253, 111, 40) : wxColour(252, 77, 1);
}

void GUI_App::init_label_colours()
{
    bool is_dark_mode = dark_mode();
    m_color_label_modified = is_dark_mode ? wxColour("#F1754E") : wxColour("#F1754E");
    m_color_label_sys      = is_dark_mode ? wxColour("#B2B3B5") : wxColour("#363636");

#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
    m_color_label_default           = is_dark_mode ? wxColour(250, 250, 250) : m_color_label_sys; // wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT);
    m_color_highlight_label_default = is_dark_mode ? wxColour(230, 230, 230): wxSystemSettings::GetColour(/*wxSYS_COLOUR_HIGHLIGHTTEXT*/wxSYS_COLOUR_WINDOWTEXT);
    m_color_highlight_default       = is_dark_mode ? wxColour("#36363B") : wxColour("#F1F1F1"); // ORCA row highlighting
    m_color_hovered_btn_label       = is_dark_mode ? wxColour(255, 255, 254) : wxColour(0,0,0);
    m_color_default_btn_label       = is_dark_mode ? wxColour(255, 255, 254): wxColour(0,0,0);
    m_color_selected_btn_bg         = is_dark_mode ? wxColour(84, 84, 91)   : wxColour(206, 206, 206);
#else
    m_color_label_default = wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT);
#endif
    m_color_window_default          = is_dark_mode ? wxColour(43, 43, 43)   : wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW);
    StateColor::SetDarkMode(is_dark_mode);
}

void GUI_App::update_label_colours_from_appconfig()
{
    if (app_config->has("label_clr_sys")) {
        auto str = app_config->get("label_clr_sys");
        if (str != "")
            m_color_label_sys = wxColour(str);
    }

    if (app_config->has("label_clr_modified")) {
        auto str = app_config->get("label_clr_modified");
        if (str != "")
            m_color_label_modified = wxColour(str);
    }
}

void GUI_App::update_publish_status()
{
    // mainframe->show_publish_button(has_model_mall());
    // if (app_config->get("staff_pick_switch") == "true") {
    //     mainframe->m_webview->SendDesignStaffpick(has_model_mall());
    // }
}

bool GUI_App::has_model_mall()
{
    if (auto cc = app_config->get_region(); cc == "CNH" || cc == "China" || cc == "")
        return false;
    return true;
}

void GUI_App::update_label_colours()
{
    for (Tab* tab : tabs_list)
        tab->update_label_colours();
}

#ifdef _WIN32
static bool is_focused(HWND hWnd)
{
    HWND hFocusedWnd = ::GetFocus();
    return hFocusedWnd && hWnd == hFocusedWnd;
}

static bool is_default(wxWindow* win)
{
    wxTopLevelWindow* tlw = find_toplevel_parent(win);
    if (!tlw)
        return false;

    return win == tlw->GetDefaultItem();
}
#endif

void GUI_App::UpdateDarkUI(wxWindow* window, bool highlited/* = false*/, bool just_font/* = false*/)
{
    if (wxButton *btn = dynamic_cast<wxButton*>(window)) {
        if (btn->GetWindowStyleFlag() & wxBU_AUTODRAW)
            return;
        else {
#ifdef _WIN32
            if (btn->GetId() == wxID_OK || btn->GetId() == wxID_CANCEL) {
                bool is_focused_button = false;
                bool is_default_button = false;

                if (!(btn->GetWindowStyle() & wxNO_BORDER)) {
                    btn->SetWindowStyle(btn->GetWindowStyle() | wxNO_BORDER);
                    highlited = true;
                }

                auto mark_button = [this, btn, highlited](const bool mark) {
                    btn->SetBackgroundColour(mark ? m_color_selected_btn_bg : highlited ? m_color_highlight_default : m_color_window_default);
                    btn->SetForegroundColour(mark ? m_color_hovered_btn_label :m_color_default_btn_label);
                    btn->Refresh();
                    btn->Update();
                };

                // hovering
                btn->Bind(wxEVT_ENTER_WINDOW, [mark_button](wxMouseEvent& event) { mark_button(true); event.Skip(); });
                btn->Bind(wxEVT_LEAVE_WINDOW, [mark_button, btn](wxMouseEvent& event) { mark_button(is_focused(btn->GetHWND())); event.Skip(); });
                // focusing
                btn->Bind(wxEVT_SET_FOCUS, [mark_button](wxFocusEvent& event) { mark_button(true); event.Skip(); });
                btn->Bind(wxEVT_KILL_FOCUS, [mark_button](wxFocusEvent& event) { mark_button(false); event.Skip(); });

                is_focused_button = is_focused(btn->GetHWND());
                is_default_button = is_default(btn);
                mark_button(is_focused_button);
            }
#endif
        }
    }

    if (Button* btn = dynamic_cast<Button*>(window)) {
        if (btn->GetWindowStyleFlag() & wxBU_AUTODRAW)
            return;
    }


    /*if (m_is_dark_mode != dark_mode() )
        m_is_dark_mode = dark_mode();*/

    if (m_is_dark_mode) {

        auto orig_col = window->GetBackgroundColour();
        auto bg_col = StateColor::darkModeColorFor(orig_col);
        // there are cases where the background color of an item is bright, specifically:
        // * the background color of a button: #009688  -- 73
        if (bg_col != orig_col) {
            window->SetBackgroundColour(bg_col);
        }

        orig_col = window->GetForegroundColour();
        auto fg_col = StateColor::darkModeColorFor(orig_col);
        auto fg_l = StateColor::GetLightness(fg_col);

        auto color_difference = StateColor::GetColorDifference(bg_col, fg_col);

        // fallback and sanity check with LAB
        // color difference of less than 2 or 3 is not normally visible, and even less than 30-40 doesn't stand out
        if (color_difference < 10) {
            fg_col = StateColor::SetLightness(fg_col, 90);
        }
        // some of the stock colors have a lightness of ~49
        if (fg_l < 45) {
            fg_col = StateColor::SetLightness(fg_col, 70);
        }
        // at this point it shouldn't be possible that fg_col is the same as bg_col, but let's be safe
        if (fg_col == bg_col) {
            fg_col = StateColor::SetLightness(fg_col, 70);
        }

        window->SetForegroundColour(fg_col);
    }
    else {
        auto original_col = window->GetBackgroundColour();
        auto bg_col = StateColor::lightModeColorFor(original_col);

        if (bg_col != original_col) {
            window->SetBackgroundColour(bg_col);
        }

        original_col = window->GetForegroundColour();
        auto fg_col = StateColor::lightModeColorFor(original_col);

        if (fg_col != original_col) {
            window->SetForegroundColour(fg_col);
        }
    }
}

// recursive function for scaling fonts for all controls in Window
static void update_dark_children_ui(wxWindow* window, bool just_buttons_update = false)
{
    /*bool is_btn = dynamic_cast<wxButton*>(window) != nullptr;
    is_btn = false;*/
    if (!window) return;

    if (ScalableButton* btn = dynamic_cast<ScalableButton*>(window)) {
        btn->UpdateDarkUI();
    } else {
        wxGetApp().UpdateDarkUI(window);
    }

    auto children = window->GetChildren();
    for (auto child : children) {
        update_dark_children_ui(child);
    }
}

// Note: Don't use this function for Dialog contains ScalableButtons
void GUI_App::UpdateDarkUIWin(wxWindow* win)
{
    update_dark_children_ui(win);
}

void GUI_App::Update_dark_mode_flag()
{
    m_is_dark_mode = dark_mode();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": switch the current dark mode status to %1% ")%m_is_dark_mode;
}

void GUI_App::UpdateDlgDarkUI(wxDialog* dlg)
{
#ifdef __WINDOWS__
    NppDarkMode::SetDarkExplorerTheme(dlg->GetHWND());
    NppDarkMode::SetDarkTitleBar(dlg->GetHWND());
#endif
    update_dark_children_ui(dlg);
}

void GUI_App::UpdateFrameDarkUI(wxFrame* dlg)
{
#ifdef __WINDOWS__
    NppDarkMode::SetDarkExplorerTheme(dlg->GetHWND());
    NppDarkMode::SetDarkTitleBar(dlg->GetHWND());
#endif
    update_dark_children_ui(dlg);
}

void GUI_App::UpdateDVCDarkUI(wxDataViewCtrl* dvc, bool highlited/* = false*/)
{
#ifdef __WINDOWS__
    UpdateDarkUI(dvc, highlited ? dark_mode() : false);
#ifdef _MSW_DARK_MODE
    //dvc->RefreshHeaderDarkMode(&m_normal_font);
    HWND hwnd;
    if (!dvc->HasFlag(wxDV_NO_HEADER)) {
        hwnd = (HWND) dvc->GenericGetHeader()->GetHandle();
        hwnd = GetWindow(hwnd, GW_CHILD);
        if (hwnd != NULL)
            NppDarkMode::SetDarkListViewHeader(hwnd);
        wxItemAttr attr;
        attr.SetTextColour(NppDarkMode::GetTextColor());
        attr.SetFont(m_normal_font);
        dvc->SetHeaderAttr(attr);
    }
#endif //_MSW_DARK_MODE
    if (dvc->HasFlag(wxDV_ROW_LINES))
        dvc->SetAlternateRowColour(m_color_highlight_default);
    if (dvc->GetBorder() != wxBORDER_SIMPLE)
        dvc->SetWindowStyle(dvc->GetWindowStyle() | wxBORDER_SIMPLE);
#endif
}

void GUI_App::UpdateAllStaticTextDarkUI(wxWindow* parent)
{
#ifdef __WINDOWS__
    wxGetApp().UpdateDarkUI(parent);

    auto children = parent->GetChildren();
    for (auto child : children) {
        if (dynamic_cast<wxStaticText*>(child))
            child->SetForegroundColour(m_color_label_default);
    }
#endif
}

void GUI_App::init_fonts()
{
    // BBS: modify font
    m_small_font = Label::Body_10;
    m_bold_font = Label::Body_10.Bold();
    m_normal_font = Label::Body_10;

#ifdef __WXMAC__
    m_small_font.SetPointSize(11);
    m_bold_font.SetPointSize(13);
#endif /*__WXMAC__*/

    // wxSYS_OEM_FIXED_FONT and wxSYS_ANSI_FIXED_FONT use the same as
    // DEFAULT in wxGtk. Use the TELETYPE family as a work-around
    m_code_font = wxFont(wxFontInfo().Family(wxFONTFAMILY_TELETYPE));
    m_code_font.SetPointSize(m_small_font.GetPointSize());
}

void GUI_App::update_fonts(const MainFrame *main_frame)
{
    /* Only normal and bold fonts are used for an application rescale,
     * because of under MSW small and normal fonts are the same.
     * To avoid same rescaling twice, just fill this values
     * from rescaled MainFrame
     */
	if (main_frame == nullptr)
		main_frame = this->mainframe;
    m_normal_font   = Label::Body_14; // BBS: larger font size
    m_small_font    = m_normal_font;
    m_bold_font     = m_normal_font.Bold();
    m_link_font     = m_bold_font.Underlined();
    m_em_unit       = main_frame->em_unit();
    m_code_font.SetPointSize(m_small_font.GetPointSize());
}

void GUI_App::set_label_clr_modified(const wxColour& clr)
{
    return;
    //BBS
    /*
    if (m_color_label_modified == clr)
        return;
    m_color_label_modified = clr;
    const std::string str = encode_color(ColorRGB(clr.Red(), clr.Green(), clr.Blue()));
    app_config->save();
    */
}

void GUI_App::set_label_clr_sys(const wxColour& clr)
{
    return;
    //BBS
    /*
    if (m_color_label_sys == clr)
        return;
    m_color_label_sys = clr;
    const std::string str = encode_color(ColorRGB(clr.Red(), clr.Green(), clr.Blue()));
    app_config->save();
    */
}

bool GUI_App::get_side_menu_popup_status()
{
    return m_side_popup_status;
}

void GUI_App::set_side_menu_popup_status(bool status)
{
    m_side_popup_status = status;
}

std::string GUI_App::link_to_network_check()
{
    std::string url;
    std::string country_code = app_config->get_country_code();


    if (country_code == "US") {
        url = "https://status.bambulab.com";
    }
    else if (country_code == "CN") {
        url = "https://status.bambulab.cn";
    }
    else {
        url = "https://status.bambulab.com";
    }
    //wxLaunchDefaultBrowser(url);
    return url; // ORCA
}

std::string GUI_App::link_to_lan_only_wiki()
{
    std::string url;
    std::string country_code = app_config->get_country_code();

    if (country_code == "US") {
        url = "https://wiki.bambulab.com/en/knowledge-sharing/enable-lan-mode";
    }
    else if (country_code == "CN") {
        url = "https://wiki.bambulab.com/zh/knowledge-sharing/enable-lan-mode";
    }
    else {
        url = "https://wiki.bambulab.com/en/knowledge-sharing/enable-lan-mode";
    }
    //wxLaunchDefaultBrowser(url);
    return url; // ORCA
}

bool GUI_App::tabs_as_menu() const
{
    return false;
}

wxSize GUI_App::get_min_size() const
{
    return wxSize(76*m_em_unit, 49 * m_em_unit);
}

float GUI_App::toolbar_icon_scale(const bool is_limited/* = false*/) const
{
#ifdef __APPLE__
    const float icon_sc = 1.0f; // for Retina display will be used its own scale
#else
    const float icon_sc = m_em_unit * 0.1f;
#endif // __APPLE__

    //return icon_sc;

    const std::string& auto_val = app_config->get("toolkit_size");

    if (auto_val.empty())
        return icon_sc;

    int int_val =  100;
    // correct value in respect to toolkit_size
    int_val = std::min(atoi(auto_val.c_str()), int_val);

    if (is_limited && int_val < 50)
        int_val = 50;

    return 0.01f * int_val * icon_sc;
}

void GUI_App::set_auto_toolbar_icon_scale(float scale) const
{
#ifdef __APPLE__
    const float icon_sc = 1.0f; // for Retina display will be used its own scale
#else
    const float icon_sc = m_em_unit * 0.1f;
#endif // __APPLE__

    long int_val = std::min(int(std::lround(scale / icon_sc * 100)), 100);
    std::string val = std::to_string(int_val);

    app_config->set("toolkit_size", val);
}

// check user printer_presets for the containing information about "Print Host upload"
void GUI_App::check_printer_presets()
{
//BBS
#if 0
    std::vector<std::string> preset_names = PhysicalPrinter::presets_with_print_host_information(preset_bundle->printers);
    if (preset_names.empty())
        return;

    // BBS: remove "print host upload" message dialog
    preset_bundle->physical_printers.load_printers_from_presets(preset_bundle->printers);
#endif
}

void switch_window_pools();
void release_window_pools();

void GUI_App::recreate_GUI(const wxString &msg_name)
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "recreate_GUI enter";
    m_is_recreating_gui = true;

    // The Speed Dial injects its translated strings once, at creation; drop the cached dialog so the
    // next open rebuilds it in the current locale (and can't outlive the old mainframe).
    if (m_speed_dial_dialog) {
        m_speed_dial_dialog->Destroy();
        m_speed_dial_dialog = nullptr;
    }

    mainframe->shutdown();
    ProgressDialog dlg(msg_name, msg_name, 100, nullptr, wxPD_AUTO_HIDE);
    dlg.Pulse();
    dlg.Update(10, _L("Rebuild") + dots);

    MainFrame *old_main_frame = mainframe;
    struct ClientData : wxClientData
    {
        ~ClientData() { release_window_pools(); }
    };
    old_main_frame->SetClientObject(new ClientData);

    switch_window_pools();
    mainframe = new MainFrame();
    if (is_editor())
        // hide settings tabs after first Layout
        mainframe->select_tab(TAB_ID_PREPARE);
    // Propagate model objects to object list.
    sidebar().obj_list()->init();
    //sidebar().aux_list()->init_auxiliary();
    //mainframe->m_auxiliary->init_auxiliary();
    SetTopWindow(mainframe);

    dlg.Update(30, _L("Rebuild") + dots);
    old_main_frame->Destroy();

    dlg.Update(80, _L("Loading current presets") + dots);
    m_printhost_job_queue.reset(new PrintHostJobQueue(mainframe->printhost_queue_dlg()));
    load_current_presets();
    mainframe->Show(true);
    //mainframe->refresh_plugin_tips();

    dlg.Update(90, _L("Loading a mode view") + dots);

    obj_list()->set_min_height();
    update_mode();

    // clear previous hms query, so that the hms info can use different language
    if (hms_query) hms_query->clear_hms_info();

    //BBS: trigger restore project logic here, and skip confirm
    plater_->trigger_restore_project(1);
    mainframe->prebuild_pages_when_idle();

    // #ys_FIXME_delete_after_testing  Do we still need this  ?
//     CallAfter([]() {
//         // Run the config wizard, don't offer the "reset user profile" checkbox.
//         config_wizard_startup(true);
//     });


    update_publish_status();

    m_is_recreating_gui = false;
    if (m_automation)
        m_automation->resume();
    if (m_run_script_panel)
        m_run_script_panel->main_window_rebuilt();
    if (m_agent_activity_panel)
        m_agent_activity_panel->main_window_rebuilt();

    // The ready notification lived in the old frame's notification manager, and the new frame
    // has none. An update still on offer is announced again, or the identity guard would keep
    // it silent for the rest of the session after a language change.
    if (m_update_candidate.available) {
        set_updater_paths();
        const bool verified = can_install_in_app(m_update_candidate, current_install_flavour()) &&
                              download_is_verified(updater_download_dir(), m_update_candidate.asset.name,
                                                   m_update_candidate.asset.digest, m_update_candidate.asset.size);
        m_update_notified_identity.clear();
        notify_update_ready(verified);
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "recreate_GUI exit";
}

void GUI_App::keyboard_shortcuts(ShortcutContext page, wxWindow* parent)
{
    KBShortcutsDialog dlg(parent != nullptr ? parent : mainframe, page);
    dlg.ShowModal();
}

void GUI_App::on_shortcuts_changed()
{
    m_shortcuts->save(*app_config);
    app_config->save();
    if (mainframe == nullptr)
        return;
    mainframe->update_shortcut_labels();
    if (Plater* plater = this->plater(); plater != nullptr) {
        if (GLCanvas3D* canvas = plater->get_view3D_canvas3D(); canvas != nullptr)
            canvas->update_shortcut_tooltips();
#ifdef __WXOSX__
        obj_list()->update_shortcut_accelerators();
#endif
    }
}

void GUI_App::troubleshoot()
{
    TroubleshootDialog dlg;
    if (dlg.ShowModal() == wxID_REMOVE)
         wxGetApp().mainframe->Close(false);
}

void GUI_App::ShowUserGuide() {
    // BBS:Show NewUser Guide
    try {
        bool res = false;
        GuideFrame GuideDlg(this);
                //if (GuideDlg.IsFirstUse())
        res = GuideDlg.run();
if (res) {
            load_current_presets();
            update_publish_status();
            mainframe->refresh_plugin_tips();
            // BBS: remove SLA related message
        }
    } catch (std::exception &) {
        // wxMessageBox(e.what(), "", MB_OK);
    }
}

void GUI_App::ShowDownNetPluginDlg() {
    try {
        auto iter = std::find_if(dialogStack.begin(), dialogStack.end(), [](auto dialog) {
            return dynamic_cast<DownloadProgressDialog *>(dialog) != nullptr;
        });
        if (iter != dialogStack.end())
            return;
        DownloadProgressDialog dlg(_L("Downloading Bambu Network Plug-in"));
        dlg.ShowModal();
    } catch (std::exception &) {
        ;
    }
}

void GUI_App::ShowUserLogin(bool show, const std::string& provider)
{
    // Show user Login Dialog for specified cloud
    if (show) {
        try {
            delete login_dlg;
            auto cloud_agent = m_agent->get_cloud_agent(provider);
            login_dlg        = new ZUserLogin(cloud_agent, provider);
            login_dlg->ShowModal();
        } catch (std::exception &) {
            ;
        }
    } else {
        if (login_dlg)
            login_dlg->EndModal(wxID_OK);
    }
}


void GUI_App::ShowOnlyFilament() {
    // BBS:Show NewUser Guide
    try {
        bool       res = false;
        GuideFrame GuideDlg(this);
        GuideDlg.SetStartPage(GuideFrame::GuidePage::BBL_FILAMENT_ONLY);
        res = GuideDlg.run();
        if (res) {
            load_current_presets();

            // BBS: remove SLA related message
        }
    } catch (std::exception &) {
        // wxMessageBox(e.what(), "", MB_OK);
    }
}



// static method accepting a wxWindow object as first parameter
bool GUI_App::catch_error(std::function<void()> cb,
    //                       wxMessageDialog* message_dialog,
    const std::string& err /*= ""*/)
{
    if (!err.empty()) {
        if (cb)
            cb();
        //         if (message_dialog)
        //             message_dialog->(err, "Error", wxOK | wxICON_ERROR);
        show_error(/*this*/nullptr, err);
        return true;
    }
    return false;
}

// static method accepting a wxWindow object as first parameter
void fatal_error(wxWindow* parent)
{
    show_error(parent, "");
    //     exit 1; // #ys_FIXME
}

#ifdef __WINDOWS__
#ifdef _MSW_DARK_MODE
static void update_scrolls(wxWindow* window)
{
    wxWindowList::compatibility_iterator node = window->GetChildren().GetFirst();
    while (node)
    {
        wxWindow* win = node->GetData();
        if (dynamic_cast<wxScrollHelper*>(win) ||
            dynamic_cast<wxTreeCtrl*>(win) ||
            dynamic_cast<wxTextCtrl*>(win))
            NppDarkMode::SetDarkExplorerTheme(win->GetHWND());

        update_scrolls(win);
        node = node->GetNext();
    }
}
#endif //_MSW_DARK_MODE


#ifdef _MSW_DARK_MODE
void GUI_App::force_menu_update()
{
    NppDarkMode::SetSystemMenuForApp(app_config->get("sys_menu_enabled") == "1");
}
#endif //_MSW_DARK_MODE
#endif //__WINDOWS__

#if defined(_MSW_DARK_MODE) && defined(__WINDOWS__)
static BOOL CALLBACK retheme_tooltip_window(HWND hwnd, LPARAM)
{
    wchar_t class_name[32] = {};
    if (GetClassNameW(hwnd, class_name, int(std::size(class_name))) != 0 &&
        std::wcscmp(class_name, L"tooltips_class32") == 0)
        NppDarkMode::SetDarkExplorerTheme(hwnd);
    return TRUE;
}
#endif

void GUI_App::force_colors_update()
{
#ifdef _MSW_DARK_MODE
#ifdef __WINDOWS__
    NppDarkMode::SetDarkMode(dark_mode());

    // Retheme existing native tooltips after switching light/dark mode.
    EnumThreadWindows(GetCurrentThreadId(), retheme_tooltip_window, 0);
    NppDarkMode::SetDarkTitleBar(mainframe->GetHWND());


    //NppDarkMode::SetDarkExplorerTheme((HWND)mainframe->m_settings_dialog.GetHWND());
    //NppDarkMode::SetDarkTitleBar(mainframe->m_settings_dialog.GetHWND());

#endif // __WINDOWS__
#endif //_MSW_DARK_MODE
    m_force_colors_update = true;
}

// Called after the Preferences dialog is closed and the program settings are saved.
// Update the UI based on the current preferences.
void GUI_App::update_ui_from_settings()
{
    update_label_colours();
    // Upadte UI colors before Update UI from settings
    if (m_force_colors_update) {
        m_force_colors_update = false;
        //UpdateDlgDarkUI(&mainframe->m_settings_dialog);
        //mainframe->m_settings_dialog.Refresh();
        //mainframe->m_settings_dialog.Update();

        if (mainframe) {
#ifdef __WINDOWS__
            mainframe->force_color_changed();
            update_scrolls(mainframe);
            update_scrolls(&mainframe->m_settings_dialog);
#endif //_MSW_DARK_MODE
            update_dark_children_ui(mainframe);
        }
    }

    if (mainframe) {mainframe->update_ui_from_settings();}
}

void GUI_App::persist_window_geometry(wxTopLevelWindow *window, bool default_maximized)
{
    const std::string name = into_u8(window->GetName());

    window->Bind(wxEVT_CLOSE_WINDOW, [=](wxCloseEvent &event) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": received wxEVT_CLOSE_WINDOW, trigger save for window_" << name;
        window_pos_save(window, name);
        event.Skip();
    });

    if (window_pos_restore(window, name, default_maximized)) {
        on_window_geometry(window, [=]() {
            window_pos_sanitize(window);
        });
    } else {
        on_window_geometry(window, [=]() {
            window_pos_center(window);
        });
    }
}

void GUI_App::load_project(wxWindow *parent, wxString& input_file) const
{
    input_file.Clear();
    wxFileDialog dialog(parent ? parent : GetTopWindow(),
        _L("Choose one file (3MF):"),
        from_u8(app_config->get_last_dir()), "",
        file_wildcards(FT_PROJECT), wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (dialog.ShowModal() == wxID_OK)
        input_file = dialog.GetPath();
}

void GUI_App::import_model(wxWindow *parent, wxArrayString& input_files) const
{
    input_files.Clear();
    wxFileDialog dialog(parent ? parent : GetTopWindow(),
#ifdef __APPLE__
        _L("Choose one or more files (3MF/STEP/STL/SVG/OBJ/AMF/USD*/ABC/PLY):"),
#else
        _L("Choose one or more files (3MF/STEP/STL/SVG/OBJ/AMF):"),
#endif
        from_u8(app_config->get_last_dir()), "",
        file_wildcards(FT_MODEL), wxFD_OPEN | wxFD_MULTIPLE | wxFD_FILE_MUST_EXIST);

    if (dialog.ShowModal() == wxID_OK)
        dialog.GetPaths(input_files);
}

void GUI_App::import_zip(wxWindow* parent, wxString& input_file) const
{
    wxFileDialog dialog(parent ? parent : GetTopWindow(),
                        _L("Choose ZIP file") + ":",
                        from_u8(app_config->get_last_dir()), "",
                        file_wildcards(FT_ZIP), wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (dialog.ShowModal() == wxID_OK)
        input_file = dialog.GetPath();
}

void GUI_App::load_gcode(wxWindow* parent, wxString& input_file) const
{
    input_file.Clear();
    wxFileDialog dialog(parent ? parent : GetTopWindow(),
        _L("Choose one file (GCODE/3MF):"),
        from_u8(app_config->get_last_dir()), "",
        file_wildcards(FT_GCODE), wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (dialog.ShowModal() == wxID_OK)
        input_file = dialog.GetPath();
}

wxString GUI_App::transition_tridid(int trid_id, const MachineObject* obj) const
{
    // On a direct-connected rack, rack AMS slot i and external spool 255 - i feed the hotend at position i.
    // Label them by that position, counted from 1, as Bambu Studio does; other AMS units keep their labels.
    const auto rack = obj ? obj->GetNozzleSystem()->GetNozzleRack() : nullptr;
    if (rack && rack->IsDirectConnectedRack()) {
        const int ext_pos = VIRTUAL_TRAY_MAIN_ID - trid_id;
        if (ext_pos >= 0 && ext_pos < rack->GetTotalRackNozzleCount())
            // TRN Label of the external spool that feeds the rack hotend with this number, e.g. "3-Ext".
            return wxString::Format(_L("%d-Ext"), ext_pos + 1);

        const auto tray_map = obj->GetFilaSystem()->GetTrayIndexMap();
        const auto tray     = tray_map.find(trid_id);
        if (tray != tray_map.end()) {
            const DevAms* ams = obj->GetFilaSystem()->GetAmsById(std::to_string(tray->second.first));
            if (ams && ams->IsRackConnected())
                return wxString::Format("%d", tray->second.second + 1);
        }
    }

    if (trid_id == VIRTUAL_TRAY_MAIN_ID || trid_id == VIRTUAL_TRAY_DEPUTY_ID)
        return _L("Ext");

    // A tray id is ams_id * 4 + slot, and is named after the unit's place in the alphabet, A..Z,
    // with the slot's digit 1..4 after it: unit 0 slot 0 is A1, unit 4 slot 2 is E3.
    if (trid_id >= 128 * 4) {
        // Units from 128 up arrive shifted by 128 * 4 and are named by the unit letter alone.
        // Beyond the 26th unit there is no letter; a generic printer's spool holders (252, 253, ...)
        // land here and are named by their id instead.
        const int unit = trid_id / 4 - 128;
        if (unit >= 26)
            return wxString::Format("%d", trid_id);
        return wxString::Format("%c", char('A' + unit));
    }
    else if (trid_id >= 0x80 && trid_id <= 0x87) { // n3s, passed as the unit id itself
        wxString label("HT-");
        label.append(char('A' + trid_id - 0x80));
        return label;
    }
    else {
        const int unit = std::clamp(trid_id / 4, 0, 25);
        return wxString::Format("%c%d", char('A' + unit), trid_id % 4 + 1);
    }
}

//BBS
void GUI_App::request_login(bool show_user_info, const std::string& provider/* = ORCA_CLOUD_PROVIDER*/)
{
    ShowUserLogin(true, provider);

    if (show_user_info) {
        CallAfter([this, provider] {
            get_login_info(provider);
        });
    }
}

void GUI_App::get_login_info(const std::string& provider/* = ORCA_CLOUD_PROVIDER*/)
{
    if (m_agent) {
        if (m_agent->is_user_login(provider)) {
            std::string login_cmd = m_agent->build_login_cmd(provider);
            wxString strJS = wxString::Format("window.postMessage(%s)", from_u8(login_cmd));
            GUI::wxGetApp().run_script(strJS);
        } else {
            m_agent->user_logout(false, provider);
            std::string logout_cmd = m_agent->build_logout_cmd(provider);
            wxString    strJS      = wxString::Format("window.postMessage(%s)", from_u8(logout_cmd));
            GUI::wxGetApp().run_script(strJS);
        }
        if (WebViewPanel* home = WebViewPanel::if_built())
            home->SetLoginPanelVisibility(true);
    }
}

bool GUI_App::is_user_login(const std::string& provider/* = ORCA_CLOUD_PROVIDER*/)
{
    if (m_agent) {
        return m_agent->is_user_login(provider);
    }
    return false;
}

std::string GUI_App::get_printer_cloud_provider() const
{
    const std::string agent_id = resolve_printer_agent_id(
        preset_bundle ? preset_bundle->printers.get_edited_preset().config.opt_string("printer_agent")
                      : std::string());
    return agent_id == BBL_PRINTER_AGENT_ID ? BBL_CLOUD_PROVIDER : ORCA_CLOUD_PROVIDER;
}



bool GUI_App::check_login(const std::string& provider/* = ORCA_CLOUD_PROVIDER*/)
{
    bool result = false;
    if (m_agent) {
        result = m_agent->is_user_login(provider);
    }

    if (!result) {
        ShowUserLogin(true, provider);
    }
    return result;
}

void GUI_App::request_user_handle(int online_login, const std::string& provider/* = ORCA_CLOUD_PROVIDER*/)
{
    auto evt = new wxCommandEvent(EVT_USER_LOGIN_HANDLE);
    evt->SetInt(online_login);
    evt->SetString(wxString::FromUTF8(provider));
    wxQueueEvent(this, evt);
}

void GUI_App::request_user_login(int online_login, const std::string& provider/* = ORCA_CLOUD_PROVIDER*/)
{
    auto evt = new wxCommandEvent(EVT_USER_LOGIN);
    evt->SetInt(online_login);
    evt->SetString(wxString::FromUTF8(provider));
    wxQueueEvent(this, evt);
}

void GUI_App::post_logout_to_webview(const std::string& provider)
{
    std::string logout_cmd = m_agent->build_logout_cmd(provider);
    if (!logout_cmd.empty()) {
        wxString strJS = wxString::Format("window.postMessage(%s)", logout_cmd);
        GUI::wxGetApp().run_script(strJS);
    }
}

void GUI_App::request_user_logout(const std::string& provider/* = ORCA_CLOUD_PROVIDER*/, bool user_initiated)
{
    if (m_agent && m_agent->is_user_login(provider)) {
        m_agent->user_logout(true, provider);
        app_config->set_cloud_logged_in(m_agent->is_user_login(ORCA_CLOUD_PROVIDER));

        if (provider == get_printer_cloud_provider()) {
            m_agent->set_user_selected_machine("");
            if (m_device_manager) {
                m_device_manager->clean_user_info(true);
            }
        }

        if (provider == ORCA_CLOUD_PROVIDER) {
            // Invalidate any handoff still in flight, so a token minted for the signed-out
            // account is never loaded into the pane.
            ++m_cloud_handoff_gen;
            m_cloud_handoff_state.clear();

            // An explicit user sign-out also ends the webview's own cloud session (guide §8).
            // A session the desktop lost on its own must NOT do this: a 2FA user would otherwise
            // loop through the code prompt on every desktop re-login.
            if (user_initiated) {
                if (auto orca = get_orca_cloud_agent(m_agent)) {
                    if (WebViewPanel* home = WebViewPanel::if_built())
                        home->cloud_signed_out(from_u8(orca->build_web_session_signout_url()));
                }
            }

            /* delete old user settings */
            bool     transfer_preset_changes = false;
            wxString header = _L("Some presets are modified.") + "\n" +
                _L("You can keep the modified presets for the new project, discard, or save changes as new presets.");
            wxGetApp().check_and_keep_current_preset_changes(_L("User logged out"), header, ActionButtons::KEEP | ActionButtons::SAVE, &transfer_preset_changes);

            remove_user_presets();
            enable_user_preset_folder(false);
            // A startup fetch still in flight would re-add this user's cloud metadata.
            if (m_startup_cloud_plugin_fetch_thread.joinable())
                m_startup_cloud_plugin_fetch_thread.join();
            Slic3r::PluginManager::instance().unload_cloud_plugins();
            Slic3r::PluginManager::instance().clear_cloud_plugin_metadata();
            Slic3r::PluginManager::instance().set_cloud_user("");
            preset_bundle->load_user_presets(DEFAULT_USER_FOLDER_NAME, ForwardCompatibilitySubstitutionRule::Enable);
            mainframe->update_side_preset_ui();

            // keep this here. refresh_from_catalog is meant to update the dialog UI.
            if (m_plugins_dlg)
                m_plugins_dlg->update_plugin_dialog_ui();

            GUI::wxGetApp().stop_sync_user_preset();
        }

        post_logout_to_webview(provider);
    }
}

int GUI_App::request_user_unbind(std::string dev_id, const std::string& provider/* = ORCA_CLOUD_PROVIDER*/)
{
    int result = -1;
    if (m_agent) {
        result = m_agent->unbind(dev_id);
        BOOST_LOG_TRIVIAL(info) << "request_user_unbind, dev_id = " << dev_id << ", result = " << result;
        return result;
    }
    return result;
}

std::string GUI_App::handle_web_request(std::string cmd)
{
    try {
        //BBS use nlohmann json format
        std::stringstream ss(cmd), oss;
        pt::ptree root, response;
        pt::read_json(ss, root);
        if (root.empty())
            return "";

        boost::optional<std::string> sequence_id = root.get_optional<std::string>("sequence_id");
        boost::optional<std::string> command = root.get_optional<std::string>("command");
        if (command.has_value()) {
            std::string command_str = command.value();
            static const std::unordered_set<std::string> stealth_blocked_info_commands = {
                "get_login_info",
                "get_orca_login_info",
                "get_bambu_login_info",
            };
            static const std::unordered_set<std::string> stealth_blocked_login_commands = {
                "homepage_login_or_register",
                "homepage_orca_login_or_register",
                "homepage_bambu_login_or_register",
            };
            if (app_config->get_stealth_mode() && stealth_blocked_info_commands.count(command_str)) {
                CallAfter([] {
                    if (WebViewPanel* home = WebViewPanel::if_built())
                        home->SendCloudProvidersInfo();
                });
                return "";
            }
            // The setting only: an unfinished wizard must not block sign-in.
            if (app_config->get_stealth_mode_setting() && stealth_blocked_login_commands.count(command_str)) {
                CallAfter([this, command_str] {
                    MessageDialog dlg(mainframe,
                        _L("You are currently in Stealth Mode. To log into the Cloud, you need to disable Stealth Mode first."),
                        _L("Stealth Mode"),
                        wxOK | wxCANCEL | wxCENTRE);
                    dlg.SetButtonLabel(wxID_OK, _L("Quit Stealth Mode"));
                    if (dlg.ShowModal() == wxID_OK) {
                        app_config->set_bool("stealth_mode", false);
                        app_config->save();
                        if (WebViewPanel* home = WebViewPanel::if_built())
                            home->SendCloudProvidersInfo();
                        // Continue with login
                        if (command_str == "homepage_login_or_register")
                            this->request_login(true);
                        else if (command_str == "homepage_orca_login_or_register")
                            this->request_login(true, ORCA_CLOUD_PROVIDER);
                        else if (command_str == "homepage_bambu_login_or_register")
                            this->request_login(true, BBL_CLOUD_PROVIDER);
                    }
                });
                return "";
            }
            if (command_str.compare("request_project_download") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree data_node = root.get_child("data");
                    boost::optional<std::string> project_id = data_node.get_optional<std::string>("project_id");
                    if (project_id.has_value()) {
                        this->request_project_download(project_id.value());
                    }
                }
            }
            else if (command_str.compare("open_project") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree data_node = root.get_child("data");
                    boost::optional<std::string> project_id = data_node.get_optional<std::string>("project_id");
                    if (project_id.has_value()) {
                        this->request_open_project(project_id.value());
                    }
                }
            }
            else if (command_str.compare("get_login_info") == 0) {
                CallAfter([this] {
                        get_login_info();
                    });
            }
            else if (command_str.compare("homepage_login_or_register") == 0) {
                CallAfter([this] {
                    this->request_login(true);
                });
            }
            else if (command_str.compare("homepage_logout") == 0) {
                CallAfter([this] {
                    BOOST_LOG_TRIVIAL(info) << "logout: homepage_logout";
                    request_user_logout(ORCA_CLOUD_PROVIDER, /*user_initiated=*/true);
                });
            }
            else if (command_str.compare("get_orca_login_info") == 0) {
                CallAfter([this] { get_login_info(ORCA_CLOUD_PROVIDER); });
            }
            else if (command_str.compare("get_bambu_login_info") == 0) {
                CallAfter([this] { get_login_info(BBL_CLOUD_PROVIDER); });
            }
            else if (command_str.compare("homepage_bambu_login_or_register") == 0) {
                CallAfter([this] { request_login(true, BBL_CLOUD_PROVIDER); });
            }
            else if (command_str.compare("homepage_bambu_logout") == 0) {
                CallAfter([this] {
                    BOOST_LOG_TRIVIAL(info) << "logout: homepage_bambu_logout";
                    request_user_logout(BBL_CLOUD_PROVIDER, /*user_initiated=*/true);
                });
            }
            else if (command_str.compare("homepage_orca_login_or_register") == 0) {
                CallAfter([this] { request_login(true, ORCA_CLOUD_PROVIDER); });
            }
            else if (command_str.compare("homepage_orca_logout") == 0) {
                CallAfter([this] {
                    BOOST_LOG_TRIVIAL(info) << "logout: homepage_orca_logout";
                    request_user_logout(ORCA_CLOUD_PROVIDER, /*user_initiated=*/true);
                });
            }
            else if (command_str.compare("homepage_modeldepot") == 0) {
                CallAfter([this] { open_mall_page_dialog(); });
            }
            else if (command_str.compare("homepage_newproject") == 0) {
                this->request_open_project("<new>");
            }
            else if (command_str.compare("homepage_openproject") == 0) {
                this->request_open_project({});
            }
            else if (command_str.compare("homepage_open_cloud") == 0) {
                this->open_orca_cloud();
            }
            else if (command_str.compare("homepage_close_cloud") == 0) {
                CallAfter([]() {
                    if (WebViewPanel* home = WebViewPanel::if_built())
                        home->set_cloud_mode(false);
                });
            }
            else if (command_str.compare("get_recent_projects") == 0) {
                if (mainframe) {
                    if (WebViewPanel* home = WebViewPanel::if_built()) {
                        home->SendRecentList(INT_MAX);
                    }
                }
            }
            // else if (command_str.compare("modelmall_model_advise_get") == 0) {
            //     if (mainframe && this->app_config->get("staff_pick_switch") == "true") {
            //         if (mainframe->m_webview) {
            //             mainframe->m_webview->SendDesignStaffpick(has_model_mall());
            //         }
            //     }
            // }
            // else if (command_str.compare("modelmall_model_open") == 0) {
            //     if (root.get_child_optional("data") != boost::none) {
            //         pt::ptree data_node = root.get_child("data");
            //         boost::optional<std::string> id = data_node.get_optional<std::string>("id");
            //         if (id.has_value() && mainframe->m_webview) {
            //             mainframe->m_webview->OpenModelDetail(id.value(), m_agent);
            //         }
            //     }
            // }
            else if (command_str.compare("homepage_open_recentfile") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree data_node = root.get_child("data");
                    boost::optional<std::string> path = data_node.get_optional<std::string>("path");
                    if (path.has_value()) {
                        this->request_open_project(path.value());
                    }
                }
            }
            else if (command_str.compare("homepage_delete_recentfile") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree                    data_node = root.get_child("data");
                    boost::optional<std::string> path      = data_node.get_optional<std::string>("path");
                    if (path.has_value()) {
                        this->request_remove_project(path.value());
                    }
                }
            }
            else if (command_str.compare("homepage_delete_all_recentfile") == 0) {
                this->request_remove_project("");
            }
            else if (command_str.compare("homepage_explore_recentfile") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree                    data_node = root.get_child("data");
                    boost::optional<std::string> path      = data_node.get_optional<std::string>("path");
                    if (path.has_value())
                    {
                        boost::filesystem::path NowFile(path.value());

                        std::string FilePath = NowFile.make_preferred().string();
                        desktop_open_any_folder(FilePath);
                    }
                }
            }
            else if (command_str.compare("homepage_open_hotspot") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree data_node = root.get_child("data");
                    boost::optional<std::string> url = data_node.get_optional<std::string>("url");
                    if (url.has_value()) {
                        this->request_open_project(url.value());
                    }
                }
            }
            else if (command_str.compare("begin_network_plugin_download") == 0) {
                CallAfter([] { wxGetApp().ShowDownNetPluginDlg(); });
            }
            else if (command_str.compare("get_web_shortcut") == 0) {
                if (root.get_child_optional("key_event") != boost::none) {
                    pt::ptree key_event_node = root.get_child("key_event");
                    auto keyCode = key_event_node.get<int>("key");
                    auto ctrlKey = key_event_node.get<bool>("ctrl");
                    auto shiftKey = key_event_node.get<bool>("shift");
                    auto cmdKey = key_event_node.get<bool>("cmd");

                    wxKeyEvent e(wxEVT_CHAR_HOOK);
#ifdef __APPLE__
                    e.SetControlDown(cmdKey);
                    e.SetRawControlDown(ctrlKey);
#else
                    e.SetControlDown(ctrlKey);
#endif
                    e.SetShiftDown(shiftKey);
                    keyCode     = keyCode == 188 ? ',' : keyCode;
                    e.m_keyCode = keyCode;
                    e.SetEventObject(mainframe);
                    wxPostEvent(mainframe, e);
                }
            }
            else if (command_str.compare("userguide_wiki_open") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree                    data_node = root.get_child("data");
                    boost::optional<std::string> path      = data_node.get_optional<std::string>("url");
                    if (path.has_value()) {
                        wxLaunchDefaultBrowser(path.value());
                    }
                }
            }
            else if (command_str.compare("homepage_open_ccabin") == 0) {
                if (root.get_child_optional("data") != boost::none) {
                    pt::ptree                    data_node = root.get_child("data");
                    boost::optional<std::string> path      = data_node.get_optional<std::string>("file");
                    if (path.has_value()) {
                        std::string Fullpath = resources_dir() + "/web/homepage/model/" + path.value();

                        this->request_open_project(Fullpath);
                    }
                }
            }
            else if (command_str.compare("common_openurl") == 0) {
                boost::optional<std::string> path      = root.get_optional<std::string>("url");
                if (path.has_value()) {
                    wxLaunchDefaultBrowser(path.value());
                }
            } 
            else if (command_str.compare("homepage_makerlab_get") == 0) {
                //if (mainframe->m_webview) { mainframe->m_webview->SendMakerlabList(); }
            }
            else if (command_str.compare("makerworld_model_open") == 0) 
            {
                if (root.get_child_optional("model") != boost::none) {
                    pt::ptree                    data_node = root.get_child("model");
                    boost::optional<std::string> path      = data_node.get_optional<std::string>("url");
                    if (path.has_value()) 
                    { 
                        wxString realurl = from_u8(url_decode(path.value()));
                        wxGetApp().request_model_download(realurl);
                    }
                }
            }
        }
    }
    catch (...) {
        BOOST_LOG_TRIVIAL(warning) << "parse json cmd failed " << cmd;
        return "";
    }
    return "";
}

void GUI_App::open_orca_cloud(const std::string& next)
{
    // Remembered so a login while the pane is open re-seeds the same page rather than the default.
    m_cloud_open_path = next;
    // Deferred: set_cloud_mode() may create the second native webview, so this must not run inside
    // the caller's frame (a webview script-message callback or an ImGui frame).
    CallAfter([this]() {
        if (mainframe != nullptr)
            mainframe->select_tab(TAB_ID_HOME);
        // The Home page is built lazily, so the tab switch may not have created it yet: ensure() builds
        // it if needed, matching what showing the tab does, rather than dropping the open request.
        if (WebViewPanel* home = WebViewPanel::ensure())
            home->set_cloud_mode(true, cloud_webview_handoff(m_cloud_open_path), cloud_page_url(m_agent, m_cloud_open_path));
    });
}

void GUI_App::handle_script_message(std::string msg, const std::string& provider)
{
    try {
        json j = json::parse(msg);
        if (j.contains("command")) {
            wxString cmd = j["command"];
            if (cmd == "user_login") {
                if (m_agent) {
                    m_agent->change_user(j.dump(), provider);
                    if (m_agent->is_user_login(provider)) {
                        request_user_login(1, provider);
                    }
                }
            }
        }
    }
    catch (...) {
        ;
    }
}

void GUI_App::request_model_download(wxString url)
{
    if (plater_) {
        plater_->request_model_download(url);
    }
}

//BBS download project by project id
void GUI_App::download_project(std::string project_id)
{
    if (plater_) {
        plater_->request_download_project(project_id);
    }
}

void GUI_App::request_project_download(std::string project_id)
{
    if (!check_login()) return;

    download_project(project_id);
}

void GUI_App::request_open_project(std::string project_id)
{
    if (plater()->is_background_process_slicing()) {
        Slic3r::GUI::show_info(nullptr, _L("new or open project file is not allowed during the slicing process!"), _L("Open Project"));
        return;
    }

    if (project_id == "<new>")
        plater()->new_project();
    else if (project_id.empty())
        plater()->load_project();
    else if (std::find_if_not(project_id.begin(), project_id.end(),
        [](char c) { return std::isdigit(c); }) == project_id.end())
        ;
    else if (boost::algorithm::starts_with(project_id, "http"))
        ;
    else
        CallAfter([this, project_id] { mainframe->open_recent_project(-1, wxString::FromUTF8(project_id)); });
}

void GUI_App::request_remove_project(std::string project_id)
{
    mainframe->remove_recent_project(-1, wxString::FromUTF8(project_id));
}

void GUI_App::handle_http_error(unsigned int status, std::string body, const std::string& provider)
{
    // tips body size must less than 1024
    auto evt = new wxCommandEvent(EVT_HTTP_ERROR);
    evt->SetInt(status);
    // Encode provider into the event string alongside body
    json evt_data;
    evt_data["body"] = body;
    evt_data["provider"] = provider;
    evt->SetString(wxString::FromUTF8(evt_data.dump()));
    wxQueueEvent(this, evt);
}

static std::mutex conflict_ids_mutex;

void GUI_App::on_http_error(wxCommandEvent &evt)
{
    int status = evt.GetInt();
    std::string provider = "";
    std::string body_str;

    // Extract provider and body from event data
    try {
        auto evt_str = evt.GetString().utf8_string();
        if (!evt_str.empty()) {
            json evt_data = json::parse(evt_str);
            if (evt_data.contains("provider"))
                provider = evt_data["provider"].get<std::string>();
            if (evt_data.contains("body"))
                body_str = evt_data["body"].get<std::string>();
        }
    } catch (...) {}

    int code = 0;
    std::string error;
    if (status >= 400 && status < 500) {
        try {
            if (!body_str.empty()) {
                json j = json::parse(body_str);
                if (j.contains("code")) {
                    if (!j["code"].is_null())
                        code = j["code"].get<int>();
                }
                if (j.contains("error"))
                    if (!j["error"].is_null())
                        error = j["error"].get<std::string>();
            }
        } catch (...) {}
    }

    // Version limit
    if (code == HttpErrorVersionLimited) {
        MessageDialog msg_dlg(nullptr, _L("The version of Orca Slicer is too low and needs to be updated to the latest version before it can be used normally."), "", wxAPPLY | wxOK);
        if (msg_dlg.ShowModal() == wxOK) {
        }
    }

    // request login
    if (status == 401) {
        if (m_agent) {
            if (!provider.empty() && m_agent->is_user_login(provider)) {
                if (std::chrono::steady_clock::now() - m_last_401_error_time > 30s) {
                    BOOST_LOG_TRIVIAL(warning) << "logout: http error 401.";
                    // Involuntary: a 401 means the desktop session was rejected. Leave the
                    // webview's own session alone (guide §8).
                    this->request_user_logout(provider, /*user_initiated=*/false);

                    if (!m_show_http_error_msgdlg) {
                        MessageDialog msg_dlg(nullptr, _L("Login information expired. Please login again."), "", wxAPPLY | wxOK);
                        m_show_http_error_msgdlg = true;
                        auto modal_result        = msg_dlg.ShowModal();
                        if (modal_result == wxOK || modal_result == wxCLOSE) {
                            m_show_http_error_msgdlg = false;
                            return;
                        }
                    }

                    m_last_401_error_time = std::chrono::steady_clock::now();
                } else {
                    BOOST_LOG_TRIVIAL(warning) << "401 encountered within grace period, suppressing logout";
                }
            }
        }
        return;
    }

    // No need to show dialog for 410: 410 means resource has been deleted from the server.
    if (status == 410) {
        BOOST_LOG_TRIVIAL(info) << "Http error 410.";
        return;
    }

    if (status == 409 && provider == ORCA_CLOUD_PROVIDER) {
        BOOST_LOG_TRIVIAL(info) << "Http error 409.";
        // Parse the conflict body to extract the error code and server profile id
        int conflict_code = 0;
        std::string conflict_setting_id;
        std::string conflict_preset_name;
        try {
            json conflict_body = json::parse(body_str);
            if (conflict_body.contains("code"))
                conflict_code = conflict_body["code"].get<int>();
            if (conflict_body.contains("server_profile") && conflict_body["server_profile"].contains("id")
                && conflict_body["server_profile"]["id"].is_string())
                conflict_setting_id = conflict_body["server_profile"]["id"].get<std::string>();
            // The local preset name is injected into the conflict body by the agent (sync_push),
            // since the server response itself omits it for tombstone (-3) conflicts.
            if (conflict_body.contains("name") && conflict_body["name"].is_string())
                conflict_preset_name = conflict_body["name"].get<std::string>();
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "Failed to parse 409 conflict body.";
        }
        // Capture the user id up front so the force-push closure does not have to touch m_agent.
        std::string conflict_user_id = m_agent ? m_agent->get_user_id() : std::string();
        auto* plater = wxGetApp().plater();
        if (plater != nullptr && wxGetApp().imgui()->display_initialized()) {
            std::string text;

            // Name the specific preset in the header so the user knows which one conflicts.
            // The agent injects the local preset name into every 409 conflict body, so this is
            // normally populated; fall back to a generic header if it is somehow missing.
            const std::string header = conflict_preset_name.empty()
                ? _u8L("Cloud sync conflict:")
                : format(_u8L("Cloud sync conflict for preset \"%s\":"), conflict_preset_name);

            switch (conflict_code) {
            case -1:
                text = header + " " + _u8L("This preset has a newer version in OrcaCloud.\n"
                            "Pull downloads the cloud copy. Force push overwrites it with your local preset.");
                break;
            case -2:
                text = header + " " + _u8L("A preset with this name already exists in OrcaCloud.\n"
                            "Pull downloads the cloud copy. Force push overwrites it with your local preset.");
                break;
            case -3:
                text = header + " " + _u8L("A preset with the same name was previously deleted from the cloud.\n"
                            "Delete will delete your local preset. Force push overwrites it with your local preset.");
                break;
            default:
                text = header + " " + _u8L("There was an unexpected or unidentified preset conflict.\n"
                            "Pull downloads the cloud copy. Force push overwrites it with your local preset.");
                break;
            };

            plater->get_notification_manager()->push_orca_sync_conflict_notification(
                text, conflict_code,
                [this](wxEvtHandler*) {
                    // Runs on the GUI thread (on_http_error is a queued wx event); restart_sync_user_preset()
                    // already joins the old sync thread off the UI thread, so no extra thread is needed here.
                    if (is_closing() || !m_agent || !preset_bundle)
                        return false;
                    BOOST_LOG_TRIVIAL(info) << "Pulling Orca Cloud settings to resolve sync conflict.";
                    restart_sync_user_preset();
                    return true;
                },
                [this, conflict_setting_id, conflict_preset_name, conflict_user_id](wxEvtHandler*) {
                    if (mainframe == nullptr)
                        return false;
                    const wxString confirm_msg = conflict_preset_name.empty()
                        ? _L("Force push will overwrite the cloud copy with your local preset changes.\nDo you want to continue?")
                        : format_wxstr(_L("Force push will overwrite the cloud copy of preset \"%s\" with your local changes.\nDo you want to continue?"),
                                       conflict_preset_name);
                    MessageDialog dlg(mainframe, confirm_msg, _L("Resolve cloud sync conflict"),
                                      wxCENTER | wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
                    if (dlg.ShowModal() != wxID_YES)
                        return false;

                    std::string setting_id = conflict_setting_id;
                    if (setting_id.empty()) {
                        setting_id = OrcaCloudServiceAgent::generate_uuid_for_setting_id(conflict_preset_name, conflict_user_id);
                        BOOST_LOG_TRIVIAL(info) << "conflict setting id empty, generated one: " << setting_id;
                    }

                    force_push_conflicting_preset(setting_id);
                    return true;
                });
        }
        return;
    }

    // Show general error notification for Orca Cloud API failures (not Bambu)
    if (provider == ORCA_CLOUD_PROVIDER && status >= 400 && code != HttpErrorVersionLimited) {
        BOOST_LOG_TRIVIAL(warning) << "API call to OrcaCloud failed with status=" << status;
    }
}

void GUI_App::enable_user_preset_folder(bool enable)
{
    if (enable) {
        std::string user_id = m_agent->get_user_id();
        app_config->set("preset_folder", user_id);
        GUI::wxGetApp().preset_bundle->update_user_presets_directory(user_id);
        PluginManager::instance().set_cloud_user(user_id);
        m_cloud_delete_queue.start_session(user_id);
    } else {
        BOOST_LOG_TRIVIAL(info) << "preset_folder: set to empty";
        app_config->set("preset_folder", "");
        GUI::wxGetApp().preset_bundle->update_user_presets_directory(DEFAULT_USER_FOLDER_NAME);
        PluginManager::instance().set_cloud_user("");
        m_cloud_delete_queue.start_session("");
    }
}

void GUI_App::on_update_machine_list(wxCommandEvent &evt)
{
    /* DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
     if (dev) {
         dev->add_user_subscribe();
     }*/
}

wxString GUI_App::cloud_webview_handoff(const std::string& next)
{
    // The cloud pane loads the Start URL, not a token: the page checks the webview's own session
    // and asks for a handoff itself (guide §4). Signed out, user_id is omitted and the page will
    // post request_web_session, which is what opens the desktop login dialog.
    auto orca = get_orca_cloud_agent(m_agent);
    if (!orca)
        return {};
    return from_u8(orca->build_web_session_start_url(next));
}

void GUI_App::request_cloud_web_session(const std::string& state)
{
    if (state.empty())
        return;

    // Only the newest request counts: a newer state supersedes any mint or login still in flight.
    m_cloud_handoff_state = state;
    const uint64_t gen    = ++m_cloud_handoff_gen;

    auto orca = get_orca_cloud_agent(m_agent);
    if (!orca || !orca->is_user_login()) {
        // Desktop signed out: open the desktop login dialog and stop here. On success
        // on_user_login_handle reloads the Start URL, which makes the page request again; on
        // cancel nothing happens (the guide's "on cancel, do nothing"). The newest state is
        // already stored, so a repeat request while the dialog is open is dropped rather than
        // stacking another dialog.
        if (!login_dlg || !login_dlg->IsShown())
            request_login(true, ORCA_CLOUD_PROVIDER);
        return;
    }

    mint_cloud_web_session(state, gen);
}

void GUI_App::mint_cloud_web_session(const std::string& state, uint64_t gen)
{
    auto orca = get_orca_cloud_agent(m_agent);
    if (!orca)
        return;

    // The endpoint call blocks on network I/O (and possibly a cross-process token refresh), so
    // it must not run on the UI thread. Hand off to a worker and marshal the token back.
    boost::thread([this, orca, state, gen]() {
        std::string  token_hash;
        std::string  error_code;
        unsigned int http_code = 0;
        orca->request_web_session_handoff(token_hash, error_code, http_code);

        if (is_closing())
            return;

        if (token_hash.empty()) {
            // No token: 401 after retry, 409/429/503 or a transport error. The page owns its own
            // "Sign-in link expired"/"Try again" UI; the desktop stays silent. Never log the body
            // (it may echo account data), only the status/error code.
            BOOST_LOG_TRIVIAL(warning) << "cloud web session handoff not minted - http_code=" << http_code
                                       << " error_code=" << error_code;
            return;
        }

        GUI::wxGetApp().CallAfter([this, state, gen, token_hash]() {
            on_cloud_web_session_minted(state, gen, token_hash);
        });
    }).detach();
}

void GUI_App::on_cloud_web_session_minted(const std::string& state, uint64_t gen, const std::string& token_hash)
{
    if (is_closing())
        return;
    // Drop a result for a superseded request (a newer request_web_session, login or sign-out).
    if (gen != m_cloud_handoff_gen || state != m_cloud_handoff_state)
        return;
    if (token_hash.empty())
        return;

    auto orca = get_orca_cloud_agent(m_agent);
    if (!orca)
        return;

    // Load the Complete URL in the SAME webview that posted request_web_session, because the
    // state lives in that webview's session storage (guide §3/§7).
    if (WebViewPanel* home = WebViewPanel::if_built())
        home->load_cloud_url(from_u8(orca->build_web_session_complete_url(token_hash, state)));
}

void GUI_App::on_user_login_handle(wxCommandEvent &evt)
{
    if (!m_agent) { return; }
    // Must precede the stealth check below.
    app_config->set_cloud_logged_in(m_agent->is_user_login(ORCA_CLOUD_PROVIDER));
    if (app_config->get_stealth_mode()) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": stealth mode enabled, skipping cloud connection";
        return;
    }

    int online_login = evt.GetInt();
    std::string provider = evt.GetString().ToStdString();
    if (provider.empty()) provider = ORCA_CLOUD_PROVIDER;

    // Reset 401 grace period so transient token-propagation 401s
    // during login warmup don't trigger immediate logout.
    m_last_401_error_time = std::chrono::steady_clock::now();

    m_agent->connect_server();
    // get machine list
    DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return;

    boost::thread update_thread = boost::thread([dev, provider] {
        dev->update_user_machine_list_info(provider);
    });

    if (online_login && provider == ORCA_CLOUD_PROVIDER) {
        // The steps below run synchronously on the UI thread (cloud plugin fetch and
        // user-preset load both block on network/disk). Show an indeterminate progress
        // dialog so the window isn't frozen without feedback. Percentages are cosmetic
        // milestones, not measured progress.
        ProgressDialog dlg(_L("Loading"), _L("Syncing your account…"), 100, mainframe, wxPD_AUTO_HIDE | wxPD_APP_MODAL);

        dlg.Update(10, _L("Migrating presets…"));
        maybe_migrate_user_presets_on_login();
        remove_user_presets();
        enable_user_preset_folder(true);

        dlg.Update(40, _L("Fetching plugins…"));
        PluginManager::instance().fetch_plugins_from_cloud();
        if (m_plugins_dlg)
            m_plugins_dlg->update_plugin_dialog_ui();

        dlg.Update(70, _L("Loading user presets…"));
        preset_bundle->load_user_presets(m_agent->get_user_id(provider), ForwardCompatibilitySubstitutionRule::Enable);
        mainframe->update_side_preset_ui();

        dlg.Update(100);
        GUI::wxGetApp().mainframe->show_sync_dialog();
    }

    // Ensure sync thread starts after login completes (regardless of login type).
    // Safe: start_sync_user_preset() has a dedup guard (m_user_sync_token) to prevent duplicate threads.
    if (app_config->get("sync_user_preset") == "true") {
        start_sync_user_preset();
    }

    // Re-seed the embedded OrcaCloud pane if it is already open, so it picks up the new session
    // without waiting for the next open. On a fresh login or account switch this invalidates any
    // in-flight handoff for the previous account and loads the Start URL with the new user_id, so
    // the page drops the old account and re-requests (guide §8).
    ++m_cloud_handoff_gen;
    m_cloud_handoff_state.clear();
    if (WebViewPanel* home = WebViewPanel::if_built())
        if (home->cloud_mode_active())
            home->set_cloud_mode(true, cloud_webview_handoff(m_cloud_open_path));
}


void GUI_App::check_track_enable()
{
    // Orca: telemetry only exists on the BBL cloud agent; always disable it.
    if (m_agent) {
        m_agent->track_enable(false);
        m_agent->track_remove_files();
    }
}

void GUI_App::on_user_login(wxCommandEvent &evt)
{
    if (!m_agent) { return; }
    int online_login = evt.GetInt();
    std::string provider = evt.GetString().ToStdString();
    if (provider.empty()) provider = ORCA_CLOUD_PROVIDER;

    // check privacy before handle
    check_privacy_version(online_login, provider);
    check_track_enable();
}

bool GUI_App::is_studio_active()
{
    auto curr_time = std::chrono::system_clock::now();
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(curr_time - last_active_point);
    if (diff.count() < STUDIO_INACTIVE_TIMEOUT) {
        return true;
    }
    return false;
}

void GUI_App::reset_to_active()
{
    last_active_point = std::chrono::system_clock::now();
}

namespace
{

struct UpdaterQuery
{
    std::string iid;
    std::string version;
    std::string os;
    std::string arch;
    std::string os_info;
};

std::string detect_updater_os_info()
{
    wxString description = wxPlatformInfo::Get().GetOperatingSystemDescription();
#if defined(__LINUX__) || defined(__linux__)
    wxLinuxDistributionInfo distro = wxGetLinuxDistributionInfo();
    if (!distro.Id.empty()) {
        wxString normalized = distro.Id;
        if (!distro.Release.empty())
            normalized << " " << distro.Release;
        normalized.Trim(true);
        normalized.Trim(false);
        if (!normalized.empty())
            description = normalized;
    }
#endif
    if (description.empty())
        description = wxGetOsDescription();

    //Orca: workaround: wxGetOsVersion can't recognize Windows 11
    // For Windows, use actual version numbers to properly detect Windows 11
    // Windows 11 starts at build 22000
#if defined(_WIN32)
    int major = 0, minor = 0, micro = 0;
    wxGetOsVersion(&major, &minor, &micro);
    if (micro >= 22000) {
        // replace Windows 10 with Windows 11
        description.Replace("Windows 10", "Windows 11");
    }
#endif
    std::string os_info = description.ToStdString();
    boost::replace_all(os_info, "\r", " ");
    boost::replace_all(os_info, "\n", " ");
    boost::algorithm::trim(os_info);
    if (os_info.size() > 120)
        os_info.resize(120);
    boost::algorithm::to_lower(os_info);
    return os_info;
}

std::string detect_updater_version()
{
    return SoftFever_VERSION;
}

std::string detect_updater_iid(AppConfig* config)
{
    if (config == nullptr)
        return {};
    return instance_id::ensure(*config);
}

std::string encode_uri_component(const std::string& value)
{
    static constexpr const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size());
    for (unsigned char ch : value) {
        if ((ch >= 'A' && ch <= 'Z') ||
            (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~' ||
            ch == '!' || ch == '*' || ch == '(' || ch == ')' || ch == '\'') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('%');
            out.push_back(hex[(ch >> 4) & 0xF]);
            out.push_back(hex[ch & 0xF]);
        }
    }
    return out;
}

std::string build_updater_query(const UpdaterQuery& query)
{
    std::vector<std::pair<std::string, std::string>> params;

    auto add_param = [&params](const char* key, const std::string& value) {
        if (!value.empty())
            params.emplace_back(key, encode_uri_component(value));
    };

    add_param("iid", query.iid);
    add_param("v", query.version);
    add_param("os", query.os);
    add_param("arch", query.arch);
    add_param("os_info", query.os_info);

    std::sort(params.begin(), params.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.first < rhs.first;
    });

    if (params.empty())
        return {};

    std::string encoded;
    for (size_t idx = 0; idx < params.size(); ++idx) {
        if (idx > 0)
            encoded.push_back('&');
        encoded += params[idx].first;
        encoded.push_back('=');
        encoded += params[idx].second;
    }
    return encoded;
}

std::string base64url_encode(const unsigned char* data, std::size_t length)
{
    std::string encoded;
    encoded.resize(boost::beast::detail::base64::encoded_size(length));
    encoded.resize(boost::beast::detail::base64::encode(encoded.data(), data, length));
    std::replace(encoded.begin(), encoded.end(), '+', '-');
    std::replace(encoded.begin(), encoded.end(), '/', '_');
    while (!encoded.empty() && encoded.back() == '=')
        encoded.pop_back();
    return encoded;
}

std::optional<std::vector<unsigned char>> load_signature_key()
{
#if ORCA_UPDATER_SIG_KEY_AVAILABLE
    std::string key = ORCA_UPDATER_SIG_KEY_B64;
    boost::algorithm::trim(key);
    if (key.empty())
        return std::nullopt;

    key.erase(std::remove_if(key.begin(), key.end(), [](unsigned char ch) { return std::isspace(ch); }), key.end());
    std::replace(key.begin(), key.end(), '-', '+');
    std::replace(key.begin(), key.end(), '_', '/');
    while (key.size() % 4 != 0)
        key.push_back('=');

    std::string decoded;
    decoded.resize(boost::beast::detail::base64::decoded_size(key.size()));
    auto decode_result = boost::beast::detail::base64::decode(decoded.data(), key.data(), key.size());
    if (!decode_result.second)
        return std::nullopt;
    decoded.resize(decode_result.first);

    return std::vector<unsigned char>(decoded.begin(), decoded.end());
#else
    return std::nullopt;
#endif
}

const std::optional<std::vector<unsigned char>>& get_signature_key()
{
    static std::optional<std::vector<unsigned char>> cached;
    static bool loaded = false;
    if (!loaded) {
        cached = load_signature_key();
        loaded = true;
    }
    return cached;
}

std::string extract_path_from_url(const std::string& url)
{
    if (url.empty())
        return "/latest";

    std::string path;
    const auto scheme_pos = url.find("://");
    if (scheme_pos != std::string::npos) {
        const auto path_pos = url.find('/', scheme_pos + 3);
        if (path_pos != std::string::npos)
            path = url.substr(path_pos);
        else
            path = "/";
    } else {
        path = url;
    }

    const auto fragment_pos = path.find('#');
    if (fragment_pos != std::string::npos)
        path = path.substr(0, fragment_pos);

    const auto query_pos = path.find('?');
    if (query_pos != std::string::npos)
        path = path.substr(0, query_pos);

    if (path.empty())
        path = "/";
    return path;
}

void maybe_attach_updater_signature(Http& http, const std::string& canonical_query, const std::string& request_url)
{
    if (canonical_query.empty())
        return;

    const auto& key = get_signature_key();
    if (!key || key->empty())
        return;

    const auto now   = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
    const std::string timestamp = std::to_string(now.time_since_epoch().count());
    const std::string path      = extract_path_from_url(request_url);

    std::string string_to_sign = "GET\n";
    string_to_sign += path;
    string_to_sign += "\n";
    string_to_sign += canonical_query;
    string_to_sign += "\n";
    string_to_sign += timestamp;

    unsigned int digest_length = 0;
    unsigned char digest[EVP_MAX_MD_SIZE] = {};
    if (HMAC(EVP_sha256(), key->data(), static_cast<int>(key->size()),
             reinterpret_cast<const unsigned char*>(string_to_sign.data()),
             string_to_sign.size(), digest, &digest_length) == nullptr || digest_length == 0)
        return;

    const std::string signature = base64url_encode(digest, digest_length);
    http.header("X-Orca-Ts", timestamp);
    http.header("X-Orca-Sig", "v1:" + signature);
}

} // namespace

void GUI_App::check_new_version_sf(int by_user)
{
#ifdef __APPLE__
    // Sparkle runs the check and the install on macOS. The automatic call only schedules
    // its checks; Help > Check for Updates and a channel change check now.
    if (by_user == 0)
        MacUpdater::start();
    else
        MacUpdater::check_now();
    return;
#endif

    AppConfig* app_config = wxGetApp().app_config;
    auto version_check_url = app_config->version_check_url();

    UpdaterQuery query{
        detect_updater_iid(app_config),
        detect_updater_version(),
        platform_os_type(),
        platform_architecture(),
        detect_updater_os_info()
    };

    const std::string query_string = build_updater_query(query);
    if (!query_string.empty()) {
        const bool has_query = version_check_url.find('?') != std::string::npos;
        if (!has_query)
            version_check_url.push_back('?');
        else if (!version_check_url.empty() && version_check_url.back() != '&' && version_check_url.back() != '?')
            version_check_url.push_back('&');
        version_check_url += query_string;
    }

    // Read on the UI thread: the response is resolved on the Http worker thread.
    const InstallFlavour flavour            = current_install_flavour();
    const UpdateChannel  channel            = effective_update_channel(app_config->update_channel(), flavour);
    const std::string    install_root       = app_install_root();
    const std::string    installed_artifact = app_config->installed_artifact(install_root);
    const std::string    installed_channel  = app_config->installed_channel(install_root);

    auto http = Http::get(version_check_url);
    maybe_attach_updater_signature(http, query_string, version_check_url);

    http.header("accept", "application/vnd.github.v3+json")
        .tls_verify(true)
        .timeout_connect(5)
        .timeout_max(10)
        .on_error([this, by_user](std::string body, std::string error, unsigned http_status) {
          (void)body;
          BOOST_LOG_TRIVIAL(error) << format("Error getting: `%1%`: HTTP %2%, %3%", "check_new_version_sf", http_status,
                                             error);
          if (by_user != 0)
              report_update_check_failed();
        })
        .on_complete([this, by_user, channel, installed_artifact, installed_channel, flavour](std::string body, unsigned http_status) {
          // Both answers are applied on the UI thread. While the update dialog is modal it owns
          // the candidate it shows, so a check that completes meanwhile is dropped rather than
          // replacing or clearing that candidate under the user.
          auto clear_candidate = [this, by_user, channel, flavour](const std::string& reason) {
            if (m_update_dialog_open)
                return;
            // The channel may have changed while the request was in flight: a reply for
            // the old one must not clear the candidate of the new one.
            if (effective_update_channel(this->app_config->update_channel(), flavour) != channel)
                return;
            // The notification is gone, so the same candidate must be able to notify
            // again once a later check resolves it.
            clear_update_candidate();
            if (by_user != 0) {
                if (reason_is_up_to_date(reason))
                    no_new_version();
                else
                    report_update_check_failed();
            }
          };
          if (http_status != 200) {
            // The request failed, which says nothing about the release on offer: keep the
            // candidate, its notification and its poll rather than discard a verified update.
            BOOST_LOG_TRIVIAL(warning) << "Update check answered HTTP " << http_status << "; keeping the current release";
            if (http_status != 304 && by_user != 0)
                report_update_check_failed();
            return;
          }
          try {
            boost::trim(body);

            const UpdateCandidate candidate = resolve_update(body, channel, installed_artifact, installed_channel,
                                                             SoftFever_VERSION, flavour, platform_architecture());

            if (candidate.reason == "unreadable") {
                // The body was not a release list at all, such as a proxy's page or a truncated
                // reply. That is a failed check, so the release on offer stays, and a manual
                // check says so rather than claiming the running build is the newest.
                BOOST_LOG_TRIVIAL(warning) << "Could not read the update response; keeping the current release";
                if (by_user != 0)
                    report_update_check_failed();
                return;
            }

            if (!candidate.available) {
                BOOST_LOG_TRIVIAL(info) << "No update offered: " << candidate.reason;
                GUI::wxGetApp().CallAfter([clear_candidate, reason = candidate.reason] { clear_candidate(reason); });
                return;
            }

            GUI::wxGetApp().CallAfter([this, by_user, candidate, flavour] {
                if (m_update_dialog_open)
                    return;
                // The channel may have changed while the request was in flight.
                if (effective_update_channel(this->app_config->update_channel(), flavour) != candidate.channel) {
                    m_update_candidate = UpdateCandidate();
                    return;
                }
                m_update_candidate = candidate;
                wxCommandEvent* evt = new wxCommandEvent(EVT_SLIC3R_VERSION_ONLINE);
                evt->SetString(from_u8(candidate.version_label));
                evt->SetInt(by_user);
                QueueEvent(evt);
            });
          } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "Could not read the update response; keeping the current release";
            if (by_user != 0)
                report_update_check_failed();
          }
        });

    http.perform();
}

// return true if handled
bool GUI_App::process_network_msg(std::string dev_id, std::string msg)
{
    if (dev_id.empty()) {
        if (msg == "wait_info") {
            BOOST_LOG_TRIVIAL(info) << "process_network_msg, wait_info";
            Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
            if (!dev)
                return true;
            MachineObject* obj = dev->get_selected_machine();
            if (obj && m_agent)
                m_agent->install_device_cert(obj->get_dev_id(), obj->is_lan_mode_printer());
            if (!m_show_error_msgdlg) {
                MessageDialog msg_dlg(nullptr, _L("Retrieving printer information, please try again later."), "", wxAPPLY | wxOK);
                m_show_error_msgdlg = true;
                msg_dlg.ShowModal();
                m_show_error_msgdlg = false;
            }
            return true;
        }
        else if (msg == "update_studio") {
            BOOST_LOG_TRIVIAL(info) << "process_network_msg, update_studio";
            if (!m_show_error_msgdlg) {
                MessageDialog msg_dlg(nullptr, _L("Please try updating OrcaSlicer and then try again."), "", wxAPPLY | wxOK);
                m_show_error_msgdlg = true;
                msg_dlg.ShowModal();
                m_show_error_msgdlg = false;
            }
            return true;
        }
        else if (msg == "update_fixed_studio") {
            BOOST_LOG_TRIVIAL(info) << "process_network_msg, update_fixed_studio";
            if (!m_show_error_msgdlg) {
                MessageDialog msg_dlg(nullptr, _L("Please try updating OrcaSlicer and then try again."), "", wxAPPLY | wxOK);
                m_show_error_msgdlg = true;
                msg_dlg.ShowModal();
                m_show_error_msgdlg = false;
            }
            return true;
        }
        else if (msg == "cert_expired") {
            BOOST_LOG_TRIVIAL(info) << "process_network_msg, cert_expired";
            if (!m_show_error_msgdlg) {
                MessageDialog msg_dlg(nullptr, _L("The certificate has expired. Please check the time settings or update OrcaSlicer and try again."), "", wxAPPLY | wxOK);
                m_show_error_msgdlg = true;
                msg_dlg.ShowModal();
                m_show_error_msgdlg = false;
            }
            return true;
        }
        else if (msg == "cert_revoked") {
            BOOST_LOG_TRIVIAL(info) << "process_network_msg, cert_revoked";
            if (!m_show_error_msgdlg) {
                MessageDialog msg_dlg(nullptr, _L("The certificate is no longer valid and the printing functions are unavailable."), "", wxAPPLY | wxOK);
                m_show_error_msgdlg = true;
                msg_dlg.ShowModal();
                m_show_error_msgdlg = false;
            }
            return true;
        }
        else if (msg == "update_firmware_studio") {
            BOOST_LOG_TRIVIAL(info) << "process_network_msg, firmware internal error";
            if (!m_show_error_msgdlg) {
                MessageDialog msg_dlg(nullptr, _L("Internal error. Please try upgrading the firmware and OrcaSlicer version. If the issue persists, contact support."), "", wxAPPLY | wxOK);
                m_show_error_msgdlg = true;
                msg_dlg.ShowModal();
                m_show_error_msgdlg = false;
            }
            return true;
        }
        else if (msg == "unsigned_studio") {
            BOOST_LOG_TRIVIAL(info) << "process_network_msg, unsigned_studio";
            // Plugin re-emits this on every subscribe retry; latch it so it shows
            // once per connection episode.
            if (!m_show_error_msgdlg && !m_unsigned_plugin_warning_shown) {
                m_unsigned_plugin_warning_shown = true;
                MessageDialog
                    msg_dlg(nullptr,
                            _L("To use OrcaSlicer with Bambu Lab printers, you need to enable LAN mode and Developer mode on your printer.\n\n"
                               "Please go to your printer's settings and:\n"
                               "1. Turn on LAN mode\n"
                               "2. Enable Developer mode\n\n"
                               "Developer mode allows the printer to work exclusively through local network access, "
                               "enabling full functionality with OrcaSlicer."),
                            _L("Network Plug-in Restriction"), wxAPPLY | wxOK);
                m_show_error_msgdlg = true;
                msg_dlg.ShowModal();
                m_show_error_msgdlg = false;
            }
            return true;
        }
    }
    else if (msg == "device_cert_installed") {
        BOOST_LOG_TRIVIAL(info) << "process_network_msg, device_cert_installed";
        if (Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager()) {
            if (MachineObject* obj = dev->get_my_machine(dev_id)) {
                obj->update_device_cert_state(true);
            }
        }
        return true;
    }
    else if (msg == "device_cert_uninstalled") {
        BOOST_LOG_TRIVIAL(info) << "process_network_msg, device_cert_uninstalled";
        if (Slic3r::DeviceManager *dev = Slic3r::GUI::wxGetApp().getDeviceManager()) {
            if (MachineObject* obj = dev->get_my_machine(dev_id)){
                obj->update_device_cert_state(false);
            }
        }
        return true;
    }

    return false;
}

namespace {

// Name of the updater helper as it ships with the application.
#ifdef _WIN32
constexpr const char* updater_helper_name = "OrcaSlicerUpdater.exe";
#else
constexpr const char* updater_helper_name = "OrcaSlicerUpdater";
#endif

// The two jobs a helper can be handed while the other one is still running. Each job has
// its own handoff file, so a prefetch helper cannot consume the install job's file (and
// leave the application closed with no helper to finish), or delete it before the
// installed helper reads it.
constexpr const char* updater_install_job  = "install";
constexpr const char* updater_prefetch_job = "prefetch";

// Where the helper ships, in lookup order relative to `exe_dir`: the updater folder
// of a packaged install, then beside the executable (a development build). Only
// Windows starts it: macOS hands the whole update to Sparkle.
std::vector<fs::path> updater_helper_candidates(const fs::path& exe_dir)
{
    return {exe_dir / "updater" / updater_helper_name, exe_dir / updater_helper_name};
}

// The copy extract_updater_helper() left in the cache, if any. Preferred, because a prefetch
// helper may still run from it and Windows cannot replace a running binary.
std::string extracted_updater_helper(const fs::path& helper_dir)
{
    for (const fs::path& candidate : updater_helper_candidates(helper_dir)) {
        boost::system::error_code ec;
        if (fs::is_regular_file(candidate, ec))
            return candidate.string();
    }
    return {};
}

// A short fingerprint of the helper, so a later start can tell that the copy in the cache
// is the one it would write anyway.
std::string helper_source_stamp(const fs::path& source)
{
    boost::system::error_code ec;
    const auto              size = fs::file_size(source, ec);
    if (ec)
        return {};
    const auto time = fs::last_write_time(source, ec);
    if (ec)
        return {};
    return std::to_string(size) + "-" + std::to_string(static_cast<long long>(time));
}

std::string read_helper_stamp(const fs::path& path)
{
    boost::nowide::ifstream in(path.string());
    if (!in)
        return {};
    std::string stamp;
    std::getline(in, stamp);
    return stamp;
}

void write_helper_stamp(const fs::path& path, const std::string& stamp)
{
    boost::nowide::ofstream out(path.string(), std::ios::trunc);
    if (out)
        out << stamp;
}

#ifdef _WIN32
// Adds to `names` every DLL beside `exe_dir` that `binary` imports, directly or through
// another of those DLLs. The images are mapped as data, so nothing runs and no dependency
// is resolved; a DLL Windows owns is left to Windows. The helper shares this tree with the
// whole application, and OrcaSlicer.dll alone is hundreds of megabytes it never loads.
void collect_imported_dlls(const fs::path& binary, const fs::path& exe_dir, std::set<std::string>& names,
                           std::set<std::string>& visited)
{
    std::string key = binary.filename().string();
    boost::algorithm::to_lower(key);
    if (!visited.insert(key).second)
        return;

    HMODULE module = ::LoadLibraryExW(binary.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (module == nullptr)
        return;
    // Not `FreeModule`: winbase.h defines that as a macro for FreeLibrary.
    struct FreeModuleHandle
    {
        HMODULE module;
        ~FreeModuleHandle() { ::FreeLibrary(module); }
    } free_module{ module };

    // A handle from LOAD_LIBRARY_AS_IMAGE_RESOURCE is the image base with the low bits set
    // (LDR_IS_IMAGEMAPPING) unless the module is loaded already, so the headers are read at
    // the address those bits are cleared from. FreeLibrary takes the handle as it came.
    const auto* base = reinterpret_cast<const char*>(reinterpret_cast<std::uintptr_t>(module) & ~std::uintptr_t(3));

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return;

    auto name_at = [base](DWORD rva) -> std::string { return rva == 0 ? std::string() : std::string(base + rva); };
    std::vector<std::string> imported;
    const auto&              import_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (import_dir.VirtualAddress != 0 && import_dir.Size >= sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        const auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + import_dir.VirtualAddress);
        for (; descriptor->Name != 0; ++descriptor)
            imported.push_back(name_at(descriptor->Name));
    }
    const auto& delay_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (delay_dir.VirtualAddress != 0 && delay_dir.Size >= sizeof(IMAGE_DELAYLOAD_DESCRIPTOR)) {
        const auto* descriptor = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(base + delay_dir.VirtualAddress);
        for (; descriptor->DllNameRVA != 0; ++descriptor)
            // The descriptor is RVA-based in every image built here, as IatHook assumes.
            imported.push_back(name_at(descriptor->DllNameRVA));
    }

    for (const std::string& name : imported) {
        const fs::path beside = exe_dir / name;
        boost::system::error_code ec;
        if (!fs::is_regular_file(beside, ec))
            continue;
        names.insert(name);
        collect_imported_dlls(beside, exe_dir, names, visited);
    }
}
#endif

// Copies the helper into the updater cache so it outlives the application, and returns the
// path to launch. Empty when no helper was found or the copy failed.
std::string extract_updater_helper_from(const fs::path& exe_dir, const fs::path& helper_dir)
{
    if (exe_dir.empty())
        return {};

    fs::path source;
    for (const fs::path& candidate : updater_helper_candidates(exe_dir)) {
        boost::system::error_code ec;
        if (fs::exists(candidate, ec)) {
            source = candidate;
            break;
        }
    }
    if (source.empty())
        return {};

    try {
        fs::create_directories(helper_dir);

        // A packaged install ships the helper in an `updater/` folder that also carries
        // the libraries it needs, so the folder is copied, not just the binary.
        const bool     ships_in_folder = source.parent_path().filename() == "updater";
        const fs::path source_tree     = ships_in_folder ? source.parent_path() : source;
        const fs::path target          = helper_dir / source_tree.filename();

        fs::path binary = target;
        if (ships_in_folder)
            binary /= source.filename();
#ifdef __APPLE__
        if (target.extension() == ".app")
            binary = target / "Contents/MacOS/OrcaSlicerUpdater";
#endif

        // The helper only changes when the application is updated. The stamp makes every
        // later start reuse the copy instead of rewriting it, and the DLLs beside it,
        // which happened on every start until a download was verified.
        const fs::path    stamp_file = helper_dir / (target.filename().string() + ".source");
        const std::string stamp      = helper_source_stamp(source);
        if (!stamp.empty() && read_helper_stamp(stamp_file) == stamp && fs::is_regular_file(binary))
            return binary.string();

        if (fs::exists(target)) {
            boost::system::error_code remove_ec;
            fs::remove_all(target, remove_ec);
            if (remove_ec) {
                // Usually a prefetch helper still running from the copy, or a root-owned one an
                // elevated install left behind. It is the same build with the same pins, so
                // reuse it instead of reporting the updater as missing.
                const std::string existing = extracted_updater_helper(helper_dir);
                if (!existing.empty()) {
                    BOOST_LOG_TRIVIAL(warning) << "Could not replace the updater helper at " << target.string() << ": "
                                               << remove_ec.message() << "; using the copy already extracted at "
                                               << existing;
                    return existing;
                }
                BOOST_LOG_TRIVIAL(error) << "Could not replace the updater helper at " << target.string() << ": "
                                         << remove_ec.message();
                return {};
            }
        }
        fs::copy(source_tree, target, fs::copy_options::recursive | fs::copy_options::overwrite_existing);

        bool complete = true;
#ifdef _WIN32
        // The helper folder carries its own libraries, but wxWidgets lives beside the
        // executable. Copy the DLLs it loads too, or the helper cannot start once the
        // install tree is renamed. Nothing to do when the helper already sits beside the exe.
        if (ships_in_folder) {
            std::set<std::string> imported;
            std::set<std::string> visited;
            collect_imported_dlls(source, exe_dir, imported, visited);

            std::vector<fs::path> libraries;
            if (!imported.empty()) {
                BOOST_LOG_TRIVIAL(info) << "The updater helper needs " << imported.size() << " of the libraries beside "
                                        << exe_dir.string();
                for (const std::string& name : imported)
                    libraries.push_back(exe_dir / name);
            } else {
                // The import tables could not be read, or name nothing here: copy all of the
                // DLLs, as before, rather than leave the helper without a library.
                BOOST_LOG_TRIVIAL(warning) << "Found no library the updater helper imports beside " << exe_dir.string()
                                           << "; copying every DLL there";
                boost::system::error_code iter_ec;
                for (fs::directory_iterator it(exe_dir, iter_ec), end; !iter_ec && it != end; it.increment(iter_ec)) {
                    const fs::path file = it->path();
                    if (file.extension() == ".dll")
                        libraries.push_back(file);
                }
                if (iter_ec)
                    BOOST_LOG_TRIVIAL(warning) << "Could not read " << exe_dir.string()
                                               << " for the updater helper's libraries: " << iter_ec.message();
            }

            for (const fs::path& file : libraries) {
                boost::system::error_code copy_ec;
                fs::copy_file(file, target / file.filename(), fs::copy_options::overwrite_existing, copy_ec);
                if (copy_ec) {
                    complete = false;
                    BOOST_LOG_TRIVIAL(warning) << "Could not copy " << file.string() << " next to the updater helper: "
                                               << copy_ec.message();
                }
            }
        }
#endif

        // Only a complete copy is stamped: a failed one is retried on the next start.
        if (complete && !stamp.empty())
            write_helper_stamp(stamp_file, stamp);

#ifdef __APPLE__
        if (target.extension() == ".app")
            ; // the binary inside the bundle is runnable as it is
        else
            // A bare helper was copied as a file: keep it runnable.
            fs::permissions(binary, fs::status(binary).permissions() | fs::perms::owner_exe);
#else
        fs::permissions(binary, fs::status(binary).permissions() | fs::perms::owner_exe);
#endif
        return binary.string();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Could not extract the updater helper: " << e.what();
        return {};
    }
}

// Extracts the helper from the running install into its cache.
std::string extract_updater_helper()
{
    return extract_updater_helper_from(fs::path(app_exe_path()).parent_path(), fs::path(updater_helper_dir()));
}

// The helper extracted at startup, or extracted now when that copy failed or was
// already taken. An exception from the background task must not reach the caller.
std::string take_updater_helper(std::future<std::string>& future)
{
    std::string helper;
    try {
        if (future.valid())
            helper = future.get();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Could not take the prepared updater helper: " << e.what();
    }
    if (helper.empty())
        helper = extract_updater_helper();
    return helper;
}

// The handoff the prefetch and the install paths write. It names the tree the
// application runs from, so a prefetch and the install that follows it agree on
// where the build goes.
UpdateHandoff make_update_handoff(const UpdateCandidate& candidate)
{
    UpdateHandoff handoff;
    handoff.channel       = update_channel_key(candidate.channel);
    handoff.version       = candidate.version;
    handoff.version_label = candidate.version_label;
    handoff.asset_name    = candidate.asset.name;
    handoff.url           = candidate.asset.url;
    handoff.digest        = candidate.asset.digest;
    handoff.size          = candidate.asset.size;
    handoff.flavour       = install_flavour_key(current_install_flavour());
    handoff.install_root  = app_install_root();
    // The tree did not move, so the new build starts from the copy this one runs from.
    handoff.exe_path      = app_exe_path();
    handoff.cache_dir     = update_cache_dir();
    handoff.parent_pid    = get_current_pid();
    handoff.log_path      = updater_log_path();
    handoff.lock_path     = updater_lock_path();
    // The helper's window shows the startup splash, so it follows the theme this window uses.
    handoff.theme         = wxGetApp().dark_mode() ? "dark" : "light";
    return handoff;
}

// Starts the helper with the handoff and the mode flags it was asked for, from the helper's
// own folder: it outlives this process and must not keep the log folder as its working
// directory. Returns its process id, 0 when wx could not start it.
long launch_updater_helper(const std::string& helper, std::initializer_list<const wchar_t*> flags,
                           const std::string& job)
{
    wxExecuteEnv exec_env;
    exec_env.cwd = from_u8(updater_helper_dir());

    const wxString              helper_path  = from_u8(helper);
    const wxString              handoff_path = from_u8(updater_handoff_path(job));
    std::vector<const wchar_t*> argv;
    argv.push_back(helper_path.wc_str());
    argv.push_back(L"--handoff");
    argv.push_back(handoff_path.wc_str());
    argv.insert(argv.end(), flags.begin(), flags.end());
    argv.push_back(nullptr);

    return wxExecute(argv.data(), wxEXEC_ASYNC, nullptr, &exec_env);
}

// A pid wx reports is not a helper that runs: a process that stops while it loads, from a
// missing DLL or an antivirus block, has one too. Give it a moment, then ask again.
bool helper_is_running(long pid)
{
    wxMilliSleep(500);
    return wxProcess::Exists(static_cast<int>(pid));
}

// True when this process runs from `path`. Compared on disk, so a differently spelled path still matches.
bool running_from(const std::string& path)
{
    boost::system::error_code ec;
    if (path.empty() || !fs::exists(fs::path(path), ec))
        return false;
    const bool same = fs::equivalent(fs::path(app_install_root()), fs::path(path), ec);
    return !ec && same;
}

// A recorded install needs neither the artifact nor its download directory any more: there
// is nothing left to resume. The helper's log stays, as the trail of the run that succeeded.
void clear_install_leftovers()
{
    // A prefetch helper from an earlier session can still be writing here: it holds the
    // download lock, not the install lock the caller keeps. Leave the directory alone while
    // it does; the next install settles it.
    const std::string download_lock = updater_download_lock_path();
    if (!acquire_install_lock(download_lock))
        return;

    boost::system::error_code ec;
    const std::string dir = updater_download_dir();
    // Everything but the lock file: deleting it while it is held would let a helper
    // create and lock a second file under the same name.
    for (fs::directory_iterator it(fs::path(dir), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path() == fs::path(download_lock))
            continue;
        fs::remove_all(it->path(), ec);
        if (ec)
            break;
    }
    if (ec)
        BOOST_LOG_TRIVIAL(warning) << "Could not delete the downloaded update at " << dir << ": "
                                   << ec.message();
    release_install_lock(download_lock);
}

// Releases a lock acquired by this scope unless the caller keeps it held past return.
struct ScopedInstallLock
{
    std::string path;
    ~ScopedInstallLock() { release(); }
    bool acquire(const std::string& lock_path)
    {
        if (!acquire_install_lock(lock_path))
            return false;
        path = lock_path;
        return true;
    }
    void release()
    {
        if (path.empty())
            return;
        release_install_lock(path);
        path.clear();
    }
    void keep() { path.clear(); }
};

} // namespace

void GUI_App::set_skip_version(bool skip)
{
    BOOST_LOG_TRIVIAL(info) << "set_skip_version, skip = " << skip << ", version = " << m_update_candidate.version_label;
    // The cleanup below needs the asset name after the candidate is gone.
    const std::string asset_name = m_update_candidate.asset.name;
    std::string skip_version = app_config->get("skip_version");
    if (skip) {
        update_skip_values(m_update_candidate, skip_version);
        m_prefetching_artifact.clear();
    } else {
        skip_version.clear();
    }
    app_config->set("skip_version", skip_version);

    if (skip) {
        clear_update_candidate();
        // Skip means "do not tell me about this build", so the cached artifact goes too.
        drop_cached_update(asset_name);
    }
}

bool GUI_App::start_in_app_update()
{
    // Without an asset there is no URL or digest to hand off; the helper would refuse
    // the job. The caller opens the Store or the release page instead.
    if (!can_install_in_app(m_update_candidate, current_install_flavour())) {
        BOOST_LOG_TRIVIAL(warning) << "Not starting an in-app update: no asset for this installation";
        return false;
    }

    set_updater_paths();

    // Refuse while this app has a local job: an install closes the app and would lose it.
    if (this->plater_ != nullptr && (this->plater_->is_background_process_slicing() ||
                                     this->plater_->is_export_gcode_scheduled())) {
        MessageDialog dlg(this->mainframe,
                          _L("Wait for the current job to finish before installing this update."),
                          _L("Update in progress"), wxOK | wxICON_INFORMATION);
        dlg.ShowModal();
        return false;
    }

    ScopedInstallLock install_lock;
    if (!install_lock.acquire(updater_lock_path())) {
        MessageDialog dlg(this->mainframe, _L("An update is already in progress."), _L("Update in progress"),
                          wxOK | wxICON_INFORMATION);
        dlg.ShowModal();
        return false;
    }

    // A prefetch helper may still be writing this build's .part: a second helper would resume
    // it and the digest would fail. Its lock says so, and this one is held until the process
    // exits, so no prefetch starts again during the close.
    ScopedInstallLock download_lock;
    if (!download_lock.acquire(updater_download_lock_path())) {
        install_lock.release();
        MessageDialog dlg(this->mainframe, _L("The update is still downloading. Try again in a moment."),
                          _L("Update"), wxOK | wxICON_INFORMATION);
        dlg.ShowModal();
        return false;
    }
    auto release_locks = [&] {
        download_lock.release();
        install_lock.release();
    };

    const UpdateHandoff handoff = make_update_handoff(m_update_candidate);
    // The helper refuses a URL that is not the named asset of an OrcaSlicer release, and it
    // does so after this process has closed. Check the same rule here, while the dialog is open.
    if (!is_release_download_url(handoff.url, handoff.asset_name)) {
        release_locks();
        MessageDialog dlg(this->mainframe, _L("Could not prepare the update."), _L("Update"), wxOK | wxICON_ERROR);
        dlg.ShowModal();
        return false;
    }

    // Extracted at startup on Windows, unless a previous update already took it.
    const std::string helper = take_updater_helper(m_updater_helper_future);
    if (helper.empty()) {
        release_locks();
        MessageDialog dlg(this->mainframe,
                          _L("The updater is missing from this installation. Opening the release page instead."),
                          _L("Update"), wxOK | wxICON_WARNING);
        dlg.ShowModal();
        wxLaunchDefaultBrowser(from_u8(m_update_candidate.release_url));
        // The page has been offered in place of the install, so the dialog is answered.
        return true;
    }

    // The helper's window is the startup splash, so it needs the same art. It is written
    // here, beside the helper, because the helper cannot read the application's bitmap cache.
    write_updater_splash_logo();

    if (!write_handoff(handoff, updater_install_job)) {
        release_locks();
        MessageDialog dlg(this->mainframe, _L("Could not prepare the update."), _L("Update"), wxOK | wxICON_ERROR);
        dlg.ShowModal();
        return false;
    }

    // The helper starts first, and waits for this process to exit before it touches the tree:
    // a helper that cannot start is reported by a window that is still there, and the candidate
    // stays offered for a retry.
    const long helper_pid = launch_updater_helper(helper, {}, updater_install_job);
    if (helper_pid <= 0 || !helper_is_running(helper_pid)) {
        if (helper_pid > 0)
            wxProcess::Kill(static_cast<int>(helper_pid));
        release_locks();
        remove_handoff(updater_install_job);
        MessageDialog dlg(this->mainframe, _L("Could not start the updater."), _L("Update"), wxOK | wxICON_ERROR);
        dlg.ShowModal();
        return false;
    }

    // Close the app before the helper installs: the running binary cannot be replaced.
    // Close(false) keeps the normal prompts (save project, empty the print queue).
    if (!mainframe || !mainframe->Close(false)) {
        // The close was refused, so the helper must not wait for a process that stays up.
        wxProcess::Kill(static_cast<int>(helper_pid));
        release_locks();
        remove_handoff(updater_install_job);
        return false;
    }
    // Held until this process exits: the helper takes them over once it has.
    install_lock.keep();
    download_lock.keep();
    return true;
}

bool GUI_App::prefetch_update()
{
    // Without an asset there is no URL or digest to hand off; the helper would refuse the job.
    if (!can_install_in_app(m_update_candidate, current_install_flavour())) {
        BOOST_LOG_TRIVIAL(info) << "Not prefetching the update: no asset for this installation";
        return false;
    }

    set_updater_paths();

    // A second check before the install finds the same artifact; it needs no second download.
    const std::string artifact = m_update_candidate.identity();
    if (artifact == m_prefetching_artifact) {
        BOOST_LOG_TRIVIAL(info) << "The background download of " << m_update_candidate.asset.name << " was already started";
        return true;
    }
    // It failed once this session: offer the release through the dialog instead of
    // fetching the same bytes again on every check.
    if (artifact == m_prefetch_failed_artifact) {
        BOOST_LOG_TRIVIAL(info) << "The background download of " << m_update_candidate.asset.name
                                << " failed earlier; not retrying it";
        return false;
    }

    // Extracted at startup on Windows, unless a previous update already took it.
    const std::string helper = take_updater_helper(m_updater_helper_future);
    if (helper.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "Not prefetching the update: the updater helper is missing";
        return false;
    }

    if (!write_handoff(make_update_handoff(m_update_candidate), updater_prefetch_job)) {
        BOOST_LOG_TRIVIAL(warning) << "Not prefetching the update: could not write the handoff";
        return false;
    }

    m_prefetching_artifact = artifact;
    if (launch_updater_helper(helper, {L"--silent"}, updater_prefetch_job) <= 0) {
        m_prefetching_artifact.clear();
        remove_handoff(updater_prefetch_job);
        BOOST_LOG_TRIVIAL(warning) << "Could not start the background download of " << m_update_candidate.asset.name;
        return false;
    }
    BOOST_LOG_TRIVIAL(info) << "Started the background download of " << m_update_candidate.asset.name;
    return true;
}

void GUI_App::show_update_dialog()
{
    // One dialog answers for one candidate. A check completing while it is open is dropped
    // (see check_new_version_sf), so opening a second would only stack modals.
    if (!m_update_candidate.available || m_update_dialog_open)
        return;

    // Stays set for the whole function, including the nested prompts a refused install can
    // show, so no check can swap the candidate the user answered for.
    m_update_dialog_open = true;
    struct ClearDialogFlag
    {
        bool& open;
        ~ClearDialogFlag() { open = false; }
    } clear_dialog_flag{ m_update_dialog_open };

    const bool install_in_app = can_install_in_app(m_update_candidate, current_install_flavour());

    // Destroyed before the action runs: the in-app update closes the main frame, which
    // would otherwise delete the dialog as a child and then again at scope exit.
    int answer = wxID_CANCEL;
    {
        UpdateVersionDialog dialog(this->mainframe);
        wxString channel_label;
        switch (m_update_candidate.channel) {
        case UpdateChannel::PreRelease: channel_label = _L("Pre-Release channel"); break;
        case UpdateChannel::Stable:     channel_label = _L("Stable channel"); break;
        }
        dialog.set_channel_label(channel_label);
        dialog.set_release_url(wxString::FromUTF8(m_update_candidate.release_url));
        dialog.set_install_in_app(install_in_app);
        dialog.set_downgrade(m_update_candidate.is_downgrade);
        dialog.set_same_version(m_update_candidate.same_version);
        dialog.update_version_info(wxString::FromUTF8(m_update_candidate.release_notes),
                                   wxString::FromUTF8(m_update_candidate.version_label));
        answer = dialog.ShowModal();
    }

    if (answer == wxID_YES) {
        // Store builds get updates from the Microsoft Store and Flatpak builds from
        // Flathub. Download-only installs open the asset itself.
        if (install_in_app) {
            // A refused install leaves the candidate, its notification and its poll in place:
            // the release is still on offer, and the artifact may still finish downloading.
            if (!start_in_app_update())
                return;
        } else {
            open_update_page(m_update_candidate);
        }
    }
    // The page, the helper or a dismissal answers for this candidate: nothing may remain
    // armed for it. The notified identity is kept, so dismissing the dialog stays quiet
    // for this session.
    clear_update_candidate(/*keep_notified_identity=*/true);
}

void GUI_App::notify_update_ready(bool verified)
{
    if (m_update_notified_identity == m_update_candidate.identity())
        return;
    NotificationManager* notifications = notification_manager();
    if (notifications == nullptr)
        return;

    // Warning is the only level that does not fade: Important disappears after 20 s.
    // A flavour that cannot install in place is offered the same way: its dialog opens the
    // Store, Flathub or the asset, and is the only place Skip this Version exists.
    const bool        installable = verified && can_install_in_app(m_update_candidate, current_install_flavour());
    const std::string text        = installable
                                        ? format(_u8L("OrcaSlicer %1% is ready to install."), m_update_candidate.version_label)
                                        : format(_u8L("OrcaSlicer %1% is available."), m_update_candidate.version_label);
    notifications->push_notification(NotificationType::AppUpdateReady,
                                     NotificationManager::NotificationLevel::WarningNotificationLevel,
                                     text,
                                     installable ? _u8L("Install update") : _u8L("View update"),
                                     [](wxEvtHandler*) {
                                         wxGetApp().CallAfter([] { wxGetApp().show_update_dialog(); });
                                         return true;
                                     });
    m_update_notified_identity = m_update_candidate.identity();
}

void GUI_App::drop_cached_update(const std::string& asset_name)
{
    set_updater_paths();

    const std::string dir = updater_download_dir();
    if (dir.empty())
        return;
    boost::system::error_code ec;
    if (!fs::is_directory(fs::path(dir), ec))
        return;

    // A prefetch helper started before a restart may still be writing the artifact, and an
    // install helper may be using it. Both take their own lock; while either is held the
    // file stays, and the next skipped check retries.
    ScopedInstallLock install_lock;
    if (!install_lock.acquire(updater_lock_path()))
        return;
    ScopedInstallLock download_lock;
    if (!download_lock.acquire(updater_download_lock_path()))
        return;
    remove_download(dir, asset_name);
}

void GUI_App::clear_update_candidate(bool keep_notified_identity)
{
    m_update_candidate = UpdateCandidate();
    if (!keep_notified_identity)
        m_update_notified_identity.clear();
    if (m_update_ready_timer)
        m_update_ready_timer->Stop();
    if (NotificationManager* notifications = notification_manager())
        notifications->close_notification_of_type(NotificationType::AppUpdateReady);
}

void GUI_App::start_update_ready_timer()
{
    if (m_update_ready_timer == nullptr) {
        m_update_ready_timer = new wxTimer(this, wxID_ANY);
        // Bound on its own id: a wildcard handler would also take every other app timer.
        Bind(wxEVT_TIMER, &GUI_App::on_update_ready_timer, this, m_update_ready_timer->GetId());
    }
    m_update_ready_timer->Start(15000);
}

void GUI_App::on_update_ready_timer(wxTimerEvent&)
{
    if (!m_update_candidate.available) {
        m_update_ready_timer->Stop();
        return;
    }
    // One stat per tick: the helper's verified marker only appears once it is done.
    if (!download_is_verified(updater_download_dir(), m_update_candidate.asset.name, m_update_candidate.asset.digest,
                              m_update_candidate.asset.size)) {
        // A helper that failed writes a note and exits: stop polling for a marker that
        // will not appear, drop the note, and offer the release through the dialog. A
        // silent failure would otherwise repeat the same download on every check, and the
        // user would only see a vague warning with no version and no Skip.
        std::string failure;
        if (read_update_failure(failure)) {
            BOOST_LOG_TRIVIAL(warning) << "The background update failed: " << failure;
            remove_update_failure();
            m_prefetch_failed_artifact = m_update_candidate.identity();
            m_prefetching_artifact.clear();
            m_update_ready_timer->Stop();
            notify_update_ready(false);
        }
        return;
    }
    m_prefetching_artifact.clear();
    m_update_ready_timer->Stop();
    notify_update_ready();
}

void GUI_App::finish_pending_update()
{
    set_updater_paths();
    app_config->migrate_installed_artifact(app_install_root());

    // The record is shared by every copy of the app in this cache. Only the copy it names
    // acts on it; the others leave it in place.
    InstallRecord record;
    const bool    has_record = read_install_record(record) && !record.target.empty() && running_from(record.target);
    if (has_record)
        // Under the running root, not the recorded spelling: the two name the same install
        // on disk but build different keys.
        app_config->set_installed_build(app_install_root(), record.channel, record.digest);

    // The lock also proves no helper is still running, so a pending record found
    // here is a leftover of a run that stopped. The installer removes the old copy
    // and writes the new one in place, so there is no backup to restore from the
    // record: it is dropped.
    const std::string lock_path = updater_lock_path();
    if (!acquire_install_lock(lock_path)) {
        BOOST_LOG_TRIVIAL(info) << "Update recovery deferred: an install is in progress";
        return;
    }

    PendingInstall pending;
    if (read_pending_install(pending)) {
        BOOST_LOG_TRIVIAL(info) << "Dropping a leftover pending update record";
        remove_pending_install();
    }

    if (has_record) {
        remove_install_record();
        clear_install_leftovers();
    }
    release_install_lock(lock_path);
}

void GUI_App::show_check_privacy_dlg(wxCommandEvent& evt)
{
    int online_login = evt.GetInt();
    std::string provider = evt.GetString().ToStdString();
    if (provider.empty()) provider = ORCA_CLOUD_PROVIDER;
    PrivacyUpdateDialog privacy_dlg(this->mainframe, wxID_ANY, _L("Privacy Policy Update"));
    privacy_dlg.Bind(EVT_PRIVACY_UPDATE_CONFIRM, [this, online_login, provider](wxCommandEvent &e) {
        app_config->set("privacy_version", privacy_version_info.version_str);
        app_config->set_bool("privacy_update_checked", true);
        request_user_handle(online_login, provider);
        });
    privacy_dlg.Bind(EVT_PRIVACY_UPDATE_CANCEL, [this, provider](wxCommandEvent &e) {
            app_config->set_bool("privacy_update_checked", false);
            if (m_agent) {
                BOOST_LOG_TRIVIAL(info) << "logout: Privacy update dialog cancelled.";
                m_agent->user_logout(false, provider);
                post_logout_to_webview(provider);
            }
        });

    privacy_dlg.set_text(privacy_version_info.description);
    privacy_dlg.on_show();
}

void GUI_App::on_show_check_privacy_dlg(int online_login, const std::string& provider)
{
    auto evt = new wxCommandEvent(EVT_CHECK_PRIVACY_SHOW);
    evt->SetInt(online_login);
    evt->SetString(wxString::FromUTF8(provider));
    wxQueueEvent(this, evt);
}

bool GUI_App::check_privacy_update()
{
    if (privacy_version_info.version_str.empty() || privacy_version_info.description.empty()
        || privacy_version_info.url.empty()) {
        return false;
    }

    std::string local_privacy_ver = app_config->get("privacy_version");
    auto curr_version = Semver::parse(local_privacy_ver);
    auto remote_version = Semver::parse(privacy_version_info.version_str);
    if (curr_version && remote_version) {
        if (*remote_version > *curr_version || app_config->get("privacy_update_checked") != "true") {
            return true;
        }
    }
    return false;
}

void GUI_App::on_check_privacy_update(wxCommandEvent& evt)
{
    int online_login = evt.GetInt();
    std::string provider = evt.GetString().ToStdString();
    if (provider.empty()) provider = ORCA_CLOUD_PROVIDER;
    bool result = check_privacy_update();
    if (result)
        on_show_check_privacy_dlg(online_login, provider);
    else
        request_user_handle(online_login, provider);
}

void GUI_App::check_privacy_version(int online_login, const std::string& provider)
{
    if (app_config->get_stealth_mode()) {
        request_user_handle(online_login);
        return;
    }

    std::string query_params = "?policy/privacy=00.00.00.00";
    std::string url = get_http_url(app_config->get_country_code()) + query_params;
    Slic3r::Http http = Slic3r::Http::get(url);

    http.header("accept", "application/json")
        .timeout_connect(TIMEOUT_CONNECT)
        .timeout_max(TIMEOUT_RESPONSE)
        .on_complete([this, online_login, provider](std::string body, unsigned) {
            try {
                json j = json::parse(body);
                if (j.contains("message")) {
                    if (j["message"].get<std::string>() == "success") {
                        if (j.contains("resources")) {
                            for (auto it = j["resources"].begin(); it != j["resources"].end(); it++) {
                                if (it->contains("type")) {
                                    if ((*it)["type"] == std::string("policy/privacy")
                                        && it->contains("version")
                                        && it->contains("description")
                                        && it->contains("url")
                                        && it->contains("force_update")) {
                                        privacy_version_info.version_str = (*it)["version"].get<std::string>();
                                        privacy_version_info.description = (*it)["description"].get<std::string>();
                                        privacy_version_info.url = (*it)["url"].get<std::string>();
                                        privacy_version_info.force_upgrade = (*it)["force_update"].get<bool>();
                                        break;
                                    }
                                }
                            }
                            CallAfter([this, online_login, provider]() {
                                auto evt = new wxCommandEvent(EVT_CHECK_PRIVACY_VER);
                                evt->SetInt(online_login);
                                evt->SetString(wxString::FromUTF8(provider));
                                wxQueueEvent(this, evt);
                            });
                        }
                    }
                }
            }
            catch (...) {
                request_user_handle(online_login, provider);
            }
        })
        .on_error([this, online_login, provider](std::string body, std::string error, unsigned int status) {
            request_user_handle(online_login, provider);
            BOOST_LOG_TRIVIAL(error) << "check privacy version error" << body;
    }).perform();
}

void GUI_App::no_new_version()
{
    wxCommandEvent* evt = new wxCommandEvent(EVT_SHOW_NO_NEW_VERSION);
    GUI::wxGetApp().QueueEvent(evt);
}

void GUI_App::report_update_check_failed()
{
    CallAfter([this] {
        if (m_update_dialog_open)
            return;
        show_dialog(_L("Could not check for updates. Try again later."));
    });
}

void GUI_App::no_update_checker()
{
    show_dialog(_L("This build has no update checker."));
}

std::string GUI_App::version_display = "";
std::string GUI_App::format_display_version()
{
    if (!version_display.empty()) return version_display;

    version_display = SoftFever_VERSION;
    return version_display;
}

std::string GUI_App::format_IP(const std::string& ip)
{
    std::string format_ip = ip;
    size_t pos_st = 0;
    size_t pos_en = 0;

    for (int i = 0; i < 2; i++) {
        pos_en = format_ip.find('.', pos_st + 1);
        if (pos_en == std::string::npos) {
            return ip;
        }
        format_ip.replace(pos_st, pos_en - pos_st, "***");
        pos_st = pos_en + 1;
    }

    return format_ip;
}

void GUI_App::show_dialog(wxString msg)
{
    if (m_info_dialog_content.empty()) {
        wxCommandEvent* evt = new wxCommandEvent(EVT_SHOW_DIALOG);
        evt->SetString(msg);
        GUI::wxGetApp().QueueEvent(evt);
        m_info_dialog_content = msg;
    }
}

void  GUI_App::push_notification(const MachineObject* obj, wxString msg, wxString title, UserNotificationStyle style)
{
    if (this->is_enable_multi_machine())
    {
        if (m_device_manager && (obj != m_device_manager->get_selected_machine()))
        {
            return;
        }
    }

    if (style == UserNotificationStyle::UNS_NORMAL)
    {
        if (m_info_dialog_content.empty())
        {
            wxCommandEvent* evt = new wxCommandEvent(EVT_SHOW_DIALOG);
            evt->SetString(msg);
            GUI::wxGetApp().QueueEvent(evt);
            m_info_dialog_content = msg;
        }
    }
    else if (style == UserNotificationStyle::UNS_WARNING_CONFIRM)
    {
        GUI::wxGetApp().CallAfter([msg, title]
            {
                GUI::MessageDialog msg_dlg(nullptr, msg, title, wxICON_WARNING | wxOK);
                msg_dlg.ShowModal();
            });
    }
}

bool GUI_App::reload_settings()
{
    if (preset_bundle && m_agent) {
        // Load user's personal presets
        std::map<std::string, std::map<std::string, std::string>> user_presets;
        int result = m_agent->get_user_presets(&user_presets);
        if (result != 0) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": get_user_presets failed with code " << result << ", skipping sync";
            return false;
        }
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << __LINE__ << " cloud user preset number is: " << user_presets.size();
        auto refresh_synced_ui = [this, user_presets = std::move(user_presets)]() mutable {
            if (is_closing() || !preset_bundle || !app_config || !mainframe)
                return;

            // Snapshot each collection's edited config BEFORE any mutation.
            // load_pending_vendors() via apply_vendor_config() can call select_preset(0)
            // resetting all selections to defaults and overwriting m_edited_preset.
            // The cloud load_user_presets() can also trigger select_preset() via
            // remove_users_preset() and overwrite m_edited_preset.config via load_user_preset().
            struct PresetSnapshot { std::string name; DynamicPrintConfig config; bool dirty; };
            auto snapshot_collection = [](const PresetCollection& col) -> PresetSnapshot {
                auto& sel = col.get_selected_preset();
                auto& ed  = col.get_edited_preset();
                return {sel.name, ed.config, sel.is_dirty};
            };
            PresetSnapshot print_snap    = snapshot_collection(preset_bundle->prints);
            PresetSnapshot filament_snap = snapshot_collection(preset_bundle->filaments);
            PresetSnapshot printer_snap  = snapshot_collection(preset_bundle->printers);

            // Check the user presets for any system vendors that need to be installed
            for (auto data : user_presets) {
                if (!check_preset_parent_available(data))
                    add_pending_vendor_preset(data);
            }
            load_pending_vendors();

            preset_bundle->load_user_presets(*app_config, user_presets, ForwardCompatibilitySubstitutionRule::Enable);
            // save_user_presets() never fills this list; cloud deletes go through m_cloud_delete_queue.
            std::map<std::string, std::string> unused_delete_list;
            preset_bundle->save_user_presets(*app_config, unused_delete_list);

            // Re-apply any edited config that was wiped during vendor loading or sync.
            auto restore_snapshot = [](PresetCollection& col, const PresetSnapshot& snap, const char* label) {
                auto& ed = col.get_edited_preset();
                bool changed = !ed.config.equals(snap.config);
                BOOST_LOG_TRIVIAL(info) << "reload_settings restore " << label
                    << ": snap_name=" << snap.name << " snap_dirty=" << snap.dirty
                    << " current_name=" << ed.name << " changed=" << changed;
                if (!snap.dirty) return; // nothing to protect, let cloud updates stand
                Preset* p = col.find_preset(snap.name, false, true);
                if (p && p->name == snap.name) {
                    BOOST_LOG_TRIVIAL(info) << "reload_settings RESTORING " << label
                        << ": name=" << snap.name;
                    // If the snapshot preset is not currently selected, re-select it first.
                    if (col.get_selected_preset().name != snap.name)
                        col.select_preset_by_name(snap.name, true);
                    ed = col.get_edited_preset();
                    ed.config = snap.config;
                    col.get_selected_preset().is_dirty = snap.dirty;
                    ed.is_dirty = snap.dirty;
                } else {
                    BOOST_LOG_TRIVIAL(info) << "reload_settings restore " << label
                        << ": preset not found name=" << snap.name;
                }
            };
            restore_snapshot(preset_bundle->prints, print_snap, "print");
            restore_snapshot(preset_bundle->filaments, filament_snap, "filament");
            restore_snapshot(preset_bundle->printers, printer_snap, "printer");

            // Orca: settings changed, refresh ui to reflect the new preset values
            mainframe->update_side_preset_ui();
            for (auto tab : tabs_list) {
                tab->reload_config();
                tab->update_changed_ui();
            }
            if (plater_) {
                plater_->sidebar().update_all_preset_comboboxes();
                plater_->normalize_bed_types(false);
            }
        };
        if (is_main_thread_active())
            refresh_synced_ui();
        else
            CallAfter(refresh_synced_ui);
        return true;
    }
    return false;
}

void GUI_App::check_legacy_user_filament_presets(bool by_user)
{
    // One check at a time: the startup check can come due while the manual one is open, and on macOS the menu bar
    // stays usable while a modal dialog is up.
    if (m_legacy_filament_check_running)
        return;
    if (!by_user && app_config->get_bool("legacy_user_filament_presets_dont_remind"))
        return;
    // The local copies may be older than the cloud ones another machine changed: migrating them would push changes
    // made against stale copies and conflict with the cloud. The startup check waits for the presets to be pulled.
    if (!by_user && m_user_preset_pull_pending) {
        m_legacy_filament_check_due = true;
        return;
    }
    // This check also answers a startup check that is still waiting.
    m_legacy_filament_check_due = false;
    m_legacy_filament_check_running = true;
    ScopeGuard running_guard([this] { m_legacy_filament_check_running = false; });

    const std::vector<LegacyUserFilamentPreset> legacy_presets = preset_bundle->legacy_user_filament_presets();
    if (legacy_presets.empty()) {
        if (by_user)
            MessageDialog(mainframe, _L("All your filament presets are available on the printers they were made for."),
                          _L("Migrate Filament Presets"), wxOK | wxICON_INFORMATION).ShowModal();
        return;
    }

    wxString message = _L("OrcaSlicer 2.5.0 restructured many system filament presets to fix incorrect profiles and prepare "
                          "for future features. As a result, the presets below no longer show on some printers they were made "
                          "for. Sorry for the trouble; this is a one-time fix.\n\n"
                          "Add those printers back to your presets now? Your presets are backed up first. You can also do this "
                          "later from Help > Migrate Filament Presets.") + "\n";
    for (const LegacyUserFilamentPreset &legacy : legacy_presets) {
        message += "\n" + format_wxstr(_L("%1% (based on %2%)"), legacy.preset, legacy.parent);
        for (const std::string &printer : legacy.printers)
            message += "\n    " + from_u8(printer);
    }
    RichMessageDialog dlg(mainframe, message, _L("Migrate Filament Presets"), wxYES | wxNO | wxICON_QUESTION);
    if (!by_user)
        dlg.ShowCheckBox(_L("Don't remind me again"));
    const bool migrate = dlg.ShowModal() == wxID_YES;
    if (dlg.IsCheckBoxChecked())
        app_config->set_bool("legacy_user_filament_presets_dont_remind", true);
    if (!migrate)
        return;

    const PresetBundle::LegacyUserFilamentPresetMigration migration = preset_bundle->migrate_legacy_user_filament_presets(legacy_presets);
    const std::string              &backup = migration.backup;
    const std::vector<std::string> &failed = migration.failed;
    if (backup.empty()) {
        show_error(mainframe, _L("Your presets could not be backed up, so they were not migrated."));
        return;
    }
    if (!migration.locked) {
        // The lock is also refused for a while after a miss, and when the lock file itself cannot be opened.
        show_error(mainframe, _L("The user presets folder could not be locked, so nothing was migrated. Another OrcaSlicer "
                                 "instance may be saving presets; try again later from Help > Migrate Filament Presets."));
        return;
    }
    if (failed.size() == legacy_presets.size()) {
        show_error(mainframe, format_wxstr(_L("Your filament presets could not be migrated. A backup of your presets was saved to:\n%1%"), backup));
        return;
    }
    // Ask the sync loop to push on its next pass instead of its next 60 s round, which shortens the time the migrated
    // presets stay unpushed.
    m_sync_user_presets_now.store(true, std::memory_order_release);
    preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
    mainframe->update_side_preset_ui();
    for (auto tab : tabs_list) {
        tab->reload_config();
        tab->update_changed_ui();
    }

    message = format_wxstr(_L("Your filament presets were migrated. Select them again in the filament list where you used them.\n\n"
                              "A backup of your presets was saved to:\n%1%"), backup);
    if (!failed.empty()) {
        message += "\n\n" + _L("These presets could not be migrated:");
        for (const std::string &name : failed)
            message += "\n" + from_u8(name);
    }
    MessageDialog(mainframe, message, _L("Migrate Filament Presets"), wxOK | (failed.empty() ? wxICON_INFORMATION : wxICON_WARNING)).ShowModal();
}

//BBS reload when logout
void GUI_App::remove_user_presets()
{
    if (preset_bundle && m_agent) {
        preset_bundle->remove_users_preset(*app_config);

        // Not remove user preset cache
        //std::string user_id = m_agent->get_user_id();
        //preset_bundle->remove_user_presets_directory(user_id);

        //update ui
        mainframe->update_side_preset_ui();
    }
}

// Check if the user's OrcaCloud profile directory is empty and offer to migrate
// existing profiles from the default or BambuCloud user folder.
// Returns true if migration was performed, false otherwise.
bool GUI_App::maybe_migrate_user_presets_on_login()
{
    namespace fs = boost::filesystem;

    BOOST_LOG_TRIVIAL(info) << "Migrate user presets to the OrcaCloud user folder if needed.";

    if (!m_agent || !m_agent->is_user_login())
        return false;

    std::string new_user_id = m_agent->get_user_id();
    if (new_user_id.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "Failed to get user ID, skipping migration.";
        return false;
    }

    fs::path user_base = fs::path(data_dir()) / PRESET_USER_DIR;
    fs::path target_dir = user_base / new_user_id;

    // Check if the user already has presets on OrcaCloud.
    // We must query the cloud (not the local folder) to avoid overwriting existing cloud profiles
    // that haven't been synced down yet (e.g. fresh install with existing cloud account).
    {
        std::map<std::string, std::map<std::string, std::string>> cloud_presets;
        int ret = m_agent->get_user_presets(&cloud_presets);
        if (ret == 0 && !cloud_presets.empty()) {
            BOOST_LOG_TRIVIAL(info) << "OrcaCloud already has " << cloud_presets.size()
                                    << " presets, skipping migration for user: " << new_user_id;
            return false;
        }
        if (ret != 0) {
            BOOST_LOG_TRIVIAL(warning) << "Failed to query OrcaCloud presets (error " << ret
                                       << "), skipping migration to avoid overwriting cloud data.";
            // If this looks like a transient 401 from token propagation delay (within grace period),
            // schedule one deferred retry so first-time users don't silently lose their preset migration.
            if (std::chrono::steady_clock::now() - m_last_401_error_time < std::chrono::seconds(30)
                && !m_migration_retry_pending.exchange(true)) {
                BOOST_LOG_TRIVIAL(info) << "Scheduling migration retry after token propagation window.";
                boost::thread([this]() {
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    CallAfter([this]() {
                        m_migration_retry_pending = false;
                        if (is_closing() || !m_agent || !m_agent->is_user_login()) return;
                        BOOST_LOG_TRIVIAL(info) << "Retrying preset migration after token propagation window.";
                        if (maybe_migrate_user_presets_on_login()) {
                            const std::string user_id = m_agent->get_user_id();
                            preset_bundle->load_user_presets(user_id, ForwardCompatibilitySubstitutionRule::Enable);
                            if (mainframe) mainframe->update_side_preset_ui();
                        }
                    });
                }).detach();
            }
            return false;
        }
        BOOST_LOG_TRIVIAL(info) << "OrcaCloud has no presets for user " << new_user_id << ", proceeding with migration check.";
    }

    // Helper to check if a local directory has any .json preset files.
    auto has_json_presets = [](const fs::path& dir) -> bool {
        try {
            if (!fs::exists(dir) || !fs::is_directory(dir))
                return false;
            boost::system::error_code ec;
            for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec) {
                    BOOST_LOG_TRIVIAL(warning) << "Error scanning directory " << dir << ": " << ec.message();
                    continue;
                }
                if (fs::is_regular_file(*it) && it->path().extension() == ".json")
                    return true;
            }
        } catch (const fs::filesystem_error& e) {
            BOOST_LOG_TRIVIAL(warning) << "Failed to scan directory for presets: " << e.what();
        }
        return false;
    };

    // Determine the source directory to migrate from.
    // Priority: 1) Bambu Cloud user folder (if user was logged in), 2) "default" folder, 3) any other user-ID folder
    fs::path source_dir;
    bool source_is_default = false;
    bool source_is_bbl = false;
    fs::path default_dir = user_base / DEFAULT_USER_FOLDER_NAME;

    // Check if the user was previously logged into Bambu Cloud and has presets there
    if (m_agent->is_user_login(BBL_CLOUD_PROVIDER)) {
        std::string bbl_user_id = m_agent->get_user_id(BBL_CLOUD_PROVIDER);
        if (!bbl_user_id.empty() && bbl_user_id != new_user_id) {
            fs::path bbl_dir = user_base / bbl_user_id;
            if (has_json_presets(bbl_dir)) {
                source_dir = bbl_dir;
                source_is_bbl = true;
                BOOST_LOG_TRIVIAL(info) << "Migration source: Bambu Cloud user folder: " << source_dir;
            }
        }
    }

    // Fallback to default folder
    if (source_dir.empty() && has_json_presets(default_dir)) {
        source_dir = default_dir;
        source_is_default = true;
        BOOST_LOG_TRIVIAL(info) << "Migration source: default user folder: " << source_dir;
    }

    // Last resort: scan for any other user-ID folder with presets
    if (source_dir.empty() && fs::exists(user_base) && fs::is_directory(user_base)) {
        for (auto& entry : fs::directory_iterator(user_base)) {
            if (!fs::is_directory(entry))
                continue;
            std::string folder_name = entry.path().filename().string();
            if (folder_name == new_user_id || folder_name == DEFAULT_USER_FOLDER_NAME)
                continue;
            if (has_json_presets(entry.path())) {
                source_dir = entry.path();
                BOOST_LOG_TRIVIAL(info) << "Migration source: user folder: " << source_dir;
                break;
            }
        }
    }

    if (source_dir.empty()) {
        BOOST_LOG_TRIVIAL(info) << "No existing user presets found to migrate.";
        return false;
    }

    // Ask the user for confirmation with a message tailored to the source type
    wxString source_description;
    if (source_is_bbl) {
        source_description = wxString::Format(
            _L("your Orca Cloud profile (user ID: \"%s\")"),
            from_u8(source_dir.filename().string()));
    } else if (source_is_default) {
        source_description = _L("your default profile");
    } else {
        source_description = wxString::Format(
            _L("a user profile (folder: \"%s\")"),
            from_u8(source_dir.filename().string()));
    }

    wxString msg = wxString::Format(
        _L("Existing user presets were found in %s.\n"
           "Do you want to migrate them to your OrcaCloud profile?\n"
           "This will copy your presets so they are available under your new account."),
        source_description);

    MessageDialog dlg(mainframe, msg, _L("Migrate User Presets"),
                      wxCENTER | wxYES_DEFAULT | wxYES_NO | wxICON_INFORMATION);
    if (dlg.ShowModal() != wxID_YES) {
        BOOST_LOG_TRIVIAL(info) << "User declined preset migration.";
        return false;
    }

    // Perform the migration using copy_directory_recursively in merge mode
    // to preserve any existing files (e.g. .info sync markers) in the target directory.
    try {
        wxBusyCursor busy;
        BOOST_LOG_TRIVIAL(info) << "Migrating user presets from " << source_dir << " to " << target_dir;

        auto info_filter = [](const std::string& filename) -> bool {
            // Return true to skip .info files
            return filename.size() >= 5 &&
                   filename.compare(filename.size() - 5, 5, ".info") == 0;
        };

        copy_directory_recursively(source_dir, target_dir, info_filter, /*merge_mode=*/true);
        BOOST_LOG_TRIVIAL(info) << "User preset migration completed successfully.";
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Failed to migrate user presets: " << ex.what();
        wxString err_msg = wxString::Format(
            _L("Failed to migrate user presets:\n%s"),
            from_u8(ex.what()));
        show_error(nullptr, err_msg);
        return false;
    }

    return true;
}

bool GUI_App::check_preset_parent_available(const std::pair<std::string, std::map<std::string, std::string>>& preset_data)
{
    auto it = preset_data.second.find(BBL_JSON_KEY_INHERITS);
    if (it == preset_data.second.end() || it->second.empty())
        return true;
    const std::string& inherits_name = it->second;
    // If contains "fdm_", "@System", and "@base", is a common base template that doesn't need to be installed
    if (inherits_name.find("fdm_") != std::string::npos || inherits_name.find("@System") != std::string::npos || inherits_name.find("@base") != std::string::npos)
        return true;

    if (preset_data.second.at(BBL_JSON_KEY_TYPE) == PRESET_IOT_PRINT_TYPE)
        return preset_bundle->prints.find_preset2(inherits_name) != nullptr;
    else if (preset_data.second.at(BBL_JSON_KEY_TYPE) == PRESET_IOT_PRINTER_TYPE)
        return preset_bundle->printers.find_preset2(inherits_name) != nullptr;
    else if (preset_data.second.at(BBL_JSON_KEY_TYPE) == PRESET_IOT_FILAMENT_TYPE)
        return preset_bundle->filaments.find_preset2(inherits_name) != nullptr;
    return true;
}

void GUI_App::add_pending_vendor_preset(const std::pair<std::string, std::map<std::string, std::string>>& preset_data)
{
    Preset::Type type = Preset::Type::TYPE_INVALID;
    if (preset_data.second.at(BBL_JSON_KEY_TYPE) == PRESET_IOT_PRINT_TYPE)
        type = Preset::Type::TYPE_PRINT;
    else if (preset_data.second.at(BBL_JSON_KEY_TYPE) == PRESET_IOT_PRINTER_TYPE)
        type = Preset::Type::TYPE_PRINTER;
    else if (preset_data.second.at(BBL_JSON_KEY_TYPE) == PRESET_IOT_FILAMENT_TYPE)
        type = Preset::Type::TYPE_FILAMENT;
    std::string inherits_name = preset_data.second.at(BBL_JSON_KEY_INHERITS);

    // Add the corresponding vendor
    std::string vendor_name = PresetBundle::find_preset_vendor(inherits_name, type);
    if (vendor_name.empty()) {
        // No vendor ships this preset's parent. An unnamed entry here becomes an
        // unnamed bundle at install time, which nothing can install.
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": no vendor carries " << inherits_name << ", skipping";
        return;
    }
    if (need_add_vendors.find(vendor_name) == need_add_vendors.end())
        need_add_vendors[vendor_name] = std::map<std::string, std::set<std::string>>();

    // Add printers/filament if applicable
    if (type == Preset::Type::TYPE_PRINTER) {
        // Extract float from preset name if present
        std::string model_name = inherits_name;
        std::regex float_regex(R"((\b\d+\.\d+))");
        std::smatch match;
        if (std::regex_search(model_name, match, float_regex) && match.size() > 1) {
            // Get variant i.e., nozzle diameter
            std::string nozzle_diameter = match[1].str();
            // Get model name
            model_name.erase(model_name.find(nozzle_diameter));
            model_name.erase(model_name.rfind(' '));
            if(need_add_vendors[vendor_name].find(model_name) == need_add_vendors[vendor_name].end())
                need_add_vendors[vendor_name][model_name] = std::set<std::string>();
            
            need_add_vendors[vendor_name][model_name].insert(nozzle_diameter);
        }
    }
    else if (type == Preset::Type::TYPE_FILAMENT) {
        need_add_filaments[inherits_name] = "true";
    }
}

void GUI_App::load_pending_vendors()
{
    if (need_add_vendors.size() == 0 && need_add_filaments.size() == 0)
        return;

    preset_bundle->apply_vendor_config(need_add_vendors, need_add_filaments, app_config, false);
    if (is_main_thread_active())
        app_config->save();
    else
        CallAfter([this] { app_config->save(); });
    need_add_vendors.clear();
    need_add_filaments.clear();
}

void GUI_App::sync_preset(Preset* preset, bool force)
{
    int result = -1;
    unsigned int http_code = 200;
    std::string updated_info;
    long long update_time = 0;
    // only sync user's preset
    if (!m_agent) return;
    if (!preset->is_user()) return;

    auto setting_id = preset->setting_id;
    std::map<std::string, std::string> values_map;

    // Check and catch if the file is new and missing .info
    bool needs_init = setting_id.empty() && preset->sync_info.empty();

    // Actually process sync info
    if (needs_init || preset->sync_info.compare("create") == 0) {
        if (m_create_preset_blocked[preset->type])
            return;
        int ret = preset_bundle->get_differed_values_to_update(*preset, values_map);
        if (!ret) {
            std::string new_setting_id = m_agent->request_setting_id(preset->name, &values_map, &http_code);
            if (!new_setting_id.empty()) {
                setting_id = new_setting_id;
                result = 0;
                auto update_time_str = values_map[ORCA_JSON_KEY_UPDATE_TIME];
                if (!update_time_str.empty())
                    update_time = std::atoll(update_time_str.c_str());
            }
            else {
                BOOST_LOG_TRIVIAL(trace) << "[sync_preset]init: request_setting_id failed, http code "<<http_code;
                // do not post new preset this time if http code >= 400
                if (http_code >= 400) {
                    result = 0;
                    updated_info = "hold";
                } else
                    result = -1;
            }
        }
        else {
            BOOST_LOG_TRIVIAL(trace) << "[sync_preset]init: can not generate differed key-values";
            result = 0;
            updated_info = "hold";
        }
    }
    else if (preset->sync_info.compare("create") == 0) {
        if (m_create_preset_blocked[preset->type])
            return;
        int ret = preset_bundle->get_differed_values_to_update(*preset, values_map);
        if (!ret) {
            std::string new_setting_id = m_agent->request_setting_id(preset->name, &values_map, &http_code);
            if (!new_setting_id.empty()) {
                setting_id = new_setting_id;
                result = 0;
                auto update_time_str = values_map[ORCA_JSON_KEY_UPDATE_TIME];
                if (!update_time_str.empty())
                    update_time = std::atoll(update_time_str.c_str());
            } else {
                BOOST_LOG_TRIVIAL(trace) << "[sync_preset]create: request_setting_id failed, http code "<<http_code;
                // do not post new preset this time if http code >= 400
                if (http_code >= 400) {
                    result = 0;
                    updated_info = "hold";
                }
            }
        } else {
            BOOST_LOG_TRIVIAL(trace) << "[sync_preset]create: can not generate differed preset";
        }
    } else if (preset->sync_info.compare("update") == 0) {
        if (!setting_id.empty()) {
            int ret = preset_bundle->get_differed_values_to_update(*preset, values_map);
            if (!ret) {
                if (auto iter = values_map.find(BBL_JSON_KEY_BASE_ID); iter != values_map.end() && iter->second == setting_id) {
                    //clear the setting_id in this case ???
                    setting_id.clear();
                    result = 0;
                }
                else {
                    result = m_agent->put_setting(setting_id, preset->name, &values_map, &http_code, ORCA_CLOUD_PROVIDER, force);
                    if (http_code >= 400) {
                        result       = 0;
                        updated_info = "hold";
                        BOOST_LOG_TRIVIAL(error) << "[sync_preset] put setting_id = " << setting_id << " failed, http_code = " << http_code;
                    } else {
                            auto update_time_str = values_map[ORCA_JSON_KEY_UPDATE_TIME];
                            if (!update_time_str.empty())
                                update_time = std::atoll(update_time_str.c_str());
                    }
                }

            }
            else {
                BOOST_LOG_TRIVIAL(trace) << "[sync_preset]update: can not generate differed key-values, we need to skip this preset "<< preset->name;
                result = 0;
            }
        }
        else {
            //clear the sync_info
            result = 0;
        }
    }

    if (http_code >= 400 && values_map["code"] == "14") { // Limit
        m_create_preset_blocked[preset->type] = true;
        CallAfter([this] {
            plater()->get_notification_manager()->push_notification(NotificationType::BBLUserPresetExceedLimit);
            static bool dialog_notified = false;
            if (dialog_notified)
                return;
            dialog_notified = true;
            if (mainframe == nullptr)
                return;
            auto msg = _L("The number of user presets cached in the cloud has exceeded the upper limit, newly created user presets can only be used locally.");
            MessageDialog(mainframe, msg, _L("Sync user presets"), wxICON_WARNING | wxOK).ShowModal();
        });
        return; // this error not need hold, and should not hold
    }

    // Handle HTTP 413 - Payload Too Large
    if (http_code == 413) {
        // Set sync_info to "will_not_sync" so this preset won't be synced again
        updated_info = "will_not_sync";
        result = 0; // Set to 0 so the sync_info gets saved below

        // Show user notification
        CallAfter([this, name = preset->name] {
            static bool size_limit_dialog_notified = false;
            if (size_limit_dialog_notified)
                return;
            size_limit_dialog_notified = true;
            if (mainframe == nullptr)
                return;
            auto msg = format_wxstr(_L("The preset \"%s\" is too large to sync to the cloud (exceeds 1MB). Please reduce the preset size by removing custom configurations or use it locally only."), name);
            MessageDialog(mainframe, msg, _L("Sync user presets"), wxICON_WARNING | wxOK).ShowModal();
        });
        // NOTE: Don't return here - let execution continue to save the sync_info
    }

    // update sync_info preset info in file
    if (result == 0) {
        //PresetBundle* preset_bundle = wxGetApp().preset_bundle;
        if (!this->preset_bundle) return;

        BOOST_LOG_TRIVIAL(trace) << "sync_preset: sync operation: " << preset->sync_info << " success! preset = " << preset->name;
        if (preset->type == Preset::Type::TYPE_FILAMENT) {
            preset_bundle->filaments.set_sync_info_and_save(preset->name, setting_id, updated_info, update_time, m_agent->get_user_id());
        } else if (preset->type == Preset::Type::TYPE_PRINT) {
            preset_bundle->prints.set_sync_info_and_save(preset->name, setting_id, updated_info, update_time, m_agent->get_user_id());
        } else if (preset->type == Preset::Type::TYPE_PRINTER) {
            preset_bundle->printers.set_sync_info_and_save(preset->name, setting_id, updated_info, update_time, m_agent->get_user_id());
        }
    }
}

void GUI_App::update_single_bundle(wxCommandEvent& evt)
{
    if (!m_agent || !m_agent->is_user_login()) return;
    auto orca_agent = std::dynamic_pointer_cast<OrcaCloudServiceAgent>(m_agent->get_cloud_agent());
    if (!orca_agent) return;

    const std::string bundle_id = evt.GetString().ToStdString();

    // Fetch the latest bundle data from cloud
    std::map<std::string, std::map<std::string, std::string>> bundle_presets;
    BundleMetadata remote_metadata;
    int result = orca_agent->get_shared_bundle(bundle_id, &bundle_presets, &remote_metadata);

    if (result != 0) {
        BOOST_LOG_TRIVIAL(warning) << "sync_bundle: failed to fetch bundle " << bundle_id << ", result=" << result;
        return;
    }

    // Import the updated bundle on the main thread
    CallAfter([this, bundle_id, bundle_presets, remote_metadata]() {
        if (!is_closing() && preset_bundle && app_config) {
            // Check the presets for any system vendors that need to be installed
            for (auto data : bundle_presets) {
                if (!check_preset_parent_available(data)) {
                    add_pending_vendor_preset(data);
                }
            }
            load_pending_vendors();

            preset_bundle->bundles.ReadLock();
            std::string initial_version = preset_bundle->bundles.m_bundles[bundle_id].version;
            preset_bundle->bundles.ReadUnlock();

            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << __LINE__ << "ORCA : CallAfter from update_single_bundle function actually updating subscribed presets";
            
            preset_bundle->bundles.WriteLock();
            
            preset_bundle->update_subscribed_presets(*app_config, bundle_presets, remote_metadata, ForwardCompatibilitySubstitutionRule::Enable);

            preset_bundle->bundles.WriteUnlock();
            
            std::string text = format(_L("%s updated from %s to %s"), remote_metadata.name, initial_version, remote_metadata.version);
            wxGetApp().plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification,NotificationManager::NotificationLevel::RegularNotificationLevel,text);
            
            auto* evt = new wxCommandEvent(EVT_UPDATE_BUNDLE_COMPLETE);                                                                                                                                                       
            // evt->SetString(wxString::FromUTF8(bundle_id));               
            if (m_preset_bundle_dlg)                                                                                                                                                                                                                                                          
                wxQueueEvent(m_preset_bundle_dlg, evt);                                                                                                                                                                                                                                       
            else                                                                                                                                                                                                                                                                                 
                delete evt;                                                                                                                                                                           
            // wxQueueEvent(&wxGetApp(), evt); //  GUI_App -> dialog
        
            if (mainframe)
                mainframe->update_side_preset_ui();
            BOOST_LOG_TRIVIAL(info) << "sync_bundle: successfully updated bundle " << bundle_id;
            
        }
    });
}

int GUI_App::sync_bundle(std::string bundle_id, std::string version)
{
    // if(preset_bundle->bundles.pauseReads.load())
    // {
    //     BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << __LINE__ << "ORCA : Update thread sync_bundle function yielded to main thread. 1";
    //     return; // if the main thread acquires the lock at the start of our operations, we will yield
    // }
    if (!m_agent || !m_agent->is_user_login()) return 0;
    auto orca_agent = std::dynamic_pointer_cast<OrcaCloudServiceAgent>(m_agent->get_cloud_agent());
    if (!orca_agent) return 0;

    BOOST_LOG_TRIVIAL(info) << "sync_bundle: checking bundle " << bundle_id << " for updates";

    bool is_new  =  false;
    bool is_update = false;

    preset_bundle->bundles.ReadLock(); // acquire a read lock to check for updates

    // if bundle already downloaded, check for updates
    auto bundle_it = preset_bundle->bundles.m_bundles.find(bundle_id);
    if (bundle_it != preset_bundle->bundles.m_bundles.end()) {

        // Check if remote version is newer using Semver comparison
        auto local_version = Semver::parse(bundle_it->second.version);
        auto remote_version = Semver::parse(version);
        
        BOOST_LOG_TRIVIAL(info) << "sync_bundle: comparing local version: " << local_version << " to remote version: " << remote_version;

        if (!local_version || !remote_version) {
            BOOST_LOG_TRIVIAL(warning) << "sync_bundle: failed to parse versions for bundle " << bundle_id
                                    << " (local: " << local_version << ", remote: " << remote_version << ")";
            preset_bundle->bundles.ReadUnlock(); // unlock read when fail
            return -1;
        }
        if (remote_version <= local_version) {
            BOOST_LOG_TRIVIAL(info) << "sync_bundle: bundle " << bundle_id << " is up-to-date (version " << local_version << ")";
            preset_bundle->bundles.ReadUnlock(); // unlock read when fail
            return -1;
        }
        BOOST_LOG_TRIVIAL(info) << "sync_bundle: updating bundle " << bundle_id
                                << " from version " << local_version
                                << " to version " << remote_version;
        is_update = true;

    }
    else {
        BOOST_LOG_TRIVIAL(info) << "sync_bundle: pulling newly subscribed bundle " << bundle_id << " at version " << version;
        is_new = true;
    }

    preset_bundle->bundles.ReadUnlock(); // yield the read lock after checking for updates 

    // if it is an update, we will lock and write
    std::string ver;
    if (is_update) {
        preset_bundle->bundles.WriteLock();
        preset_bundle->bundles.m_bundles[bundle_id].update_available = true;
        preset_bundle->bundles.m_bundles[bundle_id].is_subscribed = true;
        ver = preset_bundle->bundles.m_bundles[bundle_id].version;
        preset_bundle->bundles.WriteUnlock();
    }

    const bool auto_update = app_config->get_bool("preset_bundle_auto_update");

    if (is_update && !auto_update) {
        return 1;
    }

    if (auto_update || is_new) {
        // Fetch the latest bundle data from cloud
        std::map<std::string, std::map<std::string, std::string>> bundle_presets;
        BundleMetadata remote_metadata;
        int result = orca_agent->get_shared_bundle(bundle_id, &bundle_presets, &remote_metadata);

        if (result != 0) {
            BOOST_LOG_TRIVIAL(warning) << "sync_bundle: failed to fetch bundle " << bundle_id << ", result=" << result;
            return -1;
        }

        // Import the updated bundle on the main thread
        CallAfter(
            [this, bundle_id, bundle_presets, remote_metadata, is_new, is_update, ver]() {
                if (!is_closing() && preset_bundle && app_config) {
                    // Check the presets for any system vendors that need to be installed
                    for (auto data : bundle_presets) {
                        if (!check_preset_parent_available(data)) {
                            add_pending_vendor_preset(data);
                        }
                    }
                    load_pending_vendors();

                    // if(!preset_bundle->bundles.pauseReads.load()) // check again if we can actually update so as to not block the main thread
                    // {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << __LINE__ << "ORCA : CallAfter from sync_bundle function actually updating subscribed presets";
                    
                    preset_bundle->bundles.WriteLock();
                    
                    preset_bundle->update_subscribed_presets(*app_config, bundle_presets, remote_metadata, ForwardCompatibilitySubstitutionRule::Enable);

                    preset_bundle->bundles.WriteUnlock();

                    if(is_new)
                    {
                        std::string text = format(_L("%s has been downloaded."), remote_metadata.name);
                        wxGetApp().plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification,NotificationManager::NotificationLevel::RegularNotificationLevel,text);
                    }
                    else if(is_update)
                    {
                        std::string text = format(_L("%s updated from %s to %s"), remote_metadata.name, ver, remote_metadata.version);
                        wxGetApp().plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification,NotificationManager::NotificationLevel::RegularNotificationLevel,text);
                    }

                    auto* evt = new wxCommandEvent(EVT_UPDATE_BUNDLE_COMPLETE);                                                                                                                                                       
                    // evt->SetString(wxString::FromUTF8(bundle_id));               
                    if (m_preset_bundle_dlg)                                                                                                                                                                                                                                                          
                        wxQueueEvent(m_preset_bundle_dlg, evt);                                                                                                                                                                                                                                       
                    else                                                                                                                                                                                                                                                                                 
                        delete evt;
                
                    if (mainframe)
                        mainframe->update_side_preset_ui();
                    BOOST_LOG_TRIVIAL(info) << "sync_bundle: successfully updated bundle " << bundle_id;
                    // }
                }
            });
    }

    return 0;
}


void GUI_App::check_bundle_updates()
{
    if (!m_agent || !m_agent->is_user_login()) return;
    auto orca_agent = std::dynamic_pointer_cast<OrcaCloudServiceAgent>(m_agent->get_cloud_agent());
    if (!orca_agent) return;

    BOOST_LOG_TRIVIAL(info) << "check_bundle_updates: checking for bundle updates";

    // Fetch all subscribed bundles from cloud
    std::vector<std::pair<std::string, std::string>> subscribed_bundles;
    std::vector<std::string> notfound;
    std::vector<std::string> unauthorized;
    int result = orca_agent->get_subscribed_bundles(&subscribed_bundles,notfound,unauthorized);

    if (result != 0) {
        BOOST_LOG_TRIVIAL(warning) << "check_bundle_updates: failed to fetch subscribed bundles, result=" << result;
        return;
    }

    if(!notfound.empty())
    {
        for(auto& n : notfound)
        {
            std::string text = format(_L("Bundle %s is no longer available."), n);
            wxGetApp().plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification,NotificationManager::NotificationLevel::RegularNotificationLevel,text);
        }
    }
    if(!unauthorized.empty())
    {
        for(auto& i : unauthorized)
        {
            std::string text = format(_L("Bundle %s access is unauthorized."), i);
            wxGetApp().plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification,NotificationManager::NotificationLevel::RegularNotificationLevel,text);
        }
    }

    // Fetch presets for each bundle
    std::map<std::string, std::map<std::string, std::map<std::string, std::string>>> subscribed_bundle_presets;
    std::map<std::string, BundleMetadata> subscribed_bundle_metadata;

    for (const auto& bundle : subscribed_bundles) {
        std::map<std::string, std::map<std::string, std::string>> presets;
        BundleMetadata metadata;
        int preset_result = orca_agent->get_shared_bundle(bundle.first, &presets, &metadata);

        if (preset_result == 0) {
            subscribed_bundle_presets[bundle.first] = presets;
            subscribed_bundle_metadata[bundle.first] = metadata;
        } else {
            BOOST_LOG_TRIVIAL(warning) << "check_bundle_updates: Failed to get presets for bundle_id=" << bundle.first << ", result=" << preset_result;
            // Continue with other bundles even if one fails
        }
    }

    // Iterate through local bundles and check for updates
    if (!preset_bundle) return;

    int bundles_checked = 0;
    int updates_available = 0;

    for (auto& [bundle_id, local_metadata] : preset_bundle->bundles.m_bundles) {
        // Only check subscribed bundles (those with UUID-style IDs from Orca Cloud)
        // Skip external bundles (those with name+timestamp IDs)
        if (!local_metadata.is_subscribed) {
            continue;
        }

        // Find corresponding remote metadata
        auto remote_it = subscribed_bundle_metadata.find(bundle_id);
        if (remote_it == subscribed_bundle_metadata.end()) {
            BOOST_LOG_TRIVIAL(info) << "check_bundle_updates: bundle " << bundle_id << " not found in remote subscriptions";
            continue;
        }

        const auto& remote_metadata = remote_it->second;

        // Compare versions using Semver
        auto local_version = Semver::parse(local_metadata.version);
        auto remote_version = Semver::parse(remote_metadata.version);

        if (!local_version || !remote_version) {
            BOOST_LOG_TRIVIAL(warning) << "check_bundle_updates: failed to parse versions for bundle " << bundle_id
                                       << " (local: " << local_metadata.version << ", remote: " << remote_metadata.version << ")";
            continue;
        }

        bundles_checked++;

        // Update the runtime-only flag if remote version is newer
        if (remote_version > local_version) {
            local_metadata.update_available = true;
            updates_available++;
            BOOST_LOG_TRIVIAL(info) << "check_bundle_updates: bundle " << bundle_id << " (" << local_metadata.name
                                    << ") has update available: local=" << local_metadata.version
                                    << ", remote=" << remote_metadata.version;
        } else {
            local_metadata.update_available = false;
        }
    }

    BOOST_LOG_TRIVIAL(info) << "check_bundle_updates: checked " << bundles_checked
                            << " bundles, found " << updates_available << " updates available";
}

bool GUI_App::unsubscribe_bundle(const std::string& id)
{
    auto orca_agent = std::dynamic_pointer_cast<OrcaCloudServiceAgent>(m_agent->get_cloud_agent());
    if (!orca_agent->unsubscribe_bundle(id))
        return false;
    // The local copy is removed by the sync loop's next subscriptions fetch, which nothing else asks for while the
    // Preset Bundle dialog is open.
    request_subscriptions_fetch();
    return true;
}

void GUI_App::start_sync_user_preset(bool with_progress_dlg)
{
    if (app_config->get_stealth_mode())
        return;

    if (!m_agent || !m_agent->is_user_login()) return;
    if(!m_agent->get_cloud_agent())
        return;

    // has already start sync
    if (m_user_sync_token) return;

    // Sync only when login
    ProgressFn progressFn;
    WasCancelledFn cancelFn;
    std::function<void(bool)> finishFn;

    BOOST_LOG_TRIVIAL(info) << "start_sync_service...";
    // BBS
    m_user_sync_token.reset(new int(0));
    m_user_preset_pull_pending = true;
    if (with_progress_dlg) {
        // Mark a manual progress dialog as active so restart_sync_user_preset() ignores
        // repeat triggers while it is on screen (prevents stacking modal dialogs).
        m_sync_user_preset_dlg_active = true;
        auto dlg = new ProgressDialog(_L("Loading"), "", 100, this->mainframe, wxPD_AUTO_HIDE | wxPD_APP_MODAL | wxPD_CAN_ABORT);
        dlg->Update(0, _L("Loading user preset"));
        progressFn = [this, dlg](int percent) {
            CallAfter([=]{
                dlg->Update(percent, _L("Loading user preset"));
            });
        };
        cancelFn = [this, dlg, t = std::weak_ptr<int>(m_user_sync_token)]() {
            return is_closing() || dlg->WasCanceled() || t.expired();
        };
        finishFn = [this, dlg](bool) {
            // Clear the guard together with destroying the dialog, on the GUI thread, so the
            // next manual sync is allowed exactly once this dialog leaves the screen.
            CallAfter([=]{ dlg->Destroy(); m_sync_user_preset_dlg_active = false; });
        };
    }
    else {
        finishFn = [](bool) {}; // reload_settings() is now triggered from the background thread
        cancelFn = [this, t = std::weak_ptr<int>(m_user_sync_token)]() {
            return is_closing() || t.expired();
        };
    }

    Bind(EVT_UPDATE_PRESET_BUNDLE,&GUI_App::update_single_bundle,this);

    m_sync_update_thread = Slic3r::create_thread(
        [this, progressFn, cancelFn, finishFn, t = std::weak_ptr<int>(m_user_sync_token)] {
            // NotificationManager is not thread safe and is destroyed before this thread is joined
            const auto notify = [this, t](const std::string& text) {
                CallAfter([this, t, text] {
                    if (t.expired() || is_closing())
                        return;
                    plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification,
                                                                             NotificationManager::NotificationLevel::RegularNotificationLevel, text);
                });
            };
            // finishFn tears down the progress dialog (and clears the re-entrancy guard), so it
            // must run on every exit path — otherwise an early bail-out would leak the modal
            // dialog and leave the guard stuck, blocking all later manual syncs.
            // Guard the whole thread body: an uncaught exception here (e.g. a transient
            // boost::filesystem error while scanning the preset folder) would otherwise
            // propagate out of the thread and terminate the entire application.
            try {
            if (!m_agent) { finishFn(false); return; }

            // One-time scan for orphaned .info files left over from offline deletions; queues HTTP DELETEs.
            scan_orphaned_info_files();
            process_delete_presets();

            // get setting list, update setting list
            std::string version = preset_bundle->get_vendor_profile_version(PresetBundle::ORCA_DEFAULT_BUNDLE).to_string();

            // run check_and_fix_user_presets_syncinfo once before syncing to make sure all presets have correct sync_info
            // So that we can sync presets that are migrated from old version or users manually put preset files in preset folder
            preset_bundle->check_and_fix_user_presets_syncinfo(m_agent->get_user_id());

            int ret = m_agent->get_setting_list2(version, [this](auto info) {
                auto type = info[BBL_JSON_KEY_TYPE];
                auto name = info[BBL_JSON_KEY_NAME];
                auto setting_id = info[BBL_JSON_KEY_SETTING_ID];
                auto update_time_str = info[ORCA_JSON_KEY_UPDATE_TIME];
                long long update_time = 0;
                if (!update_time_str.empty())
                    update_time = std::atoll(update_time_str.c_str());
                if (type == "filament") {
                    return preset_bundle->filaments.need_sync(name, setting_id, update_time);
                } else if (type == "print") {
                    return preset_bundle->prints.need_sync(name, setting_id, update_time);
                } else if (type == "printer") {
                    return preset_bundle->printers.need_sync(name, setting_id, update_time);
                } else {
                    return true;
                }
            }, progressFn, cancelFn);
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << __LINE__ << " get_setting_list2 ret = " << ret << " m_is_closing = " << m_is_closing;

            finishFn(ret == 0);

            // Queued after the refresh reload_settings() queues, so it runs once the pulled presets are loaded.
            if (ret == 0 && m_agent && !t.expired() && reload_settings())
                CallAfter([this, t] {
                    // A stopped or restarted sync: the next sync, if one starts, pulls the presets again.
                    if (t.expired() || is_closing())
                        return;
                    m_user_preset_pull_pending = false;
                    if (m_legacy_filament_check_due)
                        check_legacy_user_filament_presets(false);
                });

            // For orca specific syncing
            auto orca_agent = std::dynamic_pointer_cast<OrcaCloudServiceAgent>(m_agent->get_cloud_agent());
            int tick_tock = -1, sync_count = 0; // tick_tock = -1 to immediately run sync the frist time this thread runs
            std::vector<Preset> presets_to_sync;
            std::vector<std::pair<std::string, std::string>> bundles_to_sync;
            std::unordered_set<std::string> bundles_synced;

            std::unordered_set<std::string> known_available_updates;
            // Local to this thread, so a restarted sync (Sync Presets) fetches the subscribed bundles straight away.
            OrcaCloudServiceAgent::SubscriptionFetchSchedule subscriptions_fetch;

            bool update_available = false;
            while (!t.expired()) {
                ++tick_tock;
                // Push user presets once immediately, then every 60s, or right away when a force-push or a preset
                // migration asked for it. The request is consumed on every tick, so one made before a scheduled pass is
                // served by it instead of running a second pass straight after.
                const bool push_now = m_sync_user_presets_now.exchange(false, std::memory_order_acq_rel);
                const bool push_due = tick_tock % 120 == 0 || push_now;
                // Fetch the subscribed bundles on their own schedule (see SubscriptionFetchSchedule). A request made
                // while a fetch is running is kept for the next pass.
                if (m_subscriptions_fetch_requested.exchange(false, std::memory_order_acq_rel))
                    subscriptions_fetch.request();
                const auto now = std::chrono::steady_clock::now();
                // Only due when this pass can serve it: signed out or without a preset bundle the request stays
                // pending and the loop sleeps instead of consuming it and spinning.
                const bool fetch_due = m_agent && m_agent->is_user_login() && preset_bundle && orca_agent &&
                                       subscriptions_fetch.due(now);
                if (push_due || fetch_due) {
                    if (push_due)
                        tick_tock = 0;
                    if (m_agent) {
                        if (!m_agent->is_user_login()) {
                            continue;
                        }
                        if (!preset_bundle) continue;
                    }
                    //sync preset
                    if (m_agent && push_due) {
                        int total_count = 0;
                        sync_count = preset_bundle->prints.get_user_presets(preset_bundle, presets_to_sync);

                        auto sync_with_lock = [this](Preset& preset) {
                            bool force = false;
                            {
                                std::scoped_lock lock(conflict_ids_mutex);
                                auto it = std::find_if(m_pending_conflict_setting_ids.begin(), m_pending_conflict_setting_ids.end(),
                                                [&preset](const std::string& id) { return id == preset.setting_id; });
                                if (it != m_pending_conflict_setting_ids.end()) {
                                    force = true;
                                    m_pending_conflict_setting_ids.erase(it);
                                }
                            }
                            sync_preset(&preset, force);
                        };

                        if (sync_count > 0) {
                            for (Preset& preset : presets_to_sync) {
                                sync_with_lock(preset);
                                boost::this_thread::sleep_for(boost::chrono::milliseconds(100));
                            }
                        }
                        total_count += sync_count;

                        sync_count = preset_bundle->filaments.get_user_presets(preset_bundle, presets_to_sync);
                        if (sync_count > 0) {
                            for (Preset& preset : presets_to_sync) {
                                sync_with_lock(preset);
                                boost::this_thread::sleep_for(boost::chrono::milliseconds(100));
                            }
                        }
                        total_count += sync_count;

                        sync_count = preset_bundle->printers.get_user_presets(preset_bundle, presets_to_sync);
                        if (sync_count > 0) {
                            for (Preset& preset : presets_to_sync) {
                                sync_with_lock(preset);
                                boost::this_thread::sleep_for(boost::chrono::milliseconds(100));
                            }
                        }
                        total_count += sync_count;

                        if (total_count == 0) {
                            CallAfter([this] {
                                if (!is_closing())
                                    plater()->get_notification_manager()->close_notification_of_type(NotificationType::BBLUserPresetExceedLimit);
                            });
                        }

                        process_delete_presets();
                    }

                    // sync subscribed bundles, if orca
                    if (fetch_due)
                    {
                        // Recorded as the attempt starts, after the checks above: a skipped pass keeps the request,
                        // and a failed fetch waits for the next slot instead of every half-second tick.
                        subscriptions_fetch.note_attempt(std::chrono::steady_clock::now());
                        bundles_to_sync.clear();
                        bundles_synced.clear();
                        std::vector<std::string> not_found;
                        std::vector<std::string> unauthorized;
                        
                        int result = orca_agent->get_subscribed_bundles(&bundles_to_sync, not_found, unauthorized);
                        if (result != 0) {
                            BOOST_LOG_TRIVIAL(warning) << "start_sync_user_preset: failed to fetch subscribed bundles, result=" << result;
                            continue;
                        }

                        if(!not_found.empty())
                        {
                            for(auto& n : not_found)
                            {
                                notify(format(_L("Bundle %s is no longer available."), n));
                            }
                        }
                        if(!unauthorized.empty())
                        {
                            for(auto& i : unauthorized)
                            {
                                notify(format(_L("Bundle %s access is unauthorized."), i));
                                preset_bundle->bundles.ReadLock();
                                if(preset_bundle->bundles.m_bundles.find(i) != preset_bundle->bundles.m_bundles.end())
                                {
                                    preset_bundle->bundles.m_bundles[i].unauthorized = true;
                                }
                                preset_bundle->bundles.ReadUnlock();
                            }
                        }
                        
                            // Iterate over the bundles, and update/create
                        for (const auto& bundle_entry : bundles_to_sync) {
                            // a partial bundles_synced would delete the unvisited bundles below
                            if (t.expired() || is_closing())
                                return;
                            bundles_synced.insert(bundle_entry.first);
                            // Sync each bundle individually
                            // if(!preset_bundle->bundles.pauseReads.load()) // if pause is true we will skip updating this frame altogether
                            // {
                            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << __LINE__ << "ORCA : Update thread syncing bundles";
                            int res = sync_bundle(bundle_entry.first, bundle_entry.second);

                            const std::string known_update_key = bundle_entry.first + ":" + bundle_entry.second;
                            if (res == 1 && known_available_updates.insert(known_update_key).second) {
                                update_available = true;
                            }

                            // }
                            // Small delay between bundle syncs to avoid overwhelming the server
                            boost::this_thread::sleep_for(boost::chrono::milliseconds(100));
                        }

                        if (update_available) {
                            notify(_u8L("There is an update available. Open the preset bundle dialog to update it."));
                            update_available = false;
                        }
                        
                        std::vector<BundleMetadata> to_delete;
                        preset_bundle->bundles.ReadLock();
                        for (const auto& [id, bundle] : preset_bundle->bundles.m_bundles) {                                                                                                                                                    
                            if (bundle.bundle_type != BundleType::Subscribed)                                                                                                                                                                                         
                                continue;                                                                                                                                                                                                      
                            if (bundles_synced.find(id) != bundles_synced.end())                                                                                                                                                               
                                continue;
                            if(bundle.unauthorized && bundle.is_subscribed)
                                continue;
                            
                            to_delete.push_back(bundle);
                        }
                        preset_bundle->bundles.ReadUnlock();  

                        bool has_deletion = false;
                        for (const auto& bundle : to_delete) {

                            // Delete the presets first (force=true: bundle presets have is_from_bundle=true)
                            for (auto printer : bundle.printer_presets)
                                preset_bundle->printers.delete_preset(printer, true);
                            for (auto filament : bundle.filament_presets)
                                preset_bundle->filaments.delete_preset(filament, true);
                            for (auto print : bundle.print_presets)
                                preset_bundle->prints.delete_preset(print, true);

                            // Delete the bundle folder and bundle
                            fs::path bundle_folder = fs::path(bundle.path.c_str()).parent_path();
                            {
                                boost::system::error_code ec;
                                InstanceLock instance_lock(user_presets_lock_path());
                                boost::filesystem::remove_all(bundle_folder, ec);
                            }

                            preset_bundle->bundles.WriteLock();
                            preset_bundle->bundles.m_bundles.erase(bundle.id);
                            preset_bundle->bundles.WriteUnlock();

                            notify(format(_L("%s has been removed."), bundle.name));
                            has_deletion = true;
                        }

                        // Update UI on main thread after deletion
                        if (has_deletion)
                            CallAfter([this]() {
                                if (!is_closing() && preset_bundle && mainframe) {
                                    // update_compatible() ensures proper selection state after deletion
                                    preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
                                    preset_bundle->update_multi_material_filament_presets();
                                    mainframe->update_side_preset_ui();

                                    auto* evt = new wxCommandEvent(EVT_UPDATE_BUNDLE_COMPLETE);                                                                                                                                                       
                                    // evt->SetString(wxString::FromUTF8(bundle_id));               
                                    if (m_preset_bundle_dlg)                                                                                                                                                                                                                                                          
                                        wxQueueEvent(m_preset_bundle_dlg, evt);                                                                                                                                                                                                                                       
                                    else                                                                                                                                                                                                                                                                                 
                                        delete evt;
                                }
                        });
                    }
                } else {
                    boost::this_thread::sleep_for(boost::chrono::milliseconds(500));
                }
            }
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "user preset sync thread terminated by exception: " << e.what();
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "user preset sync thread terminated by unknown exception";
            }
        });
}

void GUI_App::stop_sync_user_preset()
{
    if (!m_user_sync_token)
        return;

    m_user_sync_token.reset();
    if (m_sync_update_thread.joinable()) {
        if (is_closing())
            m_sync_update_thread.join();
        else
            m_sync_update_thread.detach();
    }
}

void GUI_App::restart_sync_user_preset()
{
    // A manual sync's progress dialog is already on screen — ignore repeat triggers so a
    // second modal dialog can never stack. This matters most offline: each attempt blocks
    // on a long HTTP timeout and can't be cancelled mid-request, and on macOS the global
    // menu bar stays clickable even while the dialog disables the main window, so without
    // this guard repeated clicks pile up modal dialogs and wedge the UI (force-quit only).
    if (m_sync_user_preset_dlg_active)
        return;

    if (!m_user_sync_token) {
        // No sync running. If a restart helper is already in flight it will
        // start the new sync once the old thread is joined — don't race it.
        if (!m_restart_sync_pending)
            start_sync_user_preset(true);
        return;
    }

    // Resetting the token signals the old thread to stop (cancelFn checks
    // t.expired(), so it exits after its current HTTP request completes).
    // A helper thread joins the old thread off the UI thread — no freeze —
    // then starts the new sync via CallAfter once the old one is fully done.
    m_user_sync_token.reset();
    m_restart_sync_pending = true;

    auto old_thread = std::move(m_sync_update_thread);

    std::thread([this, old_thread = std::move(old_thread)]() mutable {
        if (old_thread.joinable())
            old_thread.join();
        m_restart_sync_pending = false;
        if (!is_closing())
            CallAfter([this]() {
                if (!is_closing())
                    start_sync_user_preset(true);
            });
    }).detach();
}

void GUI_App::force_push_conflicting_preset(const std::string& setting_id)
{
    if (setting_id.empty() || !preset_bundle)
        return;

    // Queue the id so the next push-sync re-uploads this preset with force=true.
    {
        std::scoped_lock lock(conflict_ids_mutex);
        m_pending_conflict_setting_ids.push_back(setting_id);
    }

    const std::string user_id = m_agent ? m_agent->get_user_id() : std::string();

    // The 409 left this preset on "hold", which get_user_presets() skips. Restore it to
    // "update" so the next push-sync re-includes it and consumes the queued force flag.
    // (We must NOT pull from the cloud here as the Pull path does — that would overwrite
    // the local changes the user is trying to force-push.)
    // For a -3 tombstone on a newly created preset the on-disk setting_id is EMPTY (it only
    // gets assigned after a successful first push), so derive it on the fly from the preset
    // name and stamp it onto the preset — otherwise sync_with_lock's `id == preset.setting_id`
    // check never fires and the force-push silently no-ops.
    PresetCollection* collections[] = {&preset_bundle->prints, &preset_bundle->filaments, &preset_bundle->printers};
    for (PresetCollection* coll : collections) {
        for (const Preset& preset : coll->get_presets()) {
            if (preset.sync_info != "hold")
                continue;
            const std::string preset_id = preset.setting_id.empty()
                ? OrcaCloudServiceAgent::generate_uuid_for_setting_id(preset.name, user_id)
                : preset.setting_id;
            if (preset_id == setting_id) {
                coll->set_sync_info_and_save(preset.name, setting_id, "update", 0, user_id);
                break;
            }
        }
    }

    // Nudge the sync loop to push on its next tick instead of waiting for the 60s cadence.
    m_sync_user_presets_now.store(true, std::memory_order_release);
}

void GUI_App::on_stealth_mode_enter()
{
    stop_sync_user_preset();
    BOOST_LOG_TRIVIAL(info) << "logout: on_stealth_mode_enter";
    // Stealth mode forces a desktop logout, but the user did not choose "Sign out": guide §8 ties
    // ?signout=1 to the explicit desktop sign-out only. Leave the cloud webview's own session
    // alone, so it is re-checked (and re-seeded with the right account) on the next open.
    request_user_logout(ORCA_CLOUD_PROVIDER, /*user_initiated=*/false);
    request_user_logout(BBL_CLOUD_PROVIDER, /*user_initiated=*/false);
    if (WebViewPanel* home = WebViewPanel::if_built()) {
        home->SendCloudProvidersInfo();
    }
}

void GUI_App::start_http_server(const std::string& provider)
{
    m_http_server->set_request_handler([provider](const std::string& url) {
        return HttpServer::auth_handle_request(url, provider);
    });

    if (!m_http_server->is_started())
        m_http_server->start();
}

void GUI_App::start_http_server(int port, const std::string& provider)
{
    if (port <= 0) {
        start_http_server(provider);
        return;
    }

    m_http_server->set_request_handler([provider](const std::string& url) {
        return HttpServer::auth_handle_request(url, provider);
    });

    if (m_http_server->is_started()) {
        if (m_http_server->get_port() == static_cast<boost::asio::ip::port_type>(port)) {
            return;
        }
        m_http_server->stop();
    }

    m_http_server->set_port(static_cast<boost::asio::ip::port_type>(port));
    m_http_server->start();
}

void GUI_App::stop_http_server()
{
    m_http_server->stop();
}

namespace {

// What the MCP endpoint could not open for, as an error notification once the main window has a plater.
void show_mcp_endpoint_error(const std::string& err)
{
    if (Plater* plater = wxGetApp().plater())
        plater->get_notification_manager()->push_notification(NotificationType::CustomNotification,
                                                               NotificationManager::NotificationLevel::ErrorNotificationLevel, err);
}

} // namespace

Mcp::AutomationRuntime* GUI_App::automation()
{
    if (is_closing())
        return nullptr;
    // A runtime that has stopped is kept, and refuses to start again.
    if (!m_automation)
        m_automation.reset(new Mcp::AutomationRuntime());
    std::string err;
    if (!m_automation->start(err))
        return nullptr;
    if (m_post_initialized)
        m_automation->mark_ready();
    return m_automation.get();
}

Mcp::AutomationRuntime* GUI_App::automation_if_started() { return m_automation.get(); }

Mcp::McpEndpoint* GUI_App::mcp_endpoint() { return m_mcp_endpoint.get(); }

bool GUI_App::open_mcp_endpoint(std::string* error)
{
    std::string err;
    bool        ok = false;
    if (Mcp::AutomationRuntime* runtime = automation()) {
        if (!m_mcp_endpoint)
            // A retry that fails for another reason than the port being held is shown as a first open's failure is.
            m_mcp_endpoint = std::make_unique<Mcp::McpEndpoint>(*runtime, show_mcp_endpoint_error);
        // The command line's port, if any.
        const int option_port = init_params != nullptr ? init_params->mcp.port : 0;
        ok = m_mcp_endpoint->open(Mcp::endpoint_port(option_port, app_config != nullptr ? app_config->get("mcp_port") : std::string()),
                                  err);
        // Another window that shares the configuration folder serves agents: not an error, and the endpoint takes
        // the port over when that window closes.
        if (!ok && !m_mcp_endpoint->port_held_by_other_window())
            show_mcp_endpoint_error(err);
    } else
        err = "OrcaSlicer is closing";
    if (error != nullptr)
        *error = err;
    return ok;
}

void GUI_App::close_mcp_endpoint()
{
    if (m_mcp_endpoint)
        m_mcp_endpoint->close();
}

bool GUI_App::restart_mcp_endpoint(std::string* error)
{
    if (init_params != nullptr)
        init_params->mcp.port = 0;
    // Serving, or waiting for the port another window holds: either goes to the new port.
    if (!m_mcp_endpoint || !(m_mcp_endpoint->serving() || m_mcp_endpoint->port_held_by_other_window()))
        return true;
    m_mcp_endpoint->close();
    return open_mcp_endpoint(error);
}

void GUI_App::stop_automation()
{
    if (m_mcp_endpoint)
        m_mcp_endpoint->close();
    if (m_automation)
        m_automation->stop();
}

void GUI_App::destroy_automation()
{
    // The Run Script panel's session is a job of the runtime, and the Agent Activity pane listens to its log: they go first.
    m_run_script_panel.reset();
    m_agent_activity_panel.reset();
    stop_automation();
    // Outside any event loop, so nothing the waits hold up can be running. A request thread still inside the
    // protocol reaches the runtime's core through it: then neither is freed.
    if (m_mcp_endpoint && !m_mcp_endpoint->drain(std::chrono::seconds(10))) {
        BOOST_LOG_TRIVIAL(error) << "MCP server: a request did not return; leaving the endpoint and the automation runtime in place";
        (void) m_mcp_endpoint.release();
        (void) m_automation.release();
        return;
    }
    m_mcp_endpoint.reset();
    // Its deleter waits for running calls, and leaves in place a runtime whose calls never return.
    m_automation.reset();
}

RunScriptPanel& GUI_App::run_script_panel()
{
    if (!m_run_script_panel)
        m_run_script_panel = std::make_unique<RunScriptPanel>();
    return *m_run_script_panel;
}

AgentActivityPanel& GUI_App::agent_activity_panel()
{
    if (!m_agent_activity_panel)
        m_agent_activity_panel = std::make_unique<AgentActivityPanel>();
    return *m_agent_activity_panel;
}

#ifdef __linux__
static const wxLanguageInfo* linux_get_existing_locale_language(const wxLanguageInfo* language,
                                                                const wxLanguageInfo* system_language)
{
    constexpr size_t max_len = 50;
    char path[max_len] = "";
    std::vector<std::string> locales;
    const std::string lang_prefix = into_u8(language->CanonicalName.BeforeFirst('_'));

    // Call locale -a so we can parse the output to get the list of available locales
    // We expect lines such as "en_US.utf8". Pick ones starting with the language code
    // we are switching to. Lines with different formatting will be removed later.
    FILE* fp = popen("locale -a", "r");
    if (fp != NULL) {
        while (fgets(path, max_len, fp) != NULL) {
            std::string line(path);
            line = line.substr(0, line.find('\n'));
            if (boost::starts_with(line, lang_prefix))
                locales.push_back(line);
        }
        pclose(fp);
    }

    // locales now contain all candidates for this language.
    // Sort them so ones containing anything about UTF-8 are at the end.
    std::sort(locales.begin(), locales.end(), [](const std::string& a, const std::string& b)
    {
        auto has_utf8 = [](const std::string & s) {
            auto S = boost::to_upper_copy(s);
            return S.find("UTF8") != std::string::npos || S.find("UTF-8") != std::string::npos;
        };
        return ! has_utf8(a) && has_utf8(b);
    });

    // Remove the suffix behind a dot, if there is one.
    for (std::string& s : locales)
        s = s.substr(0, s.find("."));

    // We just hope that dear Linux "locale -a" returns country codes
    // in ISO 3166-1 alpha-2 code (two letter) format.
    // https://en.wikipedia.org/wiki/List_of_ISO_3166_country_codes
    // To be sure, remove anything not looking as expected
    // (any number of lowercase letters, underscore, two uppercase letters).
    locales.erase(std::remove_if(locales.begin(),
                                 locales.end(),
                                 [](const std::string& s) {
                                     return ! std::regex_match(s,
                                         std::regex("^[a-z]+_[A-Z]{2}$"));
                                 }),
                   locales.end());

    // Is there a candidate matching a country code of a system language? Move it to the end,
    // while maintaining the order of matches, so that the best match ends up at the very end.
    std::string temp_local = into_u8(system_language->CanonicalName.AfterFirst('_'));
    if (temp_local.size() >= 2) {
        temp_local = temp_local.substr(0, 2);
    }
    std::string system_country = "_" + temp_local;
    int cnt = locales.size();
    for (int i=0; i<cnt; ++i)
        if (locales[i].find(system_country) != std::string::npos) {
            locales.emplace_back(std::move(locales[i]));
            locales[i].clear();
        }

    // Now try them one by one.
    for (auto it = locales.rbegin(); it != locales.rend(); ++ it)
        if (! it->empty()) {
            const std::string &locale = *it;
            const wxLanguageInfo* lang = wxLocale::FindLanguageInfo(from_u8(locale));
            if (lang != nullptr && wxLocale::IsAvailable(lang->Language))
                return lang;
        }
    return language;
}
#endif

int GUI_App::GetSingleChoiceIndex(const wxString& message,
                                const wxString& caption,
                                const wxArrayString& choices,
                                int initialSelection)
{
#ifdef _WIN32
    wxSingleChoiceDialog dialog(nullptr, message, caption, choices);
    dialog.SetBackgroundColour(*wxWHITE);
    wxGetApp().UpdateDlgDarkUI(&dialog);

    dialog.SetSelection(initialSelection);
    return dialog.ShowModal() == wxID_OK ? dialog.GetSelection() : -1;
#else
    return wxGetSingleChoiceIndex(message, caption, choices, initialSelection);
#endif
}


// Load gettext translation files and activate them at the start of the application,
// based on the "language" key stored in the application config.
bool GUI_App::load_language(wxString language, bool initial)
{
    BOOST_LOG_TRIVIAL(info) << boost::format("%1%: language %2%, initial: %3%") %__FUNCTION__ %language %initial;
    if (initial) {
    	// There is a static list of lookup path prefixes in wxWidgets. Add ours.
	    wxFileTranslationsLoader::AddCatalogLookupPathPrefix(from_u8(localization_dir()));
    	// Get the active language from PrusaSlicer.ini, or empty string if the key does not exist.
        language = app_config->get("language");
        if (! language.empty())
        	BOOST_LOG_TRIVIAL(info) << boost::format("language provided by OrcaSlicer.conf: %1%") % language;
        else {
            // Get the system language.
            const wxLanguage lang_system = wxLanguage(wxLocale::GetSystemLanguage());
            if (lang_system != wxLANGUAGE_UNKNOWN) {
                m_language_info_system = wxLocale::GetLanguageInfo(lang_system);
#ifdef __WXMSW__
                WCHAR wszLanguagesBuffer[LOCALE_NAME_MAX_LENGTH];
                ::LCIDToLocaleName(LOCALE_USER_DEFAULT, wszLanguagesBuffer, LOCALE_NAME_MAX_LENGTH, 0);
                wxString lang(wszLanguagesBuffer);
                lang.Replace('-', '_');
                if (auto info = wxLocale::FindLanguageInfo(lang))
                    m_language_info_system = info;
#endif
                BOOST_LOG_TRIVIAL(info) << boost::format("System language detected (user locales and such): %1%") % m_language_info_system->CanonicalName.ToUTF8().data();
                // BBS set language to app config
                app_config->set("language", m_language_info_system->CanonicalName.ToUTF8().data());
            } else {
                {
                    // Allocating a temporary locale will switch the default wxTranslations to its internal wxTranslations instance.
                    wxLocale temp_locale;
                    temp_locale.Init();
                    // Set the current translation's language to default, otherwise GetBestTranslation() may not work (see the wxWidgets source code).
                    wxTranslations::Get()->SetLanguage(wxLANGUAGE_DEFAULT);
                    // Let the wxFileTranslationsLoader enumerate all translation dictionaries for PrusaSlicer
                    // and try to match them with the system specific "preferred languages".
                    // There seems to be a support for that on Windows and OSX, while on Linuxes the code just returns wxLocale::GetSystemLanguage().
                    // The last parameter gets added to the list of detected dictionaries. This is a workaround
                    // for not having the English dictionary. Let's hope wxWidgets of various versions process this call the same way.
                    wxString best_language = wxTranslations::Get()->GetBestTranslation(SLIC3R_APP_KEY, wxLANGUAGE_ENGLISH);
                    if (!best_language.IsEmpty()) {
                        m_language_info_best = wxLocale::FindLanguageInfo(best_language);
                        BOOST_LOG_TRIVIAL(info) << boost::format("Best translation language detected (may be different from user locales): %1%") %
                                                        m_language_info_best->CanonicalName.ToUTF8().data();
                        app_config->set("language", m_language_info_best->CanonicalName.ToUTF8().data());
                    }
#ifdef __linux__
                    wxString lc_all;
                    if (wxGetEnv("LC_ALL", &lc_all) && !lc_all.IsEmpty()) {
                        // Best language returned by wxWidgets on Linux apparently does not respect LC_ALL.
                        // Disregard the "best" suggestion in case LC_ALL is provided.
                        m_language_info_best = nullptr;
                    }
#endif
                }
            }
        }
    }

	const wxLanguageInfo *language_info = language.empty() ? nullptr : wxLocale::FindLanguageInfo(language);
	if (! language.empty() && (language_info == nullptr || language_info->CanonicalName.empty())) {
		// Fix for wxWidgets issue, where the FindLanguageInfo() returns locales with undefined ANSII code (wxLANGUAGE_KONKANI or wxLANGUAGE_MANIPURI).
		language_info = nullptr;
    	BOOST_LOG_TRIVIAL(error) << boost::format("Language code \"%1%\" is not supported") % language.ToUTF8().data();
	}

	if (language_info != nullptr && language_info->LayoutDirection == wxLayout_RightToLeft) {
    	BOOST_LOG_TRIVIAL(trace) << boost::format("The following language code requires right to left layout, which is not supported by OrcaSlicer: %1%") % language_info->CanonicalName.ToUTF8().data();
		language_info = nullptr;
	}

    if (language_info == nullptr) {
        // PrusaSlicer does not support the Right to Left languages yet.
        if (m_language_info_system != nullptr && m_language_info_system->LayoutDirection != wxLayout_RightToLeft)
            language_info = m_language_info_system;
        if (m_language_info_best != nullptr && m_language_info_best->LayoutDirection != wxLayout_RightToLeft)
        	language_info = m_language_info_best;
	    if (language_info == nullptr)
			language_info = wxLocale::GetLanguageInfo(wxLANGUAGE_ENGLISH_US);
    }

    const wxLanguageInfo *translation_language_info = language_info;
    const wxString requested_language_code = translation_language_info->CanonicalName;
    const wxLanguageInfo *locale_language_info = translation_language_info;
    BOOST_LOG_TRIVIAL(trace) << boost::format("Requested translation language %1%") % requested_language_code.ToUTF8().data();

    // Select language for locales. This language may be different from the language of the dictionary.
    //if (language_info == m_language_info_best || language_info == m_language_info_system) {
    //    // The current language matches user's default profile exactly. That's great.
    //} else if (m_language_info_best != nullptr && language_info->CanonicalName.BeforeFirst('_') == m_language_info_best->CanonicalName.BeforeFirst('_')) {
    //    // Use whatever the operating system recommends, if it the language code of the dictionary matches the recommended language.
    //    // This allows a Swiss guy to use a German dictionary without forcing him to German locales.
    //    language_info = m_language_info_best;
    //} else if (m_language_info_system != nullptr && language_info->CanonicalName.BeforeFirst('_') == m_language_info_system->CanonicalName.BeforeFirst('_'))
    //    language_info = m_language_info_system;

    // Alternate language code.
    wxLanguage language_dict = wxLanguage(translation_language_info->Language);
    if (translation_language_info->CanonicalName.BeforeFirst('_') == "sk") {
    	// Slovaks understand Czech well. Give them the Czech translation.
    	language_dict = wxLANGUAGE_CZECH;
		BOOST_LOG_TRIVIAL(info) << "Using Czech dictionaries for Slovak language";
    }

#ifdef __linux__
    // If we can't find this locale , try to use different one for the language
    // instead of just reporting that it is impossible to switch.
    if (!wxLocale::IsAvailable(locale_language_info->Language) && m_language_info_system) {
        std::string original_lang = into_u8(locale_language_info->CanonicalName);
        locale_language_info = linux_get_existing_locale_language(locale_language_info, m_language_info_system);
        if (locale_language_info != nullptr && locale_language_info != translation_language_info) {
            BOOST_LOG_TRIVIAL(info) << boost::format("Can't use locale %1% directly (missing locales). Using locale %2% instead.")
                                        % original_lang % locale_language_info->CanonicalName.ToUTF8().data();
        }
    }
#endif

    // Try base language without region (e.g., "en" from "en_IL") on all platforms
    if (locale_language_info == nullptr || !wxLocale::IsAvailable(locale_language_info->Language)) {
        wxString base_lang = requested_language_code.BeforeFirst('_');
        if (base_lang != requested_language_code) {
            const wxLanguageInfo *base_info = wxLocale::FindLanguageInfo(base_lang);
            if (base_info && wxLocale::IsAvailable(base_info->Language)) {
                BOOST_LOG_TRIVIAL(info) << boost::format("Locale %1% not available. Falling back to base language %2%.")
                    % requested_language_code.ToUTF8().data() % base_info->CanonicalName.ToUTF8().data();
                locale_language_info = base_info;
            }
        }
    }

    bool use_environment_locale = false;
    // Generic fallback chain for all platforms
    if (locale_language_info == nullptr || !wxLocale::IsAvailable(locale_language_info->Language)) {
        auto try_locale = [](const wxLanguageInfo* candidate) -> const wxLanguageInfo* {
            return (candidate && wxLocale::IsAvailable(candidate->Language)) ? candidate : nullptr;
        };
        const wxLanguageInfo* fallback_locale_info =
            try_locale(m_wxLocale ? wxLocale::GetLanguageInfo(wxLanguage(m_wxLocale->GetLanguage())) : nullptr);
        if (!fallback_locale_info) fallback_locale_info = try_locale(m_language_info_system);
        if (!fallback_locale_info) fallback_locale_info = try_locale(m_language_info_best);
        if (!fallback_locale_info) fallback_locale_info = try_locale(wxLocale::GetLanguageInfo(wxLANGUAGE_ENGLISH_US));
        if (!fallback_locale_info) fallback_locale_info = try_locale(wxLocale::GetLanguageInfo(wxLANGUAGE_ENGLISH_UK));
        if (fallback_locale_info != nullptr) {
            BOOST_LOG_TRIVIAL(info) << boost::format("Using fallback locale %1% while keeping translation dictionary %2%.")
                                        % fallback_locale_info->CanonicalName.ToUTF8().data() % requested_language_code.ToUTF8().data();
            locale_language_info = fallback_locale_info;
        }
#if !defined(_WIN32) && !defined(__APPLE__)
        // Uses the environment's locale last, since wxLocale::IsAvailable() can't report it (the AppImage forces LC_ALL=C).
        else if (locale_t environment_locale = newlocale(LC_ALL_MASK, "", locale_t(0))) {
            freelocale(environment_locale);
            use_environment_locale = true;
            BOOST_LOG_TRIVIAL(info) << boost::format("No locale for %1% or its fallbacks is installed. Using the environment locale instead.")
                                        % requested_language_code.ToUTF8().data();
        }
#endif
    }

    if (initial) {
        // bbs supported languages
        //TODO: use a global one with Preference
        //wxLanguage supported_languages[]{
        //    wxLANGUAGE_ENGLISH,
        //    wxLANGUAGE_CHINESE_SIMPLIFIED,
        //    wxLANGUAGE_GERMAN,
        //    wxLANGUAGE_FRENCH,
        //    wxLANGUAGE_SPANISH,
        //    wxLANGUAGE_SWEDISH,
        //    wxLANGUAGE_DUTCH,
        //    wxLANGUAGE_HUNGARIAN,
        //    wxLANGUAGE_JAPANESE,
        //    wxLANGUAGE_ITALIAN
        //};
        //std::string cur_language = app_config->get("language");
        //if (cur_language != "") {
        //    //cleanup the language wrongly set before
        //    const wxLanguageInfo *langinfo = nullptr;
        //    bool embedded_language = false;
        //    int language_num = sizeof(supported_languages) / sizeof(supported_languages[0]);
        //    for (auto index = 0; index < language_num; index++) {
        //        langinfo = wxLocale::GetLanguageInfo(supported_languages[index]);
        //        std::string temp_lan = langinfo->CanonicalName.ToUTF8().data();
        //        if (cur_language == temp_lan) {
        //            embedded_language = true;
        //            break;
        //        }
        //    }
        //    if (!embedded_language)
        //        app_config->erase("app", "language");
        //}
    }

    const std::string locale_name = use_environment_locale ? "the environment locale" : into_u8(locale_language_info->CanonicalName);
	BOOST_LOG_TRIVIAL(trace) << boost::format("Switching wxLocales to %1%") % locale_name;

    if (!use_environment_locale && !wxLocale::IsAvailable(locale_language_info->Language)) {
    	// Loading the language dictionary failed.
	    wxString message = wxString::Format(_L("Switching Orca Slicer to language %s failed."), requested_language_code);
#if !defined(_WIN32) && !defined(__APPLE__)
        // likely some linux system
        message += _L("\nYou may need to reconfigure the missing locales, likely by running the \"locale-gen\" and \"dpkg-reconfigure locales\" commands.\n");
#endif
        if (initial)
        	message += "\n\n" + _L("Application will close.");
        wxMessageBox(message, _L("Orca Slicer - Switching language failed"), wxOK | wxICON_ERROR);
        if (initial)
			std::exit(EXIT_FAILURE);
		else
			return false;
    }

    // Release the old locales, create new locales.
    //FIXME wxWidgets cause havoc if the current locale is deleted. We just forget it causing memory leaks for now.
    m_wxLocale.release();
    m_wxLocale = Slic3r::make_unique<wxLocale>();
    // Defers the wxstd catalog until after SetLanguage() below, so it matches the dictionary's language.
    if (!m_wxLocale->Init(use_environment_locale ? wxLANGUAGE_DEFAULT : locale_language_info->Language, wxLOCALE_DONT_LOAD_DEFAULT))
        BOOST_LOG_TRIVIAL(error) << boost::format("Failed to set the locale to %1%") % locale_name;
    // Override language at the active wxTranslations class (which is stored in the active m_wxLocale)
    // to load possibly different dictionary, for example, load Czech dictionary for Slovak language.
    wxTranslations::Get()->SetLanguage(language_dict);
    wxTranslations::Get()->AddStdCatalog();
    m_wxLocale->AddCatalog(SLIC3R_APP_KEY);
    m_active_language_code = requested_language_code;
    m_imgui->set_language(into_u8(requested_language_code));

    //FIXME This is a temporary workaround, the correct solution is to switch to "C" locale during file import / export only.
    //wxSetlocale(LC_NUMERIC, "C");
    Preset::update_suffix_modified((_L("*") + " ").ToUTF8().data());
    HintDatabase::get_instance().reinit();
	return true;
}

Tab* GUI_App::get_tab(Preset::Type type)
{
    for (Tab* tab: tabs_list)
        if (tab->type() == type)
            return tab->completed() ? tab : nullptr; // To avoid actions with no-completed Tab
    return nullptr;
}

Tab* GUI_App::get_plate_tab()
{
    return plate_tab;
}

Tab* GUI_App::get_model_tab(bool part)
{
    return model_tabs_list[part ? 1 : 0];
}

Tab* GUI_App::get_layer_tab()
{
    return model_tabs_list[2];
}

namespace
{
ConfigOptionMode saved_mode_from_string(const std::string& mode)
{
    return mode == "expert" ? comExpert :
           mode == "advanced" ? comAdvanced :
           mode == "develop" ? comAdvanced :
           comSimple;
}

std::string saved_mode_to_string(ConfigOptionMode mode)
{
    return mode == comExpert ? "expert" :
           mode == comAdvanced ? "advanced" :
           "simple";
}

std::string effective_mode_to_string(ConfigOptionMode mode)
{
    return mode == comDevelop ? "develop" : saved_mode_to_string(mode);
}
}

ConfigOptionMode GUI_App::get_saved_mode()
{
    if (!app_config->has("user_mode"))
        return comSimple;

    return saved_mode_from_string(app_config->get("user_mode"));
}

bool GUI_App::starts_on_prepare() const
{
    return app_config->get("default_page") == "1";
}

int GUI_App::input_idle_ms() const
{
    return int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_last_input).count());
}

// Every wxCommandEvent claims the user-input category, so only real mouse and key events count,
// plus main window resizes, since a border drag produces no mouse events.
int GUI_App::FilterEvent(wxEvent& event)
{
    if ((!event.IsCommandEvent() && (event.GetEventCategory() & wxEVT_CATEGORY_USER_INPUT)) ||
        (event.GetEventType() == wxEVT_SIZE && event.GetEventObject() == mainframe))
        m_last_input = std::chrono::steady_clock::now();
#ifdef __APPLE__
    // Re-activating the app via Cmd+Tab orders the main frame front and buries an open dialog; AppKit keeps
    // a child window above its parent. Every wxDialog, not only DPIDialog, sends this event once Show(true)
    // has put it on screen. wx detaches the window in Show(false) and on destroy.
    if (event.GetEventType() == wxEVT_INIT_DIALOG) {
        auto* dialog = dynamic_cast<wxDialog*>(event.GetEventObject());
        if (dialog && dialog->IsShown()) {
            wxWindow* owner = wxGetTopLevelParent(dialog->GetParent());
            if (!owner && dialog->IsModal())
                owner = GetTopWindow();
            if (owner && owner != dialog && owner->IsShown())
                keep_window_above(dialog->GetHandle(), owner->GetHandle(), true);
        }
    }
#endif
    return Event_Skip;
}

ConfigOptionMode GUI_App::get_mode()
{
    return app_config->get_bool("developer_mode") ? comDevelop : get_saved_mode();
}

std::string GUI_App::get_saved_mode_str()
{
    return saved_mode_to_string(get_saved_mode());
}

std::string GUI_App::get_mode_str()
{
    return effective_mode_to_string(get_mode());
}

void GUI_App::save_mode(const /*ConfigOptionMode*/int mode)
{
    const auto saved_mode = mode == comExpert ? comExpert :
                            mode == comAdvanced ? comAdvanced :
                            mode == comSimple ? comSimple :
                            get_saved_mode();
    app_config->set("user_mode", saved_mode_to_string(saved_mode));
    update_mode();
}

void GUI_App::set_mode(ConfigOptionMode mode)
{
    const bool was_developer = app_config->get_bool("developer_mode");
    if (was_developer)
        app_config->set_bool("developer_mode", false);
    save_mode(mode);
    if (was_developer)
        app_config->save();
}

void GUI_App::enable_developer_mode()
{
    app_config->set_bool("developer_mode", true);
    update_mode();
}

// Update view mode according to selected menu
void GUI_App::update_mode()
{
    sidebar().update_mode();

    //BBS: GUI refactor
    if (mainframe->m_param_panel)
        mainframe->m_param_panel->update_mode();
    if (mainframe->m_param_dialog)
        mainframe->m_param_dialog->panel()->update_mode();
    if (PrinterWebView* view = PrinterWebView::if_built())
        view->update_mode();
    if (MonitorPanel* monitor = MonitorPanel::if_built()) {
        if (PrinterWebView* view = monitor->web_view())
            view->update_mode();
        if (PrinterWebView* view = monitor->admin_web_view())
            view->update_mode();
    }
    if (WebViewPanel* home = WebViewPanel::if_built())
        home->update_mode();

#ifdef _MSW_DARK_MODE
    if (!wxGetApp().tabs_as_menu())
        dynamic_cast<Notebook*>(mainframe->m_tabpanel)->UpdateMode();
#endif

    for (auto tab : tabs_list)
        tab->update_mode();
    for (auto tab : model_tabs_list)
        tab->update_mode();

    //BBS plater()->update_menus();

    plater()->canvas3D()->update_gizmos_on_off_state();
}

void GUI_App::update_internal_development() {
    if (WebViewPanel* home = WebViewPanel::if_built())
        home->update_mode();
    if (PrinterWebView* view = PrinterWebView::if_built())
        view->update_mode();
    if (MonitorPanel* monitor = MonitorPanel::if_built()) {
        if (PrinterWebView* view = monitor->web_view())
            view->update_mode();
        if (PrinterWebView* view = monitor->admin_web_view())
            view->update_mode();
    }
}

void GUI_App::show_ip_address_enter_dialog(wxString title)
{
    auto evt = new wxCommandEvent(EVT_SHOW_IP_DIALOG);
    evt->SetString(title);
    evt->SetInt(-1);
    wxQueueEvent(this, evt);
}

bool GUI_App::show_modal_ip_address_enter_dialog(bool input_sn, wxString title)
{
    DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return false;
    if (!dev->get_selected_machine()) return false;
    auto obj = dev->get_selected_machine();

    InputIpAddressDialog dlg(nullptr);
    dlg.m_need_input_sn = input_sn;
    dlg.set_machine_obj(obj);
    if (!title.empty()) dlg.update_title(title);

    dlg.Bind(EVT_ENTER_IP_ADDRESS, [obj](wxCommandEvent& e) {
        auto selection_data_arr = wxSplit(e.GetString().ToStdString(), '|');

        if (selection_data_arr.size() == 2) {
            auto ip_address = selection_data_arr[0];
            auto access_code = selection_data_arr[1];

            BOOST_LOG_TRIVIAL(info) << "User enter IP address is " << ip_address;
            if (!ip_address.empty()) {
                wxGetApp().app_config->set_str("ip_address", obj->get_dev_id(), ip_address.ToStdString());
                wxGetApp().app_config->save();

                obj->set_dev_ip(ip_address.ToStdString());
                obj->set_access_code(access_code.ToStdString());
            }
        }
    });

    if (dlg.ShowModal() == wxID_YES) {
        return true;
    }
    return false;
}

void  GUI_App::show_ip_address_enter_dialog_handler(wxCommandEvent& evt)
{
    wxString title = evt.GetString();
    int mode = evt.GetInt();
    show_modal_ip_address_enter_dialog(mode == -1?false:true, title);
}

void GUI_App::open_presetbundledialog(size_t open_on_tab, const std::string& highlight_option)
{
    bool app_layout_changed = false;
    {

        if(m_preset_bundle_dlg)
        {
            return;
        }
        m_preset_bundle_dlg = new PresetBundleDialog(mainframe, open_on_tab, highlight_option);
        m_preset_bundle_dlg->Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent&) {                                                                                                                                                                                                          
            if (m_preset_bundle_dlg)                                                                                                                                                                                                                                           
                m_preset_bundle_dlg = nullptr;                                                                                                                                                                                                                                                
        });
        // PresetBundleDialog dlg(mainframe, open_on_tab, highlight_option);
        m_preset_bundle_dlg->ShowModal();
        if (m_preset_bundle_dlg) {                                                                                                                                                                                                                                             
            m_preset_bundle_dlg->Destroy();                                                                                                                                                                                                                                                              
            m_preset_bundle_dlg = nullptr;                                                                                                                                                                                                                                            
        }
        this->plater_->get_current_canvas3D()->force_set_focus();
        
    }
}

void GUI_App::open_plugins_dialog(size_t open_on_tab, const std::string& highlight_option)
{
    if (m_plugins_dlg) {
        m_plugins_dlg->Show();
        m_plugins_dlg->Raise();
        return;
    }

    try {
        m_plugins_dlg = new PluginsDialog(mainframe, wxID_ANY, _L("Plugins"));
        m_plugins_dlg->set_open_terminal_dlg_fn();
        m_plugins_dlg->Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent& event) {
            if (event.GetEventObject() == m_plugins_dlg)
                m_plugins_dlg = nullptr;
            event.Skip();
        });

        m_plugins_dlg->Show();
        m_plugins_dlg->Raise();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "open_plugins_dialog failed: " << e.what();
        if (m_plugins_dlg) {
            m_plugins_dlg->Destroy();
            m_plugins_dlg = nullptr;
        }
        wxMessageBox(wxString::Format(_L("Failed to open the Plugins dialog:\n%s"), from_u8(e.what())), _L("Plugins"),
                     wxOK | wxICON_ERROR, mainframe);
    } catch (...) {
        BOOST_LOG_TRIVIAL(error) << "open_plugins_dialog failed with a non-standard exception";
        if (m_plugins_dlg) {
            m_plugins_dlg->Destroy();
            m_plugins_dlg = nullptr;
        }
        wxMessageBox(_L("Failed to open the Plugins dialog (unknown error)."), _L("Plugins"), wxOK | wxICON_ERROR, mainframe);
    }
}

void GUI_App::notify_plugin_permissions_changed(const std::string& plugin_key)
{
    // The dialog owns its webview and clears m_plugins_dlg from its destroy handler, so check the
    // pointer here on the GUI thread rather than capturing it in an asynchronous callback.
    if (is_closing() || m_plugins_dlg == nullptr)
        return;

    BOOST_LOG_TRIVIAL(debug) << "Plugins dialog refresh after a stored permission change for " << plugin_key;
    m_plugins_dlg->refresh_permissions_if_visible();
}

Ops::RefreshTicket GUI_App::refresh_plugins()
{
    // The metadata refresh blocks on disc discovery and a cloud round-trip, so it runs off the UI thread, after
    // the refreshes asked for before it, and the notification manager reports its end -- the speed dial needs no
    // dialog.
    return Ops::start_plugin_refresh([](const std::string& what, bool unknown_error) {
        // An unknown failure's text is translated in CallAfter: wx translation isn't safe off the UI thread.
        const wxString error = from_u8(what);
        if (!wxTheApp)
            return;
        wxTheApp->CallAfter([error, unknown_error]() {
            if (wxGetApp().is_closing())
                return;
            wxGetApp().update_plugins_dialog();
            Plater* plater = wxGetApp().plater();
            if (plater == nullptr)
                return;
            if (error.IsEmpty() && !unknown_error)
                plater->get_notification_manager()->push_notification(
                    NotificationType::CustomNotification,
                    NotificationManager::NotificationLevel::RegularNotificationLevel,
                    into_u8(_L("Plugins refreshed.")));
            else
                plater->get_notification_manager()->push_notification(
                    NotificationType::CustomNotification,
                    NotificationManager::NotificationLevel::ErrorNotificationLevel,
                    into_u8(wxString::Format(_L("Failed to refresh plugins: %s"), unknown_error ? _L("Unknown error") : error)));
        });
    });
}

void GUI_App::update_plugins_dialog()
{
    if (!is_closing() && m_plugins_dlg != nullptr)
        m_plugins_dlg->update_plugin_dialog_ui();
}

void GUI_App::open_terminal_dialog()
{
    // Reached from the plugins dialog's webview ("open_terminal" command), i.e. from
    // inside the webview script-message callback, which GTK/macOS deliver synchronously
    // (see ui_create_window in PluginHostUi.cpp). TerminalDialog hosts a webview of its
    // own, so creating or presenting it on that stack is the same class as the Linux
    // gtk_window_present crash — defer all window work to a clean main-loop iteration.
    CallAfter([this]() {
        if (m_terminal_dlg) {
            // Re-front the existing window; guard Show() per #13657 (GTK re-enters
            // layout when showing an already-visible window).
            if (!m_terminal_dlg->IsShown())
                m_terminal_dlg->Show();
            m_terminal_dlg->Raise();
            return;
        }

        m_terminal_dlg = new TerminalDialog(mainframe, wxID_ANY, _L("Plugin Terminal"),
                                            wxDefaultPosition, wxSize(820, 600));
        m_terminal_dlg->Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent& event) {
            if (event.GetEventObject() == m_terminal_dlg)
                m_terminal_dlg = nullptr;
            event.Skip();
        });

        // Show() alone activates and fronts a freshly created window on every platform.
        m_terminal_dlg->Show();
    });
}

void GUI_App::open_speed_dial()
{
    if (!mainframe)
        return;
    if (!m_speed_dial_dialog) {
        m_speed_dial_dialog = new SpeedDialWebDialog(mainframe);
        m_speed_dial_dialog->Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent& event) {
            if (event.GetEventObject() == m_speed_dial_dialog)
                m_speed_dial_dialog = nullptr;
            event.Skip();
        });
    }
    m_speed_dial_dialog->request_show();
}

void GUI_App::open_exportpresetbundledialog(size_t open_on_tab, const std::string& highlight_option)
{
    bool app_layout_changed = false;
    {
        ExportPresetBundleDialog dlg(mainframe, open_on_tab, highlight_option);
        dlg.ShowModal();
        this->plater_->get_current_canvas3D()->force_set_focus();
        #if ENABLE_GCODE_LINES_ID_IN_H_SLIDER
            if (dlg.seq_top_layer_only_changed() || dlg.seq_seq_top_gcode_indices_changed())
        #else
                if (dlg.seq_top_layer_only_changed())
        #endif // ENABLE_GCODE_LINES_ID_IN_H_SLIDER
                    this->plater_->reload_print();
    }
}

void GUI_App::open_preferences() { open_preferences(PreferencesTab::General); }

void GUI_App::open_preferences(PreferencesTab tab, const std::string& highlight_option)
{
    // Render settings the canvas reads every frame; a change needs one redraw to show.
    const std::vector<std::string>& opengl_render_setting_keys = Ops::canvas_preferences();
    std::vector<std::string> previous_opengl_render_settings;
    for (const std::string& key : opengl_render_setting_keys)
        previous_opengl_render_settings.emplace_back(app_config->get(key));

    bool need_recreate_gui = false;
    bool update_channel_changed = false;
    std::string pending_language;
    {
        // the dialog needs to be destroyed before the call to recreate_GUI()
        // or sometimes the application crashes into wxDialogBase() destructor
        // so we put it into an inner scope
        // Compare the channel actually in effect, not the stored string: an empty value and
        // "stable" name the same channel, and picking Stable again must not drop a verified
        // download or run a check.
        const UpdateChannel channel_before =
            effective_update_channel(app_config->update_channel(), current_install_flavour());
        PreferencesDialog dlg(mainframe);
        dlg.select_tab(tab, highlight_option);
        dlg.ShowModal();
        // Checked once the dialog is closed: an update started while it is open would
        // hand its result to a dialog that is still modal.
        if (effective_update_channel(app_config->update_channel(), current_install_flavour()) != channel_before) {
            // The skip names a version of the channel the user has left, so it does not carry
            // over. Cleared here, where the net change is known: a channel toggled away and
            // back inside the dialog leaves the skip in force.
            app_config->set("skip_version", "");
            // The candidate, its notification and its artifact belong to the channel the user
            // has left. The deletion takes the download lock, so a prefetch still writing the
            // old build is left alone and the file is swept on a later check.
            const std::string old_asset = m_update_candidate.asset.name;
            clear_update_candidate();
            if (!old_asset.empty())
                drop_cached_update(old_asset);
            // Run once the dialog and any GUI rebuild are done, so the check's answer cannot
            // open a modal dialog while the main frame is still being replaced.
            update_channel_changed = true;
        }
        need_recreate_gui = dlg.recreate_GUI();
        pending_language = dlg.pending_language();
        if (!need_recreate_gui) {
            this->plater_->get_current_canvas3D()->force_set_focus();
#if ENABLE_GCODE_LINES_ID_IN_H_SLIDER
            if (dlg.seq_top_layer_only_changed() || dlg.seq_seq_top_gcode_indices_changed())
#else
            if (dlg.seq_top_layer_only_changed())
#endif // ENABLE_GCODE_LINES_ID_IN_H_SLIDER
                this->plater_->reload_print();
#ifdef _WIN32
            if (is_editor()) {
                if (app_config->get("associate_3mf") == "true")
                    associate_files(L"3mf");
                if (app_config->get("associate_stl") == "true")
                    associate_files(L"stl");
                if (app_config->get("associate_step") == "true") {
                    associate_files(L"step");
                    associate_files(L"stp");
                }
                associate_url(L"orcaslicer");
            }
            else {
                if (app_config->get("associate_gcode") == "true")
                    associate_files(L"gcode");
            }
#endif // _WIN32
        }
    }

    bool opengl_render_settings_changed = false;
    for (size_t i = 0; i < previous_opengl_render_settings.size(); ++i)
        opengl_render_settings_changed |= app_config->get(opengl_render_setting_keys[i]) != previous_opengl_render_settings[i];
    if (opengl_render_settings_changed && !need_recreate_gui && this->plater_ != nullptr) {
        this->plater_->set_current_canvas_as_dirty();
        this->plater_->get_current_canvas3D()->force_set_focus();
    }

    if (!pending_language.empty()) {
        const std::string previous_language = app_config->get("language");
        app_config->set("language", pending_language);
        if (!load_language(wxString::FromUTF8(pending_language), false)) {
            app_config->set("language", previous_language);
            if (this->plater_)
                this->plater_->get_current_canvas3D()->force_set_focus();
            return;
        }
        // Built-in Speed Dial command titles are copied from the catalog at init and don't follow a
        // live locale switch; rebuild them in the new language before the GUI and the Speed Dial rebuild.
        m_action_registry->relocalize_builtins();
    }

    if (need_recreate_gui)
        recreate_GUI(_L("Changing application language"));

    // Deferred past the rebuild above: the check's answer opens a modal dialog, which must
    // not land while recreate_GUI() is still swapping the main frame.
    if (update_channel_changed) {
#ifdef __APPLE__
        // Sparkle reads the feed of the stored channel before each check.
        MacUpdater::channel_changed();
#endif
        check_new_version_sf(1);
    }
}

bool GUI_App::has_unsaved_preset_changes() const
{
    PrinterTechnology printer_technology = preset_bundle->printers.get_edited_preset().printer_technology();
    for (const Tab* const tab : tabs_list) {
        if (tab->supports_printer_technology(printer_technology) && tab->saved_preset_is_dirty())
            return true;
    }
    return false;
}

bool GUI_App::has_current_preset_changes() const
{
    PrinterTechnology printer_technology = preset_bundle->printers.get_edited_preset().printer_technology();
    for (const Tab* const tab : tabs_list) {
        if (tab->supports_printer_technology(printer_technology) && tab->current_preset_is_dirty())
            return true;
    }
    return false;
}

void GUI_App::update_saved_preset_from_current_preset()
{
    PrinterTechnology printer_technology = preset_bundle->printers.get_edited_preset().printer_technology();
    for (Tab* tab : tabs_list) {
        if (tab->supports_printer_technology(printer_technology))
            tab->update_saved_preset_from_current_preset();
    }
}

std::vector<std::pair<unsigned int, std::string>> GUI_App::get_selected_presets() const
{
    std::vector<std::pair<unsigned int, std::string>> ret;
    PrinterTechnology printer_technology = preset_bundle->printers.get_edited_preset().printer_technology();
    for (Tab* tab : tabs_list) {
        if (tab->supports_printer_technology(printer_technology)) {
            const PresetCollection* presets = tab->get_presets();
            ret.push_back({ static_cast<unsigned int>(presets->type()), presets->get_selected_preset_name() });
        }
    }
    return ret;
}

// To notify the user whether he is aware that some preset changes will be lost,
// UnsavedChangesDialog: "Discard / Save / Cancel"
// This is called when:
// - Close Application & Current project isn't saved
// - Load Project      & Current project isn't saved
// - Undo / Redo with change of print technologie
// - Loading snapshot
// - Loading config_file/bundle
// UnsavedChangesDialog: "Don't save / Save / Cancel"
// This is called when:
// - Exporting config_bundle
// - Taking snapshot
bool GUI_App::check_and_save_current_preset_changes(const wxString& caption, const wxString& header, bool remember_choice/* = true*/, bool dont_save_insted_of_discard/* = false*/)
{
    if (has_current_preset_changes()) {
        int act_buttons = ActionButtons::SAVE;
        if (dont_save_insted_of_discard)
            act_buttons |= ActionButtons::DONT_SAVE;
        if (remember_choice)
            act_buttons |= ActionButtons::REMEMBER_CHOISE;
        UnsavedChangesDialog dlg(caption, header, "", act_buttons);
        bool no_need_change = dlg.getUpdateItemCount() == 0 ? true : false;
        if (!no_need_change && dlg.ShowModal() == wxID_CANCEL)
            return false;

        if (dlg.save_preset())  // save selected changes
        {
            //BBS: add project embedded preset relate logic
            for (const UnsavedChangesDialog::PresetData& nt : dlg.get_names_and_types())
                preset_bundle->save_changes_for_preset(nt.name, nt.type, dlg.get_unselected_options(nt.type), nt.save_to_project);
            //for (const std::pair<std::string, Preset::Type>& nt : dlg.get_names_and_types())
            //    preset_bundle->save_changes_for_preset(nt.first, nt.second, dlg.get_unselected_options(nt.second));

            load_current_presets(false);

            // if we saved changes to the new presets, we should to
            // synchronize config.ini with the current selections.
            preset_bundle->export_selections(*app_config);

            //MessageDialog(nullptr, _L_PLURAL("Modifications to the preset have been saved",
            //                                 "Modifications to the presets have been saved", dlg.get_names_and_types().size())).ShowModal();
        }
    }

    return true;
}

void GUI_App::apply_keeped_preset_modifications()
{
    PrinterTechnology printer_technology = preset_bundle->printers.get_edited_preset().printer_technology();
    for (Tab* tab : tabs_list) {
        if (tab->supports_printer_technology(printer_technology))
            tab->apply_config_from_cache();
    }
    load_current_presets(false);
}

void GUI_App::discard_current_preset_changes()
{
    PrinterTechnology printer_technology = preset_bundle->printers.get_edited_preset().printer_technology();
    for (const Tab* const tab : tabs_list) {
        if (tab->supports_printer_technology(printer_technology) && tab->current_preset_is_dirty())
            tab->m_presets->discard_current_changes();
    }
    load_current_presets(false);
}

// This is called when creating new project or load another project
// OR close ConfigWizard
// to ask the user what should we do with unsaved changes for presets.
// New Project          => Current project is saved    => UnsavedChangesDialog: "Keep / Discard / Cancel"
//                      => Current project isn't saved => UnsavedChangesDialog: "Keep / Discard / Save / Cancel"
// Close ConfigWizard   => Current project is saved    => UnsavedChangesDialog: "Keep / Discard / Save / Cancel"
// Note: no_nullptr postponed_apply_of_keeped_changes indicates that thie function is called after ConfigWizard is closed
bool GUI_App::check_and_keep_current_preset_changes(const wxString& caption, const wxString& header, int action_buttons, bool* postponed_apply_of_keeped_changes/* = nullptr*/)
{
    if (has_current_preset_changes()) {
        bool is_called_from_configwizard = postponed_apply_of_keeped_changes != nullptr;

        UnsavedChangesDialog dlg(caption, header, "", action_buttons);
        bool no_need_change = dlg.getUpdateItemCount() == 0 ? true : false;
        if (!no_need_change && dlg.ShowModal() == wxID_CANCEL)
            return false;

        if (dlg.discard() || no_need_change)
            discard_current_preset_changes();
        else  // save selected changes
        {
            //BBS: add project embedded preset relate logic
            const auto& preset_names_and_types = dlg.get_names_and_types();
            if (dlg.save_preset()) {
                for (const UnsavedChangesDialog::PresetData& nt : preset_names_and_types)
                    preset_bundle->save_changes_for_preset(nt.name, nt.type, dlg.get_unselected_options(nt.type), nt.save_to_project);

                // if we saved changes to the new presets, we should to
                // synchronize config.ini with the current selections.
                preset_bundle->export_selections(*app_config);

                //wxString text = _L_PLURAL("Modifications to the preset have been saved",
                //    "Modifications to the presets have been saved", preset_names_and_types.size());
                //if (!is_called_from_configwizard)
                //    text += "\n\n" + _L("All modifications will be discarded for new project.");

                //MessageDialog(nullptr, text).ShowModal();
                discard_current_preset_changes();
            }
            else if (dlg.transfer_changes() && (dlg.has_unselected_options() || is_called_from_configwizard)) {
                // execute this part of code only if not all modifications are keeping to the new project
                // OR this function is called when ConfigWizard is closed and "Keep modifications" is selected
                for (const UnsavedChangesDialog::PresetData& nt : preset_names_and_types) {
                    Preset::Type type = nt.type;
                    Tab* tab = get_tab(type);
                    std::vector<std::string> selected_options = dlg.get_selected_options(type);
                    if (type == Preset::TYPE_PRINTER) {
                        auto it = std::find(selected_options.begin(), selected_options.end(), "extruders_count");
                        if (it != selected_options.end()) {
                            // erase "extruders_count" option from the list
                            selected_options.erase(it);
                            // cache the extruders count
                            static_cast<TabPrinter*>(tab)->cache_extruder_cnt();
                        }
                    }
                    std::vector<std::string> selected_options2;
                    std::transform(selected_options.begin(), selected_options.end(), std::back_inserter(selected_options2), [](auto & o) {
                        auto i = o.find('#');
                        return i != std::string::npos ? o.substr(0, i) : o;
                    });
                    tab->cache_config_diff(selected_options2);
                    if (!is_called_from_configwizard)
                        tab->m_presets->discard_current_changes();
                }
                if (is_called_from_configwizard)
                    *postponed_apply_of_keeped_changes = true;
                else
                    apply_keeped_preset_modifications();
            }
        }
    }

    return true;
}

bool GUI_App::can_load_project()
{
    return true;
}

bool GUI_App::check_print_host_queue()
{
    wxString dirty;
    std::vector<std::pair<std::string, std::string>> jobs;
    // Get ongoing jobs from dialog
    mainframe->m_printhost_queue_dlg->get_active_jobs(jobs);
    if (jobs.empty())
        return true;
    // Show dialog
    wxString job_string = wxString();
    for (const auto& job : jobs) {
        job_string += format_wxstr("   %1% : %2% \n", job.first, job.second);
    }
    wxString message;
    message += _(L("The uploads are still ongoing")) + ":\n\n" + job_string +"\n" + _(L("Stop them and continue anyway?"));
    //wxMessageDialog dialog(mainframe,
    MessageDialog dialog(mainframe,
        message,
        wxString(SLIC3R_APP_NAME) + " - " + _(L("Ongoing uploads")),
        wxICON_QUESTION | wxYES_NO | wxNO_DEFAULT);
    if (dialog.ShowModal() == wxID_YES)
        return true;

    // TODO: If already shown, bring forward
    mainframe->m_printhost_queue_dlg->Show();
    return false;
}

bool GUI_App::checked_tab(Tab* tab)
{
    bool ret = true;
    if (find(tabs_list.begin(), tabs_list.end(), tab) == tabs_list.end() &&
        find(model_tabs_list.begin(), model_tabs_list.end(), tab) == model_tabs_list.end())
        ret = false;
    return ret;
}

// Update UI / Tabs to reflect changes in the currently loaded presets
//BBS: add preset combo box re-activate logic
void GUI_App::load_current_presets(bool active_preset_combox/*= false*/, bool check_printer_presets_ /*= true*/)
{
    // check printer_presets for the containing information about "Print Host upload"
    // and create physical printer from it, if any exists
    if (check_printer_presets_)
        check_printer_presets();

    auto& edited_printer_preset = preset_bundle->printers.get_edited_preset();
    PrinterTechnology printer_technology = edited_printer_preset.printer_technology();
    // ORCA: filament slots are independent of the printer's nozzle count. A printer may run fewer
    // materials than it has extruders (an unused tool) or more (several materials feeding one
    // path, e.g. an AMS behind a single nozzle), so do not grow the list to the nozzle count here.
    // Only ensure the FFF combo boxes have one slot to bind to.
    if (printer_technology == ptFFF)
        preset_bundle->update_filament_count();
	this->plater()->set_printer_technology(printer_technology);
    for (Tab *tab : tabs_list)
		if (tab->supports_printer_technology(printer_technology)) {
			if (tab->type() == Preset::TYPE_PRINTER) {
				static_cast<TabPrinter*>(tab)->update_pages();
				// Mark the plater to update print bed by tab->load_current_preset() from Plater::on_config_change().
				this->plater()->force_print_bed_update();
			}
			tab->load_current_preset();
			//BBS: add preset combox re-active logic
			if (active_preset_combox)
				tab->reactive_preset_combo_box();
		}
    // Preset loading can resize the filament list without an extruder-count change event, and the
    // slot count is no longer tied to the nozzle count, so always refresh the controls.
    if (printer_technology == ptFFF)
        this->plater()->on_filament_count_change(preset_bundle->filament_presets.size());

    // BBS: model config
    for (Tab *tab : model_tabs_list)
		if (tab->supports_printer_technology(printer_technology)) {
            tab->rebuild_page_tree();
        }
}

// Sends the due cloud deletes of the signed-in account. Runs on the preset sync thread.
void GUI_App::process_delete_presets()
{
    const auto orca = get_orca_cloud_agent(m_agent);
    if (!orca)
        return;
    send_cloud_deletes(m_cloud_delete_queue, *orca, [this](const CloudDeleteQueue::Entry& entry) {
        m_create_preset_blocked = { false, false, false, false, false, false };
        BOOST_LOG_TRIVIAL(trace) << "sync_preset: sync operation: delete success! setting id = " << entry.setting_id;
    });
}

void GUI_App::delete_preset_from_cloud(const Preset& preset)
{
    // System, bundle and project presets, and user presets never uploaded, name no cloud profile of this account.
    if (!preset.is_user() || preset.setting_id.empty())
        return;
    fs::path info_path = fs::path(preset.file);
    info_path.replace_extension("info");
    // No owner given: the delete belongs to the session's account, whose presets the UI shows.
    m_cloud_delete_queue.add(m_cloud_delete_queue.generation(), preset.setting_id, info_path.string(), {});
}

// Scan for orphaned .info files on startup
void GUI_App::scan_orphaned_info_files()
{
    // Read the session before the folder: if the account changes after this point, every add is refused,
    // so a scan that started for one account never queues deletes into another's session.
    const uint64_t generation = m_cloud_delete_queue.generation();
    std::string user_sub_folder = app_config->get("preset_folder");
    if (user_sub_folder.empty())
        user_sub_folder = DEFAULT_USER_FOLDER_NAME;
    queue_orphaned_info_files(m_cloud_delete_queue, generation, data_dir() + "/" + PRESET_USER_DIR + "/" + user_sub_folder);
}

wxString GUI_App::filter_string(wxString str)
{
    std::string result = str.utf8_string();
    std::string input = str.utf8_string();


    std::regex domainRegex(R"(([a-zA-Z0-9.-]+\.[a-zA-Z]{2,}(?:\.[a-zA-Z]{2,})?))");
    std::sregex_iterator it(input.begin(), input.end(), domainRegex);
    std::sregex_iterator end;

    while (it != end) {
        std::smatch match = *it;
        std::string domain = match.str();
        result.replace(match.position(), domain.length(), "[***]");
        ++it;
    }

    return wxString::FromUTF8(result);
}

bool GUI_App::OnExceptionInMainLoop()
{
    generic_exception_handle();
    return false;
}

#ifdef __APPLE__
// This callback is called from wxEntry()->wxApp::CallOnInit()->NSApplication run
// that is, before GUI_App::OnInit(), so we have a chance to switch GUI_App
// to a G-code viewer.
void GUI_App::OSXStoreOpenFiles(const wxArrayString &fileNames)
{
    //BBS: remove GCodeViewer as seperate APP logic
    /*size_t num_gcodes = 0;
    for (const wxString &filename : fileNames)
        if (is_gcode_file(into_u8(filename)))
            ++ num_gcodes;
    if (fileNames.size() == num_gcodes) {
        // Opening PrusaSlicer by drag & dropping a G-Code onto OrcaSlicer icon in Finder,
        // just G-codes were passed. Switch to G-code viewer mode.
        m_app_mode = EAppMode::GCodeViewer;
        unlock_lockfile(get_instance_hash_string() + ".lock", data_dir() + "/cache/");
        if(app_config != nullptr)
            delete app_config;
        app_config = nullptr;
        init_app_config();
    }*/
    wxApp::OSXStoreOpenFiles(fileNames);
}

void GUI_App::MacOpenURL(const wxString& url)
{
    if (url.empty())
        return;
    // A cold launch delivers the URL before post_init, so open it there like a command-line URL.
    if (!m_post_initialized) {
        init_params->input_files = { into_u8(url) };
        return;
    }
    start_download(into_u8(url));
}

// wxWidgets override to get an event on open files.
void GUI_App::MacOpenFiles(const wxArrayString &fileNames)
{
    bool single_instance = app_config->get("app", "single_instance") == "true";
    if (m_post_initialized && !single_instance) {
        bool has3mf = false;
        std::vector<wxString> names;
        for (auto & n : fileNames) {
            has3mf |= n.EndsWith(".3mf");
            names.push_back(n);
        }
        if (has3mf) {
            start_new_slicer(names);
            return;
        }
    }
    std::vector<std::string> files;
    std::vector<wxString>    gcode_files;
    std::vector<wxString>    non_gcode_files;
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", open files, size " << fileNames.size();
    for (const auto& filename : fileNames) {
        if (is_gcode_file(into_u8(filename)))
            gcode_files.emplace_back(filename);
        else {
            files.emplace_back(into_u8(filename));
            non_gcode_files.emplace_back(filename);
        }
    }
    //BBS: remove GCodeViewer as seperate APP logic
    /*if (m_app_mode == EAppMode::GCodeViewer) {
        // Running in G-code viewer.
        // Load the first G-code into the G-code viewer.
        // Or if no G-codes, send other files to slicer.
        if (! gcode_files.empty())
            this->plater()->load_gcode(gcode_files.front());
        if (!non_gcode_files.empty())
            start_new_slicer(non_gcode_files, true);
    } else*/
    {
        if (! files.empty()) {
            if (m_post_initialized) {
                wxArrayString input_files;
                for (size_t i = 0; i < non_gcode_files.size(); ++i) {
                    input_files.push_back(non_gcode_files[i]);
                }
                this->plater()->load_files(input_files);
            } else {
                for (size_t i = 0; i < files.size(); ++i) {
                    this->init_params->input_files.emplace_back(files[i]);
                }
            }
        } else {
            if (m_post_initialized) {
                this->plater()->load_gcode(gcode_files.front());
            } else {
                this->init_params->input_gcode = true;
                this->init_params->input_files = { into_u8(gcode_files.front()) };
            }
        }
        /*for (const wxString &filename : gcode_files)
            start_new_gcodeviewer(&filename);*/
    }
}

#endif /* __APPLE */

Sidebar& GUI_App::sidebar()
{
    return plater_->sidebar();
}

GizmoObjectManipulation *GUI_App::obj_manipul()
{
    // If this method is called before plater_ has been initialized, return nullptr (to avoid a crash)
    return (plater_ != nullptr) ? &plater_->get_view3D_canvas3D()->get_gizmos_manager().get_object_manipulation() : nullptr;
}

ObjectSettings* GUI_App::obj_settings()
{
    return sidebar().obj_settings();
}

ObjectList* GUI_App::obj_list()
{
    return sidebar().obj_list();
}

ObjectLayers* GUI_App::obj_layers()
{
    return sidebar().obj_layers();
}

Plater* GUI_App::plater()
{
    return plater_;
}

const Plater* GUI_App::plater() const
{
    return plater_;
}

ParamsPanel* GUI_App::params_panel()
{
    if (mainframe)
        return mainframe->m_param_panel;
    return nullptr;
}

ParamsDialog* GUI_App::params_dialog()
{
    if (mainframe)
        return mainframe->m_param_dialog;
    return nullptr;
}

Model& GUI_App::model()
{
    return plater_->model();
}

Downloader* GUI_App::downloader()
{
    return m_downloader.get();
}

void GUI_App::load_url(wxString url)
{
    if (mainframe)
        return mainframe->load_url(url);
}

void GUI_App::open_mall_page_dialog()
{
    std::string host_url;
    std::string model_url;
    std::string link_url;

    int result = -1;

    //model api url
    host_url = get_model_http_url(app_config->get_country_code());

    //model url

    wxString language_code = this->current_language_code().BeforeFirst('_');
    model_url = language_code.ToStdString();

    if (getAgent() && mainframe) {

        //login already
        if (getAgent()->is_user_login()) {
            std::string ticket;
            result = getAgent()->request_bind_ticket(&ticket);

            if(result == 0){
                link_url = host_url + "api/sign-in/ticket?to=" + host_url + url_encode(model_url) + "&ticket=" + ticket;
            }
        }
    }

    if (result < 0) {
       link_url = host_url + model_url;
    }

    if (link_url.find("?") != std::string::npos) {
        link_url += "&from=orcaslicer";
    } else {
        link_url += "?from=orcaslicer";
    }

    wxLaunchDefaultBrowser(link_url);
}

void GUI_App::open_publish_page_dialog()
{
    std::string host_url;
    std::string model_url;
    std::string link_url;

    int result = -1;

    //model api url
    host_url = get_model_http_url(app_config->get_country_code());

    //publish url
    wxString language_code = this->current_language_code().BeforeFirst('_');
    model_url += (language_code.ToStdString() + "/my/models/publish");

    if (getAgent() && mainframe) {

        //login already
        if (getAgent()->is_user_login()) {
            std::string ticket;
            result = getAgent()->request_bind_ticket(&ticket);

            if (result == 0) {
                link_url = host_url + "api/sign-in/ticket?to=" + host_url + url_encode(model_url) + "&ticket=" + ticket;
            }
        }
    }

    if (result < 0) {
        link_url = host_url + model_url;
    }

    wxLaunchDefaultBrowser(link_url);
}

char GUI_App::from_hex(char ch) {
    return isdigit(ch) ? ch - '0' : tolower(ch) - 'a' + 10;
}

std::string GUI_App::url_decode(std::string value) {
    return Http::url_decode(value);
}

std::string GUI_App::url_encode(std::string value) {
    return Http::url_encode(value);
}

void GUI_App::popup_ping_bind_dialog()
{
    if (m_ping_code_binding_dialog == nullptr) {
        m_ping_code_binding_dialog = new PingCodeBindDialog();
        m_ping_code_binding_dialog->ShowModal();
        remove_ping_bind_dialog();
    }
}

void GUI_App::remove_ping_bind_dialog()
{
    if (m_ping_code_binding_dialog != nullptr) {
        m_ping_code_binding_dialog->Destroy();
        delete m_mall_publish_dialog;
        m_ping_code_binding_dialog = nullptr;
    }
}


void GUI_App::remove_mall_system_dialog()
{
    if (m_mall_publish_dialog != nullptr) {
        m_mall_publish_dialog->Destroy();
        delete m_mall_publish_dialog;
    }
}

void GUI_App::run_script(wxString js)
{
    if (mainframe)
        return mainframe->RunScript(js);
}

Notebook* GUI_App::tab_panel() const
{
    if (mainframe)
        return mainframe->m_tabpanel;
    return nullptr;
}

NotificationManager * GUI_App::notification_manager()
{
    if (plater_)
        return plater_->get_notification_manager();
    return nullptr;
}

// extruders count from selected printer preset
int GUI_App::extruders_cnt() const
{
    const Preset& preset = preset_bundle->printers.get_selected_preset();
    return preset.printer_technology() == ptSLA ? 1 :
           preset.config.option<ConfigOptionFloats>("nozzle_diameter")->values.size();
}

// extruders count from edited printer preset
int GUI_App::extruders_edited_cnt() const
{
    const Preset& preset = preset_bundle->printers.get_edited_preset();
    return preset.printer_technology() == ptSLA ? 1 :
           preset.config.option<ConfigOptionFloats>("nozzle_diameter")->values.size();
}

// BBS
int GUI_App::filaments_cnt() const
{
    return preset_bundle->filament_presets.size();
}

PrintSequence GUI_App::global_print_sequence() const
{
    PrintSequence global_print_seq = PrintSequence::ByDefault;
    const auto &curr_preset_config = preset_bundle->prints.get_edited_preset().config;
    if (curr_preset_config.has("print_sequence"))
        global_print_seq = curr_preset_config.option<ConfigOptionEnum<PrintSequence>>("print_sequence")->value;
    return global_print_seq;
}

wxString GUI_App::current_language_code_safe() const
{
	// Translate the language code to a code, for which Prusa Research maintains translations.
	const std::map<wxString, wxString> mapping {
		{ "cs", 	"cs_CZ", },
		{ "sk", 	"cs_CZ", },
		{ "de", 	"de_DE", },
		{ "nl", 	"nl_NL", },
		{ "sv", 	"sv_SE", },
		{ "es", 	"es_ES", },
		{ "fr", 	"fr_FR", },
		{ "it", 	"it_IT", },
		{ "ja", 	"ja_JP", },
		{ "ko", 	"ko_KR", },
		{ "pl", 	"pl_PL", },
		{ "uk", 	"uk_UA", },
		{ "zh", 	"zh_CN", },
		{ "ru", 	"ru_RU", },
        { "tr", 	"tr_TR", },
        { "pt", 	"pt_BR", },
        { "lt", 	"lt_LT", },
        { "vi", 	"vi_VN", },
        { "th", 	"th_TH", },
	};
	wxString language_code = this->current_language_code().BeforeFirst('_');
	auto it = mapping.find(language_code);
	if (it != mapping.end())
		language_code = it->second;
	else
		language_code = "en_US";
	return language_code;
}

void GUI_App::open_web_page_localized(const std::string &http_address)
{
    open_browser_with_warning_dialog(http_address + "&lng=" + this->current_language_code_safe());
}

// If we are switching from the FFF-preset to the SLA, we should to control the printed objects if they have a part(s).
// Because of we can't to print the multi-part objects with SLA technology.
bool GUI_App::may_switch_to_SLA_preset(const wxString& caption)
{
    if (model_has_multi_part_objects(model())) {
        // BBS: remove SLA related message
        return false;
    }
    return true;
}

bool GUI_App::run_wizard(RunReason reason, StartPage start_page)
{
    wxCHECK_MSG(mainframe != nullptr, false, "Internal error: Main frame not created / null");

#ifdef __APPLE__
     if (is_adding_script_handler()) {
        BOOST_LOG_TRIVIAL(info) << "run_wizard: Script handler is being added, delaying wizard creation";
        auto timer = new wxTimer();
        timer->Bind(wxEVT_TIMER, [this, reason, start_page, timer](wxTimerEvent &) {
            timer->Stop();
            run_wizard(reason, start_page);
            delete timer;
        });
        timer->StartOnce(200);

        return true;
    }
#endif

    //if (reason == RunReason::RR_USER) {
    //    //TODO: turn off it currently, maybe need to turn on in the future
    //    if (preset_updater->config_update(app_config->orig_version(), PresetUpdater::UpdateParams::FORCED_BEFORE_WIZARD) == PresetUpdater::R_ALL_CANCELED)
    //        return false;
    //}

    //auto wizard_t = new ConfigWizard(mainframe);
    //const bool res = wizard_t->run(reason, start_page);

    std::string strFinish = wxGetApp().app_config->get("firstguide", "finish");
    long        pStyle    = wxCAPTION | wxCLOSE_BOX | wxSYSTEM_MENU;
    if (strFinish == "false" || strFinish.empty())
        pStyle = wxCAPTION | wxTAB_TRAVERSAL;

    GuideFrame wizard(this, pStyle);
    auto page = start_page == StartPage::SP_WELCOME ? GuideFrame::BBL_WELCOME :
                start_page == StartPage::SP_FILAMENTS ? GuideFrame::BBL_FILAMENT_ONLY :
                start_page == StartPage::SP_PRINTERS ? GuideFrame::BBL_MODELS_ONLY :
                GuideFrame::BBL_MODELS;
    wizard.SetStartPage(page);
    bool       res = wizard.run();

    if (res) {
        load_current_presets();
        update_publish_status();
        mainframe->refresh_plugin_tips();
        // BBS: remove SLA related message
    }

    return res;
}

void GUI_App::show_desktop_integration_dialog()
{
#ifdef __linux__
    //wxCHECK_MSG(mainframe != nullptr, false, "Internal error: Main frame not created / null");
    DesktopIntegrationDialog dialog(mainframe);
    dialog.ShowModal();
#endif //__linux__
}

#if ENABLE_THUMBNAIL_GENERATOR_DEBUG
void GUI_App::gcode_thumbnails_debug()
{
    const std::string BEGIN_MASK = "; thumbnail begin";
    const std::string END_MASK = "; thumbnail end";
    std::string gcode_line;
    bool reading_image = false;
    unsigned int width = 0;
    unsigned int height = 0;

    wxFileDialog dialog(GetTopWindow(), _L("Select a G-code file:"), "", "", "G-code files (*.gcode)|*.gcode;*.GCODE;", wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return;

    std::string in_filename = into_u8(dialog.GetPath());
    std::string out_path = boost::filesystem::path(in_filename).remove_filename().append(L"thumbnail").string();

    boost::nowide::ifstream in_file(in_filename.c_str());
    std::vector<std::string> rows;
    std::string row;
    if (in_file.good())
    {
        while (std::getline(in_file, gcode_line))
        {
            if (in_file.good())
            {
                if (boost::starts_with(gcode_line, BEGIN_MASK))
                {
                    reading_image = true;
                    gcode_line = gcode_line.substr(BEGIN_MASK.length() + 1);
                    std::string::size_type x_pos = gcode_line.find('x');
                    std::string width_str = gcode_line.substr(0, x_pos);
                    width = (unsigned int)::atoi(width_str.c_str());
                    std::string height_str = gcode_line.substr(x_pos + 1);
                    height = (unsigned int)::atoi(height_str.c_str());
                    row.clear();
                }
                else if (reading_image && boost::starts_with(gcode_line, END_MASK))
                {
                    std::string out_filename = out_path + std::to_string(width) + "x" + std::to_string(height) + ".png";
                    boost::nowide::ofstream out_file(out_filename.c_str(), std::ios::binary);
                    if (out_file.good())
                    {
                        std::string decoded;
                        decoded.resize(boost::beast::detail::base64::decoded_size(row.size()));
                        decoded.resize(boost::beast::detail::base64::decode((void*)&decoded[0], row.data(), row.size()).first);

                        out_file.write(decoded.c_str(), decoded.size());
                        out_file.close();
                    }

                    reading_image = false;
                    width = 0;
                    height = 0;
                    rows.clear();
                } else if (reading_image)
                    row += gcode_line.substr(2);
            }
        }

        in_file.close();
    }
}
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG

void GUI_App::window_pos_save(wxTopLevelWindow* window, const std::string &name)
{
    if (name.empty()) { return; }
    const auto config_key = (boost::format("window_%1%") % name).str();

    WindowMetrics metrics = WindowMetrics::from_window(window);
    app_config->set(config_key, metrics.serialize());
    app_config->save();
}

bool GUI_App::window_pos_restore(wxTopLevelWindow* window, const std::string &name, bool default_maximized)
{
    if (name.empty()) { return false; }
    const auto config_key = (boost::format("window_%1%") % name).str();

    if (! app_config->has(config_key)) {
        //window->Maximize(default_maximized);
        return false;
    }

    auto metrics = WindowMetrics::deserialize(app_config->get(config_key));
    if (! metrics) {
        window->Maximize(default_maximized);
        return true;
    }

    const wxRect& rect = metrics->get_rect();
    const bool    maximized = metrics->get_maximized();
#if defined(__WXGTK__)
    const bool on_x11 = !Slic3r::GUI::is_running_on_wayland();
    // On Wayland, SetPosition() is a no-op for top-level windows.
    if (on_x11)
#else
    constexpr bool on_x11 = false;
#endif
        window->SetPosition(rect.GetPosition());
    // The rect saved for a maximized window is the maximized one. On X11 an
    // undecorated window that resizes itself to exactly the monitor rect is turned
    // into a fullscreen window by Mutter based WMs; the other ports need the resize
    // to give Restore Down the saved normal size. #17191
    if (! on_x11 || ! maximized)
        window->SetSize(rect.GetSize());
    window->Maximize(maximized);
    return true;
}

void GUI_App::window_pos_sanitize(wxTopLevelWindow* window)
{
#if defined(__WXGTK__)
    // On X11, moving or resizing a maximized or fullscreen window is read as a
    // fullscreen request by Mutter based WMs. #17191
    if (!Slic3r::GUI::is_running_on_wayland() && (window->IsMaximized() || window->IsFullScreen()))
        return;
#endif

    /*unsigned*/int display_idx = wxDisplay::GetFromWindow(window);
    wxRect display;
    if (display_idx == wxNOT_FOUND) {
        display = wxDisplay(0u).GetClientArea();
        window->Move(display.GetTopLeft());
    } else {
        display = wxDisplay(display_idx).GetClientArea();
    }

    auto metrics = WindowMetrics::from_window(window);
    metrics.sanitize_for_display(display);
    if (window->GetScreenRect() != metrics.get_rect()) {
        window->SetSize(metrics.get_rect());
    }
}

void GUI_App::window_pos_center(wxTopLevelWindow *window)
{
    /*unsigned*/int display_idx = wxDisplay::GetFromWindow(window);
    wxRect display;
    if (display_idx == wxNOT_FOUND) {
        display = wxDisplay(0u).GetClientArea();
        window->Move(display.GetTopLeft());
    } else {
        display = wxDisplay(display_idx).GetClientArea();
    }

    auto metrics = WindowMetrics::from_window(window);
    metrics.center_for_display(display);
    if (window->GetScreenRect() != metrics.get_rect()) {
        window->SetSize(metrics.get_rect());
    }
}

bool GUI_App::config_wizard_startup()
{
    if (!m_app_conf_exists || preset_bundle->printers.only_default_printers()) {
        BOOST_LOG_TRIVIAL(info) << "run wizard...";
        run_wizard(RunReason::RR_DATA_EMPTY);
        BOOST_LOG_TRIVIAL(info) << "finished run wizard";
        return true;
    } /*else if (get_app_config()->legacy_datadir()) {
        // Looks like user has legacy pre-vendorbundle data directory,
        // explain what this is and run the wizard

        MsgDataLegacy dlg;
        dlg.ShowModal();

        run_wizard(RunReason::RR_DATA_LEGACY);
        return true;
    }*/
    return false;
}

void GUI_App::check_updates(const bool verbose)
{
	PresetUpdater::UpdateResult updater_result;
	try {
		updater_result = preset_updater->config_update(app_config->orig_version(), verbose ? PresetUpdater::UpdateParams::SHOW_TEXT_BOX : PresetUpdater::UpdateParams::SHOW_NOTIFICATION);
		if (updater_result == PresetUpdater::R_INCOMPAT_EXIT) {
			mainframe->Close();
		}
		else if (updater_result == PresetUpdater::R_INCOMPAT_CONFIGURED) {
            m_app_conf_exists = true;
		}
		else if (verbose && updater_result == PresetUpdater::R_NOOP) {
			MsgNoUpdates dlg;
			dlg.ShowModal();
		}
	}
	catch (const std::exception & ex) {
		show_error(nullptr, ex.what());
	}
}


FilamentColorCodeQuery* GUI_App::get_filament_color_code_query()
{
    if (!m_filament_color_code_query)
    {
        m_filament_color_code_query = new FilamentColorCodeQuery();
    }

    return m_filament_color_code_query;
}

bool GUI_App::open_browser_with_warning_dialog(const wxString& url, int flags/* = 0*/)
{
    return wxLaunchDefaultBrowser(url, flags);
}

// static method accepting a wxWindow object as first parameter
// void warning_catcher{
//     my($self, $message_dialog) = @_;
//     return sub{
//         my $message = shift;
//         return if $message = ~/ GLUquadricObjPtr | Attempt to free unreferenced scalar / ;
//         my @params = ($message, 'Warning', wxOK | wxICON_WARNING);
//         $message_dialog
//             ? $message_dialog->(@params)
//             : Wx::MessageDialog->new($self, @params)->ShowModal;
//     };
// }

// Do we need this function???
// void GUI_App::notify(message) {
//     auto frame = GetTopWindow();
//     // try harder to attract user attention on OS X
//     if (!frame->IsActive())
//         frame->RequestUserAttention(defined(__WXOSX__/*&Wx::wxMAC */)? wxUSER_ATTENTION_ERROR : wxUSER_ATTENTION_INFO);
//
//     // There used to be notifier using a Growl application for OSX, but Growl is dead.
//     // The notifier also supported the Linux X D - bus notifications, but that support was broken.
//     //TODO use wxNotificationMessage ?
// }


#ifdef __WXMSW__
static bool set_into_win_registry(HKEY hkeyHive, const wchar_t* pszVar, const wchar_t* pszValue)
{
    // see as reference: https://stackoverflow.com/questions/20245262/c-program-needs-an-file-association
    wchar_t szValueCurrent[1000];
    DWORD dwType;
    DWORD dwSize = sizeof(szValueCurrent);

    int iRC = ::RegGetValueW(hkeyHive, pszVar, nullptr, RRF_RT_ANY, &dwType, szValueCurrent, &dwSize);

    bool bDidntExist = iRC == ERROR_FILE_NOT_FOUND;

    if ((iRC != ERROR_SUCCESS) && !bDidntExist)
        // an error occurred
        return false;

    if (!bDidntExist) {
        if (dwType != REG_SZ)
            // invalid type
            return false;

        if (::wcscmp(szValueCurrent, pszValue) == 0)
            // value already set
            return false;
    }

    DWORD dwDisposition;
    HKEY hkey;
    iRC = ::RegCreateKeyExW(hkeyHive, pszVar, 0, 0, 0, KEY_ALL_ACCESS, nullptr, &hkey, &dwDisposition);
    bool ret = false;
    if (iRC == ERROR_SUCCESS) {
        iRC = ::RegSetValueExW(hkey, L"", 0, REG_SZ, (BYTE*)pszValue, (::wcslen(pszValue) + 1) * sizeof(wchar_t));
        if (iRC == ERROR_SUCCESS)
            ret = true;
    }

    RegCloseKey(hkey);
    return ret;
}

static bool del_win_registry(HKEY hkeyHive, const wchar_t *pszVar, const wchar_t *pszValue)
{
    wchar_t szValueCurrent[1000];
    DWORD   dwType;
    DWORD   dwSize = sizeof(szValueCurrent);

    int iRC = ::RegGetValueW(hkeyHive, pszVar, nullptr, RRF_RT_ANY, &dwType, szValueCurrent, &dwSize);

    bool bDidntExist = iRC == ERROR_FILE_NOT_FOUND;

    if ((iRC != ERROR_SUCCESS) && !bDidntExist)
        return false;

    if (!bDidntExist) {
        iRC      = ::RegDeleteKeyExW(hkeyHive, pszVar, KEY_ALL_ACCESS, 0);
        if (iRC == ERROR_SUCCESS) {
            return true;
        }
    }

    return false;
}

#endif // __WXMSW__

void GUI_App::associate_files(std::wstring extend)
{
#ifdef WIN32
    // MSIX: shell integration is declared in the package manifest; registry
    // writes from a packaged process are virtualized and invisible to the shell.
    if (is_running_in_msix())
        return;
    wchar_t app_path[MAX_PATH];
    ::GetModuleFileNameW(nullptr, app_path, sizeof(app_path));

    std::wstring prog_path = L"\"" + std::wstring(app_path) + L"\"";
    std::wstring prog_id = L" Orca.Slicer.1";
    std::wstring prog_desc = L"OrcaSlicer";
    std::wstring prog_command = prog_path + L" \"%1\"";
    std::wstring reg_base = L"Software\\Classes";
    std::wstring reg_extension = reg_base + L"\\." + extend;
    std::wstring reg_prog_id = reg_base + L"\\" + prog_id;
    std::wstring reg_prog_id_command = reg_prog_id + L"\\Shell\\Open\\Command";

    bool is_new = false;
    is_new |= set_into_win_registry(HKEY_CURRENT_USER, reg_extension.c_str(), prog_id.c_str());
    is_new |= set_into_win_registry(HKEY_CURRENT_USER, reg_prog_id.c_str(), prog_desc.c_str());
    is_new |= set_into_win_registry(HKEY_CURRENT_USER, reg_prog_id_command.c_str(), prog_command.c_str());
    if (is_new)
        // notify Windows only when any of the values gets changed
        ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif // WIN32
}

void GUI_App::disassociate_files(std::wstring extend)
{
#ifdef WIN32
    if (is_running_in_msix())
        return;
    wchar_t app_path[MAX_PATH];
    ::GetModuleFileNameW(nullptr, app_path, sizeof(app_path));

    std::wstring prog_path = L"\"" + std::wstring(app_path) + L"\"";
    std::wstring prog_id = L" Orca.Slicer.1";
    std::wstring prog_desc = L"OrcaSlicer";
    std::wstring prog_command = prog_path + L" \"%1\"";
    std::wstring reg_base = L"Software\\Classes";
    std::wstring reg_extension = reg_base + L"\\." + extend;
    std::wstring reg_prog_id = reg_base + L"\\" + prog_id;
    std::wstring reg_prog_id_command = reg_prog_id + L"\\Shell\\Open\\Command";

    bool is_new = false;
    is_new |= del_win_registry(HKEY_CURRENT_USER, reg_extension.c_str(), prog_id.c_str());

    bool is_associate_3mf  = app_config->get("associate_3mf") == "true";
    bool is_associate_stl  = app_config->get("associate_stl") == "true";
    bool is_associate_step = app_config->get("associate_step") == "true";
    if (!is_associate_3mf && !is_associate_stl && !is_associate_step)
    {
        is_new |= del_win_registry(HKEY_CURRENT_USER, reg_prog_id.c_str(), prog_desc.c_str());
        is_new |= del_win_registry(HKEY_CURRENT_USER, reg_prog_id_command.c_str(), prog_command.c_str());
    }

    if (is_new)
       ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif // WIN32
}

bool GUI_App::check_url_association(std::wstring url_prefix, std::wstring& reg_bin)
{
    reg_bin = L"";
#ifdef WIN32
    wxRegKey key_full(wxRegKey::HKCU, L"Software\\Classes\\" + url_prefix + L"\\shell\\open\\command");
    if (!key_full.Exists()) {
        return false;
    }
    wxString reg_value = key_full.QueryDefaultValue();
    reg_bin = reg_value.ToStdWstring();

    boost::filesystem::path binary_path(boost::filesystem::canonical(boost::dll::program_location()));
    wxString key_string = "\"" + from_path(binary_path) + "\" \"%1\"";
    return key_string == reg_value;
#else
    return false;
#endif // WIN32
}

void GUI_App::associate_url(std::wstring url_prefix)
{
#ifdef WIN32
    if (is_running_in_msix())
        return;
    boost::filesystem::path binary_path(boost::filesystem::canonical(boost::dll::program_location()));
    wxString wbinary = from_path(binary_path);
    BOOST_LOG_TRIVIAL(info) << "Downloader registration: Path of binary: " << wbinary.ToUTF8().data();

    wxString key_string = "\"" + wbinary + "\" \"%1\"";

    wxRegKey key_first(wxRegKey::HKCU, L"Software\\Classes\\" + url_prefix);
    wxRegKey key_full(wxRegKey::HKCU, L"Software\\Classes\\" + url_prefix + L"\\shell\\open\\command");
    if (!key_first.Exists()) {
        key_first.Create(false);
    }
    key_first.SetValue("URL Protocol", "");

    if (!key_full.Exists()) {
        key_full.Create(false);
    }
    key_full = key_string;
#elif defined(__linux__) && defined(SLIC3R_DESKTOP_INTEGRATION)
    DesktopIntegrationDialog::perform_downloader_desktop_integration(into_u8(url_prefix));
#endif // WIN32
}

void GUI_App::disassociate_url(std::wstring url_prefix)
{
#ifdef WIN32
    if (is_running_in_msix())
        return;
    wxRegKey key_full(wxRegKey::HKCU, L"Software\\Classes\\" + url_prefix + L"\\shell\\open\\command");
    if (!key_full.Exists()) {
        return;
    }
    key_full = "";
#endif // WIN32
}


void GUI_App::start_download(std::string url)
{
    if (!plater_) {
        BOOST_LOG_TRIVIAL(error) << "Could not start URL download: plater is nullptr.";
        return;
    }
    //lets always init so if the download dest folder was changed, new dest is used
    boost::filesystem::path dest_folder(app_config->get("download_path"));
    // ORCA: non-throwing probe, as in init_download_path(); ec is deliberately unread.
    boost::system::error_code ec;
    if (dest_folder.empty() || !boost::filesystem::is_directory(dest_folder, ec)) {
        std::string msg = _u8L("Could not start URL download. Destination folder is not set. Please choose destination folder in Configuration Wizard.");
        BOOST_LOG_TRIVIAL(error) << msg;
        show_error(nullptr, msg);
        return;
    }
    m_downloader->init(dest_folder);
    m_downloader->start_download(url);

}

bool is_soluble_filament(int extruder_id)
{
    auto &filament_presets = Slic3r::GUI::wxGetApp().preset_bundle->filament_presets;
    auto &filaments        = Slic3r::GUI::wxGetApp().preset_bundle->filaments;

    if (extruder_id >= filament_presets.size()) return false;

    Slic3r::Preset *filament = filaments.find_preset(filament_presets[extruder_id]);
    if (filament == nullptr) return false;

    Slic3r::ConfigOptionBools *support_option = dynamic_cast<Slic3r::ConfigOptionBools *>(filament->config.option("filament_soluble"));
    if (support_option == nullptr) return false;

    return support_option->get_at(0);
};

bool has_filaments(const std::vector<std::string>& model_filaments) {
    auto &filament_presets = Slic3r::GUI::wxGetApp().preset_bundle->filament_presets;
    if (!Slic3r::GUI::wxGetApp().plater()) return false;
    auto model_objects = Slic3r::GUI::wxGetApp().plater()->model().objects;
    const Slic3r::DynamicPrintConfig &config = wxGetApp().preset_bundle->full_config();
    Model::setExtruderParams(config, filament_presets.size());

    auto get_filament_name = [](int id) { return Model::extruderParamsMap.find(id) != Model::extruderParamsMap.end() ? Model::extruderParamsMap.at(id).materialName : "PLA"; };
    for (const ModelObject *mo : model_objects) {
        for (auto vol : mo->volumes) {
            auto ve = vol->get_extruders();
            for (auto id : ve) {
                auto name = get_filament_name(id);
                if (find(model_filaments.begin(), model_filaments.end(), name) != model_filaments.end()) return true;
            }
        }
    }
    return false;
}

bool is_support_filament(int extruder_id, bool strict_check)
{
    auto &filament_presets = Slic3r::GUI::wxGetApp().preset_bundle->filament_presets;
    auto &filaments        = Slic3r::GUI::wxGetApp().preset_bundle->filaments;

    if (extruder_id >= filament_presets.size()) return false;

    Slic3r::Preset *filament = filaments.find_preset(filament_presets[extruder_id]);
    if (filament == nullptr) return false;

    std::string filament_type = filament->config.option<ConfigOptionStrings>("filament_type")->values[0];

    Slic3r::ConfigOptionBools *support_option = dynamic_cast<Slic3r::ConfigOptionBools *>(filament->config.option("filament_is_support"));

    if(!strict_check &&(filament_type == "PETG" || filament_type == "PLA")) {
        std::vector<std::string> model_filaments;
        if (filament_type == "PETG")
            model_filaments.emplace_back("PLA");
        else {
            model_filaments = {"PETG", "TPU", "TPU-AMS"};
        }
        if (has_filaments(model_filaments)) return true;
    }
    if (support_option == nullptr) return false;
    return support_option->get_at(0);
};

Vec3d build_plate_tilt_up_direction()
{
    const DynamicPrintConfig &cfg    = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const auto               *opt_x  = cfg.option<ConfigOptionFloat>("build_plate_tilt_x");
    const auto               *opt_y  = cfg.option<ConfigOptionFloat>("build_plate_tilt_y");
    const double              tilt_x = opt_x != nullptr ? opt_x->value : 0.;
    const double              tilt_y = opt_y != nullptr ? opt_y->value : 0.;
    if (tilt_x == 0. && tilt_y == 0.)
        return Vec3d::UnitZ();
    return Vec3d(std::tan(Geometry::deg2rad(tilt_y)), std::tan(Geometry::deg2rad(tilt_x)), 1.).normalized();
}

} // GUI
} //Slic3r
