#pragma once

#include <functional>

#include "AgentResult.hpp"
#include "NetworkTypes.hpp"
#include "PrintRequest.hpp"

namespace Slic3r {

using PrintLegFn = std::function<AgentResult(const PrintRequest&, const JobProgressFn&)>;

// JobPath::LanThenCloud: prints over the LAN and, when that fails, through the cloud. The cloud is told why
// the LAN failed in BambuJobExtras::comments. A job the user cancelled is not printed through the cloud.
AgentResult run_lan_then_cloud(const PrintRequest&   request,
                               const JobProgressFn&  progress_fn,
                               const WasCancelledFn& cancel_fn,
                               const PrintLegFn&     print_over_lan,
                               const PrintLegFn&     print_through_cloud);

} // namespace Slic3r
