#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/SavedPrinters.hpp"
#include "slic3r/Utils/PrinterConnectionStatus.hpp"
#include "slic3r/Utils/PrinterSessionRegistry.hpp"
#include "slic3r/Utils/SavedPrinterMonitor.hpp"

#include <boost/log/core.hpp>
#include <boost/log/utility/setup/console.hpp>

#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace std::chrono_literals;
using State = SavedPrinterState;
using Reason = SavedPrinterReason;

namespace {
// Addresses come from the documentation range. The ports below are in-memory
// fakes: nothing in this file opens a socket, starts a worker or reads a clock.
DiscoveredPrinter octoprint(const std::string& address)
{
    return {"octoprint", "Shop " + address, "", "", address, 80, true, "Fixture OctoPrint"};
}
DiscoveredPrinter octoprint_with_serial()
{
    return {"octoprint", "Shop", "", "FIXTURE-OCTO", "192.0.2.40", 80, true, "Fixture OctoPrint"};
}
DiscoveredPrinter bambu(const std::string& serial = "FIXTURE-BAMBU")
{
    return {"bambu", "Workshop " + serial, "N2S", serial, "192.0.2.10", 8883, true, "Bambu Lab A1 0.4 nozzle"};
}

const PrinterLinkResult answered{PrinterLinkStatus::connected, PrinterLinkFailure::none};
const PrinterLinkResult busy{PrinterLinkStatus::not_ready, PrinterLinkFailure::printer_busy};
const PrinterLinkResult refused{PrinterLinkStatus::refused, PrinterLinkFailure::credentials_rejected};
const PrinterLinkResult timed_out{PrinterLinkStatus::unreachable, PrinterLinkFailure::timeout};
const PrinterLinkResult cancelled{PrinterLinkStatus::unreachable, PrinterLinkFailure::cancelled};

const SavedPrinterMachine live{true, false, false, false, 0, "IDLE"};
const SavedPrinterMachine silent{};
const SavedPrinterMachine joining{true, true};
const SavedPrinterMachine printing{true, false, true, false, 42, "RUNNING"};
const SavedPrinterMachine paused{true, false, true, true, 42, "PAUSE"};

struct FakeChecks final : SavedPrinterChecks
{
    std::vector<SavedPrinterCheck> started, unfinished;
    std::size_t running() override { return unfinished.size(); }
    void start(const SavedPrinterCheck& check) override
    {
        started.push_back(check);
        unfinished.push_back(check);
    }
    // Completes the oldest running check.
    SavedPrinterCheckResult finish(const PrinterLinkResult& result, const std::string& certificate = {})
    {
        const auto check = unfinished.front();
        unfinished.erase(unfinished.begin());
        return {check, result, "", certificate};
    }
};

struct FakeSessions final : SavedPrinterSessions
{
    bool is_ready = true, may_expire = true;
    std::map<std::string, SavedPrinterSession> sessions;
    std::map<std::string, SavedPrinterSessionStart> starts; // Unlisted devices have no native adapter.
    std::vector<std::string> opened, expired;
    bool ready() override { return is_ready; }
    std::optional<SavedPrinterSession> find(const std::string& id, bool, Clock::time_point) override
    {
        const auto it = sessions.find(id);
        return it == sessions.end() ? std::nullopt : std::optional<SavedPrinterSession>(it->second);
    }
    SavedPrinterSessionStart open(const DiscoveredPrinter& printer) override
    {
        const auto id = saved_printer_device_id(printer);
        const auto it = starts.find(id);
        const auto start = it == starts.end() ? SavedPrinterSessionStart::not_opened : it->second;
        if (start == SavedPrinterSessionStart::not_opened) return start;
        opened.push_back(id);
        if (start == SavedPrinterSessionStart::started) sessions[id] = {};
        if (start == SavedPrinterSessionStart::failed) sessions[id] = {PrinterControlState::offline};
        return start;
    }
    bool expire(const std::string& id) override
    {
        if (!may_expire) return false;
        expired.push_back(id);
        sessions.at(id) = {PrinterControlState::offline};
        return true;
    }
};

struct FakeMachines final : SavedPrinterMachines
{
    std::map<std::string, SavedPrinterMachine> records;
    std::string selected_id;
    SavedPrinterMachine selected_machine;
    std::vector<std::string> marked_offline;
    std::optional<SavedPrinterMachine> local(const std::string& id) override
    {
        const auto it = records.find(id);
        return it == records.end() ? std::nullopt : std::optional<SavedPrinterMachine>(it->second);
    }
    std::optional<SavedPrinterMachine> selected(const std::string& id) override
    {
        return id == selected_id ? std::optional<SavedPrinterMachine>(selected_machine) : std::nullopt;
    }
    void mark_offline(const std::string& id) override
    {
        marked_offline.push_back(id);
        records[id].connected = false;
    }
};

struct Fixture
{
    AppConfig config;
    SavedPrinters store{config};
    FakeChecks checks;
    FakeSessions sessions;
    FakeMachines machines;
    SavedPrinterMonitor::Clock::time_point now = SavedPrinterMonitor::Clock::time_point{} + 1h;
    SavedPrinterMonitor monitor{store, sessions, machines, [this] { return now; }};

    void tick() { monitor.tick(checks); }
    void deliver(const PrinterLinkResult& result) { monitor.deliver(checks.finish(result)); }
    // Ticks once a second until `count` grows; returns the seconds that took, or -1.
    template<class Count> int seconds_until(Count count, int limit = 400)
    {
        const auto before = count();
        for (int seconds = 1; seconds <= limit; ++seconds) {
            now += 1s;
            tick();
            if (count() != before) return seconds;
        }
        return -1;
    }
    int seconds_until_check() { return seconds_until([this] { return checks.started.size(); }); }
    int seconds_until_open() { return seconds_until([this] { return sessions.opened.size(); }); }
    SavedPrinterSnapshot status(const DiscoveredPrinter& printer) { return monitor.snapshot(printer); }
};
} // namespace

TEST_CASE("Checks start one per tick in turn with at most two running", "[SavedPrinterMonitor]")
{
    Fixture f;
    for (const char* address : {"192.0.2.21", "192.0.2.22", "192.0.2.23"}) f.store.add(octoprint(address), "");
    const auto order = f.store.list();
    REQUIRE(order.size() == 3);

    f.tick();
    REQUIRE(f.checks.started.size() == 1);
    CHECK(f.checks.started[0].printer.key() == order[0].key());
    f.tick();
    REQUIRE(f.checks.started.size() == 2);
    CHECK(f.checks.started[1].printer.key() == order[1].key());
    f.tick();
    CHECK(f.checks.started.size() == 2); // Two are already running.

    f.deliver(answered);
    f.tick();
    REQUIRE(f.checks.started.size() == 3);
    CHECK(f.checks.started[2].printer.key() == order[2].key());

    // A printer with a check in flight is skipped; answered ones wait for their cadence.
    f.deliver(answered);
    f.tick();
    CHECK(f.checks.started.size() == 3);
    f.deliver(answered);
    CHECK(f.seconds_until_check() == 30);
    CHECK(f.checks.started[3].printer.key() == order[0].key());
}

TEST_CASE("Control sessions open one per tick and only while no check runs", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto first = bambu("FIXTURE-A"), second = bambu("FIXTURE-B");
    const auto host = octoprint("192.0.2.21");
    for (const auto& printer : {first, second}) {
        f.store.add(printer, "12345678");
        f.sessions.starts[saved_printer_device_id(printer)] = SavedPrinterSessionStart::started;
    }
    f.store.add(host, "");

    f.tick();
    CHECK(f.sessions.opened == std::vector<std::string>{"FIXTURE-A"});
    CHECK(f.checks.started.empty());
    f.tick();
    CHECK(f.sessions.opened == std::vector<std::string>{"FIXTURE-A", "FIXTURE-B"});
    f.tick();
    REQUIRE(f.checks.started.size() == 1); // The host without a native adapter is checked instead.
    CHECK(f.checks.started[0].printer.key() == host.key());
    CHECK(f.status(first).state == State::connecting);

    // A lost attempt is retried after its backoff, but not while a check runs.
    f.sessions.sessions["FIXTURE-A"] = {PrinterControlState::offline};
    f.now += 10s;
    f.tick();
    CHECK(f.sessions.opened.size() == 2);
    f.deliver(answered);
    f.tick();
    CHECK(f.sessions.opened == std::vector<std::string>{"FIXTURE-A", "FIXTURE-B", "FIXTURE-A"});

    f.sessions.is_ready = false;
    f.sessions.sessions["FIXTURE-B"] = {PrinterControlState::offline};
    CHECK(f.seconds_until_open() == -1);
}

TEST_CASE("A refused check waits five minutes", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    f.store.add(printer, "");
    f.tick();
    f.deliver(refused);
    const auto status = f.status(printer);
    CHECK(status.state == State::rejected);
    CHECK(status.check.failure == PrinterLinkFailure::credentials_rejected);
    CHECK(f.seconds_until_check() == 300);
}

TEST_CASE("Failed checks back off from five seconds to a 320 second limit", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    f.store.add(printer, "");
    f.tick();
    std::vector<int> delays;
    for (int failure = 0; failure < 9; ++failure) {
        f.deliver(timed_out);
        delays.push_back(f.seconds_until_check());
    }
    CHECK(delays == std::vector<int>{5, 10, 20, 40, 80, 160, 320, 320, 320});
    // A busy printer still answered: it returns to the regular cadence.
    f.deliver(busy);
    CHECK(f.status(printer).state == State::not_ready);
    CHECK(f.seconds_until_check() == 30);
}

TEST_CASE("Failures show as checking until the third in a row", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    f.store.add(printer, "");
    f.tick();
    CHECK(f.status(printer).state == State::checking);
    CHECK(f.status(printer).check.failure == PrinterLinkFailure::none);
    std::vector<State> states;
    for (int failure = 0; failure < 3; ++failure) {
        f.deliver(timed_out);
        states.push_back(f.status(printer).state);
        f.seconds_until_check();
    }
    CHECK(states == std::vector<State>{State::checking, State::checking, State::offline});
    CHECK(f.status(printer).check.failure == PrinterLinkFailure::timeout);
}

TEST_CASE("A result is ignored when its printer changed or was forgotten during the check", "[SavedPrinterMonitor]")
{
    const auto change = GENERATE(as<std::string>{}, "address", "code", "pin", "forget");
    Fixture f;
    const auto printer = octoprint_with_serial();
    f.store.add(printer, "");
    f.tick();
    REQUIRE(f.checks.started.size() == 1);
    if (change == "address") {
        auto moved = printer;
        moved.address = "192.0.2.41";
        f.store.apply(f.store.plan_edit(printer, moved, ""));
    } else if (change == "code") {
        f.store.add(printer, "new-key");
    } else if (change == "pin") {
        f.store.record_check(printer, "AA:BB", "");
    } else {
        f.monitor.forget(printer.key());
    }
    CHECK_FALSE(f.monitor.deliver(f.checks.finish(answered)));
    const auto current = f.store.find(saved_printer_prefix + printer.key());
    REQUIRE(current);
    CHECK(f.status(*current).state == State::checking);

    // The printer is checked again at once, with what is saved now.
    f.tick();
    REQUIRE(f.checks.started.size() == 2);
    CHECK(f.checks.started[1].printer.address == current->address);
    CHECK(f.checks.started[1].code == f.store.code(*current));
    CHECK(f.checks.started[1].certificate == f.store.certificate(*current));
}

TEST_CASE("A printer seen at an unconfirmed address is still checked at its saved address", "[SavedPrinterMonitor]")
{
    Fixture f;
    const DiscoveredPrinter printer{"flashforge", "Adventurer", "Flashforge Adventurer 5M", "FIXTURE-FF", "192.0.2.50",
                                    8899, true, "Flashforge Adventurer 5M 0.4 nozzle"};
    f.store.add(printer, "check-code");
    auto sighting = printer;
    sighting.address = "192.0.2.51";
    sighting.preset.clear();
    REQUIRE(f.store.record_sighting(sighting));

    // The check carries the saved code, so it goes only where the printer is saved.
    f.tick();
    REQUIRE(f.checks.started.size() == 1);
    CHECK(f.checks.started[0].printer.address == printer.address);
    CHECK(f.checks.started[0].code == "check-code");
    f.deliver(timed_out);
    CHECK(f.seconds_until_check() == 5);
    CHECK(f.checks.started[1].printer.address == printer.address);
}

TEST_CASE("A removed printer's late result is dropped", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    f.store.add(printer, "");
    f.tick();
    f.store.remove(printer);
    f.monitor.forget(printer.key());
    CHECK_FALSE(f.monitor.deliver(f.checks.finish(answered)));
    CHECK(f.status(printer).state == State::saved);
}

TEST_CASE("A Bambu printer's first authenticated check pins its certificate", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = bambu();
    f.store.add(printer, "12345678");
    f.tick();
    REQUIRE(f.checks.started.size() == 1);
    CHECK(f.checks.started[0].certificate.empty());
    CHECK(f.monitor.deliver(f.checks.finish(answered, "AA:BB")));
    CHECK(f.store.certificate(printer) == "AA:BB");
    CHECK(f.status(printer).state == State::available);
    // The record keeps its schedule, and the next check presents the pin.
    CHECK(f.seconds_until_check() == 30);
    CHECK(f.checks.started[1].certificate == "AA:BB");
}

TEST_CASE("Only an authenticated check of an unpinned Bambu printer stores a pin", "[SavedPrinterMonitor]")
{
    // A refused Bambu check, or another vendor's successful one, presents a certificate.
    const auto refused_bambu = GENERATE(false, true);
    Fixture f;
    const auto printer = refused_bambu ? bambu() : octoprint("192.0.2.21");
    f.store.add(printer, refused_bambu ? "12345678" : "");
    f.tick();
    CHECK_FALSE(f.monitor.deliver(f.checks.finish(refused_bambu ? refused : answered, "AA:BB")));
    CHECK(f.store.certificate(printer).empty());
}

TEST_CASE("A periodic check never reports a control connection", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    const auto id = saved_printer_device_id(printer);
    f.store.add(printer, "");
    f.tick();
    for (int check = 0; check < 3; ++check) {
        f.deliver(answered);
        CHECK(f.status(printer).state == State::available);
        f.seconds_until_check();
    }
    CHECK(f.sessions.opened.empty());
    // Only status from a control connection's machine is a connection.
    f.sessions.sessions[id] = {PrinterControlState::connected};
    CHECK(f.status(printer).state == State::stale);
    f.machines.records[id] = live;
    CHECK(f.status(printer).state == State::connected);
}

TEST_CASE("Saved printer state follows one precedence", "[SavedPrinterMonitor]")
{
    struct Row
    {
        const char* name;
        std::optional<PrinterControlState> session;
        std::optional<SavedPrinterMachine> local, selected;
        std::vector<PrinterLinkResult> checks;
        bool ticked;
        State state;
        Reason reason;
    };
    using Control = PrinterControlState;
    const std::vector<PrinterLinkResult> none, ok{answered}, failing{timed_out, timed_out, timed_out};
    const auto row = GENERATE_COPY(values<Row>({
        {"never checked", {}, {}, {}, none, false, State::saved, Reason::none},
        {"first check pending", {}, {}, {}, none, true, State::checking, Reason::none},
        {"check answered", {}, {}, {}, ok, true, State::available, Reason::none},
        {"printer busy", {}, {}, {}, {busy}, true, State::not_ready, Reason::none},
        {"credentials refused", {}, {}, {}, {refused}, true, State::rejected, Reason::none},
        {"one failure", {}, {}, {}, {timed_out}, true, State::checking, Reason::none},
        {"three failures", {}, {}, {}, failing, true, State::offline, Reason::none},
        {"session opening outranks an answered check", Control::connecting, {}, {}, ok, true, State::connecting, Reason::opening_controls},
        {"session refused the code", Control::rejected, {}, {}, ok, true, State::rejected, Reason::controls_rejected},
        {"session ended", Control::offline, {}, {}, ok, true, State::offline, Reason::connection_lost},
        {"session without a machine record", Control::connected, {}, {}, ok, true, State::stale, Reason::none},
        {"session whose status stopped", Control::connected, silent, {}, ok, true, State::stale, Reason::none},
        {"session with status", Control::connected, live, {}, failing, true, State::connected, Reason::none},
        {"printer still connecting", Control::connected, joining, {}, none, false, State::connecting, Reason::machine_connecting},
        {"printing", Control::connected, printing, {}, none, false, State::printing, Reason::none},
        {"paused", Control::connected, paused, {}, none, false, State::printing, Reason::paused},
        {"session's own machine outranks the selection", Control::connected, live, silent, none, false, State::connected, Reason::none},
        {"selected machine reports status", {}, {}, live, failing, true, State::connected, Reason::none},
        {"selected machine prints through an account", {}, silent, printing, none, false, State::printing, Reason::none},
        {"selected machine without status outranks an answered check", {}, {}, silent, ok, true, State::connecting, Reason::waiting_for_status},
        {"selected machine without status defers to failures", {}, {}, silent, failing, true, State::offline, Reason::none},
        {"local machine without a session", {}, live, {}, none, false, State::connected, Reason::none},
    }));
    INFO(row.name);
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    const auto id = saved_printer_device_id(printer);
    f.store.add(printer, "");
    if (row.ticked) f.tick();
    for (std::size_t i = 0; i < row.checks.size(); ++i) {
        if (i > 0) REQUIRE(f.seconds_until_check() > 0);
        f.deliver(row.checks[i]);
    }
    if (row.session) f.sessions.sessions[id] = {*row.session, false, false, ""};
    if (row.local) f.machines.records[id] = *row.local;
    if (row.selected) {
        f.machines.selected_id = id;
        f.machines.selected_machine = *row.selected;
    }
    const auto status = f.status(printer);
    CHECK(status.state == row.state);
    CHECK(status.reason == row.reason);
    if (row.state == State::printing) {
        CHECK(status.progress == 42);
        CHECK(status.reported_job == (row.reason == Reason::paused ? "PAUSE" : "RUNNING"));
    } else if (row.state == State::connected) {
        CHECK(status.reported_job == "IDLE");
    } else {
        CHECK(status.reported_job.empty());
    }
}

TEST_CASE("Refreshing a rejected printer waits for the transfer and retries its control session once", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = bambu();
    const auto id = saved_printer_device_id(printer);
    f.store.add(printer, "12345678");
    f.sessions.starts[id] = SavedPrinterSessionStart::started;
    f.sessions.sessions[id] = {PrinterControlState::rejected, true};
    f.monitor.check_now(printer.key());
    f.tick();
    CHECK(f.sessions.expired.empty());
    f.sessions.sessions[id].deferred = false;
    f.tick();
    CHECK(f.sessions.expired == std::vector<std::string>{id});
    f.tick();
    CHECK(f.sessions.opened == std::vector<std::string>{id});
    f.sessions.sessions[id].state = PrinterControlState::rejected;
    f.tick();
    CHECK(f.sessions.expired.size() == 1);
}

TEST_CASE("Stale control sessions are retired one per tick and retried after backoff", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto first = bambu("FIXTURE-A"), second = bambu("FIXTURE-B");
    for (const auto& printer : {first, second}) {
        f.store.add(printer, "12345678");
        f.sessions.starts[saved_printer_device_id(printer)] = SavedPrinterSessionStart::started;
    }
    f.tick();
    f.tick();
    REQUIRE(f.sessions.opened.size() == 2);
    // An upload holding a session defers its retirement.
    f.sessions.sessions["FIXTURE-A"] = {PrinterControlState::connected, true, true, ""};
    f.sessions.sessions["FIXTURE-B"] = {PrinterControlState::connecting, false, true, ""};
    f.tick();
    CHECK(f.sessions.expired == std::vector<std::string>{"FIXTURE-B"});
    f.sessions.sessions["FIXTURE-A"].deferred = false;
    f.tick();
    CHECK(f.sessions.expired == std::vector<std::string>{"FIXTURE-B", "FIXTURE-A"});
    CHECK(f.machines.marked_offline == f.sessions.expired);
    CHECK(f.status(first).reason == Reason::status_stopped);
    CHECK(f.status(second).reason == Reason::attempt_timed_out);
    CHECK(f.status(second).state == State::offline);

    // Each printer made one attempt, so its replacement waits five seconds.
    f.sessions.starts.erase("FIXTURE-B");
    CHECK(f.seconds_until_open() == 5);
    CHECK(f.sessions.opened.back() == "FIXTURE-A");
}

TEST_CASE("Control attempts back off until fresh status clears their failures", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = bambu();
    const std::string id = "FIXTURE-BAMBU";
    f.store.add(printer, "12345678");
    f.sessions.starts[id] = SavedPrinterSessionStart::failed;
    f.tick();
    CHECK(f.status(printer).state == State::offline);
    CHECK(f.status(printer).reason == Reason::connect_failed);
    CHECK(f.seconds_until_open() == 5);
    f.sessions.starts[id] = SavedPrinterSessionStart::started;
    CHECK(f.seconds_until_open() == 10);
    CHECK(f.status(printer).reason == Reason::opening_controls);

    f.sessions.sessions[id].state = PrinterControlState::connected;
    f.machines.records[id] = live;
    f.now += 60s;
    f.tick();
    CHECK(f.status(printer).state == State::connected);
    // After a later loss, the overdue retry runs at once and the next waits five seconds.
    f.sessions.starts[id] = SavedPrinterSessionStart::failed;
    f.sessions.sessions[id].state = PrinterControlState::offline;
    f.machines.records.erase(id);
    CHECK(f.seconds_until_open() == 1);
    CHECK(f.seconds_until_open() == 5);
}

TEST_CASE("Control diagnostics report a lost connection once without private details", "[SavedPrinterMonitor]")
{
    struct LogCapture {
        std::ostringstream stream;
        decltype(boost::log::add_console_log(stream)) sink = boost::log::add_console_log(stream);
        ~LogCapture() { boost::log::core::get()->remove_sink(sink); }
    } log;

    Fixture f;
    const auto printer = bambu();
    const auto id = saved_printer_device_id(printer);
    f.store.add(printer, "12345678");
    f.sessions.starts[id] = SavedPrinterSessionStart::started;
    f.tick();
    f.sessions.sessions[id].state = PrinterControlState::connected;
    f.machines.records[id] = live;
    f.tick();

    f.sessions.sessions[id] = {PrinterControlState::offline, false, false, "raw-secret-from-sdk"};
    f.machines.records.erase(id);
    f.tick();
    const auto lost = log.stream.str();
    CHECK(lost.find("printer=1 family=bambu control=connection_lost reason=unspecified") != std::string::npos);
    CHECK(lost.find(printer.name) == std::string::npos);
    CHECK(lost.find(printer.address) == std::string::npos);
    CHECK(lost.find(printer.serial) == std::string::npos);
    CHECK(lost.find("12345678") == std::string::npos);
    CHECK(lost.find("raw-secret-from-sdk") == std::string::npos);

    f.now += 1s;
    f.tick();
    CHECK(log.stream.str() == lost);
}

TEST_CASE("Reconnect checks again at once without resetting the backoff", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    f.store.add(printer, "");
    f.tick();
    f.deliver(refused);
    f.monitor.check_now(printer.key());
    CHECK(f.status(printer).state == State::checking);
    f.tick();
    REQUIRE(f.checks.started.size() == 2);
    f.deliver(timed_out);
    CHECK(f.seconds_until_check() == 10); // The refusal was the first failure.
}

TEST_CASE("A cancelled check releases its printer without changing its state", "[SavedPrinterMonitor]")
{
    Fixture f;
    const auto printer = octoprint("192.0.2.21");
    f.store.add(printer, "");
    f.tick();
    f.deliver(answered);
    REQUIRE(f.seconds_until_check() == 30);
    CHECK_FALSE(f.monitor.deliver(f.checks.finish(cancelled)));
    CHECK(f.status(printer).state == State::available);
    f.tick();
    CHECK(f.checks.started.size() == 3);
}
