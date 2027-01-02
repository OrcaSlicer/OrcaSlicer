#include "GUI.hpp"
#include "GUI_Utils.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"
#include "wxExtensions.hpp"
#include "DragCanvas.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/LabeledCheckBox.hpp"
#include "Widgets/RadioBox.hpp"
#include "Widgets/RadioGroup.hpp"
#include "Widgets/SpinInput.hpp"
#include "Widgets/TextInput.hpp"
#include "libslic3r/Config.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"

#include <algorithm>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <stdlib.h>
#include "libslic3r/Utils.hpp"
#if defined(__linux__)
#include <linux/limits.h>
#endif
#include <cstdlib>
#include <libslic3r/UpdateChannel.hpp>
#include <string>
#include <functional>
#include <wx/event.h>
#include <wx/settings.h>
#include <wx/panel.h>
#include <wx/stdpaths.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <boost/optional/optional.hpp>
#include <vector>
#include <boost/none.hpp>
#include <cstddef>
#include <boost/lexical_cast/bad_lexical_cast.hpp>
#include <ostream>
#include <chrono>
#include <cstdio>
#include <wx/image.h>
#include <cstring>
#include <deque>
#include <fstream>

#if defined(__linux__) || defined(__APPLE__)
#include <limits.h>
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <cstdint>
#include <mach-o/dyld.h>
#include <sys/statvfs.h>
#endif

#ifdef _WIN32
    #include <Windows.h>
    #include "libslic3r/AppConfig.hpp"
    #include <wx/msw/registry.h>
#endif // _WIN32

#ifdef __WXGTK__
#include <gtk/gtk.h>
#include <pango/pangocairo.h>
#include <pango/pango-context.h>
#include <pango/pango-font.h>
#include <pango/pango-language.h>
#include <pango/pango-types.h>
#include <map>
#endif 

#include <wx/toplevel.h>
#include <wx/sizer.h>
#include <wx/checkbox.h>
#include <wx/dcclient.h>
#include <wx/font.h>
#include <wx/fontutil.h>
#include <wx/display.h>
#include <wx/utils.h>

namespace Slic3r {
namespace GUI {

#ifdef _WIN32
wxDEFINE_EVENT(EVT_HID_DEVICE_ATTACHED, HIDDeviceAttachedEvent);
wxDEFINE_EVENT(EVT_HID_DEVICE_DETACHED, HIDDeviceDetachedEvent);
wxDEFINE_EVENT(EVT_VOLUME_ATTACHED, VolumeAttachedEvent);
wxDEFINE_EVENT(EVT_VOLUME_DETACHED, VolumeDetachedEvent);
#endif // _WIN32

wxString format_nozzle_diameter(float diameter)
{
    if (diameter <= 0.0f) {
        return _L("Unknown");
    }

    return wxString::Format("%smm", wxString::FromDouble(diameter));
}

TimeUnits localized_time_units()
{
    return {_u8L_CONTEXT("d", "day"), _u8L_CONTEXT("h", "hour"), _u8L_CONTEXT("min", "minute"), _u8L_CONTEXT("s", "second")};
}

CopyFileResult copy_file_gui(const std::string &from, const std::string &to, std::string& error_message, const bool with_check)
{
#ifdef WIN32
    //still has exceptions
    /*wxString src = from_u8(from);
    wxString dest = from_u8(to);

    bool result = CopyFile(src.wc_str(), dest.wc_str(), false);
    if (!result) {
        DWORD errCode = GetLastError();
        error_message = "Error: " + errCode;
        return FAIL_COPY_FILE;
    }
    return SUCCESS;*/

    wxString src = from_u8(from);
    wxString dest = from_u8(to);
    BOOL result;
    char* buff = nullptr;
    HANDLE handlesrc = nullptr;
    HANDLE handledst = nullptr;
    CopyFileResult ret = SUCCESS;
    DWORD size = 0;
    DWORD dwRead = 0, dwWrite = 0;

    handlesrc = CreateFile(src.wc_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_TEMPORARY,
        0);
    if(handlesrc==INVALID_HANDLE_VALUE){
        error_message = "Error: open src file";
        ret = FAIL_COPY_FILE;
        goto __finished;
    }

    handledst=CreateFile(dest.wc_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY,
        0);
    if(handledst==INVALID_HANDLE_VALUE){
        error_message = "Error: create dest file";
        ret = FAIL_COPY_FILE;
        goto __finished;
    }

    size = GetFileSize(handlesrc,NULL);
    buff = new char[size+1];
    result = ReadFile(handlesrc, buff, size, &dwRead, NULL);
    if (!result) {
        DWORD errCode = GetLastError();
        error_message = "Error: " + std::to_string(errCode);
        ret = FAIL_COPY_FILE;
        goto __finished;
    }
    buff[size]=0;
    result = WriteFile(handledst,buff,size,&dwWrite,NULL);
    if (!result) {
        DWORD errCode = GetLastError();
        error_message = "Error: " + std::to_string(errCode);
        ret = FAIL_COPY_FILE;
        goto __finished;
    }

__finished:
    if (handlesrc)
        CloseHandle(handlesrc);
    if (handledst)
        CloseHandle(handledst);
    if (buff)
        delete[] buff;

    return ret;
#else
    return copy_file(from, to, error_message, with_check);
#endif
}


wxTopLevelWindow* find_toplevel_parent(wxWindow *window)
{
    for (; window != nullptr; window = window->GetParent()) {
        if (window->IsTopLevel()) {
            return dynamic_cast<wxTopLevelWindow*>(window);
        }
    }

    return nullptr;
}

void on_window_geometry(wxTopLevelWindow *tlw, std::function<void()> callback)
{
#ifdef _WIN32
    // On windows, the wxEVT_SHOW is not received if the window is created maximized
    // cf. https://groups.google.com/forum/#!topic/wx-users/c7ntMt6piRI
    // OTOH the geometry is available very soon, so we can call the callback right away
    callback();
#elif defined __linux__
    tlw->Bind(wxEVT_SHOW, [=](wxShowEvent &evt) {
        // On Linux, the geometry is only available after wxEVT_SHOW + CallAfter
        // cf. https://groups.google.com/forum/?pli=1#!topic/wx-users/fERSXdpVwAI
        tlw->CallAfter([=]() { callback(); });
        evt.Skip();
    });
#elif defined __APPLE__
    tlw->Bind(wxEVT_SHOW, [=](wxShowEvent &evt) {
        callback();
        evt.Skip();
    });
#endif
}

#ifdef _WIN32
template<class F> typename F::FN winapi_get_function(const wchar_t *dll, const char *fn_name) {
    static HINSTANCE dll_handle = LoadLibraryExW(dll, nullptr, 0);

    if (dll_handle == nullptr) { return nullptr; }
    return (typename F::FN)GetProcAddress(dll_handle, fn_name);
}
#endif

bool is_running_in_msix()
{
#ifdef _WIN32
    // The package identity APIs are Win8+ - resolved dynamically so the exe still loads on Win7
    // (same treatment as the DPI APIs below). Null-buffer probe: returns ERROR_INSUFFICIENT_BUFFER
    // when packaged, APPMODEL_ERROR_NO_PACKAGE when running unpackaged.
    struct GetCurrentPackageFullName_t { typedef LONG (WINAPI *FN)(UINT32 *length, PWSTR full_name); };
    static const bool packaged = []() {
        auto fn = winapi_get_function<GetCurrentPackageFullName_t>(L"Kernel32.dll", "GetCurrentPackageFullName");
        UINT32 length = 0;
        return fn != nullptr && fn(&length, nullptr) != APPMODEL_ERROR_NO_PACKAGE;
    }();
    return packaged;
#else
    return false;
#endif
}

void open_ms_store_product_page()
{
#ifdef _WIN32
    struct GetCurrentPackageFamilyName_t { typedef LONG (WINAPI *FN)(UINT32 *length, PWSTR family_name); };
    static auto fn = winapi_get_function<GetCurrentPackageFamilyName_t>(L"Kernel32.dll", "GetCurrentPackageFamilyName");
    if (fn == nullptr)
        return;
    UINT32 length = 0;
    if (fn(&length, nullptr) != ERROR_INSUFFICIENT_BUFFER)
        return;
    std::wstring family_name(length, L'\0');
    if (fn(&length, family_name.data()) != ERROR_SUCCESS)
        return;
    family_name.resize(length > 0 ? length - 1 : 0); // drop the terminating null
    wxLaunchDefaultBrowser(wxString(L"ms-windows-store://pdp/?PFN=") + family_name.c_str());
#endif
}

bool is_running_in_appimage()
{
#ifdef __linux__
    // The AppImage runtime exports APPIMAGE and APPDIR to every child, so a program started
    // from a terminal inside an AppImage inherits them. Only an executable under the mounted
    // AppDir is the AppImage itself.
    const char* appimage = std::getenv("APPIMAGE");
    const char* appdir   = std::getenv("APPDIR");
    if (appimage == nullptr || appimage[0] == '\0' || appdir == nullptr || appdir[0] == '\0')
        return false;
    char resolved[PATH_MAX];
    if (::realpath(appdir, resolved) == nullptr)
        return false;
    const std::string prefix = std::string(resolved) + "/";
    return app_exe_path().compare(0, prefix.size(), prefix) == 0;
#else
    return false;
#endif
}

namespace {

// True when the executable sits in a CMake build tree rather than in an installation.
// Updating one would replace the tree being worked on instead of a copy the user installed.
// Linux is left out: there only an AppImage or a Flatpak can update itself at all, and a
// Linux build tree already resolves to InstallFlavour::Other.
#if defined(_WIN32) || defined(__APPLE__)
bool inside_build_tree(const std::string& exe_path)
{
    boost::filesystem::path dir = boost::filesystem::path(exe_path).parent_path();
    if (dir.empty())
        return false;

    // Walk to the volume root: a macOS tree puts the bundle at
    // build/<arch>/src/<config>/OrcaSlicer.app/Contents/MacOS, so a fixed depth misses it.
    boost::system::error_code ec;
    for (;;) {
        if (boost::filesystem::exists(dir / "CMakeCache.txt", ec))
            return true;
        const boost::filesystem::path parent = dir.parent_path();
        if (parent == dir)
            return false;
        dir = parent;
    }
}
#endif

#ifdef __APPLE__
// A bundle on a read-only volume (a mounted disk image or an App Translocation copy) cannot be replaced.
bool on_read_only_volume(const std::string& path)
{
    struct statvfs fs;
    return ::statvfs(path.c_str(), &fs) == 0 && (fs.f_flag & ST_RDONLY) != 0;
}
#endif

} // namespace

std::string app_exe_path()
{
#ifdef _WIN32
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0)
            return {};
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return wxString(buffer.c_str()).ToUTF8().data();
#elif defined __APPLE__
    char     buffer[PATH_MAX];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) != 0)
        return {};
    char resolved[PATH_MAX];
    if (::realpath(buffer, resolved) != nullptr)
        return resolved;
    return buffer;
#elif defined __linux__
    char    buffer[PATH_MAX];
    ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0)
        return {};
    buffer[length] = '\0';
    char resolved[PATH_MAX];
    if (::realpath(buffer, resolved) != nullptr)
        return resolved;
    return buffer;
#else
    return {};
#endif
}

Slic3r::InstallFlavour current_install_flavour()
{
#ifdef _WIN32
    if (is_running_in_msix())
        return Slic3r::InstallFlavour::Msix;
    // A build tree is neither installer nor portable install, even though it lacks uninstall.exe.
    if (inside_build_tree(app_exe_path()))
        return Slic3r::InstallFlavour::Other;
    // The NSIS installer puts uninstall.exe beside the executable; the portable build does not.
    const std::string exe_dir = boost::filesystem::path(app_exe_path()).parent_path().string();
    if (!exe_dir.empty()) {
        const std::wstring uninstall = wxString::FromUTF8((exe_dir + "/uninstall.exe").c_str()).ToStdWstring();
        if (::GetFileAttributesW(uninstall.c_str()) != INVALID_FILE_ATTRIBUTES)
            return Slic3r::InstallFlavour::WindowsInstaller;
    }
    return Slic3r::InstallFlavour::WindowsPortable;
#elif defined __APPLE__
    if (app_exe_path().find(".app/Contents/MacOS/") != std::string::npos) {
        if (inside_build_tree(app_exe_path()) || on_read_only_volume(app_install_root()))
            return Slic3r::InstallFlavour::Other;
        return Slic3r::InstallFlavour::MacOSBundle;
    }
    return Slic3r::InstallFlavour::Other;
#elif defined __linux__
    if (is_running_in_appimage())
        return Slic3r::InstallFlavour::LinuxAppImage;
    if (is_running_in_flatpak())
        return Slic3r::InstallFlavour::Flatpak;
    return Slic3r::InstallFlavour::Other;
#else
    return Slic3r::InstallFlavour::Other;
#endif
}

std::string app_install_root()
{
    const std::string exe = app_exe_path();
#if defined __APPLE__
    const std::string suffix = ".app/Contents/MacOS/";
    const auto        bundle = exe.find(suffix);
    if (bundle != std::string::npos)
        return exe.substr(0, bundle + 4); // include the ".app" extension
#endif
    return boost::filesystem::path(exe).parent_path().string();
}

std::string update_cache_dir()
{
    // The cache holds a few hundred megabytes of download and nothing the user would miss,
    // so it belongs in the OS cache directory rather than in the data directory.
    const wxString          base = wxStandardPaths::Get().GetUserDir(wxStandardPaths::Dir_Cache);
    boost::filesystem::path dir(base.ToUTF8().data());
    dir /= "OrcaSlicer";
    dir /= "updater";
    return dir.string();
}

namespace {

// True when this unresolved value is worth warning about. printer_agent also stores ids of
// built-in agents (Orca, Bambu Lab, Qidi, ...): those are not plugin capabilities, so the resolver
// cannot map them and they need no manifest reference. Only a plugin-provided agent that is
// unavailable is reportable.
bool is_reportable_unresolved_plugin(const UnresolvedPluginCapability& item)
{
    if (item.opt_key != "printer_agent")
        return true;
    const PrinterAgentInfo* agent = NetworkAgentFactory::get_printer_agent_info(item.capability_name);
    return agent == nullptr || agent->is_plugin();
}

} // namespace

bool has_unresolved_plugin_capabilities(const ConfigBase& config)
{
    for (const UnresolvedPluginCapability& item : config.unresolved_plugin_capabilities())
        if (is_reportable_unresolved_plugin(item))
            return true;
    return false;
}

namespace {

// Appends one row per unresolved plugin-backed value. `preset_name` is empty for a single-preset
// or project warning and set when several presets are reported together. Returns true if any row
// was appended, so a batch whose entries are all built-in printer agents stays silent.
bool append_unresolved_plugin_rows(const ConfigBase& config, const wxString& preset_name, wxString& rows)
{
    const std::vector<UnresolvedPluginCapability> unresolved = config.unresolved_plugin_capabilities();
    if (unresolved.empty())
        return false;

    const ConfigDef* def      = config.def();
    bool             appended = false;
    for (const UnresolvedPluginCapability& item : unresolved) {
        if (!is_reportable_unresolved_plugin(item))
            continue;

        const ConfigOptionDef* opt_def = def != nullptr ? def->get(item.opt_key) : nullptr;
        wxString label = opt_def != nullptr && !opt_def->label.empty() ? _L(opt_def->label) : from_u8(item.opt_key);
        wxString value = from_u8(item.capability_name);
        // The message is rendered as a Label, where '&' introduces a mnemonic. Escape both the
        // translated label and the stored value.
        label.Replace("&", "&&");
        value.Replace("&", "&&");
        if (!rows.IsEmpty())
            rows += "\n";
        if (preset_name.IsEmpty()) {
            // TRN %1% is a setting's label and %2% the plugin capability name stored in that setting.
            rows += format_wxstr(_L("• %1%: %2%"), label, value);
        } else {
            wxString escaped_name = preset_name;
            escaped_name.Replace("&", "&&");
            // TRN %1% is a preset name, %2% a setting's label and %3% the plugin capability name.
            rows += format_wxstr(_L("• %1% — %2%: %3%"), escaped_name, label, value);
        }

        BOOST_LOG_TRIVIAL(warning) << "Unresolved plugin capability on save: " << item.opt_key
                                   << " = " << item.capability_name;
        appended = true;
    }
    return appended;
}

} // namespace

bool confirm_save_with_unresolved_plugins(wxWindow* parent, const ConfigBase& config, SaveSubject subject)
{
    wxString rows;
    if (!append_unresolved_plugin_rows(config, wxString(), rows))
        return true;

    // TRN %1% is the list of affected settings built above, one "label: value" per line.
    const wxString message =
        subject == SaveSubject::Preset
            ? format_wxstr(_L("The following settings refer to plugins Orca Slicer can't identify on this computer:\n\n%1%\n\n"
                              "If you save anyway, the preset won't keep the plugin references for these settings. On another computer, "
                              "Orca Slicer won't know which plugins to offer, and the settings may not work there."),
                           rows)
            : format_wxstr(_L("The following settings refer to plugins Orca Slicer can't identify on this computer:\n\n%1%\n\n"
                              "If you save anyway, the project won't keep the plugin references for these settings. On another computer, "
                              "Orca Slicer won't know which plugins to offer, and the settings may not work there."),
                           rows);

    MessageDialog dlg(parent, message, _L("Plugin Not Identified"), wxOK | wxCANCEL | wxICON_WARNING);
    dlg.SetButtonLabel(wxID_OK, _L("Save anyway"));
    dlg.SetButtonLabel(wxID_CANCEL, _L("Cancel"), true); // the safe choice gets the focus
    return dlg.ShowModal() == wxID_OK;
}

bool confirm_save_presets_with_unresolved_plugins(wxWindow* parent, const std::vector<SaveConfigToCheck>& configs)
{
    wxString rows;
    bool     any = false;
    for (const SaveConfigToCheck& entry : configs)
        if (entry.config != nullptr && append_unresolved_plugin_rows(*entry.config, entry.name, rows))
            any = true;
    if (!any)
        return true;

    // TRN %1% is the list of affected presets and settings built above, one "preset — setting: value" per line.
    const wxString message = format_wxstr(
        _L("The presets being saved refer to plugins Orca Slicer can't identify on this computer:\n\n%1%\n\n"
           "If you save anyway, the presets won't keep the plugin references for these settings. On another computer, "
           "Orca Slicer won't know which plugins to offer, and the settings may not work there."),
        rows);

    MessageDialog dlg(parent, message, _L("Plugin Not Identified"), wxOK | wxCANCEL | wxICON_WARNING);
    dlg.SetButtonLabel(wxID_OK, _L("Save anyway"));
    dlg.SetButtonLabel(wxID_CANCEL, _L("Cancel"), true); // the safe choice gets the focus
    return dlg.ShowModal() == wxID_OK;
}

// If called with nullptr, a DPI for the primary monitor is returned.
int get_dpi_for_window(const wxWindow *window)
{
#ifdef _WIN32
    enum MONITOR_DPI_TYPE_ {
        // This enum is inlined here to avoid build-time dependency
        MDT_EFFECTIVE_DPI_ = 0,
        MDT_ANGULAR_DPI_ = 1,
        MDT_RAW_DPI_ = 2,
        MDT_DEFAULT_ = MDT_EFFECTIVE_DPI_,
    };

    // Need strong types for winapi_get_function() to work
    struct GetDpiForWindow_t { typedef HRESULT (WINAPI *FN)(HWND hwnd); };
    struct GetDpiForMonitor_t { typedef HRESULT (WINAPI *FN)(HMONITOR hmonitor, MONITOR_DPI_TYPE_ dpiType, UINT *dpiX, UINT *dpiY); };

    static auto GetDpiForWindow_fn = winapi_get_function<GetDpiForWindow_t>(L"User32.dll", "GetDpiForWindow");
    static auto GetDpiForMonitor_fn = winapi_get_function<GetDpiForMonitor_t>(L"Shcore.dll", "GetDpiForMonitor");

	// Desktop Window is the window of the primary monitor.
	const HWND hwnd = (window == nullptr) ? ::GetDesktopWindow() : window->GetHandle();

    if (GetDpiForWindow_fn != nullptr) {
        // We're on Windows 10, we have per-screen DPI settings
        return GetDpiForWindow_fn(hwnd);
    } else if (GetDpiForMonitor_fn != nullptr) {
        // We're on Windows 8.1, we have per-system DPI
        // Note: MonitorFromWindow() is available on all Windows.

        const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        UINT dpiX;
        UINT dpiY;
        return GetDpiForMonitor_fn(monitor, MDT_EFFECTIVE_DPI_, &dpiX, &dpiY) == S_OK ? dpiX : DPI_DEFAULT;
    } else {
        // We're on Windows earlier than 8.1, use DC

        const HDC hdc = GetDC(hwnd);
        if (hdc == NULL) { return DPI_DEFAULT; }
        const int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
        ReleaseDC(hwnd, hdc); // GetDC's handle must be released, unlike GetWindowDC's
        return dpi;
    }
#elif defined __linux__
    // TODO
    return DPI_DEFAULT;
#elif defined __APPLE__
    // TODO
    return DPI_DEFAULT;
#else // freebsd and others
    // TODO
    return DPI_DEFAULT;
#endif
}

wxFont get_default_font_for_dpi(const wxWindow *window, int dpi)
{
#ifdef _WIN32
    // First try to load the font with the Windows 10 specific way.
    struct SystemParametersInfoForDpi_t { typedef BOOL (WINAPI *FN)(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni, UINT dpi); };
    static auto SystemParametersInfoForDpi_fn = winapi_get_function<SystemParametersInfoForDpi_t>(L"User32.dll", "SystemParametersInfoForDpi");
    if (SystemParametersInfoForDpi_fn != nullptr) {
        NONCLIENTMETRICS nm;
        memset(&nm, 0, sizeof(NONCLIENTMETRICS));
        nm.cbSize = sizeof(NONCLIENTMETRICS);
        if (SystemParametersInfoForDpi_fn(SPI_GETNONCLIENTMETRICS, sizeof(NONCLIENTMETRICS), &nm, 0, dpi))
            return wxFont(wxNativeFontInfo(nm.lfMessageFont, window));
    }
    // Then try to guesstimate the font DPI scaling on Windows 8.
    // Let's hope that the font returned by the SystemParametersInfo(), which is used by wxWidgets internally, makes sense.
    int dpi_primary = get_dpi_for_window(nullptr);
    if (dpi_primary != dpi) {
        // Rescale the font.
        return wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT).Scaled(float(dpi) / float(dpi_primary));
    }
#endif
    return wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
}

bool check_dark_mode() {
#if 0 //#ifdef _WIN32  // #ysDarkMSW - Allow it when we deside to support the sustem colors for application
    wxRegKey rk(wxRegKey::HKCU,
        "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize");
    if (rk.Exists() && rk.HasValue("AppsUseLightTheme")) {
        long value = -1;
        rk.QueryValue("AppsUseLightTheme", &value);
        return value <= 0;
    }
#endif
    return wxSystemSettings::GetAppearance().IsDark();
}


#ifdef _WIN32
void update_dark_ui(wxWindow* window)
{
#ifdef SUPPORT_DARK_MODE
    bool is_dark = wxGetApp().app_config->get("dark_color_mode") == "1";
#else
    bool is_dark = false;
#endif
    //window->SetBackgroundColour(is_dark ? wxColour(43,  43,  43)  : wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW));
    //window->SetForegroundColour(is_dark ? wxColour(250, 250, 250) : wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
}
#endif

// ORCA helper function for rescaling all child controls of dialog at once. It loops in all controls. use wisely
void rescale_controls(wxWindow* parent, const std::function<void(wxWindow*)>& custom)
{
    if (!parent) return;

    for (auto* child : parent->GetChildren()) {
        if (!child || child->IsTopLevel())
            continue; // dialogs and popups owned by a control get their own DPI event or are rescaled by their owner
        if (dynamic_cast<DialogButtons*>(child))
            continue; // rescales itself on the DPI event of its parent
        if (auto* lchk = dynamic_cast<LabeledCheckBox*>(child)) {
            lchk->Rescale();
            continue; // controls that rescale their own children
        }
        if (auto* rgrp = dynamic_cast<RadioGroup*>(child)) {
            rgrp->Rescale();
            continue;
        }
        if (auto* spn = dynamic_cast<SpinInput*>(child)) {
            spn->Rescale();
            continue;
        }
        if (auto* btn = dynamic_cast<Button*>(child))
            btn->Rescale();
        else if (auto* chk = dynamic_cast< ::CheckBox*>(child))
            chk->Rescale();
        else if (auto* txt = dynamic_cast<TextInput*>(child)) // ComboBox as well
            txt->Rescale();
        else if (auto* rbx = dynamic_cast<RadioBox*>(child))
            rbx->Rescale();
        else if (auto* sbtn = dynamic_cast<ScalableButton*>(child))
            sbtn->msw_rescale();
        else if (auto* cnv = dynamic_cast<DragCanvas*>(child))
            cnv->Rescale();
        else if (custom)
            custom(child);
        rescale_controls(child, custom);
    }
}

void update_dark_config()
{
    wxSystemAppearance app = wxSystemSettings::GetAppearance();
    GUI::wxGetApp().app_config->set("dark_color_mode", app.IsDark() ? "1" : "0");
    wxGetApp().Update_dark_mode_flag();
}


CheckboxFileDialog::ExtraPanel::ExtraPanel(wxWindow *parent)
    : wxPanel(parent, wxID_ANY)
{
    // WARN: wxMSW does some extra shenanigans to calc the extra control size.
    // It first calls the create function with a dummy empty wxDialog parent and saves its size.
    // Afterwards, the create function is called again with the real parent.
    // Additionally there's no way to pass any extra data to the create function (no closure),
    // which is why we have to this stuff here. Grrr!
    auto *dlg = dynamic_cast<CheckboxFileDialog*>(parent);
    const wxString checkbox_label(dlg != nullptr ? dlg->checkbox_label : wxString("String long enough to contain dlg->checkbox_label"));

    auto* sizer = new wxBoxSizer(wxHORIZONTAL);
    cbox = new wxCheckBox(this, wxID_ANY, checkbox_label);
    cbox->SetValue(true);
    sizer->AddSpacer(5);
    sizer->Add(this->cbox, 0, wxEXPAND | wxALL, 5);
    SetSizer(sizer);
    sizer->SetSizeHints(this);
}

wxWindow* CheckboxFileDialog::ExtraPanel::ctor(wxWindow *parent) {
    return new ExtraPanel(parent);
}

CheckboxFileDialog::CheckboxFileDialog(wxWindow *parent,
    const wxString &checkbox_label,
    bool checkbox_value,
    const wxString &message,
    const wxString &default_dir,
    const wxString &default_file,
    const wxString &wildcard,
    long style,
    const wxPoint &pos,
    const wxSize &size,
    const wxString &name
)
    : wxFileDialog(parent, message, default_dir, default_file, wildcard, style, pos, size, name)
    , checkbox_label(checkbox_label)
{
    if (checkbox_label.IsEmpty()) {
        return;
    }

    SetExtraControlCreator(ExtraPanel::ctor);
}

bool CheckboxFileDialog::get_checkbox_value() const
{
    auto *extra_panel = dynamic_cast<ExtraPanel*>(GetExtraControl());
    return extra_panel != nullptr ? extra_panel->cbox->GetValue() : false;
}


WindowMetrics WindowMetrics::from_window(wxTopLevelWindow *window)
{
    WindowMetrics res;
    res.rect = window->GetScreenRect();
    res.maximized = window->IsMaximized();
    return res;
}

boost::optional<WindowMetrics> WindowMetrics::deserialize(const std::string &str)
{
    std::vector<std::string> metrics_str;
    metrics_str.reserve(5);

    if (!unescape_strings_cstyle(str, metrics_str) || metrics_str.size() != 5) {
        return boost::none;
    }

    int metrics[5];
    try {
        for (size_t i = 0; i < 5; i++) {
            metrics[i] = boost::lexical_cast<int>(metrics_str[i]);
        }
    } catch(const boost::bad_lexical_cast &) {
        return boost::none;
    }

    if ((metrics[4] & ~1) != 0) {    // Checks if the maximized flag is 1 or 0
        metrics[4] = 0;
    }

    WindowMetrics res;
    res.rect = wxRect(metrics[0], metrics[1], metrics[2], metrics[3]);
    res.maximized = metrics[4] != 0;

    return res;
}

void WindowMetrics::sanitize_for_display(const wxRect &screen_rect)
{
    rect = rect.Intersect(screen_rect);

    // Prevent the window from going too far towards the right and/or bottom edge
    // It's hardcoded here that the threshold is 80% of the screen size
    rect.x = std::min(rect.x, screen_rect.x + 4*screen_rect.width/5);
    rect.y = std::min(rect.y, screen_rect.y + 4*screen_rect.height/5);
}

void WindowMetrics::center_for_display(const wxRect &screen_rect)
{
    rect.x = std::max(0, (screen_rect.GetWidth() - rect.GetWidth()) / 2);
    rect.y = std::max(0, (screen_rect.GetHeight() - rect.GetHeight()) / 2);
}

std::string WindowMetrics::serialize() const
{
    return (boost::format("%1%; %2%; %3%; %4%; %5%")
        % rect.x
        % rect.y
        % rect.width
        % rect.height
        % static_cast<int>(maximized)
    ).str();
}

std::ostream& operator<<(std::ostream &os, const WindowMetrics& metrics)
{
    return os << '(' << metrics.serialize() << ')';
}


TaskTimer::TaskTimer(std::string task_name):
    task_name(task_name.empty() ? "task" : task_name)
{
    start_timer = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch());
}

TaskTimer::~TaskTimer()
{
    std::chrono::milliseconds stop_timer = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch());
    auto process_duration = std::chrono::milliseconds(stop_timer - start_timer).count();
    std::string out = (boost::format("\n!!! %1% duration = %2% ms \n\n") % task_name % process_duration).str();
    printf("%s", out.c_str());
#ifdef __WXMSW__
    std::wstring stemp = std::wstring(out.begin(), out.end());
    OutputDebugString(stemp.c_str());
#endif
}

/* Image Generator */
bool load_image(const std::string &filename, wxImage &image)
{
    bool    result = true;
    if (boost::algorithm::iends_with(filename, ".png")) {
        result = image.LoadFile(wxString::FromUTF8(filename.c_str()), wxBITMAP_TYPE_PNG);
    } else if (boost::algorithm::iends_with(filename, ".bmp")) {
        result = image.LoadFile(wxString::FromUTF8(filename.c_str()), wxBITMAP_TYPE_BMP);
    } else if (boost::algorithm::iends_with(filename, ".jpg")) {
        result = image.LoadFile(wxString::FromUTF8(filename.c_str()), wxBITMAP_TYPE_JPEG);
    } else if (boost::algorithm::iends_with(filename, ".jpeg")) {
        result = image.LoadFile(wxString::FromUTF8(filename.c_str()), wxBITMAP_TYPE_JPEG);
    }
    else {
        return false;
    }
    return result;
}

bool generate_image(const std::string &filename, wxImage &image, wxSize img_size, int method)
{
    wxInitAllImageHandlers();

    bool    result = true;
    wxImage img;
    result = load_image(filename, img);
    if (!result) return result;

    image = wxImage(img_size);
    image.SetType(wxBITMAP_TYPE_PNG);
    if (!image.HasAlpha()) {
        image.InitAlpha();
    }

    //image.Clear(0);
    //unsigned char *alpha = image.GetAlpha();
    unsigned char* alpha = new unsigned char[image.GetWidth() *  image.GetHeight()];
    if (alpha) { ::memset(alpha, wxIMAGE_ALPHA_TRANSPARENT, image.GetWidth() * image.GetHeight()); }
    if (method == GERNERATE_IMAGE_RESIZE) {
        float h_factor   = img.GetHeight() / (float) image.GetHeight();
        float w_factor   = img.GetWidth() / (float) image.GetWidth();
        float factor     = std::min(h_factor, w_factor);
        int   tar_height = (int) ((float) img.GetHeight() / factor);
        int   tar_width  = (int) ((float) img.GetWidth() / factor);
        img              = img.Rescale(tar_width, tar_height);
        image.Paste(img, (image.GetWidth() - tar_width) / 2, (image.GetHeight() - tar_height) / 2);
    } else if (method == GERNERATE_IMAGE_CROP_VERTICAL) {
        float w_factor   = img.GetWidth() / (float) image.GetWidth();
        int   tar_height = (int) ((float) img.GetHeight() / w_factor);
        int   tar_width  = (int) ((float) img.GetWidth() / w_factor);
        img              = img.Rescale(tar_width, tar_height);
        image.Paste(img, (image.GetWidth() - tar_width) / 2, (image.GetHeight() - tar_height) / 2);
    } else {
        return false;
    }

    //image.ConvertAlphaToMask(image.GetMaskRed(), image.GetMaskGreen(), image.GetMaskBlue());
    return true;
}

std::deque<wxDialog*> dialogStack;

void fit_in_display(wxTopLevelWindow& window, wxSize desired_size)
{
    // Before it is shown the window has no place of its own, so its parent's display stands for it.
    wxWindow* const anchor       = window.IsShown() || !window.GetParent() ? &window : window.GetParent();
    const auto      display_size = wxDisplay(anchor).GetClientArea();
    if (desired_size.GetWidth() > display_size.GetWidth()) {
        desired_size.SetWidth(display_size.GetWidth() * 4 / 5);
    }
    if (desired_size.GetHeight() > display_size.GetHeight()) {
        desired_size.SetHeight(display_size.GetHeight() * 4 / 5);
    }

    window.SetSize(desired_size);
}

void clamp_to_work_area(wxTopLevelWindow& window)
{
    // CentreOnParent picks the display from the parent, so the clamp has to use the same one.
    wxWindow* const anchor    = window.GetParent() ? window.GetParent() : &window;
    const wxRect    work_area = wxDisplay(anchor).GetClientArea();
    const wxSize    size      = window.GetSize();
    const wxPoint   pos       = window.GetScreenPosition();

    wxPoint clamped = pos;
    // std::max runs last, so a window bigger than the work area keeps its top left corner, and its title bar, on screen.
    clamped.x = std::max(work_area.x, std::min(clamped.x, work_area.x + work_area.width - size.x));
    clamped.y = std::max(work_area.y, std::min(clamped.y, work_area.y + work_area.height - size.y));

    if (clamped != pos)
        window.Move(clamped);
}

#ifdef __WXGTK__
void RemoveButtonBorder(wxWindow* win)
{
    GtkWidget* widget = win->GetHandle();
    if (!widget) return;

#if GTK_CHECK_VERSION(3, 0, 0)
    // GTK3+: use CSS provider
    GtkCssProvider* provider = gtk_css_provider_new();

    const char* css =
        "button, button:hover, button:active, button:focus {"
        "  border: none;"
        "  outline: none;"
        "  box-shadow: none;"
        "  padding: 0px;"
        "  margin: 0px;"
        "  min-height: 0px;"
        "  min-width: 0px;"
        "  background: none;"
        "}";

#if GTK_CHECK_VERSION(4, 0, 0)
    // GTK4: no GError argument
    gtk_css_provider_load_from_data(provider, css, -1);
#else
    // GTK3: has GError argument
    gtk_css_provider_load_from_data(provider, css, -1, nullptr);
#endif

    GtkStyleContext* ctx = gtk_widget_get_style_context(widget);
    gtk_style_context_add_provider(
        ctx,
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_USER
    );
    g_object_unref(provider);

#else
    // GTK2: use rc string, no CSS
    gtk_rc_parse_string(
        "style \"no-border\" {"
        "  GtkButton::inner-border = { 0, 0, 0, 0 }"
        "  GtkWidget::focus-line-width = 0"
        "  GtkWidget::focus-padding = 0"
        "  xthickness = 0"
        "  ythickness = 0"
        "}"
        "widget \"*.GtkBitmapToggleButton\" style \"no-border\""
    );
#endif
}

void RemoveInputBorder(wxWindow* win)
{
    GtkWidget* widget = win->GetHandle();
    if (!widget) return;

#if GTK_CHECK_VERSION(3, 0, 0)
    // GTK3+: use CSS provider
    GtkCssProvider* provider = gtk_css_provider_new();

    // Target 'entry' and its inner subnodes (like text selection areas)
    const char* css =
        "entry, entry text, entry undershoot {"
        "  border: none;"
        "  outline: none;"
        "  box-shadow: none;"
        "  padding: 0px;"
        "  margin: 0px;"
        "  min-height: 0px;"
        "  min-width: 0px;"
        "  background: none;"
        "}";

#if GTK_CHECK_VERSION(4, 0, 0)
    // GTK4
    gtk_css_provider_load_from_data(provider, css, -1);
#else
    // GTK3
    gtk_css_provider_load_from_data(provider, css, -1, nullptr);
#endif

    GtkStyleContext* ctx = gtk_widget_get_style_context(widget);
    gtk_style_context_add_provider(
        ctx,
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_USER
    );
    g_object_unref(provider);

#else
    // GTK2: Target the x/y thickness of the entry widget
    gtk_rc_parse_string(
        "style \"no-padding-entry\" {"
        "  xthickness = 0"
        "  ythickness = 0"
        "  GtkEntry::inner-border = { 0, 0, 0, 0 }"
        "  GtkEntry::focus-line-width = 0"
        "}"
        "class \"GtkEntry\" style \"no-padding-entry\""
    );
#endif
}

int GetInputTextHeight(wxWindow* win)
{
    const int char_height = win->GetCharHeight();
    GtkWidget* widget = win->GetHandle();
    PangoContext* ctx = widget ? gtk_widget_get_pango_context(widget) : nullptr;
    if (!ctx)
        return char_height;

    // ORCA: GetCharHeight() only measures "H" in the primary font. Text in the UI language may fall back to taller
    // fonts (e.g. Thai tone marks), which the language metrics include. Pango shapes a sample text of the language
    // to compute them, so cache them per font, language and resolution.
    const wxFont font = win->GetFont();
    PangoFontDescription* desc = font.GetNativeFontInfo()->description;
    const std::string lang = into_u8(wxGetApp().current_language_code());
    char* desc_str = pango_font_description_to_string(desc);
    const std::string key = std::string(desc_str) + '|' + lang + '|' + std::to_string(pango_cairo_context_get_resolution(ctx));
    g_free(desc_str);

    static std::map<std::string, int> line_heights;
    auto it = line_heights.find(key);
    if (it == line_heights.end()) {
        PangoFontMetrics* metrics = pango_context_get_metrics(ctx, desc, lang.empty() ? nullptr : pango_language_from_string(lang.c_str()));
        it = line_heights.emplace(key, PANGO_PIXELS_CEIL(pango_font_metrics_get_ascent(metrics) + pango_font_metrics_get_descent(metrics))).first;
        pango_font_metrics_unref(metrics);
    }
    return std::max(char_height, it->second);
}

void SetGaugeColor(wxGauge* gauge, const wxString& barColor, const wxString& troughColor)
{
    GtkWidget* widget = gauge->GetHandle(); // native GtkWidget*
    if (!widget) return;

#if GTK_CHECK_VERSION(3, 0, 0)
    // GTK3+: use CSS provider
    GtkCssProvider* provider = gtk_css_provider_new();
    wxString css = wxString::Format(
        "progressbar trough { background-color: %s; }"
        "progressbar progress { background-color: %s; background-image: none; }",
        troughColor,
        barColor
    );

#if GTK_CHECK_VERSION(4, 0, 0)
    // GTK4
    gtk_css_provider_load_from_data(provider, css.utf8_str(), -1);
#else
    // GTK3
    gtk_css_provider_load_from_data(provider, css.utf8_str(), -1, nullptr);
#endif

    GtkStyleContext* ctx = gtk_widget_get_style_context(widget);
    gtk_style_context_add_provider(
        ctx,
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
    );

    g_object_unref(provider);

#endif
}

#endif // __WXGTK__

void FitInputTextToFont(wxTextCtrl* text_ctrl)
{
    text_ctrl->InvalidateBestSize();
    wxSize best_size = text_ctrl->GetBestSize();
#ifdef __WXGTK__
    // ORCA: wx asks GTK for the entry height, and before the style is revalidated GTK still reports the theme
    // padding, border and default font instead of the CSS from RemoveInputBorder() and Body_14.
    best_size.y = GetInputTextHeight(text_ctrl);
#endif
    text_ctrl->SetInitialSize(best_size);
}

#ifdef __linux__
// Detect if the application is running inside a debugger.
// https://stackoverflow.com/a/69842462/3289421
bool is_debugger_present() {
    std::ifstream sf("/proc/self/status");
    std::string s;
    while (sf >> s)
    {
        if (s == "TracerPid:")
        {
            int pid;
            sf >> pid;
            return pid != 0;
        }
        std::getline(sf, s);
    }

    return false;
}
#endif

}
}
