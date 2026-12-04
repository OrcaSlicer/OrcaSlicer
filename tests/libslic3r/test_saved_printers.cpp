#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/SavedPrinters.hpp"
#include <map>
#include <optional>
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
DiscoveredPrinter flashforge()
{
    return {"flashforge", "Adventurer", "Flashforge Adventurer 5M", "FIXTURE-FF", "192.0.2.50", 8899, true,
            "Flashforge Adventurer 5M 0.4 nozzle"};
}
// What discovery reports for a saved printer: its identity at an address, never a profile.
DiscoveredPrinter moved(DiscoveredPrinter printer, const std::string& address)
{
    printer.address = address;
    printer.preset.clear();
    return printer;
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

TEST_CASE("A sighting at another address changes nothing saved and leaves the address pending", "[SavedPrinters]")
{
    auto printer = GENERATE(bambu(), flashforge(), elegoo());
    AppConfig config;
    SavedPrinters printers(config);
    printer.name = "Named by the user";
    const auto destination = printers.add(printer, "12345678").destination;
    const auto before = section(config, "scanned_printers");

    // Anyone on the network can answer with a saved printer's serial.
    auto sighting = moved(printer, "192.0.2.99");
    sighting.name = "Name the reply carries";
    sighting.local_control = false;
    CHECK(printers.record_sighting(sighting));
    CHECK_FALSE(printers.record_sighting(sighting)); // Repeating it changes nothing.

    CHECK(section(config, "scanned_printers") == before);
    REQUIRE(printers.list().size() == 1);
    CHECK(printers.list().front().address == printer.address);
    CHECK(printers.list().front().name == "Named by the user");
    CHECK(printers.list().front().local_control);
    CHECK(printers.code(printer) == "12345678");
    CHECK(printers.destination(printers.list().front()) == destination);
    const auto pending = printers.pending_address(printer);
    REQUIRE(pending);
    CHECK(*pending == "192.0.2.99");

    // Seen at its saved address again, nothing is pending.
    CHECK(printers.record_sighting(moved(printer, printer.address)));
    CHECK_FALSE(printers.pending_address(printer));
    CHECK(section(config, "scanned_printers") == before);
}

TEST_CASE("A sighting at the saved address refreshes only the setup the printer reports", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    auto printer = bambu();
    printer.name = "Named by the user";
    printer.lan_mode = true;
    printer.access_code_required = true;
    const auto destination = printers.add(printer, "12345678").destination;

    // LAN-only mode was switched off on the printer, which also renamed itself.
    auto sighting = moved(printer, printer.address);
    sighting.name = "Name the reply carries";
    sighting.model = "Model the reply carries";
    sighting.local_control = false;
    sighting.lan_mode = false;
    sighting.access_code_required = std::nullopt;
    CHECK(printers.record_sighting(sighting));
    CHECK_FALSE(printers.record_sighting(sighting));

    auto expected = printer;
    expected.local_control = false;
    expected.lan_mode = false;
    expected.access_code_required = std::nullopt;
    REQUIRE(printers.list().size() == 1);
    const auto saved = printers.list().front();
    CHECK(saved.serialize() == expected.serialize());
    CHECK(printers.code(saved) == "12345678");
    CHECK(printers.destination(saved) == destination);
    CHECK_FALSE(printers.pending_address(saved));

    // Switching it back on is seen at the next scan.
    CHECK(printers.record_sighting(moved(printer, printer.address)));
    CHECK(printers.list().front().serialize() == printer.serialize());
}

TEST_CASE("A sighting of a printer that is not saved proposes nothing", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    printers.add(bambu(), "12345678");
    const auto before = section(config, "scanned_printers");
    auto unknown = moved(moonraker(), "192.0.2.21");
    CHECK_FALSE(printers.record_sighting(unknown));
    CHECK_FALSE(printers.pending_address(unknown));
    unknown = moved(bambu(), "192.0.2.40");
    unknown.serial = "FIXTURE-OTHER";
    CHECK_FALSE(printers.record_sighting(unknown));
    CHECK(section(config, "scanned_printers") == before);
}

TEST_CASE("A Bambu camera can use only the saved LAN connection for its cloud serial", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    auto other_vendor = elegoo();
    const auto printer = bambu();
    other_vendor.serial = printer.serial;
    printers.add(other_vendor, "87654321");
    CHECK_FALSE(printers.bambu_lan_connection(printer.serial));

    printers.add(printer, "");
    CHECK_FALSE(printers.bambu_lan_connection(printer.serial));
    printers.add(printer, "12345678");
    CHECK_FALSE(printers.bambu_lan_connection("another-bambu-serial"));
    REQUIRE(printers.record_sighting(moved(printer, "192.0.2.40")));

    const auto connection = printers.bambu_lan_connection(printer.serial);
    REQUIRE(connection);
    CHECK(connection->address == printer.address);
    CHECK(connection->access_code == "12345678");
}

TEST_CASE("A confirmed new address replaces only the saved address", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    auto printer = bambu();
    printer.name = "Named by the user";
    const auto destination = printers.add(printer, "12345678").destination;
    printers.record_check(printer, "AA:BB", "");
    auto sighting = moved(printer, "192.0.2.40");
    sighting.name = "Name the reply carries";
    REQUIRE(printers.record_sighting(sighting));

    const auto change = printers.plan_confirmed_address(printer, "192.0.2.40");
    REQUIRE(change.error == SavedPrinterEdit::Error::none);
    CHECK(change.destination == destination);
    CHECK(change.reconnect);
    CHECK(change.certificate_kept);
    printers.apply(change);

    auto expected = printer;
    expected.address = "192.0.2.40";
    REQUIRE(printers.list().size() == 1);
    const auto saved = printers.list().front();
    CHECK(saved.serialize() == expected.serialize());
    CHECK(saved.name == "Named by the user");
    CHECK(printers.code(saved) == "12345678");
    CHECK(printers.certificate(saved) == "AA:BB");
    CHECK(printers.destination(saved) == destination);
    CHECK_FALSE(printers.pending_address(saved));
}

TEST_CASE("Only the pending address the user was shown can be confirmed", "[SavedPrinters]")
{
    AppConfig config;
    SavedPrinters printers(config);
    const auto printer = flashforge();
    printers.add(printer, "12345678");
    CHECK(printers.plan_confirmed_address(printer, "192.0.2.51").error == SavedPrinterEdit::Error::invalid);

    // The user is shown 192.0.2.51; another device then claims the serial from 192.0.2.52.
    REQUIRE(printers.record_sighting(moved(printer, "192.0.2.51")));
    REQUIRE(printers.record_sighting(moved(printer, "192.0.2.52")));
    CHECK(printers.plan_confirmed_address(printer, "192.0.2.51").error == SavedPrinterEdit::Error::invalid);
    CHECK(printers.list().front().address == printer.address);

    // A sighting at the saved address withdraws what was shown as well.
    REQUIRE(printers.record_sighting(moved(printer, printer.address)));
    CHECK(printers.plan_confirmed_address(printer, "192.0.2.52").error == SavedPrinterEdit::Error::invalid);

    REQUIRE(printers.record_sighting(moved(printer, "192.0.2.52")));
    const auto change = printers.plan_confirmed_address(printer, "192.0.2.52");
    REQUIRE(change.error == SavedPrinterEdit::Error::none);
    CHECK(change.updated.address == "192.0.2.52");
}

TEST_CASE("Adding, editing or removing a printer withdraws its pending address", "[SavedPrinters]")
{
    const auto action = GENERATE(as<std::string>{}, "add", "edit", "remove");
    AppConfig config;
    SavedPrinters printers(config);
    const auto printer = flashforge();
    printers.add(printer, "");
    REQUIRE(printers.record_sighting(moved(printer, "192.0.2.51")));
    if (action == "add") {
        printers.add(printer, ""); // The user kept the saved address.
    } else if (action == "edit") {
        auto renamed = printer;
        renamed.name = "Renamed";
        printers.apply(printers.plan_edit(printer, renamed, ""));
    } else {
        printers.remove(printer);
    }
    CHECK_FALSE(printers.pending_address(printer));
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
