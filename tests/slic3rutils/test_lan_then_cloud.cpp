#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <vector>

#include "slic3r/Utils/AgentResult.hpp"
#include "slic3r/Utils/LanThenCloud.hpp"
#include "slic3r/Utils/NetworkTypes.hpp"
#include "slic3r/Utils/PrintRequest.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

using namespace Slic3r;

namespace {

// Two legs that answer with fixed codes and record what they were asked.
struct Legs
{
    int                      lan_code   = 0;
    int                      cloud_code = 0;
    bool                     cancelled  = false; // as soon as the LAN leg ends
    int                      lan_calls  = 0;
    std::vector<std::string> cloud_comments;
    std::vector<JobRoute>    routes;

    AgentResult run()
    {
        PrintRequest request;
        request.path = JobPath::LanThenCloud;
        bool lan_done = false;
        return run_lan_then_cloud(
            request, [this](const JobProgress& progress) { routes.push_back(progress.route); },
            [&] { return cancelled && lan_done; },
            [&](const PrintRequest&, const JobProgressFn& progress) {
                ++lan_calls;
                progress({JobStage::Upload, 50, {}});
                lan_done           = true;
                AgentResult result = agent_result_from_code(lan_code);
                if (!result.ok())
                    result.reported = AgentReport{result.error, lan_code, "LAN"};
                return result;
            },
            [&](const PrintRequest& leg, const JobProgressFn& progress) {
                cloud_comments.push_back(leg.bambu.comments);
                progress({JobStage::Upload, 50, {}});
                return agent_result_from_code(cloud_code);
            });
    }
};

} // namespace

TEST_CASE("A print that works over the LAN never reaches the cloud", "[LanThenCloud]")
{
    Legs legs;
    CHECK(legs.run().ok());
    CHECK(legs.lan_calls == 1);
    CHECK(legs.cloud_comments.empty());
    CHECK(legs.routes == std::vector<JobRoute>{JobRoute::Lan});
}

TEST_CASE("A print that fails over the LAN goes to the cloud once, with the reason", "[LanThenCloud]")
{
    const auto [code, comments] = GENERATE(table<int, std::string>({
        {BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED, "upload_failed"},
        {-2030, "failed(-2030)"},
        {-1, "failed(-1)"},
    }));
    CAPTURE(code);
    Legs legs;
    legs.lan_code            = code;
    const AgentResult result = legs.run();
    CHECK(result.ok());
    CHECK_FALSE(result.reported.has_value());
    CHECK(legs.cloud_comments == std::vector<std::string>{comments});
    CHECK(legs.routes == std::vector<JobRoute>{JobRoute::Lan, JobRoute::Cloud, JobRoute::Cloud});
}

TEST_CASE("The cloud's error is the one that is left when both fail", "[LanThenCloud]")
{
    Legs legs;
    legs.lan_code            = -2130;
    legs.cloud_code          = -3130;
    const AgentResult result = legs.run();
    CHECK(result.error == AgentError::NoPrinterReply);
    CHECK_FALSE(result.reported.has_value());
}

TEST_CASE("A print cancelled during the LAN attempt is not sent to the cloud", "[LanThenCloud]")
{
    Legs legs;
    // The agent says so, or returns another error.
    legs.lan_code  = GENERATE(ORCA_NETWORK_ERR_CANCELED, -2130);
    legs.cancelled = legs.lan_code != ORCA_NETWORK_ERR_CANCELED;
    CAPTURE(legs.lan_code);
    CHECK(legs.run().error == AgentError::Cancelled);
    CHECK(legs.cloud_comments.empty());
}
