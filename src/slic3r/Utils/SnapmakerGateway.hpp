#ifndef slic3r_Utils_SnapmakerGateway_hpp_
#define slic3r_Utils_SnapmakerGateway_hpp_

#include <boost/filesystem/path.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace Slic3r {

class DynamicPrintConfig;

// Runs Snapmaker's connection program, snapmaker_control, which serves the device page of Snapmaker printers on a local
// port. The program finds the printers, talks to them and handles the sign-in; the slicer only starts it, shows the page
// and starts it again when it is gone. It is not part of the slicer: its license lets only Snapmaker distribute it, so it
// is downloaded from Snapmaker's own releases once the user agrees. One instance serves every slicer on the machine: starting a second one prints the
// port of the first and exits. It ends by itself some seconds after the last request, so nothing has to stop it.
class SnapmakerGateway
{
public:
    // Called on the gateway's thread with the address of the device page each time the program has (re)started.
    using ReadyCallback = std::function<void(const std::string& device_page)>;

    // A release of the program for one platform.
    struct Release
    {
        std::string url;
        std::string sha256; // of the archive, in lower case
        std::string program; // the name of the program in the archive
    };
    // Reports the downloaded share in percent, returns false to cancel.
    using ProgressCallback = std::function<bool(int percent)>;

    // The release for this platform, null where there is none.
    static const Release* release();
    static const char*    license_url();
    // Whether the printer of `config` is one the gateway serves.
    static bool serves(const DynamicPrintConfig& config);
    static bool is_installed();
    // The program, in the data directory. It is there only when installed.
    static boost::filesystem::path executable();
    // Downloads the release and unpacks it into the data directory. Blocks. Returns what went wrong, empty on success.
    static std::string install(const ProgressCallback& progress);
    // Checks an archive against the checksum of the release and unpacks it into `directory`, which appears only when all of
    // it succeeded. Returns what went wrong, empty on success.
    static std::string unpack(const std::string& archive, const Release& release, const boost::filesystem::path& directory);
    // The program's name for the language and the region of the app config, "en-US" for a language it has no texts for.
    static std::string locale(const std::string& language, const std::string& region);
    // The port in the "PORT:<n>" line the program prints when it is ready to serve.
    static std::optional<std::uint16_t> parse_port(const std::string& output);
    // The address of the device page in the answer of the program's health endpoint. Empty unless it is serving on `port`.
    static std::string parse_device_page(const std::string& health, std::uint16_t port);

    SnapmakerGateway(boost::filesystem::path executable, std::string locale, ReadyCallback on_ready);
    ~SnapmakerGateway();
    SnapmakerGateway(const SnapmakerGateway&)            = delete;
    SnapmakerGateway& operator=(const SnapmakerGateway&) = delete;

    // The address of the device page, empty while the program is not serving.
    std::string device_page() const;

private:
    void run();
    // Starts the program, keeps it serving and returns once it no longer does.
    void serve();
    // Waits, returns true when the gateway is to stop.
    bool wait(std::chrono::milliseconds time);

    const boost::filesystem::path m_executable;
    const std::string             m_locale;
    const ReadyCallback           m_on_ready;

    mutable std::mutex      m_mutex;
    std::condition_variable m_stop_condition;
    bool                    m_stop{false};
    std::string             m_device_page;
    std::thread             m_thread; // last: it uses the members above
};

} // namespace Slic3r

#endif // slic3r_Utils_SnapmakerGateway_hpp_
