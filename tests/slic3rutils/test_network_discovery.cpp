#include "slic3r/Utils/AgentResult.hpp"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AppConfig.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/NetworkTypes.hpp"
#include "slic3r/Utils/MoonrakerPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/OrcaCloudServiceAgent.hpp"

using namespace Slic3r;

namespace {

class DiscoverySource : public MoonrakerPrinterAgent
{
public:
    explicit DiscoverySource(std::string id, bool scans = true)
        : MoonrakerPrinterAgent(""), scans(scans), m_info{std::move(id), "Discovery source", "1.0", "test agent"}
    {
    }

    AgentInfo get_agent_info() override { return m_info; }
    bool discovers_on_lan() const override { return scans; }

    bool start_discovery(bool start, bool) override
    {
        discovering = start;
        ++(start ? starts : stops);
        return true;
    }

    int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) override
    {
        discovery_callback = std::move(fn);
        return 0;
    }

    AgentResult disconnect_printer() override
    {
        ++disconnects;
        return {};
    }

    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud) override
    {
        if (cloud)
            ++cloud_agents_set;
    }

    bool scans;
    int cloud_agents_set{0};
    bool discovering{false};
    int starts{0};
    int stops{0};
    int disconnects{0};
    OnMsgArrivedFn discovery_callback;

private:
    AgentInfo m_info;
};

struct Rig
{
    std::vector<std::function<void()>> pending;
    std::vector<std::pair<std::string, std::string>> delivered; // agent id, payload
    NetworkAgent network{nullptr, nullptr};

    Rig()
    {
        network.set_queue_on_main_fn([this](std::function<void()> fn) { pending.push_back(std::move(fn)); });
        network.set_on_discovery_fn(
            [this](const std::string& agent_id, std::string payload) { delivered.emplace_back(agent_id, std::move(payload)); });
    }

    void run_pending()
    {
        auto queued = std::move(pending);
        pending.clear();
        for (auto& fn : queued)
            fn();
    }
};

using Agents = std::vector<std::shared_ptr<IPrinterAgent>>;

} // namespace

TEST_CASE("Every scanning agent discovers at once and reports under its own id", "[NetworkDiscovery]")
{
    Rig rig;
    auto a = std::make_shared<DiscoverySource>("agent-a");
    auto b = std::make_shared<DiscoverySource>("agent-b");
    rig.network.sync_discovery(Agents{a, b}, {});

    CHECK(a->discovering);
    CHECK(b->discovering);

    a->discovery_callback("from-a");
    b->discovery_callback("from-b");
    rig.run_pending();
    REQUIRE(rig.delivered.size() == 2);
    CHECK(rig.delivered[0] == std::make_pair(std::string("agent-a"), std::string("from-a")));
    CHECK(rig.delivered[1] == std::make_pair(std::string("agent-b"), std::string("from-b")));
}

TEST_CASE("A disabled agent does not start discovery", "[NetworkDiscovery]")
{
    Rig rig;
    auto a = std::make_shared<DiscoverySource>("agent-a");
    auto b = std::make_shared<DiscoverySource>("agent-b");

    // The disabled agent may also be the one the app is connected through
    const bool live = GENERATE(false, true);
    CAPTURE(live);
    if (live)
        rig.network.set_printer_agent(b);
    rig.network.sync_discovery(Agents{a, b}, {"agent-b"});

    CHECK(a->discovering);
    CHECK_FALSE(b->discovering);
    CHECK(b->starts == 0);
    CHECK_FALSE(rig.network.is_discovering("agent-b"));
}

TEST_CASE("The disabled agents setting round trips through the app config", "[NetworkDiscovery]")
{
    AppConfig config;
    CHECK(config.get_disabled_discovery_agents().empty());

    config.set_disabled_discovery_agents({"orca", "bbl"});
    CHECK(config.get_disabled_discovery_agents() == std::set<std::string>{"bbl", "orca"});
    CHECK(config.get("disabled_discovery_agents") == "bbl;orca");
}

TEST_CASE("An agent that does not scan reports only while it is live", "[NetworkDiscovery]")
{
    Rig rig;
    auto scanner = std::make_shared<DiscoverySource>("scanner");
    auto host    = std::make_shared<DiscoverySource>("host-reporter", false);

    rig.network.sync_discovery(Agents{scanner, host}, {});
    CHECK(scanner->discovering);
    CHECK_FALSE(host->discovering);

    rig.network.set_printer_agent(host);
    rig.network.sync_discovery(Agents{scanner, host}, {});
    CHECK(host->discovering);

    rig.network.set_printer_agent(scanner);
    rig.network.sync_discovery(Agents{scanner, host}, {});
    CHECK_FALSE(host->discovering);
    CHECK(host->stops == 1);
}

TEST_CASE("An agent switch leaves the scanning agents' discovery running", "[NetworkDiscovery]")
{
    Rig rig;
    auto a = std::make_shared<DiscoverySource>("agent-a");
    auto b = std::make_shared<DiscoverySource>("agent-b");
    rig.network.set_printer_agent(a);
    rig.network.sync_discovery(Agents{a, b}, {});

    auto early = a->discovery_callback;
    rig.network.set_printer_agent(b);
    rig.network.sync_discovery(Agents{a, b}, {});

    CHECK(a->discovering);
    CHECK(b->discovering);
    CHECK(a->starts == 1);
    CHECK(a->stops == 0);
    CHECK(b->starts == 1);

    // The callback registered before the switch is still the live one and still delivers.
    early("after-switch");
    rig.run_pending();
    REQUIRE(rig.delivered.size() == 1);
    CHECK(rig.delivered[0].first == "agent-a");
}

TEST_CASE("Events from a torn-down agent are dropped", "[NetworkDiscovery]")
{
    Rig rig;
    auto a = std::make_shared<DiscoverySource>("agent-a");
    auto b = std::make_shared<DiscoverySource>("agent-b");
    rig.network.sync_discovery(Agents{a, b}, {});

    auto outgoing = a->discovery_callback;
    outgoing("queued-before");
    REQUIRE(rig.pending.size() == 1);

    const std::string teardown = GENERATE(as<std::string>{},
                                          "It leaves the discovering set",
                                          "It is disabled",
                                          "It stops scanning, as when the plug-in unloads",
                                          "It is deregistered",
                                          "Discovery stops everywhere");
    CAPTURE(teardown);
    if (teardown == "It leaves the discovering set") {
        rig.network.sync_discovery(Agents{b}, {});
    } else if (teardown == "It is disabled") {
        rig.network.sync_discovery(Agents{a, b}, {"agent-a"});
    } else if (teardown == "It stops scanning, as when the plug-in unloads") {
        a->scans = false;
        rig.network.sync_discovery(Agents{a, b}, {});
    } else if (teardown == "It is deregistered") {
        rig.network.stop_discovery("agent-a");
    } else {
        rig.network.stop_all_discovery();
    }

    CHECK_FALSE(a->discovering);
    CHECK(a->stops == 1);
    CHECK_FALSE(rig.network.is_discovering("agent-a"));
    // Only stopping everywhere touches the other agent.
    CHECK(b->discovering == (teardown != "Discovery stops everywhere"));

    rig.run_pending();
    outgoing("late");
    CHECK(rig.pending.empty());
    CHECK(rig.delivered.empty());
}

TEST_CASE("Clearing the listener drops queued discovery events", "[NetworkDiscovery]")
{
    Rig rig;
    auto a = std::make_shared<DiscoverySource>("agent-a");
    rig.network.sync_discovery(Agents{a}, {});
    auto callback = a->discovery_callback;
    callback("queued");
    REQUIRE(rig.pending.size() == 1);

    rig.network.set_on_discovery_fn(nullptr);
    rig.run_pending();
    callback("late");
    CHECK(rig.pending.empty());
    CHECK(rig.delivered.empty());
}

TEST_CASE("Replacing an agent under the same id restarts discovery on the new object", "[NetworkDiscovery]")
{
    Rig rig;
    auto old_agent = std::make_shared<DiscoverySource>("agent-a");
    rig.network.sync_discovery(Agents{old_agent}, {});
    auto stale = old_agent->discovery_callback;

    auto new_agent = std::make_shared<DiscoverySource>("agent-a");
    rig.network.sync_discovery(Agents{new_agent}, {});

    CHECK_FALSE(old_agent->discovering);
    CHECK(new_agent->discovering);
    CHECK(old_agent->discovery_callback == nullptr);
    stale("stale");
    CHECK(rig.pending.empty());
}

TEST_CASE("Discovery callbacks expire when networking is destroyed", "[NetworkDiscovery]")
{
    auto source = std::make_shared<DiscoverySource>("agent-a");
    std::vector<std::function<void()>> pending;
    unsigned delivered = 0;
    {
        NetworkAgent network(nullptr, nullptr);
        network.set_queue_on_main_fn([&](std::function<void()> fn) { pending.push_back(std::move(fn)); });
        network.set_on_discovery_fn([&](const std::string&, std::string) { ++delivered; });
        network.sync_discovery(Agents{source}, {});
        source->discovery_callback("queued-device");
    }

    REQUIRE(pending.size() == 1);
    pending.front()();
    pending.clear();
    source->discovery_callback("late-device");
    REQUIRE(pending.empty());
    REQUIRE(delivered == 0);
}

TEST_CASE("A disabled live agent discovers while a picker requests it", "[NetworkDiscovery]")
{
    Rig rig;
    auto live = std::make_shared<DiscoverySource>("agent-a");
    rig.network.set_printer_agent(live);
    rig.network.sync_discovery(Agents{live}, {"agent-a"});
    REQUIRE_FALSE(live->discovering);

    rig.network.set_live_discovery_requested(true);
    rig.network.sync_discovery(Agents{live}, {"agent-a"});
    CHECK(live->discovering);
    live->discovery_callback("while-open");
    rig.run_pending();
    CHECK(rig.delivered.size() == 1);

    rig.network.set_live_discovery_requested(false);
    rig.network.sync_discovery(Agents{live}, {"agent-a"});
    CHECK_FALSE(live->discovering);
    CHECK_FALSE(rig.network.is_discovering("agent-a"));
}

TEST_CASE("With printer agents off only the live agent discovers", "[NetworkDiscovery]")
{
    Rig rig;
    auto live  = std::make_shared<DiscoverySource>("agent-live");
    auto other = std::make_shared<DiscoverySource>("agent-other");
    rig.network.set_printer_agent(live);

    // Without its background scan (the Orca agent with no printer of its own) only an open picker scans.
    rig.network.sync_discovery(Agents{live, other}, {}, /*every_agent=*/false, /*live_scan=*/false);
    CHECK_FALSE(live->discovering);
    CHECK(other->starts == 0);

    // With its background scan the live agent scans on its own, and the disabled list does not apply.
    rig.network.sync_discovery(Agents{live, other}, {"agent-live"}, false, true);
    CHECK(live->discovering);
    CHECK(other->starts == 0);
    CHECK_FALSE(rig.network.is_discovering("agent-other"));
}

TEST_CASE("With printer agents off a scan the picker started keeps running after it closes", "[NetworkDiscovery]")
{
    Rig rig;
    auto live = std::make_shared<DiscoverySource>("agent-live");
    rig.network.set_printer_agent(live);

    rig.network.set_live_discovery_requested(true);
    rig.network.sync_discovery({}, {}, /*every_agent=*/false, /*live_scan=*/false);
    REQUIRE(live->discovering);

    rig.network.set_live_discovery_requested(false);
    rig.network.sync_discovery({}, {}, false, false);
    CHECK(live->discovering);
    CHECK(live->starts == 1);
    CHECK(live->stops == 0);
    CHECK(rig.network.is_discovering("agent-live"));
}

TEST_CASE("With printer agents off an agent switch leaves the old scan running and drops its events", "[NetworkDiscovery]")
{
    Rig rig;
    auto old_live = std::make_shared<DiscoverySource>("agent-old");
    auto new_live = std::make_shared<DiscoverySource>("agent-new");
    rig.network.set_printer_agent(old_live);
    rig.network.sync_discovery({}, {}, /*every_agent=*/false, /*live_scan=*/true);
    REQUIRE(old_live->discovering);
    auto early = old_live->discovery_callback;
    early("queued-before-switch");
    REQUIRE(rig.pending.size() == 1);

    rig.network.set_printer_agent(new_live);
    rig.network.sync_discovery({}, {}, false, false);
    CHECK(old_live->discovering);
    CHECK(old_live->stops == 0);
    CHECK(old_live->discovery_callback == nullptr);
    CHECK_FALSE(rig.network.is_discovering("agent-old"));
    CHECK_FALSE(new_live->discovering);
    rig.run_pending();
    early("after-switch");
    CHECK(rig.pending.empty());
    CHECK(rig.delivered.empty());

    // Live again, it reports again without its background scan or a picker.
    rig.network.set_printer_agent(old_live);
    rig.network.sync_discovery({}, {}, false, false);
    CHECK(rig.network.is_discovering("agent-old"));
    REQUIRE(old_live->discovery_callback != nullptr);
    old_live->discovery_callback("live-again");
    rig.run_pending();
    REQUIRE(rig.delivered.size() == 1);
    CHECK(rig.delivered[0].second == "live-again");

    // Stopping all discovery also stops a scan that was left running.
    rig.network.set_printer_agent(new_live);
    rig.network.sync_discovery({}, {}, false, false);
    REQUIRE(old_live->discovering);
    rig.network.stop_all_discovery();
    CHECK_FALSE(old_live->discovering);
    CHECK(old_live->stops == 1);
}

TEST_CASE("A scan left running is stopped when it is not wanted or its agent is deregistered", "[NetworkDiscovery]")
{
    Rig rig;
    auto old_live = std::make_shared<DiscoverySource>("agent-old");
    auto new_live = std::make_shared<DiscoverySource>("agent-new");
    rig.network.set_printer_agent(old_live);
    rig.network.sync_discovery({}, {}, /*every_agent=*/false, /*live_scan=*/true);
    rig.network.set_printer_agent(new_live);
    rig.network.sync_discovery({}, {}, false, true);
    REQUIRE(old_live->discovering);
    REQUIRE(old_live->stops == 0);

    const std::string way = GENERATE(as<std::string>{}, "printer agents turned on with it disabled", "it is deregistered");
    CAPTURE(way);
    if (way == "it is deregistered")
        rig.network.stop_discovery("agent-old");
    else
        rig.network.sync_discovery(Agents{old_live, new_live}, {"agent-old"});

    CHECK_FALSE(old_live->discovering);
    CHECK(old_live->stops == 1);
    CHECK_FALSE(rig.network.is_discovering("agent-old"));
    CHECK(new_live->discovering);
}

TEST_CASE("Turning printer agents on and off starts and stops the other agents' discovery", "[NetworkDiscovery]")
{
    Rig rig;
    auto live  = std::make_shared<DiscoverySource>("agent-live");
    auto other = std::make_shared<DiscoverySource>("agent-other");
    rig.network.set_printer_agent(live);

    rig.network.sync_discovery(Agents{live, other}, {}, /*every_agent=*/false, /*live_scan=*/true);
    CHECK(live->discovering);
    CHECK_FALSE(other->discovering);

    rig.network.sync_discovery(Agents{live, other}, {});
    CHECK(live->discovering);
    CHECK(other->discovering);

    rig.network.sync_discovery(Agents{live, other}, {}, false, true);
    CHECK(live->discovering);
    CHECK(live->starts == 1);
    CHECK_FALSE(other->discovering);
    CHECK(other->stops == 1);
}

TEST_CASE("Stopping all discovery can spare one agent", "[NetworkDiscovery]")
{
    Rig rig;
    auto a = std::make_shared<DiscoverySource>("agent-a");
    auto b = std::make_shared<DiscoverySource>("agent-b");
    rig.network.sync_discovery(Agents{a, b}, {});

    rig.network.stop_all_discovery("agent-b");
    CHECK_FALSE(a->discovering);
    CHECK(b->discovering);
    CHECK(rig.network.is_discovering("agent-b"));
}

namespace {
// Constructions per agent id: the registry outlives each test, so counts are kept per id.
std::map<std::string, int> s_constructed;

void register_counting_agent(const std::string& id, bool scans)
{
    NetworkAgentFactory::register_printer_agent(
        id, id, [id, scans](std::shared_ptr<ICloudServiceAgent>, const std::string&) -> std::shared_ptr<IPrinterAgent> {
            ++s_constructed[id];
            return std::make_shared<DiscoverySource>(id, scans);
        });
}

// The registry is process-wide, so the test's agents leave with it and the cache is cleared.
struct CountingAgents
{
    CountingAgents() { NetworkAgentFactory::clear_printer_agent_cache(); }
    ~CountingAgents()
    {
        for (const std::string& id : ids)
            NetworkAgentFactory::unregister_printer_agent(id);
        NetworkAgentFactory::clear_printer_agent_cache();
    }
    CountingAgents(const CountingAgents&)            = delete;
    CountingAgents& operator=(const CountingAgents&) = delete;

    void add(const std::string& id, bool scans)
    {
        register_counting_agent(id, scans);
        ids.push_back(id);
    }
    // Only this test's agents: other tests leave the built-in agents registered, and the Orca agent's
    // discovery would start a real scan.
    Agents own(const Agents& candidates) const
    {
        Agents result;
        for (const auto& agent : candidates)
            if (std::find(ids.begin(), ids.end(), agent->get_agent_info().id) != ids.end())
                result.push_back(agent);
        return result;
    }

    std::vector<std::string> ids;
};
} // namespace

TEST_CASE("Every registered agent is created up front and discovers_on_lan alone decides", "[NetworkDiscovery]")
{
    CountingAgents agents;
    agents.add("candidate-unselected-scanner", true);
    agents.add("candidate-unselected-quiet", false);
    s_constructed.clear();

    const auto none = [](const std::string&) { return std::shared_ptr<ICloudServiceAgent>(); };
    const auto find = [](const auto& agents, const std::string& id) {
        return std::any_of(agents.begin(), agents.end(), [&](const auto& a) { return a->get_agent_info().id == id; });
    };

    // The list of candidates creates nothing: only create_printer_agents() does.
    CHECK_FALSE(find(NetworkAgentFactory::get_discovery_candidates(), "candidate-unselected-scanner"));
    CHECK(s_constructed["candidate-unselected-scanner"] == 0);

    // Nothing selected either agent: both are created once and are candidates.
    NetworkAgentFactory::create_printer_agents(none, "");
    const auto candidates = NetworkAgentFactory::get_discovery_candidates();
    CHECK(find(candidates, "candidate-unselected-scanner"));
    CHECK(find(candidates, "candidate-unselected-quiet"));
    CHECK(s_constructed["candidate-unselected-scanner"] == 1);
    CHECK(s_constructed["candidate-unselected-quiet"] == 1);

    // Networking rebuilt: the cached objects are kept, not created again.
    NetworkAgentFactory::create_printer_agents(none, "");
    CHECK(s_constructed["candidate-unselected-scanner"] == 1);
    CHECK(s_constructed["candidate-unselected-quiet"] == 1);

    // discovers_on_lan() alone decides: the scanner discovers, the other one does not.
    NetworkAgent network(nullptr, nullptr);
    network.sync_discovery(agents.own(candidates), {});
    CHECK(network.is_discovering("candidate-unselected-scanner"));
    CHECK_FALSE(network.is_discovering("candidate-unselected-quiet"));
}

TEST_CASE("Only agents handed out for use are disconnected when the cache lets them go", "[NetworkDiscovery]")
{
    CountingAgents agents;
    agents.add("disconnect-discovery-only", true);
    agents.add("disconnect-selected", true);

    const auto none = [](const std::string&) { return std::shared_ptr<ICloudServiceAgent>(); };
    NetworkAgentFactory::create_printer_agents(none, "");
    const auto candidates = NetworkAgentFactory::get_discovery_candidates();
    const auto of = [&](const std::string& id) {
        for (const auto& agent : candidates)
            if (agent->get_agent_info().id == id)
                return std::dynamic_pointer_cast<DiscoverySource>(agent);
        return std::shared_ptr<DiscoverySource>();
    };
    const auto discovery_only = of("disconnect-discovery-only");
    const auto selected       = of("disconnect-selected");
    REQUIRE(discovery_only != nullptr);
    REQUIRE(selected != nullptr);

    // Selecting hands out the cached object and marks it as used.
    REQUIRE(NetworkAgentFactory::create_printer_agent_by_id("disconnect-selected", nullptr, "") == selected);

    NetworkAgentFactory::clear_printer_agent_cache();
    CHECK(discovery_only->disconnects == 0);
    CHECK(selected->disconnects == 1);
}

TEST_CASE("Rebuilt networking hands each cached agent the new cloud agent", "[NetworkDiscovery]")
{
    CountingAgents agents;
    agents.add("cloud-refresh-agent", true);
    const auto cloud      = std::make_shared<OrcaCloudServiceAgent>("");
    const auto with_cloud = [&](const std::string&) { return std::static_pointer_cast<ICloudServiceAgent>(cloud); };

    NetworkAgentFactory::create_printer_agents(with_cloud, "");
    const auto own = agents.own(NetworkAgentFactory::get_discovery_candidates());
    REQUIRE(own.size() == 1);
    const auto agent = std::dynamic_pointer_cast<DiscoverySource>(own.front());
    REQUIRE(agent != nullptr);
    const int handed = agent->cloud_agents_set;

    // Rebuilt networking has a new cloud agent, which the cached agent is handed, though nothing selected it.
    NetworkAgentFactory::create_printer_agents(with_cloud, "");
    CHECK(agent->cloud_agents_set == handed + 1);
}
