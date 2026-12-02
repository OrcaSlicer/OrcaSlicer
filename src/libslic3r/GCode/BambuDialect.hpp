#pragma once

#include "../PrintConfig.hpp"

namespace Slic3r {

class FirmwareDialect;

// Bambu Lab's command overrides layered on a flavor's dialect. Only firmware_dialect() asks for it;
// shared code asks for the dialect of a machine instead.
const FirmwareDialect &bambu_dialect(GCodeFlavor flavor);

} // namespace Slic3r
