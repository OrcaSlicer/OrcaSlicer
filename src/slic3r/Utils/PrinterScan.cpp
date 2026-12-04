#include "PrinterScan.hpp"
#include "Bonjour.hpp"
#include "PrinterDiscovery.hpp"

#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/DiscoveryPolicy.hpp"
#include <atomic>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
namespace {
class Worker final : public PrinterScanProducer
{
    std::future<void> m_done;
public:
    explicit Worker(std::future<void> done) : m_done(std::move(done)) {}
    void wait() override { m_done.wait(); }
};

class Lookup final : public PrinterScanProducer
{
    Bonjour::Ptr m_lookup;
public:
    explicit Lookup(Bonjour::Ptr lookup) : m_lookup(std::move(lookup)) {}
    void cancel() override { m_lookup->cancel(); }
    void wait() override { m_lookup->wait(); }
};

std::unique_ptr<PrinterScanProducer> browse_bonjour(const std::string& service, Bonjour::ReplyFn reply, Bonjour::CompleteFn complete)
{
    return std::make_unique<Lookup>(Bonjour(service).set_timeout(6).set_retries(1)
        .set_txt_keys({"sn", "model", "hostname"}).on_reply(std::move(reply)).on_complete(std::move(complete)).lookup());
}

PrinterScanStart bonjour_printer_lookup(std::string service, std::string vendor, const PrinterScanBrowse& browse)
{
    return [service = std::move(service), vendor = std::move(vendor), browse](
        const std::shared_ptr<std::atomic<bool>>& cancelled, PrinterFoundFn found, std::function<void(bool)> done) {
        return browse(service, [cancelled, found, vendor](BonjourReply&& reply) {
            const auto field = [&reply](const std::string& key) {
                const auto it = reply.txt_data.find(key);
                return it == reply.txt_data.end() ? std::string() : it->second;
            };
            DiscoveredPrinter printer{vendor, reply.service_name, field("model"), field("sn"),
                                      reply.ip.to_string(), reply.port, true, ""};
            if (printer.name.empty()) printer.name = printer.model.empty() ? reply.hostname : printer.model;
            if (!cancelled->load()) found(std::move(printer));
        }, [done] { done(true); });
    };
}
} // namespace

PrinterScanStart printer_scan_worker(PrinterScanSearch search)
{
    return [search = std::move(search)](const std::shared_ptr<std::atomic<bool>>& cancelled, PrinterFoundFn found,
                                        std::function<void(bool)> done) -> std::unique_ptr<PrinterScanProducer> {
        return std::make_unique<Worker>(std::async(std::launch::async,
            [search, cancelled, found = std::move(found), done = std::move(done)] {
                bool available = false;
                try { available = search(cancelled, found); } catch (const std::exception&) {}
                done(available);
            }));
    };
}

std::vector<PrinterScanStart> bonjour_printer_scan_producers(const PrinterScanBrowse& browse)
{
    return {bonjour_printer_lookup("moonraker", "moonraker", browse), bonjour_printer_lookup("octoprint", "octoprint", browse),
            bonjour_printer_lookup("prusalink", "prusa", browse)};
}

std::vector<PrinterScanStart> lan_printer_scan_producers()
{
    std::vector<PrinterScanStart> producers{printer_scan_worker(scan_elegoo_printers), printer_scan_worker(scan_bambu_printers),
            printer_scan_worker(scan_snapmaker_printers), printer_scan_worker(scan_flashforge_printers),
            printer_scan_worker(scan_creality_printers)};
    for (auto& producer : bonjour_printer_scan_producers(browse_bonjour)) producers.push_back(std::move(producer));
    return producers;
}

// Shared with producer callbacks, which may outlive a stopped scan's bookkeeping.
struct PrinterScan::State
{
    std::mutex mutex;
    Events events; // Cleared by stop(): nothing is reported afterwards.
    DiscoveryScanProgress progress;
    std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
};

PrinterScan::PrinterScan(DiscoveryScanGate& gate, std::vector<PrinterScanStart> producers)
    : m_gate(gate), m_producers(std::move(producers))
{}

PrinterScan::~PrinterScan() { stop(); }

PrinterScan::Start PrinterScan::start(Events events)
{
    stop();
    m_lease = m_gate.try_acquire();
    if (!m_lease) return Start::busy;
    try {
        auto state = m_state = std::make_shared<State>();
        state->events = std::move(events);
        state->progress.reset(unsigned(m_producers.size()));
        const PrinterFoundFn found = [state](DiscoveredPrinter printer) {
            if (!DiscoveredPrinter::deserialize(printer.serialize())) return;
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->cancelled->load() && state->events.found) state->events.found(std::move(printer));
        };
        for (unsigned source = 0; source < m_producers.size(); ++source)
            m_running.push_back(m_producers[source](state->cancelled, found, [state, source](bool available) {
                std::lock_guard<std::mutex> lock(state->mutex);
                // A repeated or late completion never finishes the scan again.
                if (state->cancelled->load() || state->progress.finished()) return;
                state->progress.complete(source, available);
                if (state->progress.finished() && state->events.finished) state->events.finished(state->progress.available());
            }));
        return Start::started;
    } catch (const std::exception&) {
        stop();
        return Start::failed;
    }
}

void PrinterScan::stop()
{
    if (m_state) {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->cancelled->store(true);
        m_state->events = {};
    }
    for (const auto& producer : m_running) producer->cancel();
    for (const auto& producer : m_running) producer->wait();
    m_running.clear();
    m_state.reset();
    m_lease.reset();
}

} // namespace Slic3r
