#include "ConnectionProcessManager.hpp"
#include "macos/ConnectionCliIdentity.hpp"
#include <string>
#include <cstdint>
#include <boost/filesystem/path.hpp>
#include <linux/limits.h>
#include <optional>
#include <ios>
#include <utility>
#include <exception>
#include <boost/asio/buffer.hpp>

#undef pid_t

#include <boost/asio/io_context.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/process.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <boost/process/windows.hpp>
#include <boost/algorithm/string.hpp>
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#pragma comment(lib, "iphlpapi.lib")
#elif defined(__APPLE__)
#include <fcntl.h>
#include <libproc.h>
#include <signal.h>
#include <sys/param.h>
#include <sys/proc_info.h>
#include <sys/wait.h>
#include <unistd.h>
#elif defined(__linux__)
#include <poll.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits.h>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <vector>

namespace Slic3r { namespace Gateway {
namespace {

bool is_valid_locale(const std::string& locale)
{
    if (locale.empty() || locale.size() > 32 || locale.front() == '-')
        return false;

    return std::all_of(locale.begin(), locale.end(), [](unsigned char ch) { return std::isalnum(ch) != 0 || ch == '-' || ch == '_'; });
}

bool starts_line_at(const std::string& data, std::size_t position) { return position == 0 || data[position - 1] == '\n'; }

std::size_t find_next_line_port(const std::string& data, std::size_t from)
{
    std::size_t position = data.find("PORT:", from);
    while (position != std::string::npos && !starts_line_at(data, position))
        position = data.find("PORT:", position + 1);
    return position;
}

std::string format_arguments(const std::vector<std::string>& arguments)
{
    std::string formatted;
    for (const std::string& argument : arguments) {
        if (!formatted.empty())
            formatted += " ";
        formatted += argument;
    }
    return formatted;
}

constexpr std::uintmax_t maximum_lock_file_size = 64 * 1024;

constexpr std::uint64_t maximum_owner_pid()
{
#if defined(__APPLE__) || defined(__linux__)
    return static_cast<std::uint64_t>(std::numeric_limits<pid_t>::max());
#else
    return std::numeric_limits<std::uint32_t>::max();
#endif
}

#if defined(__APPLE__) || defined(__linux__)
boost::filesystem::path cli_data_dir()
{
    boost::filesystem::path base;
#if defined(__APPLE__)
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0')
        base = boost::filesystem::path{home} / "Library" / "Application Support";
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg != nullptr && *xdg != '\0') {
        base = xdg;
    } else {
        const char* home = std::getenv("HOME");
        if (home != nullptr && *home != '\0')
            base = boost::filesystem::path{home} / ".config";
    }
#endif
    if (base.empty())
        return boost::filesystem::path{Slic3r::data_dir()} / "snapmaker_control" / "data";
    return base / "Snapmaker_Orca" / "snapmaker_control" / "data";
}

boost::filesystem::path shared_cli_lock_path() { return cli_data_dir() / "snapmaker_control.lock"; }

std::string process_executable_path(std::uint64_t pid)
{
    constexpr std::string_view deleted_suffix = " (deleted)";

#if defined(__APPLE__)
    char      path[PROC_PIDPATHINFO_MAXSIZE]{};
    const int path_length = proc_pidpath(static_cast<pid_t>(pid), path, sizeof(path));
    if (path_length <= 0)
        return {};
    std::string executable_path{path, static_cast<std::size_t>(path_length)};
#else
    char              path[PATH_MAX]{};
    const std::string proc_path   = "/proc/" + std::to_string(pid) + "/exe";
    const ssize_t     path_length = readlink(proc_path.c_str(), path, sizeof(path) - 1);
    if (path_length <= 0)
        return {};
    std::string executable_path{path, static_cast<std::size_t>(path_length)};
#endif
    if (executable_path.size() >= deleted_suffix.size() &&
        executable_path.compare(executable_path.size() - deleted_suffix.size(), deleted_suffix.size(), deleted_suffix) == 0)
        executable_path.resize(executable_path.size() - deleted_suffix.size());
    return executable_path;
}

#if defined(__APPLE__)
std::optional<std::uint64_t> verified_owner_pid(std::uint16_t port);

bool process_name_matches(std::uint64_t pid)
{
    // proc_name requires a buffer large enough for pbi_name and does not distinguish it from pbi_comm.
    struct proc_bsdinfo info{};
    const int           bytes = proc_pidinfo(static_cast<pid_t>(pid), PROC_PIDTBSDINFO, 0, &info, sizeof(info));
    if (bytes != static_cast<int>(sizeof(info)) || info.pbi_uid != geteuid()) {
        BOOST_LOG_TRIVIAL(warning)
            << "[FLUTTER_FLOW] [gateway]connection gateway stale owner executable path and process name are unavailable: pid=" << pid;
        return false;
    }

    const std::string_view full_name{info.pbi_name, strnlen(info.pbi_name, sizeof(info.pbi_name))};
    const std::string_view short_name{info.pbi_comm, strnlen(info.pbi_comm, sizeof(info.pbi_comm))};
    const bool             matches = ConnectionProcessManager::macos_owner_name_matches(full_name, short_name);
    BOOST_LOG_TRIVIAL(warning)
        << "[FLUTTER_FLOW] [gateway]connection gateway stale owner executable path is unavailable; process-name fallback "
           "matched="
        << matches << ": pid=" << pid << ", actual_name=" << (full_name.empty() ? short_name : full_name);
    return matches;
}
#endif

bool process_executable_name_matches(std::uint64_t                  pid,
                                     const boost::filesystem::path& expected_executable,
                                     const boost::filesystem::path& app_bundle = {})
{
    const std::string executable_path = process_executable_path(pid);
    if (executable_path.empty()) {
#if defined(__APPLE__)
        // proc_pidpath fails for a live process whose executable volume was unmounted, such as a CLI launched from an ejected DMG.
        return process_name_matches(pid);
#else
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway stale owner executable path is unavailable: pid=" << pid
                                   << ", expected=" << expected_executable.filename().string();
        return false;
#endif
    }

    const boost::filesystem::path actual_executable{executable_path};
    if (!app_bundle.empty())
        return ConnectionProcessManager::macos_owner_path_matches(actual_executable, app_bundle);
    return actual_executable.filename() == expected_executable.filename();
}

bool process_exited(std::uint64_t pid)
{
#if defined(__APPLE__)
    // A missing executable path can also mean the process is still running from an ejected DMG.
    return ::kill(static_cast<pid_t>(pid), 0) == -1 && errno == ESRCH;
#else
    return process_executable_path(pid).empty();
#endif
}

bool terminate_process(std::uint64_t                  pid,
                       const boost::filesystem::path& expected_executable,
                       std::uint16_t                  port,
                       const boost::filesystem::path& app_bundle = {})
{
    constexpr int signal_timeout_ms = 5000;
#if defined(__linux__)
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
    const int pid_fd = static_cast<int>(::syscall(SYS_pidfd_open, static_cast<pid_t>(pid), 0));
    if (pid_fd >= 0) {
        // The pidfd pins this PID while the executable identity is checked and signaled.
        if (!process_executable_name_matches(pid, expected_executable, app_bundle)) {
            BOOST_LOG_TRIVIAL(warning)
                << "[FLUTTER_FLOW] [gateway]connection gateway stale owner ignored because its executable does not match: pid=" << pid
                << ", port=" << port << ", expected=" << expected_executable.filename().string();
            close(pid_fd);
            return false;
        }
        if (::syscall(SYS_pidfd_send_signal, pid_fd, SIGKILL, nullptr, 0) != 0) {
            const int error = errno;
            BOOST_LOG_TRIVIAL(warning) << "connection gateway stale owner cannot be signaled: pid=" << pid << ", port=" << port
                                       << ", error=" << error;
            close(pid_fd);
            return false;
        }
        pollfd descriptor{pid_fd, POLLIN, 0};
        int    poll_result = 0;
        do {
            poll_result = ::poll(&descriptor, 1, signal_timeout_ms);
        } while (poll_result < 0 && errno == EINTR);
        close(pid_fd);
        if (poll_result > 0 && (descriptor.revents & POLLIN) != 0)
            return true;
        BOOST_LOG_TRIVIAL(warning) << "connection gateway stale owner did not exit promptly: pid=" << pid << ", port=" << port;
        return false;
    }
#endif

    // Old Linux kernels and macOS cannot pin a PID here, so this fallback retains a narrow
    // reuse window between identity validation and kill.
    if (!process_executable_name_matches(pid, expected_executable, app_bundle)) {
        BOOST_LOG_TRIVIAL(warning)
            << "[FLUTTER_FLOW] [gateway]connection gateway stale owner ignored because its executable does not match: pid=" << pid
            << ", port=" << port << ", expected=" << expected_executable.filename().string();
        return false;
    }

#if defined(__APPLE__)
    // A shared helper can hand off the lock while its executable identity is being checked.
    if (verified_owner_pid(port) != pid) {
        BOOST_LOG_TRIVIAL(warning) << "connection CLI no longer owns the expected lock: pid=" << pid;
        return false;
    }
#endif
    if (::kill(static_cast<pid_t>(pid), SIGKILL) != 0) {
        const int error = errno;
        BOOST_LOG_TRIVIAL(warning) << "connection gateway stale owner cannot be signaled: pid=" << pid << ", port=" << port
                                   << ", error=" << error;
        return false;
    }

    for (int elapsed_ms = 0; elapsed_ms < signal_timeout_ms; elapsed_ms += 100) {
        if (process_exited(pid))
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
    }
    BOOST_LOG_TRIVIAL(warning) << "connection gateway stale owner did not exit promptly: pid=" << pid << ", port=" << port;
    return false;
}
#endif

#ifdef _WIN32
DWORD loopback_listener_pid(std::uint16_t port)
{
    DWORD table_size = 0;
    DWORD result     = GetExtendedTcpTable(nullptr, &table_size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (result != ERROR_INSUFFICIENT_BUFFER || table_size == 0)
        return {};

    std::vector<unsigned char> buffer(table_size);
    result = GetExtendedTcpTable(buffer.data(), &table_size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (result != NO_ERROR)
        return {};

    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buffer.data());
    for (DWORD index = 0; index < table->dwNumEntries; ++index) {
        const MIB_TCPROW_OWNER_PID& row           = table->table[index];
        const auto                  local_port    = ntohs(static_cast<u_short>(row.dwLocalPort & 0xffff));
        const auto                  local_address = ntohl(row.dwLocalAddr);
        if (row.dwState == MIB_TCP_STATE_LISTEN && local_address == INADDR_LOOPBACK && local_port == port)
            return row.dwOwningPid;
    }
    return 0;
}

struct ProcessHandleDeleter
{
    void operator()(HANDLE process) const
    {
        if (process != nullptr)
            CloseHandle(process);
    }
};

using ProcessHandle = std::unique_ptr<void, ProcessHandleDeleter>;

bool process_executable_name_matches(HANDLE process, const boost::filesystem::path& expected_executable)
{
    wchar_t image_path[MAX_PATH]{};
    DWORD   image_path_size = MAX_PATH;
    if (!QueryFullProcessImageNameW(process, 0, image_path, &image_path_size))
        return false;

    const boost::filesystem::path actual_executable{std::wstring{image_path, image_path_size}};
    return boost::iequals(actual_executable.filename().wstring(), expected_executable.filename().wstring());
}
#endif

bool lock_card_serving(const LockCard& card)
{
    // Older CLI builds did not publish state on the card. Accept those as serving.
    return card.state.empty() || card.state == "serving";
}

#if defined(__APPLE__)
std::string normalize_locale(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    std::replace(value.begin(), value.end(), '_', '-');
    return value;
}

bool locale_matches(const std::string& card_locale, const std::string& requested_locale)
{
    // Older CLI builds did not publish locale on the card. Accept those rather than timing out.
    if (card_locale.empty() || requested_locale.empty())
        return true;
    return normalize_locale(card_locale) == normalize_locale(requested_locale);
}

std::string locale_from_arguments(const std::vector<std::string>& arguments)
{
    constexpr std::string_view prefix{"--locale="};
    for (const std::string& argument : arguments) {
        if (argument.size() > prefix.size() && argument.compare(0, prefix.size(), prefix) == 0)
            return argument.substr(prefix.size());
    }
    return {};
}

bool lock_card_ready(const LockCard& card, const std::string& requested_locale)
{ return lock_card_serving(card) && locale_matches(card.locale, requested_locale); }

constexpr off_t lock_sentinel_offset = 1 << 20;

enum class LockProbe {
    Free,
    Held,
    Unavailable,
};

struct LockProbeResult
{
    LockProbe                    state{LockProbe::Unavailable};
    std::optional<std::uint64_t> pid;
};

class FileDescriptor
{
public:
    explicit FileDescriptor(int descriptor) : descriptor_(descriptor) {}
    ~FileDescriptor()
    {
        if (descriptor_ >= 0)
            ::close(descriptor_);
    }
    FileDescriptor(const FileDescriptor&)            = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;
    int             get() const { return descriptor_; }

private:
    int descriptor_;
};

LockProbeResult probe_lock(const boost::filesystem::path& lock_path)
{
    const FileDescriptor fd{::open(lock_path.string().c_str(), O_RDONLY | O_CLOEXEC)};
    if (fd.get() < 0) {
        if (errno == ENOENT)
            return {LockProbe::Free, std::nullopt};
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection lock open failed: path=" << lock_path
                                   << ", error=" << errno;
        return {LockProbe::Unavailable, std::nullopt};
    }

    struct flock lock{};
    lock.l_type   = F_WRLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start  = lock_sentinel_offset;
    lock.l_len    = 1;
    if (::fcntl(fd.get(), F_GETLK, &lock) != 0) {
        const int error = errno;
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection lock probe failed: path=" << lock_path
                                   << ", error=" << error;
        return {LockProbe::Unavailable, std::nullopt};
    }

    if (lock.l_type == F_UNLCK)
        return {LockProbe::Free, std::nullopt};
    if (lock.l_pid <= 0)
        return {LockProbe::Unavailable, std::nullopt};
    return {LockProbe::Held, static_cast<std::uint64_t>(lock.l_pid)};
}

/** @brief Check both the lock card and the live kernel owner. Port zero is reserved for starting helpers. */
std::optional<std::uint64_t> verified_owner_pid(std::uint16_t port)
{
    const auto path = shared_cli_lock_path();
    const auto card = ConnectionProcessManager::read_lock_card(path);
    if (!card)
        return std::nullopt;

    const auto probe = probe_lock(path);
    if (probe.state != LockProbe::Held || !probe.pid || !card->matches_takeover(*probe.pid, port))
        return std::nullopt;
    return card->pid;
}

const char* lock_probe_name(LockProbe state)
{
    switch (state) {
    case LockProbe::Free: return "free";
    case LockProbe::Held: return "held";
    case LockProbe::Unavailable: return "unavailable";
    }
    return "unknown";
}

bool reap_launcher(boost::process::child& child, int& status, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        errno              = 0;
        const pid_t reaped = ::waitpid(static_cast<pid_t>(child.id()), &status, WNOHANG);
        if (reaped != 0)
            return true;
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
}

bool launch_app_bundle(const boost::filesystem::path&  app_bundle,
                       const std::vector<std::string>& arguments,
                       const std::function<bool()>&    cancelled,
                       std::string&                    error)
{
    namespace bp = boost::process;

    std::vector<std::string> open_arguments{"-n", "-g", "-a", app_bundle.string(), "--args"};
    open_arguments.insert(open_arguments.end(), arguments.begin(), arguments.end());

    BOOST_LOG_TRIVIAL(info) << "connection app launch: bundle=" << app_bundle
                            << ", arguments=" << format_arguments(arguments);

    if (cancelled && cancelled()) {
        error = "cancelled";
        return false;
    }

    bp::ipstream    stderr_stream;
    std::error_code launch_error;
    bp::child       child;
    child = bp::child("/usr/bin/open", bp::args = open_arguments, bp::std_out > bp::null, bp::std_err > stderr_stream,
                      launch_error);
    if (launch_error) {
        error = launch_error.message();
        return false;
    }

    // boost::process::child::wait_for() waits for SIGCHLD with sigwait() on macOS. When
    // another thread reaps or ignores SIGCHLD, sigwait() never returns and the gateway
    // worker blocks forever even though open already exited. Reap with waitpid(WNOHANG)
    // instead so this handshake never depends on signal delivery.
    int   status        = 0;
    pid_t reaped        = 0;
    errno               = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (true) {
        reaped = ::waitpid(static_cast<pid_t>(child.id()), &status, WNOHANG);
        if (reaped != 0)
            break;
        if ((cancelled && cancelled()) || std::chrono::steady_clock::now() >= deadline)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }

    if (reaped < 0) {
        const int wait_error = errno;
        child.detach();
        if (wait_error == ECHILD)
            return true; // Another thread already reaped the launcher.
        error = "waitpid for open failed: " + std::string(std::strerror(wait_error));
        return false;
    }
    if (reaped == 0) {
        if (cancelled && cancelled()) {
            // Reap the launcher before returning so a gateway restart does not leave a zombie.
            std::error_code terminate_error;
            child.terminate(terminate_error);
            if (!reap_launcher(child, status, std::chrono::milliseconds{200})) {
                ::kill(static_cast<pid_t>(child.id()), SIGKILL);
                reap_launcher(child, status, std::chrono::milliseconds{200});
            }
            child.detach();
            error = "cancelled";
            return false;
        }
        // open is only the launcher; the lock card is the source of truth. Do not block the
        // handshake on it, but make sure it cannot linger as a zombie.
        BOOST_LOG_TRIVIAL(warning)
            << "[FLUTTER_FLOW][gateway]connection open did not exit within 5s; continuing with lock polling";
        std::error_code terminate_error;
        child.terminate(terminate_error);
        if (!reap_launcher(child, status, std::chrono::milliseconds{200})) {
            ::kill(static_cast<pid_t>(child.id()), SIGKILL);
            reap_launcher(child, status, std::chrono::milliseconds{500});
        }
        child.detach();
        return true;
    }

    child.detach();

    const std::string stderr_data{std::istreambuf_iterator<char>{stderr_stream}, std::istreambuf_iterator<char>{}};
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
        error = "open failed with exit code " + std::to_string(WEXITSTATUS(status));
        if (!stderr_data.empty())
            error += ": " + stderr_data;
        return false;
    }
    if (WIFSIGNALED(status)) {
        error = "open terminated by signal " + std::to_string(WTERMSIG(status));
        if (!stderr_data.empty())
            error += ": " + stderr_data;
        return false;
    }
    if (!stderr_data.empty())
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection open stderr: " << stderr_data;
    return true;
}

struct AppDiscoveryResult
{
    bool          launch_failed{false};
    bool          timed_out{false};
    std::uint16_t port{0};
    std::uint64_t owner_pid{0};
    std::string   error;
    std::optional<std::uint64_t> invalid_card_owner_pid;
};

AppDiscoveryResult discover_via_app_bundle(const ConnectionProcessManager::Config& config,
                                           const std::vector<std::string>&         arguments,
                                           const std::function<bool()>&            cancelled)
{
    AppDiscoveryResult result;

    const std::string     requested_locale = locale_from_arguments(arguments);
    const auto            lock_path        = shared_cli_lock_path();
    const LockProbeResult initial_probe    = probe_lock(lock_path);
    bool                  launched         = false;
    bool                  lock_was_free    = false;

    // Count a full timeout only for one continuously held lock. A valid card (including
    // "starting"), a handoff or a release breaks the streak even between timeout snapshots.
    std::optional<std::uint64_t> observed_owner;
    bool                         only_invalid_cards = true;
    const auto                   observe_card = [&](const LockProbeResult& probe, const std::optional<LockCard>& card) {
        if (observed_owner && observed_owner != probe.pid)
            only_invalid_cards = false;
        if (probe.state == LockProbe::Held && probe.pid) {
            observed_owner = probe.pid;
            if (card && card->pid == *probe.pid)
                only_invalid_cards = false;
        }
    };

    if (cancelled && cancelled()) {
        result.timed_out = true;
        result.error     = "cancelled";
        return result;
    }
    if (initial_probe.state == LockProbe::Unavailable) {
        result.launch_failed = true;
        result.error         = "connection lock probe is unavailable";
        return result;
    }

    if (initial_probe.state == LockProbe::Held) {
        const auto card = ConnectionProcessManager::read_lock_card(lock_path);
        observe_card(initial_probe, card);
        if (card && initial_probe.pid && card->pid == *initial_probe.pid && lock_card_ready(*card, requested_locale)) {
            result.port = card->port;
            result.owner_pid = card->pid;
            return result;
        }
        if (card && initial_probe.pid && card->pid == *initial_probe.pid && lock_card_serving(*card)) {
            // A serving instance with another locale: launch a second instance to request the handoff.
            if (!launch_app_bundle(config.app_bundle, arguments, cancelled, result.error)) {
                result.launch_failed = true;
                return result;
            }
            launched = true;
        }
    } else if (initial_probe.state == LockProbe::Free) {
        if (!launch_app_bundle(config.app_bundle, arguments, cancelled, result.error)) {
            result.launch_failed = true;
            return result;
        }
        launched      = true;
        lock_was_free = true;
    }

    const auto deadline = std::chrono::steady_clock::now() + config.timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (cancelled && cancelled()) {
            result.timed_out = true;
            result.error     = "cancelled";
            return result;
        }
        const LockProbeResult probe = probe_lock(lock_path);
        const auto            card  = ConnectionProcessManager::read_lock_card(lock_path);
        observe_card(probe, card);
        if (probe.state == LockProbe::Held && probe.pid && card && card->pid == *probe.pid &&
            lock_card_ready(*card, requested_locale)) {
            result.port = card->port;
            result.owner_pid = card->pid;
            return result;
        }
        if (probe.state == LockProbe::Free && !launched) {
            if (!launch_app_bundle(config.app_bundle, arguments, cancelled, result.error)) {
                result.launch_failed = true;
                return result;
            }
            launched      = true;
            lock_was_free = true;
        }
        if (!launched && probe.state == LockProbe::Held && probe.pid && card && card->pid == *probe.pid &&
            lock_card_serving(*card)) {
            // The incumbent was still starting when we began; now request the locale handoff.
            if (!launch_app_bundle(config.app_bundle, arguments, cancelled, result.error)) {
                result.launch_failed = true;
                return result;
            }
            launched = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
    }

    result.timed_out                  = true;
    result.error                      = "timed out waiting for a serving connection lock card";
    const LockProbeResult final_probe = probe_lock(lock_path);
    const auto            final_card  = ConnectionProcessManager::read_lock_card(lock_path);
    observe_card(final_probe, final_card);
    if (only_invalid_cards)
        result.invalid_card_owner_pid = observed_owner;
    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection app discovery timed out: launched=" << launched
                               << ", lock_was_free=" << lock_was_free
                               << ", probe=" << lock_probe_name(final_probe.state)
                               << ", lock_pid=" << (final_probe.pid ? std::to_string(*final_probe.pid) : "none")
                               << ", card_pid=" << (final_card ? std::to_string(final_card->pid) : "none")
                               << ", card_state=" << (final_card ? final_card->state : "none")
                               << ", card_locale=" << (final_card ? final_card->locale : "none");
    return result;
}
#endif // __APPLE__

} // namespace

std::optional<LockCard> ConnectionProcessManager::read_lock_card(const boost::filesystem::path& lock_path)
{
    boost::system::error_code file_size_error;
    const std::uintmax_t      file_size = boost::filesystem::file_size(lock_path, file_size_error);
    if (file_size_error || file_size > maximum_lock_file_size)
        return std::nullopt;

    std::ifstream lock_file{lock_path.string(), std::ios::binary};
    if (!lock_file)
        return std::nullopt;

    constexpr std::streamsize maximum_read_size = static_cast<std::streamsize>(maximum_lock_file_size + 1);
    std::string               content(static_cast<std::size_t>(maximum_read_size), '\0');
    lock_file.read(content.data(), maximum_read_size);
    content.resize(static_cast<std::size_t>(lock_file.gcount()));
    if (content.size() > maximum_lock_file_size)
        return std::nullopt;

    const nlohmann::json lock = nlohmann::json::parse(content, nullptr, false);
    if (lock.is_discarded() || !lock.is_object())
        return std::nullopt;

    const auto pid       = lock.find("pid");
    const auto lock_port = lock.find("port");
    const auto mode      = lock.find("mode");
    const auto state     = lock.find("state");
    const auto locale    = lock.find("locale");
    if (pid == lock.end() || !pid->is_number_unsigned())
        return std::nullopt;
    LockCard card;
    card.pid = pid->get<std::uint64_t>();
    if (card.pid == 0 || card.pid > maximum_owner_pid())
        return std::nullopt;
    if (lock_port == lock.end() || !lock_port->is_number_unsigned())
        return std::nullopt;
    const std::uint64_t parsed_port = lock_port->get<std::uint64_t>();
    if (parsed_port > 65535)
        return std::nullopt;
    card.port = static_cast<std::uint16_t>(parsed_port);
    if (mode == lock.end() || !mode->is_string())
        return std::nullopt;
    card.mode = mode->get<std::string>();
    // Only a missing key denotes a legacy card. Never interpret an invalid state as "serving".
    if (state != lock.end()) {
        if (!state->is_string() || (*state != "starting" && *state != "serving"))
            return std::nullopt;
        card.state = state->get<std::string>();
    }
    // Only a usable service can request a locale handoff. A starting CLI may not have a port yet.
    if ((card.mode != "orca" && card.mode != "standalone") || (card.port == 0 && card.state != "starting"))
        return std::nullopt;
    if (locale != lock.end()) {
        if (!locale->is_string())
            return std::nullopt;
        card.locale = locale->get<std::string>();
    }
    return card;
}

bool LockCard::matches_takeover(std::uint64_t lock_pid, std::uint16_t expected_port) const
{
    if (lock_pid == 0 || lock_pid != pid || mode != "orca")
        return false;
    if (expected_port == 0)
        return state == "starting";
    return port == expected_port && lock_card_serving(*this);
}

std::optional<std::uint64_t> ConnectionProcessManager::owner_pid_from_lock(const boost::filesystem::path& lock_path,
                                                                           std::uint16_t                  port)
{
    const std::optional<LockCard> card = read_lock_card(lock_path);
    if (!card || card->port != port || card->mode != "orca" || !lock_card_serving(*card))
        return std::nullopt;
    return card->pid;
}

bool ConnectionProcessManager::macos_owner_name_matches(std::string_view full_name, std::string_view short_name)
{
    // The universal launcher and the process holding the lock have different names.
    if (!full_name.empty())
        return SnapmakerControl::is_helper_executable(full_name);
    return truncated_process_name_matches(short_name, SnapmakerControl::kLauncher) ||
           truncated_process_name_matches(short_name, SnapmakerControl::kArm64) ||
           truncated_process_name_matches(short_name, SnapmakerControl::kX64);
}

bool ConnectionProcessManager::macos_owner_path_matches(const boost::filesystem::path& executable,
                                                        const boost::filesystem::path& app_bundle)
{
    namespace fs = boost::filesystem;
    if (!executable.is_absolute() || !app_bundle.is_absolute() || app_bundle.parent_path().filename() != "Helpers")
        return false;

    // An in-place upgrade can remove the old executable while its process is still holding the lock.
    boost::system::error_code error;
    const auto                actual = fs::weakly_canonical(executable, error);
    if (error || !SnapmakerControl::is_helper_executable(actual.filename().string()))
        return false;
    // Resolve the installation root only. A symlink from Helpers to a different installation is not ours.
    const auto contents = fs::canonical(app_bundle.parent_path().parent_path(), error);
    if (error)
        return false;
    if (actual.parent_path() == contents / "Helpers" / app_bundle.filename() / "Contents" / "MacOS")
        return true;

    // Only the old architecture-specific CLI in this same Orca installation is eligible.
    return actual.filename() != SnapmakerControl::kLauncher && actual.parent_path() == contents / "Resources";
}

bool ConnectionProcessManager::truncated_process_name_matches(std::string_view process_name, std::string_view expected_name)
{
    // macOS stores p_comm in MAXCOMLEN (16) bytes, leaving 15 comparable characters.
    constexpr std::size_t maximum_comparable_length = 15;
    const std::size_t     comparable_length         = std::min(expected_name.size(), maximum_comparable_length);
    return process_name.size() == comparable_length &&
           process_name.substr(0, comparable_length) == expected_name.substr(0, comparable_length);
}

struct ConnectionProcessManager::ChildProcessTracker
{
    std::atomic<bool> stop_requested{false};
#if defined(__APPLE__)
    // A new helper can claim the same port while GatewayService checks the previous owner's health.
    std::atomic<std::uint64_t> discovered_owner_pid{0};
#else
    // Detached children survive the runner's local child object, so the manager keeps the
    // handles here until the next terminate() call reaps them.
    std::mutex                                          mutex;
    std::vector<std::shared_ptr<boost::process::child>> children;

    void track(std::shared_ptr<boost::process::child> child)
    {
        std::lock_guard<std::mutex> lock(mutex);
        children.push_back(std::move(child));
    }

    void terminate_all()
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& child : children) {
            std::error_code terminate_error;
            child->terminate(terminate_error);
            std::error_code wait_error;
            child->wait(wait_error);
        }
        children.clear();
    }
#endif
};

ConnectionProcessManager::ConnectionProcessManager(Config config, ProcessRunner runner)
    : config_(std::move(config)), runner_(std::move(runner)), tracker_(std::make_shared<ChildProcessTracker>())
{
    if (!runner_)
        runner_ = default_runner(config_, tracker_);
}

void ConnectionProcessManager::request_stop()
{
    if (tracker_)
        tracker_->stop_requested.store(true, std::memory_order_relaxed);
}

void ConnectionProcessManager::reset_stop()
{
    if (tracker_)
        tracker_->stop_requested.store(false, std::memory_order_relaxed);
}

void ConnectionProcessManager::terminate()
{
    // LaunchServices does not identify which process an open request started.
#if !defined(__APPLE__)
    tracker_->terminate_all();
#endif
}

PortOwnerTakeoverResult ConnectionProcessManager::terminate_port_owner(std::uint16_t port)
{
#ifdef _WIN32
    if (port == 0 || config_.executable.empty())
        return PortOwnerTakeoverResult::NotTakenOver;

    const DWORD pid = loopback_listener_pid(port);
    if (pid == 0) {
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection gateway stale owner takeover found no listener on port " << port;
        return PortOwnerTakeoverResult::NotTakenOver;
    }

    ProcessHandle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid)};
    if (!process) {
        const DWORD error = GetLastError();
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway stale owner cannot be opened: pid=" << pid
                                   << ", port=" << port << ", error=" << error;
        return PortOwnerTakeoverResult::NotTakenOver;
    }
    if (!process_executable_name_matches(process.get(), config_.executable)) {
        BOOST_LOG_TRIVIAL(warning)
            << "[FLUTTER_FLOW] [gateway]connection gateway stale owner ignored because its executable does not match: pid=" << pid
            << ", port=" << port;
        return PortOwnerTakeoverResult::NotTakenOver;
    }
    if (!TerminateProcess(static_cast<HANDLE>(process.get()), 1)) {
        const DWORD error = GetLastError();
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway stale owner cannot be terminated: pid=" << pid
                                   << ", port=" << port << ", error=" << error;
        return PortOwnerTakeoverResult::NotTakenOver;
    }
    constexpr DWORD terminate_timeout_ms = 5000;
    const DWORD     wait_result          = WaitForSingleObject(process.get(), terminate_timeout_ms);
    if (wait_result == WAIT_FAILED) {
        const DWORD error = GetLastError();
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway stale owner wait failed: pid=" << pid << ", port=" << port
                                   << ", error=" << error;
        return PortOwnerTakeoverResult::NotTakenOver;
    }
    if (wait_result != WAIT_OBJECT_0) {
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway stale owner did not exit promptly: pid=" << pid
                                   << ", port=" << port << ", wait_result=" << wait_result;
        return PortOwnerTakeoverResult::NotTakenOver;
    }
    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway terminated stale shared CLI owner: pid=" << pid
                               << ", port=" << port;
    return PortOwnerTakeoverResult::TakenOver;
#elif defined(__APPLE__) || defined(__linux__)
    if (port == 0 || config_.executable.empty())
        return PortOwnerTakeoverResult::NotTakenOver;

#if defined(__APPLE__)
    if (config_.app_bundle.empty())
        return PortOwnerTakeoverResult::NotTakenOver;
    const auto pid = verified_owner_pid(port);
    if (pid && *pid != tracker_->discovered_owner_pid.load(std::memory_order_relaxed)) {
        BOOST_LOG_TRIVIAL(warning) << "connection CLI owner changed since discovery: port=" << port;
        return PortOwnerTakeoverResult::NotTakenOver;
    }
#else
    const auto pid = owner_pid_from_lock(shared_cli_lock_path(), port);
#endif
    if (!pid.has_value()) {
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway stale owner lock does not identify port " << port;
        return PortOwnerTakeoverResult::NotTakenOver;
    }

    if (!terminate_process(*pid, config_.executable, port, config_.app_bundle)) {
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway stale owner ignored or termination failed: pid=" << *pid
                                   << ", port=" << port;
        return PortOwnerTakeoverResult::NotTakenOver;
    }

    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway]connection gateway terminated stale shared CLI owner: pid=" << *pid
                               << ", port=" << port;
    return PortOwnerTakeoverResult::TakenOver;
#else
    BOOST_LOG_TRIVIAL(warning) << "connection gateway stale shared CLI owner takeover is not supported on this platform; port=" << port;
    return PortOwnerTakeoverResult::Unsupported;
#endif
}

bool ConnectionProcessManager::should_resume_discovery(std::uint64_t expected_pid) const
{
#if defined(__APPLE__)
    if (config_.app_bundle.empty() || expected_pid == 0)
        return false;

    const auto path  = shared_cli_lock_path();
    const auto probe = probe_lock(path);
    if (probe.state == LockProbe::Free)
        return true;
    if (probe.state != LockProbe::Held || !probe.pid)
        return false;
    if (*probe.pid != expected_pid)
        return true;

    const auto card = read_lock_card(path);
    return card && card->pid == expected_pid;
#else
    (void) expected_pid;
    return false;
#endif
}

std::optional<std::uint64_t> ConnectionProcessManager::starting_owner_pid() const
{
#if defined(__APPLE__)
    if (config_.app_bundle.empty())
        return std::nullopt;
    return verified_owner_pid(0);
#else
    return std::nullopt;
#endif
}

bool ConnectionProcessManager::terminate_starting_owner(std::uint64_t expected_pid)
{
#if defined(__APPLE__)
    if (expected_pid == 0 || starting_owner_pid() != expected_pid)
        return false;
    return terminate_process(expected_pid, config_.executable, 0, config_.app_bundle);
#else
    return false;
#endif
}

std::vector<std::string> ConnectionProcessManager::build_arguments(const std::string& locale) { return {"--locale=" + locale, "--orca"}; }

std::string ConnectionProcessManager::gateway_locale(const std::string& orca_language, const std::string& region)
{
    std::string normalized_language = orca_language;
    std::transform(normalized_language.begin(), normalized_language.end(), normalized_language.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    std::replace(normalized_language.begin(), normalized_language.end(), '_', '-');

    const std::size_t separator         = normalized_language.find('-');
    const std::string language          = separator == std::string::npos ? normalized_language : normalized_language.substr(0, separator);
    const std::string language_variant  = separator == std::string::npos ? std::string{} : normalized_language.substr(separator + 1);
    const std::size_t variant_separator = language_variant.find('-');
    const std::string primary_variant   = variant_separator == std::string::npos ? language_variant :
                                                                                   language_variant.substr(0, variant_separator);
    const std::string normalized_region = region == "CN" ? "CN" : "US";

    static const std::unordered_set<std::string> shipped_languages{
        "ca", "cs", "de", "en", "es", "fr", "hu", "it", "ja", "ko", "lt", "nl", "pl", "pt", "ru", "sv", "tr", "uk", "zh",
    };
    if (language == "zh") {
        if (primary_variant == "hant" || primary_variant == "tw" || primary_variant == "hk" || primary_variant == "mo")
            return "zh-Hant-" + normalized_region;
        return "zh-" + normalized_region;
    }

    if (shipped_languages.count(language) == 0)
        return "en-" + normalized_region;

    return language + "-" + normalized_region;
}

std::string_view ConnectionProcessManager::cli_executable_name()
{
#if defined(_WIN32)
#if defined(_M_X64) || defined(__x86_64__)
    return "snapmaker_control_windows_x64.exe";
#elif defined(_M_ARM64) || defined(__aarch64__)
    return "snapmaker_control_windows_arm64.exe";
#else
#error "unsupported Windows architecture for the snapmaker_control CLI"
#endif
#elif defined(__APPLE__)
    return SnapmakerControl::kLauncher;
#elif defined(__linux__)
#if defined(__x86_64__)
    return "snapmaker_control_linux_x64";
#elif defined(__aarch64__) || defined(__arm64__)
    return "snapmaker_control_linux_arm64";
#else
#error "unsupported Linux architecture for the snapmaker_control CLI"
#endif
#else
#error "unsupported platform for the snapmaker_control CLI"
#endif
}

std::string_view ConnectionProcessManager::cli_bundle_name()
{
#if defined(__APPLE__)
    return "SnapmakerControl.app";
#else
    return {};
#endif
}

ProcessDiscoveryError ConnectionProcessManager::parse_port_frame(const std::string& output, std::uint16_t& port)
{
    constexpr std::string_view prefix{"PORT:"};
    const std::size_t          frame_start = find_next_line_port(output, 0);
    if (frame_start == std::string::npos)
        return ProcessDiscoveryError::NoPortFrame;

    const std::size_t value_start = frame_start + prefix.size();
    const std::size_t terminator  = output.find("\r\n\r\n", value_start);
    if (terminator == std::string::npos)
        return ProcessDiscoveryError::InvalidPortFrame;

    const std::string value = output.substr(value_start, terminator - value_start);
    if (value.empty() || value.find_first_of("\r\n") != std::string::npos ||
        !std::all_of(value.begin(), value.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; }))
        return ProcessDiscoveryError::InvalidPortFrame;

    unsigned long parsed = 0;
    for (const char digit : value) {
        parsed = parsed * 10 + static_cast<unsigned long>(digit - '0');
        if (parsed > 65535)
            return ProcessDiscoveryError::InvalidPortFrame;
    }
    if (parsed == 0)
        return ProcessDiscoveryError::InvalidPortFrame;
    port = static_cast<std::uint16_t>(parsed);

    if (find_next_line_port(output, terminator + 4) != std::string::npos)
        return ProcessDiscoveryError::MultiplePortFrames;

    return ProcessDiscoveryError::None;
}

ConnectionProcessManager::DiscoveryResult ConnectionProcessManager::discover_port(const std::string& locale)
{
    DiscoveryResult result;
    result.arguments = build_arguments(locale);

    if (config_.executable.empty()) {
        result.error   = ProcessDiscoveryError::InvalidExecutable;
        result.message = "connection cli path is empty";
        return result;
    }
    if (!is_valid_locale(locale)) {
        result.error   = ProcessDiscoveryError::InvalidLocale;
        result.message = "invalid locale: " + locale;
        return result;
    }

    ProcessRunResult process_result;
    try {
        process_result = runner_(result.arguments);
    } catch (const std::exception& exception) {
        result.error   = ProcessDiscoveryError::LaunchFailed;
        result.message = exception.what();
        return result;
    }
    if (process_result.launch_failed) {
        result.error   = ProcessDiscoveryError::LaunchFailed;
        result.message = process_result.error.empty() ? "failed to launch " + config_.executable.filename().string() : process_result.error;
        return result;
    }
    if (process_result.timed_out) {
        result.error   = ProcessDiscoveryError::Timeout;
        result.message = process_result.error.empty() ? "timed out waiting for PORT frame" : process_result.error;
        result.invalid_card_owner_pid = process_result.invalid_card_owner_pid;
        return result;
    }
    if (!process_result.error.empty()) {
        result.error   = ProcessDiscoveryError::LaunchFailed;
        result.message = process_result.error;
        return result;
    }

    const ProcessDiscoveryError parse_error = parse_port_frame(process_result.stdout_data, result.port);
    result.error                            = parse_error;
    if (parse_error == ProcessDiscoveryError::None) {
        BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway] [port_ready] port=" << result.port;
    }
    switch (parse_error) {
    case ProcessDiscoveryError::NoPortFrame:
        result.message = "PORT frame was not found in " + config_.executable.filename().string() + " stdout";
        break;
    case ProcessDiscoveryError::InvalidPortFrame: result.message = "PORT frame is malformed"; break;
    case ProcessDiscoveryError::MultiplePortFrames: result.message = "multiple PORT frames were found"; break;
    case ProcessDiscoveryError::None: break;
    default: break;
    }
    return result;
}

ConnectionProcessManager::ProcessRunner ConnectionProcessManager::default_runner(Config                                      config,
                                                                                 const std::shared_ptr<ChildProcessTracker>& tracker)
{
    return [config = std::move(config), tracker](const std::vector<std::string>& arguments) -> ProcessRunResult {
#if defined(__APPLE__)
        ProcessRunResult result;
        if (config.app_bundle.empty()) {
            result.launch_failed = true;
            result.error         = "connection app bundle path is empty";
            return result;
        }
        const auto discovery = discover_via_app_bundle(config, arguments, [tracker] {
            return tracker && tracker->stop_requested.load(std::memory_order_relaxed);
        });
        tracker->discovered_owner_pid.store(discovery.owner_pid, std::memory_order_relaxed);
        if (discovery.launch_failed) {
            result.launch_failed = true;
            result.error         = discovery.error;
            return result;
        }
        if (discovery.timed_out) {
            result.timed_out              = true;
            result.error                  = discovery.error;
            result.invalid_card_owner_pid = discovery.invalid_card_owner_pid;
            return result;
        }
        result.stdout_data = "PORT:" + std::to_string(discovery.port) + "\r\n\r\n";
        return result;
#else
        ProcessRunResult           result;
        boost::asio::io_context    io_context;
        boost::process::async_pipe stdout_pipe(io_context);
        boost::process::child      child;
        std::error_code            launch_error;

        BOOST_LOG_TRIVIAL(info) << "connection cli launch: executable=" << config.executable
                                << ", arguments=" << format_arguments(arguments);

        try {
#ifdef _WIN32
            child = boost::process::child(config.executable, boost::process::args = arguments, boost::process::std_out > stdout_pipe,
                                          boost::process::std_err > boost::process::null, boost::process::windows::create_no_window,
                                          launch_error);
#else
            child = boost::process::child(config.executable, boost::process::args = arguments, boost::process::std_out > stdout_pipe,
                                          boost::process::std_err > boost::process::null, launch_error);
#endif
        } catch (const std::exception& exception) {
            result.launch_failed = true;
            result.error         = exception.what();
            return result;
        }

        if (launch_error) {
            result.launch_failed = true;
            result.error         = launch_error.message();
            boost::system::error_code pipe_error;
            stdout_pipe.close(pipe_error);
            return result;
        }

        boost::asio::streambuf    buffer;
        boost::system::error_code read_error;
        std::size_t               bytes_read      = 0;
        bool                      delimiter_found = false;
        boost::asio::async_read_until(stdout_pipe, buffer, "\r\n\r\n", [&](const boost::system::error_code& error, std::size_t bytes) {
            read_error      = error;
            bytes_read      = bytes;
            delimiter_found = error == boost::system::errc::success;
        });

        const auto processed = io_context.run_for(config.timeout);
        (void) processed;
        if (!delimiter_found) {
            result.timed_out = true;
            std::error_code terminate_error;
            child.terminate(terminate_error);
            std::error_code wait_error;
            child.wait(wait_error);
            boost::system::error_code pipe_error;
            stdout_pipe.close(pipe_error);
            return result;
        }

        if (bytes_read > config.max_stdout_bytes) {
            result.launch_failed = true;
            result.error         = "PORT frame exceeds the stdout size limit";
            std::error_code terminate_error;
            child.terminate(terminate_error);
            std::error_code wait_error;
            child.wait(wait_error);
            return result;
        }

        const auto* data = boost::asio::buffer_cast<const char*>(buffer.data());
        result.stdout_data.assign(data, bytes_read);
        auto tracked_child = std::make_shared<boost::process::child>(std::move(child));
        tracked_child->detach();
        if (tracker)
            tracker->track(std::move(tracked_child));
        boost::system::error_code pipe_error;
        stdout_pipe.close(pipe_error);
        return result;
#endif
    };
}

}} // namespace Slic3r::Gateway
