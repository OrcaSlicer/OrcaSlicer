#include <catch2/catch_test_macros.hpp>
#include "slic3r/Utils/Bonjour.hpp"
#include "slic3r/Utils/PrinterDiscovery.hpp"
#include "slic3r/Utils/PrinterScan.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/DiscoveryPolicy.hpp"
#include <boost/asio/ip/address_v4.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {
// Producers the test drives by hand. None opens a socket or starts a thread.
struct FakeProducers
{
    struct Started
    {
        std::shared_ptr<std::atomic<bool>> cancelled;
        PrinterFoundFn found;
        std::function<void(bool)> done;
    };
    DiscoveryScanGate& gate;
    std::vector<Started> started;
    std::vector<std::string> calls;
    bool gate_held_while_waiting = true;

    PrinterScanStart producer()
    {
        return [this](const std::shared_ptr<std::atomic<bool>>& cancelled, PrinterFoundFn found,
                      std::function<void(bool)> done) -> std::unique_ptr<PrinterScanProducer> {
            class Producer final : public PrinterScanProducer
            {
                FakeProducers& m_owner;
                std::size_t m_index;
            public:
                Producer(FakeProducers& owner, std::size_t index) : m_owner(owner), m_index(index) {}
                void cancel() override { m_owner.calls.push_back("cancel " + std::to_string(m_index)); }
                void wait() override
                {
                    m_owner.calls.push_back("wait " + std::to_string(m_index));
                    m_owner.gate_held_while_waiting = m_owner.gate_held_while_waiting && m_owner.gate.active();
                }
            };
            started.push_back({cancelled, std::move(found), std::move(done)});
            return std::make_unique<Producer>(*this, started.size() - 1);
        };
    }
};

DiscoveredPrinter sighting(const std::string& address = "192.0.2.10")
{
    return {"moonraker", "Workshop", "", "", address, 7125, true, ""};
}

// Collects events from producer threads; tests assert only on the main thread.
struct Outcome
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<DiscoveredPrinter> found;
    int finished = 0;
    bool available = false;

    PrinterScan::Events events()
    {
        return {[this](DiscoveredPrinter printer) {
                    std::lock_guard<std::mutex> lock(mutex);
                    found.push_back(std::move(printer));
                },
                [this](bool result) {
                    std::lock_guard<std::mutex> lock(mutex);
                    ++finished;
                    available = result;
                    changed.notify_all();
                }};
    }
    bool wait_finished()
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(10), [this] { return finished > 0; });
    }
};
} // namespace

TEST_CASE("Printer search lists a PrusaLink announcement without model or serial metadata", "[PrinterScan]")
{
    DiscoveryScanGate gate;
    FakeProducers fakes{gate};
    Outcome outcome;
    const PrinterScanBrowse browse = [&](const std::string& service, Bonjour::ReplyFn reply, Bonjour::CompleteFn complete) {
        if (service == "prusalink")
            reply(BonjourReply(boost::asio::ip::make_address_v4("192.0.2.58"), 80, "prusa-mk4", "prusa-mk4.local.", {}));
        complete();
        return fakes.producer()(std::make_shared<std::atomic<bool>>(false), {}, {});
    };
    PrinterScan scan(gate, bonjour_printer_scan_producers(browse));
    REQUIRE(scan.start(outcome.events()) == PrinterScan::Start::started);
    REQUIRE(outcome.found.size() == 1);
    const auto& printer = outcome.found.front();
    CHECK(printer.vendor == "prusa");
    CHECK(printer.name == "prusa-mk4");
    CHECK(printer.address == "192.0.2.58");
    CHECK(printer.port == 80);
    CHECK(printer.model.empty());
    CHECK(printer.serial.empty());
    CHECK(printer.preset.empty());
    CHECK(outcome.finished == 1);

    auto saved = printer;
    saved.model = "Prusa MK4S";
    saved.preset = "Prusa MK4S 0.6 nozzle";
    saved.port = 0; // A manually saved default endpoint.
    std::vector<DiscoveredPrinter> listed{saved};
    CHECK(saved.key() == printer.key());
    CHECK_FALSE(merge_discovered_printer(listed, printer));
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().model == saved.model);
    CHECK(listed.front().preset == saved.preset);
}

TEST_CASE("A scan finishes once, after every producer has reported", "[PrinterScan]")
{
    DiscoveryScanGate gate;
    FakeProducers fakes{gate};
    Outcome outcome;
    PrinterScan scan(gate, {fakes.producer(), fakes.producer(), fakes.producer()});
    REQUIRE(scan.start(outcome.events()) == PrinterScan::Start::started);
    REQUIRE(fakes.started.size() == 3);
    CHECK(gate.active());
    fakes.started[0].done(false);
    fakes.started[0].done(true); // A repeated report never counts for another producer.
    fakes.started[1].done(false);
    CHECK(outcome.finished == 0);
    fakes.started[2].done(true);
    CHECK(outcome.finished == 1);
    CHECK(outcome.available);
    fakes.started[1].done(true);
    CHECK(outcome.finished == 1);
    // The owner releases the lease once it has handled the end of the scan.
    CHECK(gate.active());
    scan.stop();
    CHECK_FALSE(gate.active());
}

TEST_CASE("A scan in which no producer could search reports an unavailable network", "[PrinterScan]")
{
    DiscoveryScanGate gate;
    FakeProducers fakes{gate};
    Outcome outcome;
    PrinterScan scan(gate, {fakes.producer(), fakes.producer()});
    REQUIRE(scan.start(outcome.events()) == PrinterScan::Start::started);
    fakes.started[1].done(false);
    fakes.started[0].done(false);
    CHECK(outcome.finished == 1);
    CHECK_FALSE(outcome.available);
}

TEST_CASE("Stopping a scan cancels every producer, waits for each, then releases the lease", "[PrinterScan]")
{
    DiscoveryScanGate gate;
    FakeProducers fakes{gate};
    std::atomic<bool> worker_stopped{false};
    const auto search = [&worker_stopped](const std::shared_ptr<std::atomic<bool>>& cancelled, const PrinterFoundFn&) {
        while (!cancelled->load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        worker_stopped = true;
        return true;
    };
    Outcome outcome;
    PrinterScan scan(gate, {fakes.producer(), printer_scan_worker(search), fakes.producer()});
    REQUIRE(scan.start(outcome.events()) == PrinterScan::Start::started);
    REQUIRE(fakes.started.size() == 2);
    scan.stop();
    CHECK(worker_stopped);
    CHECK(fakes.calls == std::vector<std::string>{"cancel 0", "cancel 1", "wait 0", "wait 1"});
    CHECK(fakes.gate_held_while_waiting);
    CHECK_FALSE(gate.active());
    for (const auto& started : fakes.started) CHECK(started.cancelled->load());
    // Late reports from a stopped producer are not delivered.
    fakes.started[0].found(sighting());
    fakes.started[0].done(true);
    fakes.started[1].done(true);
    CHECK(outcome.found.empty());
    CHECK(outcome.finished == 0);
}

TEST_CASE("Only one scan holds the lease at a time", "[PrinterScan]")
{
    DiscoveryScanGate gate;
    FakeProducers first_fakes{gate}, second_fakes{gate};
    Outcome outcome;
    PrinterScan first(gate, {first_fakes.producer()});
    PrinterScan second(gate, {second_fakes.producer()});
    REQUIRE(first.start(outcome.events()) == PrinterScan::Start::started);
    CHECK(second.start(outcome.events()) == PrinterScan::Start::busy);
    CHECK(second_fakes.started.empty());
    first.stop();
    CHECK(second.start(outcome.events()) == PrinterScan::Start::started);
    CHECK(second_fakes.started.size() == 1);
}

TEST_CASE("A producer that cannot start stops those already running", "[PrinterScan]")
{
    DiscoveryScanGate gate;
    FakeProducers fakes{gate};
    const PrinterScanStart failing = [](const std::shared_ptr<std::atomic<bool>>&, PrinterFoundFn,
                                        std::function<void(bool)>) -> std::unique_ptr<PrinterScanProducer> {
        throw std::runtime_error("no thread");
    };
    Outcome outcome;
    PrinterScan scan(gate, {fakes.producer(), failing, fakes.producer()});
    CHECK(scan.start(outcome.events()) == PrinterScan::Start::failed);
    CHECK(fakes.started.size() == 1);
    CHECK(fakes.calls == std::vector<std::string>{"cancel 0", "wait 0"});
    CHECK_FALSE(gate.active());
}

TEST_CASE("Invalid sightings are dropped and repeated ones reach the presenter to merge", "[PrinterScan]")
{
    DiscoveryScanGate gate;
    FakeProducers fakes{gate};
    Outcome outcome;
    PrinterScan scan(gate, {fakes.producer(), fakes.producer()});
    REQUIRE(scan.start(outcome.events()) == PrinterScan::Start::started);
    fakes.started[0].found(sighting("not-an-address"));
    fakes.started[0].found(sighting());
    fakes.started[1].found(sighting());
    REQUIRE(outcome.found.size() == 2);
    std::vector<DiscoveredPrinter> listed;
    for (auto& printer : outcome.found) merge_discovered_printer(listed, printer);
    CHECK(listed.size() == 1);
}

TEST_CASE("Workers report their search result and a failed search as unavailable", "[PrinterScan]")
{
    const PrinterScanSearch finds = [](const std::shared_ptr<std::atomic<bool>>&, const PrinterFoundFn& found) {
        found(sighting());
        return true;
    };
    const PrinterScanSearch throws = [](const std::shared_ptr<std::atomic<bool>>&, const PrinterFoundFn&) -> bool {
        throw std::runtime_error("search failed");
    };
    {
        DiscoveryScanGate gate;
        Outcome outcome;
        PrinterScan scan(gate, {printer_scan_worker(finds), printer_scan_worker(throws)});
        REQUIRE(scan.start(outcome.events()) == PrinterScan::Start::started);
        REQUIRE(outcome.wait_finished());
        scan.stop();
        CHECK(outcome.finished == 1);
        CHECK(outcome.available);
        CHECK(outcome.found.size() == 1);
    }
    {
        DiscoveryScanGate gate;
        Outcome outcome;
        PrinterScan scan(gate, {printer_scan_worker(throws), printer_scan_worker(throws)});
        REQUIRE(scan.start(outcome.events()) == PrinterScan::Start::started);
        REQUIRE(outcome.wait_finished());
        scan.stop();
        CHECK(outcome.finished == 1);
        CHECK_FALSE(outcome.available);
    }
}
