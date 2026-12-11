#include "slic3r/UpdateHelper/UpdateHelperFrame.hpp"

#include "slic3r/UpdateHelper/HttpDownloader.hpp"

#include <algorithm>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <exception>
#include <locale>
#include <string>
#include <signal.h>
#include <mutex>
#include <ios>
#include <libslic3r/UpdateHandoff.hpp>
#include <slic3r/UpdateHelper/InstallApply.hpp>

#include <boost/filesystem.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>

#include <openssl/evp.h>

#include <utility>
#include <thread>

#include <wx/app.h>
#include <wx/button.h>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/gdicmn.h>
#include <wx/image.h>
#include <wx/imagpng.h>
#include <wx/msgdlg.h>
#include <wx/settings.h>
#include <wx/utils.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

// The helper's window is English-only by design: it starts no locale or catalog of its own.
// A failure reaches the app as a translated summary, with the detail in the cache's failure file.
namespace fs = boost::filesystem;

namespace Slic3r {
namespace Updater {

bool relaunch_app(const UpdateHandoff& handoff)
{
    const std::string& exe = handoff.exe_path;
    if (exe.empty())
        return false;
    return wxExecute(wxString::FromUTF8("\"" + exe + "\""), wxEXEC_ASYNC) > 0;
}

namespace {

constexpr int      kParentPollMs = 250;
constexpr int      kParentTimeoutSeconds = 300;
constexpr int      kLockRetryMs = 250;
constexpr int      kLockTimeoutMs = 10000;
constexpr int64_t  kShaBufferSize = 64 * 1024;
// The log is appended across runs and only rotated past this size.
constexpr uintmax_t kLogRotateBytes = 512 * 1024;

std::string timestamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &now);
#else
    localtime_r(&now, &parts);
#endif
    char buffer[32] = { 0 };
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &parts);
    return buffer;
}

std::string human_bytes(int64_t bytes)
{
    static const char* units[] = { "B", "KB", "MB", "GB" };
    double value = static_cast<double>(bytes);
    int    unit = 0;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[32] = { 0 };
    std::snprintf(buffer, sizeof(buffer), unit == 0 ? "%.0f %s" : "%.1f %s", value, units[unit]);
    return buffer;
}

bool process_alive(int64_t pid)
{
    if (pid <= 0)
        return false;
#if defined(_WIN32)
    HANDLE handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!handle)
        return false;
    DWORD code = 0;
    const bool queried = ::GetExitCodeProcess(handle, &code) != 0;
    ::CloseHandle(handle);
    return queried && code == STILL_ACTIVE;
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0)
        return true;
    return errno == EPERM; // exists, just not ours to signal
#endif
}

// Holds the verified installer open without share-write or share-delete. On
// Windows nothing can then replace or rename it until the install has run it,
// which is elevated. Elsewhere the handle is not used.
class ArtifactHold
{
public:
    explicit ArtifactHold(const fs::path& path)
    {
#if defined(_WIN32)
        m_handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        (void) path;
#endif
    }
    ~ArtifactHold() { close(); }
    ArtifactHold(const ArtifactHold&) = delete;
    ArtifactHold& operator=(const ArtifactHold&) = delete;

    bool held() const
    {
#if defined(_WIN32)
        return m_handle != INVALID_HANDLE_VALUE;
#else
        return true;
#endif
    }

    void close()
    {
#if defined(_WIN32)
        if (m_handle != INVALID_HANDLE_VALUE)
            ::CloseHandle(m_handle);
        m_handle = INVALID_HANDLE_VALUE;
#endif
    }

private:
#if defined(_WIN32)
    HANDLE m_handle = INVALID_HANDLE_VALUE;
#endif
};

bool sha256_hex(const fs::path& path, std::string& hex, std::string& error)
{
    std::FILE* file = boost::nowide::fopen(path.string().c_str(), "rb");
    if (!file) {
        error = "Could not read the downloaded file.";
        return false;
    }

    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx || EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
        EVP_MD_CTX_free(ctx);
        std::fclose(file);
        error = "Could not start the checksum calculation.";
        return false;
    }

    bool          ok = true;
    unsigned char buffer[kShaBufferSize];
    size_t        read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        if (EVP_DigestUpdate(ctx, buffer, read) != 1) {
            ok = false;
            error = "Could not calculate the checksum.";
            break;
        }
    }
    if (ok && std::ferror(file)) {
        ok = false;
        error = "Could not read the downloaded file.";
    }

    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int  length = 0;
    if (ok && EVP_DigestFinal_ex(ctx, digest, &length) != 1) {
        ok = false;
        error = "Could not finish the checksum calculation.";
    }

    EVP_MD_CTX_free(ctx);
    std::fclose(file);
    if (!ok)
        return false;

    static const char* kDigits = "0123456789abcdef";
    hex.clear();
    hex.reserve(static_cast<size_t>(length) * 2);
    for (unsigned int i = 0; i < length; ++i) {
        hex.push_back(kDigits[digest[i] >> 4]);
        hex.push_back(kDigits[digest[i] & 0x0F]);
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// LogFile
// ---------------------------------------------------------------------------

LogFile::LogFile(std::string path)
    : m_path(std::move(path))
{
}

void LogFile::write(const std::string& message)
{
    if (m_path.empty())
        return;

    std::lock_guard<std::mutex> lock(m_mutex);
    const fs::path            path(m_path);
    boost::system::error_code ec;
    const fs::path            parent = path.parent_path();
    if (!parent.empty())
        fs::create_directories(parent, ec);

    // Appended across runs, so a prefetch helper starting after a failed install does not
    // wipe the trail that install's dialog points at. Rotated only once it is large.
    bool truncate = false;
    if (!m_started) {
        boost::system::error_code size_ec;
        const auto size = fs::file_size(path, size_ec);
        truncate = !size_ec && size > kLogRotateBytes;
    }
    boost::nowide::ofstream out(path.string(), (truncate ? std::ios::trunc : std::ios::app) | std::ios::binary);
    if (!out)
        return;
    m_started = true;
    out << "[" << timestamp() << "] " << message << "\n";
}

// ---------------------------------------------------------------------------
// UpdateHelperFrame
// ---------------------------------------------------------------------------

namespace {

// The helper starts no palette of its own, so a handoff that names no theme leaves the window
// following the system look.
bool system_is_dark()
{
#ifdef __WXMSW__
    // IsDark() reports the scheme of this process, which is light until MSWEnableDarkMode() is
    // called; AreAppsDark() reads the Windows setting itself and needs no opt-in.
    return wxSystemSettings::GetAppearance().AreAppsDark();
#else
    return wxSystemSettings::GetAppearance().IsDark();
#endif
}

Slic3r::GUI::SplashPalette splash_palette(bool dark)
{
    Slic3r::GUI::SplashPalette palette;
    if (dark) {
        palette.background          = wxColour("#2D2D31");
        palette.text                = wxColour("#909090");
        palette.progress_background = wxColour("#3E3E45");
        palette.progress            = wxColour("#00675B");
    } else {
        palette.background          = wxColour("#FFFFFF");
        palette.text                = wxColour("#6B6A6A");
        palette.progress_background = wxColour("#DFDFDF");
        palette.progress            = wxColour("#009688");
    }
    return palette;
}

// The line the splash shows where the version sits.
wxString version_line(const UpdateHandoff& handoff)
{
    wxString label = "OrcaSlicer";
    if (!handoff.version_label.empty())
        label += " " + wxString::FromUTF8(handoff.version_label);
    if (!handoff.channel.empty()) {
        const wxString channel = handoff.channel == "prerelease" ? "Pre-Release channel"
                                                                 : "Stable channel";
        label += " (" + channel + ")";
    }
    return label;
}

// One of the two art files the application left beside the handoff, in this theme first and
// the other one after it. Missing art only costs the logo: the window still shows the version,
// the step and the bar.
wxBitmap load_splash_logo(bool dark)
{
    static bool handler_added = false;
    if (!handler_added) {
        wxImage::AddHandler(new wxPNGHandler());
        handler_added = true;
    }

    const char* names[] = { dark ? "splash_logo_dark.png" : "splash_logo.png",
                            dark ? "splash_logo.png" : "splash_logo_dark.png" };
    for (const char* name : names) {
        const std::string path = (fs::path(Slic3r::updater_helper_dir()) / name).string();
        boost::system::error_code ec;
        if (!fs::is_regular_file(fs::path(path), ec))
            continue;
        wxImage image;
        if (image.LoadFile(wxString::FromUTF8(path), wxBITMAP_TYPE_PNG))
            return wxBitmap(image);
    }
    return wxBitmap();
}

} // namespace

bool dark_theme(const UpdateHandoff& handoff)
{
    if (handoff.theme == "dark")
        return true;
    if (handoff.theme == "light")
        return false;
    return system_is_dark();
}

UpdateHelperFrame::UpdateHelperFrame(const UpdateHandoff& handoff, Mode mode)
    : wxFrame(nullptr, wxID_ANY, "OrcaSlicer Update")
    , m_handoff(handoff)
    , m_mode(mode)
    , m_log(handoff.log_path)
    , m_status_text("Waiting for OrcaSlicer to close...")
{
    const bool dark = dark_theme(handoff);

    Slic3r::GUI::SplashArt art;
    art.logo         = load_splash_logo(dark);
    art.palette      = splash_palette(dark);
    art.version_text = version_line(handoff);
    art.action_text  = m_status_text;
    art.version_font = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    art.action_font  = art.version_font;
    art.progress_h   = FromDIP(6);
    // The Cancel button sits here while a download runs, so the status line stays above it and
    // does not move when the button appears.
    art.action_reserved_bottom = FromDIP(50);

    SetClientSize(FromDIP(wxSize(480, 480)));
    m_view = new Slic3r::GUI::SplashPanel(this, art);

    // The one control the art does not draw. It is a child of the painted panel, not of the
    // frame: Windows clips a window's own children out of its paint, but not its siblings, so a
    // button beside the panel would be painted over as the bar advances. It is shown only while
    // a download runs, because that is the only step it can stop.
    m_cancel = new wxButton(m_view, wxID_CANCEL, "Cancel", wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
    m_cancel->Hide();
    m_cancel->Bind(wxEVT_BUTTON, &UpdateHelperFrame::on_cancel, this);

    Bind(wxEVT_SIZE, &UpdateHelperFrame::on_size, this);
    Bind(wxEVT_CLOSE_WINDOW, &UpdateHelperFrame::on_close, this);
    layout_children();
    Centre();

    const char* mode_name = m_mode == Mode::Prefetch ? "prefetch" : "interactive";
    m_log.write(std::string("update helper started in ") + mode_name + " mode for version " + handoff.version +
                " on the " + handoff.channel + " channel");
}

void UpdateHelperFrame::layout_children()
{
    const wxSize area = GetClientSize();
    if (m_view != nullptr)
        m_view->SetSize(area);
    if (m_cancel != nullptr && m_view != nullptr) {
        // The button is a child of the panel, so it is placed in the panel's own coordinates.
        const wxSize button = m_cancel->GetSize();
        const wxSize inside = m_view->GetClientSize();
        m_cancel->SetPosition(wxPoint(std::max<int>(0, inside.GetWidth() - button.GetWidth() - FromDIP(16)),
                                      std::max<int>(0, inside.GetHeight() - button.GetHeight() - FromDIP(24))));
    }
}

void UpdateHelperFrame::on_size(wxSizeEvent& event)
{
    layout_children();
    event.Skip();
}

UpdateHelperFrame::~UpdateHelperFrame()
{
    m_cancel_requested = true;
    if (m_worker.joinable())
        m_worker.join();
}

void UpdateHelperFrame::start()
{
    m_worker = std::thread([this]() { run(); });
}

void UpdateHelperFrame::on_cancel(wxCommandEvent& /*event*/)
{
    if (m_worker_done)
        return;
    m_cancel_requested = true;
    if (m_cancel != nullptr)
        m_cancel->Hide();
    m_status_text = "Cancelling...";
    if (m_view != nullptr)
        m_view->SetText(m_status_text, -1);
    m_log.write("cancel requested");
}

void UpdateHelperFrame::on_close(wxCloseEvent& event)
{
    if (m_worker_done) {
        // finish() already queued the completion that ends the main loop. Destroying the
        // frame here would leave that queued work writing to freed widgets.
        event.Veto();
        return;
    }
    if (m_stage == Stage::Installing || m_stage == Stage::Launching) {
        m_status_text = "Installing the update. Please wait...";
        if (m_view != nullptr)
            m_view->SetText(m_status_text, -1);
        event.Veto();
        return;
    }
    m_cancel_requested = true;
    if (m_cancel != nullptr)
        m_cancel->Hide();
    m_status_text = "Cancelling...";
    if (m_view != nullptr)
        m_view->SetText(m_status_text, -1);
    event.Veto();
}

void UpdateHelperFrame::post(Stage stage, int percent, const std::string& message)
{
    const wxString text = wxString::FromUTF8(message);
    wxTheApp->CallAfter([this, stage, percent, text]() { show_progress(stage, percent, text); });
}

void UpdateHelperFrame::show_progress(Stage stage, int percent, const wxString& message)
{
    m_stage = stage;
    if (!message.empty())
        m_status_text = message;
    if (percent >= 0)
        m_percent = std::clamp(percent, 0, 100);

    // The art draws text and a bar only; a waiting step keeps the bar where it is.
    if (m_view != nullptr)
        m_view->SetText(m_status_text, percent < 0 ? -1 : m_percent);

    // The button is shown only while stopping is safe: a download can be stopped, and so
    // can the wait for the application to close. Verifying and installing cannot.
    if (m_cancel != nullptr) {
        const bool can_cancel =
            (stage == Stage::Downloading || stage == Stage::Idle) && !m_cancel_requested.load();
        if (m_cancel->IsShown() != can_cancel)
            m_cancel->Show(can_cancel);
        m_cancel->Enable(can_cancel);
    }
}

void UpdateHelperFrame::finish(int code, const wxString& message, bool alert)
{
    m_exit_code.store(code);
    m_worker_done.store(true);
    // The application closed itself for this update: if the update does not go
    // through, start it again rather than leave the user without one. A silent run
    // has no window to say that in, so it leaves the message for the next start.
    // After a half-replaced tree the executable may be gone, or may remain beside
    // the files that are gone: starting it would only fail in a way the user
    // cannot read, or run a broken copy. The message says to reinstall instead,
    // so a tree the installer left half-removed is never relaunched.
    boost::system::error_code exe_ec;
    const bool exe_present = !m_handoff.exe_path.empty() &&
                             fs::is_regular_file(fs::path(m_handoff.exe_path), exe_ec);
    const bool relaunch = code != 0 && m_parent_gone && !m_previous_copy_removed && !silent() && exe_present;
    wxTheApp->CallAfter([this, message, alert, relaunch, code]() {
        // The run is over, so there is nothing left to cancel.
        if (m_cancel != nullptr)
            m_cancel->Hide();
        if (relaunch) {
            // The new start settles the install records; it must not find this run's lock.
            Slic3r::release_install_lock(m_handoff.lock_path);
            if (!relaunch_app(m_handoff))
                m_log.write("could not start the application again");
        }
        if (!message.empty()) {
            m_status_text = message;
            // A finished install fills the bar; a run that stopped keeps it where it stopped.
            if (m_view != nullptr)
                m_view->SetText(m_status_text, code == 0 ? 100 : -1);
        }
        if (alert) {
            wxString text = message;
            const wxString log_path = wxString::FromUTF8(m_handoff.log_path);
            if (!log_path.empty())
                text += "\n\nLog: " + log_path;
            // A run that exits 0 has something to say, not a failure to report.
            wxMessageBox(text, "OrcaSlicer Update", wxOK | (code == 0 ? wxICON_INFORMATION : wxICON_ERROR), this);
        }
        wxTheApp->ExitMainLoop();
    });
}

UpdateHelperFrame::WaitResult UpdateHelperFrame::wait_for_parent()
{
    if (m_handoff.parent_pid <= 0)
        return WaitResult::Ready;

    post(Stage::Idle, -1, "Waiting for OrcaSlicer to close...");
    m_log.write("waiting for process " + std::to_string(m_handoff.parent_pid) + " to exit");

    // A silent run has no window and no Cancel, so it gives up after a while. The
    // interactive helper can be closed, and a save-project prompt can stay open for
    // longer than any timeout, so it waits as long as the application is alive.
    const bool timed = silent();
    const int  rounds = timed ? (kParentTimeoutSeconds * 1000) / kParentPollMs : -1;
    for (int i = 0; rounds < 0 || i < rounds; ++i) {
        if (!process_alive(m_handoff.parent_pid))
            return WaitResult::Ready;
        if (m_cancel_requested.load())
            return WaitResult::Cancelled;
        std::this_thread::sleep_for(std::chrono::milliseconds(kParentPollMs));
    }
    if (!process_alive(m_handoff.parent_pid))
        return WaitResult::Ready;
    return WaitResult::Timeout;
}

// The application holds this lock while it shuts down, so the first attempt can
// still fail after the parent process has gone: retry briefly before giving up.
UpdateHelperFrame::LockResult UpdateHelperFrame::take_install_lock(std::string& error)
{
    if (m_handoff.lock_path.empty()) {
        error = "The update does not say where the install lock is, so it was not started.";
        return LockResult::Failed;
    }

    post(Stage::Idle, -1, "Waiting for the previous update to finish...");
    m_log.write("taking the install lock at " + m_handoff.lock_path);

    const int rounds = kLockTimeoutMs / kLockRetryMs;
    for (int i = 0; i <= rounds; ++i) {
        if (Slic3r::acquire_install_lock(m_handoff.lock_path)) {
            m_log.write("install lock acquired");
            return LockResult::Acquired;
        }
        if (m_cancel_requested.load())
            return LockResult::Cancelled;
        if (i < rounds)
            std::this_thread::sleep_for(std::chrono::milliseconds(kLockRetryMs));
    }

    m_log.write("install lock still held by another process after " + std::to_string(kLockTimeoutMs) + " ms");
    error = "An update is already being installed. Close the other updater and try again.";
    return LockResult::Failed;
}

bool UpdateHelperFrame::verify_artifact(const fs::path& path, std::string& error, VerifyFailure* failure) const
{
    if (failure != nullptr)
        *failure = VerifyFailure::None;

    boost::system::error_code ec;
    const auto      size = fs::file_size(path, ec);
    if (ec) {
        error = "The downloaded file is missing.";
        if (failure != nullptr)
            *failure = VerifyFailure::Missing;
        return false;
    }
    if (m_handoff.size > 0 && static_cast<int64_t>(size) != m_handoff.size) {
        error = "The downloaded file is " + std::to_string(size) + " bytes, expected " +
                std::to_string(m_handoff.size) + ".";
        if (failure != nullptr)
            *failure = VerifyFailure::SizeMismatch;
        return false;
    }

    std::string expected = boost::algorithm::to_lower_copy(m_handoff.digest, std::locale::classic());
    const std::string prefix = "sha256:";
    if (expected.compare(0, prefix.size(), prefix) == 0)
        expected = expected.substr(prefix.size());
    else if (expected.find(':') != std::string::npos) {
        error = "Unsupported checksum \"" + m_handoff.digest + "\".";
        if (failure != nullptr)
            *failure = VerifyFailure::BadDigest;
        return false;
    }
    if (expected.empty()) {
        error = "The update does not carry a checksum.";
        if (failure != nullptr)
            *failure = VerifyFailure::BadDigest;
        return false;
    }

    std::string actual;
    if (!sha256_hex(path, actual, error)) {
        if (failure != nullptr)
            *failure = VerifyFailure::ReadError;
        return false;
    }
    if (actual != expected) {
        error = "Checksum mismatch: the file is sha256:" + actual + ".";
        if (failure != nullptr)
            *failure = VerifyFailure::DigestMismatch;
        return false;
    }
    return true;
}

namespace {

void log_dropped(const Slic3r::DownloadPrep& prep, LogFile& log)
{
    for (const std::string& path : prep.dropped)
        log.write("dropped " + path);
}

// A file that cannot be read is not known to be wrong, so it is moved out of the way
// rather than deleted: the next run fetches it again, and prepare_download_dir() sweeps
// the copy.
void move_unreadable_aside(const fs::path& artifact, LogFile& log)
{
    const fs::path aside(artifact.string() + ".unreadable");
    boost::system::error_code ec;
    fs::remove(aside, ec);
    ec.clear();
    fs::rename(artifact, aside, ec);
    if (ec)
        log.write("could not move the unreadable download aside: " + ec.message());
    else
        log.write("moved the unreadable download to " + aside.string());
}

} // namespace

// Reports a failed run. Without a window the record is the only way the user hears
// about it; the log keeps the detail.
void UpdateHelperFrame::fail(int code, const std::string& message)
{
    m_log.write(message);
    if (silent())
        Slic3r::write_update_failure(message);
    finish(code, wxString::FromUTF8(message), !silent());
}

bool UpdateHelperFrame::fetch_artifact(const fs::path& download_dir, const fs::path& part,
                                       const fs::path& artifact)
{
    const DownloadPrep prep = prepare_download_dir(download_dir.string(), m_handoff.asset_name, m_handoff.digest,
                                                   m_handoff.size);
    log_dropped(prep, m_log);

    boost::system::error_code ec;
    if (!prep.resumable && !prep.complete && fs::exists(part, ec)) {
        // The download would resume on top of bytes from another build.
        m_log.write("could not remove the partial download " + part.string());
        fail(1, "An earlier partial download could not be removed.");
        return false;
    }

    if (prep.complete) {
        // A previous run downloaded this build but did not install it: do not fetch
        // it a second time.
        m_log.write("the download of " + m_handoff.asset_name + " is already complete");
        post(Stage::Downloading, 100, "Downloading " + m_handoff.asset_name + "... done");
    } else {
        m_log.write("starting the download" + std::string(prep.resumable ? " (resuming)" : ""));
        post(Stage::Downloading, 0, "Downloading " + m_handoff.asset_name + "...");
        m_log.write("downloading " + m_handoff.url + " to " + part.string());

        HttpDownloader downloader;
        const DownloadResult result = downloader.download(
            m_handoff.url, part.string(),
            [this](int64_t done, int64_t total) {
                const int percent = total > 0 ? static_cast<int>(done * 100 / total) : -1;
                std::string message = "Downloading " + m_handoff.asset_name + "... " + human_bytes(done);
                if (total > 0)
                    message += " of " + human_bytes(total);
                post(Stage::Downloading, percent, message);
            },
            m_cancel_requested, m_handoff.size);

        if (result.cancelled) {
            m_log.write("download cancelled at " + std::to_string(result.done) + " bytes");
            finish(2, "Update cancelled.", false);
            return false;
        }
        if (!result.ok) {
            m_log.write("download failed: " + result.error);
            fail(1, "The download failed: " + result.error);
            return false;
        }
        m_log.write("downloaded " + std::to_string(result.done) + " bytes");
    }

    // The installer runs through the shell, which picks its handler by extension,
    // so the verified file needs the asset's name rather than ".part". A file that
    // prepare_download_dir() found already renamed is used as it is.
    boost::system::error_code rename_ec;
    boost::system::error_code size_ec;
    const auto artifact_size = fs::file_size(artifact, size_ec);
    const bool artifact_in_place = !size_ec && m_handoff.size > 0 &&
                                   static_cast<int64_t>(artifact_size) == m_handoff.size;
    if (artifact_in_place) {
        // A leftover .part of the same build can sit beside a complete artifact. Renaming it
        // over the artifact would replace a verified download with fewer bytes, so keep the
        // artifact and drop the partial.
        if (fs::remove(part, rename_ec))
            m_log.write("dropped the leftover partial download " + part.string());
    } else if (fs::exists(part, rename_ec)) {
        fs::rename(part, artifact, rename_ec);
        if (rename_ec) {
            m_log.write("could not rename " + part.string() + ": " + rename_ec.message());
            fail(1, "The downloaded file could not be prepared.");
            return false;
        }
    }
    if (!fs::is_regular_file(artifact, rename_ec)) {
        m_log.write("the artifact is missing at " + artifact.string());
        fail(1, "The downloaded file is missing.");
        return false;
    }
    return true;
}

bool UpdateHelperFrame::check_artifact(const fs::path& artifact)
{
    // Recorded before verifying, so verification can tell a file that is not there at all
    // from one that vanished while it was being read.
    boost::system::error_code ec;
    const bool                existed = fs::is_regular_file(artifact, ec);

    m_log.write("verifying " + artifact.string());
    std::string   error;
    VerifyFailure failure = VerifyFailure::None;
    if (verify_artifact(artifact, error, &failure))
        return true;

    m_log.write("verification failed: " + error);
    const bool content_failure = failure == VerifyFailure::SizeMismatch || failure == VerifyFailure::DigestMismatch;
    if (content_failure) {
        // The bytes are wrong, so this file can never verify: drop it for the next run.
        discard_download(updater_download_dir(), m_handoff.asset_name);
        m_log.write("dropped the rejected download " + artifact.string());
    } else if (failure == VerifyFailure::ReadError) {
        // Unreadable says nothing about the bytes, so it is moved aside instead of dropped:
        // the next run fetches it again rather than tripping over the same file for ever.
        move_unreadable_aside(artifact, m_log);
    } else if (failure == VerifyFailure::Missing && existed) {
        m_log.write("the artifact disappeared while it was being verified");
    }

    fail(1, error);
    return false;
}

void UpdateHelperFrame::run()
{
    try {
        // The cache directory came from the handoff, so every path below lands where the
        // application expects it.
        const fs::path      download_dir(updater_download_dir());
        const DownloadPaths paths = download_paths(download_dir.string(), m_handoff.asset_name);
        const fs::path      part(paths.part);
        const fs::path      artifact(paths.artifact);

        // Prefetch downloads and verifies the artifact, then records the verification the
        // application reads. The install itself waits for the user to accept it.
        if (m_mode == Mode::Prefetch) {
            // Held while writing, so a skip can tell a live download from a leftover file.
            const std::string download_lock = Slic3r::updater_download_lock_path();
            if (!Slic3r::acquire_install_lock(download_lock)) {
                m_log.write("another download of this install is running");
                finish(0, "", false);
                return;
            }
            if (fetch_artifact(download_dir, part, artifact) && check_artifact(artifact)) {
                // The marker is what the application reads as "ready": a run that cannot
                // record it has to report a failure, or the user is told nothing at all.
                if (!Slic3r::mark_download_verified(download_dir.string(), m_handoff.asset_name, m_handoff.digest)) {
                    fail(1, "The downloaded file could not be recorded.");
                    return;
                }
                // A failure left by an earlier run no longer applies: the download this
                // start needed is in place.
                Slic3r::remove_update_failure();
                m_log.write("prefetch done, the install waits for the user");
                Slic3r::release_install_lock(download_lock);
                finish(0, "", false);
            }
            return;
        }

        const WaitResult waited = wait_for_parent();
        if (waited == WaitResult::Cancelled) {
            // The application closed itself for this update. If it has already gone by the
            // time the user cancels, it has to come back: leaving them with no application
            // is worse than the cancelled update.
            if (!process_alive(m_handoff.parent_pid))
                m_parent_gone = true;
            m_log.write("cancelled while waiting for the parent process");
            finish(2, "Update cancelled.", false);
            return;
        }
        if (waited == WaitResult::Timeout) {
            m_log.write("giving up: the parent process is still running");
            fail(1, "OrcaSlicer is still running.");
            return;
        }
        m_parent_gone = true;
        m_log.write("parent process is gone");

        // The lock is taken here, not at startup: the application still owned it
        // while it was closing, so acquiring it earlier always failed.
        std::string lock_error;
        const LockResult locked = take_install_lock(lock_error);
        if (locked == LockResult::Cancelled) {
            m_log.write("cancelled while waiting for the install lock");
            finish(2, "Update cancelled.", false);
            return;
        }
        if (locked == LockResult::Failed) {
            m_log.write("could not take the install lock: " + lock_error);
            fail(1, lock_error);
            return;
        }

        // A manual update downloads here. The application held the download lock until it
        // exited, and a prefetch helper that was already writing may hold it now: two writers
        // on one .part would never match the digest, so refuse rather than race it.
        const std::string download_lock = Slic3r::updater_download_lock_path();
        if (!Slic3r::acquire_install_lock(download_lock)) {
            m_log.write("another download of this install is still running");
            fail(1, "The update is still downloading. Try again in a moment.");
            return;
        }
        const bool fetched = fetch_artifact(download_dir, part, artifact);
        Slic3r::release_install_lock(download_lock);
        if (!fetched)
            return;

        // Held from here until the install returns: what is verified is what runs.
        ArtifactHold hold(artifact);
        if (!hold.held()) {
            m_log.write("could not hold " + artifact.string() + " open");
            fail(1, "The downloaded file could not be secured.");
            return;
        }

        post(Stage::Verifying, 100, "Verifying the download...");
        m_log.write("verifying " + artifact.string());
        std::string   verify_error;
        VerifyFailure verify_failure = VerifyFailure::None;
        if (!verify_artifact(artifact, verify_error, &verify_failure)) {
            m_log.write("verification failed: " + verify_error);
            hold.close();
            // Closed before the delete: Windows cannot remove a file this process holds open.
            if (verify_failure == VerifyFailure::SizeMismatch || verify_failure == VerifyFailure::DigestMismatch) {
                // Only wrong bytes are dropped. A read error says nothing about the file.
                discard_download(download_dir.string(), m_handoff.asset_name);
                m_log.write("dropped the rejected download " + artifact.string());
            } else if (verify_failure == VerifyFailure::ReadError) {
                move_unreadable_aside(artifact, m_log);
            }
            fail(1, "The downloaded file is damaged.");
            return;
        }
        m_log.write("checksum and size match");

        ProgressSink sink;
        sink.report = [this](Stage stage, int percent, const std::string& message) {
            if (stage == Stage::Failed) {
                // The install stopped without failing: the Windows installer outlived its
                // timeout and is still writing the tree, or the new build is in place but
                // could not be started. The run ends 0 with the message to the user instead
                // of reporting a failed update.
                m_install_notice = message;
                m_log.write("install incomplete: " + message);
                post(stage, percent, message);
                return;
            }
            m_log.write(std::string(stage_key(stage)) + " " + std::to_string(percent) + "% " + message);
            post(stage, percent, message);
        };
        sink.cancelled = [this]() { return m_cancel_requested.load(); };
        // The installer has run by the time this is called: drop the handle on the file and
        // the install lock, so the new build's cleanup can delete the download and settle
        // the records.
        sink.release_lock = [this, &hold] {
            hold.close();
            Slic3r::release_install_lock(m_handoff.lock_path);
        };
        sink.previous_copy_removed = [this]() { m_previous_copy_removed = true; };

        std::string install_error;
        if (!apply_update(m_handoff, artifact.string(), sink, install_error)) {
            if (!m_install_notice.empty()) {
                m_log.write("leaving the update in place to report: " + m_install_notice);
                finish(0, wxString::FromUTF8(m_install_notice), !silent());
                return;
            }
            // A cancel that reached the installers before they changed anything is not a
            // failure; they say so in `install_error`. Any other failure is reported even
            // when Cancel was pressed after the download: the tree may be half written, and
            // "Update cancelled." with no dialog would tell the user nothing went wrong.
            if (install_error == "cancelled") {
                m_log.write("install cancelled before it started");
                finish(2, "Update cancelled.", false);
                return;
            }
            m_log.write("install failed: " + install_error);
            fail(1, "The update could not be installed: " + install_error);
            return;
        }

        // An install can end by handing the tree to another process. It returns
        // true with the note in `install_error`: nothing was started here, so it
        // must not be reported as installed and starting.
        if (!install_error.empty()) {
            m_log.write(install_error);
            finish(0, wxString::FromUTF8(install_error), !silent());
            return;
        }

        m_log.write("update installed, helper done");
        // A failure left by an earlier silent run no longer applies.
        Slic3r::remove_update_failure();
        finish(0, "Update installed. OrcaSlicer is starting...", false);
    } catch (const std::exception& ex) {
        m_log.write(std::string("unexpected error: ") + ex.what());
        fail(1, "The update helper stopped unexpectedly.");
    } catch (...) {
        m_log.write("unexpected error");
        fail(1, "The update helper stopped unexpectedly.");
    }
}

} // namespace Updater
} // namespace Slic3r
