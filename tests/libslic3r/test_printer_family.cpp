#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PrinterFamily.hpp"
#include "libslic3r/SavedPrinters.hpp"
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {
DiscoveredPrinter printer(const std::string& vendor, const std::string& address = "192.0.2.10", unsigned port = 0)
{
    return {vendor, "Workshop", "fixture-model", "fixture-serial", address, port, true, "fixture-preset"};
}
} // namespace

TEST_CASE("Connection choices list every family in their saved order and wording", "[PrinterFamily]")
{
    const std::vector<std::pair<std::string, std::string>> expected{
        {"bambu", "Bambu Lab"}, {"snapmaker", "Snapmaker"}, {"flashforge", "Flashforge"}, {"creality", "Creality"},
        {"moonraker", "Klipper / Moonraker"}, {"octoprint", "OctoPrint"}, {"elegoo", "Elegoo Centauri"},
        {"prusa", "PrusaLink"}};
    const auto& families = printer_families();
    REQUIRE(families.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        CAPTURE(i);
        CHECK(families[i].id == expected[i].first);
        CHECK(families[i].label == expected[i].second);
        CHECK(find_printer_family(expected[i].first) == &families[i]);
        CHECK(&printer_family(expected[i].first) == &families[i]);
    }
}

TEST_CASE("Each family keeps its native agent, print host and monitoring views", "[PrinterFamily]")
{
    struct Expected { const char* id; const char* agent; PrintHostType host; unsigned views; PrinterWebsite website; };
    for (const auto& e : {Expected{"bambu", "bbl", htOctoPrint, 4, PrinterWebsite::none},
                          Expected{"snapmaker", "snapmaker", htMoonraker, 1, PrinterWebsite::address},
                          Expected{"flashforge", "orca", htFlashforge, 1, PrinterWebsite::none},
                          Expected{"creality", "crealityprint", htCrealityPrint, 1, PrinterWebsite::address},
                          Expected{"moonraker", "moonraker", htMoonraker, 1, PrinterWebsite::address},
                          Expected{"octoprint", "orca", htOctoPrint, 1, PrinterWebsite::device_id},
                          Expected{"elegoo", "orca", htElegooLink, 1, PrinterWebsite::print_host},
                          Expected{"prusa", "orca", htPrusaLink, 1, PrinterWebsite::device_id}}) {
        CAPTURE(e.id);
        const auto& family = printer_family(e.id);
        CHECK(family.agent == std::string(e.agent));
        CHECK(family.host_type == e.host);
        CHECK(family.native_views == e.views);
        CHECK(family.website == e.website);
    }
}

TEST_CASE("Service ports use a saved port only where the family accepts one", "[PrinterFamily]")
{
    struct Expected { const char* id; unsigned default_port; unsigned custom; };
    for (const auto& e : {Expected{"bambu", 8883, 9000}, Expected{"snapmaker", 7125, 7125},
                          Expected{"flashforge", 8898, 8898}, Expected{"creality", 80, 80},
                          Expected{"moonraker", 7125, 9000}, Expected{"octoprint", 80, 9000}, Expected{"elegoo", 80, 9000}}) {
        CAPTURE(e.id);
        const auto& family = printer_family(e.id);
        CHECK(family.port(0) == e.default_port);
        CHECK(family.port(9000) == e.custom);
    }
    // Only plain HTTP families leave their own port 80 out; a saved 80 elsewhere stays explicit.
    CHECK(printer_family("octoprint").implies(80));
    CHECK_FALSE(printer_family("octoprint").implies(5000));
    CHECK_FALSE(printer_family("moonraker").implies(80));
    CHECK_FALSE(printer_family("flashforge").implies(8898));
}

TEST_CASE("Native device IDs keep each family's form", "[PrinterFamily]")
{
    struct Expected { const char* vendor; const char* address; unsigned port; const char* id; };
    for (const auto& e : {Expected{"bambu", "192.0.2.10", 8883, "fixture-serial"},
                          Expected{"snapmaker", "192.0.2.10", 0, "192.0.2.10:7125"},
                          Expected{"snapmaker", "192.0.2.10", 80, "192.0.2.10:7125"},
                          Expected{"snapmaker", "2001:db8::10", 0, "[2001:db8::10]:7125"},
                          Expected{"flashforge", "192.0.2.10", 8899, "192.0.2.10"},
                          Expected{"flashforge", "2001:db8::10", 0, "2001:db8::10"},
                          Expected{"creality", "192.0.2.10", 8080, "192.0.2.10"},
                          Expected{"moonraker", "192.0.2.10", 0, "192.0.2.10:7125"},
                          Expected{"moonraker", "192.0.2.10", 80, "192.0.2.10:80"},
                          Expected{"moonraker", "2001:db8::10", 7130, "[2001:db8::10]:7130"},
                          Expected{"octoprint", "192.0.2.10", 0, "192.0.2.10"},
                          Expected{"octoprint", "192.0.2.10", 80, "192.0.2.10"},
                          Expected{"octoprint", "2001:db8::10", 0, "2001:db8::10"},
                          Expected{"octoprint", "2001:db8::10", 5000, "[2001:db8::10]:5000"},
                          Expected{"elegoo", "192.0.2.10", 80, "192.0.2.10"},
                          Expected{"elegoo", "192.0.2.10", 8088, "192.0.2.10:8088"},
                          Expected{"elegoo", "2001:db8::10", 0, "[2001:db8::10]"},
                          Expected{"unlisted", "192.0.2.10", 5000, "192.0.2.10"}}) {
        CAPTURE(e.vendor, e.address, e.port);
        CHECK(saved_printer_device_id(printer(e.vendor, e.address, e.port)) == e.id);
    }
}

TEST_CASE("Credentials follow each family's requirement, label and length", "[PrinterFamily]")
{
    CHECK(discovered_printer_requires_code(printer("bambu")));
    CHECK(printer_family("bambu").accepts_credential("12345678"));
    CHECK_FALSE(printer_family("bambu").accepts_credential("1234567"));
    CHECK(printer_family("flashforge").credential == PrinterCredential::optional);
    CHECK_FALSE(discovered_printer_requires_code(printer("flashforge")));
    CHECK(printer_family("flashforge").accepts_credential("1"));
    CHECK_FALSE(printer_family("flashforge").accepts_credential(""));
    auto elegoo = printer("elegoo");
    CHECK_FALSE(discovered_printer_requires_code(elegoo)); // LAN-only mode not reported
    elegoo.lan_mode = true;
    CHECK(discovered_printer_requires_code(elegoo));
    elegoo.access_code_required = false;
    CHECK_FALSE(discovered_printer_requires_code(elegoo));
    for (const auto* id : {"snapmaker", "creality", "moonraker", "octoprint"}) {
        CAPTURE(id);
        CHECK(printer_family(id).credential == PrinterCredential::none);
        CHECK_FALSE(discovered_printer_requires_code(printer(id)));
    }
    CHECK(printer_family("bambu").credential_label == std::string("Access code"));
    CHECK(printer_family("flashforge").credential_label == std::string("Check code"));
    CHECK(printer_family("octoprint").credential_label == std::string("API key"));
    CHECK(printer_family("elegoo").credential_label == std::string("Access code"));
    CHECK(printer_family("prusa").credential == PrinterCredential::optional);
    CHECK(printer_family("prusa").credential_label == std::string("API key"));
    CHECK(printer_family("prusa").model_from_profile);
    CHECK(printer_family("prusa").explicit_nozzle);
}

TEST_CASE("Only brand-only discovery leaves a printer model unconfirmed", "[PrinterFamily]")
{
    auto flashforge = printer("flashforge");
    flashforge.model = "Flashforge";
    CHECK(printer_model_unconfirmed(flashforge));
    flashforge.model = "Flashforge Adventurer 5M";
    CHECK_FALSE(printer_model_unconfirmed(flashforge));
    auto other = printer("creality");
    other.model = "Flashforge";
    CHECK_FALSE(printer_model_unconfirmed(other));
    for (const auto& family : printer_families()) {
        CAPTURE(family.id);
        CHECK((family.unconfirmed_model != nullptr) == (std::string(family.id) == "flashforge"));
    }
}

TEST_CASE("Correcting a connection replaces only the old family's default port", "[PrinterFamily]")
{
    struct Expected { const char* from; unsigned port; const char* to; unsigned result; };
    for (const auto& e : {Expected{"moonraker", 7125, "octoprint", 0}, Expected{"octoprint", 0, "moonraker", 7125},
                          Expected{"creality", 80, "moonraker", 7125}, Expected{"octoprint", 5000, "moonraker", 5000}}) {
        CAPTURE(e.from, e.port, e.to);
        auto corrected = printer(e.from, "192.0.2.10", e.port);
        REQUIRE(change_discovered_printer_connection(corrected, e.to, ""));
        CHECK(corrected.vendor == e.to);
        CHECK(corrected.port == e.result);
    }
}

TEST_CASE("An unlisted family is never valid and gets a generic web host", "[PrinterFamily]")
{
    CHECK(find_printer_family("unlisted") == nullptr);
    CHECK(find_printer_family("") == nullptr);
    const auto& generic = printer_family("unlisted");
    CHECK(generic.agent == std::string("orca"));
    CHECK(generic.host_type == htOctoPrint);
    CHECK(generic.device_id == PrinterDeviceId::address);
    CHECK(generic.credential == PrinterCredential::none);
    CHECK(generic.website == PrinterWebsite::none);
    CHECK_FALSE(DiscoveredPrinter::deserialize(printer("unlisted").serialize()));
    for (const auto& family : printer_families()) {
        CAPTURE(family.id);
        CHECK(DiscoveredPrinter::deserialize(printer(family.id).serialize()));
    }
}
