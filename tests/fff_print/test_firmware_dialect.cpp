// The commands GCodeWriter spells differently for each firmware flavor, and for a Bambu machine on any
// flavor. The G-code sweep never reaches most of them (no shipped preset enables power-loss recovery or
// input shaping, or pressure advance on a Bambu printer, and several flavors are not shipped), so these
// pin each flavor's command and its parameters.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <string>

using namespace Slic3r;

namespace {

GCodeFlavor any_flavor() { return GCodeFlavor(GENERATE(range(int(gcfMarlinLegacy), int(gcfNoExtrusion) + 1))); }

// The command a line holds: what comes before its comment, without trailing spaces or the line end.
std::string command(const std::string &line)
{
    std::string out = line.substr(0, line.find(';'));
    out.erase(out.find_last_not_of(" \n") + 1);
    return out;
}

GCodeWriter writer_for(GCodeFlavor flavor, bool bambu)
{
    GCodeWriter writer;
    writer.set_is_bbl_machine(bambu);
    writer.config.gcode_flavor.value = flavor;
    return writer;
}

} // namespace

TEST_CASE("Pressure advance is spelled by the flavor, or by Bambu on any flavor", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    const int         tool   = GENERATE(-1, 0, 2);
    CAPTURE(int(flavor), bambu, tool);
    std::string expected;
    if (bambu)
        expected = "M900 K0.05 L1000 M10";
    else if (flavor == gcfKlipper)
        expected = "SET_PRESSURE_ADVANCE ADVANCE=0.05" +
                   (tool > 0 ? " EXTRUDER=extruder" + std::to_string(tool) : tool == 0 ? std::string(" EXTRUDER=extruder") : std::string());
    else if (flavor == gcfRepRapFirmware)
        expected = "M572 D" + std::to_string(tool >= 0 ? tool : 0) + " S0.05";
    else if (flavor == gcfRepetier)
        expected = "M233 X0.05 Y0.05";
    else if (flavor == gcfMarlinFirmware)
        expected = "M900 K0.05" + (tool >= 0 ? " T" + std::to_string(tool) : std::string());
    else
        expected = "M900 K0.05";
    CHECK(command(writer_for(flavor, bambu).set_pressure_advance(0.05, tool)) == expected);
    CHECK(writer_for(flavor, bambu).set_pressure_advance(-0.01, tool).empty());
}

TEST_CASE("Power-loss recovery is spelled by Bambu or Marlin 2 and left out elsewhere", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor          flavor = any_flavor();
    const bool                 bambu  = GENERATE(false, true);
    const PowerLossRecoveryMode mode  = GENERATE(PowerLossRecoveryMode::Enable, PowerLossRecoveryMode::Disable,
                                                 PowerLossRecoveryMode::PrinterConfiguration);
    CAPTURE(int(flavor), bambu, int(mode));
    const std::string value = mode == PowerLossRecoveryMode::Enable ? "1" : "0";
    std::string       expected;
    if (mode != PowerLossRecoveryMode::PrinterConfiguration) {
        if (bambu)
            expected = "M1003 S" + value;
        else if (flavor == gcfMarlinFirmware)
            expected = "M413 S" + value;
    }
    CHECK(command(writer_for(flavor, bambu).enable_power_loss_recovery(mode)) == expected);
}
