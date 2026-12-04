#pragma once

#include "PrinterDiscovery.hpp"

#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/DiscoveryPolicy.hpp"
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r {

// A running discovery producer. cancel() asks it to stop without waiting; wait()
// returns once it has released its threads, sockets and lookups.
class PrinterScanProducer
{
public:
    virtual ~PrinterScanProducer() = default;
    virtual void cancel() {}
    virtual void wait() = 0;
};

// Starts one producer. It reports printers through `found` and, unless the scan is
// cancelled, calls `done` once with whether it could search the network. Both may
// run on any thread.
using PrinterScanStart = std::function<std::unique_ptr<PrinterScanProducer>(
    const std::shared_ptr<std::atomic<bool>>& cancelled, PrinterFoundFn found, std::function<void(bool available)> done)>;
using PrinterScanSearch = std::function<bool(const std::shared_ptr<std::atomic<bool>>& cancelled, const PrinterFoundFn& found)>;

struct BonjourReply;
using PrinterScanBrowse = std::function<std::unique_ptr<PrinterScanProducer>(
    const std::string& service, std::function<void(BonjourReply&&)> reply, std::function<void()> complete)>;

// Runs a blocking search on its own worker; a search that throws could not search.
PrinterScanStart printer_scan_worker(PrinterScanSearch search);
std::vector<PrinterScanStart> bonjour_printer_scan_producers(const PrinterScanBrowse& browse);
// Every LAN discovery producer, including the shared Bonjour lookups.
std::vector<PrinterScanStart> lan_printer_scan_producers();

// One printer search across several producers. While it runs it holds the
// process-wide scan lease, which other network checks wait for. Not thread-safe:
// start and stop it from one thread.
class PrinterScan
{
public:
    struct Events
    {
        PrinterFoundFn found;                         // A valid sighting; a printer can be seen repeatedly.
        std::function<void(bool available)> finished; // Once, after every producer ended; false if none could search.
    };
    enum class Start { started, busy, failed };

    PrinterScan(DiscoveryScanGate& gate, std::vector<PrinterScanStart> producers);
    ~PrinterScan();
    PrinterScan(const PrinterScan&) = delete;
    PrinterScan& operator=(const PrinterScan&) = delete;

    // Stops the previous search, then starts every producer under the lease: `busy`
    // while another search holds it. A producer that cannot start stops the others.
    // Events run on producer threads; call stop() after `finished` to release the lease.
    Start start(Events events);
    // Reports nothing more, cancels every producer, waits until each has released
    // its threads and sockets, and only then releases the lease.
    void stop();

private:
    struct State;
    DiscoveryScanGate& m_gate;
    std::vector<PrinterScanStart> m_producers;
    std::shared_ptr<State> m_state;
    std::vector<std::unique_ptr<PrinterScanProducer>> m_running;
    DiscoveryScanGate::Lease m_lease;
};

} // namespace Slic3r
