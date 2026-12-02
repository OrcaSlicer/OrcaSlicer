#pragma once

#include "../PrintConfig.hpp"

#include <string>

namespace Slic3r {

struct Machine;

// How one firmware spells the commands the G-code writer emits. The base class spells the generic form;
// a firmware whose commands differ has its own class. Dialects hold no state: the writer keeps what it
// has written and passes the values in, and adds the optional comment and the newline where a command
// returns neither.
class FirmwareDialect
{
public:
    virtual ~FirmwareDialect() = default;

    // Pressure advance pa (not negative) for tool, or -1 when the caller names none; the whole line.
    virtual std::string set_pressure_advance(double pa, int tool) const;
    // Turn power-loss recovery on or off, without comment or newline; empty when the firmware has no command for it.
    virtual std::string set_power_loss_recovery(bool enable) const;
};

// The dialect of a flavor. Callers without a machine (the cooling buffer, the fan mover, the G-code
// processor) get the flavor's own spelling; a family's overrides need the machine.
const FirmwareDialect &firmware_dialect(GCodeFlavor flavor);
// The dialect of a flavor on a machine: a family's command overrides layered on the flavor's dialect.
const FirmwareDialect &firmware_dialect(GCodeFlavor flavor, const Machine &machine);

} // namespace Slic3r
