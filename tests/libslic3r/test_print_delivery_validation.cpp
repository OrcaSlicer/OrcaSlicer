#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PrintDeliveryValidation.hpp"
#include "libslic3r/libslic3r.h"
#include "test_utils.hpp"

#include <boost/nowide/fstream.hpp>

#include <cstddef>
#include <ios>
#include <limits>
#include <map>
#include <string>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinRel;

namespace {

DynamicPrintConfig printer_config(const PrintDeliveryIdentity& identity, PrintHostType host)
{
    DynamicPrintConfig config;
    config.set_key_value("printer_model", new ConfigOptionString(identity.model));
    config.set_key_value("printer_variant", new ConfigOptionString(identity.nozzle));
    config.set_key_value("printer_settings_id", new ConfigOptionString(identity.preset));
    config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(host));
    return config;
}

std::string footer(const PrintDeliveryIdentity& identity)
{
    std::string text = "G1 X0 Y0\n";
    if (!identity.model.empty()) text += "; printer_model = " + identity.model + "\n";
    if (!identity.nozzle.empty()) text += "; nozzle_diameter = " + identity.nozzle + "\n";
    if (!identity.preset.empty()) text += "; printer_settings_id = " + identity.preset + "\n";
    return text;
}

// A plate sent to a saved Flashforge. Every identity starts out in agreement;
// each case changes one fact.
struct FlashforgeSend
{
    ScopedTemporaryDir directory{"porca-delivery"};
    std::string destination = "flashforge:fixture";
    std::string physical_model;
    PrintDeliveryIdentity saved, plate, editing;
    std::string gcode;
    // A non-ASCII file name exercises the UTF-8 path used for Windows profiles.
    std::string gcode_name = "d\xC3\xA9livery identity.gcode";
    bool plate_has_setup = true;
    bool ready = true;
    bool saved_choice = true;
    bool connected = true;
    bool profile_available = true;
    PrintHostType host = htFlashforge;

    explicit FlashforgeSend(const PrintDeliveryIdentity& identity)
        : physical_model(identity.model), saved(identity), plate(identity), editing(identity), gcode(footer(identity))
    {}

    PrintDeliveryPreflight run() const
    {
        const auto profile = printer_config(saved, htFlashforge);
        const auto printer = printer_config(editing, host);
        PlatePrintSetup setup;
        setup.destination = destination;
        if (plate_has_setup) setup.config = printer_config(plate, htFlashforge);
        PrintDeliveryPlate sent{setup};
        sent.ready_for_print = ready;
        sent.volumes = {{0, 100.}};
        sent.gcode_path = directory.string() + "/" + gcode_name;
        if (!gcode.empty()) {
            boost::nowide::ofstream file(sent.gcode_path.c_str(), std::ios::binary);
            file << gcode;
        }
        const SavedFlashforgeDestination saved_printer{physical_model, connected, profile_available ? &profile : nullptr};
        return preflight_print_delivery(printer, sent, saved_choice ? &saved_printer : nullptr);
    }
};

const PrintDeliveryIdentity ad5m{"Flashforge Adventurer 5M", "0.4", "Flashforge Adventurer 5M 0.4 Nozzle"};
const PrintDeliveryIdentity ad5x{"Flashforge AD5X", "0.25", "Flashforge AD5X 0.25 Nozzle"};

} // namespace

TEST_CASE("Flashforge delivery requires one confirmed model across the saved printer plate and slice", "[PrintDelivery]")
{
    FlashforgeSend send(ad5m);
    auto expected = PrintDeliveryIssue::none;
    SECTION("Agreement") {}
    SECTION("Unconfirmed model") { send.physical_model = "Flashforge"; expected = PrintDeliveryIssue::unknown_destination_model; }
    SECTION("Saved profile for another model") { send.saved = ad5x; expected = PrintDeliveryIssue::destination_profile_mismatch; }
    SECTION("Saved profile without a nozzle") { send.saved.nozzle.clear(); expected = PrintDeliveryIssue::destination_profile_mismatch; }
    SECTION("Plate set up for another model") { send.plate = ad5x; expected = PrintDeliveryIssue::plate_profile_mismatch; }
    SECTION("Editing another model") { send.editing = ad5x; expected = PrintDeliveryIssue::editing_profile_mismatch; }
    SECTION("Sliced for another model") { send.gcode = footer(ad5x); expected = PrintDeliveryIssue::slice_profile_mismatch; }
    SECTION("Sliced from another preset") {
        send.gcode = footer({ad5m.model, ad5m.nozzle, "Another AD5M profile"});
        expected = PrintDeliveryIssue::slice_profile_mismatch;
    }
    SECTION("Slice not ready") { send.ready = false; expected = PrintDeliveryIssue::slice_not_ready; }
    SECTION("Footer without identity") { send.gcode = "G1 X0 Y0\n"; expected = PrintDeliveryIssue::slice_identity_unavailable; }
    SECTION("Missing G-code") { send.gcode.clear(); expected = PrintDeliveryIssue::slice_identity_unavailable; }
    CHECK(send.run().issue == expected);
}

TEST_CASE("A saved Flashforge plate needs its own connection and saved setup", "[PrintDelivery]")
{
    FlashforgeSend send(ad5m);
    auto expected = PrintDeliveryIssue::flashforge_not_connected;
    SECTION("Another connection") { send.connected = false; }
    SECTION("Another host type") { send.host = htOctoPrint; }
    SECTION("A Flashforge host for a printer that is not saved as Flashforge") { send.saved_choice = false; }
    SECTION("Saved setup missing") { send.profile_available = false; expected = PrintDeliveryIssue::flashforge_setup_unavailable; }
    SECTION("No saved destination keeps the preset's upload host") {
        send.destination.clear();
        send.saved_choice = false;
        send.editing = ad5x;
        expected = PrintDeliveryIssue::none;
    }
    CHECK(send.run().issue == expected);
}

TEST_CASE("A plate without its own setup is checked as the editing printer", "[PrintDelivery]")
{
    FlashforgeSend send(ad5m);
    send.plate_has_setup = false;
    CHECK(send.run().issue == PrintDeliveryIssue::none);
    send.editing = ad5x;
    send.gcode = footer(ad5x);
    const auto result = send.run();
    CHECK(result.issue == PrintDeliveryIssue::plate_profile_mismatch);
    CHECK(result.plate_identity.model == ad5x.model);
    CHECK(result.plate_identity.nozzle == ad5x.nozzle);
}

TEST_CASE("Multi-extruder slices match a single nozzle variant on every extruder", "[PrintDelivery]")
{
    FlashforgeSend send({"Flashforge Creator 5", "0.4", "Creator 5 0.4 nozzle"});
    const auto sliced = [&](const std::string& nozzles) {
        return footer({send.plate.model, nozzles, send.plate.preset});
    };
    send.gcode = sliced("0.4,0.4");
    CHECK(send.run().issue == PrintDeliveryIssue::none);
    send.gcode = sliced("0.40,0.4");
    CHECK(send.run().issue == PrintDeliveryIssue::none);
    for (const char* nozzles : {"0.6,0.6", "0.4,0.6", "0.4,"}) {
        send.gcode = sliced(nozzles);
        CHECK(send.run().issue == PrintDeliveryIssue::slice_profile_mismatch);
    }
}

TEST_CASE("Delivery reads the selected G-code footer rather than another plate's settings", "[PrintDelivery]")
{
    FlashforgeSend send(ad5m);
    // The footer's last values describe the file; an earlier block is not its identity.
    send.gcode = footer(ad5m) + "G1 X1 Y1\n" + footer(ad5x);
    const auto result = send.run();
    CHECK(result.issue == PrintDeliveryIssue::slice_profile_mismatch);
    CHECK(result.sliced_identity.model == ad5x.model);
    CHECK(result.sliced_identity.nozzle == ad5x.nozzle);
    CHECK(result.sliced_identity.preset == ad5x.preset);
    CHECK(result.plate_identity.model == ad5m.model);
}

TEST_CASE("Planning uses a saved Flashforge only with a confirmed model and nozzle profile", "[PrintDelivery]")
{
    CHECK(flashforge_destination_confirmed(ad5m.model, printer_config(ad5m, htFlashforge)));
    CHECK_FALSE(flashforge_destination_confirmed("Flashforge", printer_config(ad5x, htFlashforge)));
    CHECK_FALSE(flashforge_destination_confirmed(ad5m.model, printer_config(ad5x, htFlashforge)));
    CHECK_FALSE(flashforge_destination_confirmed(ad5m.model, printer_config({ad5m.model, "", ad5m.preset}, htFlashforge)));
}

namespace {

// A ready U1 slice that uses filaments 0 and 2 of three, on the first two toolheads.
struct U1Send
{
    DynamicPrintConfig printer = printer_config({"Snapmaker U1", "0.4", "Snapmaker U1 (0.4 nozzle)"}, htMoonraker);
    DynamicPrintConfig sliced;
    PlatePrintSetup setup;
    PrintDeliveryScope scope = PrintDeliveryScope::selected_plate;
    bool ready = true;
    std::map<size_t, double> volumes;
    std::vector<int> filament_map{1, 3, 2};
    // Only filament 0 has a resolved nozzle volume; filament 2 uses its toolhead's.
    std::vector<int> filament_volume_map{nvtHighFlow};

    static double volume_for(double length) { return PI * 1.75 * 1.75 * 0.25 * length; }

    U1Send()
    {
        sliced.set_key_value("filament_type", new ConfigOptionStrings({"PLA", "PETG", "TPU"}));
        sliced.set_key_value("filament_colour", new ConfigOptionStrings({"#FF0000", "#00FF00", "#0000FF"}));
        sliced.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4, 0.6, 0.4, 0.4}));
        sliced.set_key_value("nozzle_temperature", new ConfigOptionInts({210, 240, 225}));
        sliced.set_key_value("filament_diameter", new ConfigOptionFloats({1.75, 1.75, 1.75}));
        sliced.set_key_value("filament_flow_ratio", new ConfigOptionFloats({0.98, 0.95, 1.02}));
        sliced.set_key_value("filament_max_volumetric_speed", new ConfigOptionFloats({21., 12., 3.6}));
        sliced.set_key_value("nozzle_volume_type",
                             new ConfigOptionEnumsGeneric({nvtStandard, nvtHighFlow, nvtStandard, nvtStandard}));
        volumes = {{0, volume_for(1000.)}, {2, volume_for(250.)}};
    }

    PrintDeliveryPreflight run() const
    {
        PrintDeliveryPlate sent{setup, scope};
        sent.ready_for_print = ready;
        sent.volumes = volumes;
        sent.sliced_config = &sliced;
        sent.filament_map = filament_map;
        sent.filament_volume_map = filament_volume_map;
        return preflight_print_delivery(printer, sent, nullptr);
    }
};

} // namespace

TEST_CASE("A U1 task keeps sparse slice filament ids with their toolheads settings and usage", "[PrintDelivery]")
{
    const U1Send send;
    const auto result = send.run();
    REQUIRE(result.issue == PrintDeliveryIssue::none);
    CHECK(result.used_filaments == 2);
    REQUIRE(result.u1_filaments.size() == 2);
    const auto& first = result.u1_filaments[0];
    CHECK(first.id == 0);
    CHECK(first.default_toolhead == 0);
    CHECK(first.type == "PLA");
    CHECK(first.color == "#FF0000");
    CHECK_THAT(first.nozzle_diameter, WithinRel(0.4, 1e-9));
    CHECK(first.volume_type == "high_flow"); // the filament's own map over its toolhead's standard nozzle
    CHECK_THAT(first.temperature, WithinRel(210., 1e-9));
    CHECK_THAT(first.flow_ratio, WithinRel(0.98, 1e-9));
    CHECK_THAT(first.max_volumetric_speed, WithinRel(21., 1e-9));
    CHECK_THAT(first.used_mm, WithinRel(1000., 1e-9));
    const auto& second = result.u1_filaments[1];
    CHECK(second.id == 2);
    CHECK(second.default_toolhead == 1); // filament_map is 1-based
    CHECK(second.type == "TPU");
    CHECK_THAT(second.nozzle_diameter, WithinRel(0.6, 1e-9));
    CHECK(second.volume_type == "high_flow"); // falls back to toolhead 1's nozzle
    CHECK_THAT(second.temperature, WithinRel(225., 1e-9));
    CHECK_THAT(second.used_mm, WithinRel(250., 1e-9));
}

TEST_CASE("An unmapped U1 filament prints with the first toolhead", "[PrintDelivery]")
{
    U1Send send;
    send.filament_map.clear();
    send.filament_volume_map.clear();
    const auto result = send.run();
    REQUIRE(result.u1_filaments.size() == 2);
    CHECK(result.u1_filaments[1].default_toolhead == 0);
    CHECK(result.u1_filaments[1].volume_type == "standard");
}

TEST_CASE("A U1 task needs one selected plate with a ready slice of at most four filaments", "[PrintDelivery]")
{
    U1Send send;
    auto expected = PrintDeliveryIssue::u1_slice_unavailable;
    SECTION("Another plate") { send.scope = PrintDeliveryScope::other_plate; expected = PrintDeliveryIssue::u1_plate_not_selected; }
    SECTION("Every plate") { send.scope = PrintDeliveryScope::all_plates; }
    SECTION("Slice not ready") { send.ready = false; }
    SECTION("Zero volume entry") { send.volumes[1] = 0.; }
    SECTION("Negative volume entry") { send.volumes[1] = -5.; }
    SECTION("Non-finite volume entry") { send.volumes[1] = std::numeric_limits<double>::quiet_NaN(); }
    SECTION("Five filaments") {
        for (size_t id = 0; id < 5; ++id) send.volumes[id] = U1Send::volume_for(10.);
        expected = PrintDeliveryIssue::u1_too_many_filaments;
    }
    const auto result = send.run();
    CHECK(result.issue == expected);
    CHECK(result.u1_filaments.empty());
}

TEST_CASE("Only a ready slice with consistent totals reports how many filaments a CC2 plate uses", "[PrintDelivery]")
{
    PlatePrintSetup setup;
    const auto printer = printer_config({"Elegoo Centauri Carbon 2", "0.4", "Elegoo Centauri Carbon 2 0.4 nozzle"}, htElegooLink);
    PrintDeliveryPlate sent{setup};
    sent.ready_for_print = true;
    int expected = 0;
    SECTION("No extrusion") {}
    SECTION("One filament") { sent.volumes = {{3, 120.}}; expected = 1; }
    SECTION("Two filaments") { sent.volumes = {{0, 120.}, {1, 4.}}; expected = 2; }
    SECTION("Zero volume entry beside a used filament") { sent.volumes = {{0, 120.}, {1, 0.}}; }
    SECTION("Negative volume entry beside a used filament") { sent.volumes = {{0, 120.}, {1, -4.}}; }
    SECTION("Slice not ready for print") { sent.volumes = {{0, 120.}}; sent.ready_for_print = false; }
    const auto result = preflight_print_delivery(printer, sent, nullptr);
    CHECK(result.issue == PrintDeliveryIssue::none);
    CHECK(result.used_filaments == expected);
    CHECK(result.u1_filaments.empty());
}

TEST_CASE("A generic upload host receives no vendor job", "[PrintDelivery]")
{
    PlatePrintSetup setup;
    setup.destination = "octoprint:fixture";
    const auto printer = printer_config({"Generic Klipper Printer", "0.4", "Generic Klipper Printer 0.4 nozzle"}, htMoonraker);
    PrintDeliveryPlate sent{setup};
    sent.ready_for_print = false;
    const auto result = preflight_print_delivery(printer, sent, nullptr);
    CHECK(result.issue == PrintDeliveryIssue::none);
    CHECK(result.used_filaments == 0);
    CHECK(result.u1_filaments.empty());
    CHECK(result.plate_identity.model.empty());
}

TEST_CASE("Only the U1 model on a Moonraker connection selects the U1 print setup", "[PrintDelivery]")
{
    CHECK(is_snapmaker_u1_printer(printer_config({"Snapmaker U1", "0.4", ""}, htMoonraker)));
    CHECK_FALSE(is_snapmaker_u1_printer(printer_config({"Snapmaker U1", "0.4", ""}, htOctoPrint)));
    CHECK_FALSE(is_snapmaker_u1_printer(printer_config({"Snapmaker J1", "0.4", ""}, htMoonraker)));
    DynamicPrintConfig without_host;
    without_host.set_key_value("printer_model", new ConfigOptionString("Snapmaker U1"));
    CHECK_FALSE(is_snapmaker_u1_printer(without_host));
}
