#include "SnapmakerGateway.hpp"

#include "BoostProcessCompat.hpp" // IWYU pragma: keep
#include "Http.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <ios>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace Slic3r {

namespace {

constexpr std::chrono::seconds      START_TIMEOUT{5};
constexpr std::chrono::milliseconds STARTING_POLL{100};
// Well below the time after which the program ends when nothing asks for it.
constexpr std::chrono::seconds SERVING_POLL{5};
constexpr std::chrono::seconds MAX_RESTART_DELAY{60};

// The release this version of the slicer was tested with.
constexpr const char* RELEASE_VERSION = "1.10.7";

SnapmakerGateway::Release make_release(const char* archive, const char* program, const char* sha256)
{
    return {std::string("https://github.com/Snapmaker/snapmaker_control/releases/download/v") + RELEASE_VERSION + "/snapmaker_control-" +
                RELEASE_VERSION + "-" + archive,
            sha256, program};
}

boost::filesystem::path install_directory()
{
    return boost::filesystem::path(data_dir()) / "snapmaker_control" / RELEASE_VERSION;
}

std::string sha256_hex(const std::string& data)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int  length = 0;
    if (EVP_Digest(data.data(), data.size(), digest, &length, EVP_sha256(), nullptr) != 1)
        return {};
    std::string hex;
    for (unsigned int i = 0; i < length; ++i) {
        char byte[3];
        std::snprintf(byte, sizeof(byte), "%02x", digest[i]);
        hex += byte;
    }
    return hex;
}

// The tar of Windows and macOS unpacks the zip archives for these platforms too.
boost::filesystem::path find_tar()
{
#ifdef _WIN32
    if (const char* root = std::getenv("SystemRoot"))
        return boost::filesystem::path(root) / "System32" / "tar.exe";
#endif
    return boost::process::search_path("tar");
}

std::string get_health(std::uint16_t port)
{
    std::string health;
    Http::get("http://127.0.0.1:" + std::to_string(port) + "/api/health")
        .timeout_connect(1)
        .timeout_max(2)
        .on_complete([&health](std::string body, unsigned) { health = std::move(body); })
        .on_error([](std::string, std::string, unsigned) {})
        .perform_sync();
    return health;
}

} // namespace

bool SnapmakerGateway::serves(const DynamicPrintConfig& config)
{
    const auto* agent = config.option<ConfigOptionString>("printer_agent");
    return release() != nullptr && agent != nullptr && agent->value == "snapmaker";
}

const SnapmakerGateway::Release* SnapmakerGateway::release()
{
#if defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__))
    static const Release release = make_release("windows-arm64.zip", "snapmaker_control_windows_arm64.exe",
                                                "d5f5c576d1fe350600d5a38f55bb5480b64163fbeafdabb484b08496a0432dae");
    return &release;
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    static const Release release = make_release("windows-x64.zip", "snapmaker_control_windows_x64.exe",
                                                "e1814285aa626dc9da8b3e33972e3391febde303a9dca679339cd49c381a0b27");
    return &release;
#elif defined(__APPLE__) && defined(__aarch64__)
    static const Release release = make_release("macos-arm64.zip", "snapmaker_control_macos_arm64",
                                                "04978223f809fef041a58936386bb04a4dae3bbfbc1c815fbb6802812a28f9bd");
    return &release;
#elif defined(__APPLE__) && defined(__x86_64__)
    static const Release release = make_release("macos-x64.zip", "snapmaker_control_macos_x64",
                                                "757ad3d1fa8a02de91c7c616e58d784bdfcd47e046f3d4bf22ddb4d63018b6e9");
    return &release;
#elif defined(__linux__) && defined(__aarch64__)
    static const Release release = make_release("linux-arm64.tar.gz", "snapmaker_control_linux_arm64",
                                                "c6d421f25aff3283d0e061248b06a8adf6e9355cab5b2cdf054621281547eb2d");
    return &release;
#elif defined(__linux__) && defined(__x86_64__)
    static const Release release = make_release("linux-x64.tar.gz", "snapmaker_control_linux_x64",
                                                "d8036d945acc7493cf6a3cea3789a8d5e8faa9b355033582dc941754604188dd");
    return &release;
#else
    return nullptr;
#endif
}

const char* SnapmakerGateway::license_url() { return "https://github.com/Snapmaker/snapmaker_control/blob/main/LICENSE.txt"; }

bool SnapmakerGateway::is_installed()
{
    boost::system::error_code error;
    return release() != nullptr && boost::filesystem::exists(executable(), error);
}

boost::filesystem::path SnapmakerGateway::executable()
{
    return release() == nullptr ? boost::filesystem::path() : install_directory() / release()->program;
}

std::string SnapmakerGateway::install(const ProgressCallback& progress)
{
    if (release() == nullptr)
        return "No release for this platform";

    std::string archive;
    std::string failure;
    Http::get(release()->url)
        .timeout_connect(15)
        .size_limit(100 * 1024 * 1024)
        .on_progress([&progress](Http::Progress state, bool& cancel) {
            cancel = !progress(state.dltotal == 0 ? 0 : static_cast<int>(100 * state.dlnow / state.dltotal));
        })
        .on_complete([&archive](std::string body, unsigned) { archive = std::move(body); })
        .on_error([&failure](std::string, std::string error, unsigned status) {
            failure = error.empty() ? "HTTP " + std::to_string(status) : std::move(error);
        })
        .perform_sync();
    if (!failure.empty())
        return failure;
    return unpack(archive, *release(), install_directory());
}

std::string SnapmakerGateway::unpack(const std::string& archive, const Release& release, const boost::filesystem::path& directory)
{
    namespace fs = boost::filesystem;
    namespace bp = boost::process;

    if (sha256_hex(archive) != release.sha256) {
        BOOST_LOG_TRIVIAL(error) << "Snapmaker gateway: wrong checksum of " << release.url;
        return "The checksum of the download is wrong";
    }

    const fs::path            unpacked = directory.parent_path() / fs::unique_path("%%%%%%%%.tmp");
    boost::system::error_code ignored;
    try {
        fs::create_directories(unpacked);
        const std::string archive_name = "download.archive";
        {
            boost::nowide::ofstream file((unpacked / archive_name).string(), std::ios::binary);
            file.write(archive.data(), static_cast<std::streamsize>(archive.size()));
            file.close();
            if (!file)
                throw std::runtime_error("Cannot write to " + unpacked.string());
        }
        // Named relative to the directory it runs in, so that no path has to be converted for it.
        const int result = bp::system(find_tar(), "-xf", archive_name, bp::start_dir = unpacked, bp::std_in < bp::null,
                                      bp::std_out > bp::null, bp::std_err > bp::null
#ifdef _WIN32
                                      ,
                                      bp::windows::create_no_window
#endif
        );
        if (result != 0 || !fs::exists(unpacked / release.program))
            throw std::runtime_error("The download cannot be unpacked");
        fs::remove(unpacked / archive_name);
        fs::remove_all(directory);
        fs::rename(unpacked, directory);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Snapmaker gateway: " << e.what();
        fs::remove_all(unpacked, ignored);
        return e.what();
    }
    return {};
}

std::string SnapmakerGateway::locale(const std::string& language, const std::string& region)
{
    static const std::unordered_set<std::string> languages{"ca", "cs", "de", "en", "es", "fr", "hu", "it", "ja", "ko",
                                                           "lt", "nl", "pl", "pt", "ru", "sv", "tr", "uk", "zh"};
    const std::string suffix = region == "CN" ? "-CN" : "-US";

    std::string name = language;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::size_t separator = name.find_first_of("_-");
    const std::string code      = name.substr(0, separator);
    if (code == "zh" && separator != std::string::npos) {
        const std::string variant = name.substr(separator + 1);
        if (variant == "tw" || variant == "hk" || variant == "mo" || variant.rfind("hant", 0) == 0)
            return "zh-Hant" + suffix;
    }
    return (languages.count(code) != 0 ? code : "en") + suffix;
}

std::optional<std::uint16_t> SnapmakerGateway::parse_port(const std::string& output)
{
    static const std::string key   = "PORT:";
    std::size_t              start = output.find(key);
    while (start != std::string::npos && start != 0 && output[start - 1] != '\n')
        start = output.find(key, start + 1);
    if (start == std::string::npos)
        return std::nullopt;
    std::uint16_t port   = 0;
    const char*   begin  = output.data() + start + key.size();
    const auto    result = std::from_chars(begin, output.data() + output.size(), port);
    if (result.ec != std::errc() || port == 0)
        return std::nullopt;
    return port;
}

std::string SnapmakerGateway::parse_device_page(const std::string& health, std::uint16_t port)
{
    const nlohmann::json root = nlohmann::json::parse(health, nullptr, false);
    if (!root.is_object() || !root.contains("status") || root["status"] != "ok" || !root.contains("server_url"))
        return {};
    const nlohmann::json& urls = root["server_url"];
    if (!urls.is_object() || !urls.contains("device_control") || !urls["device_control"].is_string())
        return {};
    const std::string page = urls["device_control"].get<std::string>();
    // Only a path: the page is always the program's own.
    if (page.empty() || page.front() != '/')
        return {};
    return "http://127.0.0.1:" + std::to_string(port) + page;
}

SnapmakerGateway::SnapmakerGateway(boost::filesystem::path executable, std::string locale, ReadyCallback on_ready)
    : m_executable(std::move(executable)), m_locale(std::move(locale)), m_on_ready(std::move(on_ready)), m_thread([this] { run(); })
{}

SnapmakerGateway::~SnapmakerGateway()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    m_stop_condition.notify_all();
    m_thread.join();
}

std::string SnapmakerGateway::device_page() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_device_page;
}

bool SnapmakerGateway::wait(std::chrono::milliseconds time)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_stop_condition.wait_for(lock, time, [this] { return m_stop; });
}

void SnapmakerGateway::run()
{
    std::chrono::seconds delay{1};
    do {
        const auto start = std::chrono::steady_clock::now();
        try {
            serve();
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "Snapmaker gateway: " << e.what();
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_device_page.clear();
        }
        // A program that cannot run is tried less and less often.
        const bool has_served = std::chrono::steady_clock::now() - start > MAX_RESTART_DELAY;
        delay                 = has_served ? std::chrono::seconds(1) : std::min(delay * 2, MAX_RESTART_DELAY);
    } while (!wait(delay));
}

void SnapmakerGateway::serve()
{
    namespace bp = boost::process;

    // Print the port, then either go on serving or, with another instance running, exit.
    boost::asio::io_context io;
    bp::async_pipe          output(io);
    std::error_code         launch_error;
    bp::child child(m_executable, "--locale=" + m_locale, "--orca", bp::std_in < bp::null, bp::std_out > output, bp::std_err > bp::null,
#ifdef _WIN32
                    bp::windows::create_no_window,
#endif
                    launch_error);
    if (launch_error) {
        BOOST_LOG_TRIVIAL(error) << "Snapmaker gateway: cannot start " << m_executable << ": " << launch_error.message();
        return;
    }

    std::string text;
    bool        complete = false;
    boost::asio::async_read_until(output, boost::asio::dynamic_buffer(text, 4096), "\r\n\r\n",
                                  [&complete](const boost::system::error_code& error, std::size_t) { complete = !error; });
    for (const auto end = std::chrono::steady_clock::now() + START_TIMEOUT;
         !complete && !io.stopped() && std::chrono::steady_clock::now() < end;) {
        io.run_for(STARTING_POLL);
        if (wait(std::chrono::milliseconds(0)))
            break;
    }
    const std::optional<std::uint16_t> port = complete ? parse_port(text) : std::nullopt;
    if (!port) {
        BOOST_LOG_TRIVIAL(error) << "Snapmaker gateway: the program did not report a port";
        child.terminate(launch_error);
        return;
    }

    std::string page;
    for (const auto end = std::chrono::steady_clock::now() + START_TIMEOUT; page.empty() && std::chrono::steady_clock::now() < end;) {
        page = parse_device_page(get_health(*port), *port);
        if (page.empty() && wait(STARTING_POLL))
            break;
    }
    if (page.empty()) {
        BOOST_LOG_TRIVIAL(error) << "Snapmaker gateway: no device page on port " << *port;
        child.terminate(launch_error);
        return;
    }

    BOOST_LOG_TRIVIAL(info) << "Snapmaker gateway: serving on port " << *port;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_device_page = page;
    }
    m_on_ready(page);

    // Being asked for its health keeps the program running, also while no page is open.
    for (int failures = 0; failures < 3;) {
        if (wait(SERVING_POLL)) {
            // Another slicer may be using it. Without one, it ends by itself.
            child.detach();
            return;
        }
        child.running(launch_error); // reaps a program that has ended
        failures = parse_device_page(get_health(*port), *port).empty() ? failures + 1 : 0;
    }
    BOOST_LOG_TRIVIAL(warning) << "Snapmaker gateway: no longer answers on port " << *port;
    child.terminate(launch_error);
}

} // namespace Slic3r
