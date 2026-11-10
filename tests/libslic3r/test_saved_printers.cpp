#include <catch2/catch_test_macros.hpp>
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/SavedPrinters.hpp"
#include <map>
#include <string>

using namespace Slic3r;

namespace {
// Addresses come from the documentation range; nothing here opens a socket.
DiscoveredPrinter bambu()
{
    return {"bambu", "Workshop", "N2S", "FIXTURE-BAMBU", "192.0.2.10", 8883, true, "Bambu Lab A1 0.4 nozzle"};
}
DiscoveredPrinter moonraker()
{
    return {"moonraker", "Voron", "", "", "192.0.2.20", 7125, true, "Voron 2.4 350 0.4 nozzle"};
}
DiscoveredPrinter elegoo()
{
    return {"elegoo", "Carbon", "Elegoo Centauri Carbon 2", "FIXTURE-CC2", "192.0.2.30", 0, true,
            "Elegoo Centauri Carbon 2 0.4 nozzle"};
}
std::map<std::string, std::string> section(const AppConfig& config, const std::string& name)
{
    return config.has_section(name) ? config.get_section(name) : std::map<std::string, std::string>{};
}
bool contains(const std::string& text, const std::string& secret) { return text.find(secret) != std::string::npos; }
} // namespace

TEST_CASE("Saved printers keep each local section through a reopen", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto printer = bambu(), panel = elegoo();
    const auto added = printers.add(printer, "12345678");
    printers.record_check(printer, "AA:BB:CC", "");
    printers.add(panel, "");
    printers.select(printer.key());

    // Existing installations read these sections and formats unchanged.
    CHECK(config.get("scanned_printers", printer.key()) == printer.serialize());
    CHECK(config.get("scanned_printer_codes", printer.key()) == "12345678");
    CHECK(config.get("scanned_printer_certificates", printer.key()) == "AA:BB:CC");
    CHECK(config.get("dev_sn", saved_printer_device_id(panel)) == "FIXTURE-CC2");
    CHECK(config.get("last_scanned_printer") == printer.key());

    AppConfig reopened = config;
    SavedPrinters restored(reopened);
    REQUIRE(restored.list().size() == 2);
    CHECK(restored.code(printer) == "12345678");
    CHECK(restored.certificate(printer) == "AA:BB:CC");
    CHECK(restored.panel_serial(panel) == "FIXTURE-CC2");
    CHECK(restored.last_selected() == printer.key());
    CHECK(restored.destination(printer) == added.destination);
}

TEST_CASE("Destinations resolve by local key and portable identity", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto serial = bambu(), address = moonraker();
    printers.add(serial, "12345678");
    printers.add(address, "");

    // A serial identifies the printer; an address-only key gets a random portable ID.
    const auto serial_destination = printers.destination(serial);
    CHECK(serial_destination == saved_printer_prefix + serial.key());
    const auto address_destination = printers.destination(address);
    CHECK(address_destination.rfind("scanned-id:", 0) == 0);
    CHECK_FALSE(contains(address_destination, address.address));

    for (const auto& destination : {serial_destination, address_destination, saved_printer_prefix + address.key()}) {
        const auto found = printers.find(destination);
        REQUIRE(found);
        CHECK(printers.destination(*found) == printers.destination(destination == serial_destination ? serial : address));
    }
    CHECK_FALSE(printers.find("scanned-id:00000000-0000-0000-0000-000000000000"));
    CHECK_FALSE(printers.find(saved_printer_prefix + std::string("moonraker:192.0.2.99:7125")));
    CHECK(printers.destination_for_device(saved_printer_device_id(address)) == address_destination);
    // A native device that is not saved keeps a local alias for its own ID.
    const auto native = printers.destination_for_device("192.0.2.50");
    CHECK(local_printer_destination(native, config) == "192.0.2.50");
}

TEST_CASE("A destination names its printer's native device", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto serial = bambu(), address = moonraker();
    printers.add(serial, "12345678");
    printers.add(address, "");

    // A serial-family printer is its serial, never its address; a host family is its host and port.
    CHECK(printers.device_for_destination(printers.destination(serial)) == "FIXTURE-BAMBU");
    CHECK(printers.device_for_destination(printers.destination(address)) == saved_printer_device_id(address));
    CHECK(printers.device_for_destination(saved_printer_prefix + address.key()) == saved_printer_device_id(address));
    // A native device that is not saved is reached through its local alias.
    CHECK(printers.device_for_destination(printers.destination_for_device("FIXTURE-NATIVE")) == "FIXTURE-NATIVE");
    // A printer that is not saved here names no device, so nothing can stand in for it.
    CHECK(printers.device_for_destination(saved_printer_prefix + std::string("moonraker:192.0.2.99:7125")).empty());
    CHECK(printers.device_for_destination("scanned-id:00000000-0000-0000-0000-000000000000").empty());
    CHECK(printers.device_for_destination("").empty());
}

TEST_CASE("Adding a printer saves its code, panel serial and selection", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto printer = elegoo();
    const auto added = printers.add(printer, "code-one");
    CHECK(added.reconnect);
    CHECK(added.destination == printers.destination(printer));
    CHECK(printers.code(printer) == "code-one");
    CHECK(printers.panel_serial(printer) == printer.serial);
    CHECK(printers.last_selected() == printer.key());

    printers.record_check(printer, "AA:BB", "");
    SECTION("Adding again without a code keeps the code and certificate")
    {
        CHECK_FALSE(printers.add(printer, "").reconnect);
        CHECK(printers.code(printer) == "code-one");
        CHECK(printers.certificate(printer) == "AA:BB");
    }
    SECTION("Entering a code trusts the next certificate")
    {
        CHECK(printers.add(printer, "code-two").reconnect);
        CHECK(printers.code(printer) == "code-two");
        CHECK(printers.certificate(printer).empty());
    }
    REQUIRE(printers.list().size() == 1);
}

TEST_CASE("An address edit keeps the certificate pin and the old alias", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto current = moonraker();
    printers.add(current, "api-key");
    printers.record_check(current, "AA:BB", "");
    const auto destination = printers.destination(current);

    auto updated = current;
    updated.address = "192.0.2.21";
    const auto edit = printers.plan_edit(current, updated, "");
    REQUIRE(edit.error == SavedPrinterEdit::Error::none);
    CHECK(edit.destination == destination);
    CHECK(edit.reconnect);
    CHECK(edit.certificate_kept);
    printers.apply(edit);

    REQUIRE(updated.key() != current.key());
    REQUIRE(printers.list().size() == 1);
    CHECK(printers.list().front().address == "192.0.2.21");
    CHECK(printers.certificate(updated) == "AA:BB");
    CHECK(printers.code(updated) == "api-key");
    CHECK(printers.certificate(current).empty());
    CHECK(printers.code(current).empty());
    CHECK(printers.destination(updated) == destination);
    CHECK(printers.destination(current) == destination);
    const auto found = printers.find(destination);
    REQUIRE(found);
    CHECK(found->address == "192.0.2.21");
    CHECK(printers.last_selected() == updated.key());
}

TEST_CASE("A new identity or access code drops the certificate pin", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto current = bambu();
    printers.add(current, "12345678");
    printers.record_check(current, "AA:BB", "");

    auto updated = current;
    std::string code;
    SECTION("Serial") { updated.serial = "FIXTURE-REPLACED"; }
    SECTION("Connection type") { updated.vendor = "moonraker"; updated.identity_key = current.key(); updated.port = 7125; }
    SECTION("Access code") { code = "87654321"; }
    const auto edit = printers.plan_edit(current, updated, code);
    REQUIRE(edit.error == SavedPrinterEdit::Error::none);
    CHECK(edit.reconnect);
    CHECK_FALSE(edit.certificate_kept);
    printers.apply(edit);
    CHECK(printers.certificate(updated).empty());
    CHECK(printers.code(updated) == (code.empty() ? "12345678" : code));
}

TEST_CASE("A device ID change reports the previous native device", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    auto current = moonraker();
    SECTION("An address-based device ID changes with the address")
    {
        printers.add(current, "");
        BBLocalMachine machine;
        machine.dev_id = saved_printer_device_id(current);
        config.update_local_machine(machine);
        auto updated = current;
        updated.address = "192.0.2.22";
        const auto edit = printers.plan_edit(current, updated, "");
        CHECK(edit.forget_device_id == "192.0.2.20:7125");
        printers.apply(edit);
        CHECK(config.get_local_machines().count("192.0.2.20:7125") == 0);
    }
    SECTION("A name change keeps the device ID")
    {
        printers.add(current, "");
        auto updated = current;
        updated.name = "Renamed";
        const auto edit = printers.plan_edit(current, updated, "");
        CHECK(edit.forget_device_id.empty());
        CHECK_FALSE(edit.reconnect);
    }
    SECTION("A Bambu address change keeps its serial device ID")
    {
        current = bambu();
        printers.add(current, "12345678");
        auto updated = current;
        updated.address = "192.0.2.11";
        CHECK(printers.plan_edit(current, updated, "").forget_device_id.empty());
    }
}

TEST_CASE("Invalid and duplicate edits write nothing", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto current = bambu(), other = moonraker();
    printers.add(current, "12345678");
    printers.add(other, "");
    const auto before = section(config, "scanned_printers");

    auto updated = current;
    auto error = SavedPrinterEdit::Error::invalid;
    std::string code;
    SECTION("Empty name") { updated.name.clear(); }
    SECTION("Invalid address") { updated.address = "not-an-address"; }
    SECTION("Short Bambu code") { code = "1234"; }
    SECTION("Bambu without a serial") { updated.serial.clear(); }
    SECTION("Another saved printer's address")
    {
        updated = other;
        updated.name = "Copy";
        error = SavedPrinterEdit::Error::duplicate;
    }
    const auto edit = printers.plan_edit(current, updated, code);
    CHECK(edit.error == error);
    printers.apply(edit);
    CHECK(section(config, "scanned_printers") == before);
    CHECK(printers.code(current) == "12345678");
}

TEST_CASE("Removing a printer forgets its local data and reports its destination", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto printer = moonraker();
    const auto destination = printers.add(printer, "api-key").destination;
    printers.record_check(printer, "AA:BB", "");
    BBLocalMachine machine;
    machine.dev_id = saved_printer_device_id(printer);
    config.update_local_machine(machine);

    CHECK(printers.remove(printer) == destination);
    CHECK(printers.list().empty());
    CHECK_FALSE(printers.find(destination));
    CHECK(printers.code(printer).empty());
    CHECK(printers.certificate(printer).empty());
    CHECK(config.get_local_machines().empty());
    // Adding it again keeps the identity its projects remember.
    CHECK(printers.add(printer, "").destination == destination);
}

TEST_CASE("Codes and certificate pins stay out of project identifiers", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const std::string code = "SECRET01", pin = "PIN:FINGERPRINT";
    for (const auto& printer : {bambu(), moonraker(), elegoo()}) {
        const auto destination = printers.add(printer, code).destination;
        printers.record_check(printer, pin, "");
        CHECK_FALSE(contains(destination, code));
        CHECK_FALSE(contains(destination, pin));
        const auto found = printers.find(destination);
        REQUIRE(found);
        CHECK_FALSE(contains(found->serialize(), code));
        CHECK_FALSE(contains(found->serialize(), pin));
    }
    for (const auto* name : {"scanned_printers", "scanned_printer_destinations"})
        for (const auto& entry : section(config, name)) {
            CHECK_FALSE(contains(entry.first + entry.second, code));
            CHECK_FALSE(contains(entry.first + entry.second, pin));
        }
}

TEST_CASE("Discovery at a new address repairs an added printer", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto printer = bambu();
    const auto destination = printers.add(printer, "12345678").destination;
    printers.record_check(printer, "AA:BB", "");

    auto sighting = printer;
    sighting.address = "192.0.2.40";
    sighting.preset.clear(); // Discovery never chooses a profile.
    CHECK(printers.repair_address(sighting));
    REQUIRE(printers.list().size() == 1);
    CHECK(printers.list().front().address == "192.0.2.40");
    CHECK(printers.list().front().preset == printer.preset);
    CHECK(printers.code(printer) == "12345678");
    CHECK(printers.certificate(printer) == "AA:BB");
    CHECK(printers.destination(printers.list().front()) == destination);

    const auto before = section(config, "scanned_printers");
    auto unknown = moonraker();
    unknown.preset.clear();
    CHECK_FALSE(printers.repair_address(unknown));
    CHECK(section(config, "scanned_printers") == before);
}

TEST_CASE("Preset repair runs once for each stored change", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    printers.add(moonraker(), "");
    int calls = 0;
    const auto repair = [&calls](DiscoveredPrinter& printer) {
        ++calls;
        if (printer.preset == "Corrected") return false;
        printer.preset = "Corrected";
        return true;
    };
    CHECK(printers.repair_presets(repair));
    CHECK(printers.list().front().preset == "Corrected");
    CHECK(calls == 1);
    CHECK_FALSE(printers.repair_presets(repair));
    CHECK(calls == 1);
    printers.add(bambu(), "12345678");
    CHECK(printers.repair_presets(repair));
    CHECK(calls == 3);
}
