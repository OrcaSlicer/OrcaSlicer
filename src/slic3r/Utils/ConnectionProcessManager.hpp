#pragma once

#include <boost/filesystem/path.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r { namespace Gateway {

enum class ProcessDiscoveryError {
    None,
    InvalidExecutable,
    InvalidLocale,
    LaunchFailed,
    Timeout,
    NoPortFrame,
    InvalidPortFrame,
    MultiplePortFrames,
};

enum class PortOwnerTakeoverResult {
    Unsupported,
    NotTakenOver,
    TakenOver,
};

// Contents of the snapmaker_control lock card. The card is written by the CLI while it holds
// the single-instance lock; Orca only reads it.
struct LockCard
{
    std::uint64_t pid{0};
    std::uint16_t port{0};
    std::string   mode;
    std::string   state; // "starting" or "serving"; empty for older CLI builds.
    std::string   locale;

    // Only the current Orca lock owner can be taken over. Port zero requests a stuck starting helper.
    bool matches_takeover(std::uint64_t lock_pid, std::uint16_t expected_port) const;
};

class ConnectionProcessManager
{
public:
    struct Config
    {
        boost::filesystem::path executable;
        // Required by the default macOS runner to launch the helper through LaunchServices.
        boost::filesystem::path   app_bundle;
        std::chrono::milliseconds timeout{std::chrono::milliseconds{5000}};
        std::size_t               max_stdout_bytes{64 * 1024};
    };

    struct ProcessRunResult
    {
        bool        launch_failed{false};
        bool        timed_out{false};
        std::string stdout_data;
        std::string error;
        // Set only when the same macOS lock holder never published a valid card during discovery.
        std::optional<std::uint64_t> invalid_card_owner_pid;
    };

    struct DiscoveryResult
    {
        ProcessDiscoveryError    error{ProcessDiscoveryError::None};
        std::uint16_t            port{0};
        std::string              message;
        std::vector<std::string> arguments;
        std::optional<std::uint64_t> invalid_card_owner_pid;
    };

    using ProcessRunner = std::function<ProcessRunResult(const std::vector<std::string>& arguments)>;

    ConnectionProcessManager(Config config, ProcessRunner runner = {});
    virtual ~ConnectionProcessManager() = default;

    DiscoveryResult discover_port(const std::string& locale);

    // Terminates tracked child processes on Windows and Linux. The shared macOS helper
    // has no child handle and can only be taken over after verifying its lock ownership.
    virtual void terminate();

    // Cancels an in-flight discover_port() call. The macOS app-bundle handshake waits for
    // the CLI lock card, so GatewayService::stop() must be able to interrupt it instead of
    // joining a worker that is still inside that wait. Safe to call from any thread.
    void request_stop();
    // Clears a previous cancellation request before a new discovery starts.
    void reset_stop();

    // Takes over a stale shared CLI instance that owns the discovered loopback port. Windows
    // validates the TCP listener PID; POSIX validates the PID from the shared CLI lock. Both
    // paths also validate the executable name before terminating the process.
    virtual PortOwnerTakeoverResult terminate_port_owner(std::uint16_t port);

    // Read-only macOS probe after repeated invalid cards. Resume normal discovery only
    // when the lock is free, the owner changed or that owner's card is valid again.
    virtual bool should_resume_discovery(std::uint64_t expected_pid) const;

    // Returns the PID of the helper that holds the shared lock but is still starting.
    // macOS app bundle only; nullopt elsewhere or when the owner is already serving.
    std::optional<std::uint64_t> starting_owner_pid() const;
    // Terminates a helper that has remained in starting state across repeated discovery
    // timeouts. Re-validates the lock and card immediately before signaling.
    bool terminate_starting_owner(std::uint64_t expected_pid);

    const boost::filesystem::path& executable() const { return config_.executable; }
    const Config&                  config() const { return config_; }

    static ProcessDiscoveryError    parse_port_frame(const std::string& output, std::uint16_t& port);
    static std::vector<std::string> build_arguments(const std::string& locale);
    static std::string              gateway_locale(const std::string& orca_language, const std::string& region);
    // Reads the shared CLI lock card. Returns nullopt when the file is missing, malformed,
    // truncated, or contains invalid identifiers.
    static std::optional<LockCard>      read_lock_card(const boost::filesystem::path& lock_path);
    static std::optional<std::uint64_t> owner_pid_from_lock(const boost::filesystem::path& lock_path, std::uint16_t port);
    // For a macOS CLI on an ejected volume, prefer the full process name over the short kernel name.
    static bool macos_owner_name_matches(std::string_view full_name, std::string_view short_name);
    static bool macos_owner_path_matches(const boost::filesystem::path& executable,
                                         const boost::filesystem::path& app_bundle);
    static bool truncated_process_name_matches(std::string_view process_name, std::string_view expected_name);
    // Universal launcher inside the macOS helper app, or the platform CLI on Windows and Linux.
    static std::string_view cli_executable_name();
    // macOS .app bundle name for the CLI inside the Orca app bundle. Empty on other platforms.
    static std::string_view cli_bundle_name();

private:
    struct ChildProcessTracker;

    static ProcessRunner default_runner(Config config, const std::shared_ptr<ChildProcessTracker>& tracker);

    Config                               config_;
    ProcessRunner                        runner_;
    std::shared_ptr<ChildProcessTracker> tracker_;
};

}} // namespace Slic3r::Gateway
