#include "FirmwareDialect.hpp"

#include "BambuDialect.hpp"
#include "../Machine.hpp"
#include "../PrintConfig.hpp"

#include <iomanip>
#include <sstream>
#include <string>

namespace Slic3r {

std::string FirmwareDialect::set_pressure_advance(double pa, int /*tool*/) const
{
    // Marlin legacy and everything else: single-extruder M900, no tool parameter
    std::ostringstream gcode;
    gcode << "M900 K" << std::setprecision(4) << pa << "; Override pressure advance value\n";
    return gcode.str();
}

std::string FirmwareDialect::set_power_loss_recovery(bool /*enable*/) const { return std::string(); }

namespace {

class KlipperDialect : public FirmwareDialect
{
public:
    std::string set_pressure_advance(double pa, int tool) const override
    {
        // Klipper routes PA by extruder name, not active tool.
        // Convention: first extruder is "extruder", subsequent are "extruder1", "extruder2", etc.
        std::ostringstream gcode;
        gcode << "SET_PRESSURE_ADVANCE ADVANCE=" << std::setprecision(4) << pa;
        if (tool > 0)
            gcode << " EXTRUDER=extruder" << tool;
        else if (tool == 0)
            gcode << " EXTRUDER=extruder";
        // Keep the space before ';': Anycubic's Klipper port otherwise reads the value as "0.04;"
        // and sets pressure advance to 0.
        gcode << " ; Override pressure advance value\n";
        return gcode.str();
    }
};

class RepRapFirmwareDialect : public FirmwareDialect
{
public:
    std::string set_pressure_advance(double pa, int tool) const override
    {
        // RRF: M572 D<n> targets a specific extruder; a bare M572 applies to whatever tool is
        // currently selected and errors when there isn't one. Callers with no tool index keep
        // the historical D0 rather than the bare form: PA would otherwise depend on
        // tool-selection state for every RRF user, none of whom are asking for IMEX.
        std::ostringstream gcode;
        gcode << "M572 D" << (tool >= 0 ? tool : 0) << " S" << std::setprecision(4) << pa << "; Override pressure advance value\n";
        return gcode.str();
    }
};

class RepetierDialect : public FirmwareDialect
{
public:
    std::string set_pressure_advance(double pa, int /*tool*/) const override
    {
        // Repetier M233: X is quadratic (K), Y is linear (L).
        // Applying the value to both parameters simultaneously.
        std::ostringstream gcode;
        gcode << "M233 X" << std::setprecision(4) << pa << " Y" << std::setprecision(4) << pa << " ; Override pressure advance value\n";
        return gcode.str();
    }
};

class Marlin2Dialect : public FirmwareDialect
{
public:
    std::string set_pressure_advance(double pa, int tool) const override
    {
        // Marlin 2.x supports T parameter for per-extruder LA
        std::ostringstream gcode;
        gcode << "M900 K" << std::setprecision(4) << pa;
        if (tool >= 0)
            gcode << " T" << tool;
        gcode << "; Override pressure advance value\n";
        return gcode.str();
    }
    std::string set_power_loss_recovery(bool enable) const override { return std::string("M413 S") + (enable ? "1" : "0"); }
};

} // namespace

const FirmwareDialect &firmware_dialect(GCodeFlavor flavor)
{
    static const FirmwareDialect       generic;
    static const KlipperDialect        klipper;
    static const RepRapFirmwareDialect reprap_firmware;
    static const RepetierDialect       repetier;
    static const Marlin2Dialect        marlin2;
    switch (flavor) {
    case gcfKlipper: return klipper;
    case gcfRepRapFirmware: return reprap_firmware;
    case gcfRepetier: return repetier;
    case gcfMarlinFirmware: return marlin2;
    default: return generic;
    }
}

const FirmwareDialect &firmware_dialect(GCodeFlavor flavor, const Machine &machine)
{
    return machine.is_bambu() ? bambu_dialect(flavor) : firmware_dialect(flavor);
}

} // namespace Slic3r
