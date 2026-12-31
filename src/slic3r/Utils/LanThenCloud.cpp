#include "LanThenCloud.hpp"

#include <string>

#include <boost/log/trivial.hpp>

#include "AgentResult.hpp"
#include "NetworkTypes.hpp"
#include "PrintRequest.hpp"
#include "bambu_networking.hpp"

namespace Slic3r {

AgentResult run_lan_then_cloud(const PrintRequest&   request,
                               const JobProgressFn&  progress_fn,
                               const WasCancelledFn& cancel_fn,
                               const PrintLegFn&     print_over_lan,
                               const PrintLegFn&     print_through_cloud)
{
    AgentResult lan = print_over_lan(request, progress_on_route(progress_fn, JobRoute::Lan));
    if (lan.ok() || lan.error == AgentError::Cancelled)
        return lan;
    if (cancel_fn && cancel_fn())
        return agent_result_from_code(BAMBU_NETWORK_ERR_CANCELED);

    BOOST_LOG_TRIVIAL(warning) << "print job: the LAN print failed, result=" << lan.native_code << "; trying the cloud";
    PrintRequest cloud_request   = request;
    cloud_request.bambu.comments = lan.native_code == BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED ?
                                       "upload_failed" :
                                       "failed(" + std::to_string(lan.native_code) + ")";

    const JobProgressFn cloud_progress = progress_on_route(progress_fn, JobRoute::Cloud);
    if (cloud_progress)
        cloud_progress({JobStage::Create, 0, {}});
    return print_through_cloud(cloud_request, cloud_progress);
}

} // namespace Slic3r
