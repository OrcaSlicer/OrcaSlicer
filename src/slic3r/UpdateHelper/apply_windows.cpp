#include "slic3r/UpdateHelper/InstallPlatform.hpp"
#include "slic3r/UpdateHelper/InstallDecision.hpp"
#include <libslic3r/UpdateHandoff.hpp>
#include <slic3r/UpdateHelper/InstallApply.hpp>

#if defined(_WIN32)

    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <sddl.h>
    #include <shellapi.h>
    #include <softpub.h>
    #include <wincrypt.h>
    #include <wintrust.h>
    #include <tlhelp32.h>

    #if defined(_MSC_VER)
        #pragma comment(lib, "crypt32.lib")
        #pragma comment(lib, "wintrust.lib")
    #endif

    #include <wchar.h>

    #include <chrono>
    #include <cstdio>
    #include <cwchar>
    #include <string>
    #include <thread>
    #include <vector>

    #include <boost/filesystem.hpp>
    #include <boost/log/trivial.hpp>
    #include <boost/nowide/convert.hpp>

#endif

namespace Slic3r {
namespace Updater {

#if defined(_WIN32)

namespace {

namespace fs = boost::filesystem;

// Handoff paths travel as UTF-8; boost::filesystem on Windows takes UTF-16.
fs::path to_path(const std::string& utf8)
{
    return fs::path(boost::nowide::widen(utf8));
}

// The display name of the certificate that signed the embedded PKCS#7 message.
// Empty when the message or the certificate cannot be read.
std::wstring signer_display_name(HCERTSTORE store, HCRYPTMSG message)
{
    DWORD signer_size = 0;
    if (!::CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signer_size) || signer_size == 0)
        return std::wstring();

    std::vector<BYTE> buffer(signer_size);
    if (!::CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, buffer.data(), &signer_size))
        return std::wstring();
    const auto* signer = reinterpret_cast<const CMSG_SIGNER_INFO*>(buffer.data());

    // CERT_FIND_SUBJECT_CERT keys on the issuer and serial number of the signer.
    CERT_INFO cert_info;
    ::ZeroMemory(&cert_info, sizeof(cert_info));
    cert_info.Issuer       = signer->Issuer;
    cert_info.SerialNumber = signer->SerialNumber;

    PCCERT_CONTEXT cert = ::CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                                                       CERT_FIND_SUBJECT_CERT, &cert_info, nullptr);
    if (cert == nullptr)
        return std::wstring();

    const DWORD size = ::CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, nullptr, 0);
    std::wstring name;
    if (size > 1) {
        name.resize(static_cast<size_t>(size) - 1);
        if (::CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name.data(), size) == 0)
            name.clear();
    }
    ::CertFreeCertificateContext(cert);
    return name;
}

// Checks that the downloaded installer carries a valid Authenticode signature
// by the pinned publisher. An empty ORCA_UPDATER_PUBLISHER accepts any trusted
// signer with a warning, which is what a local build wants.
bool verify_signature(const std::string& artifact_path, std::string& error)
{
    const std::wstring file = boost::nowide::widen(artifact_path);
    if (file.empty()) {
        error = "The installer path is not valid.";
        return false;
    }

    WINTRUST_FILE_INFO file_info;
    ::ZeroMemory(&file_info, sizeof(file_info));
    file_info.cbStruct      = sizeof(file_info);
    file_info.pcwszFilePath = file.c_str();

    WINTRUST_DATA trust_data;
    ::ZeroMemory(&trust_data, sizeof(trust_data));
    trust_data.cbStruct            = sizeof(trust_data);
    trust_data.dwUIChoice          = WTD_UI_NONE;
    trust_data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    trust_data.dwUnionChoice       = WTD_CHOICE_FILE;
    trust_data.pFile               = &file_info;
    trust_data.dwStateAction       = WTD_STATEACTION_VERIFY;

    GUID       action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = ::WinVerifyTrust(nullptr, &action, &trust_data);

    trust_data.dwStateAction = WTD_STATEACTION_CLOSE;
    ::WinVerifyTrust(nullptr, &action, &trust_data);

    // A revocation server that cannot be reached is not a bad installer; the
    // signature and chain were already verified above.
    const bool revocation_unreachable = status == CRYPT_E_REVOCATION_OFFLINE || status == CERT_E_REVOCATION_FAILURE;
    if (status != ERROR_SUCCESS && !revocation_unreachable) {
        char buffer[16] = { 0 };
        std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(status));
        error = std::string("The installer's digital signature could not be verified (status ") + buffer +
                "), so it was not run.";
        return false;
    }

    // WinVerifyTrust accepts any trusted signer, so the signer identity is read
    // from the embedded PKCS#7 message and compared with the pinned publisher.
    const std::wstring expected = boost::nowide::widen(ORCA_UPDATER_PUBLISHER);
    if (expected.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "The update publisher is not pinned in this build; any trusted signer is accepted.";
        return true;
    }

    HCERTSTORE   store    = nullptr;
    HCRYPTMSG    message  = nullptr;
    DWORD        encoding = 0;
    DWORD        content  = 0;
    DWORD        format   = 0;
    std::wstring actual;
    if (::CryptQueryObject(CERT_QUERY_OBJECT_FILE, file.c_str(), CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                           CERT_QUERY_FORMAT_FLAG_BINARY, 0, &encoding, &content, &format, &store, &message, nullptr))
        actual = signer_display_name(store, message);
    if (message != nullptr)
        ::CryptMsgClose(message);
    if (store != nullptr)
        ::CertCloseStore(store, 0);

    if (actual.empty()) {
        error = "The installer's signature could not be read, so it was not run.";
        return false;
    }
    if (_wcsicmp(actual.c_str(), expected.c_str()) != 0) {
        error = "The update is signed by \"" + boost::nowide::narrow(actual) + "\", not by " + ORCA_UPDATER_PUBLISHER +
                ", so it was not run.";
        return false;
    }
    return true;
}

// True when this user can write inside the install root. A tree the installer
// granted this user access to is writable; a protected tree is not. The probe
// file goes away with its handle.
bool install_root_writable(const std::wstring& root)
{
    std::wstring probe = root;
    if (!probe.empty() && probe.back() != L'\\')
        probe += L'\\';
    probe += L".orca-write-test-" + std::to_wstring(static_cast<unsigned long>(::GetCurrentProcessId()));

    const HANDLE file = ::CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    ::CloseHandle(file);
    return true;
}

// The helper's own directory. It is never the install tree: the installer
// moves $INSTDIR's children aside and back while this process runs.
std::wstring current_directory()
{
    const DWORD size = ::GetCurrentDirectoryW(0, nullptr);
    if (size == 0)
        return std::wstring();

    std::wstring directory(size, L'\0');
    const DWORD  written = ::GetCurrentDirectoryW(size, directory.data());
    if (written == 0 || written >= size)
        return std::wstring();
    directory.resize(written);
    return directory;
}

// The SID of the account this process runs as, as "S-1-5-...". The helper runs
// unelevated as the user, so this names the account the installer must give
// write access to, and not the administrator it may elevate to.
std::wstring current_user_sid()
{
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
        return std::wstring();

    DWORD needed = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    std::vector<BYTE> buffer(needed);
    const BOOL        read = needed != 0 && ::GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed);
    ::CloseHandle(token);
    if (!read)
        return std::wstring();

    LPWSTR text = nullptr;
    if (!::ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text))
        return std::wstring();
    std::wstring sid(text);
    ::LocalFree(text);
    return sid;
}

enum class InstallerResult { Done, Failed, StillRunning, HandedOff };

// Waits for the installer to exit, and takes ownership of its handle. A timeout and a
// handoff to an elevated copy are not failures: in both the tree is being written by
// something other than this process.
InstallerResult wait_for_installer(HANDLE process, std::string& error)
{
    const DWORD waited = ::WaitForSingleObject(process, 30u * 60u * 1000u);
    if (waited == WAIT_TIMEOUT) {
        ::CloseHandle(process);
        BOOST_LOG_TRIVIAL(warning) << "The installer is still running after its timeout; leaving it to finish.";
        return InstallerResult::StillRunning;
    }

    DWORD      exit_code = 1;
    const BOOL got_exit  = ::GetExitCodeProcess(process, &exit_code);
    ::CloseHandle(process);

    if (waited != WAIT_OBJECT_0) {
        error = "The installer could not be followed to its end.";
        return InstallerResult::Failed;
    }
    if (!got_exit || exit_code != 0) {
        if (got_exit && exit_code == 4) {
            // The installer re-launched itself through the UAC prompt and left. The
            // elevated copy finishes the install; this process has no result yet.
            return InstallerResult::HandedOff;
        }
        if (got_exit && exit_code == 5) {
            // The swap completed and only the old tree could not be deleted: a file
            // in it is still held open. The new build is in place, so this is a
            // finished install; the next update clears what was left.
            BOOST_LOG_TRIVIAL(warning) << "The previous files could not be removed; the next update clears them.";
            return InstallerResult::Done;
        }
        if (got_exit && exit_code == 2) {
            // The installer's own code for "nothing was written": the tree was in use, the
            // stage could not be created, or a leftover of a crashed run could not be
            // cleared. Its silent message never reaches the user.
            error = "The installer made no changes: another OrcaSlicer window kept the folder in use, "
                    "or the new files could not be written.";
        } else {
            error = "The installer reported a failure (exit code " +
                    std::to_string(static_cast<long long>(got_exit ? exit_code : 1)) + ").";
        }
        return InstallerResult::Failed;
    }
    return InstallerResult::Done;
}

InstallerResult run_installer(const std::string& artifact_path, const std::string& install_root, std::string& error)
{
    // Never hand an unverified executable to the administrator prompt.
    if (!verify_signature(artifact_path, error))
        return InstallerResult::Failed;

    // /S silent, /D= the install directory. NSIS requires /D= to be last and
    // unquoted, and it must not have a trailing backslash. --tree-named marks
    // the tree as one the caller chose: NSIS strips /D= from its own command
    // line, so without the marker a named tree reads as its own default.
    std::string root = install_root;
    while (root.size() > 3 && (root.back() == '\\' || root.back() == '/'))
        root.pop_back();

    const std::wstring parameters        = L"/S --tree-named /D=" + boost::nowide::widen(root);

    const std::wstring file              = boost::nowide::widen(artifact_path);
    const std::wstring directory         = boost::nowide::widen(root);
    const std::wstring working_directory = current_directory();
    const bool         tree_writable     = install_root_writable(directory);

    // Whether this user can write the tree decides the prompt. An install it
    // can do writes only inside the tree, never to the machine hive; one it
    // cannot needs the token before it can move a single file. The record in
    // the hive does not enter into it any more.
    if (!install_needs_elevation(tree_writable)) {
        STARTUPINFOW startup;
        ::ZeroMemory(&startup, sizeof(startup));
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process;
        ::ZeroMemory(&process, sizeof(process));

        std::wstring command = L'"' + file + L"\" " + parameters;
        // The installer replaces the tree in place, so the tree must not be the
        // working directory: the helper's own folder is used instead.
        if (!::CreateProcessW(file.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                              working_directory.empty() ? nullptr : working_directory.c_str(), &startup, &process)) {
            const DWORD last = ::GetLastError();
            error = "The installer could not be started (error " + std::to_string(static_cast<long long>(last)) + ").";
            return InstallerResult::Failed;
        }
        ::CloseHandle(process.hThread);
        return wait_for_installer(process.hProcess, error);
    }

    SHELLEXECUTEINFOW info;
    ::ZeroMemory(&info, sizeof(info));
    info.cbSize = sizeof(info);
    info.fMask  = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"runas";
    info.lpFile = file.c_str();
    // The installer grants write access to the account named here, not to the
    // administrator it is running as: an administrator may elevate on someone
    // else's behalf, and the account that runs OrcaSlicer is this one. It goes
    // before /D=, which NSIS requires to be last.
    const std::wstring sid      = current_user_sid();
    const std::wstring elevated = sid.empty() ? parameters : L"/S --grant-sid=" + sid + L" --tree-named /D=" + directory;
    info.lpParameters = elevated.c_str();
    // Same working directory as the unelevated branch, for the same reason.
    info.lpDirectory = working_directory.empty() ? nullptr : working_directory.c_str();
    info.nShow       = SW_SHOWNORMAL;

    if (!::ShellExecuteExW(&info)) {
        const DWORD last = ::GetLastError();
        if (last == ERROR_CANCELLED)
            error = "The update was cancelled at the administrator prompt.";
        else
            error = "The installer could not be started (error " + std::to_string(static_cast<long long>(last)) + ").";
        return InstallerResult::Failed;
    }
    if (info.hProcess == nullptr) {
        error = "The installer started but could not be followed, so the update is unconfirmed.";
        return InstallerResult::Failed;
    }

    return wait_for_installer(info.hProcess, error);
}

// True when a process other than this one runs an image under install_root.
// Such a process keeps files locked, and the silent NSIS installer would
// uninstall first and then fail halfway.
bool other_instance_running(const std::string& install_root)
{
    std::wstring prefix = boost::nowide::widen(install_root);
    for (wchar_t& ch : prefix)
        if (ch == L'/')
            ch = L'\\';
    while (!prefix.empty() && prefix.back() == L'\\')
        prefix.pop_back();
    if (prefix.empty())
        return false;
    prefix += L'\\';

    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;

    const DWORD self = ::GetCurrentProcessId();
    bool        found = false;
    PROCESSENTRY32W entry;
    entry.dwSize = sizeof(entry);
    for (BOOL more = ::Process32FirstW(snapshot, &entry); more && !found; more = ::Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == self)
            continue;
        const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (process == nullptr)
            continue;
        std::wstring image(32768, L'\0');
        DWORD        size = static_cast<DWORD>(image.size());
        if (::QueryFullProcessImageNameW(process, 0, image.data(), &size)) {
            image.resize(size);
            found = image.size() >= prefix.size() && _wcsnicmp(image.c_str(), prefix.c_str(), prefix.size()) == 0;
        }
        ::CloseHandle(process);
    }
    ::CloseHandle(snapshot);
    return found;
}

} // namespace

bool apply_windows_install(const UpdateHandoff& handoff, const std::string& artifact_path, ProgressSink& sink, std::string& error, bool launch)
{
    if (sink.cancelled && sink.cancelled()) {
        error = "cancelled";
        return false;
    }

    const std::string label = handoff.version_label.empty() ? std::string("the new version") : handoff.version_label;
    sink.say(Stage::Installing, 0, "Installing " + label);

    const std::string install_root = handoff.install_root;
    if (install_root.empty()) {
        error = "The installation folder is not known, so the update cannot be installed.";
        return false;
    }

    boost::system::error_code ec;
    if (!fs::is_directory(to_path(install_root), ec)) {
        error = "The installed application was not found at " + install_root + ".";
        return false;
    }
    if (!fs::is_regular_file(to_path(artifact_path), ec)) {
        error = "The downloaded file is missing, so the update cannot be installed.";
        return false;
    }

    if (other_instance_running(install_root)) {
        sink.say(Stage::Installing, 0, "Waiting for other OrcaSlicer windows to close");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (other_instance_running(install_root)) {
            if (sink.cancelled && sink.cancelled()) {
                error = "cancelled";
                return false;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                error = "Another OrcaSlicer window is still open. Close all OrcaSlicer windows, then try the update again.";
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }

    // No backup folder here on purpose: the installer stages inside the tree
    // and moves the old children aside itself, so a copy made here would only
    // be deleted with them. The pending record still marks the install as in
    // flight.
    PendingInstall pending;
    pending.target  = install_root;
    pending.digest  = handoff.digest;
    pending.channel = handoff.channel;
    pending.version = handoff.version;
    if (!write_pending_install(pending)) {
        error = "The update could not be recorded, so nothing was changed.";
        return false;
    }

    sink.say(Stage::Installing, 30, "Running the installer");
    const InstallerResult installed = run_installer(artifact_path, install_root, error);
    if (installed == InstallerResult::StillRunning) {
        // Neither installed nor failed: the installer is still writing the tree. Reported
        // through the sink so the helper exits 0, records nothing, and starts nothing.
        remove_pending_install();
        error = "The installer is still running. Start OrcaSlicer after it finishes.";
        sink.say(Stage::Failed, 100, error);
        return false;
    }
    if (installed == InstallerResult::HandedOff) {
        // The installer restarted itself elevated and left. That copy is swapping
        // the tree now, so this is an update in progress: no install record is
        // written, the pending record stays for the next start to settle, and the
        // install lock is not released here.
        error = "An elevated installer is finishing the update. Start OrcaSlicer after it finishes.";
        sink.say(Stage::Installing, 100, error);
        return true;
    }
    if (installed == InstallerResult::Failed) {
        remove_pending_install();
        // The installer moves the old tree into .old before the new one goes
        // up. A failure in between leaves no application to start, and its own
        // silent message never reaches the user.
        if (!fs::is_regular_file(to_path(install_root + "\\orca-slicer.exe"), ec)) {
            if (fs::exists(to_path(install_root + "\\.old"), ec))
                error += " The previous version was moved into " + install_root + "\\.old and the new one was not put in place, so "
                         "OrcaSlicer has to be installed again from the release page.";
            else
                error += " The new version is not in place, so OrcaSlicer has to be installed again from the release page.";
        }
        return false;
    }

    if (launch)
        sink.say(Stage::Launching, 90, "Starting " + label);

    // Recorded before the launch: a crash while the new build starts still
    // leaves the application knowing what it is running.
    InstallRecord record;
    record.digest  = handoff.digest;
    record.channel = handoff.channel;
    record.version = handoff.version;
    record.target  = install_root;
    if (!write_install_record(record))
        BOOST_LOG_TRIVIAL(warning) << "Could not record the installed build " << handoff.version;

    const std::string exe_path = handoff.exe_path.empty() ? install_root + "\\orca-slicer.exe" : handoff.exe_path;
    if (launch) {
        if (sink.release_lock)
            sink.release_lock();
        if (!launch_detached(exe_path, error)) {
            // The tree is in place and recorded; only starting it failed. Keep both records
            // so the build the user starts knows what it is, and report the start, not the
            // update, as what went wrong.
            sink.say(Stage::Failed, 100, "OrcaSlicer was updated but could not be started. Start it again.");
            return false;
        }
    }
    return true;
}

#else

bool apply_windows_install(const UpdateHandoff&, const std::string&, ProgressSink&, std::string& error, bool)
{
    error = "Windows installs are not supported on this platform.";
    return false;
}

#endif

} // namespace Updater
} // namespace Slic3r
