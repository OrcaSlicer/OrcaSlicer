#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    #include <CommCtrl.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include <libslic3r/AppConfig.hpp>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/GUI/Jobs/PrintJob.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>
#include <slic3r/Utils/PrinterTransport.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

class PrintJobTestAgent final : public OrcaPrinterAgent
{
public:
    explicit PrintJobTestAgent(std::string id)
        : OrcaPrinterAgent("")
        , m_id(std::move(id))
    {}

    AgentInfo get_agent_info() override { return {m_id, m_id, "", ""}; }

    bool requires_upload_check() const override { return upload_check; }

    bool allows_internal_storage_print(const std::string& dev_id, const AppConfig* config) const override
    {
        ++allows_calls;
        last_allows_dev_id = dev_id;
        last_allows_config = config;
        if (internal_storage_policy)
            return internal_storage_policy(dev_id, config);
        return internal_storage_allowed;
    }

    void apply_internal_storage_print(PrintParams& params, bool enabled) const noexcept override
    {
        applied_values.push_back(enabled ? 1 : 0);
        params.try_emmc_print = enabled;
    }

    std::function<bool()> make_internal_upload_probe(const PrinterTransportContext& context) override
    {
        ++probe_requests;
        last_probe_dev_id   = context.dev_id;
        last_probe_lan_ip   = context.lan_ip;
        last_probe_lan_mode = context.lan_mode;
        last_probe_agent    = context.agent.get();
        return [this] {
            ++probe_calls;
            return probe_result;
        };
    }

    std::string m_id;
    bool        upload_check                 = true;
    bool        probe_result                 = true;
    bool        internal_storage_allowed     = false;
    int         probe_requests               = 0;
    int         probe_calls                  = 0;
    std::string last_probe_dev_id;
    std::string last_probe_lan_ip;
    bool        last_probe_lan_mode          = false;
    const IPrinterAgent* last_probe_agent    = nullptr;
    mutable int         allows_calls         = 0;
    mutable std::string last_allows_dev_id;
    mutable const AppConfig* last_allows_config = nullptr;
    std::function<bool(const std::string&, const AppConfig*)> internal_storage_policy;
    mutable std::vector<int> applied_values;
};

// A LAN printer owned by PrintJobTestAgent inside a DeviceManager with an injected AppConfig.
struct PrintTargetRig
{
    AppConfig                          config;
    std::shared_ptr<PrintJobTestAgent> agent = std::make_shared<PrintJobTestAgent>("print-job-agent");
    NetworkAgent                       network{nullptr, agent};
    DeviceManager                      manager{&network, false, &config};
    MachineObject*                     object = nullptr;

    explicit PrintTargetRig(const std::string& dev_id = "print-job-device",
                            const std::string& ip     = "192.0.2.80")
    {
        BBLocalMachine machine;
        machine.dev_id   = dev_id;
        machine.dev_name = dev_id;
        machine.dev_ip   = ip;
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
    }

    void manifest(const std::string& flags)
    {
        REQUIRE(object->parse_json(
                    "lan",
                    R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":)" + flags + "}}}") == 0);
    }
};

} // namespace

TEST_CASE("A print target snapshot captures the owning agent and connection generation", "[PrintJob]")
{
    PrintTargetRig         rig("target-device");
    const PrintTargetSnapshot target = rig.object->make_print_target();

    CHECK(target.owner == rig.agent);
    CHECK(target.context.agent == rig.agent);
    CHECK(target.owner_agent_id == rig.agent->get_agent_info().id);
    CHECK(target.context.dev_id == "target-device");
    CHECK(target.context.lan_mode);
    CHECK(target.connection_generation == rig.object->connection_generation());
    CHECK(print_job_target_matches(target, rig.object, rig.agent));

    // A device whose recorded owner is not the live agent has no owner to borrow.
    rig.object->printer_agent_id = "other-agent";
    const PrintTargetSnapshot absent = rig.object->make_print_target();
    CHECK(absent.owner == nullptr);
    CHECK(absent.context.agent == nullptr);
    CHECK(absent.owner_agent_id.empty());
    CHECK_FALSE(absent.internal_print_enabled);
    CHECK_FALSE(print_job_target_is_current(absent, &rig.manager));
}

TEST_CASE("A print target with a changed owner or connection generation is stale", "[PrintJob]")
{
    PrintTargetRig         rig("changed-device");
    const PrintTargetSnapshot target = rig.object->make_print_target();
    REQUIRE(print_job_target_matches(target, rig.object, rig.agent));

    SECTION("changed owner identity")
    {
        rig.object->printer_agent_id = "different-agent";
        CHECK_FALSE(print_job_target_matches(target, rig.object, rig.agent));
    }

    SECTION("changed owner agent instance")
    {
        rig.network.set_printer_agent(std::make_shared<PrintJobTestAgent>("print-job-agent"));
        CHECK_FALSE(print_job_target_matches(target, rig.object, rig.network.get_printer_agent()));
    }

    SECTION("changed connection generation")
    {
        rig.object->start_status_session();
        CHECK(rig.object->connection_generation() != target.connection_generation);
        CHECK_FALSE(print_job_target_matches(target, rig.object, rig.agent));
    }

    SECTION("missing device manager")
    {
        CHECK_FALSE(print_job_target_is_current(target, nullptr));
    }
    SECTION("deselection")
    {
        CHECK_FALSE(print_job_target_matches(target, nullptr, rig.agent));
        CHECK(target.owner == rig.agent);
    }
    SECTION("switch to another printer owned by the same agent")
    {
        BBLocalMachine other;
        other.dev_id = "other-device";
        other.dev_ip = "192.0.2.81";
        MachineObject* selected = rig.manager.insert_local_device(other, "lan", "free", "", "access-code");
        REQUIRE(selected != nullptr);
        CHECK_FALSE(print_job_target_matches(target, selected, rig.agent));
        CHECK(target.owner == rig.agent);
    }
    SECTION("reconnect during preflight")
    {
        REQUIRE(print_job_target_matches(target, rig.object, rig.agent));
        rig.object->start_status_session();
        CHECK_FALSE(print_job_target_matches(target, rig.object, rig.agent));
    }
}

TEST_CASE("A print target snapshot captures the owning agent's internal-storage decision", "[PrintJob]")
{
    PrintTargetRig rig("preference-device");
    rig.agent->internal_storage_allowed = true;
    rig.manifest(R"({"support_internal_storage_print":true})");

    const PrintTargetSnapshot enabled = rig.object->make_print_target();
    CHECK(enabled.internal_print_enabled);
    CHECK(rig.object->can_print_to_internal_storage());
    CHECK(rig.agent->last_allows_dev_id == "preference-device");
    CHECK(rig.agent->last_allows_config == &rig.config);

    // The captured decision survives a later policy change; a fresh capture sees the change.
    rig.agent->internal_storage_allowed = false;
    CHECK(enabled.internal_print_enabled);
    CHECK_FALSE(rig.object->can_print_to_internal_storage());
    CHECK_FALSE(rig.object->make_print_target().internal_print_enabled);

    // The canonical manifest capability gates the provider opt-in.
    rig.agent->internal_storage_allowed = true;
    rig.manifest(R"({"support_internal_storage_print":false})");
    CHECK_FALSE(rig.object->make_print_target().internal_print_enabled);
}

TEST_CASE("A normal LAN print target prepares its internal-storage probe from the captured owner", "[PrintJob]")
{
    PrintTargetRig rig("probe-device", "192.0.2.90");
    rig.agent->internal_storage_allowed = true;
    rig.manifest(R"({"support_internal_storage_print":true})");
    const PrintTargetSnapshot target = rig.object->make_print_target();
    REQUIRE(target.internal_print_enabled);

    auto probe = prepare_print_job_internal_upload_probe(
        target.context, "probe-device", "198.51.100.10", "lan", "from_normal", target.internal_print_enabled);
    REQUIRE(static_cast<bool>(probe));
    CHECK(rig.agent->probe_requests == 1);
    CHECK(rig.agent->probe_calls == 0);
    CHECK(rig.agent->last_probe_dev_id == "probe-device");
    CHECK(rig.agent->last_probe_lan_ip == "192.0.2.90");
    CHECK(rig.agent->last_probe_lan_mode);
    CHECK(rig.agent->last_probe_agent == rig.agent.get());

    rig.agent->probe_result = false;
    CHECK_FALSE(consume_internal_upload_probe(probe));
    CHECK(rig.agent->probe_calls == 1);
    CHECK_FALSE(static_cast<bool>(probe));
    CHECK_FALSE(consume_internal_upload_probe(probe));
    CHECK(rig.agent->probe_calls == 1);

    // A failed probe does not change the captured job eligibility.
    CHECK(target.internal_print_enabled);
}

TEST_CASE("A calibration LAN print uses the captured probe device and falls back to the job IP", "[PrintJob]")
{
    auto agent = std::make_shared<PrintJobTestAgent>("calibration-agent");
    PrinterTransportContext snapshot;
    snapshot.dev_id   = "calibration-printer";
    snapshot.lan_ip   = "192.0.2.20";
    snapshot.lan_mode = false;
    snapshot.agent    = agent;

    SECTION("the captured device IP wins over the job IP")
    {
        auto probe = prepare_print_job_internal_upload_probe(
            snapshot, "calibration-printer", "198.51.100.10", "lan", "from_normal", true);
        REQUIRE(static_cast<bool>(probe));
        CHECK(agent->probe_requests == 1);
        CHECK(agent->last_probe_dev_id == "calibration-printer");
        CHECK(agent->last_probe_lan_ip == "192.0.2.20");
        CHECK(agent->last_probe_lan_mode);
    }

    SECTION("an empty snapshot IP falls back to the job IP")
    {
        snapshot.lan_ip.clear();
        auto probe = prepare_print_job_internal_upload_probe(
            snapshot, "calibration-printer", "192.0.2.21", "lan", "from_normal", true);
        REQUIRE(static_cast<bool>(probe));
        CHECK(agent->probe_requests == 1);
        CHECK(agent->last_probe_lan_ip == "192.0.2.21");
    }
}

TEST_CASE("Internal-storage probe preparation requires an enabled normal LAN job with a consenting owner", "[PrintJob]")
{
    auto agent = std::make_shared<PrintJobTestAgent>("probe-agent");
    PrinterTransportContext snapshot;
    snapshot.dev_id   = "probe-printer";
    snapshot.lan_ip   = "192.0.2.30";
    snapshot.lan_mode = true;
    snapshot.agent    = agent;

    SECTION("captured internal-storage printing disabled")
    {
        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            snapshot, "probe-printer", "192.0.2.30", "lan", "from_normal", false)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("cloud connection")
    {
        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            snapshot, "probe-printer", "192.0.2.30", "cloud", "from_normal", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("stored-file print")
    {
        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            snapshot, "probe-printer", "192.0.2.30", "lan", "from_sdcard_view", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("owner without an upload check")
    {
        agent->upload_check = false;
        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            snapshot, "probe-printer", "192.0.2.30", "lan", "from_normal", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("stale device snapshot")
    {
        snapshot.dev_id = "previous-printer";
        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            snapshot, "current-printer", "192.0.2.30", "lan", "from_normal", true)));
        CHECK(agent->probe_requests == 0);
    }

    SECTION("absent owner")
    {
        snapshot.agent.reset();
        CHECK_FALSE(static_cast<bool>(prepare_print_job_internal_upload_probe(
            snapshot, "probe-printer", "192.0.2.30", "lan", "from_normal", true)));
    }
}

TEST_CASE("Print parameters keep internal storage disabled for verification and enabled for the job", "[PrintJob]")
{
    PrintJobTestAgent agent("apply-agent");

    PrintParams verify_params = make_print_job_print_params(agent, false);
    CHECK_FALSE(verify_params.try_emmc_print);
    REQUIRE(agent.applied_values.size() == 1);
    CHECK(agent.applied_values[0] == 0);

    PrintParams job_params{};
    agent.apply_internal_storage_print(job_params, true);
    CHECK(job_params.try_emmc_print);
    REQUIRE(agent.applied_values.size() == 2);
    CHECK(agent.applied_values[1] == 1);
}

TEST_CASE("The LAN upload pre-flight accepts either successful path and reports failure once", "[PrintJob]")
{
    SECTION("working alternate path passes despite failed FTP")
    {
        int fail_calls = 0;
        CHECK(finish_lan_upload_preflight(true, -1, [&] { ++fail_calls; }));
        CHECK(fail_calls == 0);
    }

    SECTION("working alternate path and FTP both pass")
    {
        int fail_calls = 0;
        CHECK(finish_lan_upload_preflight(true, 0, [&] { ++fail_calls; }));
        CHECK(fail_calls == 0);
    }

    SECTION("FTP failure without a working alternate path calls failure once")
    {
        int fail_calls = 0;
        CHECK_FALSE(finish_lan_upload_preflight(false, -1, [&] { ++fail_calls; }));
        CHECK(fail_calls == 1);
    }

    SECTION("failed alternate path with a working FTP upload passes")
    {
        int fail_calls = 0;
        CHECK(finish_lan_upload_preflight(false, 0, [&] { ++fail_calls; }));
        CHECK(fail_calls == 0);
    }

    SECTION("an empty failure callback is safe")
    {
        CHECK_FALSE(finish_lan_upload_preflight(false, -1, std::function<void()>{}));
    }
}
