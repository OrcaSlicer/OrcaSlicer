#pragma once

#include <optional>

#include "BBLPrinterAgent.hpp"
#include "PrintRequest.hpp"
#include "bambu_networking.hpp"

namespace Slic3r {

// The plug-in's parameters for `request`. Slot keys become Bambu's tray ids; empty when the printer
// described by `ctx` did not report a slot the request uses.
std::optional<BBL::PrintParams> to_bambu(const PrintRequest& request, const BambuToOpcpAdapter::OutgoingContext& ctx);

} // namespace Slic3r
