#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SavedPrinters.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/BBLPrinterAgent.hpp"
#include "slic3r/Utils/ControlTarget.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/MoonrakerPrinterAgent.hpp"
#include "slic3r/Utils/SavedPrinterConnection.hpp"

#include <string>
#include <utility>

using namespace Slic3r;

namespace {
// In memory only: no test here opens a socket, starts a worker or loads a vendor library.
// Addresses come from the documentation ranges.
struct FakePrepare final : ControlTarget::Prepare
{
    DynamicPrintConfig preset;
    std::string selected = "PREPARE-SERIAL";
    bool loaded = true;
    const DynamicPrintConfig* config() const override { return loaded ? &preset : nullptr; }
    std::string selected_device() const override { return selected; }
};

DynamicPrintConfig connection(const std::string& host, const std::string& port = {})
{
    DynamicPrintConfig config;
    config.set_key_value("print_host", new ConfigOptionString(host));
    config.set_key_value("printhost_port", new ConfigOptionString(port));
    return config;
}
} // namespace

TEST_CASE("Inspecting a saved printer reads its own configuration and device, never Prepare's", "[ControlTarget]")
{
    FakePrepare prepare;
    prepare.preset = connection("192.0.2.20:7125");
    ControlTarget target(prepare);

    target.inspect(connection("192.0.2.30:7125"), "192.0.2.30:7125");
    CHECK(target.inspecting());
    REQUIRE(target.config() != nullptr);
    CHECK(target.config() != &prepare.preset);
    CHECK(target.config()->opt_string("print_host") == "192.0.2.30:7125");
    CHECK(target.device_id(false) == "192.0.2.30:7125");
    CHECK(target.device_id(true) == "192.0.2.30:7125");

    // Later Prepare edits and a missing preset do not reach the inspected printer.
    prepare.preset.set_key_value("print_host", new ConfigOptionString("192.0.2.21"));
    prepare.selected = "OTHER-SERIAL";
    prepare.loaded = false;
    REQUIRE(target.config() != nullptr);
    CHECK(target.config()->opt_string("print_host") == "192.0.2.30:7125");
    CHECK(target.device_id(true) == "192.0.2.30:7125");

    // Selecting another saved printer replaces the inspected one.
    target.inspect(connection("192.0.2.31:7125"), "192.0.2.31:7125");
    CHECK(target.config()->opt_string("print_host") == "192.0.2.31:7125");
    CHECK(target.device_id(false) == "192.0.2.31:7125");
}

TEST_CASE("Stopping inspection returns monitoring to Prepare's destination", "[ControlTarget]")
{
    FakePrepare prepare;
    prepare.preset = connection("http://192.0.2.20:80/printer", "7125");
    ControlTarget target(prepare);
    target.inspect(connection("192.0.2.30:7125"), "192.0.2.30:7125");

    target.stop();
    CHECK_FALSE(target.inspecting());
    CHECK(target.config() == &prepare.preset);
    // Prepare's print host and separate port name the device; a Bambu preset has
    // no print host, so the printer chooser's selection names it.
    CHECK(target.device_id(false) == "192.0.2.20:7125");
    CHECK(target.device_id(true) == "PREPARE-SERIAL");

    prepare.loaded = false;
    CHECK(target.config() == nullptr);
    CHECK(target.device_id(false).empty());
}

TEST_CASE("Selection and status reach Prepare only while monitoring follows it", "[ControlTarget]")
{
    FakePrepare prepare;
    prepare.preset = connection("192.0.2.20:7125");
    ControlTarget target(prepare);
    CHECK(target.updates_prepare());

    target.inspect(connection("192.0.2.30:7125"), "192.0.2.30:7125");
    CHECK_FALSE(target.updates_prepare());

    target.stop();
    CHECK(target.updates_prepare());
}

TEST_CASE("Returning from device detail suppresses Prepare updates until its printer is restored", "[ControlTarget]")
{
    FakePrepare prepare;
    prepare.preset = connection("192.0.2.20:7125");
    ControlTarget target(prepare);

    for (const auto* inspected : {"192.0.2.30:7125", "192.0.2.31:7125", "192.0.2.30:7125"}) {
        target.inspect(connection(inspected), inspected);
        target.restore_prepare([&] {
            CHECK_FALSE(target.updates_prepare());
            CHECK(target.config() == &prepare.preset);
            CHECK(target.device_id(false) == "192.0.2.20:7125");
        });
        CHECK(target.updates_prepare());
    }
}

TEST_CASE("A print host's device ID drops its scheme and path and takes a separate port", "[ControlTarget]")
{
    CHECK(print_host_device_id("192.0.2.20") == "192.0.2.20");
    CHECK(print_host_device_id("http://192.0.2.20/printer") == "192.0.2.20");
    CHECK(print_host_device_id("https://printer.example:7130/") == "printer.example:7130");
    CHECK(print_host_device_id("192.0.2.20:80", "7125") == "192.0.2.20:7125");
    CHECK(print_host_device_id("[2001:db8::10]:8088") == "[2001:db8::10]:8088");
    CHECK(MachineObject::dev_id_from_address("http://192.0.2.20:80/printer", "7125") == "192.0.2.20:7125");
}

TEST_CASE("Every saved printer form keeps one device ID for inspection, Prepare and its machine record", "[ControlTarget]")
{
    const auto [printer, expected] = GENERATE(
        std::pair<DiscoveredPrinter, std::string>{{"bambu", "A1", "N2S", "FIXTURE-BAMBU", "192.0.2.10", 0, true, "A1"}, "FIXTURE-BAMBU"},
        std::pair<DiscoveredPrinter, std::string>{{"moonraker", "K", "", "", "192.0.2.11", 0, true, "K"}, "192.0.2.11:7125"},
        std::pair<DiscoveredPrinter, std::string>{{"moonraker", "K", "", "", "192.0.2.11", 7130, true, "K"}, "192.0.2.11:7130"},
        std::pair<DiscoveredPrinter, std::string>{{"moonraker", "K", "", "", "2001:db8::11", 0, true, "K"}, "[2001:db8::11]:7125"},
        std::pair<DiscoveredPrinter, std::string>{{"snapmaker", "U1", "", "", "192.0.2.12", 80, true, "U1"}, "192.0.2.12:7125"},
        std::pair<DiscoveredPrinter, std::string>{{"creality", "i7", "", "", "192.0.2.13", 0, true, "i7"}, "192.0.2.13"},
        std::pair<DiscoveredPrinter, std::string>{{"elegoo", "CC", "", "", "192.0.2.14", 80, true, "CC"}, "192.0.2.14"},
        std::pair<DiscoveredPrinter, std::string>{{"elegoo", "CC2", "", "", "2001:db8::14", 8088, true, "CC2"}, "[2001:db8::14]:8088"},
        std::pair<DiscoveredPrinter, std::string>{{"octoprint", "O", "", "", "192.0.2.15", 80, true, "O"}, "192.0.2.15"},
        std::pair<DiscoveredPrinter, std::string>{{"octoprint", "O", "", "", "192.0.2.15", 5000, true, "O"}, "192.0.2.15:5000"},
        std::pair<DiscoveredPrinter, std::string>{{"octoprint", "O", "", "", "2001:db8::15", 80, true, "O"}, "2001:db8::15"},
        std::pair<DiscoveredPrinter, std::string>{{"flashforge", "5M", "", "FIXTURE-FF", "192.0.2.16", 8899, true, "5M"}, "192.0.2.16"});
    CAPTURE(printer.vendor, printer.address, printer.port);
    const auto id = saved_printer_device_id(printer);
    CHECK(id == expected);

    // Devices inspects, and Prepare assigns, the profile with this saved connection applied.
    DynamicPrintConfig applied;
    apply_saved_printer_connection(printer, "fixture-code", applied);
    const bool bambu = applied.opt_string("printer_agent") == "bbl";
    CHECK(bambu == (printer.vendor == "bambu"));
    if (!bambu) {
        CHECK(MachineObject::dev_id_from_address(applied.opt_string("print_host"), applied.opt_string("printhost_port")) == id);
    }

    FakePrepare prepare;
    prepare.preset = applied;
    prepare.selected = bambu ? id : "OTHER-SERIAL"; // Assigning a saved Bambu printer selects its serial.
    ControlTarget target(prepare);
    CHECK(target.device_id(bambu) == id);
    target.inspect(applied, id);
    CHECK(target.device_id(bambu) == id);
}

TEST_CASE("Saved sessions use the transport's LAN username and a nonempty access code", "[ControlTarget]")
{
    CHECK(lan_access_code("") == "88888888");
    CHECK(lan_access_code("fixture-code") == "fixture-code");
    // Saved Bambu sessions run in BBLPrinterAgent-derived workers; Moonraker-family ones have no fixed user.
    CHECK(BBLPrinterAgent().default_lan_username() == "bblp");
    CHECK(MoonrakerPrinterAgent("").default_lan_username().empty());
}
