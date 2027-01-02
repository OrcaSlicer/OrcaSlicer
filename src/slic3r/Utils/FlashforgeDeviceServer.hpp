#ifndef slic3r_FlashforgeDeviceServer_hpp_
#define slic3r_FlashforgeDeviceServer_hpp_

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace Slic3r {

// Localhost HTTP bridge for Flashforge Device tab (#6106).
// Stock Flashforge firmware has no management web UI, so Orca would otherwise
// load http://print_host and show connection refused. This server talks the
// legacy TCP console protocol (port 8899) and serves a small dashboard from
// resources/web/flashforge/.
class FlashforgeDeviceServer
{
public:
    static FlashforgeDeviceServer &instance();

    // Ensure the server is running and return Device UI URL for printer_host.
    // printer_model picks plain G-code vs .gx for dashboard uploads (see Flashforge::wants_gx_wrap).
    // serial_number + check_code enable the port 8898 local API (bed levelling before print, job control).
    // They stay in memory here and are never sent to the page.
    std::string ensure_url_for_host(const std::string &printer_host, const std::string &console_port = "8899",
                                    const std::string &printer_model = {}, const std::string &serial_number = {},
                                    const std::string &check_code = {});

    // Exclusive access to the printer console (port 8899). Adventurer accepts one
    // client; uploads must hold this for the whole M28/M29 session so Device View
    // polling cannot interrupt and corrupt the file.
    class PrinterIoLock
    {
    public:
        PrinterIoLock();
        ~PrinterIoLock();
        PrinterIoLock(const PrinterIoLock &)            = delete;
        PrinterIoLock &operator=(const PrinterIoLock &) = delete;

    private:
        struct State;
        std::unique_ptr<State> m_state;
    };

    uint16_t port() const { return m_port.load(); }
    bool     running() const { return m_running.load(); }

    FlashforgeDeviceServer(const FlashforgeDeviceServer &)            = delete;
    FlashforgeDeviceServer &operator=(const FlashforgeDeviceServer &) = delete;

private:
    FlashforgeDeviceServer() = default;
    ~FlashforgeDeviceServer();

    bool start_locked();
    void stop();
    void timelapse_tick();

    std::mutex              m_mutex;
    std::thread             m_thread;
    std::thread             m_worker;
    std::atomic<bool>       m_running{false};
    std::atomic<uint16_t>   m_port{0};
    std::string             m_printer_host;
    std::string             m_console_port{"8899"};
    std::string             m_printer_model;
    std::string             m_serial_number;
    std::string             m_check_code;

    struct Impl;
    std::unique_ptr<Impl>   m_impl;
};

} // namespace Slic3r

#endif
