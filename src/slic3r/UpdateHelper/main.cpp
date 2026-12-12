#include <boost/filesystem/operations.hpp>
#include <ios>
#include <iterator>
#include <string>

#include <boost/filesystem.hpp>
#include <boost/nowide/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <wx/app.h>
#include <wx/chartype.h>
#include <wx/event.h>
#ifdef __WXMSW__
#include <wx/msw/app.h>
#endif
#include <wx/msgdlg.h>
#include <wx/process.h>
#include <wx/string.h>
#include <wx/utils.h>

#include "libslic3r/UpdateHandoff.hpp"
#include "slic3r/UpdateHelper/UpdateHelperFrame.hpp"

namespace fs = boost::filesystem;

namespace {

const char* kDialogTitle = "OrcaSlicer Update";

// Accepts "--handoff <path>" and "--handoff=<path>".
bool parse_handoff_path(int argc, wxChar** argv, wxString& out)
{
    for (int i = 1; i < argc; ++i) {
        const wxString arg(argv[i]);
        if (arg == "--handoff" && i + 1 < argc) {
            out = argv[++i];
            return true;
        }
        const wxString prefix("--handoff=");
        if (arg.StartsWith(prefix)) {
            out = arg.Mid(prefix.Length());
            return true;
        }
    }
    return false;
}

// Accepts "--silent", anywhere on the line.
bool has_flag(int argc, wxChar** argv, const wxString& flag)
{
    for (int i = 1; i < argc; ++i) {
        if (wxString(argv[i]) == flag)
            return true;
    }
    return false;
}

// Reads the handoff at `path`. The command-line path is authoritative, so this
// never falls back to the default file.
bool read_handoff_from_file(const std::string& path, Slic3r::UpdateHandoff& out)
{
    boost::nowide::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    const std::string json{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    return !json.empty() && Slic3r::handoff_from_json(json, out);
}

} // namespace

class UpdateHelperApp : public wxApp
{
public:
    bool OnInit() override;
    int  OnRun() override;

private:
    void release_lock();

    Slic3r::Updater::UpdateHelperFrame* m_frame = nullptr;
    bool        m_startup_failed = false;
    std::string m_lock_path;
};

wxIMPLEMENT_APP(UpdateHelperApp);

void UpdateHelperApp::release_lock()
{
    if (m_lock_path.empty())
        return;
    Slic3r::release_install_lock(m_lock_path);
    m_lock_path.clear();
}

bool UpdateHelperApp::OnInit()
{
    // Before any path is built: on Windows, std::filesystem and the narrow streams
    // would otherwise read UTF-8 paths such as a profile under C:\Users\José as ANSI.
    boost::nowide::nowide_filesystem();
    // Not wxApp::OnInit(): its command-line parser rejects --handoff and returns false.
    SetAppName("OrcaSlicerUpdater");

    // An automatic update starts the helper without a window: "--silent" fetches and
    // verifies the file while the application still runs.
    using Mode = Slic3r::Updater::UpdateHelperFrame::Mode;
    Mode mode = Mode::Interactive;
    if (has_flag(argc, argv, "--silent"))
        mode = Mode::Prefetch;
    // The silent mode never opens a window, not even for an error.
    const bool silent_run = mode != Mode::Interactive;

    wxString handoff_arg;
    // A path given on the command line wins: the cache directory may differ between the
    // app's environment and this one (HOME or XDG_CACHE_HOME changed), so the default can
    // name the wrong file. The default is only used when nothing was passed.
    const bool from_command_line = parse_handoff_path(argc, argv, handoff_arg) && !handoff_arg.empty();
    const std::string path = from_command_line ? std::string(handoff_arg.ToUTF8().data())
                                               : Slic3r::updater_handoff_path();

    Slic3r::UpdateHandoff handoff;
    if (!read_handoff_from_file(path, handoff)) {
        // A silent run has no window to show an error in.
        if (silent_run) {
            if (from_command_line)
                Slic3r::write_update_failure("The update information could not be read.");
        } else if (!from_command_line) {
            wxMessageBox("The updater was started without an update to install.", kDialogTitle,
                         wxOK | wxICON_ERROR);
        } else {
            wxMessageBox("The update information could not be read.", kDialogTitle, wxOK | wxICON_ERROR);
        }
        // The default path is keyed by install, which the unreadable file does not tell us:
        // remove the file this run was pointed at.
        if (from_command_line) {
            boost::system::error_code remove_ec;
            fs::remove(path, remove_ec);
        } else {
            Slic3r::remove_handoff();
        }
        m_startup_failed = true;
        return true;
    }

    // The application resolved the cache directory, in the OS cache. Every record
    // written from here on must land where the application reads it, so this has to
    // happen before any other file operation.
    if (handoff.cache_dir.empty())
        handoff.cache_dir = Slic3r::updater_cache_dir();
    Slic3r::set_updater_cache_dir(handoff.cache_dir);
    // Two copies of the application share one cache, and each keeps its downloads in a
    // directory keyed by its install root. The application resolved that root the same
    // way, so the artifact it prefetched is the one this run finds.
    Slic3r::set_updater_install_root(handoff.install_root);

    // Handed to the frame, which takes it only once the parent has exited: the
    // application still owns it while it is closing down. The helper releases it
    // on every exit path; a lock it never took is a no-op to release.
    m_lock_path = handoff.lock_path.empty() ? Slic3r::updater_lock_path() : handoff.lock_path;
    handoff.lock_path = m_lock_path;

    // A handoff is good for one run only: delete this run's file before anything else so a
    // stale file can never replay this update. Only this job's file is removed, so a helper
    // started for the other job still finds its own.
    {
        boost::system::error_code ec;
        fs::remove(path, ec);
    }

    if (!Slic3r::is_release_download_url(handoff.url, handoff.asset_name)) {
        release_lock();
        if (silent_run) {
            // No window and no relaunch: the next start reports this.
            Slic3r::write_update_failure("The update information is incomplete or does not point to an OrcaSlicer release.");
        } else {
            // The application is still closing. A second instance started now would exit on
            // the single-instance check, and the user would be left with none running.
            if (handoff.parent_pid > 0)
                for (int i = 0; i < 100 && wxProcess::Exists(static_cast<int>(handoff.parent_pid)); ++i)
                    wxMilliSleep(100);
            Slic3r::Updater::relaunch_app(handoff);
            wxMessageBox("The update information is incomplete or does not point to an OrcaSlicer release.", kDialogTitle,
                         wxOK | wxICON_ERROR);
        }
        m_startup_failed = true;
        return true;
    }

    // The window's own controls are native, so a dark window needs this process in dark mode as
    // well; the painted colours come from the handoff. Set before the frame is created.
#ifdef __WXMSW__
    if (Slic3r::Updater::dark_theme(handoff))
        MSWEnableDarkMode(DarkMode_Always);
#endif

    m_frame = new Slic3r::Updater::UpdateHelperFrame(handoff, mode);
    // A silent run has no window: the frame exists only to keep the main loop running.
    if (!silent_run)
        m_frame->Show();
    m_frame->start();
    return true;
}

int UpdateHelperApp::OnRun()
{
    if (m_startup_failed || !m_frame) {
        release_lock();
        return 1;
    }
    wxApp::OnRun();
    const int code = m_frame->exit_code();
    // The install lock lives until the helper is done; releasing it here covers
    // success, failure and a cancelled run alike.
    release_lock();
    return code;
}
