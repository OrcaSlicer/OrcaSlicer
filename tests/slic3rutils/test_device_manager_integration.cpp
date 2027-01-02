// McpTools.hpp reaches wx's MSW headers through GLCanvas3D.hpp after OCCT has hidden the USER and GDI
// declarations they need; the Windows headers first keep them, as in test_mcp_tools.cpp.
#include "catch2/matchers/catch_matchers.hpp"
#include <libslic3r/CommonDefs.hpp>
#include <slic3r/GUI/PrePrintChecker.hpp>
#include <libslic3r/calib.hpp>
#include <slic3r/GUI/DeviceCore/DevFirmware.h>
#include <slic3r/Utils/PrinterAgentErrors.hpp>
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

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_all.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <libslic3r/ProjectTask.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/DeviceCore/DevConfigUtil.h>
#include <slic3r/GUI/DeviceCore/DevConsole.h>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceCore/DevPresetHost.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/GUI/DeviceErrorDialog.hpp>
#include <slic3r/GUI/DeviceCore/DevFilaBlackList.h>
#include <slic3r/GUI/DeviceCore/DevFilaSystem.h>
#include <slic3r/GUI/DeviceCore/DevExtruderSystem.h>
#include <slic3r/GUI/DeviceCore/DevExtensionTool.h>
#include <slic3r/GUI/DeviceCore/DevFan.h>
#include <slic3r/GUI/DeviceCore/DevFilaAmsSetting.h>
#include <slic3r/GUI/DeviceCore/DevMapping.h>
#include <slic3r/GUI/DeviceCore/DevNozzleSystem.h>
#include <slic3r/GUI/DeviceCore/DevNozzleRack.h>
#include <slic3r/GUI/DeviceCore/ToolDisplayOrder.hpp>
#include <slic3r/GUI/DeviceCore/DevChamber.h>
#include <slic3r/GUI/DeviceCore/DevBed.h>
#include <slic3r/GUI/DeviceCore/DevConfig.h>
#include <slic3r/GUI/DeviceCore/DevCtrl.h>
#include <slic3r/GUI/DeviceCore/DevFilaSwitch.h>
#include <slic3r/GUI/DeviceCore/DevDefs.h>
#include <slic3r/GUI/DeviceCore/DevLamp.h>
#include <slic3r/GUI/DeviceCore/DevPrintOptions.h>
#include <slic3r/GUI/DeviceCore/DevStorage.h>
#include <slic3r/GUI/DeviceCore/DevStatus.h>
#include <slic3r/GUI/DeviceCore/DevAxis.h>
#include <slic3r/GUI/DeviceCore/DevExtensionTool.h>
#include <slic3r/GUI/DeviceCore/DevUpgrade.h>
#include <slic3r/GUI/DeviceCore/DevUtilBackend.h>
#include <slic3r/GUI/FilamentMappingUtils.hpp>
#include <slic3r/GUI/Mcp/McpTools.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <slic3r/GUI/Operations/PrinterOps.hpp>
#include <slic3r/GUI/Printer/StoredPrintWorkflow.hpp>
#include <slic3r/GUI/Printer/PrintHistoryView.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/Widgets/AMSItem.hpp>
#include <slic3r/Utils/CalibUtils.hpp>
#include <slic3r/Utils/MoonrakerOpcp.hpp>
#include <slic3r/Utils/MoonrakerPrinterAgent.hpp>
#include <slic3r/Utils/OPCPCommands.hpp>
#include <libslic3r/AppConfig.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include "catch2/catch_message.hpp"
#include "slic3r/Utils/BBLPrinterAgent.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/json_diff.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>
#include <slic3r/Utils/OrcaCloudServiceAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>
#include <slic3r/Utils/json_diff.hpp>

#include <nlohmann/json.hpp>

#include <wx/colour.h>
#include <wx/datetime.h>
#include <wx/string.h>

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <functional>
#include <ctime>
#include <deque>
#include <memory>
#include <limits>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Slic3r::GUI::MappingSendError;
using Slic3r::GUI::prepare_filament_mapping_for_send;
using json = nlohmann::json;

namespace {

class StubCloudAgent final : public OrcaCloudServiceAgent
{
public:
    StubCloudAgent() : OrcaCloudServiceAgent("") {}

    int get_user_print_info(unsigned int* http_code, std::string* http_body) override
    {
        if (http_code)
            *http_code = 200;
        if (http_body)
            *http_body = R"({"devices":[]})";
        return 0;
    }

    std::string get_user_name() override { return "integration-test-user"; }
};

class TestPrinterAgent final : public OrcaPrinterAgent
{
public:
    explicit TestPrinterAgent(std::string id)
        : OrcaPrinterAgent(""), m_info{std::move(id), "Integration Test Agent", "1.0", "test agent"}
    {
    }

    AgentInfo get_agent_info() override { return m_info; }

    // This test double represents a legacy agent, not OrcaPrinterAgent behavior.
    bool supports_command(const std::string& dev_id, const std::string& command) const override
    {
        return canonical_command_gates ? OrcaPrinterAgent::supports_command(dev_id, command) : true;
    }
    bool canonical_command_gates{false};

    bool supports_feature(const std::string& dev_id, const std::string& feature) const override
    {
        if (feature == "printer_identity")
            return identity_read;
        if (feature == "agent_sends_cloud_connect" || feature == "whole_capability_manifest")
            return m_info.id == ORCA_PRINTER_AGENT_ID;
        return OrcaPrinterAgent::supports_feature(dev_id, feature);
    }
    bool identity_read{false};

    bool allows_internal_storage_print(const std::string& dev_id, const AppConfig* config) const override
    {
        return internal_storage_print_policy ? internal_storage_print_policy(dev_id, config) : false;
    }
    std::function<bool(const std::string&, const AppConfig*)> internal_storage_print_policy;

    using OrcaPrinterAgent::deliver_to_sink;

    // A scanning agent: it reports devices through the callback the host registered.
    bool discovers_on_lan() const override { return true; }
    bool start_discovery(bool start, bool) override
    {
        discovering = start;
        return true;
    }
    int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) override
    {
        discovery_callback = std::move(fn);
        return 0;
    }
    void deliver_discovery(std::string payload) const
    {
        if (discovery_callback)
            discovery_callback(std::move(payload));
    }
    bool discovering{false};
    OnMsgArrivedFn discovery_callback;

    int send_message(std::string dev_id, std::string json_str, int qos, int) override
    {
        sent.emplace_back(qos, json_str);
        last_message = json_str;
        published_device = std::move(dev_id);
        published_message = json::parse(json_str);
        return reply;
    }

    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override
    {
        return send_message(std::move(dev_id), std::move(json_str), qos, flag);
    }

    int connect_printer(const PrinterConnectionParams& params) override
    {
        ++connects;
        connected_ca_file = params.ca_file;
        return 0;
    }
    int connects{0};

    int disconnect_printer() override
    {
        ++disconnects;
        return OrcaPrinterAgent::disconnect_printer();
    }
    int disconnects{0};

    int set_user_selected_machine(std::string dev_id) override
    {
        ++selections;
        return OrcaPrinterAgent::set_user_selected_machine(std::move(dev_id));
    }

    std::string last_message;
    std::vector<std::pair<int, std::string>> sent; // (qos, message) of every send, in order
    std::string published_device;
    json published_message;
    std::string connected_ca_file;
    int reply = 0; // what a send returns: 0 when the printer took the message
    int selections{0};

private:
    AgentInfo m_info;
};

struct ScopedAppConfig
{
    AppConfig config;
};

// One LAN printer inside a device manager, the surroundings a report is read in.
struct ManagedPrinter
{
    ScopedAppConfig app_config;
    NetworkAgent    network{nullptr, std::make_shared<TestPrinterAgent>("integration-agent")};
    DeviceManager   manager{&network, false, &app_config.config};
    MachineObject*  object = nullptr;

    explicit ManagedPrinter(const std::string& dev_id, const std::string& ip)
    {
        BBLocalMachine machine;
        machine.dev_id   = dev_id;
        machine.dev_name = dev_id;
        machine.dev_ip   = ip;
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
    }
};

struct ScopedPrinterModelRegistry
{
    using PrinterModelIdentity = DevPrinterConfigUtil::PrinterModelIdentity;

    explicit ScopedPrinterModelRegistry(std::vector<PrinterModelIdentity> models)
    {
        DevPrinterConfigUtil::set_installed_printer_models(std::move(models));
    }
    ~ScopedPrinterModelRegistry() { DevPrinterConfigUtil::set_installed_printer_models(std::vector<PrinterModelIdentity>{}); }

    ScopedPrinterModelRegistry(const ScopedPrinterModelRegistry&)            = delete;
    ScopedPrinterModelRegistry& operator=(const ScopedPrinterModelRegistry&) = delete;
};

namespace fs = boost::filesystem;

// Points resources_dir() at the repository resources and data_dir() at a temporary folder with
// its own printers/ profile directory, and restores both on destruction.
struct ScopedDeviceDirs
{
    ScopedDeviceDirs()
        : m_previous_resources(resources_dir())
        , m_previous_data(data_dir())
        , m_data(fs::temp_directory_path() / fs::unique_path("orca-device-phase3-%%%%-%%%%"))
    {
        fs::create_directories(m_data / "printers");
        set_resources_dir((fs::path(PROFILES_DIR).parent_path()).string());
        set_data_dir(m_data.string());
    }
    ~ScopedDeviceDirs()
    {
        set_resources_dir(m_previous_resources);
        set_data_dir(m_previous_data);
        boost::system::error_code ec;
        fs::remove_all(m_data, ec);
    }

    void write_printer(const std::string& model, const std::string& text) const
    {
        boost::nowide::ofstream file((m_data / "printers" / (model + ".json")).string());
        file << text;
    }

    ScopedDeviceDirs(const ScopedDeviceDirs&)            = delete;
    ScopedDeviceDirs& operator=(const ScopedDeviceDirs&) = delete;

private:
    std::string m_previous_resources;
    std::string m_previous_data;
    fs::path    m_data;
};

// `model` is the list's dev_model_name; a null one leaves the field out.
std::string machine_list_response(const std::string& provider, const std::string& agent_id,
                                  std::uint64_t generation, const std::string& name, const json& model = nullptr)
{
    json machine;
    machine["dev_id"]      = "integration-device";
    machine["dev_name"]    = name;
    machine["dev_online"]  = true;
    machine["task_status"] = "idle";
    if (!model.is_null())
        machine["dev_model_name"] = model;

    json response;
    response["provider"]   = provider;
    response["agent_id"]   = agent_id;
    response["generation"] = generation;
    response["devices"]    = json::array({machine});
    return response.dump();
}

} // namespace

TEST_CASE("Network agent stamps user-machine responses with request context", "[DeviceManager][integration]")
{
    auto cloud = std::make_shared<StubCloudAgent>();
    NetworkAgent network(cloud, nullptr);
    network.set_printer_agent(std::make_shared<TestPrinterAgent>("integration-agent-a"));

    const std::uint64_t generation_before = network.get_user_machine_list_generation();
    unsigned int        http_code         = 0;
    std::string         body;
    REQUIRE(network.get_user_print_info(&http_code, &body, ORCA_CLOUD_PROVIDER) == 0);

    const json response = json::parse(body);
    CHECK(http_code == 200);
    CHECK(response["provider"] == ORCA_CLOUD_PROVIDER);
    CHECK(response["agent_id"] == "integration-agent-a");
    CHECK(response["generation"] == generation_before + 1);
}

TEST_CASE("Device manager ignores stale cloud machine responses", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("integration-agent"));
    network.set_printer_agent(std::make_shared<TestPrinterAgent>("integration-agent"));
    DeviceManager manager(&network, false, &app_config.config);

    const std::uint64_t current_generation = network.get_user_machine_list_generation();
    manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "integration-agent",
                                                        current_generation, "Fresh name"));

    auto machines = manager.get_user_machinelist();
    REQUIRE(machines.size() == 1);
    REQUIRE(machines.at("integration-device") != nullptr);
    CHECK(machines.at("integration-device")->get_dev_name() == "Fresh name");

    manager.parse_user_print_info(machine_list_response(BBL_CLOUD_PROVIDER, "integration-agent",
                                                        current_generation, "Stale provider"));
    manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "other-agent",
                                                        current_generation, "Stale agent"));
    manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "integration-agent",
                                                        current_generation + 1, "Stale generation"));

    machines = manager.get_user_machinelist();
    REQUIRE(machines.size() == 1);
    CHECK(machines.at("integration-device")->get_dev_name() == "Fresh name");
}

TEST_CASE("Device manager filters and rehomes devices by printer-agent ownership", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent_a = std::make_shared<TestPrinterAgent>("integration-agent-a");
    auto agent_b = std::make_shared<TestPrinterAgent>("integration-agent-b");
    NetworkAgent network(nullptr, agent_a);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "integration-lan-device";
    machine.dev_name     = "Integration LAN device";
    machine.dev_ip       = "192.0.2.10";
    machine.printer_type = "C11";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    CHECK(object->printer_agent_id == "integration-agent-a");
    CHECK(manager.get_my_machine_list("integration-agent-a").count(machine.dev_id) == 1);
    CHECK(manager.get_my_machine_list("integration-agent-b").empty());

    network.set_printer_agent(agent_b);
    CHECK(manager.get_my_machine_list("integration-agent-b").empty());

    manager.on_machine_alive(R"({
        "dev_name":"Rediscovered device",
        "dev_id":"integration-lan-device",
        "dev_ip":"192.0.2.10",
        "dev_type":"C11",
        "dev_signal":"strong",
        "connect_type":"lan",
        "bind_state":"free"
    })", "integration-agent-b");

    // Passive discovery does not move the device; the live agent rebinds it explicitly.
    CHECK(object->printer_agent_id == "integration-agent-a");
    CHECK(manager.get_my_machine_list("integration-agent-b").empty());

    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "access-code") == object);
    CHECK(object->printer_agent_id == "integration-agent-b");
    CHECK(manager.get_my_machine_list("integration-agent-a").empty());
    CHECK(manager.get_my_machine_list("integration-agent-b").count(machine.dev_id) == 1);
}

namespace {
std::string discovery_payload(const std::string& dev_id, const std::string& ip)
{
    return json{{"dev_name", "Discovered " + dev_id}, {"dev_id", dev_id},          {"dev_ip", ip},
                {"dev_type", ""},                     {"dev_signal", "strong"},    {"connect_type", "lan"},
                {"bind_state", "free"}}
        .dump();
}

// Both agents scan; the first one to see a device owns it. `queue` runs events at once.
struct TwoDiscoveringAgents
{
    ScopedAppConfig app_config;
    std::shared_ptr<TestPrinterAgent> agent_a = std::make_shared<TestPrinterAgent>("discovery-agent-a");
    std::shared_ptr<TestPrinterAgent> agent_b = std::make_shared<TestPrinterAgent>("discovery-agent-b");
    NetworkAgent network{nullptr, agent_a};
    DeviceManager manager{&network, false, &app_config.config};

    TwoDiscoveringAgents()
    {
        network.set_queue_on_main_fn([](std::function<void()> fn) { fn(); });
        network.set_on_discovery_fn([this](const std::string& agent_id, std::string payload) {
            manager.on_machine_alive(std::move(payload), agent_id);
        });
        network.sync_discovery({agent_a, agent_b}, {});
    }
};
} // namespace

TEST_CASE("Devices discovered by two agents at once are each recorded under their finder", "[DeviceManager][integration]")
{
    TwoDiscoveringAgents rig;
    REQUIRE(rig.network.is_discovering("discovery-agent-a"));
    REQUIRE(rig.network.is_discovering("discovery-agent-b"));

    rig.agent_a->deliver_discovery(discovery_payload("device-found-by-a", "192.0.2.50"));
    rig.agent_b->deliver_discovery(discovery_payload("device-found-by-b", "192.0.2.51"));

    MachineObject* from_a = rig.manager.get_local_machine("device-found-by-a");
    MachineObject* from_b = rig.manager.get_local_machine("device-found-by-b");
    REQUIRE(from_a != nullptr);
    REQUIRE(from_b != nullptr);
    CHECK(from_a->printer_agent_id == "discovery-agent-a");
    CHECK(from_b->printer_agent_id == "discovery-agent-b");
}

TEST_CASE("A discovery from another agent does not take over an owned device", "[DeviceManager][integration]")
{
    TwoDiscoveringAgents rig;
    rig.agent_a->deliver_discovery(discovery_payload("contested-device", "192.0.2.52"));
    rig.agent_b->deliver_discovery(discovery_payload("contested-device", "192.0.2.99"));

    MachineObject* object = rig.manager.get_local_machine("contested-device");
    REQUIRE(object != nullptr);
    CHECK(object->printer_agent_id == "discovery-agent-a");
    CHECK(object->get_dev_ip() == "192.0.2.52");
    CHECK(rig.manager.get_my_machine_list("discovery-agent-b").empty());
}

TEST_CASE("An agent switch keeps the devices the other agents discovered", "[DeviceManager][integration]")
{
    TwoDiscoveringAgents rig;
    rig.agent_a->deliver_discovery(discovery_payload("device-found-by-a", "192.0.2.50"));
    rig.agent_b->deliver_discovery(discovery_payload("device-found-by-b", "192.0.2.51"));

    rig.network.set_printer_agent(rig.agent_b);
    rig.manager.clear_other_devices();

    CHECK(rig.manager.get_local_machine("device-found-by-a") != nullptr);
    CHECK(rig.manager.get_local_machine("device-found-by-b") != nullptr);

    // Discovery on the agent that left the live role keeps running and keeps reporting.
    CHECK(rig.network.is_discovering("discovery-agent-a"));
    rig.agent_a->deliver_discovery(discovery_payload("late-device-found-by-a", "192.0.2.53"));
    REQUIRE(rig.manager.get_local_machine("late-device-found-by-a") != nullptr);
    CHECK(rig.manager.get_local_machine("late-device-found-by-a")->printer_agent_id == "discovery-agent-a");
}

// The add-by-address dialog can save a typed https://host:port, while discovery only ever
// reports host:port. Writing the bare address back would drop the session to ws://.
TEST_CASE("A discovery sighting keeps the https scheme of the same LAN endpoint", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id   = "tls-lan-device";
    machine.dev_name = "TLS LAN printer";
    machine.dev_ip   = "https://192.0.2.10:8080";
    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    REQUIRE(object->get_dev_ip() == "https://192.0.2.10:8080");

    // The same endpoint sighted without a scheme keeps the stored one. connection_name is
    // written by the address-change branch only for an existing device, so its staying empty
    // shows this sighting was not taken for a change, while the one below was.
    manager.on_machine_alive(R"({
        "dev_name":"TLS LAN printer",
        "dev_id":"tls-lan-device",
        "dev_ip":"192.0.2.10:8080",
        "dev_type":"",
        "dev_signal":"strong",
        "connect_type":"lan",
        "bind_state":"free",
        "connection_name":"eth"
    })", "integration-agent");
    CHECK(object->get_dev_ip() == "https://192.0.2.10:8080");
    CHECK(object->dev_connection_name.empty());

    // A different port is a different endpoint: the sighted address replaces it as reported.
    manager.on_machine_alive(R"({
        "dev_name":"TLS LAN printer",
        "dev_id":"tls-lan-device",
        "dev_ip":"192.0.2.10:9000",
        "dev_type":"",
        "dev_signal":"strong",
        "connect_type":"lan",
        "bind_state":"free",
        "connection_name":"eth"
    })", "integration-agent");
    CHECK(object->get_dev_ip() == "192.0.2.10:9000");
    CHECK(object->dev_connection_name == "eth");
}

TEST_CASE("The live agent takes over a device another agent only found", "[DeviceManager][integration]")
{
    TwoDiscoveringAgents rig; // agent a is live
    // A device saved before agents were recorded has no owner, so it counts as only found.
    const bool saved_without_owner = GENERATE(false, true);
    CAPTURE(saved_without_owner);
    if (saved_without_owner) {
        BBLocalMachine saved;
        saved.dev_id = "contested-device";
        saved.dev_ip = "192.0.2.60";
        rig.app_config.config.update_local_machine(saved);
    }
    rig.agent_b->deliver_discovery(discovery_payload("contested-device", "192.0.2.60"));
    REQUIRE(rig.manager.get_local_machine("contested-device") != nullptr);
    REQUIRE(rig.manager.get_local_machine("contested-device")->printer_agent_id == "discovery-agent-b");

    rig.agent_a->deliver_discovery(discovery_payload("contested-device", "192.0.2.61"));
    MachineObject* object = rig.manager.get_local_machine("contested-device");
    REQUIRE(object != nullptr);
    CHECK(object->printer_agent_id == "discovery-agent-a");
    CHECK(object->get_dev_ip() == "192.0.2.61");
    CHECK(rig.manager.get_my_machine_list("discovery-agent-b").empty());
}

TEST_CASE("The live agent leaves another agent's saved or connected device alone", "[DeviceManager][integration]")
{
    TwoDiscoveringAgents rig; // agent a is live
    rig.agent_b->deliver_discovery(discovery_payload("held-device", "192.0.2.62"));
    REQUIRE(rig.manager.get_local_machine("held-device") != nullptr);

    const std::string held = GENERATE(as<std::string>{}, "saved", "connected");
    CAPTURE(held);
    if (held == "saved") {
        BBLocalMachine saved;
        saved.dev_id           = "held-device";
        saved.dev_ip           = "192.0.2.62";
        saved.printer_agent_id = "discovery-agent-b";
        rig.app_config.config.update_local_machine(saved);
    } else {
        rig.manager.set_local_selected_machine("held-device");
    }

    rig.agent_a->deliver_discovery(discovery_payload("held-device", "192.0.2.63"));
    MachineObject* object = rig.manager.get_local_machine("held-device");
    REQUIRE(object != nullptr);
    CHECK(object->printer_agent_id == "discovery-agent-b");
    CHECK(object->get_dev_ip() == "192.0.2.62");
}

TEST_CASE("A device in one agent's cloud list goes to another agent only when that agent is live", "[DeviceManager][integration]")
{
    TwoDiscoveringAgents rig; // agent a is live and fetched the cloud list
    rig.manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "discovery-agent-a",
                                                            rig.network.get_user_machine_list_generation(), "Cloud printer"));
    const auto user = rig.manager.get_user_machinelist();
    REQUIRE(user.count("integration-device") == 1);
    REQUIRE(user.at("integration-device")->printer_agent_id == "discovery-agent-a");

    // The list is fetched by the agent live at the time, so after a switch the live agent re-owns it.
    const bool b_live = GENERATE(false, true);
    CAPTURE(b_live);
    if (b_live)
        rig.network.set_printer_agent(rig.agent_b);

    rig.agent_b->deliver_discovery(discovery_payload("integration-device", "192.0.2.70"));
    const std::string owner = b_live ? "discovery-agent-b" : "discovery-agent-a";
    CHECK(user.at("integration-device")->printer_agent_id == owner);
    MachineObject* local = rig.manager.get_local_machine("integration-device");
    CHECK((local != nullptr) == b_live);
    if (local != nullptr)
        CHECK(local->printer_agent_id == "discovery-agent-b");
}

TEST_CASE("The agent that owns a cloud-listed device updates it from discovery", "[DeviceManager][integration]")
{
    TwoDiscoveringAgents rig; // agent a is live and fetched the cloud list
    rig.manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "discovery-agent-a",
                                                            rig.network.get_user_machine_list_generation(), "Cloud printer"));
    const auto user = rig.manager.get_user_machinelist();
    REQUIRE(user.count("integration-device") == 1);

    rig.agent_a->deliver_discovery(discovery_payload("integration-device", "192.0.2.71"));
    MachineObject* cloud = user.at("integration-device");
    CHECK(cloud->printer_agent_id == "discovery-agent-a");
    CHECK(cloud->get_dev_ip() == "192.0.2.71");
    REQUIRE(rig.manager.get_local_machine("integration-device") != nullptr);
    CHECK(rig.manager.get_local_machine("integration-device")->printer_agent_id == "discovery-agent-a");
}

TEST_CASE("A saved printer model is unverified until the printer advertises it", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});
    ScopedAppConfig app_config;
    const std::string agent_id = "integration-agent";
    BBLocalMachine saved;
    saved.dev_id           = "saved-model-device";
    saved.dev_name         = "Saved model printer";
    saved.dev_ip           = "192.0.2.30";
    saved.printer_type     = "C11";
    saved.printer_agent_id = agent_id;
    saved.access_code      = "access-code";
    app_config.config.update_local_machine(saved);

    auto agent = std::make_shared<TestPrinterAgent>(agent_id);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    MachineObject* object = manager.get_local_machine(saved.dev_id);
    REQUIRE(object != nullptr);
    CHECK(object->printer_type == "C11");
    CHECK_FALSE(object->has_advertised_printer_model());

    // An empty dev_type makes no model claim and must not confirm the saved identity.
    manager.on_machine_alive(R"({
        "dev_name":"Saved model printer",
        "dev_id":"saved-model-device",
        "dev_ip":"192.0.2.30",
        "dev_type":"",
        "dev_signal":"strong",
        "connect_type":"lan",
        "bind_state":"free"
    })", agent_id);
    CHECK_FALSE(object->has_advertised_printer_model());

    // Any agent can advertise the model; no agent-specific list governs identity.
    manager.on_machine_alive(R"({
        "dev_name":"Saved model printer",
        "dev_id":"saved-model-device",
        "dev_ip":"192.0.2.30",
        "dev_type":"C11",
        "dev_signal":"strong",
        "connect_type":"lan",
        "bind_state":"free"
    })", agent_id);
    CHECK(object->printer_type == "C11");
    CHECK(object->has_advertised_printer_model());
}

TEST_CASE("Only a model reported by the printer is marked advertised on insert", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine preset_model;
    preset_model.dev_id       = "preset-model-device";
    preset_model.dev_name     = "Preset model printer";
    preset_model.dev_ip       = "192.0.2.31";
    preset_model.printer_type = "C11";
    MachineObject* preset_object = manager.insert_local_device(preset_model, "lan", "free", "", "access-code");
    REQUIRE(preset_object != nullptr);
    CHECK(preset_object->printer_type == "C11");
    CHECK_FALSE(preset_object->has_advertised_printer_model());
    // An unverified preset-derived model must not block compatibility checks.
    CHECK(DevPrinterConfigUtil::is_printer_model_compatible("C11", *preset_object));

    BBLocalMachine advertised_model;
    advertised_model.dev_id       = "advertised-model-device";
    advertised_model.dev_name     = "Advertised model printer";
    advertised_model.dev_ip       = "192.0.2.32";
    advertised_model.printer_type = "C11";
    MachineObject* advertised_object = manager.insert_local_device(advertised_model, "lan", "free", "", "access-code", true);
    REQUIRE(advertised_object != nullptr);
    CHECK(advertised_object->printer_type == "C11");
    CHECK(advertised_object->has_advertised_printer_model());
}

TEST_CASE("An unrecognized advertised model stays unknown and does not block", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine unknown_model;
    unknown_model.dev_id       = "unknown-model-device";
    unknown_model.dev_name     = "Unknown model printer";
    unknown_model.dev_ip       = "192.0.2.33";
    unknown_model.printer_type = "NewModel";
    MachineObject* unknown_object = manager.insert_local_device(unknown_model, "lan", "free", "", "access-code", true);
    REQUIRE(unknown_object != nullptr);
    CHECK(unknown_object->printer_type.empty());
    CHECK_FALSE(unknown_object->has_advertised_printer_model());
    CHECK(DevPrinterConfigUtil::is_optional_printer_model_id("NewModel"));
    CHECK(DevPrinterConfigUtil::is_printer_model_compatible("C11", *unknown_object));

    // A later positive report of a different unrecognized model also clears the old identity.
    BBLocalMachine known_model;
    known_model.dev_id       = "known-model-device";
    known_model.dev_name     = "Known model printer";
    known_model.dev_ip       = "192.0.2.34";
    known_model.printer_type = "C11";
    MachineObject* known_object = manager.insert_local_device(known_model, "lan", "free", "", "access-code", true);
    REQUIRE(known_object != nullptr);
    REQUIRE(known_object->has_advertised_printer_model());

    manager.on_machine_alive(R"({
        "dev_name":"Known model printer",
        "dev_id":"known-model-device",
        "dev_ip":"192.0.2.34",
        "dev_type":"NewModel",
        "dev_signal":"strong",
        "connect_type":"lan",
        "bind_state":"free"
    })", "integration-agent");
    CHECK(known_object->printer_type.empty());
    CHECK_FALSE(known_object->has_advertised_printer_model());
}

TEST_CASE("A model that is no longer advertised is no longer reported", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "stale-report-device";
    machine.dev_name     = "Stale report printer";
    machine.dev_ip       = "192.0.2.36";
    machine.printer_type = "NewModel";
    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code", true);
    REQUIRE(object != nullptr);
    CHECK(object->reported_printer_model == "NewModel");

    // A preset's model is not the printer's report: a sync must not offer a switch for the old one.
    machine.printer_type = "C11";
    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "access-code") == object);
    CHECK_FALSE(object->has_advertised_printer_model());
    CHECK(object->reported_printer_model.empty());
}

TEST_CASE("An OrcaCloud printer's model follows the latest list", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"vendor-known-model", {"vendor-known-model", "Known Model"}}});
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    const auto list_model = [&](const json& model) {
        manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "integration-agent",
                                                            network.get_user_machine_list_generation(), "Cloud printer", model));
    };

    list_model("vendor-known-model");
    const auto machines = manager.get_user_machinelist();
    REQUIRE(machines.count("integration-device") == 1);
    const MachineObject* object = machines.at("integration-device");
    REQUIRE(object != nullptr);
    CHECK(object->printer_type == "vendor-known-model");
    CHECK(object->has_advertised_printer_model());
    CHECK(object->reported_printer_model == "vendor-known-model");

    SECTION("an id no installed profile has is reported but unknown")
    {
        list_model("other-vendor-model");
        CHECK(object->printer_type.empty());
        CHECK_FALSE(object->has_advertised_printer_model());
        CHECK(object->reported_printer_model == "other-vendor-model");
    }

    SECTION("no id leaves no model")
    {
        const json no_model = GENERATE(json(nullptr), json(""));
        CAPTURE(no_model);
        list_model(no_model);
        CHECK(object->printer_type.empty());
        CHECK_FALSE(object->has_advertised_printer_model());
        CHECK(object->reported_printer_model.empty());
    }
}

TEST_CASE("A Bambu cloud list without a model keeps the one the printer reported", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    const auto list_model = [&](const json& model) {
        manager.parse_user_print_info(machine_list_response(BBL_CLOUD_PROVIDER, BBL_PRINTER_AGENT_ID,
                                                            network.get_user_machine_list_generation(), "Bambu printer", model));
    };

    list_model("C11");
    list_model(nullptr);
    const auto machines = manager.get_user_machinelist();
    REQUIRE(machines.count("integration-device") == 1);
    const MachineObject* object = machines.at("integration-device");
    REQUIRE(object != nullptr);
    CHECK(object->printer_type == "C11");
    CHECK(object->has_advertised_printer_model());
    CHECK(object->reported_printer_model == "C11");
}

TEST_CASE("An installed vendor model name resolves to its canonical id", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"Qidi-Q2", {"Qidi-Q2", "Qidi Q2"}}});
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("Qidi-Q2") == "Qidi-Q2");
    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("Qidi Q2") == "Qidi-Q2");

    BBLocalMachine machine;
    machine.dev_id       = "qidi-model-device";
    machine.dev_name     = "Qidi printer";
    machine.dev_ip       = "192.0.2.35";
    machine.printer_type = "Qidi Q2";
    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code", true);
    REQUIRE(object != nullptr);
    CHECK(object->printer_type == "Qidi-Q2");
    CHECK(object->has_advertised_printer_model());
    CHECK(DevPrinterConfigUtil::is_printer_model_compatible("Qidi-Q2", *object));
    // An alias/name on the source side is normalized before equality.
    CHECK(DevPrinterConfigUtil::is_printer_model_compatible("Qidi Q2", *object));
}

TEST_CASE("An installed upgrade kit changes the shown model but not the advertised identity", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}},
                                               {"C12", {"C12", "Bambu Lab P1P + Upgrade Kit"}}});
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine p1p;
    p1p.dev_id       = "upgrade-kit-device";
    p1p.dev_name     = "P1P with upgrade kit";
    p1p.dev_ip       = "192.0.2.36";
    p1p.printer_type = "C11";
    MachineObject* object = manager.insert_local_device(p1p, "lan", "free", "", "access-code", true);
    REQUIRE(object != nullptr);
    object->is_support_upgrade_kit = true;
    object->installed_upgrade_kit  = true;

    // The printer still advertises C11; only the effective model used for preset comparison is C12.
    CHECK(object->printer_type == "C11");
    CHECK(object->has_advertised_printer_model());
    CHECK(object->get_show_printer_type() == "C12");
}

TEST_CASE("Model recognition follows the live registry and keeps Bambu legacy aliases", "[DeviceManager][integration]")
{
    DevPrinterConfigUtil::set_installed_printer_models(std::vector<DevPrinterConfigUtil::PrinterModelIdentity>{});
    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("C11").empty());
    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("3DPrinter-X1") == "BL-P002");
    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("3DPrinter-X1-Carbon") == "BL-P001");

    {
        // A duplicated profile model entry with the same id is profile data, not an identity
        // conflict; the id still resolves.
        const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}},
                                                   {"C11", {"C11", "Bambu Lab P1P"}}});
        CHECK(DevPrinterConfigUtil::resolve_printer_model_id("C11") == "C11");
        CHECK(DevPrinterConfigUtil::resolve_printer_model_id("Bambu Lab P1P") == "C11");
    }
    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("C11").empty());
}

TEST_CASE("An installed model resolves to its preset vendor", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}, "BBL"},
                                               {"Qidi-Q2", {"Qidi-Q2", "Qidi Q2"}, "Qidi"}});

    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("C11") == "BBL");
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("Bambu Lab P1P") == "BBL");
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("Qidi Q2") == "Qidi");
}

TEST_CASE("An unknown or unadvertised model has no preset vendor", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}, "BBL"}});

    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("").empty());
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("NewModel").empty());
    // The legacy Bambu name maps to a canonical id, but that id is not installed here.
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("3DPrinter-X1").empty());
}

TEST_CASE("A model claimed by two vendors resolves to no vendor", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"ModelX", {"ModelX"}, "VendorA"},
                                               {"ModelX", {"ModelX"}, "VendorB"}});

    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("ModelX") == "ModelX");
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("ModelX").empty());
}

TEST_CASE("A model alias shared by two vendors does not confer a vendor", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"A-1", {"A-1", "Shared Name"}, "VendorA"},
                                               {"B-1", {"B-1", "Shared Name"}, "VendorB"}});

    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("Shared Name").empty());
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("Shared Name").empty());
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("A-1") == "VendorA");
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("B-1") == "VendorB");
}

TEST_CASE("A model registered without a vendor has no preset vendor", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});

    CHECK(DevPrinterConfigUtil::resolve_printer_model_id("C11") == "C11");
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("C11").empty());
}

TEST_CASE("A Bambu legacy model name resolves through the installed vendor", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"BL-P002", {"BL-P002"}, "BBL"}});

    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("3DPrinter-X1") == "BBL");
    CHECK(DevPrinterConfigUtil::resolve_printer_vendor_id("BL-P002") == "BBL");
}

TEST_CASE("A capability report advertises its printer model without capability flags", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}},
                                               {"C12", {"C12", "Bambu Lab P1P + Upgrade Kit"}}});
    ManagedPrinter printer("capability-model-device", "192.0.2.40");
    MachineObject& object = *printer.object;
    REQUIRE_FALSE(object.has_advertised_printer_model());

    // No flags object: the model identity alone is a complete advertisement.
    object.apply_capability_manifest(json::parse(R"({
        "command":"get_capabilities",
        "capabilities":{"machine_model":{"model_id":"Bambu Lab P1P"}}
    })"));
    CHECK(object.printer_type == "C11");
    CHECK(object.has_advertised_printer_model());
    CHECK(object.reported_printer_model == "Bambu Lab P1P");

    // A later report of a different model replaces the earlier one.
    object.apply_capability_manifest(json::parse(R"({
        "command":"get_capabilities",
        "capabilities":{"machine_model":{"model_id":"C12"}}
    })"));
    CHECK(object.printer_type == "C12");
    CHECK(object.has_advertised_printer_model());
}

TEST_CASE("An unrecognized capability model leaves the printer identity unknown", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});
    ManagedPrinter printer("capability-model-device", "192.0.2.40");
    MachineObject& object = *printer.object;
    object.apply_capability_manifest(json::parse(R"({
        "command":"get_capabilities",
        "capabilities":{"machine_model":{"model_id":"C11"}}
    })"));
    REQUIRE(object.has_advertised_printer_model());

    // A nonempty report that matches no installed model is still a claim: the old identity goes.
    object.apply_capability_manifest(json::parse(R"({
        "command":"get_capabilities",
        "capabilities":{"machine_model":{"model_id":"NewModel"}}
    })"));
    CHECK(object.printer_type.empty());
    CHECK_FALSE(object.has_advertised_printer_model());
    // The id is kept as the printer reported it, so the printer counts as an unknown model, not an unidentified one.
    CHECK(object.reported_printer_model == "NewModel");
}

TEST_CASE("A missing or malformed capability model does not clear an advertised printer", "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11", "Bambu Lab P1P"}}});
    ManagedPrinter printer("capability-model-device", "192.0.2.40");
    MachineObject& object = *printer.object;

    const std::string payload = GENERATE(
        std::string(R"({"command":"get_capabilities"})"),
        std::string(R"({"command":"get_capabilities","capabilities":null})"),
        std::string(R"({"command":"get_capabilities","capabilities":{}})"),
        std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":{}}})"),
        std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":"not an object"}})"),
        std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":{"model_id":""}}})"),
        std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":{"model_id":42}}})"));
    INFO(payload);

    object.apply_capability_manifest(json::parse(R"({
        "command":"get_capabilities",
        "capabilities":{"machine_model":{"model_id":"C11"}}
    })"));
    REQUIRE(object.has_advertised_printer_model());

    object.apply_capability_manifest(json::parse(payload));
    CHECK(object.printer_type == "C11");
    CHECK(object.has_advertised_printer_model());
}

TEST_CASE("A manifest without a model clears it only when the agent has read the printer's identity",
          "[DeviceManager][integration]")
{
    const ScopedPrinterModelRegistry registry({{"C11", {"C11"}}, {"C12", {"C12"}}});
    auto          agent = std::make_shared<TestPrinterAgent>("moonraker");
    NetworkAgent  network(nullptr, agent);
    MachineObject object(nullptr, &network, "test", "identity-device", "127.0.0.1");
    object.printer_agent_id         = "moonraker";
    object.printer_type             = "C12";
    object.printer_model_advertised = true;
    object.reported_printer_model   = "C12";

    const std::string without_model = GENERATE(
        std::string(R"({"command":"get_capabilities"})"),
        std::string(R"({"command":"get_capabilities","capabilities":{}})"),
        std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":null}})"),
        std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":{}}})"));
    INFO(without_model);

    SECTION("identity read, no model") {
        agent->identity_read = true;
        object.apply_capability_manifest(json::parse(without_model));
        CHECK(object.printer_type.empty());
        CHECK_FALSE(object.printer_model_advertised);
        CHECK(object.reported_printer_model.empty());
    }
    SECTION("identity not read, no model") {
        object.apply_capability_manifest(json::parse(without_model));
        CHECK(object.printer_type == "C12");
        CHECK(object.printer_model_advertised);
        CHECK(object.reported_printer_model == "C12");
    }
    SECTION("identity read, a model") {
        agent->identity_read = true;
        object.apply_capability_manifest(json::parse(R"({
            "command":"get_capabilities",
            "capabilities":{"machine_model":{"model_id":"C11"}}
        })"));
        CHECK(object.printer_type == "C11");
        CHECK(object.printer_model_advertised);
        CHECK(object.reported_printer_model == "C11");
    }
    SECTION("identity read, a malformed model") {
        agent->identity_read = true;
        const std::string malformed = GENERATE(
            std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":"not an object"}})"),
            std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":{"model_id":""}}})"),
            std::string(R"({"command":"get_capabilities","capabilities":{"machine_model":{"model_id":42}}})"));
        INFO(malformed);
        object.apply_capability_manifest(json::parse(malformed));
        CHECK(object.printer_type == "C12");
        CHECK(object.printer_model_advertised);
        CHECK(object.reported_printer_model == "C12");
    }
}

TEST_CASE("Network agent rejects capability queries for a different device owner", "[DeviceManager][integration]")
{
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("bbl"));

    CHECK(network.owns_agent("bbl"));
    CHECK_FALSE(network.owns_agent("orca"));
    CHECK(network.supports_command("bbl", "device", "print.ams_control"));
    CHECK_FALSE(network.supports_command("orca", "device", "print.ams_control"));
    CHECK_FALSE(network.supports_feature("orca", "device", "filament_mapping"));

    // The mapping dialect follows the same ownership: a printer under the Bambu agent never takes
    // OPCP's, nor does one recorded as the Orca agent's while another agent is live.
    MachineObject bbl_printer(nullptr, &network, "test", "bbl-owner", "127.0.0.1");
    bbl_printer.printer_agent_id = "bbl";
    CHECK_FALSE(bbl_printer.printer_uses_filament_mapping());
    MachineObject stranded(nullptr, &network, "test", "orca-under-bbl", "127.0.0.1");
    stranded.printer_agent_id = "orca";
    CHECK_FALSE(stranded.printer_uses_filament_mapping());

    NetworkAgent orca_network(nullptr, std::make_shared<TestPrinterAgent>("orca"));
    MachineObject orca_printer(nullptr, &orca_network, "test", "orca-owner", "127.0.0.1");
    orca_printer.printer_agent_id = "orca";
    CHECK(orca_printer.printer_uses_filament_mapping());
    MachineObject other_under_orca(nullptr, &orca_network, "test", "bbl-under-orca", "127.0.0.1");
    other_under_orca.printer_agent_id = "bbl";
    CHECK_FALSE(other_under_orca.printer_uses_filament_mapping());
}

// Send-time mapping policy belongs to the printer agent's dialect, not to an
// agent id: the Orca dialect gets the no-AMS normalization plus both refusals.
TEST_CASE("Per-print mapping send policy follows the owning agent's dialect", "[DeviceManager][integration]")
{
    auto orca_agent = std::make_shared<TestPrinterAgent>("orca");
    NetworkAgent network(nullptr, orca_agent);
    MachineObject obj(nullptr, &network, "test", "orca-mapping-policy", "127.0.0.1");
    obj.printer_agent_id = "orca";

    // No AMS: the auto-selected external spool is dropped before the capability
    // gate, so it cannot refuse a print nobody mapped.
    std::string external_only = R"([{"ams_id":255,"slot_id":0}])";
    CHECK(prepare_filament_mapping_for_send(&obj, external_only, {}) == MappingSendError::none);
    CHECK(external_only.empty());

    // An AMS makes that a real target, but nothing advertised the capability yet.
    obj.GetFilaSystem()->GetAmsList()["0"] = new DevAms("0", 0, DevAms::AMS);
    std::string mapped = R"([{"ams_id":0,"slot_id":0}])";
    CHECK(prepare_filament_mapping_for_send(&obj, mapped, {}) == MappingSendError::unsupported);
    CHECK(mapped == R"([{"ams_id":0,"slot_id":0}])"); // the refusal leaves it intact

    // Once the connector advertises the capability the mapping passes the gate.
    orca_agent->deliver_to_sink(obj.get_dev_id(),
                        R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_filament_mapping":true}}}})",
                        false);
    CHECK(obj.printer_supports_feature("filament_mapping"));
    CHECK(prepare_filament_mapping_for_send(&obj, mapped, {}) == MappingSendError::none);

    // An unrecorded owner still sends through the active agent, so it takes
    // that agent's dialect too rather than falling back to the legacy payload.
    MachineObject unowned(nullptr, &network, "test", "orca-unowned", "127.0.0.1");
    CHECK(unowned.printer_agent_id.empty());
    CHECK(unowned.printer_uses_filament_mapping());
    std::string unowned_external = R"([{"ams_id":255,"slot_id":0}])";
    CHECK(prepare_filament_mapping_for_send(&unowned, unowned_external, {}) == MappingSendError::none);
    CHECK(unowned_external.empty()); // the Orca normalization ran

    // A partially mapped print is refused even while the capability holds.
    FilamentInfo mapped_entry;
    mapped_entry.ams_id = "0";
    mapped_entry.slot_id = "0";
    FilamentInfo unmapped_entry;
    CHECK(prepare_filament_mapping_for_send(&obj, mapped, {mapped_entry, unmapped_entry}) ==
          MappingSendError::incomplete);
}

// The legacy payload is the thing being protected: no normalization, no refusal.
TEST_CASE("A legacy printer agent keeps its mapping payload untouched", "[DeviceManager][integration]")
{
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("bbl"));
    MachineObject obj(nullptr, &network, "test", "bbl-mapping-policy", "127.0.0.1");
    obj.printer_agent_id = "bbl";

    FilamentInfo mapped_entry;
    mapped_entry.ams_id = "0";
    mapped_entry.slot_id = "0";
    FilamentInfo unmapped_entry;

    std::string external_only = R"([{"ams_id":255,"slot_id":0}])";
    CHECK(prepare_filament_mapping_for_send(&obj, external_only, {mapped_entry, unmapped_entry}) ==
          MappingSendError::none);
    CHECK(external_only == R"([{"ams_id":255,"slot_id":0}])");
}

namespace {
// An OPCP printer for the per-print mapping policy: on LAN or Cloud, with or without a box, and taking a
// filament mapping or not, which its manifest says with the flag support_filament_mapping.
struct MappingRig
{
    std::shared_ptr<TestPrinterAgent> agent = std::make_shared<TestPrinterAgent>("orca");
    NetworkAgent                      network{nullptr, agent};
    MachineObject                     obj{nullptr, &network, "test", "orca-mapping-rig", "127.0.0.1"};

    MappingRig(bool lan, bool has_box, bool takes_mapping = true)
    {
        obj.printer_agent_id    = "orca";
        obj.dev_connection_type = lan ? "lan" : "cloud";
        if (has_box)
            obj.GetFilaSystem()->GetAmsList()["0"] = new DevAms("0", 0, DevAms::AMS);
        const json manifest = {{"info",
                                {{"command", "get_capabilities"},
                                 {"result", 0},
                                 {"capabilities", {{"flags", {{"support_filament_mapping", takes_mapping}}}}}}}};
        agent->deliver_to_sink(obj.get_dev_id(), manifest.dump(), false);
    }
};
} // namespace

TEST_CASE("An OPCP printer with a box that takes a mapping gets the automatic one, on the LAN and through the Cloud",
          "[DeviceManager][integration]")
{
    using Slic3r::GUI::sends_automatic_filament_mapping;
    FilamentInfo first;  first.ams_id  = "0"; first.slot_id  = "4";
    FilamentInfo second; second.ams_id = "0"; second.slot_id = "1";
    const std::string automatic_map = R"([{"ams_id":0,"slot_id":4,"extruder_id":0},{"ams_id":0,"slot_id":1,"extruder_id":0}])";

    const bool lan = GENERATE(true, false);
    MappingRig rig(lan, /*has_box=*/true);
    CHECK(sends_automatic_filament_mapping(&rig.obj));
    std::string automatic = automatic_map;
    CHECK(prepare_filament_mapping_for_send(&rig.obj, automatic, {first, second}, /*has_user_selection=*/false) ==
          MappingSendError::none);
    CHECK(automatic == automatic_map);
}

TEST_CASE("An automatic mapping is left out where the printer takes none, and a picked one is refused there",
          "[DeviceManager][integration]")
{
    using Slic3r::GUI::sends_automatic_filament_mapping;
    FilamentInfo first; first.ams_id = "0"; first.slot_id = "0";
    const std::string map = R"([{"ams_id":0,"slot_id":0}])";

    const bool lan = GENERATE(true, false);
    MappingRig rig(lan, /*has_box=*/true, /*takes_mapping=*/false);
    CHECK_FALSE(sends_automatic_filament_mapping(&rig.obj));

    std::string automatic = map;
    CHECK(prepare_filament_mapping_for_send(&rig.obj, automatic, {first}, /*has_user_selection=*/false) == MappingSendError::none);
    CHECK(automatic.empty());

    // A slot the user picked is refused rather than dropped.
    std::string chosen = map;
    CHECK(prepare_filament_mapping_for_send(&rig.obj, chosen, {first}, /*has_user_selection=*/true) == MappingSendError::unsupported);
    CHECK(chosen == map);
}

TEST_CASE("A printer with no box gets no mapping, automatic or picked", "[DeviceManager][integration]")
{
    using Slic3r::GUI::sends_automatic_filament_mapping;
    // A toolchanger without boxes: every filament comes from a tool's spool holder, which the tool numbers decide.
    MappingRig rig(/*lan=*/true, /*has_box=*/false);
    CHECK_FALSE(sends_automatic_filament_mapping(&rig.obj));
    FilamentInfo holder; holder.ams_id = "251"; holder.slot_id = "0";

    const bool picked = GENERATE(false, true);
    std::string map = R"([{"ams_id":255,"slot_id":0,"extruder_id":0},{"ams_id":251,"slot_id":0,"extruder_id":4}])";
    CHECK(prepare_filament_mapping_for_send(&rig.obj, map, {holder, holder}, picked) == MappingSendError::none);
    CHECK(map.empty());
}

TEST_CASE("A calibration print names the tool of each slot on an OPCP printer with a box", "[DeviceManager][integration]")
{
    MappingRig rig(/*lan=*/true, /*has_box=*/true);
    GUI::CalibInfo lane{};
    lane.ams_id      = 0;
    lane.slot_id     = 2;
    lane.extruder_id = 0;
    GUI::CalibInfo holder{};
    holder.ams_id      = 254;
    holder.slot_id     = 0;
    holder.extruder_id = 1;

    CHECK(json::parse(GUI::CalibUtils::calibration_filament_mapping(&rig.obj, {lane, holder})) ==
          json::parse(R"([{"ams_id":0,"slot_id":2,"extruder_id":0},{"ams_id":254,"slot_id":0,"extruder_id":1}])"));
}

TEST_CASE("A calibration print sends no mapping to an OPCP printer without a box", "[DeviceManager][integration]")
{
    // Every filament comes from a tool's spool holder, which the tool number decides.
    MappingRig rig(/*lan=*/true, /*has_box=*/false);
    GUI::CalibInfo holder{};
    holder.ams_id  = 255;
    holder.slot_id = 0;
    CHECK(GUI::CalibUtils::calibration_filament_mapping(&rig.obj, {holder}).empty());
}

TEST_CASE("A Bambu calibration print keeps its slot mapping", "[DeviceManager][integration]")
{
    NetworkAgent  network(nullptr, std::make_shared<TestPrinterAgent>("bbl"));
    MachineObject obj(nullptr, &network, "test", "bbl-calibration", "127.0.0.1");
    obj.printer_agent_id = "bbl";
    GUI::CalibInfo lane{};
    lane.ams_id      = 0;
    lane.slot_id     = 2;
    lane.extruder_id = 1;
    GUI::CalibInfo holder{};
    holder.ams_id  = 255;
    holder.slot_id = 0;

    CHECK(GUI::CalibUtils::calibration_filament_mapping(&obj, {lane}) == R"([{"ams_id":0, "slot_id":2}])");
    CHECK(GUI::CalibUtils::calibration_filament_mapping(&obj, {lane, holder}) ==
          R"([{"ams_id":0, "slot_id":2},{"ams_id":255, "slot_id":0}])");
}

TEST_CASE("A mapping that leaves a used filament without a slot is refused, automatic or picked",
          "[DeviceManager][integration]")
{
    MappingRig rig(/*lan=*/true, /*has_box=*/true);
    FilamentInfo mapped;   mapped.ams_id = "0"; mapped.slot_id = "0";
    FilamentInfo unmapped;

    const bool picked = GENERATE(false, true);
    const std::string partial = R"([{"ams_id":0,"slot_id":0},{"ams_id":255,"slot_id":255}])";
    std::string map = partial;
    CHECK(prepare_filament_mapping_for_send(&rig.obj, map, {mapped, unmapped}, picked) == MappingSendError::incomplete);
    CHECK(map == partial);
}

// Unused filaments stay in the dialog's list as the unmatched sentinel; with no used filament on a
// slot nothing is engaged, so the agent leaves filament_mapping out of the start.
TEST_CASE("A mapping with no used filament on a slot puts no filament_mapping on the start", "[DeviceManager][integration]")
{
    using Slic3r::GUI::has_engaged_filament_mapping;
    MappingRig rig(/*lan=*/true, /*has_box=*/true);

    std::string sentinels = R"([{"ams_id":255,"slot_id":255},{"ams_id":255,"slot_id":255}])";
    CHECK(prepare_filament_mapping_for_send(&rig.obj, sentinels, {}, /*has_user_selection=*/false) == MappingSendError::none);
    CHECK_FALSE(has_engaged_filament_mapping(sentinels));
}

// A legacy agent never speaks the per-print dialect, so the new decision is inert
// for it: the mapping string is sent exactly as before.
TEST_CASE("A legacy printer keeps its mapping when no slot is marked as changed", "[DeviceManager][integration]")
{
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("bbl"));
    MachineObject obj(nullptr, &network, "test", "bbl-unmarked-mapping", "127.0.0.1");
    obj.printer_agent_id = "bbl";

    std::string payload = R"([{"ams_id":0,"slot_id":0}])";
    CHECK(prepare_filament_mapping_for_send(&obj, payload, {}, /*has_user_selection=*/false) ==
          MappingSendError::none);
    CHECK(payload == R"([{"ams_id":0,"slot_id":0}])");
}

// Only an actually different target is a user choice. Opening the picker or
// re-clicking the current slot must not mark the print as manually mapped, while
// changing back to an earlier slot is still a change from the current target.
TEST_CASE("A manual slot pick counts only when the target differs", "[DeviceManager][integration]")
{
    using Slic3r::GUI::manual_mapping_selection_changed;

    FilamentInfo current;
    current.ams_id   = "0";
    current.slot_id  = "1";
    current.tray_id  = 99; // topology-dependent index must not decide

    CHECK_FALSE(manual_mapping_selection_changed(current, "0", "1")); // same address
    CHECK(manual_mapping_selection_changed(current, "0", "2"));       // other slot
    CHECK(manual_mapping_selection_changed(current, "1", "1"));       // other AMS

    FilamentInfo previous;
    previous.ams_id  = "1";
    previous.slot_id = "1";
    CHECK(manual_mapping_selection_changed(previous, "0", "1"));      // changed back
}

TEST_CASE("AMS metadata retains setting_id for legacy printer agents", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto printer_agent = std::make_shared<TestPrinterAgent>("bbl");
    NetworkAgent network(nullptr, printer_agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "bbl-setting-id";
    machine.dev_name     = "Bambu setting id";
    machine.dev_ip       = "192.0.2.32";
    machine.printer_type = "C11";
    MachineObject* obj = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(obj != nullptr);

    REQUIRE(obj->command_ams_filament_settings(0, 1, "GFL99", "preset-setting", "00FF00FF", "PLA", 190, 220) == 0);
    const json payload = json::parse(printer_agent->last_message);
    CHECK(payload["print"]["setting_id"] == "preset-setting");
}

TEST_CASE("AMS user settings do not update local state when publishing fails", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto printer_agent = std::make_shared<TestPrinterAgent>("bbl");
    NetworkAgent network(nullptr, printer_agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "bbl-ams-setting-failure";
    machine.dev_name     = "Bambu AMS settings";
    machine.dev_ip       = "192.0.2.33";
    machine.printer_type = "C11";
    MachineObject* obj = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(obj != nullptr);

    auto& settings = obj->GetFilaSystem()->GetAmsSystemSetting();
    settings.SetDetectOnInsertEnabled(false);
    settings.SetDetectOnPowerupEnabled(false);
    settings.SetDetectRemainEnabled(false);
    printer_agent->reply = -1;

    CHECK(obj->command_ams_user_settings(true, true, true) != 0);
    CHECK(settings.IsDetectOnInsertEnabled() == false);
    CHECK(settings.IsDetectOnPowerupEnabled() == false);
    CHECK(settings.IsDetectRemainEnabled() == false);
}

// The AMS dialogs resolve their filament list from the connected device's model. OrcaSonar's
// model id is optional (the agent falls back to "orcasonar"), so the resolver must stand in
// with the selected printer profile instead of yielding no model at all.
TEST_CASE("Filament printer model resolution falls back to the selected profile", "[DeviceManager][integration]")
{
    PresetBundle bundle;

    VendorProfile qidi("Qidi");
    qidi.name = "Qidi";
    VendorProfile::PrinterModel model;
    model.model_id = "Qidi-Q1Pro";
    model.name     = "Qidi Q1 Pro";
    qidi.models.push_back(model);
    bundle.vendors.emplace(qidi.id, qidi);

    // A vendor model id the device reported resolves through the vendor catalog.
    CHECK(resolve_filament_printer_model("Qidi-Q1Pro", &bundle) == "Qidi Q1 Pro");

    // The OrcaSonar fallback id has no vendor model; the selected profile stands in.
    CHECK(resolve_filament_printer_model("orcasonar", &bundle).empty());
    bundle.printers.get_selected_preset().config.set_key_value("printer_model", new ConfigOptionString("Generic Klipper Printer"));
    CHECK(resolve_filament_printer_model("orcasonar", &bundle) == "Generic Klipper Printer");
    CHECK(resolve_filament_printer_model("", &bundle) == "Generic Klipper Printer");

    CHECK(resolve_filament_printer_model("orcasonar", nullptr).empty());
}

// The slot dialog fills a filament's nozzle temperature range from the variant the printer preset picks,
// so a device whose model id names no installed printer must find the preset its filament list came from.
TEST_CASE("A device without an installed model resolves its filaments' printer from the selected profile", "[DeviceManager][integration]")
{
    PresetBundle bundle;
    DynamicPrintConfig config(bundle.printers.default_preset().config);
    config.option<ConfigOptionString>("printer_model", true)->value = "Generic Klipper Printer";
    bundle.printers.load_preset(std::string(), "MyKlipper 0.4 nozzle", config, /*select=*/false).is_system = true;

    // No profile names the model yet: nothing resolves.
    CHECK(resolve_filament_printer_preset("orcasonar", "0.4", &bundle) == nullptr);

    bundle.printers.get_selected_preset().config.set_key_value("printer_model", new ConfigOptionString("Generic Klipper Printer"));
    const Preset* printer = resolve_filament_printer_preset("orcasonar", "0.4", &bundle);
    REQUIRE(printer != nullptr);
    CHECK(printer->name == "MyKlipper 0.4 nozzle");
    // Another nozzle has no installed preset of the model.
    CHECK(resolve_filament_printer_preset("orcasonar", "0.6", &bundle) == nullptr);
    CHECK(resolve_filament_printer_preset("orcasonar", "0.4", nullptr) == nullptr);
}

// A filament preset's drying limits: its own AMS drying values where it has them, otherwise (Orca's filament
// library has none) its softening temperature, so a unit holding it is not refused at every temperature.
TEST_CASE("A filament's drying limits fall back to its softening temperature", "[AMSDrying]")
{
    DynamicPrintConfig config;
    config.apply(FullPrintConfig::defaults());
    config.option<ConfigOptionInts>("temperature_vitrification", true)->values = {45};

    DevFilamentDryingPreset preset = DevUtilBackend::ReadFilamentDryingPreset("OFDSrzZ8", config);
    CHECK(preset.filament_id == "OFDSrzZ8");
    CHECK(preset.filament_dev_ams_drying_heat_distortion_temperature == 45.f);
    CHECK(preset.filament_dev_drying_softening_temperature == 45.f);

    config.option<ConfigOptionFloats>("filament_dev_ams_drying_heat_distortion_temperature", true)->values = {75.};
    config.option<ConfigOptionFloats>("filament_dev_drying_softening_temperature", true)->values = {70.};
    preset = DevUtilBackend::ReadFilamentDryingPreset("OFDSrzZ8", config);
    CHECK(preset.filament_dev_ams_drying_heat_distortion_temperature == 75.f);
    CHECK(preset.filament_dev_drying_softening_temperature == 70.f);
}

TEST_CASE("A non-Bambu device without a model is not given Bambu's C11 model", "[DeviceManager][integration]")
{
    const std::string agent_id = GENERATE(std::string(MOONRAKER_PRINTER_AGENT_ID),
                                          std::string(QIDI_PRINTER_AGENT_ID),
                                          std::string(SNAPMAKER_PRINTER_AGENT_ID),
                                          std::string(CREALITYPRINT_PRINTER_AGENT_ID),
                                          std::string("integration-agent"));
    CAPTURE(agent_id);

    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(agent_id);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id   = "moonraker-device";
    machine.dev_name = "Moonraker printer";
    machine.dev_ip   = "192.0.2.20";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    CHECK(object->printer_agent_id == agent_id);
    CHECK(object->printer_type.empty());
}

TEST_CASE("A Bambu device without a model still gets the C11 fallback", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id   = "bambu-device";
    machine.dev_name = "Bambu printer";
    machine.dev_ip   = "192.0.2.21";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    CHECK(object->printer_type == "C11");
}

TEST_CASE("A known model survives a non-Bambu rebind that does not name one", "[DeviceManager][integration]")
{
    const std::string agent_id = GENERATE(std::string(MOONRAKER_PRINTER_AGENT_ID),
                                          std::string(QIDI_PRINTER_AGENT_ID),
                                          std::string(SNAPMAKER_PRINTER_AGENT_ID),
                                          std::string(CREALITYPRINT_PRINTER_AGENT_ID),
                                          std::string("integration-agent"));
    CAPTURE(agent_id);

    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(agent_id);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "known-model-device";
    machine.dev_name     = "Known model printer";
    machine.dev_ip       = "192.0.2.22";
    machine.printer_type = "test_model";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    REQUIRE(object->printer_type == "test_model");

    machine.printer_type.clear();
    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "access-code") == object);
    CHECK(object->printer_type == "test_model");
}

TEST_CASE("A Bambu rebind without a model keeps the C11 fallback", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "known-model-device";
    machine.dev_name     = "Known model printer";
    machine.dev_ip       = "192.0.2.22";
    machine.printer_type = "BL-P001";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    REQUIRE(object->printer_type == "BL-P001");

    machine.printer_type.clear();
    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "access-code") == object);
    CHECK(object->printer_type == "C11");
}

TEST_CASE("Device manager remembers the last selected machine per printer agent", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent_a = std::make_shared<TestPrinterAgent>("integration-agent-a");
    auto agent_b = std::make_shared<TestPrinterAgent>("integration-agent-b");
    NetworkAgent network(nullptr, agent_a);
    DeviceManager manager(&network, false, &app_config.config);

    manager.record_user_last_machine("machine-of-a");
    network.set_printer_agent(agent_b);
    manager.record_user_last_machine("machine-of-b");

    network.set_printer_agent(agent_a);
    CHECK(manager.get_user_last_machine() == "machine-of-a");
    network.set_printer_agent(agent_b);
    CHECK(manager.get_user_last_machine() == "machine-of-b");

    network.set_printer_agent(nullptr);
    manager.record_user_last_machine("machine-without-agent");
    CHECK(app_config.config.get_section("last_selected_machine").size() == 2);

    // A forget leaves no entry behind, an empty one included.
    network.set_printer_agent(agent_b);
    manager.record_user_last_machine("");
    CHECK(app_config.config.get_section("last_selected_machine").count("integration-agent-b") == 0);
    app_config.config.set("last_selected_machine", "integration-agent-b", "");
    manager.record_user_last_machine("");
    CHECK(app_config.config.get_section("last_selected_machine").count("integration-agent-b") == 0);
    network.set_printer_agent(agent_a);
    CHECK(manager.get_user_last_machine() == "machine-of-a");
}

TEST_CASE("Device manager reads the pre-per-agent last machine for Bambu printers until it records one", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    app_config.config.set("user_last_selected_machine", "legacy-machine");
    auto other = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, other);
    DeviceManager manager(&network, false, &app_config.config);

    CHECK(manager.get_user_last_machine() != "legacy-machine");
    network.set_printer_agent(std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID));
    CHECK(manager.get_user_last_machine() == "legacy-machine");

    // A forget is a record too: the legacy machine must not come back after it.
    manager.record_user_last_machine("");
    CHECK_FALSE(app_config.config.has("user_last_selected_machine"));
    CHECK(manager.get_user_last_machine() != "legacy-machine");
}

TEST_CASE("Device manager keeps a pending last-machine restore until a cloud list is accepted", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("integration-agent"));
    network.set_printer_agent(std::make_shared<TestPrinterAgent>("integration-agent"));
    DeviceManager manager(&network, false, &app_config.config);
    // Remembered but in no list yet, as a cloud printer is until the account's list arrives.
    manager.record_user_last_machine("remembered-cloud-machine");

    manager.restore_last_machine();
    REQUIRE(manager.has_pending_last_machine_restore());

    const std::uint64_t generation = network.get_user_machine_list_generation();
    manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "integration-agent", generation + 1, "Superseded"));
    CHECK(manager.has_pending_last_machine_restore());
    // Responses that leave the list as it is, with no device list or one that can't be read, don't settle it either.
    manager.parse_user_print_info("{}");
    manager.parse_user_print_info(R"({"devices":null})");
    manager.parse_user_print_info(R"({"devices":"not a list"})");
    CHECK(manager.has_pending_last_machine_restore());

    // Parsed directly, as the Device tab's printer list and the print dialogs do.
    manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "integration-agent", generation, "Accepted"));
    CHECK(manager.get_user_machinelist().count("integration-device") == 1);
    CHECK_FALSE(manager.has_pending_last_machine_restore());
}

TEST_CASE("Logging out cancels a pending last-machine restore", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("integration-agent"));
    network.set_printer_agent(std::make_shared<TestPrinterAgent>("integration-agent"));
    DeviceManager manager(&network, false, &app_config.config);
    manager.record_user_last_machine("remembered-cloud-machine");

    manager.restore_last_machine();
    REQUIRE(manager.has_pending_last_machine_restore());
    manager.clean_user_info(true);
    CHECK_FALSE(manager.has_pending_last_machine_restore());
}

TEST_CASE("A cloud server connection selects a cloud printer again but leaves a LAN printer alone", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    network.set_printer_agent(agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "integration-lan-device";
    machine.dev_name     = "Integration LAN device";
    machine.dev_ip       = "192.0.2.10";
    machine.printer_type = "C11";
    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "access-code") != nullptr);
    manager.parse_user_print_info(machine_list_response(ORCA_CLOUD_PROVIDER, "integration-agent",
                                                        network.get_user_machine_list_generation(), "Cloud printer"));
    REQUIRE(manager.get_user_machinelist().count("integration-device") == 1);

    // The agent names the LAN printer once it is connected, as the Bambu network plugin does.
    agent->set_user_selected_machine(machine.dev_id);
    agent->selections = 0;
    manager.reselect_cloud_machine();
    CHECK(agent->selections == 0);

    agent->set_user_selected_machine("integration-device");
    agent->selections = 0;
    manager.reselect_cloud_machine();
    CHECK(agent->selections == 1);
    CHECK(agent->get_user_selected_machine() == "integration-device");
}

TEST_CASE("A CA file stays with the agent that saved it when a device is rebound", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent_a = std::make_shared<TestPrinterAgent>("integration-agent-a");
    auto agent_b = std::make_shared<TestPrinterAgent>("integration-agent-b");
    NetworkAgent network(nullptr, agent_a);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "integration-lan-device";
    machine.dev_name     = "Integration LAN device";
    machine.dev_ip       = "192.0.2.10";
    machine.printer_type = "C11";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    object->set_ca_file("agent-a-ca.crt");
    CHECK(app_config.config.get_local_machines().at(machine.dev_id).ca_file == "agent-a-ca.crt");

    // Rebinding under the same agent keeps the CA file.
    manager.insert_local_device(machine, "lan", "free", "", "access-code");
    CHECK(object->get_ca_file() == "agent-a-ca.crt");

    network.set_printer_agent(agent_b);
    manager.insert_local_device(machine, "lan", "free", "", "access-code");
    CHECK(object->printer_agent_id == "integration-agent-b");
    CHECK(object->get_ca_file().empty());
    CHECK(app_config.config.get_local_machines().at(machine.dev_id).ca_file.empty());
}

TEST_CASE("A device saved without an agent id connects with the CA file of the agent that connects it", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    const std::string agent_id = GENERATE(std::string(BBL_PRINTER_AGENT_ID), std::string("integration-agent"));
    auto agent = std::make_shared<TestPrinterAgent>(agent_id);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    MachineObject object(&manager, &network, "Test printer", "integration-device", "192.0.2.10");
    object.set_access_code("access-code", false);
    object.set_ca_file("device-ca.crt", false);
    REQUIRE(object.printer_agent_id.empty());

    REQUIRE(object.connect() == 0);
    // Other agents take the CA from the printer preset, which this test has none of.
    CHECK(agent->connected_ca_file == (agent_id == BBL_PRINTER_AGENT_ID ? "device-ca.crt" : ""));
}

TEST_CASE("Flow Dynamics preserves the nozzle type when saving, deleting and reading results", "[DeviceManager][H2D][H3C][integration]")
{
    const auto [nozzle_volume_type, nozzle_id] = GENERATE(table<NozzleVolumeType, std::string>({
        {NozzleVolumeType::nvtStandard, "HS00-0.4"},
        {NozzleVolumeType::nvtHighFlow, "HH00-0.4"},
        {NozzleVolumeType::nvtTPUHighFlow, "HU00-0.4"},
        {NozzleVolumeType::nvtTPU285, "HT00-0.4"},
        {NozzleVolumeType::nvtE3DHighFlow, "HB00-0.4"},
    }));
    CAPTURE(nozzle_id);

    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    MachineObject object(&manager, &network, "Test printer", "integration-device", "192.0.2.10");
    object.dev_connection_type = "cloud";

    PACalibResult result;
    result.nozzle_volume_type = nozzle_volume_type;
    result.nozzle_diameter    = 0.4f;
    result.filament_id        = "GFA00";
    result.k_value            = 0.02f;
    REQUIRE(object.command_set_pa_calibration({result}, false) == 0);
    CHECK(agent->published_message.at("print").at("filaments").at(0).at("nozzle_id") == nozzle_id);

    PACalibIndexInfo saved;
    saved.nozzle_id          = nozzle_id;
    saved.nozzle_diameter    = result.nozzle_diameter;
    REQUIRE(object.command_delete_pa_calibration(saved) == 0);
    CHECK(agent->published_message.at("print").at("nozzle_id") == nozzle_id);

    const json filament = {{"filament_id", result.filament_id}, {"nozzle_id", nozzle_id}, {"tray_id", 0},
                           {"k_value", result.k_value}, {"n_coef", 0.0}};
    const json reply = {{"command", "extrusion_cali_get_result"}, {"nozzle_diameter", result.nozzle_diameter},
                        {"filaments", {filament}}, {"result", 0}};
    object.parse_json("cloud", json{{"print", reply}}.dump());
    REQUIRE(object.pa_calib_results.size() == 1);
    CHECK(object.pa_calib_results.front().nozzle_volume_type == nozzle_volume_type);
}

TEST_CASE("AMS filament settings keep legacy single-color commands compatible", "[DeviceManager][AMSMaterialsSetting][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    MachineObject object(&manager, &network, "Test printer", "integration-device", "192.0.2.10");
    object.dev_connection_type = GENERATE("lan", "cloud");

    REQUIRE(object.command_ams_filament_settings(1, 2, "filament-id", "setting-id", "FF000080", "PLA", 190, 220) == 0);

    const json& payload = agent->published_message.at("print");
    CHECK(agent->published_device == object.get_dev_id());
    CHECK(payload.at("command") == "ams_filament_setting");
    CHECK(payload.at("ams_id") == 1);
    CHECK(payload.at("slot_id") == 2);
    CHECK(payload.at("tray_color") == "FF000080");
    CHECK_FALSE(payload.contains("cols"));
    CHECK_FALSE(payload.contains("ctype"));
}

TEST_CASE("AMS filament settings preserve ordered gradient and multicolor RGBA components", "[DeviceManager][AMSMaterialsSetting][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    MachineObject object(&manager, &network, "Test printer", "integration-device", "192.0.2.10");
    object.dev_connection_type = GENERATE("lan", "cloud");
    const int color_type = GENERATE(0, 1);
    const std::vector<std::string> colors{"FF000000", "0000FF40", "00FF00FF", "FF000000", "12345601", "FEDCBAFE", "ABCDEF80"};

    REQUIRE(object.command_ams_filament_settings(1, 2, "filament-id", "setting-id", colors.front(), "PLA", 190, 220,
                                                 colors, color_type) == 0);

    const json& payload = agent->published_message.at("print");
    CHECK(payload.at("tray_color") == colors.front());
    CHECK(payload.at("cols").get<std::vector<std::string>>() == colors);
    CHECK(payload.at("ctype") == color_type);
}

TEST_CASE("AMS filament settings default a supplied single-color list to type two", "[DeviceManager][AMSMaterialsSetting][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    MachineObject object(&manager, &network, "Test printer", "integration-device", "192.0.2.10");
    object.dev_connection_type = GENERATE("lan", "cloud");
    const std::vector<std::string> colors{"FF000080"};

    REQUIRE(object.command_ams_filament_settings(1, 2, "filament-id", "setting-id", colors.front(), "PLA", 190, 220,
                                                 colors) == 0);

    const json& payload = agent->published_message.at("print");
    CHECK(payload.at("cols").get<std::vector<std::string>>() == colors);
    CHECK(payload.at("ctype") == 2);
}

namespace {

// A printer in `state`, connected through the printer agent double, whose serial number (dev_id) is SERIAL-0123.
struct ConnectedPrinter
{
    ScopedAppConfig                   app_config;
    std::shared_ptr<TestPrinterAgent> agent;
    NetworkAgent                      network;
    DeviceManager                     manager{&network, false, &app_config.config};
    MachineObject                     printer{&manager, &network, "Test printer", "SERIAL-0123", "192.0.2.10"};

    explicit ConnectedPrinter(const std::string& state, const char* agent_id = "integration-agent")
        : agent(std::make_shared<TestPrinterAgent>(agent_id)), network(nullptr, agent)
    {
        printer.print_status        = state;
        printer.dev_connection_type = "lan";
    }
};

// The code of the refusal of `command` to `printer`, or "" for none.
std::string refusal_code(MachineObject* printer, GUI::Ops::JobCommand command)
{
    const std::optional<GUI::Ops::Refusal> refusal = GUI::Ops::job_command_refusal(printer, command);
    return refusal ? refusal->code : "";
}

} // namespace

TEST_CASE("A job command is refused unless the printer's state allows it", "[DeviceManager][Printer]")
{
    using GUI::Ops::JobCommand;
    CHECK(refusal_code(nullptr, JobCommand::Pause) == "no_printer_connected");
    CHECK(refusal_code(nullptr, JobCommand::Resume) == "no_printer_connected");
    CHECK(refusal_code(nullptr, JobCommand::Stop) == "no_printer_connected");

    // Pause, Resume and Stop, as the Device tab enables its buttons: can_pause(), can_resume(), can_abort().
    const auto [state, pause, resume, stop] = GENERATE(table<std::string, std::string, std::string, std::string>({
        {"RUNNING", "", "printer_state", ""},
        {"PAUSE", "printer_state", "", ""},
        {"IDLE", "printer_state", "printer_state", "printer_state"},
    }));
    INFO(state);
    ConnectedPrinter p(state);
    CHECK(refusal_code(&p.printer, JobCommand::Pause) == pause);
    CHECK(refusal_code(&p.printer, JobCommand::Resume) == resume);
    CHECK(refusal_code(&p.printer, JobCommand::Stop) == stop);
    // A refusal by the state names it.
    if (const std::optional<GUI::Ops::Refusal> refusal = GUI::Ops::job_command_refusal(&p.printer, JobCommand::Resume))
        CHECK(refusal->args == std::vector<std::string>{state});
}

TEST_CASE("Resume is refused where the job resumes only at the printer, and nothing is published", "[DeviceManager][Printer]")
{
    ConnectedPrinter p("PAUSE");
    // A processing task such as laser, which check_resume_condition() tells the person to resume at the printer.
    p.printer.jobState_ = 2;
    REQUIRE(p.printer.resume_only_at_printer());
    const GUI::Ops::Outcome<GUI::Ops::JobCommandSent> sent = GUI::Ops::send_job_command(&p.printer, GUI::Ops::JobCommand::Resume);
    REQUIRE_FALSE(sent);
    CHECK(std::string(sent.refusal().code) == "resume_at_printer");
    CHECK(p.agent->published_message.is_null());
}

TEST_CASE("Only job_attr marks a paused job as one to resume at the printer", "[DeviceManager][Printer]")
{
    using GUI::Ops::JobCommand;
    ConnectedPrinter p("");
    const auto report = [&p](const std::string& fields) {
        REQUIRE(p.printer.parse_json("lan", R"({"print":{"command":"push_status",)" + fields + "}}") == 0);
    };

    // A paused print is no reason by itself. Bits 4-7 are 1 for a Bambu printer's ordinary print.
    const std::string job_attr = GENERATE("", R"(,"job_attr":3)", R"(,"job_attr":17)");
    INFO(job_attr);
    report(R"("msg":0,"gcode_state":"PAUSE")" + job_attr);
    CHECK(refusal_code(&p.printer, JobCommand::Resume) == "");
    REQUIRE(GUI::Ops::send_job_command(&p.printer, JobCommand::Resume));
    CHECK(p.agent->published_message.at("print").at("command") == "resume");

    // A laser job is refused, also after a diff that leaves job_attr out.
    p.agent->published_message = nullptr;
    report(R"("msg":0,"gcode_state":"PAUSE","job_attr":32)");
    CHECK(refusal_code(&p.printer, JobCommand::Resume) == "resume_at_printer");
    report(R"("msg":1,"layer_num":4)");
    CHECK(refusal_code(&p.printer, JobCommand::Resume) == "resume_at_printer");
    CHECK_FALSE(GUI::Ops::send_job_command(&p.printer, JobCommand::Resume));
    CHECK(p.agent->published_message.is_null());

    // The next job's snapshot ends it.
    report(R"("msg":0,"gcode_state":"PAUSE")" + job_attr);
    CHECK(refusal_code(&p.printer, JobCommand::Resume) == "");
}

TEST_CASE("Pause, resume and stop publish the printer's command", "[DeviceManager][Printer]")
{
    using GUI::Ops::JobCommand;
    const auto [state, command, published] = GENERATE(table<std::string, JobCommand, std::string>({
        {"RUNNING", JobCommand::Pause, "pause"},
        {"PAUSE", JobCommand::Resume, "resume"},
        {"PAUSE", JobCommand::Stop, "stop"},
    }));
    INFO(published);
    ConnectedPrinter p(state);
    const GUI::Ops::Outcome<GUI::Ops::JobCommandSent> sent = GUI::Ops::send_job_command(&p.printer, command);
    REQUIRE(sent);
    CHECK(sent.value().printer == "Test printer");
    CHECK(sent.value().state == state);
    CHECK(p.agent->published_device == "SERIAL-0123");
    CHECK(p.agent->published_message.at("print").at("command") == published);
}

TEST_CASE("A job command the printer did not take is not reported sent", "[DeviceManager][Printer]")
{
    ConnectedPrinter p("RUNNING");
    p.agent->reply = -1;
    const GUI::Ops::Outcome<GUI::Ops::JobCommandSent> sent = GUI::Ops::send_job_command(&p.printer, GUI::Ops::JobCommand::Pause);
    REQUIRE_FALSE(sent);
    CHECK(std::string(sent.refusal().code) == "not_sent");
    CHECK(sent.refusal().args == std::vector<std::string>{"-1"});
}

TEST_CASE("A command the printer's agent cannot send is named unsupported", "[DeviceManager][Printer]")
{
    CHECK(std::string(GUI::Ops::job_command_failure(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED).code) == "command_not_supported");
    CHECK(std::string(GUI::Ops::job_command_failure(ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE).code) == "command_not_supported");
    CHECK(std::string(GUI::Ops::job_command_failure(-1).code) == "not_sent");
}

TEST_CASE("The printer's status is read from the machine, publishes nothing and leaves out its serial number", "[DeviceManager][Printer]")
{
    CHECK(GUI::Mcp::printer_status_reply(GUI::Ops::printer_status(nullptr)) == json{{"connected", false}});

    ConnectedPrinter p("RUNNING");
    p.printer.printer_type     = "test-model";
    p.printer.stage_list_info  = {14};
    p.printer.stage_curr       = 14;
    p.printer.mc_print_percent = 42;
    p.printer.mc_left_time     = 600;
    p.printer.curr_layer       = 3;
    p.printer.total_layers     = 100;
    p.printer.subtask_name     = "cube";
    p.printer.print_error      = 0;
    const json reply = GUI::Mcp::printer_status_reply(GUI::Ops::printer_status(&p.printer));
    INFO(reply.dump());
    CHECK(reply.at("connected") == true);
    CHECK(reply.at("name") == "Test printer");
    CHECK(reply.at("printer_type") == "test-model");
    // No preset bundle and no printer file names the model, so it is unknown.
    CHECK(reply.at("model").is_null());
    CHECK(reply.at("state") == "RUNNING");
    CHECK(reply.at("stage") == 14);
    CHECK(reply.at("stage_code") == 14);
    CHECK(reply.at("percent") == 42);
    CHECK(reply.at("remaining_seconds") == 600);
    CHECK(reply.at("layer") == 3);
    CHECK(reply.at("total_layers") == 100);
    CHECK(reply.at("file") == "cube");
    CHECK(reply.at("error_code") == 0);
    CHECK(reply.at("temperatures").at("nozzles").is_array());
    CHECK(reply.at("temperatures").contains("bed"));
    CHECK(reply.at("temperatures").contains("chamber"));
    CHECK(reply.dump().find("SERIAL-0123") == std::string::npos);
    CHECK(p.agent->published_message.is_null());

    // A time left the printer does not know yet (-1 minute, shown as N/A) is null, not a negative time
    p.printer.mc_left_time = -60;
    CHECK(GUI::Mcp::printer_status_reply(GUI::Ops::printer_status(&p.printer)).at("remaining_seconds").is_null());

    // A model the tab names without a bundle.
    p.printer.printer_type = "orcasonar";
    CHECK(GUI::Ops::printer_model_name(p.printer, nullptr) == "OrcaSonar Printer");
}

namespace {

// Every message `printer` handed its agent, one per line as "qos <message>", with each sequence id checked
// to be a decimal string and then masked so the text compares across runs. Re-serialising keeps the bytes:
// nlohmann::json writes keys sorted and numbers in shortest form.
std::string published_command(const ConnectedPrinter& p)
{
    std::string text;
    for (const auto& [qos, sent] : p.agent->sent) {
        json message = json::parse(sent);
        for (auto& [ns, body] : message.items())
            if (body.is_object() && body.contains("sequence_id")) {
                const json&       id     = body["sequence_id"];
                const std::string digits = id.is_string() ? id.get<std::string>() : std::string();
                CHECK(id.is_string());
                CHECK_FALSE(digits.empty());
                CHECK(digits.find_first_not_of("0123456789") == std::string::npos);
                body["sequence_id"] = "#";
            }
        text += (text.empty() ? "" : "\n") + std::to_string(qos) + " " + message.dump();
    }
    return text;
}

struct PublishedCommand
{
    const char*                         name;
    std::function<int(MachineObject&)> send;
    const char*                         expected;
    // What the printer reports first, where the command is sent only for it.
    std::function<void(MachineObject&)> prepare = nullptr;
};

// A printer's capability manifest, as its reply to get_capabilities.
void report_capabilities(MachineObject& m, const std::string& capabilities)
{
    REQUIRE(m.parse_json("lan", R"({"info":{"command":"get_capabilities","result":0,"capabilities":)" + capabilities + "}}") == 0);
}

// A print error the printer reports as a fault.
void report_fault(MachineObject& m, uint32_t code)
{
    REQUIRE(m.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"sequence_id":"31000","print_error":)" + std::to_string(code) + "}}") == 0);
}

// A box of four lanes on tool 0, which may dry from 45 to 80 degrees.
void report_dryer_unit(MachineObject& m)
{
    report_capabilities(m, R"({"flags":{"support_remote_dry":true},"topology":{"tools":[{"id":"T0"}],"material_units":[{"ams_id":1,"model":"Box","lane_count":4,"feeds":["T0"],"dryer":true,"dry_temp_min":45,"dry_temp_max":80,"rfid":false}]}})");
    REQUIRE(m.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"sequence_id":"31000","ams":{"ams":[{"id":"1","tray":[{"id":"0"},{"id":"1"},{"id":"2"},{"id":"3"}]}]}}})") == 0);
}

} // namespace

// Pins the exact JSON each device-layer command sends, so moving the builders cannot change a byte.
TEST_CASE("Each device-layer command publishes its established JSON", "[DeviceManager][Commands]")
{
    using LIGHT = DevLamp::LIGHT_EFFECT;
    const std::vector<PublishedCommand> commands = {
        {"get_version", [](MachineObject& m) { return m.command_get_version(false); }, R"(1 {"info":{"command":"get_version","sequence_id":"#"}})"},
        {"pushall", [](MachineObject& m) { return m.command_request_push_all(true); }, R"(0 {"pushing":{"command":"pushall","push_target":1,"sequence_id":"#","version":1}})"},
        {"clean_print_error", [](MachineObject& m) { return m.command_clean_print_error("subtask-7", 50348038); }, R"(0 {"print":{"command":"clean_print_error","print_error":50348038,"sequence_id":"#","subtask_id":"subtask-7"}})", [](MachineObject& m) { report_fault(m, 50348038); }},
        {"uiop", [](MachineObject& m) { return m.command_clean_print_error_uiop(50348038); }, R"(0 {"system":{"action":"close","command":"uiop","err":"03004006","name":"print_error","sequence_id":"#","source":1,"type":"dialog"}})", [](MachineObject& m) { report_fault(m, 50348038); }},
        {"upgrade_confirm", [](MachineObject& m) { return m.command_upgrade_confirm(); }, R"(0 {"upgrade":{"command":"upgrade_confirm","sequence_id":"#","src_id":1}})"},
        {"consistency_confirm", [](MachineObject& m) { return m.command_consistency_upgrade_confirm(); }, R"(0 {"upgrade":{"command":"consistency_confirm","sequence_id":"#","src_id":1}})",
         [](MachineObject& m) { m.upgrade_consistency_request = true; }},
        {"skip_objects", [](MachineObject& m) { return m.command_task_partskip({3, 9}); }, R"(1 {"print":{"command":"skip_objects","obj_list":[3,9],"sequence_id":"#"}})"},
        {"stop", [](MachineObject& m) { return m.command_task_abort(); }, R"(1 {"print":{"command":"stop","param":"","sequence_id":"#"}})"},
        {"stop job", [](MachineObject& m) { return m.command_task_cancel("job-42"); }, R"(1 {"print":{"command":"stop","job_id":"job-42","param":"","sequence_id":"#"}})"},
        {"pause", [](MachineObject& m) { return m.command_task_pause(); }, R"(1 {"print":{"command":"pause","param":"","sequence_id":"#"}})"},
        {"resume", [](MachineObject& m) { return m.command_task_resume(); }, R"(1 {"print":{"command":"resume","param":"","sequence_id":"#"}})"},
        {"idle_ignore", [](MachineObject& m) { return m.command_hms_idle_ignore("50348038", 2); }, R"(1 {"print":{"command":"idle_ignore","err":"50348038","sequence_id":"#","type":2}})", [](MachineObject& m) { report_fault(m, 50348038); }},
        {"hms resume", [](MachineObject& m) { return m.command_hms_resume("0300-1A00-0001", "job-42"); }, R"(1 {"print":{"command":"resume","err":"0300-1A00-0001","job_id":"job-42","param":"reserve","sequence_id":"#"}})"},
        {"hms ignore", [](MachineObject& m) { return m.command_hms_ignore("50348038", "job-42"); }, R"(1 {"print":{"command":"ignore","err":"50348038","job_id":"job-42","param":"reserve","sequence_id":"#"}})", [](MachineObject& m) { report_fault(m, 50348038); }},
        {"hms stop", [](MachineObject& m) { return m.command_hms_stop("0300-1A00-0001", "job-42"); }, R"(1 {"print":{"command":"stop","err":"0300-1A00-0001","job_id":"job-42","param":"reserve","sequence_id":"#"}})"},
        {"buzzer_ctrl", [](MachineObject& m) { return m.command_stop_buzzer(50348038); }, R"(1 {"print":{"command":"buzzer_ctrl","mode":0,"sequence_id":"#"}})", [](MachineObject& m) { report_fault(m, 50348038); }},
        {"set_nozzle_temp", [](MachineObject& m) { return m.command_set_nozzle_new(1, 215); }, R"(1 {"print":{"command":"set_nozzle_temp","extruder_index":1,"sequence_id":"#","target_temp":215}})"},
        {"refresh_nozzle", [](MachineObject& m) { return m.command_refresh_nozzle(); }, R"(1 {"print":{"command":"refresh_nozzle","sequence_id":"#"}})", [](MachineObject& m) { report_capabilities(m, R"({"flags":{"support_refresh_nozzle":true}})"); }},
        {"set_ctt", [](MachineObject& m) { return m.command_set_chamber(45); }, R"(1 {"print":{"command":"set_ctt","ctt_val":45,"sequence_id":"#"}})"},
        {"set_filament_box_temp", [](MachineObject& m) { return m.command_set_filament_box(0, 50); }, R"(1 {"print":{"command":"set_filament_box_temp","id":0,"sequence_id":"#","temp":50}})"},
        {"set_airflow cooling filter", [](MachineObject& m) {
             REQUIRE(m.parse_json("lan", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_airflow_control":true,"support_cooling_filter":true}}}})") == 0);
             REQUIRE(m.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"sequence_id":"1","device":{"airflow":{"mode":"cooling","modes":[{"mode":"cooling","manual_parts":[],"off_parts":[]},{"mode":"heating","manual_parts":[],"off_parts":[]}]}}}})") == 0);
             return m.GetFan()->command_control_air_duct(AIR_DUCT::AIR_DUCT_COOLING_FILT, 1, [](const json&) {});
         }, R"(0 {"print":{"command":"set_airflow","cooling_filter_enabled":true,"mode":"cooling","sequence_id":"#"}})"},
        {"set_airflow heating", [](MachineObject& m) {
             REQUIRE(m.parse_json("lan", R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_airflow_control":true}}}})") == 0);
             REQUIRE(m.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"sequence_id":"1","device":{"airflow":{"mode":"cooling","modes":[{"mode":"cooling","manual_parts":[],"off_parts":[]},{"mode":"heating","manual_parts":[],"off_parts":[]}]}}}})") == 0);
             return m.GetFan()->command_control_air_duct(AIR_DUCT::AIR_DUCT_HEATING_INTERNAL_FILT, -1, [](const json&) {});
         }, R"(0 {"print":{"command":"set_airflow","mode":"heating","sequence_id":"#"}})"},
        {"ams_change_filament load", [](MachineObject& m) { return m.command_ams_change_filament(true, "1", "2", 210, 230); }, R"(0 {"print":{"ams_id":1,"command":"ams_change_filament","curr_temp":210,"extruder_id":0,"sequence_id":"#","slot_id":2,"tar_temp":230}})", report_dryer_unit},
        {"ams_change_filament unload", [](MachineObject& m) { return m.command_ams_change_filament(false, "0", "0", 220, 220, 1); }, R"(0 {"print":{"ams_id":0,"command":"ams_change_filament","curr_temp":220,"extruder_id":1,"sequence_id":"#","slot_id":255,"tar_temp":220}})"},
        {"ams_user_setting", [](MachineObject& m) { return m.command_ams_user_settings(true, false, true); }, R"(0 {"print":{"ams_id":-1,"calibrate_remain_flag":true,"command":"ams_user_setting","sequence_id":"#","startup_read_option":true,"tray_read_option":false}})"},
        {"ams_filament_setting", [](MachineObject& m) {
             return m.command_ams_filament_settings(0, 3, "GFA00", "GFSA00", "FF0000FF", "PLA", 190, 230, {"FF0000FF", "00FF00FF"}, 1);
         }, R"(0 {"print":{"ams_id":0,"cols":["FF0000FF","00FF00FF"],"command":"ams_filament_setting","ctype":1,"nozzle_temp_max":230,"nozzle_temp_min":190,"sequence_id":"#","setting_id":"GFSA00","slot_id":3,"tray_color":"FF0000FF","tray_id":3,"tray_info_idx":"GFA00","tray_type":"PLA"}})"},
        {"ams_control", [](MachineObject& m) { return m.command_ams_control("pause"); }, R"(0 {"print":{"command":"ams_control","param":"pause","sequence_id":"#"}})"},
        {"auto_stop_ams_dry", [](MachineObject& m) { return m.command_ams_drying_stop(); }, R"(0 {"print":{"command":"auto_stop_ams_dry","sequence_id":"#"}})"},
        {"print_speed", [](MachineObject& m) { return m.command_set_printing_speed(SPEED_LEVEL_SILENCE); }, R"(0 {"print":{"command":"print_speed","param":"1","sequence_id":"#"}})"},
        {"print_option auto_recovery", [](MachineObject& m) { return m.command_set_printing_option(true); }, R"(0 {"print":{"auto_recovery":true,"command":"print_option","option":1,"sequence_id":"#"}})"},
        {"print_option nozzle_blob_detect", [](MachineObject& m) { return m.command_nozzle_blob_detect(true); }, R"(0 {"print":{"command":"print_option","nozzle_blob_detect":true,"sequence_id":"#"}})", [](MachineObject& m) { report_capabilities(m, R"({"flags":{"support_nozzle_blob_detect":true}})"); }},
        {"print_option sound_enable", [](MachineObject& m) { return m.command_set_prompt_sound(false); }, R"(0 {"print":{"command":"print_option","sequence_id":"#","sound_enable":false}})"},
        {"print_option filament_tangle_detect", [](MachineObject& m) { return m.command_set_filament_tangle_detect(true); }, R"(0 {"print":{"command":"print_option","filament_tangle_detect":true,"sequence_id":"#"}})"},
        {"print_option auto_switch_filament", [](MachineObject& m) { return m.command_ams_switch_filament(true); }, R"(0 {"print":{"auto_switch_filament":true,"command":"print_option","sequence_id":"#"}})"},
        {"print_option air_print_detect", [](MachineObject& m) { return m.command_ams_air_print_detect(false); }, R"(0 {"print":{"air_print_detect":false,"command":"print_option","sequence_id":"#"}})", [](MachineObject& m) { report_capabilities(m, R"({"flags":{"support_air_print_detect":true}})"); }},
        {"set_extrusion_length", [](MachineObject& m) { return m.command_extruder_control(0, 10.7); }, R"(0 {"print":{"command":"set_extrusion_length","extruder_index":0,"length":10,"sequence_id":"#"}})"},
        {"get_pa_calibration_result", [](MachineObject& m) { return m.command_get_pa_calibration_result(0.4f); }, R"(0 {"print":{"command":"extrusion_cali_get_result","nozzle_diameter":"0.4","sequence_id":"#"}})"},
        {"flowrate_get_result", [](MachineObject& m) { return m.command_get_flow_ratio_calibration_result(0.4f); }, R"(0 {"print":{"command":"flowrate_get_result","nozzle_diameter":"0.4","sequence_id":"#"}})"},
        {"ipcam_record_set", [](MachineObject& m) { return m.command_ipcam_record(true); }, R"(0 {"camera":{"command":"ipcam_record_set","control":"enable","sequence_id":"#"}})"},
        {"ipcam_timelapse", [](MachineObject& m) { return m.command_ipcam_timelapse(false); }, R"(0 {"camera":{"command":"ipcam_timelapse","control":"disable","sequence_id":"#"}})"},
        {"ipcam_resolution_set", [](MachineObject& m) { return m.command_ipcam_resolution_set("1080p"); }, R"(0 {"camera":{"command":"ipcam_resolution_set","resolution":"1080p","sequence_id":"#"}})"},
        {"ipcam_get_media_info", [](MachineObject& m) { return m.command_ipcam_check_timelapse_storage("emmc", 120); }, R"(0 {"camera":{"command":"ipcam_get_media_info","sequence_id":"#","storage":"emmc","sub_command":"is_timelapse_storage_enough","total_layer":120}})"},
        {"ipcam_delete_oldest_timelapse", [](MachineObject& m) { return m.command_ipcam_delete_oldest_timelapse("sdcard", 120); }, R"(0 {"camera":{"command":"ipcam_delete_oldest_timelapse","sequence_id":"#","storage":"sdcard","total_layer":120}})"},
        {"xcam_control_set", [](MachineObject& m) { return m.command_xcam_control("first_layer_inspector", true, "medium"); }, R"(0 {"xcam":{"command":"xcam_control_set","control":true,"enable":true,"halt_print_sensitivity":"medium","module_name":"first_layer_inspector","print_halt":true,"sequence_id":"#"}})"},
        {"xcam spaghetti", [](MachineObject& m) { return m.command_xcam_control_spaghetti_detection(true, "never_halt"); }, R"(0 {"xcam":{"command":"xcam_control_set","control":true,"enable":true,"halt_print_sensitivity":"never_halt","module_name":"spaghetti_detector","print_halt":true,"sequence_id":"#"}})"},
        {"close_air_filt", [](MachineObject& m) { return m.command_purification_disable(); }, R"(1 {"print":{"command":"close_air_filt","sequence_id":"#"}})"},
        {"set_door_stat", [](MachineObject& m) { m.command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_WARNING); return 0; }, R"(0 {"system":{"command":"set_door_stat","config":1,"sequence_id":"#"}})"},
        {"print_cache_set", [](MachineObject& m) { m.command_set_save_remote_print_file_to_storage(!m.get_save_remote_print_file_to_storage()); return 0; }, R"(0 {"system":{"command":"print_cache_set","config":true,"sequence_id":"#"}})"},
        {"ledctrl", [](MachineObject& m) { m.GetLamp()->CtrlSetChamberLight(LIGHT::LIGHT_EFFECT_ON); return 0; }, R"(0 {"system":{"command":"ledctrl","interval_time":1000,"led_mode":"on","led_node":"chamber_light","led_off_time":500,"led_on_time":500,"loop_times":1,"sequence_id":"#"}})" "\n" R"(0 {"system":{"command":"ledctrl","interval_time":1000,"led_mode":"on","led_node":"chamber_light2","led_off_time":500,"led_on_time":500,"loop_times":1,"sequence_id":"#"}})", [](MachineObject& m) { REQUIRE(m.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"sequence_id":"31000","lights_report":[{"node":"chamber_light","mode":"off"},{"node":"chamber_light2","mode":"off"}]}})") == 0); }},
        {"select_extruder", [](MachineObject& m) { return m.GetCtrl()->command_select_extruder(1); }, R"(1 {"print":{"command":"select_extruder","extruder_index":1,"sequence_id":"#"}})"},
        {"chamber set_ctt", [](MachineObject& m) { return m.GetChamber()->CtrlSetChamberTemp(40); }, R"(1 {"print":{"command":"set_ctt","ctt_val":40,"sequence_id":"#"}})"},
        {"ams_reset", [](MachineObject& m) { return m.GetFilaSystem()->CtrlAmsReset(); }, R"(0 {"print":{"command":"ams_control","param":"reset","sequence_id":"#"}})"},
        {"ams_filament_drying start", [](MachineObject& m) { return m.GetFilaSystem()->CtrlAmsStartDryingHour(1, "PETG", 65, 8, true, 40, false); }, R"(0 {"print":{"ams_id":1,"close_power_conflict":false,"command":"ams_filament_drying","cooling_temp":40,"duration":8,"filament":"PETG","humidity":0,"mode":1,"rotate_tray":true,"sequence_id":"#","temp":65}})", report_dryer_unit},
        {"ams_filament_drying stop", [](MachineObject& m) { return m.GetFilaSystem()->CtrlAmsStopDrying(1); }, R"(0 {"print":{"ams_id":1,"close_power_conflict":false,"command":"ams_filament_drying","cooling_temp":0,"duration":0,"filament":"","humidity":0,"mode":0,"rotate_tray":false,"sequence_id":"#","temp":0}})"},
        {"heating protect", [](MachineObject& m) { return m.GetPrintOptions()->command_xcam_control_idelheatingprotect_detector(true); }, R"(0 {"print":{"command":"print_option","idle_heating_protection":1,"sequence_id":"#"}})"},
        {"options print_option", [](MachineObject& m) { return m.GetPrintOptions()->command_set_printing_option(true, &m); }, R"(0 {"print":{"auto_recovery":true,"command":"print_option","option":1,"sequence_id":"#"}})"},
        {"options air_purification", [](MachineObject& m) { return m.GetPrintOptions()->command_xcam_control_purify_air_at_print_end(2); }, R"(0 {"print":{"air_purification":2,"command":"print_option","sequence_id":"#"}})", [](MachineObject& m) { report_capabilities(m, R"({"flags":{"support_air_purification":2}})"); }},
        {"options ipcam_cap_pic_set", [](MachineObject& m) { return m.GetPrintOptions()->command_snapshot_control(1); }, R"(0 {"camera":{"command":"ipcam_cap_pic_set","control":"enable","sequence_id":"#"}})"},
        {"options nozzle_blob_detect_v2", [](MachineObject& m) { return m.GetPrintOptions()->command_smart_nozzle_blob_detect_mode(2); }, R"(0 {"print":{"command":"print_option","nozzle_blob_detect_v2":2,"sequence_id":"#"}})"},
        {"options xcam", [](MachineObject& m) { return m.GetPrintOptions()->command_xcam_control_fod_check(true); }, R"(0 {"xcam":{"command":"xcam_control_set","control":true,"enable":true,"module_name":"fod_check","print_halt":true,"sequence_id":"#"}})"},
    };

    for (const PublishedCommand& command : commands) {
        DYNAMIC_SECTION(command.name)
        {
            ConnectedPrinter p("IDLE");
            if (command.prepare)
                command.prepare(p.printer);
            REQUIRE(command.send(p.printer) == 0);
            REQUIRE_FALSE(p.agent->last_message.empty());
            CHECK(published_command(p) == command.expected);
        }
    }
}

TEST_CASE("Nozzle rack commands follow the rack control capability", "[DeviceManager][OPCP][Commands]")
{
    const std::string manifest =
        R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_nozzle_rack_control":true},"topology":{"tools":[{"id":"T0"}],"nozzle_racks":[{"id":"rack-a","kind":"shared","positions":[{"id":0,"tools":["T0"]},{"id":1,"tools":["T0"]}]}]}}}})";
    ConnectedPrinter p("IDLE");
    REQUIRE(p.printer.parse_json("lan", manifest) == 0);
    CHECK(p.printer.GetNozzleSystem()->GetNozzleRack()->CanControl());

    p.printer.GetNozzleSystem()->GetNozzleRack()->CrtlRackReadNozzle(1);
    CHECK(published_command(p) == R"(0 {"print":{"command":"nozzle_rack_read","position_id":1,"rack_id":"rack-a","sequence_id":"#"}})");

    p.agent->sent.clear();
    p.printer.GetNozzleSystem()->GetNozzleRack()->CtrlRackConfirmNozzle(0);
    CHECK(published_command(p) == R"(0 {"print":{"command":"nozzle_rack_confirm","position_id":0,"rack_id":"rack-a","sequence_id":"#"}})");

    p.agent->sent.clear();
    p.printer.GetNozzleSystem()->GetNozzleRack()->CtrlRackReadAll(false);
    CHECK(published_command(p) == R"(0 {"print":{"command":"nozzle_rack_read","rack_id":"rack-a","sequence_id":"#"}})");

    p.agent->sent.clear();
    p.printer.GetNozzleSystem()->GetNozzleRack()->CtrlRackConfirmAll();
    CHECK(published_command(p) == R"(0 {"print":{"command":"nozzle_rack_confirm","rack_id":"rack-a","sequence_id":"#"}})");
}

TEST_CASE("The firmware repair is confirmed when status asks for it or the manifest offers it", "[DeviceManager][OPCP]")
{
    ConnectedPrinter p("IDLE");
    CHECK(p.printer.command_consistency_upgrade_confirm() == -1);
    CHECK(p.agent->last_message.empty());

    p.printer.upgrade_consistency_request = true;
    CHECK(p.printer.command_consistency_upgrade_confirm() == 0);
    CHECK_FALSE(p.agent->last_message.empty());

    ConnectedPrinter offered("IDLE");
    offered.printer.is_support_consistency_recovery = true;
    CHECK(offered.printer.command_consistency_upgrade_confirm() == 0);
}

TEST_CASE("Selecting a preset migrates only the saved name of the same printer model", "[DeviceManager][SavedModel][Regression]")
{
    auto [saved_model, owner, model_id, expected_model] = GENERATE(table<std::string, std::string, std::string, std::string>({
        {"Target model", "moonraker", "target-model", "target-model"},
        {"saved-model", "moonraker", "target-model", "saved-model"},
        {"Other model", "moonraker", "target-model", "Other model"},
        {"target-model", "moonraker", "target-model", "target-model"},
        {"", "moonraker", "target-model", ""},
        {"Target model", "moonraker", "", "Target model"},
        {"Target model", "other-agent", "target-model", "Target model"},
    }));
    CAPTURE(saved_model, owner, model_id);

    AppConfig config;
    DeviceManager manager(nullptr, false, &config);
    MachineObject machine(nullptr, nullptr, "Saved printer", "192.0.2.10:7125", "192.0.2.10:7125");
    machine.printer_agent_id = owner;
    machine.printer_type = saved_model;
    machine.dev_connection_type = "lan";
    machine.bind_state = "free";
    machine.set_access_code("fixture-key", false);
    DeviceManager::update_local_machine(machine, &config);
    REQUIRE(config.get_local_machines().at(machine.get_dev_id()).printer_type == saved_model);

    manager.migrate_local_machine_model(machine, "moonraker", "Target model", model_id);

    CHECK(machine.printer_type == expected_model);
    const auto& saved = config.get_local_machines().at(machine.get_dev_id());
    CHECK(saved.printer_type == expected_model);
    CHECK(saved.printer_agent_id == owner);
}

// The device page's error dialog is driven by these report transitions: the shown code
// and the supplementary text for that code. This covers the input side; the wx dialog's
// open/hide policy has no testable seam here.
TEST_CASE("A non-Bambu printer error report updates the dialog's code and text", "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING");
    p.printer.printer_agent_id = "integration-agent";

    // A first error sets the code and stores the extra text.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":"first detail"}})", false);
    CHECK(p.printer.print_error == 1342177281u);
    CHECK(p.printer.m_opcp_error_message == "first detail");

    // Repeating the same code with new detail updates the text.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":"second detail"}})", false);
    CHECK(p.printer.print_error == 1342177281u);
    CHECK(p.printer.m_opcp_error_message == "second detail");

    // A new code clears the old text until the new report supplies its own.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177282}})", false);
    CHECK(p.printer.print_error == 1342177282u);
    CHECK(p.printer.m_opcp_error_message.empty());

    // A full snapshot without the field clears a previously shown detail for the same code.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177282,"message":"third detail"}})", false);
    REQUIRE(p.printer.m_opcp_error_message == "third detail");
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177282}})", false);
    CHECK(p.printer.m_opcp_error_message.empty());

    // A non-string detail is not presented as diagnostic text.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":7}})", false);
    CHECK(p.printer.print_error == 1342177281u);
    CHECK(p.printer.m_opcp_error_message.empty());

    // Zero clears both the code and its text.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":"stale detail"}})", false);
    REQUIRE(p.printer.m_opcp_error_message == "stale detail");
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":0,"message":"stale detail"}})", false);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_opcp_error_message.empty());
}

TEST_CASE("A non-numeric printer error report keeps a visible text identity", "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING");
    p.printer.printer_agent_id = "integration-agent";

    // A string identity is not folded into a numeric code.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":"E-42","message":"door open"}})", false);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_print_error_raw == "E-42");
    CHECK(p.printer.m_opcp_error_message == "door open");
    CHECK(p.printer.has_print_error());

    // Repeating the same identity with new detail updates the text.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":"E-42","message":"door still open"}})", false);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_print_error_raw == "E-42");
    CHECK(p.printer.m_opcp_error_message == "door still open");

    // A new identity clears the old detail until its own report supplies one.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":"E-43"}})", false);
    CHECK(p.printer.m_print_error_raw == "E-43");
    CHECK(p.printer.m_opcp_error_message.empty());

    // An empty string is still an identity, not "no error".
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":""}})", false);
    CHECK(p.printer.m_print_error_raw == "\"\"");
    CHECK(p.printer.has_print_error());

    // An invalid numeric identity is shown verbatim too.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":-1}})", false);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_print_error_raw == "-1");

    // A structured identity is shown as its compact JSON rather than discarded.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":{"code":"E-9"}}})", false);
    CHECK(p.printer.m_print_error_raw == R"({"code":"E-9"})");

    // A valid numeric code returns to the numeric path and drops the raw identity.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":"numeric detail"}})", false);
    CHECK(p.printer.print_error == 1342177281u);
    CHECK(p.printer.m_print_error_raw.empty());
    CHECK(p.printer.m_opcp_error_message == "numeric detail");

    // Zero clears the identity.
    p.printer.parse_json("", R"({"print":{"command":"push_status","msg":0,"print_error":0,"message":"stale"}})", false);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_print_error_raw.empty());
    CHECK_FALSE(p.printer.has_print_error());
    CHECK(p.printer.m_opcp_error_message.empty());
}

TEST_CASE("A rejected status diff does not publish a text error identity", "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING");
    p.printer.printer_agent_id     = "integration-agent";
    p.printer.m_print_error_raw    = "kept";
    p.printer.m_print_error_img_id = "kept-img";
    p.printer.m_opcp_error_message = "kept detail";

    // No full snapshot has been seen, so the diff cannot be merged and is rejected.
    const int result = p.printer.parse_json(
        "", R"({"print":{"command":"push_status","msg":1,"print_error":"rejected","message":"rejected detail","err2":{"img_id":"rejected-img"}}})", false);

    CHECK(result == -1);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_print_error_raw == "kept");
    CHECK(p.printer.m_print_error_img_id == "kept-img");
    CHECK(p.printer.m_opcp_error_message == "kept detail");
}

TEST_CASE("An accepted status diff moves between numeric and text error identities",
          "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING");
    p.printer.printer_agent_id = "integration-agent";

    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":"numeric detail"}})", false) == 0);
    REQUIRE(p.printer.print_error == 1342177281u);
    REQUIRE(p.printer.m_opcp_error_message == "numeric detail");

    // A diff can replace the code with a text identity and its own message.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":"E-7","message":"text detail"}})", false) == 0);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_print_error_raw == "E-7");
    CHECK(p.printer.m_opcp_error_message == "text detail");

    // A later numeric diff with its own message returns to the numeric path
    // without dropping that message.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":1342177282,"message":"numeric diff detail"}})", false) == 0);
    CHECK(p.printer.print_error == 1342177282u);
    CHECK(p.printer.m_print_error_raw.empty());
    CHECK(p.printer.m_opcp_error_message == "numeric diff detail");

    // A numeric diff that changes the code without a message clears the old text.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":1342177283}})", false) == 0);
    CHECK(p.printer.print_error == 1342177283u);
    CHECK(p.printer.m_print_error_raw.empty());
    CHECK(p.printer.m_opcp_error_message.empty());

    // Zero clears the error.
    REQUIRE(p.printer.parse_json("", R"({"print":{"command":"push_status","msg":1,"print_error":0}})", false) == 0);
    CHECK(p.printer.print_error == 0u);
    CHECK(p.printer.m_print_error_raw.empty());
    CHECK_FALSE(p.printer.has_print_error());
}

TEST_CASE("A raw error identity filters printer actions from the dialog", "[DeviceManager][Errors][integration]")
{
    using Dialog = Slic3r::GUI::DeviceErrorDialog;

    const std::vector<int> numeric_actions = {
        Dialog::STOP_PRINTING, Dialog::REMOVE_CLOSE_BTN, Dialog::OK_BUTTON};
    CHECK(Dialog::filter_actions_for_identity(numeric_actions, true) == numeric_actions);

    const std::vector<int> command_only = {Dialog::STOP_PRINTING, Dialog::REMOVE_CLOSE_BTN};
    const std::vector<int> safe_ok      = {Dialog::OK_BUTTON};
    CHECK(Dialog::filter_actions_for_identity(command_only, false) == safe_ok);

    const std::vector<int> navigation = {Dialog::CHECK_ASSISTANT, Dialog::JUMP_TO_LIVEVIEW,
                                         Dialog::REMOVE_CLOSE_BTN};
    const std::vector<int> navigation_with_ok = {Dialog::CHECK_ASSISTANT, Dialog::JUMP_TO_LIVEVIEW,
                                                 Dialog::OK_BUTTON};
    CHECK(Dialog::filter_actions_for_identity(navigation, false) == navigation_with_ok);

    const std::vector<int> with_cancel = {Dialog::CANCEL, Dialog::STOP_PRINTING,
                                          Dialog::REMOVE_CLOSE_BTN};
    const std::vector<int> cancel_only = {Dialog::CANCEL};
    CHECK(Dialog::filter_actions_for_identity(with_cancel, false) == cancel_only);

    const std::vector<int> rack = {Dialog::OK_JUMP_RACK, Dialog::STOP_PRINTING};
    const std::vector<int> rack_only = {Dialog::OK_JUMP_RACK};
    CHECK(Dialog::filter_actions_for_identity(rack, false) == rack_only);

    const std::vector<int> no_actions;
    CHECK(Dialog::filter_actions_for_identity(no_actions, false) == safe_ok);
}

TEST_CASE("A status dialog sends only while its numeric identity still matches",
          "[DeviceManager][Errors][integration]")
{
    using Dialog = Slic3r::GUI::DeviceErrorDialog;

    CHECK(Dialog::displayed_identity_matches(100, true, "", 100));
    CHECK_FALSE(Dialog::displayed_identity_matches(100, true, "E-9", 0));
    CHECK_FALSE(Dialog::displayed_identity_matches(100, true, "", 0));
    CHECK_FALSE(Dialog::displayed_identity_matches(100, true, "", 200));
    CHECK_FALSE(Dialog::displayed_identity_matches(0, true, "", 0));
    CHECK_FALSE(Dialog::displayed_identity_matches(100, false, "", 100));
}

TEST_CASE("A changed printer error replaces its own failure snapshot",
          "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING");
    p.printer.printer_agent_id = "integration-agent";

    // A full snapshot attaches its captured frame.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":0,"print_error":100,"err2":{"img_id":"A"}}})", false) == 0);
    REQUIRE(p.printer.print_error == 100u);
    REQUIRE(p.printer.m_print_error_img_id == "A");

    // The same identity without a new frame keeps the previous one.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":0,"print_error":100}})", false) == 0);
    CHECK(p.printer.m_print_error_img_id == "A");

    // A diff with a new code but no frame must not inherit the old frame.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":200}})", false) == 0);
    CHECK(p.printer.print_error == 200u);
    CHECK(p.printer.m_print_error_img_id.empty());

    // A same-identity diff may attach its own fresh frame.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":200,"err2":{"img_id":"B"}}})", false) == 0);
    CHECK(p.printer.m_print_error_img_id == "B");

    // A same-identity diff without a frame keeps it.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":200}})", false) == 0);
    CHECK(p.printer.m_print_error_img_id == "B");

    // A raw identity change without a frame clears the old frame.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":"E-9"}})", false) == 0);
    CHECK(p.printer.m_print_error_raw == "E-9");
    CHECK(p.printer.m_print_error_img_id.empty());

    // A same-identity diff may attach a fresh frame for the raw error.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":"E-9","err2":{"img_id":"C"}}})", false) == 0);
    CHECK(p.printer.m_print_error_img_id == "C");

    // A full snapshot with a new numeric identity replaces the frame.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":0,"print_error":300,"err2":{"img_id":"D"}}})", false) == 0);
    CHECK(p.printer.print_error == 300u);
    CHECK(p.printer.m_print_error_raw.empty());
    CHECK(p.printer.m_print_error_img_id == "D");

    // A full snapshot with a new identity and no frame also clears it.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":0,"print_error":400}})", false) == 0);
    CHECK(p.printer.print_error == 400u);
    CHECK(p.printer.m_print_error_img_id.empty());
}

TEST_CASE("A Bambu printer error report tracks the status message with the same full and diff rules",
          "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING", BBL_PRINTER_AGENT_ID);
    p.printer.printer_agent_id = BBL_PRINTER_AGENT_ID;

    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":"first detail"}})", false) == 0);
    REQUIRE(p.printer.print_error == 1342177281u);
    REQUIRE(p.printer.m_opcp_error_message == "first detail");

    // A diff that carries the same code and new text updates only the text.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":1342177281,"message":"diff detail"}})", false) == 0);
    CHECK(p.printer.print_error == 1342177281u);
    CHECK(p.printer.m_opcp_error_message == "diff detail");

    // A rejected diff must not publish the raw text it carried.
    ConnectedPrinter rejected("RUNNING", BBL_PRINTER_AGENT_ID);
    rejected.printer.printer_agent_id = BBL_PRINTER_AGENT_ID;
    rejected.printer.print_error          = 1342177281u;
    rejected.printer.m_opcp_error_message = "kept detail";
    CHECK(rejected.printer.parse_json(
              "", R"({"print":{"command":"push_status","msg":1,"print_error":1342177282,"message":"rejected detail"}})", false) == -1);
    CHECK(rejected.printer.print_error == 1342177281u);
    CHECK(rejected.printer.m_opcp_error_message == "kept detail");
}

TEST_CASE("A rejected status diff leaves the shown printer error text unchanged", "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING");
    p.printer.printer_agent_id     = "integration-agent";
    p.printer.print_error          = 1342177281u;
    p.printer.m_opcp_error_message = "kept detail";

    // No full snapshot has been seen, so the diff cannot be merged and is rejected.
    // Its raw new code and text must not be saved.
    const int result = p.printer.parse_json(
        "", R"({"print":{"command":"push_status","msg":1,"print_error":1342177282,"message":"rejected detail"}})", false);

    CHECK(result == -1);
    CHECK(p.printer.print_error == 1342177281u);
    CHECK(p.printer.m_opcp_error_message == "kept detail");
}

TEST_CASE("An accepted status diff commits the printer error text from its raw fields", "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("RUNNING");
    p.printer.printer_agent_id = "integration-agent";

    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":0,"print_error":1342177281,"message":"first detail"}})", false) == 0);
    REQUIRE(p.printer.m_opcp_error_message == "first detail");

    // A diff that omits the error keeps the text shown for the same code.
    REQUIRE(p.printer.parse_json("", R"({"print":{"command":"push_status","msg":1,"mc_print_percent":55}})", false) == 0);
    CHECK(p.printer.print_error == 1342177281u);
    CHECK(p.printer.m_opcp_error_message == "first detail");

    // A diff that carries a new code and text commits both.
    REQUIRE(p.printer.parse_json(
                "", R"({"print":{"command":"push_status","msg":1,"print_error":1342177282,"message":"diff detail"}})", false) == 0);
    CHECK(p.printer.print_error == 1342177282u);
    CHECK(p.printer.m_opcp_error_message == "diff detail");
}

TEST_CASE("A baseless status diff requests a full snapshot only after six failures",
          "[DeviceManager][Errors][integration]")
{
    json_diff diff;
    json      merged;
    const json baseless = {{"print", {{"command", "push_status"}, {"msg", 1}, {"print_error", 7}}}};

    // Each of the first five baseless diffs fails without asking for a snapshot.
    for (int i = 0; i < 5; ++i) {
        CHECK(diff.diff2all(baseless, merged) == -1);
        CHECK_FALSE(diff.is_need_request());
    }

    // The sixth consecutive failure crosses the threshold and asks for one.
    CHECK(diff.diff2all(baseless, merged) == -1);
    CHECK(diff.is_need_request());

    // A full snapshot becomes the new base; only a successfully merged diff
    // clears the pending request.
    json snapshot = {{"print", {{"command", "push_status"}, {"msg", 0}, {"print_error", 7}}}};
    diff.diff2all_base_reset(snapshot);

    const json update = {{"print", {{"command", "push_status"}, {"msg", 1}, {"mc_print_percent", 42}}}};
    CHECK(diff.diff2all(update, merged) == 0);
    CHECK_FALSE(diff.is_need_request());
    CHECK(merged["print"]["print_error"] == 7);
    CHECK(merged["print"]["mc_print_percent"] == 42);
}

TEST_CASE("Full-snapshot requests keep the request throttle", "[DeviceManager][Errors][integration]")
{
    ConnectedPrinter p("IDLE");
    REQUIRE(p.printer.command_request_push_all(true) == 0);
    REQUIRE(p.agent->sent.size() == 1);

    // The next default request is inside the three-second window and is dropped.
    CHECK(p.printer.command_request_push_all() == -1);
    CHECK(p.agent->sent.size() == 1);
}

namespace {
// A LAN device connected through the agent `agent_id` (the Orca agent unless named), driven through
// the real report entry point, which needs no running application.
struct StatusRig
{
    ScopedAppConfig                    app_config;
    std::shared_ptr<TestPrinterAgent>  agent;
    NetworkAgent                       network;
    DeviceManager                      manager{&network, false, &app_config.config};
    MachineObject*                     object = nullptr;

    explicit StatusRig(const char* agent_id = ORCA_PRINTER_AGENT_ID)
        : agent(std::make_shared<TestPrinterAgent>(agent_id)), network(nullptr, agent)
    {
        BBLocalMachine machine;
        machine.dev_id   = "status-rig-device";
        machine.dev_name = "Status rig device";
        machine.dev_ip   = "192.0.2.50";
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
        object->printer_agent_id = agent_id;
    }

    // Every printer's report goes through the real entry point.
    void report(int msg, const std::string& fields)
    {
        const std::string payload = R"({"print":{"command":"push_status","msg":)" + std::to_string(msg) +
                                    R"(,"sequence_id":"31000")" + (fields.empty() ? "" : "," + fields) + "}}";
        REQUIRE(object->parse_json("lan", payload) == 0);
    }

    // A usable get_capabilities reply carrying `capabilities`.
    void manifest(const std::string& capabilities)
    {
        REQUIRE(object->parse_json("lan", R"({"info":{"command":"get_capabilities","result":0,"capabilities":)" + capabilities + "}}") == 0);
    }
    // A usable get_capabilities reply with arbitrary top-level info fields, such as extensions.
    void manifest_fields(const std::string& fields)
    {
        REQUIRE(object->parse_json("lan", R"({"info":{"command":"get_capabilities","result":0,)" + fields + "}}") == 0);
    }
    // A usable manifest whose capabilities are the topology, and the flags given with it.
    void topology(const json& topology, const json& flags = json::object())
    {
        manifest(json{{"topology", topology}, {"flags", flags}}.dump());
    }

    // A status report built as a JSON object, for fields that need computed bitfields.
    void report_fields(int msg, const json& fields)
    {
        json print = fields.is_object() ? fields : json::object();
        print["command"]     = "push_status";
        print["msg"]         = msg;
        print["sequence_id"] = "31000";
        REQUIRE(object->parse_json("lan", json{{"print", print}}.dump()) == 0);
    }
};
} // namespace

TEST_CASE("An OPCP printer's homed axes decide which axes may be jogged", "[DeviceManager][integration]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    // Before any report the printer has no homing state of its own.
    CHECK(object.is_axis_at_home("X"));

    // Nothing homed yet: unlike a home_flag of 0, an empty homed_axes asks to home every axis.
    rig.report(0, R"("homed_axes":"")");
    CHECK_FALSE(object.is_axis_at_home("X"));
    CHECK_FALSE(object.is_axis_at_home("Y"));
    CHECK_FALSE(object.is_axis_at_home("Z"));

    rig.report(1, R"("homed_axes":"xy")");
    CHECK(object.is_axis_at_home("X"));
    CHECK(object.is_axis_at_home("Y"));
    CHECK_FALSE(object.is_axis_at_home("Z"));

    // A diff that leaves the field out keeps the axes of the stored report.
    rig.report(1, R"("print_percent":5)");
    CHECK(object.is_axis_at_home("Y"));
    CHECK_FALSE(object.is_axis_at_home("Z"));

    rig.report(1, R"("homed_axes":"XYZ")");
    CHECK(object.is_axis_at_home("Z"));

    // The motors released.
    rig.report(1, R"("homed_axes":"")");
    CHECK_FALSE(object.is_axis_at_home("X"));
}

TEST_CASE("An OPCP printer's print_percent and print_remain_time give the job's progress and time left", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"RUNNING","print_percent":26,"print_remain_time":29)");
    CHECK(object.mc_print_percent == 26);
    CHECK(object.mc_left_time == 29 * 60);

    // Either may come as a string of digits.
    rig.report(1, R"("print_percent":"27","print_remain_time":"28")");
    CHECK(object.mc_print_percent == 27);
    CHECK(object.mc_left_time == 28 * 60);

    // mc_percent and mc_remaining_time stay separate from OPCP's progress fields; the legacy stage
    // fields map to the canonical stage list and current stage.
    rig.report(1, R"("mc_percent":90,"mc_remaining_time":5,"stg":[14],"stg_cur":14)");
    CHECK(object.mc_print_percent == 27);
    CHECK(object.mc_left_time == 28 * 60);
    CHECK(object.stage_list_info == std::vector<int>{14});
    CHECK(object.stage_curr == 14);
}

TEST_CASE("Each job a printer starts is counted, also one that prints the same file again", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"FINISH","gcode_file":"Cube.gcode.3mf")");
    const int before = object.job_start_count;

    rig.report(1, R"("gcode_state":"RUNNING")");
    CHECK(object.job_start_count == before + 1);
    // Pausing, resuming and a full report belong to the same job.
    rig.report(1, R"("gcode_state":"PAUSE")");
    rig.report(1, R"("gcode_state":"RUNNING")");
    rig.report(0, R"("gcode_state":"RUNNING","gcode_file":"Cube.gcode.3mf")");
    CHECK(object.job_start_count == before + 1);

    rig.report(1, R"("gcode_state":"FAILED")");
    rig.report(1, R"("gcode_state":"PREPARE")");
    rig.report(1, R"("gcode_state":"RUNNING")");
    CHECK(object.job_start_count == before + 2);

    // Another job may have started while the printer was not followed.
    object.reset();
    rig.report(0, R"("gcode_state":"RUNNING","gcode_file":"Cube.gcode.3mf")");
    CHECK(object.job_start_count == before + 3);
}

TEST_CASE("A job without a plate does not keep the plate of the job before it", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"RUNNING","gcode_file":"Cube.gcode.3mf","plate_idx":2)");
    CHECK(object.m_plate_index == 2);
    // A diff leaves out what has not changed.
    rig.report(1, R"("print_percent":26)");
    CHECK(object.m_plate_index == 2);
    rig.report(0, R"("gcode_state":"RUNNING","gcode_file":"Cone.gcode.3mf")");
    CHECK(object.m_plate_index == -1);
}

TEST_CASE("A printer that reports no homed_axes treats every axis as homed", "[DeviceManager][integration]")
{
    MachineObject object(nullptr, nullptr, "test", "home-flag-device", "192.0.2.51");
    CHECK(object.is_axis_at_home("X"));
    CHECK(object.is_axis_at_home("Y"));
    CHECK(object.is_axis_at_home("Z"));

    // An explicit empty homed_axes is not "unset": it asks to home every axis.
    object.parse_opcp_printer_state(json{{"homed_axes", ""}});
    CHECK_FALSE(object.is_axis_at_home("X"));
    CHECK_FALSE(object.is_axis_at_home("Y"));
    CHECK_FALSE(object.is_axis_at_home("Z"));

    object.parse_opcp_printer_state(json{{"homed_axes", "xz"}});
    CHECK(object.is_axis_at_home("X"));
    CHECK_FALSE(object.is_axis_at_home("Y"));
    CHECK(object.is_axis_at_home("Z"));
}

TEST_CASE("An OPCP printer's print_options set the Print Options switches", "[DeviceManager][integration]")
{
    ManagedPrinter printer("opcp-options-device", "192.0.2.52");
    MachineObject& object = *printer.object;
    auto apply = [&object](const char* options) { object.parse_opcp_printer_state(json::parse(options)); };

    apply(R"({"print_options":{"auto_recovery":true,"sound_enable":true,"filament_tangle_detect":true,
              "nozzle_blob_detect":true,"auto_switch_filament":true,"air_print_detect":true}})");
    CHECK(object.xcam_auto_recovery_step_loss);
    CHECK(object.xcam_allow_prompt_sound);
    CHECK(object.xcam_filament_tangle_detect);
    CHECK(object.nozzle_blob_detection_enabled);
    CHECK(object.GetFilaSystem()->IsAutoRefillEnabled());
    CHECK(object.ams_air_print_status);

    // A key it leaves out, or a value that is not a boolean, keeps the setting.
    apply(R"({"print_options":{"sound_enable":false,"auto_recovery":"off"}})");
    CHECK_FALSE(object.xcam_allow_prompt_sound);
    CHECK(object.xcam_auto_recovery_step_loss);
    CHECK(object.xcam_filament_tangle_detect);

    // For 3 s after the user changes an option, a report does not undo it on screen.
    object.xcam_allow_prompt_sound      = true;
    object.xcam_prompt_sound_hold_start = time(nullptr);
    apply(R"({"print_options":{"sound_enable":false,"filament_tangle_detect":false}})");
    CHECK(object.xcam_allow_prompt_sound);
    CHECK_FALSE(object.xcam_filament_tangle_detect);
}

TEST_CASE("Status reports from an OPCP printer leave its manifest's capabilities in place", "[DeviceManager][integration]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    object.apply_capability_manifest(json::parse(R"({
        "command":"get_capabilities",
        "capabilities":{"flags":{"support_prompt_sound":true,"support_filament_tangle_detect":true,
                                 "support_motor_noise_cali":true}}
    })"));

    rig.report(0, R"("homed_axes":"","print_options":{"sound_enable":false})");
    rig.report(1, R"("homed_axes":"xyz","print_options":{"filament_tangle_detect":true})");
    CHECK(object.is_support_prompt_sound);
    CHECK(object.is_support_filament_tangle_detect);
    CHECK(object.is_support_motor_noise_cali);
    // The diff's option merged into the stored ones: both settings stand.
    CHECK_FALSE(object.xcam_allow_prompt_sound);
    CHECK(object.xcam_filament_tangle_detect);
}

namespace {
// An OPCP device.extruder block for `count` tools with `current` the current tool, each tool's own
// spool holder loaded and the current tool at 215 °C. `loading` names a tool that runs a load,
// whose star then holds `loading_star`.
json opcp_tools(int count, int current = 0, std::optional<int> loading = std::nullopt, int loading_star = 0)
{
    json info = json::array();
    for (int id = 0; id < count; ++id) {
        const int holder = (255 - id) << 8;
        const int star   = loading && *loading == id ? loading_star : holder;
        info.push_back({{"id", id}, {"temp", 25 | (id == current ? 215 << 16 : 0)}, {"info", 8},
                        {"snow", holder}, {"star", star}, {"spre", holder}, {"hnow", id}});
    }
    const int state = count | (current << 4) | (current << 8) | (loading ? (*loading << 15) | (1 << 19) : 0);
    return json{{"state", state}, {"info", info}};
}

std::string device_fields(const json& extruder, const json& nozzle = json())
{
    json device = {{"extruder", extruder}};
    if (!nozzle.is_null())
        device["nozzle"] = nozzle;
    return R"("device":)" + device.dump();
}

// device.nozzle entries in the order given, each {id, diameter}.
json opcp_nozzles(const std::vector<std::pair<int, double>>& entries)
{
    json info = json::array();
    for (const auto& [id, diameter] : entries)
        info.push_back({{"id", id}, {"diameter", diameter}, {"type", "N/A"}});
    return json{{"info", info}};
}

// One tray of a slot group, loaded with `type` in colour `color`.
json opcp_tray(int slot, const std::string& type = "PLA", const std::string& color = "FFFFFFFF")
{
    return {{"id", std::to_string(slot)}, {"tray_type", type}, {"tray_info_idx", type == "PLA" ? "OFDSrzZ8" : "OFYPdQJh"},
            {"tray_color", color}, {"nozzle_temp_min", "190"}, {"nozzle_temp_max", "230"}, {"tag_uid", "0000000000000000"}};
}

// A manifest topology with `tools` tools and the given units, each {ams_id, lanes, feeds} (OPCP 06,
// Topology).
json opcp_topology(const std::vector<std::tuple<int, int, std::vector<std::string>>>& units, int tools = 1)
{
    json topology = {{"tools", json::array()}, {"material_units", json::array()}};
    for (int tool = 0; tool < tools; ++tool)
        topology["tools"].push_back({{"id", "T" + std::to_string(tool)}});
    for (const auto& [ams_id, lanes, feeds] : units)
        topology["material_units"].push_back({{"ams_id", ams_id}, {"model", "Box"}, {"lane_count", lanes}, {"feeds", feeds},
                                              {"dryer", false}, {"rfid", false}});
    return topology;
}

// A slot group with the given units, each {ams_id, lanes}, every lane listed, and one spool holder.
std::string slot_group(const std::vector<std::pair<int, int>>& units, const json& ams_extra = json::object())
{
    json ams = ams_extra;
    ams["ams"] = json::array();
    for (const auto& [ams_id, lanes] : units) {
        json trays = json::array();
        for (int slot = 0; slot < lanes; ++slot)
            trays.push_back(opcp_tray(slot));
        ams["ams"].push_back({{"id", std::to_string(ams_id)}, {"tray", trays}});
    }
    json group = {{"ams", ams}, {"vir_slot", json::array({opcp_tray(0, "PETG")})}};
    group["vir_slot"][0]["id"] = "255";
    const std::string dumped = group.dump();
    return dumped.substr(1, dumped.size() - 2);
}
} // namespace

TEST_CASE("An OPCP unit with a dryer reports its drying, and drying is sent only within its range", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object     = *rig.object;
    json           with_dryer = opcp_topology({{0, 4, {"T0"}}, {1, 4, {"T0"}}});
    with_dryer["material_units"][0]["dryer"]        = true;
    with_dryer["material_units"][0]["dry_temp_min"] = 45;
    with_dryer["material_units"][0]["dry_temp_max"] = 65;
    rig.topology(with_dryer, {{"support_remote_dry", true}});
    // The slot group with unit 0's drying fields.
    auto group = [](const json& drying) {
        json fields = json::parse("{" + slot_group({{0, 4}, {1, 4}}) + "}");
        fields["ams"]["ams"][0].update(drying);
        const std::string dumped = fields.dump();
        return dumped.substr(1, dumped.size() - 2);
    };

    rig.report(0, group({{"dry_status", 2}, {"dry_sub_status", 1}, {"dry_time", 480},
                         {"dry_setting", {{"dry_filament", "PLA"}, {"dry_temperature", 55}, {"dry_duration", 8}}}}));
    DevFilaSystem& system = *object.GetFilaSystem();
    DevAms*        dryer  = system.GetAmsById("0");
    DevAms*        box    = system.GetAmsById("1");
    REQUIRE(dryer != nullptr);
    REQUIRE(box != nullptr);
    CHECK(dryer->IsSupportRemoteDry(&object));
    CHECK(dryer->GetDryTempRange() == std::make_optional(std::make_pair(45, 65)));
    CHECK(dryer->GetDryPresetType() == DevAmsType::N3F);
    CHECK(dryer->GetDryStatus() == DevAms::DryStatus::Drying);
    CHECK(dryer->GetDrySubStatus() == DevAms::DrySubStatus::Heating);
    CHECK(dryer->GetLeftDryTime() == 480);
    REQUIRE(dryer->GetDrySettings().has_value());
    CHECK(dryer->GetDrySettings()->dry_filament == "PLA");
    CHECK(dryer->GetDrySettings()->dry_temp == 55);
    CHECK(dryer->GetDrySettings()->dry_hour == 8);
    CHECK_FALSE(box->IsSupportRemoteDry(&object));
    CHECK_FALSE(box->GetDryTempRange().has_value());

    // A dryer the manifest does not let the app run is not offered.
    rig.topology(with_dryer);
    CHECK_FALSE(dryer->IsSupportRemoteDry(&object));
    rig.topology(with_dryer, {{"support_remote_dry", true}});
    CHECK(dryer->IsSupportRemoteDry(&object));

    REQUIRE(system.CtrlAmsStartDryingHour(0, "PLA", 55, 8, false, 45, false) == 0);
    const json drying = rig.agent->published_message.at("print");
    CHECK(drying.at("command") == "ams_filament_drying");
    CHECK(drying.at("ams_id") == 0);
    CHECK(drying.at("mode") == 1);
    CHECK(drying.at("temp") == 55);
    CHECK(drying.at("duration") == 8);

    // Outside the unit's range, or to a unit without a dryer, nothing is sent.
    rig.agent->published_message = json();
    CHECK(system.CtrlAmsStartDryingHour(0, "PLA", 70, 8, false, 45, false) == -1);
    CHECK(system.CtrlAmsStartDryingHour(1, "PLA", 55, 8, false, 45, false) == -1);
    CHECK(rig.agent->published_message.is_null());

    // Once drying ends the group leaves out the step, the setting and the time, and lists why the
    // unit cannot start again.
    rig.report(1, group({{"dry_status", 0}, {"dry_sf_reason", {3, 6}}}));
    CHECK(dryer->GetDryStatus() == DevAms::DryStatus::Off);
    CHECK(dryer->GetDrySubStatus() == DevAms::DrySubStatus::Off);
    CHECK_FALSE(dryer->GetDrySettings().has_value());
    CHECK(dryer->GetLeftDryTime() == 0);
    REQUIRE(dryer->GetCannotDryReason().has_value());
    CHECK(*dryer->GetCannotDryReason() ==
          std::vector<DevAms::CannotDryReason>{DevAms::CannotDryReason::ConsumableAtAmsOutlet, DevAms::CannotDryReason::DryingInProgress});

    // A pushed manifest whose topology no longer gives the unit a dryer takes drying away at once,
    // before the next report.
    rig.topology(opcp_topology({{0, 4, {"T0"}}, {1, 4, {"T0"}}}), {{"support_remote_dry", true}});
    CHECK_FALSE(dryer->IsSupportRemoteDry(&object));
    CHECK_FALSE(dryer->GetDryTempRange().has_value());
}

TEST_CASE("An OPCP unit behind a switch follows tool_now, and a slot's tag read shows from rfid_state", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    rig.topology(opcp_topology({{0, 4, {"T0", "T1"}}}, 2));
    // The slot group with unit 0's fields and its slot 1's fields.
    auto group = [](const json& unit, const json& tray) {
        json fields = json::parse("{" + slot_group({{0, 4}}) + "}");
        fields["ams"]["ams"][0].update(unit);
        fields["ams"]["ams"][0]["tray"][1].update(tray);
        const std::string dumped = fields.dump();
        return dumped.substr(1, dumped.size() - 2);
    };

    rig.report(0, device_fields(opcp_tools(2)) + "," + group({{"tool_now", 1}}, {{"rfid_state", "reading"}}));
    DevAms* unit = rig.object->GetFilaSystem()->GetAmsById("0");
    REQUIRE(unit != nullptr);
    CHECK(unit->GetRoutedTool() == std::make_optional(1));
    CHECK(unit->GetExtruderId() == 1);
    REQUIRE(unit->GetTray("0") != nullptr);
    REQUIRE(unit->GetTray("1") != nullptr);
    CHECK(unit->GetTray("1")->rfid_state == "reading");
    CHECK(unit->GetTray("0")->rfid_state.empty());

    rig.report(1, group({{"tool_now", 0}}, {{"rfid_state", "done"}}));
    CHECK(unit->GetExtruderId() == 0);
    CHECK(unit->GetTray("1")->rfid_state == "done");
}

TEST_CASE("An OPCP printer's device.extruder gives its tools, with or without Bambu's markers", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    const bool with_markers = GENERATE(false, true);
    const std::string markers = with_markers ? R"("cfg":"0","fun":"0","aux":"0","stat":"0",)" : "";

    rig.report(0, markers + device_fields(opcp_tools(2, 1)));
    // The markers are ignored.
    const DevExtderSystem& tools = *object.GetExtderSystem();
    REQUIRE(tools.GetTotalExtderCount() == 2);
    CHECK(tools.GetCurrentExtderId() == 1);
    CHECK(tools.GetExtderById(1)->GetTargetTemp() == 215);
    CHECK(tools.GetExtderById(1)->GetSlotNow().ams_id == "254");
    CHECK(tools.GetExtderById(1)->GetSlotNow().slot_id == "0");
}

namespace {
// A tray as the BBL simulator's H2C and A2L report it, cut to the fields the Device tab reads.
json bambu_tray(const std::string& id, const std::string& type, const std::string& color, const std::string& idx)
{
    return {{"id", id}, {"tray_type", type}, {"tray_color", color}, {"tray_info_idx", idx}, {"tag_uid", "0000000000000000"},
            {"nozzle_temp_min", "190"}, {"nozzle_temp_max", "230"}};
}

// The status fields of the BBL simulator's H2C: Bambu's markers, two tools (tool 1 loaded from the
// AMS HT), a nozzle rack beside the two tool nozzles, a 4-slot AMS on tool 0 and an AMS HT on tool 1.
std::string h2c_report()
{
    json print = {{"cfg", "C03C57DA99"}, {"fun", "14027FF18FFF9CB7"}, {"aux", "2501004"}, {"stat", "7C0258000"},
                  {"nozzle_temper", 28}, {"nozzle_target_temper", 0}};
    print["device"]["extruder"] = json::parse(R"({"state":32770,"info":[
        {"id":0,"filam_bak":[],"hnow":0,"hpre":0,"htar":0,"info":1545,"snow":65279,"spre":65279,"star":65279,"stat":0,"temp":28},
        {"id":1,"filam_bak":[],"hnow":1,"hpre":1,"htar":1,"info":1048,"snow":32768,"spre":32768,"star":32768,"stat":0,"temp":28}]})");
    print["device"]["nozzle"] = json::parse(R"({"exist":3866627,"state":0,"src_id":18,"tar_id":18,"info":[
        {"id":17,"diameter":0.4,"type":"HS01","stat":0,"wear":128},
        {"id":1,"diameter":0.4,"type":"HS01","stat":0,"wear":0},
        {"id":0,"diameter":0.4,"type":"HS01","stat":0,"wear":128},
        {"id":16,"diameter":0.2,"type":"HS00","stat":0,"wear":128}]})");
    print["device"]["holder"] = json::parse(R"({"info":1,"job":0,"pos":3,"stat":0,"step":[0]})");
    print["ams"] = {{"ams_exist_bits", "11"}, {"tray_exist_bits", "1000f"}, {"tray_is_bbl_bits", "1000f"},
                    {"tray_read_done_bits", "1000f"}, {"tray_reading_bits", "0"}, {"tray_now", "255"}, {"tray_pre", "255"},
                    {"tray_tar", "255"}, {"insert_flag", true}, {"power_on_flag", false}, {"version", 376781}};
    print["ams"]["ams"] = json::array(
        {{{"id", "0"}, {"info", "10001003"}, {"humidity", "1"}, {"temp", "32.7"},
          {"tray", json::array({bambu_tray("0", "PLA", "0086D6FF", "OFoiVqVM"), bambu_tray("1", "PLA", "F4EE2AFF", "OFoiVqVM"),
                                bambu_tray("2", "PLA", "EC008CFF", "OFoiVqVM"), bambu_tray("3", "PETG", "FFFFFFFF", "OFocyw69")})}},
         {{"id", "128"}, {"info", "11001104"}, {"humidity", "1"}, {"temp", "29.7"},
          {"tray", json::array({bambu_tray("0", "PLA", "7C4B00FF", "OFesA6rF")})}}});
    const std::string dumped = print.dump();
    return dumped.substr(1, dumped.size() - 2);
}

// The status fields of the BBL simulator's A2L: one tool and an AMS lite (id 16) with three spools
// and a fourth slot whose stale material the tray_exist_bits mask hides.
std::string a2l_report()
{
    json print = {{"cfg", "120001c70a09"}, {"fun", "100d102002fbd"}, {"aux", "31004"}, {"stat", "70040000"},
                  {"nozzle_temper", 28}, {"nozzle_target_temper", 0}};
    print["device"]["extruder"] = json::parse(R"({"state":1,"info":[
        {"id":0,"filam_bak":[],"hnow":0,"hpre":0,"htar":0,"info":8,"snow":65535,"spre":65535,"star":65535,"stat":0,"temp":28}]})");
    print["device"]["nozzle"] = json::parse(R"({"exist":1,"state":0,"info":[{"id":0,"diameter":0.4,"type":"HA00","wear":0}]})");
    print["ams"] = {{"ams_exist_bits", "1000"}, {"tray_exist_bits", "7000000"}, {"tray_is_bbl_bits", "7000000"},
                    {"tray_read_done_bits", "7000000"}, {"tray_reading_bits", "0"}, {"tray_now", "255"}, {"tray_pre", "255"},
                    {"tray_tar", "255"}, {"insert_flag", true}, {"power_on_flag", false}, {"version", 323}};
    print["ams"]["ams"] = json::array(
        {{{"id", "16"}, {"info", "30001005"}, {"humidity", "5"}, {"temp", "0.0"},
          {"tray", json::array({bambu_tray("0", "PLA", "F7D959FF", "OFoiVqVM"), bambu_tray("1", "PLA", "E9AFCFFF", "OFDSrzZ8"),
                                bambu_tray("2", "PLA", "0086D6FF", "OFoiVqVM"), bambu_tray("3", "PLA", "7D6556FF", "OFoiVqVM")})}}});
    const std::string dumped = print.dump();
    return dumped.substr(1, dumped.size() - 2);
}

// Delivers a raw Bambu status report the way a live Bambu session does: the agent translates it
// into OPCP before the device layer reads the envelopes.
void ingest_bambu_status(StatusRig& rig, BBLPrinterAgent& bbl, const std::string& fields)
{
    json message{{"print", json::parse("{" + fields + "}")}};
    message["print"]["command"]     = "push_status";
    message["print"]["msg"]         = 0;
    message["print"]["sequence_id"] = "31000";
    const auto result = bbl.ingest_opcp(rig.object->get_dev_id(), "lan", message.dump());
    REQUIRE(result.status == 0);
    REQUIRE(result.accepted);
    for (const std::string& envelope : result.envelopes)
        REQUIRE(rig.object->parse_json("lan", envelope) == 0);
}
} // namespace

TEST_CASE("A Bambu H2C's report is read in Bambu's format as before", "[DeviceManager][OPCP]")
{
    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    MachineObject&         object = *rig.object;
    // The agent translates the vendor report once; a repeated full snapshot leaves the same state.
    ingest_bambu_status(rig, bbl, h2c_report());
    ingest_bambu_status(rig, bbl, h2c_report());

    CHECK(object.effective_printer_agent_id() == BBL_PRINTER_AGENT_ID);

    const DevExtderSystem& tools = *object.GetExtderSystem();
    REQUIRE(tools.GetTotalExtderCount() == 2);
    CHECK(tools.GetCurrentExtderId() == 0);
    // Bambu's 0xFEFF slot marker means no loaded spool holder in OPCP.
    CHECK(tools.GetExtderById(0)->GetSlotNow().ams_id == "255");
    CHECK(tools.GetExtderById(1)->GetSlotNow().ams_id == "128");
    CHECK(tools.GetExtderById(1)->GetSlotNow().slot_id == "0");

    // The nozzle list with ids under 16 mounted on the tools and 16 and up in the rack.
    const auto& nozzles = object.GetNozzleSystem()->GetExtNozzles();
    CHECK(nozzles.size() == 2);
    CHECK(object.GetNozzleSystem()->GetRackNozzles().size() == 2);

    const auto& units = object.GetFilaSystem()->GetAmsList();
    REQUIRE(units.size() == 2);
    CHECK(units.at("0")->GetTrays().size() == 4);
    CHECK(units.at("0")->GetBindedExtruderSet() == std::set<int>{0});
    CHECK(units.at("0")->GetTrays().at("3")->m_fila_type == "PETG");
    CHECK(units.at("128")->GetTrays().size() == 1);
    CHECK(units.at("128")->GetBindedExtruderSet() == std::set<int>{1});
}

TEST_CASE("A two-extruder Bambu printer's synced filaments keep the extruder that feeds them", "[DeviceManager][AMS]")
{
    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    // The AMS feeds tool 0, on the right, and the AMS HT tool 1, on the left. Each side has a spool holder.
    const json holders = json::array({bambu_tray("254", "PLA", "11AA11FF", "GFL99"), bambu_tray("255", "PLA", "AA1111FF", "GFL99")});
    ingest_bambu_status(rig, bbl, h2c_report() + R"(,"vir_slot":)" + holders.dump());

    PresetBundle                bundle;
    VendorProfile::PrinterModel model;
    model.name                   = "Two Nozzle Test Printer";
    bundle.vendors["BBL"].models = {model};
    DynamicPrintConfig& printer  = bundle.printers.get_edited_preset().config;
    printer.set_key_value("printer_model", new ConfigOptionString(model.name));
    printer.set_key_value("nozzle_diameter", new ConfigOptionFloats{0.4, 0.4});
    // Logical extruder 0 is the left one, the printer's tool 1, as Bambu's two-nozzle profiles set it.
    printer.set_key_value("physical_extruder_map", new ConfigOptionInts{1, 0});
    REQUIRE(bundle.is_bbl_vendor());

    bundle.filament_ams_list = GUI::Sidebar::build_filament_ams_list(*rig.object, &bundle);

    const auto units = [](const auto& slots) {
        std::vector<std::string> ids;
        for (const DynamicPrintConfig& slot : slots)
            ids.push_back(slot.opt_string("ams_id", 0u));
        return ids;
    };

    SECTION("the left extruder's filaments come first, each side's spool holder after its units") {
        std::vector<DynamicPrintConfig> in_order;
        for (const auto& entry : bundle.filament_ams_list)
            in_order.push_back(entry.second);
        CHECK(units(in_order) == std::vector<std::string>{"128", "254", "0", "0", "0", "0", "255"});
    }

    SECTION("each filament is grouped with the extruder it feeds") {
        const auto by_extruder = bundle.get_extruder_filament_info();
        REQUIRE(by_extruder.size() == 2);
        CHECK(units(by_extruder[0]) == std::vector<std::string>{"128", "254"});
        CHECK(units(by_extruder[1]) == std::vector<std::string>{"0", "0", "0", "0", "255"});
    }
}

TEST_CASE("A Bambu A2L's report is read in Bambu's format as before", "[DeviceManager][OPCP]")
{
    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    MachineObject&         object = *rig.object;
    ingest_bambu_status(rig, bbl, a2l_report());
    ingest_bambu_status(rig, bbl, a2l_report());

    REQUIRE(object.GetExtderSystem()->GetTotalExtderCount() == 1);
    CHECK(object.GetNozzleSystem()->GetExtNozzles().size() == 1);

    const auto& units = object.GetFilaSystem()->GetAmsList();
    REQUIRE(units.size() == 1);
    const auto& trays = units.at("16")->GetTrays();
    REQUIRE(trays.size() == 4);
    CHECK(trays.at("0")->is_tray_info_ready());
    CHECK(trays.at("2")->is_tray_info_ready());
    // tray_exist_bits leaves slot 3 out, so the translation clears its material.
    CHECK(trays.at("3")->m_fila_type.empty());
    CHECK(trays.at("3")->setting_id.empty());
    CHECK_FALSE(trays.at("3")->is_tray_info_ready());
}

TEST_CASE("The Moonraker agent's tool block translates Klipper's gapped extruders to contiguous tools",
          "[DeviceManager][OPCP]")
{
    // The Moonraker agent numbers tools by their Klipper names, so extruder and extruder2 are
    // Klipper tools 0 and 2. Its translation compacts them to consecutive OPCP tools 0 and 1,
    // which is what the device layer reads.
    MoonrakerOpcp::PrinterState state;
    state.available = {"print_stats", "extruder", "extruder2", "toolhead"};
    const json settings = {{"extruder", {{"nozzle_diameter", 0.4}, {"max_temp", 300}}},
                           {"extruder2", {{"nozzle_diameter", 0.4}, {"max_temp", 300}}}};
    state.config = MoonrakerOpcp::read_config(settings, state.available);
    state.objects["print_stats"] = {{"state", "standby"}};
    state.objects["extruder"]    = {{"temperature", 210.0}, {"target", 200.0}};
    state.objects["extruder2"]   = {{"temperature", 25.0}, {"target", 0.0}};
    state.objects["toolhead"]    = {{"extruder", "extruder"}};

    StatusRig      rig(MOONRAKER_PRINTER_AGENT_ID);
    MachineObject& object = *rig.object;
    REQUIRE(object.parse_json("lan", MoonrakerOpcp::status(state).dump()) == 0);

    CHECK(object.effective_printer_agent_id() == MOONRAKER_PRINTER_AGENT_ID);
    const DevExtderSystem& tools = *object.GetExtderSystem();
    REQUIRE(tools.GetTotalExtderCount() == 2);
    CHECK(tools.GetExtderById(0)->GetExtId() == 0);
    CHECK(tools.GetExtderById(0)->GetTargetTemp() == 200);
    // Klipper's extruder2 is OPCP tool 1, with no gap.
    CHECK(tools.GetExtderById(1)->GetExtId() == 1);
    CHECK(tools.GetExtderById(1)->GetCurrentTemp() == 25);
}

TEST_CASE("A one-tool OPCP block takes tool 0's temperatures from the flat fields", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    rig.report(0, device_fields(opcp_tools(1)) + R"(,"nozzle_temper":31.6,"nozzle_target_temper":210)");
    const auto tool = rig.object->GetExtderSystem()->GetExtderById(0);
    CHECK(tool->GetCurrentTemp() == 31.6f);
    CHECK(tool->GetTargetTemp() == 210.0f);
    // The block's slot stays: the flat fields carry no tray_now on OPCP.
    CHECK(tool->GetSlotNow().ams_id == "255");
}

TEST_CASE("A device.extruder that fails its checks leaves the tools and the pending tool selection", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(2, 0)));
    object.targ_nozzle_id_from_pc = 1;

    json bad = opcp_tools(2, 1);
    const std::string variant = GENERATE("missing temp", "string snow", "string stat", "filam_bak not an array",
                                         "filam_bak with a string", "id gap", "count mismatch", "current tool past the count");
    DYNAMIC_SECTION(variant)
    {
        if (variant == "missing temp")
            bad["info"][1].erase("temp");
        else if (variant == "string snow")
            bad["info"][1]["snow"] = "65024";
        else if (variant == "string stat")
            bad["info"][1]["stat"] = "0";
        else if (variant == "filam_bak not an array")
            bad["info"][1]["filam_bak"] = 3;
        else if (variant == "filam_bak with a string")
            bad["info"][1]["filam_bak"] = json::array({"1"});
        else if (variant == "id gap")
            bad["info"][1]["id"] = 2;
        else if (variant == "count mismatch")
            bad["state"] = 3 | (1 << 4) | (1 << 8);
        else
            bad["state"] = 2 | (2 << 4) | (2 << 8);
        rig.report(1, device_fields(bad));

        CHECK(object.GetExtderSystem()->GetTotalExtderCount() == 2);
        CHECK(object.GetExtderSystem()->GetCurrentExtderId() == 0);
        CHECK(object.targ_nozzle_id_from_pc == 1);
    }
}

TEST_CASE("A full report without device.extruder returns an OPCP printer to one tool", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const DevExtderSystem& tools = *rig.object->GetExtderSystem();
    rig.report(0, device_fields(opcp_tools(3, 2)));
    REQUIRE(tools.GetTotalExtderCount() == 3);

    // A diff keeps the block it leaves out.
    rig.report(1, R"("print_percent":5)");
    CHECK(tools.GetTotalExtderCount() == 3);

    // A full report withdraws it, as during a firmware restart: tool 0 from the flat fields.
    rig.report(0, R"("nozzle_temper":30,"nozzle_target_temper":0)");
    CHECK(tools.GetTotalExtderCount() == 1);
    CHECK(tools.GetExtderById(0)->GetCurrentTemp() == 30);

    rig.report(1, device_fields(opcp_tools(3, 2)));
    CHECK(tools.GetTotalExtderCount() == 3);
    CHECK(tools.GetCurrentExtderId() == 2);
}

TEST_CASE("A 15-tool block reads every tool, and a unit can feed tool 14", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    json tools = opcp_tools(15, 14);
    tools["info"][14]["snow"] = 2; // unit 0, slot 2
    rig.topology(opcp_topology({{0, 4, {"T14"}}}, 15));
    rig.report(0, device_fields(tools) + "," + slot_group({{0, 4}}));

    REQUIRE(object.GetExtderSystem()->GetTotalExtderCount() == 15);
    CHECK(object.GetExtderSystem()->GetExtderById(14)->GetSlotNow().ams_id == "0");
    CHECK(object.GetExtderSystem()->GetExtderById(14)->GetSlotNow().slot_id == "2");
    CHECK(object.opcp_slot_tools(0, 1) == std::set<int>{14});
    CHECK(object.is_opcp_spool_holder(241));
    CHECK_FALSE(object.is_opcp_spool_holder(240));
}

TEST_CASE("A printer whose nozzles stay on their tools shows each tool's own nozzle", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    rig.report(0, device_fields(opcp_tools(3), opcp_nozzles({{2, 0.6}, {0, 0.4}, {1, 0.8}})));
    const DevExtderSystem& tools = *rig.object->GetExtderSystem();
    CHECK_THAT(tools.GetNozzleDiameter(0), Catch::Matchers::WithinAbs(0.4, 1e-6));
    CHECK_THAT(tools.GetNozzleDiameter(1), Catch::Matchers::WithinAbs(0.8, 1e-6));
    CHECK_THAT(tools.GetNozzleDiameter(2), Catch::Matchers::WithinAbs(0.6, 1e-6));
    CHECK(rig.object->GetNozzleSystem()->GetExtNozzleCount() == 3);
    for (int tool = 0; tool < 3; ++tool)
        CHECK(tools.GetExtderById(tool)->GetNozzleId() == tool);
}

TEST_CASE("A nozzle swap from a rack shows on the tool, and spares are listed apart from the tools", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const DevExtderSystem& tools   = *rig.object->GetExtderSystem();
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    // OPCP 04, Nozzle status: two tools holding nozzles 0 and 1, with spares 2 and 3 in a rack.
    rig.report(0, R"("gcode_state":"IDLE","device":{"extruder":{"state":2,"info":[{"id":0,"temp":25,"info":8,"snow":65535,"star":65535,"spre":65535,"hnow":0},{"id":1,"temp":25,"info":8,"snow":65535,"star":65535,"spre":65535,"hnow":1}]},"nozzle":{"info":[{"id":0,"diameter":0.4,"type":"HS01"},{"id":1,"diameter":0.4,"type":"HS01"},{"id":2,"diameter":0.4,"type":"HH01"},{"id":3,"diameter":0.6,"type":"HS00"}]}})");
    REQUIRE(tools.GetTotalExtderCount() == 2);
    CHECK(nozzles.GetExtNozzleCount() == 2);
    CHECK(nozzles.GetRackNozzles().empty());
    CHECK_THAT(tools.GetNozzleDiameter(1), Catch::Matchers::WithinAbs(0.4, 1e-6));
    CHECK(tools.GetNozzleType(1) == NozzleType::ntHardenedSteel);
    // The entries no tool's hnow names are the spares, which the Printer Parts dialog lists.
    REQUIRE(nozzles.GetOpcpSpareNozzles().size() == 2);
    CHECK(nozzles.GetOpcpSpareNozzles().at(2).GetNozzleFlowType() == NozzleFlowType::H_FLOW);
    CHECK_THAT(nozzles.GetOpcpSpareNozzles().at(3).GetNozzleDiameter(), Catch::Matchers::WithinAbs(0.6, 1e-6));
    CHECK(nozzles.GetOpcpNozzleDiameters().size() == 2);

    // Tool 1 takes nozzle 3: no entry changes, so the diff carries device.extruder alone.
    rig.report(1, R"("device":{"extruder":{"state":2,"info":[{"id":0,"temp":25,"info":8,"snow":65535,"star":65535,"spre":65535,"hnow":0},{"id":1,"temp":25,"info":8,"snow":65535,"star":65535,"spre":65535,"hnow":3}]}})");
    CHECK_THAT(tools.GetNozzleDiameter(1), Catch::Matchers::WithinAbs(0.6, 1e-6));
    CHECK(tools.GetNozzleType(1) == NozzleType::ntStainlessSteel);
    CHECK(tools.GetNozzleFlowType(1) == NozzleFlowType::S_FLOW);
    CHECK(tools.GetExtderById(1)->GetNozzleId() == 1);
    CHECK_THAT(tools.GetNozzleDiameter(0), Catch::Matchers::WithinAbs(0.4, 1e-6));
    CHECK(nozzles.GetExtNozzleCount() == 2);
    // Nozzle 1 left tool 1 for the rack.
    CHECK(nozzles.GetOpcpSpareNozzles().count(1) == 1);
    CHECK(nozzles.GetOpcpSpareNozzles().count(3) == 0);

    // A list that fails its checks is ignored, and the next swap is read against the one before it.
    rig.report(1, R"("device":{"nozzle":{"info":[{"id":0,"diameter":0,"type":"HS01"}]}})");
    json swap = json::parse(R"({"state":2,"info":[{"id":0,"temp":25,"info":8,"snow":65535,"star":65535,"spre":65535,"hnow":0},{"id":1,"temp":25,"info":8,"snow":65535,"star":65535,"spre":65535,"hnow":2}]})");
    rig.report(1, device_fields(swap));
    CHECK(tools.GetNozzleFlowType(1) == NozzleFlowType::H_FLOW);
    CHECK(tools.GetNozzleType(1) == NozzleType::ntHardenedSteel);
    // Retained canonical entries were remounted, so nozzle 3 is spare again.
    CHECK(nozzles.GetOpcpSpareNozzles().count(1) == 1);
    CHECK(nozzles.GetOpcpSpareNozzles().count(3) == 1);

    // A reconnect shows no nozzle until the printer reports again.
    rig.object->reset();
    CHECK(nozzles.GetExtNozzleCount() == 0);
    CHECK(nozzles.GetOpcpSpareNozzles().empty());
}

TEST_CASE("A two-tool printer's nozzles are grouped by the preset's extruder, rack nozzles with tool 0's", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    // With no preset, a two-tool printer takes the order of one whose tool 0 is the right extruder, 1.
    rig.report(0, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.6}})));
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    REQUIRE(nozzles.GetExtNozzleCount() == 2);
    CHECK(nozzles.GetExtNozzle(0).GetLogicExtruderId() == 1);
    CHECK(nozzles.GetExtNozzle(1).GetLogicExtruderId() == 0);

    DevNozzle spare = nozzles.GetExtNozzle(1);
    spare.SetOnRack(true);
    CHECK(spare.GetLogicExtruderId() == 1);

    for (const auto& group : nozzles.GetNozzleGroups())
        CHECK(group.extruder_id == (group.diameter == "0.4" ? 1 : 0));
}

TEST_CASE("Any other number of tools groups its nozzles by tool", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const int count = GENERATE(1, 3);
    rig.report(0, device_fields(opcp_tools(count), opcp_nozzles({{0, 0.4}, {1, 0.4}, {2, 0.4}})));
    REQUIRE(rig.object->GetExtderSystem()->GetTotalExtderCount() == count);
    for (int tool = 0; tool < count; ++tool)
        CHECK(rig.object->GetNozzleSystem()->GetExtNozzle(tool).GetLogicExtruderId() == tool);
}

TEST_CASE("The left/right switch selects the tool shown on the half clicked", "[DeviceManager][OPCP]")
{
    const auto [agent_id, left, right] = GENERATE(table<const char*, int, int>({{ORCA_PRINTER_AGENT_ID, 0, 1}, {BBL_PRINTER_AGENT_ID, 1, 0}}));
    CAPTURE(agent_id);
    StatusRig rig;
    rig.report(0, device_fields(opcp_tools(2)));
    // The rig's agent gives no order of its own, so the printer's recorded agent decides it.
    rig.object->printer_agent_id = agent_id;
    CHECK(rig.object->device_tool_for_display_index(display_index_of_switch_half(1)) == left);
    CHECK(rig.object->device_tool_for_display_index(display_index_of_switch_half(0)) == right);
}

TEST_CASE("The nozzle temperature rows show two tools left first and any other number in tool order", "[DeviceManager][OPCP]")
{
    const auto [agent_id, tools] = GENERATE(table<const char*, std::vector<int>>({{ORCA_PRINTER_AGENT_ID, {0}},
                                                                                  {ORCA_PRINTER_AGENT_ID, {0, 1}},
                                                                                  {ORCA_PRINTER_AGENT_ID, {0, 1, 2}},
                                                                                  {BBL_PRINTER_AGENT_ID, {0}},
                                                                                  {BBL_PRINTER_AGENT_ID, {1, 0}}}));
    CAPTURE(agent_id, tools);
    StatusRig rig;
    rig.report(0, device_fields(opcp_tools(int(tools.size()))));
    // The rig's agent gives no order of its own, so the printer's recorded agent decides it.
    rig.object->printer_agent_id = agent_id;
    for (int row = 0; row < int(tools.size()); ++row)
        CHECK(rig.object->tool_of_nozzle_row(row) == tools[row]);
}

TEST_CASE("A tool without a nozzle, or whose hnow names no listed nozzle, shows its nozzle as unknown", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const DevExtderSystem& tools   = *rig.object->GetExtderSystem();
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    json block = opcp_tools(2);
    const std::string variant = GENERATE("no nozzle mounted", "hnow names no entry", "hnow out of range");
    DYNAMIC_SECTION(variant)
    {
        if (variant == "no nozzle mounted")
            block["info"][1]["info"] = 0; // hnow 1 still names an entry, but bit 3 is clear
        else
            block["info"][1]["hnow"] = variant == "hnow names no entry" ? 9 : 64;
        rig.report(0, device_fields(block, opcp_nozzles({{0, 0.4}, {1, 0.6}})));

        REQUIRE(tools.GetTotalExtderCount() == 2);
        CHECK_FALSE(nozzles.ContainsExtNozzle(1));
        CHECK(tools.GetNozzleDiameter(1) == 0.0f);
        CHECK(tools.NozzleDiameterMatchesOrUnknown(1, 0.4f));
        CHECK_THAT(tools.GetNozzleDiameter(0), Catch::Matchers::WithinAbs(0.4, 1e-6));
    }
}

TEST_CASE("A nozzle numbered 63 shows on the tool that holds it", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    json block               = opcp_tools(1);
    block["info"][0]["hnow"] = 63;
    rig.report(0, device_fields(block, opcp_nozzles({{63, 0.6}, {0, 0.4}})));
    CHECK_THAT(rig.object->GetExtderSystem()->GetNozzleDiameter(0), Catch::Matchers::WithinAbs(0.6, 1e-6));
    CHECK(rig.object->GetNozzleSystem()->GetExtNozzleCount() == 1);
    CHECK(rig.object->GetNozzleSystem()->GetRackNozzles().empty());
}

TEST_CASE("A device.nozzle that fails its checks leaves the previous nozzles", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    rig.report(0, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.4}})));

    json bad = opcp_nozzles({{0, 0.6}, {1, 0.6}});
    const std::string variant = GENERATE("string stat", "duplicate id", "id 64", "negative id", "zero diameter", "number type");
    DYNAMIC_SECTION(variant)
    {
        if (variant == "string stat")
            bad["info"][1]["stat"] = "1";
        else if (variant == "duplicate id")
            bad["info"][1]["id"] = 0;
        else if (variant == "id 64")
            bad["info"][1]["id"] = 64;
        else if (variant == "negative id")
            bad["info"][1]["id"] = -1;
        else if (variant == "zero diameter")
            bad["info"][1]["diameter"] = 0;
        else
            bad["info"][1]["type"] = 1;
        rig.report(1, R"("device":{"nozzle":)" + bad.dump() + "}");
        CHECK_THAT(nozzles.GetExtNozzle(0).GetNozzleDiameter(), Catch::Matchers::WithinAbs(0.4, 1e-6));
        CHECK_THAT(nozzles.GetExtNozzle(1).GetNozzleDiameter(), Catch::Matchers::WithinAbs(0.4, 1e-6));
    }
}

TEST_CASE("Invalid device.nozzle material and flow_class fail the list checks", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    rig.report(0, device_fields(opcp_tools(1), opcp_nozzles({{0, 0.4}})));
    const std::string variant = GENERATE("empty material", "number material", "object material", "empty flow_class",
                                         "number flow_class", "boolean flow_class");
    DYNAMIC_SECTION(variant)
    {
        json bad = opcp_nozzles({{0, 0.6}});
        if (variant == "empty material")
            bad["info"][0]["material"] = "";
        else if (variant == "number material")
            bad["info"][0]["material"] = 1;
        else if (variant == "object material")
            bad["info"][0]["material"] = json::object();
        else if (variant == "empty flow_class")
            bad["info"][0]["flow_class"] = "";
        else if (variant == "number flow_class")
            bad["info"][0]["flow_class"] = 1;
        else
            bad["info"][0]["flow_class"] = true;
        rig.report(1, R"("device":{"nozzle":)" + bad.dump() + "}");
        CHECK_THAT(nozzles.GetExtNozzle(0).GetNozzleDiameter(), Catch::Matchers::WithinAbs(0.4, 1e-6));
    }
}

TEST_CASE("Device.nozzle material and flow_class override the type code", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    const auto report_nozzle = [&rig](const json& fields) {
        json entry = fields;
        entry["id"] = 0;
        entry["diameter"] = 0.4;
        json nozzle = {{"info", json::array({entry})}};
        rig.report(0, device_fields(opcp_tools(1), nozzle));
    };

    report_nozzle({{"type", "HH01"}, {"material", "brass"}, {"flow_class", "tpu_high_flow"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntBrass);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::U_FLOW);

    report_nozzle({{"type", "HH01"}, {"material", "hardened_steel"}, {"flow_class", "tpu_high_flow"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntHardenedSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::U_FLOW);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());

    report_nozzle({{"type", "HH00"}, {"material", "stainless_steel"}, {"flow_class", "high_flow"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntStainlessSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::H_FLOW);
    CHECK(DevNozzle::ToNozzleVolumeType(nozzles.GetExtNozzle(0).GetNozzleFlowType()) == NozzleVolumeType::nvtHighFlow);

    report_nozzle({{"type", "N/A"}, {"material", nullptr}, {"flow_class", "high_flow"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntUndefine);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::H_FLOW);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowWildcard());

    report_nozzle({{"type", "HS01"}, {"flow_class", "e3d_high_flow"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntHardenedSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::E_FLOW);
    CHECK(DevNozzle::ToNozzleVolumeType(nozzles.GetExtNozzle(0).GetNozzleFlowType()) == NozzleVolumeType::nvtE3DHighFlow);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());

    report_nozzle({{"type", "HS01"}, {"material", "tungsten_carbide"}, {"flow_class", "high_flow"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntTungstenCarbide);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::H_FLOW);
    CHECK(DevNozzle::ToNozzleVolumeType(nozzles.GetExtNozzle(0).GetNozzleFlowType()) == NozzleVolumeType::nvtHighFlow);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());

    // Explicit null means unknown and does not fall back to the type code.
    report_nozzle({{"type", "HH01"}, {"material", nullptr}, {"flow_class", nullptr}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntUndefine);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());
    report_nozzle({{"type", "HS01"}, {"material", nullptr}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntUndefine);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::S_FLOW);
    report_nozzle({{"type", "HH01"}, {"flow_class", nullptr}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntHardenedSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());

    // Absent fields keep what the type code expresses; material-only types express no flow.
    report_nozzle({{"type", "HH01"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntHardenedSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::H_FLOW);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());
    report_nozzle({{"type", "brass"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntBrass);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK(nozzles.GetExtNozzle(0).IsFlowNotReported());
    CHECK(nozzles.GetExtNozzle(0).IsFlowWildcard());
    report_nozzle({{"type", "hardened_steel"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntHardenedSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK(nozzles.GetExtNozzle(0).IsFlowNotReported());
    report_nozzle({{"type", "stainless_steel"}, {"material", "stainless_steel"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntStainlessSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK(nozzles.GetExtNozzle(0).IsFlowNotReported());
    CHECK(nozzles.GetExtNozzle(0).IsFlowWildcard());

    // Explicit null, N/A and an unrecognized 4-char flow char remain non-wildcard unknown.
    report_nozzle({{"type", "brass"}, {"flow_class", nullptr}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntBrass);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowNotReported());
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowWildcard());
    report_nozzle({{"type", "N/A"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntUndefine);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowWildcard());
    report_nozzle({{"type", "HZ00"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntStainlessSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowWildcard());

    // Unfamiliar canonical values are accepted without inferring from the type code.
    report_nozzle({{"type", "HS01"}, {"material", "titanium"}, {"flow_class", "low_flow"}});
    CHECK(nozzles.GetExtNozzleCount() == 1);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntUndefine);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());
    report_nozzle({{"type", "HS01"}, {"material", "hardened_steel"}, {"flow_class", "low_flow"}});
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntHardenedSteel);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());
}

TEST_CASE("A non-null flow_class reports flow-type support even for a material-only type", "[DeviceManager][OPCP]")
{
    {
        StatusRig               rig;
        const DevNozzleSystem&  nozzles = *rig.object->GetNozzleSystem();
        json entry = {{"id", 0}, {"diameter", 0.4}, {"type", "brass"}, {"flow_class", "standard"}};
        rig.report(0, device_fields(opcp_tools(1), json{{"info", json::array({entry})}}));
        CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntBrass);
        CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::S_FLOW);
        CHECK(rig.object->has_nozzle_flow_type_info);
        CHECK(rig.object->is_nozzle_flow_type_supported());
    }
    {
        StatusRig rig;
        json entry = {{"id", 0}, {"diameter", 0.4}, {"type", "N/A"}, {"flow_class", nullptr}};
        rig.report(0, device_fields(opcp_tools(1), json{{"info", json::array({entry})}}));
        CHECK_FALSE(rig.object->has_nozzle_flow_type_info);
    }
    {
        StatusRig rig;
        json entry = {{"id", 0}, {"diameter", 0.4}, {"type", "HS01"}, {"flow_class", nullptr}};
        rig.report(0, device_fields(opcp_tools(1), json{{"info", json::array({entry})}}));
        CHECK(rig.object->has_nozzle_flow_type_info);
    }
}

TEST_CASE("An unfamiliar flow_class acts as a flow wildcard for nozzle matching", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    json entry = {{"id", 0}, {"diameter", 0.4}, {"type", "brass"}, {"flow_class", "low_flow"}};
    rig.report(0, device_fields(opcp_tools(1), json{{"info", json::array({entry})}}));
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    REQUIRE(nozzles.GetExtNozzle(0).IsExist());
    CHECK(nozzles.GetExtNozzle(0).IsFlowUnfamiliar());
    CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowNotReported());
    CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntBrass);
    CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
    CHECK(rig.object->has_nozzle_flow_type_info);
    CHECK(rig.object->is_nozzle_flow_type_supported());
    CHECK(nozzles.CollectNozzles(MAIN_EXTRUDER_ID, NozzleFlowType::S_FLOW, 0.4f).size() == 1);
    CHECK(nozzles.CollectNozzles(MAIN_EXTRUDER_ID, NozzleFlowType::H_FLOW, 0.4f).size() == 1);
    CHECK(nozzles.CollectNozzles(MAIN_EXTRUDER_ID, NozzleFlowType::S_FLOW, 0.6f).empty());
}

TEST_CASE("A material-only nozzle without flow_class acts as a flow wildcard for matching", "[DeviceManager][OPCP]")
{
    {
        StatusRig rig;
        json      brass    = {{"id", 0}, {"diameter", 0.4}, {"type", "brass"}};
        json      standard = {{"id", 1}, {"diameter", 0.4}, {"type", "HS01"}};
        rig.report(0, device_fields(opcp_tools(1), json{{"info", json::array({brass, standard})}}));
        const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
        REQUIRE(nozzles.GetExtNozzle(0).IsExist());
        CHECK(nozzles.GetExtNozzle(0).GetNozzleType() == NozzleType::ntBrass);
        CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
        CHECK(nozzles.GetExtNozzle(0).IsFlowNotReported());
        CHECK(nozzles.GetExtNozzle(0).IsFlowWildcard());
        CHECK(rig.object->is_nozzle_flow_type_supported());
        CHECK(nozzles.CollectNozzles(MAIN_EXTRUDER_ID, NozzleFlowType::S_FLOW, 0.4f).size() == 1);
        CHECK(nozzles.CollectNozzles(MAIN_EXTRUDER_ID, NozzleFlowType::H_FLOW, 0.4f).size() == 1);
        CHECK(nozzles.CollectNozzles(MAIN_EXTRUDER_ID, NozzleFlowType::S_FLOW, 0.6f).empty());
    }
    {
        StatusRig rig;
        json      unknown  = {{"id", 0}, {"diameter", 0.4}, {"type", "N/A"}};
        json      standard = {{"id", 1}, {"diameter", 0.4}, {"type", "HS01"}};
        rig.report(0, device_fields(opcp_tools(1), json{{"info", json::array({unknown, standard})}}));
        const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
        REQUIRE(nozzles.GetExtNozzle(0).IsExist());
        CHECK(nozzles.GetExtNozzle(0).GetNozzleFlowType() == NozzleFlowType::NONE_FLOWTYPE);
        CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowNotReported());
        CHECK_FALSE(nozzles.GetExtNozzle(0).IsFlowWildcard());
        CHECK(rig.object->is_nozzle_flow_type_supported());
        CHECK(nozzles.CollectNozzles(MAIN_EXTRUDER_ID, NozzleFlowType::S_FLOW, 0.4f).empty());
    }
}

TEST_CASE("A nozzle swap shows without a reconnect, and a full report without device.nozzle forgets the nozzles",
          "[DeviceManager][OPCP]")
{
    StatusRig rig;
    const DevNozzleSystem& nozzles = *rig.object->GetNozzleSystem();
    rig.report(0, device_fields(opcp_tools(1), opcp_nozzles({{0, 0.4}})));
    rig.report(1, R"("device":{"nozzle":)" + opcp_nozzles({{0, 0.6}}).dump() + "}");
    CHECK_THAT(nozzles.GetExtNozzle(0).GetNozzleDiameter(), Catch::Matchers::WithinAbs(0.6, 1e-6));

    rig.report(0, device_fields(opcp_tools(1)));
    CHECK(nozzles.GetExtNozzleCount() == 0);
}

TEST_CASE("An OPCP slot group in a diff replaces the stored group whole", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}, {1, 4, {"T0"}}}));
    rig.report(0, slot_group({{0, 4}, {1, 4}},
                             json{{"cfs", json::array({2, 3, 4, 5})}}));
    REQUIRE(object.GetFilaSystem()->GetFilamentChangeSteps().size() == 4);
    REQUIRE(object.GetFilaSystem()->GetAmsList().size() == 2);

    // The feeder is removed: the new group has no cfs, and unit 1 is gone.
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report(1, slot_group({{0, 4}}));
    CHECK(object.GetFilaSystem()->GetFilamentChangeSteps().empty());
    CHECK(object.GetFilaSystem()->GetAmsList().size() == 1);

    // A group that leaves ams out contains no box units; the old one must not survive.
    json vir_slot = json::array({opcp_tray(0, "PETG")});
    vir_slot[0]["id"] = "255";
    rig.report(1, R"("vir_slot":)" + vir_slot.dump());
    CHECK(object.GetFilaSystem()->GetAmsList().empty());
    // A group that leaves vir_slot out keeps an empty holder per tool, not the old contents.
    rig.report(1, R"("ams":{"ams":[]})");
    for (const DevAmsTray& tray : object.vt_slot)
        CHECK(tray.is_slot_placeholder);
}

TEST_CASE("An OPCP unit takes its lane count and tools from the topology, every listed slot present", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    using Units = std::vector<std::pair<int, int>>;
    const auto [name, units] = GENERATE(std::make_pair(std::string("a 9-slot unit"), Units{{0, 9}}),
                                        std::make_pair(std::string("wide6"), Units{{0, 6}}),
                                        std::make_pair(std::string("sparse4"), Units{{2, 4}, {5, 4}}));
    DYNAMIC_SECTION(name)
    {
        std::vector<std::tuple<int, int, std::vector<std::string>>> described;
        for (const auto& [ams_id, lanes] : units)
            described.emplace_back(ams_id, lanes, std::vector<std::string>{"T0"});
        rig.topology(opcp_topology(described));
        rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group(units));

        REQUIRE(object.GetFilaSystem()->GetAmsList().size() == units.size());
        for (const auto& [ams_id, lanes] : units) {
            const DevAms* unit = object.GetFilaSystem()->GetAmsById(std::to_string(ams_id));
            REQUIRE(unit != nullptr);
            CHECK(unit->IsExist());
            CHECK(unit->GetTrays().size() == static_cast<size_t>(lanes));
            for (const auto& [slot, tray] : unit->GetTrays())
                CHECK(tray->is_exists);
            CHECK(unit->GetLaneTools(lanes - 1) == std::set<int>{0});
        }
    }
}

TEST_CASE("An OPCP slot is named by its unit's position and its lane, past the fourth lane too", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    const std::vector<std::pair<int, int>> units = {{2, 6}, {5, 4}};
    rig.topology(opcp_topology({{2, 6, {"T0"}}, {5, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group(units));

    const auto& fila = *object.GetFilaSystem();
    CHECK(fila.GetSlotLabelByPosition(2, 0) == "A1");
    CHECK(fila.GetSlotLabelByPosition(2, 5) == "A6");
    CHECK(fila.GetSlotLabelByPosition(5, 1) == "B2");
    CHECK(fila.GetSlotLabelByPosition(7, 0).empty());
}

TEST_CASE("A lane-split OPCP unit offers each lane only for its tool", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    json topology = opcp_topology({{2, 4, {"T1", "T3"}}}, 4);
    topology["material_units"][0]["lane_feeds"] = json::array({"T1", "T1", "T3", "T3"});
    json tools = opcp_tools(4);
    rig.topology(topology);
    std::string group = slot_group({{2, 4}});
    json        parsed = json::parse("{" + group + "}");
    parsed["ams"]["ams"][0]["tray"][2]["tray_color"] = "FF0000FF"; // lane 2, on tool 3, is red
    parsed["ams"]["ams"][0]["tray"][0]["tray_color"] = "0000FFFF"; // lane 0, on tool 1, is blue
    rig.report(0, device_fields(tools) + "," + parsed.dump().substr(1, parsed.dump().size() - 2));

    CHECK(object.opcp_slot_tools(2, 1) == std::set<int>{1});
    CHECK(object.opcp_slot_tools(2, 2) == std::set<int>{3});
    CHECK(object.opcp_load_tool(2, 3) == 3);
    // Each lane is filed under its own tool for slicing.
    CHECK(object.GetFilaSystem()->GetAmsById("2")->GetSlotTool(1) == 1);
    CHECK(object.GetFilaSystem()->GetAmsById("2")->GetSlotTool(2) == 3);

    // A red PLA filament printed on tool 1 cannot take lane 2, which reaches tool 3 only.
    FilamentInfo red;
    red.id    = 0;
    red.type  = "PLA";
    red.color = "#FF0000";
    std::vector<FilamentInfo> result;
    DevMappingUtil::ams_filament_mapping(&object, {red}, result, {true, true, false, false}, {}, false, 1);
    REQUIRE(result.size() == 1);
    CHECK(result[0].ams_id == "2");
    CHECK(result[0].slot_id != "2");
    CHECK(result[0].slot_id != "3");
    // An OPCP slot is keyed by its pair.
    CHECK(result[0].tray_id == opcp_slot_key(2, std::stoi(result[0].slot_id)));
}

TEST_CASE("Automatic mapping offers an OPCP tool's spool holder beside the unit that feeds it", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // One tool, fed by unit 0's four white PLA lanes and by its spool holder, which holds PETG.
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}));

    // The print dialog's options for a one-tool printer that prints from its unit.
    const std::vector<bool> options = {false, true, false, true};

    FilamentInfo petg;
    petg.id    = 1;
    petg.type  = "PETG";
    petg.color = "#FFFFFF";
    FilamentInfo pla;
    pla.id    = 0;
    pla.type  = "PLA";
    pla.color = "#FFFFFF";
    std::vector<FilamentInfo> result;
    REQUIRE(DevMappingUtil::ams_filament_mapping(&object, {pla, petg}, result, options) == 0);
    REQUIRE(result.size() == 2);
    CHECK(result[0].ams_id == "0");
    // The PETG only the holder holds is mapped to it, so every filament has a slot.
    CHECK(result[1].ams_id == "255");
    CHECK(result[1].slot_id == "0");
    CHECK(DevMappingUtil::is_valid_mapping_result(&object, result));
}

TEST_CASE("A unit plugged in, moved or removed shows as the printer's pushed manifest describes it", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    const auto unit = [&object](const char* ams_id) { return object.GetFilaSystem()->GetAmsById(ams_id); };

    // Before the manifest reply a unit status lists shows without its details, bound to no tool; the
    // reply binds it at once, before the next report.
    rig.report(0, device_fields(opcp_tools(2)) + "," + slot_group({{0, 4}}));
    REQUIRE(unit("0") != nullptr);
    CHECK(unit("0")->GetBindedExtruderSet().empty());
    CHECK_FALSE(unit("0")->GetSlotTool(0).has_value());
    rig.topology(opcp_topology({{0, 4, {"T0"}}}, 2));
    CHECK(unit("0")->GetBindedExtruderSet() == std::set<int>{0});

    // Unit 0 grows to six lanes and moves to tool 1, and unit 1 is plugged in on tool 0: the printer
    // pushes its whole new manifest before the status that shows them, and unit 0 moves at once.
    rig.topology(opcp_topology({{0, 6, {"T1"}}, {1, 6, {"T0"}}}, 2));
    CHECK(unit("0")->GetBindedExtruderSet() == std::set<int>{1});
    rig.report(1, slot_group({{0, 6}, {1, 6}}));
    CHECK(unit("0")->GetExtruderId() == 1);
    CHECK(unit("0")->GetTrays().size() == 6);
    CHECK(unit("0")->GetSlotTool(5) == 1);
    REQUIRE(unit("1") != nullptr);
    CHECK(unit("1")->GetBindedExtruderSet() == std::set<int>{0});
    CHECK(unit("1")->GetSlotTool(0) == 0);

    // Unit 1 is unplugged and the printer keeps its entry: left out of ams, it is absent now.
    rig.report(1, slot_group({{0, 6}}));
    CHECK(unit("1") == nullptr);

    // A unit ams lists that the topology does not describe shows without its details.
    rig.topology(opcp_topology({{0, 6, {"T1"}}}, 2));
    rig.report(1, slot_group({{0, 6}, {1, 6}}));
    REQUIRE(unit("1") != nullptr);
    CHECK(unit("1")->GetBindedExtruderSet().empty());
    CHECK(unit("1")->GetTrays().size() == 6);
    CHECK(object.opcp_load_tool(1, 0) < 0);
    CHECK(unit("0")->GetBindedExtruderSet() == std::set<int>{1});
}

TEST_CASE("An OPCP printer's fan controls come from its manifest's fan flags and the current tool's part_fan", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan& fan = *rig.object->GetFan();
    // A printer below level 5 may describe its tools in a topology without units.
    rig.manifest(R"({"flags":{"support_aux_fan":true,"support_chamber_fan":false},
                     "topology":{"tools":[{"id":"T0","part_fan":false},{"id":"T1"}]}})");
    rig.report(0, R"("gcode_state":"IDLE")");
    REQUIRE(fan.HasManifestFans());
    CHECK(fan.ManifestAuxFan());
    CHECK_FALSE(fan.ManifestChamberFan());
    CHECK_FALSE(fan.ToolPartFan(0));
    CHECK(fan.ToolPartFan(1));

    // A tool's fan is read from the manifest's topology alone, not from status.
    rig.report(1, R"("topology":{"tools":[{"id":"T0","part_fan":true}]})");
    CHECK_FALSE(fan.ToolPartFan(0));
    // A manifest the printer pushes after a fan remap replaces the tools whole.
    rig.manifest(R"({"flags":{"support_aux_fan":true},"topology":{"tools":[{"id":"T0"},{"id":"T1","part_fan":false}]}})");
    CHECK(fan.ToolPartFan(0));
    CHECK_FALSE(fan.ToolPartFan(1));

    // The two flags alone say which printer-wide fans there are: a null or absent flag offers none, a
    // retired fan_indexes is not read, and neither are the flags' values in status.
    rig.manifest(R"({"fan_indexes":[2,3],"flags":{"support_aux_fan":null,"support_chamber_fan":true}})");
    rig.report(1, R"("support_aux_fan":true)");
    CHECK_FALSE(fan.ManifestAuxFan());
    CHECK(fan.ManifestChamberFan());
    rig.manifest(R"({"flags":{}})");
    CHECK_FALSE(fan.ManifestAuxFan());
    CHECK_FALSE(fan.ManifestChamberFan());

    // The chamber fan's control follows support_chamber_fan, not the auxiliary fan's flag.
    rig.manifest(R"({"flags":{"support_aux_fan":false,"support_chamber_fan":true}})");
    fan.PrepareFanControls();
    std::set<int> parts;
    for (const auto& part : fan.GetAirDuctData().parts)
        parts.insert(part.id);
    CHECK(parts == std::set<int>{int(AIR_FUN::FAN_COOLING_0_AIRDOOR), int(AIR_FUN::FAN_CHAMBER_0_IDX)});
}

TEST_CASE("An OPCP tool's part_fan is read by the tool's id, not its place in tools[]", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan& fan = *rig.object->GetFan();
    rig.topology(json::parse(R"({"tools":[{"id":"T2","part_fan":false},{"id":"T0","part_fan":true},{"id":"T1"}]})"));
    CHECK(fan.ToolPartFan(0));
    CHECK(fan.ToolPartFan(1));
    CHECK_FALSE(fan.ToolPartFan(2));

    // An id past the tools the topology lists, or past the 15 a printer reports, names no tool.
    rig.topology(json::parse(R"({"tools":[{"id":"T0"},{"id":"T2147483647","part_fan":false},{"id":"T1","part_fan":false}]})"));
    CHECK(fan.ToolPartFan(0));
    CHECK_FALSE(fan.ToolPartFan(1));
    CHECK(fan.ToolPartFan(2147483647));
}

TEST_CASE("Airflow mode and filter commands require permission and advertised modes", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    DevFan&        fan    = *object.GetFan();

    // Without manifest permission or parsed modes nothing is published.
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_COOLING_FILT, -1, [](const json&) {}) == -1);
    CHECK(rig.agent->published_message.is_null());

    rig.manifest(R"({"flags":{"support_airflow_control":true}})");
    rig.report(0, R"("device":{"airflow":{"mode":"heating","modes":[{"mode":"heating","manual_parts":[],"off_parts":[]}]}})");
    // An unadvertised mode is refused before allocating a sequence id or callback.
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_COOLING_FILT, -1, [](const json&) {}) == -1);
    CHECK(rig.agent->published_message.is_null());
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_HEATING_INTERNAL_FILT, -1, [](const json&) {}) == 0);
    CHECK(rig.agent->published_message.at("print").at("command") == "set_airflow");
    CHECK(rig.agent->published_message.at("print").at("mode") == "heating");
    CHECK_FALSE(rig.agent->published_message.at("print").contains("cooling_filter_enabled"));

    // Filter selection requires cooling mode, advertised filter support and submode 0 or 1.
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_HEATING_INTERNAL_FILT, 1, [](const json&) {}) == -1);
    rig.manifest(R"({"flags":{"support_airflow_control":true,"support_cooling_filter":true}})");
    rig.report(0, R"("device":{"airflow":{"mode":"cooling","modes":[{"mode":"cooling","manual_parts":[],"off_parts":[]}]}})");
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_COOLING_FILT, 2, [](const json&) {}) == -1);
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_COOLING_FILT, 1, [](const json&) {}) == 0);
    CHECK(rig.agent->published_message.at("print").at("cooling_filter_enabled") == true);

    // A failed publish returns failure and does not leave a pending callback behind.
    rig.agent->reply = -1;
    rig.report(0, R"("device":{"airflow":{"mode":"cooling","modes":[{"mode":"cooling","manual_parts":[],"off_parts":[]}]}})");
    bool callback_invoked = false;
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_COOLING_FILT, 1,
                                       [&callback_invoked](const json&) { callback_invoked = true; }) == -1);
    const std::string failed_sequence = rig.agent->published_message.at("print").at("sequence_id").get<std::string>();
    CHECK(fan.command_handle_response(json{{"sequence_id", failed_sequence}}) == 0);
    CHECK_FALSE(callback_invoked);
}

TEST_CASE("Fan speed commands address only fixed fan indices", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan&   fan = *rig.object->GetFan();

    for (int id : {1, 2, 3})
        CHECK(is_fixed_fan_index(id));
    for (int id : {0, 4, 5, 6, 10, 11, 12, 13, 14, 15})
        CHECK_FALSE(is_fixed_fan_index(id));

    // Non-standard airflow actuators are not set_fan controls, so no command is published.
    CHECK(fan.command_control_fan_new(int(AIR_FUN::AIR_FUN_FILTER), 50) == -1);
    CHECK(fan.command_control_fan_new(int(AIR_FUN::AIR_FUN_CHAMBER_DAMPER), 50) == -1);
    CHECK(fan.command_control_fan_new(int(AIR_FUN::FAN_MC_BOARD_0_IDX), 50) == -1);
    CHECK(fan.command_control_fan_new(int(AIR_FUN::FAN_INNNER_LOOP_FAN_0_IDX), 50) == -1);
    CHECK(rig.agent->published_message.is_null());

    REQUIRE(fan.command_control_fan_new(int(AIR_FUN::FAN_REMOTE_COOLING_0_IDX), 50) == 0);
    const json& published = rig.agent->published_message.at("print");
    CHECK(published.at("command") == "set_fan");
    CHECK(published.at("fan_index") == int(AIR_FUN::FAN_REMOTE_COOLING_0_IDX));
    CHECK(published.at("speed") == 50);
}

TEST_CASE("An OPCP printer's fan panel keeps its manifest fans while status airflow modes are read", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan&   fan = *rig.object->GetFan();
    rig.manifest(R"({"flags":{"support_aux_fan":true,"support_chamber_fan":true,"support_airflow_control":true},
                     "airduct":{"modes":[{"id":0,"ctrl":[1,3],"off":[6]}],"cooling_filter":true}})");
    rig.report(0, R"("device":{"airflow":{"mode":"cooling","cooling_filter_enabled":true,
                    "modes":[{"mode":"cooling","manual_parts":["part-0"],"off_parts":[]}],
                    "parts":[{"id":"part-0","kind":"fan","function":"filter","state_percent":40,
                              "min_percent":0,"max_percent":100}]}})");
    CHECK(fan.GetSupportAirduct());
    REQUIRE(fan.GetAirDuctData().modes.size() == 1);
    CHECK(fan.GetAirDuctData().curren_mode == AIR_DUCT_COOLING_FILT);
    CHECK(fan.GetAirDuctData().m_sub_mode == 1);
    CHECK_FALSE(fan.GetAirDuctData().IsSupportCoolingFilter());
    REQUIRE(fan.GetAirDuctData().parts.size() == 1);
    CHECK(fan.GetAirDuctData().parts[0].id == int(AIR_FUN::AIR_FUN_FILTER));

    // Preparing fixed fan controls keeps the canonical airflow menus and parts intact; the fixed
    // fans themselves are composed by the fan panel from the manifest's fan flags.
    fan.PrepareFanControls();
    CHECK(fan.GetAirDuctData().modes.size() == 1);
    CHECK(fan.GetAirDuctData().curren_mode == AIR_DUCT_COOLING_FILT);
    CHECK(fan.GetAirDuctData().parts.size() == 1);
    CHECK(fan.ManifestAuxFan());
    CHECK(fan.ManifestChamberFan());
}

TEST_CASE("Preparing fan controls keeps canonical airflow modes and commands usable", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    DevFan&        fan    = *object.GetFan();
    rig.manifest(R"({"flags":{"support_airflow_control":true,"support_aux_fan":true,"support_chamber_fan":true}})");
    rig.report_fields(0, json::parse(R"({"device":{"airflow":{
        "mode":"cooling","cooling_filter_enabled":false,
        "modes":[
            {"mode":"cooling","manual_parts":["part-0"],"off_parts":[]},
            {"mode":"heating","manual_parts":[],"off_parts":["part-0"]}
        ],
        "parts":[{"id":"part-0","kind":"fan","function":"filter","state_percent":40,
                  "min_percent":0,"max_percent":100}]
    }}})"));
    const AirDuctData before = fan.GetAirDuctData();

    fan.PrepareFanControls();
    const AirDuctData after = fan.GetAirDuctData();
    CHECK(after.modes == before.modes);
    CHECK(after.parts == before.parts);
    CHECK(after.curren_mode == AIR_DUCT_COOLING_FILT);
    CHECK(after.m_sub_mode == before.m_sub_mode);
    CHECK(after.modes.size() == 2);
    CHECK(fan.command_control_air_duct(AIR_DUCT::AIR_DUCT_HEATING_INTERNAL_FILT, -1, [](const json&) {}) == 0);
    CHECK(rig.agent->published_message.at("print").at("mode") == "heating");
}

TEST_CASE("A replacement status without airflow clears stale airflow state", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan&   fan = *rig.object->GetFan();
    rig.manifest(R"({"flags":{"support_airflow_control":true}})");
    rig.report_fields(0, json::parse(R"({"device":{"airflow":{
        "mode":"cooling","cooling_filter_enabled":true,
        "modes":[{"mode":"cooling","manual_parts":[],"off_parts":[]}],
        "parts":[{"id":"part-0","kind":"fan","function":"filter"}]
    }}})"));
    REQUIRE(fan.GetAirDuctData().modes.size() == 1);
    REQUIRE(fan.GetAirDuctData().parts.size() == 1);
    REQUIRE(fan.GetAirDuctData().curren_mode == AIR_DUCT_COOLING_FILT);
    REQUIRE(fan.GetAirDuctData().m_sub_mode == 1);

    // A full snapshot that omits device.airflow clears the previous modes, parts and mode state.
    rig.report(0, R"("gcode_state":"IDLE")");
    CHECK(fan.GetAirDuctData().modes.empty());
    CHECK(fan.GetAirDuctData().parts.empty());
    CHECK(fan.GetAirDuctData().curren_mode == AIR_DUCT_NONE);
    CHECK(fan.GetAirDuctData().m_sub_mode == -1);

    // A full snapshot with airflow but without modes/parts clears those fields too.
    rig.report_fields(0, json::parse(R"({"device":{"airflow":{
        "mode":"heating",
        "modes":[{"mode":"heating","manual_parts":[],"off_parts":[]}],
        "parts":[{"id":"part-0","kind":"fan","function":"filter"}]
    }}})"));
    REQUIRE(fan.GetAirDuctData().modes.size() == 1);
    REQUIRE(fan.GetAirDuctData().parts.size() == 1);
    rig.report_fields(0, json::parse(R"({"device":{"airflow":{"mode":"heating"}}})"));
    CHECK(fan.GetAirDuctData().modes.empty());
    CHECK(fan.GetAirDuctData().parts.empty());
    CHECK(fan.GetAirDuctData().curren_mode == AIR_DUCT_HEATING_INTERNAL_FILT);
    CHECK(fan.GetAirDuctData().m_sub_mode == -1);
}

TEST_CASE("Air duct data equality tracks fixed fan speed changes", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan&   fan = *rig.object->GetFan();
    rig.manifest(R"({"flags":{"support_airflow_control":true}})");
    rig.report_fields(0, json::parse(R"({"fan_gear":0,"device":{"airflow":{
        "mode":"heating","modes":[{"mode":"heating","manual_parts":[],"off_parts":[]}]
    }}})"));
    const AirDuctData before = fan.GetAirDuctData();
    // A diff changes only the fixed fan speeds (packed fan_gear); AirDuctData must report a change
    // so the fan panel refreshes its fixed controls beside the mode buttons.
    rig.report_fields(1, json::parse(R"({"fan_gear":1056816})"));
    const AirDuctData after = fan.GetAirDuctData();
    CHECK(before != after);
    CHECK(after.modes == before.modes);
}

TEST_CASE("The fan panel of a printer with airflow modes also offers the fans of its manifest", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan&   fan = *rig.object->GetFan();
    const auto states = [&fan] {
        std::vector<std::pair<int, int>> out;
        for (const auto& part : fan.GetFanPanelData().parts)
            out.emplace_back(part.id, part.state);
        return out;
    };
    const int part_fan = AIR_FUN::FAN_COOLING_0_AIRDOOR, aux_fan = AIR_FUN::FAN_REMOTE_COOLING_0_IDX, inner = AIR_FUN::FAN_INNNER_LOOP_FAN_0_IDX;
    using States = std::vector<std::pair<int, int>>;

    rig.manifest(R"({"flags":{"support_airflow_control":true,"support_aux_fan":true}})");
    fan.PrepareFanControls();
    CHECK(states() == States{{part_fan, 0}, {aux_fan, 0}});

    // Modes that arrive while the panel is open, with no part of their own: each fan stays listed once.
    rig.report(0, R"("fan_gear":13311,"device":{"airflow":{"mode":"cooling","modes":[{"mode":"cooling"},{"mode":"heating"}]}})");
    CHECK(states() == States{{part_fan, 100}, {aux_fan, 20}});

    const std::string airflow = R"("device":{"airflow":{"mode":"cooling",
        "parts":[{"id":"inner","kind":"fan","function":"recirculation","state_percent":50}],
        "modes":[{"mode":"cooling","manual_parts":["inner"]},{"mode":"heating","off_parts":["inner"]}]}})";
    rig.report(0, R"("fan_gear":13311,)" + airflow);
    fan.PrepareFanControls();
    CHECK(states() == States{{part_fan, 100}, {aux_fan, 20}, {inner, 50}});
    // The user sets them in every mode; the reported part keeps what each mode says about it.
    const AirDuctData panel = fan.GetFanPanelData();
    REQUIRE(panel.modes.size() == 2);
    CHECK(panel.modes.at(AIR_DUCT_COOLING_FILT).ctrl == std::vector<int>{inner, part_fan, aux_fan});
    CHECK(panel.modes.at(AIR_DUCT_HEATING_INTERNAL_FILT).ctrl == std::vector<int>{part_fan, aux_fan});
    CHECK(panel.modes.at(AIR_DUCT_HEATING_INTERNAL_FILT).off == std::vector<int>{inner});

    // The next report, which the open panel is refreshed from.
    rig.report(0, R"("fan_gear":0,)" + airflow);
    CHECK(states() == States{{part_fan, 0}, {aux_fan, 0}, {inner, 50}});
}

TEST_CASE("An OPCP printer's air purification may be skipped while it reports stage 66", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"FINISH","stg":[66],"stg_cur":66)");
    CHECK(object.get_curr_stage() == "Purifying the chamber air");
    REQUIRE(object.can_skip_air_purification());
    REQUIRE(object.command_purification_disable() == 0);
    CHECK(rig.agent->published_message.at("print").at("command") == "close_air_filt");

    rig.report(1, R"("stg":[],"stg_cur":255)");
    CHECK_FALSE(object.can_skip_air_purification());
}

TEST_CASE("An OPCP printer's print snapshot switch follows ipcam.cap_pic", "[DeviceManager][OPCP]")
{
    StatusRig        rig;
    PrintOptionData* snapshot = rig.object->GetPrintOptions()->GetDetectionOption(PrintOptionEnum::Snapshot_Detection);
    REQUIRE(snapshot != nullptr);

    rig.report(0, R"("ipcam":{"cap_pic":"enable"})");
    CHECK(snapshot->is_support_detect);
    CHECK(snapshot->current_detect_value == 2);

    rig.report(1, R"("ipcam":{"cap_pic":"disable"})");
    CHECK(snapshot->is_support_detect);
    CHECK(snapshot->current_detect_value == 1);

    // Turning it on keeps it on through the hold, which drops the printer's confirming diff: the printer
    // reports cap_pic once, when it changes.
    rig.object->GetPrintOptions()->command_snapshot_control(true);
    CHECK(snapshot->current_detect_value == 2);
    rig.report(1, R"("ipcam":{"cap_pic":"enable"})");
    CHECK(snapshot->current_detect_value == 2);
    rig.object->GetPrintOptions()->command_snapshot_control(false);
    CHECK(snapshot->current_detect_value == 1);

    // A full snapshot without the field takes the switch away.
    snapshot->detect_hold_start = 0;
    rig.report(0, R"("ipcam":{"timelapse":"enable"})");
    CHECK_FALSE(snapshot->is_support_detect);
}

TEST_CASE("An OPCP printer's storage medium and removable state come from device.storage", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    // Internal storage: an absent or read-only removable slot does not make the gcodes root unusable.
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"internal","removable_state":"absent"}})");
    CHECK(rig.object->GetStorage()->get_print_medium() == "internal");
    CHECK(rig.object->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL);

    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"internal","removable_state":"read_only"}})");
    CHECK(rig.object->GetStorage()->get_print_medium() == "internal");
    CHECK(rig.object->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL);

    // removable_state refines removable media only, while sdcard stays the authority for usability.
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"read_only"}})");
    CHECK(rig.object->GetStorage()->get_print_medium() == "removable");
    CHECK(rig.object->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_READONLY);

    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable","removable_state":"ready"}})");
    CHECK(rig.object->GetStorage()->get_print_medium() == "removable");
    CHECK(rig.object->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL);

    rig.report(0, R"("sdcard":true,"device":{"storage":{"removable_state":"error"}})");
    CHECK(rig.object->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_ABNORMAL);

    rig.report(0, R"("sdcard":true,"device":{"storage":{"removable_state":"absent"}})");
    CHECK(rig.object->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL);

    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"cloud"}})");
    CHECK(rig.object->GetStorage()->get_print_medium().empty());

    // A diff without device.storage keeps the print medium; a full snapshot without it clears it.
    rig.report(0, R"("sdcard":true,"device":{"storage":{"print_medium":"removable"}})");
    rig.report(1, R"("print_percent":5)");
    CHECK(rig.object->GetStorage()->get_print_medium() == "removable");
    rig.report(0, R"("sdcard":true)");
    CHECK(rig.object->GetStorage()->get_print_medium().empty());
}

TEST_CASE("An OPCP printer's internal-storage print capability comes from its manifest", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    CHECK_FALSE(object.is_support_internal_storage_print);
    CHECK_FALSE(object.can_print_to_internal_storage());

    // The canonical manifest capability alone does not enable printing: an agent without the
    // explicit provider opt-in keeps refusing it, and the Bambu preference key does not opt an
    // unrelated agent in.
    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    CHECK(object.is_support_internal_storage_print);
    CHECK_FALSE(object.can_print_to_internal_storage());
    rig.app_config.config.set("disable_emmc_print", "0");
    CHECK_FALSE(object.can_print_to_internal_storage());
    rig.app_config.config.set("disable_emmc_print", "false");
    CHECK_FALSE(object.can_print_to_internal_storage());

    // A later manifest that leaves the flag out, or sends it as null, takes it away.
    rig.manifest(R"({"flags":{"support_internal_storage_print":false}})");
    CHECK_FALSE(object.is_support_internal_storage_print);
    CHECK_FALSE(object.can_print_to_internal_storage());
    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    REQUIRE(object.is_support_internal_storage_print);
    rig.manifest(R"({"flags":{}})");
    CHECK_FALSE(object.is_support_internal_storage_print);

    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    REQUIRE(object.is_support_internal_storage_print);
    rig.manifest(R"({"flags":{"support_internal_storage_print":null}})");
    CHECK_FALSE(object.is_support_internal_storage_print);

    // A failed manifest changes nothing.
    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    REQUIRE(object.is_support_internal_storage_print);
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"20005","result":-1,"reason":"not ready"}})") == 0);
    CHECK(object.is_support_internal_storage_print);
}

TEST_CASE("Internal-storage printing requires the owning agent's opt-in and the manifest capability",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    std::string    seen_dev_id;
    const AppConfig* seen_config = nullptr;
    rig.agent->internal_storage_print_policy = [&](const std::string& dev_id, const AppConfig* config) {
        seen_dev_id = dev_id;
        seen_config = config;
        return config == &rig.app_config.config;
    };

    CHECK_FALSE(object.can_print_to_internal_storage());
    rig.manifest(R"({"flags":{"support_internal_storage_print":true}})");
    CHECK(object.can_print_to_internal_storage());
    CHECK(seen_dev_id == object.get_dev_id());
    CHECK(seen_config == &rig.app_config.config);

    const PrintTargetSnapshot target = object.make_print_target();
    CHECK(target.owner == rig.agent);
    CHECK(target.owner_agent_id == ORCA_PRINTER_AGENT_ID);
    CHECK(target.context.dev_id == object.get_dev_id());
    CHECK(target.internal_print_enabled);

    // The manifest capability gates the agent's opt-in; an opt-in cannot enable a printer whose
    // manifest does not advertise internal-storage printing.
    rig.manifest(R"({"flags":{"support_internal_storage_print":false}})");
    CHECK_FALSE(object.is_support_internal_storage_print);
    CHECK_FALSE(object.can_print_to_internal_storage());
    CHECK_FALSE(object.make_print_target().internal_print_enabled);
}

TEST_CASE("An OPCP printer's timelapse storage room comes from device.cam", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    rig.report(0, R"("device":{"cam":{"tl_free_kb":2097152,"tl_total_kb":7340032}})");
    CHECK(rig.object->timelapse_free_kb == std::uint64_t(2097152));
    CHECK(rig.object->timelapse_total_kb == std::uint64_t(7340032));

    // A diff of the free room alone, as a printer sends after a deletion, updates it and keeps the total;
    // a diff without device.cam keeps both.
    rig.report(1, R"("device":{"cam":{"tl_free_kb":2097183}})");
    CHECK(rig.object->timelapse_free_kb == std::uint64_t(2097183));
    CHECK(rig.object->timelapse_total_kb == std::uint64_t(7340032));
    rig.report(1, R"("wifi_signal":"-50dBm")");
    CHECK(rig.object->timelapse_free_kb == std::uint64_t(2097183));
    CHECK(rig.object->timelapse_total_kb == std::uint64_t(7340032));

    // A full snapshot without it takes the room away.
    rig.report(0, R"("gcode_state":"IDLE")");
    CHECK_FALSE(rig.object->timelapse_free_kb.has_value());
    CHECK_FALSE(rig.object->timelapse_total_kb.has_value());
}

TEST_CASE("An OPCP timelapse storage check and deletion are answered by their sequence ids", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    auto reply = [&](const std::string& command, const std::string& sequence_id, const std::string& fields) {
        REQUIRE(object.parse_json("lan", R"({"camera":{"command":")" + command + R"(","sequence_id":")" + sequence_id + R"(",)" +
                                               fields + "}}") == 0);
    };

    // An OPCP printer has one timelapse storage, so the check names none.
    REQUIRE(object.command_ipcam_check_timelapse_storage("", 250) == 0);
    const json check = rig.agent->published_message.at("camera");
    CHECK(check.at("command") == "ipcam_get_media_info");
    CHECK(check.at("sub_command") == "is_timelapse_storage_enough");
    CHECK(check.at("total_layer") == 250);
    CHECK_FALSE(check.contains("storage"));

    // Another request's reply does not answer it, even when it carries the legacy sub_command.
    reply("ipcam_get_media_info", "7", R"("result":0,"is_enough":true,"file_count":0)");
    CHECK_FALSE(object.timelapse_storage_check_done);
    reply("ipcam_get_media_info", "7",
          R"("sub_command":"is_timelapse_storage_enough","result":0,"is_enough":true,"file_count":0)");
    CHECK_FALSE(object.timelapse_storage_check_done);
    reply("ipcam_get_media_info", "7junk",
          R"("sub_command":"is_timelapse_storage_enough","result":0,"is_enough":true,"file_count":0)");
    CHECK_FALSE(object.timelapse_storage_check_done);

    reply("ipcam_get_media_info", check.at("sequence_id").get<std::string>(), R"("result":0,"is_enough":false,"file_count":6)");
    CHECK(object.timelapse_storage_check_done);
    CHECK(object.timelapse_storage_check_result == 0);
    CHECK_FALSE(object.timelapse_storage_is_enough);
    CHECK(object.timelapse_storage_file_count == 6);

    // A reply while the deletion still runs ends the wait for it.
    REQUIRE(object.command_ipcam_delete_oldest_timelapse("", 250) == 0);
    const json deletion = rig.agent->published_message.at("camera");
    CHECK(deletion.at("command") == "ipcam_delete_oldest_timelapse");
    CHECK(deletion.at("total_layer") == 250);
    CHECK_FALSE(deletion.contains("storage"));
    CHECK_FALSE(object.timelapse_delete_done);
    reply("ipcam_delete_oldest_timelapse", deletion.at("sequence_id").get<std::string>(), R"("result":0,"reason":"deleting")");
    CHECK(object.timelapse_delete_done);

    // A failed check is no answer: the print goes ahead.
    object.timelapse_storage_check_done = false;
    REQUIRE(object.command_ipcam_check_timelapse_storage("", 0) == 0);
    reply("ipcam_get_media_info", rig.agent->published_message.at("camera").at("sequence_id").get<std::string>(),
          R"("result":-1,"reason":"storage is not readable")");
    CHECK(object.timelapse_storage_check_done);
    CHECK(object.timelapse_storage_check_result == -1);

    // A Bambu printer's check still names its storage.
    CHECK(Slic3r::OPCP::camera::timelapse_storage_check(5, "internal", 10).at("camera").at("storage") == "internal");
    CHECK(Slic3r::OPCP::camera::delete_oldest_timelapse(5, "external", 10).at("camera").at("storage") == "external");
}

TEST_CASE("An OPCP printer's home_state is read from its reports", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    CHECK_FALSE(rig.object->m_home_state.has_value());
    rig.report(0, R"("home_state":"homing","homed_axes":"")");
    CHECK(rig.object->m_home_state == "homing");
    rig.report(1, R"("home_state":"failed")");
    CHECK(rig.object->m_home_state == "failed");
}

TEST_CASE("A printer's cancel code is no fault", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    object.print_error = 0x0300400C;
    CHECK_FALSE(object.print_error_is_fault());
    object.print_error = 0x03004011;
    CHECK(object.print_error_is_fault());
    object.print_error = 0;
    CHECK_FALSE(object.print_error_is_fault());
}

TEST_CASE("An OPCP load and unload name the slot by its pair and the tool", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    json tools = opcp_tools(2);
    tools["info"][1]["snow"] = 4; // tool 1 holds unit 0, slot 4
    rig.topology(opcp_topology({{0, 6, {"T1"}}}, 2));
    rig.report(0, device_fields(tools) + "," + slot_group({{0, 6}}));

    const auto published = [&rig] {
        json print = rig.agent->published_message.at("print");
        print.erase("sequence_id");
        return print;
    };

    REQUIRE(object.command_ams_change_filament(true, "0", "5", 210, 220) == 0);
    CHECK(published() == json::parse(R"({"command":"ams_change_filament","ams_id":0,"slot_id":5,"extruder_id":1,"curr_temp":210,"tar_temp":220})"));

    // The Device tab's Unload names the unit; the tool that holds one of its lanes unloads.
    REQUIRE(object.command_ams_change_filament(false, "0", "255", 210, 210) == 0);
    CHECK(published() == json::parse(R"({"command":"ams_change_filament","ams_id":0,"slot_id":255,"extruder_id":1,"curr_temp":210,"tar_temp":210})"));

    // Tool 1's spool holder.
    REQUIRE(object.command_ams_change_filament(true, "254", "0", -1, 220) == 0);
    CHECK(published() == json::parse(R"({"command":"ams_change_filament","ams_id":254,"slot_id":0,"extruder_id":1,"curr_temp":-1,"tar_temp":220})"));
}

TEST_CASE("An OPCP unload goes to the tool that holds the selected lane", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    json topology = opcp_topology({{2, 4, {"T1", "T3"}}}, 4);
    topology["material_units"][0]["lane_feeds"] = json::array({"T1", "T1", "T3", "T3"});
    json tools = opcp_tools(4);
    tools["info"][1]["snow"] = (2 << 8) | 0; // tool 1 holds lane 0
    tools["info"][3]["snow"] = (2 << 8) | 2; // tool 3 holds lane 2
    rig.topology(topology);
    rig.report(0, device_fields(tools) + "," + slot_group({{2, 4}}));

    const auto unloads = [&](const std::string& slot) {
        REQUIRE(object.command_ams_change_filament(false, "2", slot, 210, 210) == 0);
        const json& print = rig.agent->published_message.at("print");
        CHECK(print.at("slot_id") == 255);
        return print.at("extruder_id").get<int>();
    };
    CHECK(unloads("2") == 3);
    CHECK(unloads("0") == 1);
    // Without a lane, a tool that holds any lane of the unit.
    CHECK(unloads("255") == 1);

    // The wire unloads a tool, not a lane: a lane no tool holds has nothing to unload, and nothing is
    // sent, even though its lane feeds a tool.
    CHECK(object.opcp_unload_tool(2, 3) == -1);
    CHECK(object.opcp_unload_tool(2, 1) == -1);
    rig.agent->sent.clear();
    CHECK(object.command_ams_change_filament(false, "2", "3", 210, 210) == -1);
    CHECK(rig.agent->sent.empty());
}

namespace {
// A report's vir_slot with a PLA spool holder for each of the given ids.
std::string vir_slots(const std::vector<int>& ids)
{
    json slots = json::array();
    for (const int id : ids) {
        json tray  = opcp_tray(0);
        tray["id"] = std::to_string(id);
        slots.push_back(tray);
    }
    return R"("vir_slot":)" + slots.dump();
}

std::vector<std::string> spool_holder_ids(const MachineObject& object, bool with_placeholders = false)
{
    std::vector<std::string> ids;
    for (const DevAmsTray& tray : object.vt_slot)
        if (with_placeholders || !tray.is_slot_placeholder)
            ids.push_back(tray.id);
    return ids;
}
} // namespace

TEST_CASE("A spool holder an OPCP report leaves out is gone while sparse reported holders keep placeholders",
          "[DeviceManager][OPCP]")
{
    SECTION("OPCP")
    {
        StatusRig rig;
        rig.report(0, vir_slots({255, 254, 253, 252}));
        CHECK(spool_holder_ids(*rig.object) == std::vector<std::string>{"255", "254", "253", "252"});

        // The tool count drops to two.
        rig.report(1, vir_slots({254, 255}));
        CHECK(spool_holder_ids(*rig.object, true) == std::vector<std::string>{"255", "254"});

        // A printer with more than 15 tools reports tool 0's spool holder alone.
        rig.report(1, vir_slots({255}));
        CHECK(spool_holder_ids(*rig.object, true) == std::vector<std::string>{"255"});

        // A holder missing between two reported ones keeps its place as a placeholder only.
        rig.report(1, vir_slots({255, 253}));
        CHECK(spool_holder_ids(*rig.object, true) == std::vector<std::string>{"255", "254", "253"});
        CHECK(spool_holder_ids(*rig.object) == std::vector<std::string>{"255", "253"});

        // A holder reported with only its id is an unknown reported slot, not a placeholder hole.
        rig.report(1, R"("vir_slot":[{"id":"255"}])");
        REQUIRE(rig.object->vt_slot.size() == 1);
        CHECK_FALSE(rig.object->vt_slot[0].is_slot_placeholder);
        CHECK_FALSE(rig.object->vt_slot[0].is_empty);
    }
}

TEST_CASE("A lane that reaches no reported tool is neither loaded nor synced", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    // A printer with 17 tools reports tool 0 alone; unit 0's lane 1 reaches tool 16 only, which takes
    // no load, unit 1 names no tool at all, and unit 2, behind a switch, reaches tools 16 and 0.
    json topology = opcp_topology({{0, 2, {"T0", "T16"}}, {1, 2, {}}, {2, 2, {"T16", "T0"}}}, 17);
    topology["material_units"][0]["lane_feeds"] = json::array({"T0", "T16"});
    json tools = opcp_tools(1);
    tools["info"][0]["info"] = 8 | 2; // tool 0 holds filament
    rig.topology(topology);
    rig.report(0, device_fields(tools) + "," + slot_group({{0, 2}, {1, 2}, {2, 2}}));

    CHECK(object.opcp_load_tool(0, 0) == 0);
    CHECK(object.opcp_load_tool(0, 1) == -1);
    CHECK(object.opcp_load_tool(1, 0) == -1);

    // Sync filaments files each lane under a tool the printer reports, or leaves it out (OPCP 04,
    // More than 15 tools).
    CHECK(object.opcp_sync_tool(0, 0) == std::optional<int>(0));
    CHECK_FALSE(object.opcp_sync_tool(0, 1).has_value());
    CHECK_FALSE(object.opcp_sync_tool(1, 0).has_value());
    CHECK(object.opcp_sync_tool(2, 1) == std::optional<int>(0));
}

TEST_CASE("The loading tool's star tells a spool-holder load from an unload", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    // Tool 0 is current and empty while tool 1 loads its own spool holder.
    json tools = opcp_tools(2, 0, 1, 254 << 8);
    tools["info"][0]["snow"] = (255 << 8) | 0xFF;
    tools["info"][0]["star"] = (255 << 8) | 0xFF;
    rig.report(0, device_fields(tools));

    const auto loading = object.GetExtderSystem()->GetLoadingExtder();
    REQUIRE(loading.has_value());
    CHECK(object.GetExtderSystem()->IsBusyLoading());
    CHECK(loading->GetExtId() == 1);
    CHECK(object.is_opcp_spool_holder(std::stoi(loading->GetSlotTarget().ams_id)));
    CHECK(loading->GetSlotTarget().slot_id != "255");
}

TEST_CASE("A file in the printer's storage is not printed while a job is loaded", "[DeviceManager][OPCP]")
{
    const std::string state = GENERATE(as<std::string>{}, "PREPARE", "SLICING", "RUNNING", "PAUSE");
    StatusRig         rig;
    rig.report(0, R"("sdcard":true,"gcode_state":")" + state + R"(")");
    CHECK(GUI::stored_file_print_refusal(rig.object) == GUI::PrintStatusInPrinting);
}

TEST_CASE("A file in the printer's storage prints once no job is loaded, unless a load runs or storage is unusable",
          "[DeviceManager][OPCP]")
{
    const std::string state = GENERATE(as<std::string>{}, "IDLE", "FINISH", "FAILED");
    StatusRig         rig;
    rig.report(0, R"("sdcard":true,"gcode_state":")" + state + R"(")");
    CHECK_FALSE(GUI::stored_file_print_refusal(rig.object).has_value());

    // A load or an unload runs: ams_status main 1, at a step the printer cannot tell.
    rig.report(1, R"("ams_status":265)");
    CHECK(GUI::stored_file_print_refusal(rig.object) == GUI::PrintStatusInPrinting);

    rig.report(0, R"("sdcard":false,"ams_status":0,"gcode_state":")" + state + R"(")");
    CHECK(GUI::stored_file_print_refusal(rig.object) == GUI::PrintStatusNoSdcard);

    // A firmware update in progress or required blocks a stored-file print too.
    rig.report(0, R"("sdcard":true,"gcode_state":"IDLE","upgrade_state":{"status":"IDLE","force_upgrade":true})");
    CHECK(GUI::stored_file_print_refusal(rig.object) == GUI::PrintStatusNeedForceUpgrading);
    rig.report(0, R"("upgrade_state":{"status":"DOWNLOADING","force_upgrade":false})");
    CHECK(GUI::stored_file_print_refusal(rig.object) == GUI::PrintStatusInUpgrading);
}

TEST_CASE("Above 15 tools, only a lane that reaches tool 0 is loaded", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    // 17 tools, reported as tool 0 alone; unit 0's lane 0 reaches tools 0 and 16, lane 1 tool 16 only.
    json topology = opcp_topology({{0, 2, {"T0", "T16"}}}, 17);
    topology["material_units"][0]["lane_feeds"] = json::array({"T0", "T16"});
    rig.topology(topology);
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 2}}));

    CHECK(object.opcp_load_tool(0, 0) == 0);
    REQUIRE(object.command_ams_change_filament(true, "0", "0", 210, 220) == 0);
    CHECK(rig.agent->published_message.at("print").at("extruder_id") == 0);

    CHECK(object.opcp_load_tool(0, 1) == -1);
    rig.agent->published_message = json();
    CHECK(object.command_ams_change_filament(true, "0", "1", 210, 220) != 0);
    CHECK(rig.agent->published_message.is_null());
}

TEST_CASE("An OPCP tool's none value is no loaded spool holder", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    json tools = opcp_tools(2, 1);
    rig.report(0, device_fields(tools) + R"(,"vir_slot":[{"id":"255"},{"id":"254"}])");
    // Tool 1, the current one, holds its own spool holder, ams_id 254.
    REQUIRE(object.get_curr_tray() != nullptr);
    CHECK(object.get_curr_tray()->id == "254");

    // 65535 is none on every tool, though its high byte names tool 0's spool holder.
    tools["info"][1]["snow"] = 65535;
    tools["info"][1]["star"] = 65535;
    rig.report(1, device_fields(tools));
    CHECK(object.get_curr_tray() == nullptr);

    // Any value whose slot is 0xFF is none, such as a Bambu-style 65279 on tool 1.
    tools["info"][1]["snow"] = (254 << 8) | 0xFF;
    tools["info"][1]["star"] = (254 << 8) | 0xFF;
    rig.report(1, device_fields(tools));
    CHECK(object.get_curr_tray() == nullptr);
}

TEST_CASE("An empty tool's 65535 does not hold tool 0's spool holder", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    json tools = opcp_tools(2);
    tools["info"][0]["snow"] = 4; // tool 0 holds unit 0, slot 4
    // Tool 1 holds nothing; the high byte of 65535 names tool 0's spool holder.
    tools["info"][1]["snow"] = 65535;
    tools["info"][1]["star"] = 65535;
    rig.topology(opcp_topology({{0, 6, {"T0"}}}, 2));
    rig.report(0, device_fields(tools) + "," + slot_group({{0, 6}}));

    // No tool holds tool 0's spool holder, tool 1 included, so there is nothing to unload and
    // nothing is sent.
    CHECK(object.opcp_unload_tool(255, 0) == -1);
    rig.agent->sent.clear();
    CHECK(object.command_ams_change_filament(false, "255", "0", 210, 210) == -1);
    CHECK(rig.agent->sent.empty());
}

TEST_CASE("An OPCP printer keeps its access code when a get_access_code reply passes by", "[DeviceManager][OPCP]")
{
    // OPCP has no system.get_access_code, and the app never asks for it: a reply on the report
    // topic answers another client.
    StatusRig rig;
    REQUIRE(rig.object->parse_json("lan", R"({"system":{"command":"get_access_code","sequence_id":"7","access_code":"other-code"}})") == 0);
    CHECK(rig.object->get_access_code() == "access-code");
    // Even beside a status frame the ignored credential is not stored as status state.
    REQUIRE(rig.object->parse_json("lan", R"({"print":{"command":"push_status","msg":0,"gcode_state":"IDLE"},"system":{"command":"get_access_code","sequence_id":"7","access_code":"other-code"}})") == 0);
    CHECK(rig.object->get_access_code() == "access-code");
    CHECK(rig.object->print_json.merged().dump().find("other-code") == std::string::npos);
    CHECK_FALSE((rig.object->print_json.merged().contains("system") &&
                 rig.object->print_json.merged()["system"].is_object() &&
                 rig.object->print_json.merged()["system"].contains("access_code")));
}

TEST_CASE("Envelope t_utc updates timing from the incoming frame, not restored status", "[DeviceManager][integration][phase7]")
{
    const std::string agent_id = GENERATE(std::string(ORCA_PRINTER_AGENT_ID), std::string(BBL_PRINTER_AGENT_ID));
    StatusRig      rig(agent_id.c_str());
    MachineObject& object = *rig.object;
    const uint64_t first_ms = 1700000000000ULL;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"print_percent":10},
        "t_utc":)" + std::to_string(first_ms) + "}") == 0);
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(object.last_utc_time.time_since_epoch()).count() ==
          static_cast<long long>(first_ms));
    CHECK_FALSE(object.print_json.merged().contains("t_utc"));

    // A diff without t_utc uses the incoming frame's time, never the restored timestamp above.
    const auto before = std::chrono::system_clock::now();
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","msg":1,"print_percent":20}})") == 0);
    CHECK(object.last_utc_time >= before);
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(object.last_utc_time.time_since_epoch()).count() !=
          static_cast<long long>(first_ms));

    const uint64_t second_ms = 1800000000000ULL;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","msg":1,"print_percent":30},
        "t_utc":)" + std::to_string(second_ms) + "}") == 0);
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(object.last_utc_time.time_since_epoch()).count() ==
          static_cast<long long>(second_ms));
}

TEST_CASE("Envelope t_utc timing dedupes, resets on incoming gaps and rejects oversized stamps",
          "[DeviceManager][integration][phase7]")
{
    const std::string agent_id = GENERATE(std::string(ORCA_PRINTER_AGENT_ID), std::string(BBL_PRINTER_AGENT_ID));
    StatusRig          rig(agent_id.c_str());
    MachineObject&     object = *rig.object;
    const auto report_at = [&object](uint64_t stamp) {
        return object.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"print_percent":10},
            "t_utc":)" + std::to_string(stamp) + "}") == 0;
    };
    const uint64_t base = 1700000000000ULL;
    REQUIRE(report_at(base));
    REQUIRE(object.get_message_delay().size() == 1);
    REQUIRE(report_at(base));
    CHECK(object.get_message_delay().size() == 1); // duplicate timestamp not appended

    REQUIRE(report_at(base + 1000));
    REQUIRE(object.get_message_delay().size() == 2);
    const uint64_t gap = base + 1800000; // MINUTE_30 after the first sample
    REQUIRE(report_at(gap));
    REQUIRE(object.get_message_delay().size() == 1);
    CHECK(std::get<1>(object.get_message_delay().front()) == gap);

    const auto before = std::chrono::system_clock::now();
    REQUIRE(report_at(std::numeric_limits<uint64_t>::max()));
    CHECK(object.get_message_delay().size() == 1); // oversized stamp rejected, not appended
    CHECK(object.last_utc_time >= before);         // falls back to the incoming frame time
}

TEST_CASE("A full status snapshot advances the push counter once for both contracts",
          "[DeviceManager][integration][phase7]")
{
    const std::string agent_id = GENERATE(std::string(ORCA_PRINTER_AGENT_ID), std::string(BBL_PRINTER_AGENT_ID));
    StatusRig          rig(agent_id.c_str());
    MachineObject&     object = *rig.object;
    const int before = object.m_push_count;
    rig.report(0, R"("gcode_state":"IDLE")");
    CHECK(object.m_push_count == before + 1);
    rig.report(1, R"("print_percent":5)");
    CHECK(object.m_push_count == before + 2);
}

namespace {
// An extrusion_cali_get reply to `sequence_id` for `diameter`, carrying `tail`.
void pa_table_reply(MachineObject& object, const std::string& sequence_id, const std::string& diameter, const std::string& tail)
{
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + sequence_id +
                                           R"(","nozzle_diameter":")" + diameter + R"(",)" + tail + "}}") == 0);
}
} // namespace

TEST_CASE("An OPCP calibration history reply is taken only when its result is not a failure", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    object.cali_version   = 3;
    auto history_read     = [&](const std::string& outcome) {
        REQUIRE(object.command_get_opcp_pa_table() == 0);
        // The history's read is the whole table's, whichever diameter it shows.
        CHECK_FALSE(rig.agent->published_message["print"].contains("nozzle_diameter"));
        pa_table_reply(object, rig.agent->published_message["print"]["sequence_id"], "0.4", outcome + R"(,"filaments":[])");
    };

    history_read(R"("result":-19,"reason":"invalid nozzle_diameter")");
    CHECK_FALSE(object.has_get_pa_calib_tab);
    CHECK(object.last_cali_version == -1);

    history_read(R"("result":0)");
    CHECK(object.has_get_pa_calib_tab);
    CHECK(object.last_cali_version == 3);
}

TEST_CASE("An OPCP pressure-advance table is read whole, each entry keeping its own nozzle diameter", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // Two tools with 0.4 and 0.6 mm nozzles.
    rig.report(0, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.6}})));
    object.cali_version = 3;
    rig.agent->sent.clear();
    REQUIRE(object.command_get_opcp_pa_table() == 0);

    // One request for every filament of every diameter.
    REQUIRE(rig.agent->sent.size() == 1);
    const json request = json::parse(rig.agent->sent[0].second).at("print");
    CHECK(request.at("command") == "extrusion_cali_get");
    CHECK(request.at("filament_id") == "");
    CHECK_FALSE(request.contains("nozzle_diameter"));
    CHECK_FALSE(request.contains("extruder_id"));
    CHECK_FALSE(request.contains("nozzle_id"));
    const std::string sequence_id = request.at("sequence_id");

    // A reply to a request of no read in progress changes nothing.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":"7","result":0,"filaments":[{"filament_id":"OFDSrzZ8","name":"stale","cali_idx":9,"nozzle_diameter":"0.4","k_value":"0.05","n_coef":"0"}]}})") == 0);
    CHECK(object.pa_calib_tab.empty());

    // The reply names no diameter of its own: each entry names its own, an old 0.8 mm one too.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + sequence_id +
                                           R"(","result":0,"filaments":[)"
                                           R"({"filament_id":"OFDSrzZ8","name":"PLA 0.4","cali_idx":3,"nozzle_diameter":"0.4","k_value":"0.040","n_coef":"0.000"},)"
                                           R"({"filament_id":"OFDSrzZ8","name":"PLA 0.6","cali_idx":4,"nozzle_diameter":"0.6","k_value":0.03,"n_coef":0},)"
                                           R"({"filament_id":"OFDSrzZ8","name":"PLA 0.8","cali_idx":5,"nozzle_diameter":"0.8","k_value":0.02,"n_coef":0}]}})") == 0);
    CHECK(object.has_get_pa_calib_tab);
    CHECK(object.last_cali_version == 3);
    REQUIRE(object.pa_calib_tab.size() == 3);
    CHECK(object.pa_calib_tab[0].name == "PLA 0.4");
    CHECK_THAT(object.pa_calib_tab[0].nozzle_diameter, Catch::Matchers::WithinAbs(0.4, 1e-6));
    CHECK_THAT(object.pa_calib_tab[1].nozzle_diameter, Catch::Matchers::WithinAbs(0.6, 1e-6));
    CHECK_THAT(object.pa_calib_tab[1].k_value, Catch::Matchers::WithinAbs(0.03, 1e-6));
    CHECK_THAT(object.pa_calib_tab[2].nozzle_diameter, Catch::Matchers::WithinAbs(0.8, 1e-6));

    // Tool 1 swapped to the 0.8 mm nozzle: the table already holds its entries, and nothing is read.
    rig.agent->sent.clear();
    rig.report(1, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.8}})));
    REQUIRE(object.command_get_new_opcp_pa_diameters() == 0);
    CHECK(rig.agent->sent.empty());

    // The next read replaces the whole table, and each entry keeps its slot pair.
    object.cali_version = 4;
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string next = json::parse(rig.agent->sent.back().second).at("print").at("sequence_id");
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + next +
                                           R"(","result":0,"filaments":[{"filament_id":"OFDSrzZ8","name":"PLA 0.8 new","cali_idx":6,"nozzle_diameter":"0.8","ams_id":1,"slot_id":2,"k_value":0.021,"n_coef":0}]}})") == 0);
    REQUIRE(object.pa_calib_tab.size() == 1);
    CHECK(object.pa_calib_tab[0].name == "PLA 0.8 new");
    CHECK(object.pa_calib_tab[0].ams_id == 1);
    CHECK(object.pa_calib_tab[0].slot_id == 2);
    CHECK(object.pa_calib_tab[0].tray_id == opcp_slot_key(1, 2));
    CHECK(object.last_cali_version == 4);
}

TEST_CASE("An OPCP pressure-advance table too large for one reply is read once per nozzle diameter", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // Two tools with 0.4 mm nozzles and a 0.6 mm spare.
    rig.report(0, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.4}, {5, 0.6}})));
    object.cali_version = 3;
    rig.agent->sent.clear();
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string whole = json::parse(rig.agent->sent.at(0).second).at("print").at("sequence_id");

    // Nothing is read by diameter while the whole read stands.
    REQUIRE(object.command_get_new_opcp_pa_diameters() == 0);
    CHECK(rig.agent->sent.size() == 1);

    // The whole table does not fit a reply: one request for each distinct diameter follows.
    rig.agent->sent.clear();
    object.last_command_refusal.clear();
    pa_table_reply(object, whole, "", R"("result":-1,"reason":"the table is too large for one reply")");
    CHECK_FALSE(object.has_get_pa_calib_tab);
    CHECK(object.last_command_refusal.empty());
    REQUIRE(rig.agent->sent.size() == 2);
    std::vector<std::string> sequence_ids;
    std::vector<std::string> diameters;
    for (const auto& [qos, message] : rig.agent->sent) {
        const json print = json::parse(message).at("print");
        CHECK(print.at("command") == "extrusion_cali_get");
        CHECK(print.at("filament_id") == "");
        sequence_ids.push_back(print.at("sequence_id"));
        diameters.push_back(print.at("nozzle_diameter"));
    }
    CHECK(diameters == std::vector<std::string>{"0.4", "0.6"});

    pa_table_reply(object, sequence_ids[0], "0.4", R"("result":0,"filaments":[{"filament_id":"OFDSrzZ8","name":"PLA 0.4","cali_idx":3,"nozzle_diameter":"0.4","k_value":"0.040","n_coef":"0.000"}])");
    // The table is not complete until every diameter's reply is in.
    CHECK(object.pa_calib_tab.size() == 1);
    CHECK_FALSE(object.has_get_pa_calib_tab);
    pa_table_reply(object, sequence_ids[1], "0.6", R"("result":0,"filaments":[{"filament_id":"OFDSrzZ8","name":"PLA 0.6","cali_idx":4,"k_value":0.03,"n_coef":0}])");
    CHECK(object.has_get_pa_calib_tab);
    REQUIRE(object.pa_calib_tab.size() == 2);
    // An entry that names no diameter takes the reply's.
    CHECK_THAT(object.pa_calib_tab[1].nozzle_diameter, Catch::Matchers::WithinAbs(0.6, 1e-6));

    // A 0.8 mm nozzle fitted later is read too, once.
    rig.agent->sent.clear();
    rig.report(1, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.8}, {5, 0.6}})));
    REQUIRE(object.command_get_new_opcp_pa_diameters() == 0);
    REQUIRE(rig.agent->sent.size() == 1);
    const json added = json::parse(rig.agent->sent[0].second).at("print");
    CHECK(added.at("nozzle_diameter") == "0.8");
    REQUIRE(object.command_get_new_opcp_pa_diameters() == 0);
    CHECK(rig.agent->sent.size() == 1);
    pa_table_reply(object, added.at("sequence_id"), "0.8", R"("result":0,"filaments":[{"filament_id":"OFDSrzZ8","name":"PLA 0.8","cali_idx":5,"nozzle_diameter":"0.8","k_value":0.02,"n_coef":0}])");
    CHECK(object.pa_calib_tab.size() == 3);
    CHECK(object.has_get_pa_calib_tab);

    // A printer without device.nozzle is read by tool 0's diameter in the fallback.
    StatusRig bare;
    REQUIRE(bare.object->command_get_opcp_pa_table() == 0);
    const std::string bare_whole = json::parse(bare.agent->sent.back().second).at("print").at("sequence_id");
    bare.agent->sent.clear();
    pa_table_reply(*bare.object, bare_whole, "", R"("result":-1,"reason":"too large")");
    CHECK(bare.agent->sent.size() == 1);
}

TEST_CASE("An empty pressure-advance table answered as a failure is read as empty", "[DeviceManager][OPCP]")
{
    {
        StatusRig      rig;
        MachineObject& object = *rig.object;
        rig.report(0, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.4}, {5, 0.6}})));
        object.cali_version = 3;
        rig.agent->sent.clear();
        REQUIRE(object.command_get_opcp_pa_table() == 0);
        const std::string whole = json::parse(rig.agent->sent.at(0).second).at("print").at("sequence_id");
        rig.agent->sent.clear();
        object.last_command_refusal.clear();
        REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + whole +
                                               R"(","result":-1,"reason":"Cann't find","filaments":[]}})") == 0);
        CHECK(object.last_command_refusal.empty());
        CHECK(object.has_get_pa_calib_tab);
        CHECK(object.last_cali_version == 3);
        CHECK(object.pa_calib_tab.empty());
        CHECK(rig.agent->sent.empty());
    }
    {
        StatusRig      rig;
        MachineObject& object = *rig.object;
        rig.report(0, device_fields(opcp_tools(2), opcp_nozzles({{0, 0.4}, {1, 0.4}, {5, 0.6}})));
        object.cali_version = 3;
        rig.agent->sent.clear();
        REQUIRE(object.command_get_opcp_pa_table() == 0);
        const std::string whole = json::parse(rig.agent->sent.at(0).second).at("print").at("sequence_id");
        rig.agent->sent.clear();
        pa_table_reply(object, whole, "", R"("result":-1,"reason":"the table is too large for one reply")");
        REQUIRE(rig.agent->sent.size() == 2);
        object.last_command_refusal.clear();
        for (const auto& [qos, message] : rig.agent->sent) {
            const json print = json::parse(message).at("print");
            pa_table_reply(object, print.at("sequence_id"), print.at("nozzle_diameter"),
                           R"("result":-1,"reason":"Cann't find","filaments":[])");
        }
        CHECK(object.last_command_refusal.empty());
        CHECK(object.has_get_pa_calib_tab);
        CHECK(object.last_cali_version == 3);
        CHECK(object.pa_calib_tab.empty());
    }
}

TEST_CASE("A superseded pressure-advance read stays silent while an awaited one notifies", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string first = json::parse(rig.agent->sent.back().second).at("print").at("sequence_id");
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string second = json::parse(rig.agent->sent.back().second).at("print").at("sequence_id");

    rig.agent->sent.clear();
    object.last_command_refusal.clear();
    pa_table_reply(object, first, "", R"("result":-1,"reason":"error string")");
    CHECK(object.last_command_refusal.empty());
    CHECK_FALSE(object.has_get_pa_calib_tab);
    CHECK(rig.agent->sent.empty());

    pa_table_reply(object, second, "", R"("result":-1,"reason":"the table is too large for one reply")");
    CHECK(object.last_command_refusal.empty());
    REQUIRE(rig.agent->sent.size() == 1);
    const std::string diameter_read = json::parse(rig.agent->sent[0].second).at("print").at("sequence_id");

    // A newer whole read supersedes that by-diameter read too.
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string third = json::parse(rig.agent->sent.back().second).at("print").at("sequence_id");
    rig.agent->sent.clear();
    object.last_command_refusal.clear();
    pa_table_reply(object, diameter_read, "0.4", R"("result":-1,"reason":"error string")");
    CHECK(object.last_command_refusal.empty());
    CHECK(rig.agent->sent.empty());

    pa_table_reply(object, third, "", R"("result":-1,"reason":"the table is too large for one reply")");
    CHECK(object.last_command_refusal.empty());
    REQUIRE(rig.agent->sent.size() == 1);
    const std::string awaited = json::parse(rig.agent->sent[0].second).at("print").at("sequence_id");
    pa_table_reply(object, awaited, "0.4", R"("result":-1,"reason":"error string")");
    CHECK_FALSE(object.last_command_refusal.empty());
}

TEST_CASE("A nozzle fitted after a pressure-advance table read is read", "[DeviceManager][OPCP]")
{
    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    MachineObject&         object = *rig.object;
    const std::string      dev_id = object.get_dev_id();
    const auto report = [](double diameter) {
        json print = json::parse("{" + a2l_report() + "}");
        print["device"]["nozzle"]["info"][0]["diameter"] = diameter;
        const std::string dumped = print.dump();
        return dumped.substr(1, dumped.size() - 2);
    };
    ingest_bambu_status(rig, bbl, report(0.4));

    const auto answer = [&](const std::string& request) {
        std::string payload = request;
        REQUIRE(bbl.prepare_outgoing_payload(dev_id, payload) == 0);
        const json print = json::parse(payload).at("print");
        REQUIRE(print.at("command") == "extrusion_cali_get");
        json reply = {{"command", "extrusion_cali_get"}, {"sequence_id", print.at("sequence_id")}};
        if (print.contains("nozzle_diameter")) {
            const std::string diameter = print.at("nozzle_diameter");
            reply["result"]          = 0;
            reply["nozzle_diameter"] = diameter;
            reply["filaments"]       = json::array({{{"filament_id", "OFDSrzZ8"}, {"name", "PLA " + diameter},
                                                     {"cali_idx", 3}, {"nozzle_diameter", diameter},
                                                     {"k_value", "0.040"}, {"n_coef", "0.000"}}});
        } else {
            reply["result"] = -1;
            reply["reason"] = "error string";
        }
        REQUIRE(object.parse_json("lan", json{{"print", reply}}.dump()) == 0);
    };

    rig.agent->sent.clear();
    object.last_command_refusal.clear();
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    REQUIRE(rig.agent->sent.size() == 1);
    answer(rig.agent->sent[0].second);
    for (std::size_t i = 1; i < rig.agent->sent.size(); ++i)
        answer(rig.agent->sent[i].second);
    CHECK(object.last_command_refusal.empty());
    REQUIRE(object.pa_calib_tab.size() == 1);
    CHECK(object.has_get_pa_calib_tab);

    ingest_bambu_status(rig, bbl, report(0.6));
    rig.agent->sent.clear();
    REQUIRE(object.command_get_new_opcp_pa_diameters() == 0);
    REQUIRE(rig.agent->sent.size() == 1);
    const json request = json::parse(rig.agent->sent[0].second).at("print");
    CHECK(request.at("nozzle_diameter") == "0.6");
    answer(rig.agent->sent[0].second);
    REQUIRE(object.pa_calib_tab.size() == 2);
}

TEST_CASE("An OPCP printer's calibration results name their slots by ams_id and slot_id", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(2)));

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get_result","sequence_id":"20064","result":0,"nozzle_diameter":"0.4",
        "filaments":[{"filament_id":"OFDSrzZ8","setting_id":"","ams_id":1,"slot_id":2,"extruder_id":0,"k_value":"0.038","n_coef":"0.000","confidence":0},
                     {"filament_id":"OFYPdQJh","setting_id":"","ams_id":254,"slot_id":0,"extruder_id":1,"k_value":"0.041","n_coef":"0.000","confidence":1},
                     {"filament_id":"OFDSrzZ8","ams_id":"bad"}]}})") == 0);
    CHECK(object.get_pa_calib_result);
    REQUIRE(object.pa_calib_results.size() == 2);
    CHECK(object.pa_calib_results[0].ams_id == 1);
    CHECK(object.pa_calib_results[0].slot_id == 2);
    CHECK(object.pa_calib_results[0].tray_id == opcp_slot_key(1, 2));
    CHECK_THAT(object.pa_calib_results[0].k_value, Catch::Matchers::WithinAbs(0.038, 1e-6));
    // Tool 1's spool holder is named by its own id.
    CHECK(object.pa_calib_results[1].tray_id == 254);
    CHECK(object.pa_calib_results[1].confidence == 1);

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"flowrate_get_result","sequence_id":"20067","result":0,"nozzle_diameter":"0.4",
        "filaments":[{"ams_id":0,"slot_id":3,"filament_id":"OFDSrzZ8","setting_id":"","flow_ratio":"0.975","confidence":0}]}})") == 0);
    CHECK(object.get_flow_calib_result);
    REQUIRE(object.flow_ratio_results.size() == 1);
    CHECK(object.flow_ratio_results[0].tray_id == opcp_slot_key(0, 3));
    CHECK_THAT(object.flow_ratio_results[0].flow_ratio, Catch::Matchers::WithinAbs(0.975, 1e-6));

    // A failed reply answers the request with no results.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"flowrate_get_result","sequence_id":"20068","result":-19,"reason":"no result"}})") == 0);
    CHECK_FALSE(object.get_flow_calib_result);
    CHECK(object.flow_ratio_results.empty());
}

TEST_CASE("An OPCP printer is sent calibration entries by slot pair, and never the single-slot result", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(2)));

    PACalibResult entry;
    entry.tray_id         = 6;
    entry.ams_id          = 1;
    entry.slot_id         = 2;
    entry.extruder_id     = 0;
    entry.nozzle_diameter = 0.4f;
    entry.nozzle_volume_type = NozzleVolumeType::nvtStandard;
    entry.filament_id     = "OFDSrzZ8";
    entry.name            = "PLA 0.4";
    entry.k_value         = 0.04f;
    REQUIRE(object.command_set_pa_calibration({entry}, false) == 0);
    const json set = rig.agent->published_message.at("print").at("filaments").at(0);
    CHECK_FALSE(set.contains("tray_id"));
    CHECK(set.at("ams_id") == 1);
    CHECK(set.at("slot_id") == 2);
    // A new entry asks for an index with -1.
    CHECK(set.at("cali_idx") == -1);

    X1CCalibInfos flow;
    X1CCalibInfos::X1CCalibInfo slot;
    slot.ams_id          = 1;
    slot.slot_id         = 2;
    slot.nozzle_diameter = 0.4f;
    slot.bed_temp             = 60;
    slot.nozzle_temp          = 220;
    slot.max_volumetric_speed = 12.0f;
    flow.calib_datas.push_back(slot);
    REQUIRE(object.command_start_flow_ratio_calibration(flow) == 0);
    const json flowrate = rig.agent->published_message.at("print");
    CHECK_FALSE(flowrate.contains("tray_id"));
    CHECK(flowrate.at("ams_id") == 1);
    CHECK(flowrate.at("slot_id") == 2);
    CHECK_FALSE(flowrate.at("filaments").at(0).contains("tray_id"));

    REQUIRE(object.command_start_pa_calibration(flow) == 0);
    CHECK_FALSE(rig.agent->published_message.at("print").at("filaments").at(0).contains("tray_id"));

    // The calibration pages key an OPCP box slot by its pair, so a lane past the fourth stays apart
    // from the next unit's first, and a spool holder by its own id.
    int ams_id = -1, slot_id = -1;
    GUI::get_tray_ams_and_slot_id(&object, opcp_slot_key(0, 4), ams_id, slot_id);
    CHECK(std::make_pair(ams_id, slot_id) == std::make_pair(0, 4));
    GUI::get_tray_ams_and_slot_id(&object, opcp_slot_key(1, 0), ams_id, slot_id);
    CHECK(std::make_pair(ams_id, slot_id) == std::make_pair(1, 0));
    GUI::get_tray_ams_and_slot_id(&object, 254, ams_id, slot_id);
    CHECK(std::make_pair(ams_id, slot_id) == std::make_pair(254, 0));
}

TEST_CASE("An OPCP calibration result that names no tool belongs to the tool its slot was calibrated on", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(2)));
    CaliPresetInfo calibrated;
    calibrated.tray_id     = 254;
    calibrated.extruder_id = 1;
    object.selected_cali_preset = {calibrated};

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get_result","sequence_id":"20064","result":0,"nozzle_diameter":"0.4",
        "filaments":[{"filament_id":"OFDSrzZ8","setting_id":"","ams_id":254,"slot_id":0,"nozzle_id":"HS00-0.4","k_value":"0.020","n_coef":"0.000","confidence":0},
                     {"filament_id":"OFDSrzZ8","setting_id":"","ams_id":0,"slot_id":1,"k_value":"0.022","n_coef":"0.000","confidence":0}]}})") == 0);
    REQUIRE(object.pa_calib_results.size() == 2);
    CHECK(object.pa_calib_results[0].extruder_id == 1);
    // The printer's nozzle label is kept as it came, to be sent back with the result.
    CHECK(object.pa_calib_results[0].nozzle_id == "HS00-0.4");
    // A slot no request named falls to tool 0.
    CHECK(object.pa_calib_results[1].extruder_id == 0);
    CHECK(object.pa_calib_results[1].nozzle_id.empty());
}

TEST_CASE("An OPCP pressure-advance entry is deleted and edited under the tool and nozzle it was filed under", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(2)));
    object.cali_version = 1;
    rig.agent->sent.clear();
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    REQUIRE(rig.agent->sent.size() == 1);
    const std::string sequence_id = json::parse(rig.agent->sent[0].second).at("print").at("sequence_id");
    pa_table_reply(object, sequence_id, "0.4",
                   R"("result":0,"filaments":[{"filament_id":"OFDSrzZ8","name":"opcp_pa","cali_idx":2,"extruder_id":1,"nozzle_id":"HS00-0.4","k_value":"0.025","n_coef":"0.000"},
                                             {"filament_id":"OFDSrzZ8","name":"any tool","cali_idx":3,"k_value":"0.030","n_coef":"0.000"}])");
    REQUIRE(object.pa_calib_tab.size() == 2);
    const PACalibResult& entry = object.pa_calib_tab[0];
    CHECK(entry.extruder_id == 1);
    CHECK(entry.nozzle_id == "HS00-0.4");

    // The history's delete names the entry as the printer filed it.
    PACalibIndexInfo index;
    index.cali_idx           = entry.cali_idx;
    index.extruder_id        = entry.extruder_id;
    index.nozzle_id          = entry.nozzle_id;
    index.nozzle_diameter    = entry.nozzle_diameter;
    index.filament_id        = entry.filament_id;
    REQUIRE(object.command_delete_pa_calibration(index) == 0);
    const json del = rig.agent->published_message.at("print");
    CHECK(del.at("command") == "extrusion_cali_del");
    CHECK(del.at("cali_idx") == 2);
    CHECK(del.at("extruder_id") == 1);
    CHECK(del.at("nozzle_id") == "HS00-0.4");

    // An entry filed under no nozzle names none.
    index.nozzle_id.clear();
    REQUIRE(object.command_delete_pa_calibration(index) == 0);
    CHECK_FALSE(rig.agent->published_message.at("print").contains("nozzle_id"));

    // An edit sends the printer's label back too.
    PACalibResult edited = entry;
    edited.nozzle_id = "T1-0.4";
    edited.k_value   = 0.03f;
    REQUIRE(object.command_set_pa_calibration({edited}, true) == 0);
    CHECK(rig.agent->published_message.at("print").at("filaments").at(0).at("nozzle_id") == "T1-0.4");
}

TEST_CASE("Past two tools, a pressure-advance entry is made for a tool named as the Device tab names it, under its own nozzle",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // Nine tools, each holding the nozzle of its own number, but tool 4 holds nozzle 9, a 0.4 high-flow one.
    json tools = opcp_tools(9);
    tools["info"][4]["hnow"] = 9;
    json nozzles = {{"info", json::array()}};
    for (int id = 0; id < 10; ++id)
        if (id != 4)
            nozzles["info"].push_back({{"id", id}, {"diameter", 0.4}, {"type", id == 9 ? "HH01" : "HS01"}});
    rig.report(0, device_fields(tools, nozzles));
    REQUIRE(object.GetExtderSystem()->GetTotalExtderCount() == 9);

    // The pickers list one entry per tool, in tool order, as the Device tab's tool buttons name them.
    const std::vector<wxString> names = object.tool_picker_names();
    REQUIRE(names.size() == 9);
    CHECK(names[0] == "T1");
    CHECK(names[4] == "T5");
    CHECK(names[8] == "T9");
    CHECK(MachineObject::tool_display_name(4) == "T5");

    // The entry made for tool 4 is filed under the nozzle its hnow names.
    const DevNozzle nozzle = object.GetNozzleSystem()->GetExtNozzle(4);
    REQUIRE_FALSE(nozzle.IsEmpty());
    CHECK(nozzle.GetNozzleFlowType() == NozzleFlowType::H_FLOW);
    CHECK_THAT(nozzle.GetNozzleDiameter(), Catch::Matchers::WithinAbs(0.4, 1e-6));
    PACalibResult entry;
    entry.extruder_id        = 4;
    entry.nozzle_volume_type = DevNozzle::ToNozzleVolumeType(nozzle.GetNozzleFlowType());
    entry.nozzle_diameter    = nozzle.GetNozzleDiameter();
    entry.filament_id        = "OFDSrzZ8";
    entry.name               = "opcp_t4";
    entry.k_value            = 0.025f;
    entry.tray_id            = -1;
    entry.cali_idx           = -1;
    REQUIRE(object.command_set_pa_calibration({entry}, true) == 0);
    const json set = rig.agent->published_message.at("print").at("filaments").at(0);
    CHECK(set.at("extruder_id") == 4);
    CHECK(set.at("nozzle_id") == "HH00-0.4");
    CHECK(set.at("cali_idx") == -1);

    // Two tools or fewer keep the left and right choice.
    StatusRig two;
    two.report(0, device_fields(opcp_tools(2)));
    CHECK(two.object->tool_picker_names().empty());
    StatusRig one;
    one.report(0, device_fields(opcp_tools(1)));
    CHECK(one.object->tool_picker_names().empty());
}

TEST_CASE("An OPCP printer offers its calibrations and door option as its manifest's flags say", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    CHECK_FALSE(object.is_support_pa_calibration);
    CHECK_FALSE(object.is_support_flow_calibration);
    CHECK_FALSE(object.support_door_open_check());

    rig.manifest(R"({"flags":{"support_pa_calibration":true,"support_flow_ratio_calibration":true,"support_door_check":true}})");
    CHECK(object.is_support_pa_calibration);
    CHECK(object.is_support_flow_calibration);
    CHECK(object.support_door_open_check());

    // The flags are the manifest's alone: status does not set them, and the reserved
    // support_flow_calibration offers nothing.
    rig.manifest(R"({"flags":{"support_flow_ratio_calibration":true,"support_flow_calibration":true}})");
    CHECK_FALSE(object.is_support_pa_calibration);
    CHECK(object.is_support_flow_calibration);
    CHECK_FALSE(object.support_door_open_check());
    rig.report(0, R"("support_pa_calibration":true,"support_door_check":true,"support_flow_calibration":true)");
    CHECK_FALSE(object.is_support_pa_calibration);
    CHECK_FALSE(object.support_door_open_check());

    // A refused run is told, whatever the reason.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali","sequence_id":"20060","result":-19,"reason":"nozzle_diameter is not matched"}})") == 0);
    CHECK(object.last_command_refusal == wxString("Selected diameter and machine diameter do not match"));
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"flowrate_cali","sequence_id":"20061","result":-19,"reason":"unsupported command"}})") == 0);
    CHECK(object.last_command_refusal == wxString("unsupported command"));
}

TEST_CASE("An OPCP printer offers to skip objects of a sliced project it prints, as its manifest says", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"RUNNING","gcode_file":"Parts.gcode.3mf","plate_idx":2,"s_obj":[])");
    CHECK_FALSE(object.offers_part_skip());

    rig.manifest(R"({"flags":{"support_skip_objects":true}})");
    CHECK(object.offers_part_skip());
    CHECK(object.m_plate_index == 2);

    // The objects it skips, by the identify_ids of the job's project, the whole list each time.
    rig.report(1, R"("s_obj":[151])");
    CHECK(object.m_partskip_ids == std::vector<int>{151});
    rig.report(1, R"("s_obj":[148,151])");
    CHECK(object.m_partskip_ids == std::vector<int>{148, 151});

    // The plate names a project's job whatever its file is called.
    rig.report(1, R"("gcode_file":"Parts.gcode")");
    CHECK(object.offers_part_skip());

    // A plain G-code has no plate and lists no objects, and the flag is the manifest's alone.
    rig.report(0, R"("gcode_state":"RUNNING","gcode_file":"legacy.gcode","s_obj":[])");
    CHECK_FALSE(object.offers_part_skip());
    rig.report(1, R"("gcode_file":"sub/Parts.gcode.3mf")");
    CHECK(object.offers_part_skip());
    rig.manifest(R"({"flags":{}})");
    rig.report(1, R"("support_skip_objects":true)");
    CHECK_FALSE(object.offers_part_skip());
}

TEST_CASE("An OPCP printer's clumping, air-printing and purification options follow its manifest", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("print_options":{})");
    PrintOptionData* purify = object.GetPrintOptions()->GetDetectionOption(PrintOptionEnum::Purify_Air_At_Print_End);
    REQUIRE(purify);
    auto last_option = [&rig](const char* field) { return json::parse(rig.agent->sent.back().second).at("print").at(field); };

    // Not offered: none is shown or sent.
    rig.manifest(R"({"flags":{}})");
    CHECK_FALSE(object.is_support_nozzle_blob_detection);
    CHECK_FALSE(object.is_support_air_print_detection);
    CHECK(object.opcp_air_purification == 0);
    CHECK_FALSE(purify->is_support_detect);
    rig.agent->sent.clear();
    CHECK(object.command_nozzle_blob_detect(true) == -1);
    CHECK(object.command_ams_air_print_detect(true) == -1);
    CHECK(object.GetPrintOptions()->command_xcam_control_purify_air_at_print_end(0) == -1);
    CHECK(rig.agent->sent.empty());

    // Each offered by its flag; purification filtered inside only.
    rig.manifest(R"({"flags":{"support_nozzle_blob_detect":true,"support_air_print_detect":true,"support_air_purification":1}})");
    CHECK(object.is_support_nozzle_blob_detection);
    CHECK(object.is_support_air_print_detection);
    CHECK(object.opcp_air_purification == 1);
    CHECK(purify->is_support_detect);
    REQUIRE(object.command_nozzle_blob_detect(true) == 0);
    CHECK(last_option("nozzle_blob_detect") == true);
    REQUIRE(object.command_ams_air_print_detect(false) == 0);
    CHECK(last_option("air_print_detect") == false);
    // A report sent before the printer took the change does not flip it back.
    rig.report(1, R"("print_options":{"air_print_detect":true})");
    CHECK_FALSE(object.ams_air_print_status);
    REQUIRE(object.GetPrintOptions()->command_xcam_control_purify_air_at_print_end(1) == 0);
    CHECK(last_option("air_purification") == 1);
    const size_t sent = rig.agent->sent.size();
    CHECK(object.GetPrintOptions()->command_xcam_control_purify_air_at_print_end(2) == -1);
    CHECK(rig.agent->sent.size() == sent);

    // Level 2 also exhausts the air outside; an older manifest's true is level 1.
    rig.manifest(R"({"flags":{"support_air_purification":2}})");
    CHECK(object.opcp_air_purification == 2);
    CHECK_FALSE(object.is_support_nozzle_blob_detection);
    REQUIRE(object.GetPrintOptions()->command_xcam_control_purify_air_at_print_end(2) == 0);
    CHECK(last_option("air_purification") == 2);
    rig.manifest(R"({"flags":{"support_air_purification":true}})");
    CHECK(object.opcp_air_purification == 1);

    // The settings in effect, read back from print_options; an out-of-range level is ignored.
    StatusRig      fresh;
    MachineObject& other = *fresh.object;
    PrintOptionData* other_purify = other.GetPrintOptions()->GetDetectionOption(PrintOptionEnum::Purify_Air_At_Print_End);
    fresh.report(0, R"("print_options":{"nozzle_blob_detect":true,"air_print_detect":true,"air_purification":2})");
    CHECK(other.nozzle_blob_detection_enabled);
    CHECK(other.ams_air_print_status);
    CHECK(other_purify->current_detect_value == 2);
    fresh.report(1, R"("print_options":{"air_purification":3})");
    CHECK(other_purify->current_detect_value == 2);
    fresh.report(1, R"("print_options":{"nozzle_blob_detect":false,"air_purification":0})");
    CHECK_FALSE(other.nozzle_blob_detection_enabled);
    CHECK(other_purify->current_detect_value == 0);
}

TEST_CASE("A refused door setting puts back the one an OPCP printer had", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.manifest(R"({"flags":{"support_door_check":true}})");

    object.command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT);
    const json sent = rig.agent->published_message.at("system");
    CHECK(sent.at("command") == "set_door_stat");
    CHECK(sent.at("config") == 2);
    CHECK(object.get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT);
    const std::string accepted = sent.at("sequence_id").get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"set_door_stat","sequence_id":")" + accepted + R"(","result":0}})") == 0);
    CHECK(object.get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT);

    object.command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_WARNING);
    const std::string refused = rig.agent->published_message.at("system").at("sequence_id").get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"set_door_stat","sequence_id":")" + refused + R"(","result":-19,"reason":"door sensor not ready"}})") == 0);
    CHECK(object.get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT);
    CHECK(object.last_command_refusal == opcp_refusal_notice("system.set_door_stat", "door sensor not ready"));
}

TEST_CASE("An OPCP printer's slot picks an entry of its pressure-advance table made for the nozzle its tool holds",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // Nine tools holding 0.4 standard-flow nozzles, but tool 4 holds nozzle 9, a 0.4 high-flow one.
    json tools = opcp_tools(9);
    tools["info"][4]["hnow"] = 9;
    json nozzles = {{"info", json::array()}};
    for (int id = 0; id < 10; ++id)
        if (id != 4)
            nozzles["info"].push_back({{"id", id}, {"diameter", 0.4}, {"type", id == 9 ? "HH01" : "HS01"}});
    rig.report(0, device_fields(tools, nozzles));

    // An entry is picked only while the printer keeps a table.
    CHECK_FALSE(object.selects_pa_entry());
    rig.report(0, device_fields(tools, nozzles) + R"(,"cali_version":3)");
    CHECK(object.selects_pa_entry());

    PACalibResult entry;
    entry.extruder_id        = 4;
    entry.nozzle_diameter    = 0.4f;
    entry.nozzle_id          = "HH00-0.4";
    entry.nozzle_volume_type = DevNozzle::ToNozzleVolumeType(NozzleFlowType::H_FLOW);
    CHECK(object.pa_entry_fits_tool(entry, 4));
    CHECK_FALSE(object.pa_entry_fits_tool(entry, 3));

    PACalibResult standard   = entry;
    standard.nozzle_id          = "HS00-0.4";
    standard.nozzle_volume_type = DevNozzle::ToNozzleVolumeType(NozzleFlowType::S_FLOW);
    CHECK_FALSE(object.pa_entry_fits_tool(standard, 4));
    // An entry that names no nozzle fits a nozzle of any flow.
    standard.nozzle_id.clear();
    CHECK(object.pa_entry_fits_tool(standard, 4));

    PACalibResult wider    = entry;
    wider.nozzle_diameter = 0.6f;
    CHECK_FALSE(object.pa_entry_fits_tool(wider, 4));

    // A spool holder reports the entry it uses, as a box slot does.
    rig.report(1, R"("vir_slot":[{"id":"251","tray_type":"PLA","tray_info_idx":"OFDSrzZ8","tray_color":"FFFFFFFF","nozzle_temp_min":"190","nozzle_temp_max":"230","tag_uid":"0000000000000000","cali_idx":7}])");
    const DevAmsTray* holder = object.get_external_virtual_tray("251");
    REQUIRE(holder != nullptr);
    CHECK(holder->cali_idx == 7);
}

TEST_CASE("An OPCP printer's timelapse switch puts back the setting a refusal leaves", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("ipcam":{"timelapse":"disable"})");
    REQUIRE_FALSE(object.camera_timelapse);

    REQUIRE(object.command_ipcam_timelapse(true) == 0);
    const json sent = rig.agent->published_message.at("camera");
    CHECK(sent.at("command") == "ipcam_timelapse");
    CHECK(sent.at("control") == "enable");
    CHECK(object.camera_timelapse);

    const std::string refused = sent.at("sequence_id").get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_timelapse","sequence_id":")" + refused +
                                           R"(","result":-19,"reason":"no storage"}})") == 0);
    CHECK_FALSE(object.camera_timelapse);
    CHECK(object.last_command_refusal == opcp_refusal_notice("camera.ipcam_timelapse", "no storage"));

    // An accepted change keeps the new setting, which status then reports.
    REQUIRE(object.command_ipcam_timelapse(true) == 0);
    const std::string accepted = rig.agent->published_message.at("camera").at("sequence_id").get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_timelapse","sequence_id":")" + accepted +
                                           R"(","result":0,"control":"enable"}})") == 0);
    CHECK(object.camera_timelapse);
    rig.report(1, R"("ipcam":{"timelapse":"enable"})");
    CHECK(object.camera_timelapse);
}

TEST_CASE("An OPCP printer's built-in calibration is done when its run finishes", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // stg/stg_cur are optional and may be absent or zero while the calibration runs.
    rig.report(0, R"("gcode_state":"RUNNING","print_type":"system","subtask_name":"auto_cali_for_user","gcode_file":"auto_cali_for_user.gcode")");
    CHECK(object.is_calibration_running());
    CHECK_FALSE(object.is_calibration_done());

    rig.report(1, R"("gcode_state":"FINISH","stg":[],"stg_cur":255)");
    CHECK(object.is_calibration_done());
    // Further reports of the finished run keep it done.
    rig.report(1, R"("print_percent":100)");
    CHECK(object.is_calibration_done());

    rig.report(1, R"("gcode_state":"IDLE")");
    CHECK_FALSE(object.is_calibration_done());

    // A user's job that finishes is no calibration.
    rig.report(0, R"("gcode_state":"RUNNING","print_type":"local","gcode_file":"cube.gcode")");
    rig.report(1, R"("gcode_state":"FINISH")");
    CHECK_FALSE(object.is_calibration_done());
}

TEST_CASE("The camera settings offer an OPCP printer's recording only while it reports storage", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("sdcard":true,"ipcam":{"ipcam_dev":"1","ipcam_record":"disable"})");
    CHECK(object.offers_camera_recording());
    rig.report(1, R"("sdcard":false)");
    CHECK_FALSE(object.offers_camera_recording());
    rig.report(1, R"("sdcard":true)");
    CHECK(object.offers_camera_recording());
    // No camera, no recording.
    rig.report(1, R"("ipcam":{"ipcam_dev":"0"})");
    CHECK_FALSE(object.offers_camera_recording());
}

TEST_CASE("Each OPCP manifest replaces the flags it carries, and status still opens the gates that take it", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.manifest(R"({"flags":{"support_timelapse":true,"support_prompt_sound":true,"support_chamber":true,"support_bed_leveling":2,
                              "support_clump_position_calibration":true}})");
    CHECK(object.is_support_timelapse);
    CHECK(object.is_support_prompt_sound);
    CHECK(object.GetConfig()->HasChamber());
    CHECK(object.GetConfig()->SupportCaliClumpPos());
    CHECK(object.is_support_bed_leveling == 2);

    // A later manifest that leaves a flag out, or sends it as null, takes it away.
    rig.manifest(R"({"flags":{"support_timelapse":null}})");
    CHECK_FALSE(object.is_support_timelapse);
    CHECK_FALSE(object.is_support_prompt_sound);
    CHECK_FALSE(object.GetConfig()->HasChamber());
    CHECK_FALSE(object.GetConfig()->SupportCaliClumpPos());
    CHECK(object.is_support_bed_leveling == 0);
    // So does a usable one without any capabilities.
    rig.manifest(R"({"flags":{"support_prompt_sound":true}})");
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"20004","result":0}})") == 0);
    CHECK_FALSE(object.is_support_prompt_sound);

    // A flag status reports stands through a manifest that leaves it out.
    rig.report(0, R"("support_timelapse":true)");
    CHECK(object.is_support_timelapse);
    rig.manifest(R"({"flags":{}})");
    CHECK(object.is_support_timelapse);

    // A failed reply advertises nothing and changes nothing.
    rig.manifest(R"({"flags":{"support_prompt_sound":true}})");
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"20005","result":-1,"reason":"not ready"}})") == 0);
    CHECK(object.is_support_prompt_sound);

    // The nozzle blob flag is the manifest's.
    rig.manifest(R"({"flags":{"support_nozzle_blob_detect":true}})");
    CHECK(object.is_support_nozzle_blob_detection);

    // Another agent's report changes only the flags it carries.
    StatusRig bambu(BBL_PRINTER_AGENT_ID);
    bambu.object->apply_capability_manifest(json::parse(R"({"command":"get_capabilities","capabilities":{"flags":{"support_prompt_sound":true}}})"));
    bambu.object->apply_capability_manifest(json::parse(R"({"command":"get_capabilities","capabilities":{"flags":{}}})"));
    CHECK(bambu.object->is_support_prompt_sound);
}

TEST_CASE("An OPCP printer's fans are offered by its manifest alone, never by status", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevFan&   fan   = *rig.object->GetFan();
    auto      parts = [&fan] {
        std::set<int> ids;
        for (const auto& part : fan.GetAirDuctData().parts)
            ids.insert(part.id);
        return ids;
    };
    // Before a manifest only the tool's part-cooling fan is offered, whatever status says.
    rig.report(0, R"("support_aux_fan":true,"support_chamber_fan":true)");
    fan.PrepareFanControls();
    CHECK(parts() == std::set<int>{int(AIR_FUN::FAN_COOLING_0_AIRDOOR)});

    rig.manifest(R"({"flags":{"support_aux_fan":true}})");
    fan.PrepareFanControls();
    CHECK(parts() == std::set<int>{int(AIR_FUN::FAN_COOLING_0_AIRDOOR), int(AIR_FUN::FAN_REMOTE_COOLING_0_IDX)});
}

TEST_CASE("The first OPCP diff without a base asks for a full snapshot, and the next ones wait", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    const auto     diff   = R"({"print":{"command":"push_status","msg":1,"print_percent":40}})";
    CHECK(object.parse_json("lan", diff) == -1);
    REQUIRE(rig.agent->published_message.contains("pushing"));
    CHECK(rig.agent->published_message["pushing"]["command"] == "pushall");
    CHECK(object.mc_print_percent != 40);

    const size_t sent = rig.agent->sent.size();
    CHECK(object.parse_json("lan", diff) == -1);
    CHECK(rig.agent->sent.size() == sent);

    // A full snapshot gives the diffs their base.
    rig.report(0, R"("print_percent":10)");
    rig.report(1, R"("print_percent":40)");
    CHECK(object.mc_print_percent == 40);

    // A new transport session drops the base: its own pushall brings the next one.
    object.start_status_session();
    CHECK(object.parse_json("lan", R"({"print":{"command":"push_status","msg":1,"print_percent":60}})") == -1);
    CHECK(object.mc_print_percent == 40);
}

TEST_CASE("An OPCP status report without a msg of 0 or 1 is dropped", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"RUNNING","print_percent":26)");
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","print_percent":50}})") == 0);
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","msg":3,"print_percent":50}})") == 0);
    // A value that would wrap to 0 when narrowed to int is also unsupported.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","msg":4294967296,"print_percent":50}})") == 0);
    CHECK(object.mc_print_percent == 26);
}

TEST_CASE("An OPCP printer whose service goes away reads offline at once", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE")");
    CHECK(object.is_connected());
    REQUIRE(object.parse_json("lan", R"({"event":{"event":"client.disconnected"}})") == 0);
    CHECK_FALSE(object.is_online());
    CHECK_FALSE(object.is_connected());
    // The next message brings it back.
    rig.report(1, R"("print_percent":1)");
    CHECK(object.is_online());
    CHECK(object.is_connected());
}

TEST_CASE("A failed get_version keeps an OPCP printer's modules, and the Update tab lists the visible ones", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_version","sequence_id":"20003","result":0,"module":[
        {"name":"mcu","sw_ver":"1.0","sn":"SN-1","visible":true},
        {"name":"toolhead","sw_ver":"2.0","sn":"SN-2","product_name":"Toolhead board","visible":true},
        {"name":"bootloader","sw_ver":"3.0","sn":"SN-3"},
        {"name":"pump","sw_ver":"1.1","sn":"SN-4","product_name":"Air Pump","visible":true}]}})") == 0);
    REQUIRE(object.module_vers.size() == 4);
    std::vector<std::string> listed;
    for (const DevFirmwareVersionInfo& module : object.visible_extra_modules())
        listed.push_back(module.name);
    // A module not marked visible, and an accessory the tab shows in a row of its own, are left out.
    CHECK(listed == std::vector<std::string>{"mcu", "toolhead"});

    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_version","sequence_id":"20004","result":-6020,"reason":"firmware not connected"}})") == 0);
    CHECK(object.module_vers.size() == 4);
}

TEST_CASE("An OPCP printer's lamp switch follows the chamber light its lights_report lists", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    DevLamp&  lamp = *rig.object->GetLamp();
    rig.report(0, R"("gcode_state":"IDLE")");
    CHECK_FALSE(lamp.IsChamberLightListed());

    rig.report(1, R"("lights_report":[{"node":"chamber_light","mode":"on"}])");
    CHECK(lamp.IsChamberLightListed());
    CHECK(lamp.IsChamberLightOn());
    // A diff without the field keeps it.
    rig.report(1, R"("print_percent":3)");
    CHECK(lamp.IsChamberLightOn());

    // A list without chamber_light has none, and it is off.
    rig.report(1, R"("lights_report":[{"node":"work_light","mode":"on"}])");
    CHECK_FALSE(lamp.IsChamberLightListed());
    CHECK_FALSE(lamp.IsChamberLightOn());

    // So does a full snapshot without the field.
    rig.report(1, R"("lights_report":[{"node":"chamber_light","mode":"flashing"}])");
    CHECK(lamp.IsChamberLightOn());
    rig.report(0, R"("gcode_state":"IDLE")");
    CHECK_FALSE(lamp.IsChamberLightListed());
    CHECK_FALSE(lamp.IsChamberLightOn());
}

TEST_CASE("The chamber's current temperature shows for an OPCP printer once it reports one", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    CHECK_FALSE(rig.object->shows_chamber_temp());
    rig.report(0, R"("chamber_temper":31.5)");
    CHECK(rig.object->shows_chamber_temp());
    CHECK(GUI::Ops::printer_status(rig.object)->chamber.current == 31.5f);
}

TEST_CASE("An OPCP printer switches tools only while no job is in progress, and a refusal ends the pending switch", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(2)) + R"(,"gcode_state":"PAUSE")");
    CHECK(object.job_blocks_tool_switch());
    rig.report(1, R"("gcode_state":"IDLE")");
    CHECK_FALSE(object.job_blocks_tool_switch());

    REQUIRE(object.GetCtrl()->command_select_extruder(1) == 0);
    CHECK(object.targ_nozzle_id_from_pc == 1);
    const std::string sequence_id = rig.agent->published_message["print"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"select_extruder","sequence_id":")" + sequence_id +
                                           R"(","result":-19,"reason":"a job is in progress"}})") == 0);
    CHECK(object.targ_nozzle_id_from_pc == INVALID_EXTRUDER_ID);
    CHECK(object.last_command_refusal == opcp_refusal_notice("print.select_extruder", "a job is in progress"));
}

TEST_CASE("A refused command the user asked for tells the printer's reason; another client's tells nothing", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    auto           reply  = [&object](const std::string& ns, const std::string& command, const std::string& sequence_id, const std::string& tail) {
        REQUIRE(object.parse_json("lan", R"({")" + ns + R"(":{"command":")" + command + R"(","sequence_id":")" + sequence_id + R"(",)" +
                                               tail + "}}") == 0);
    };
    reply("print", "xyz_ctrl", "20013", R"("result":-19,"reason":"xyz_ctrl is not allowed while printing")");
    CHECK(object.last_command_refusal == opcp_refusal_notice("print.xyz_ctrl", "xyz_ctrl is not allowed while printing"));
    CHECK_FALSE(object.last_command_refusal.empty());

    // Another client's command, numbered outside this app's band, and a success, tell nothing.
    object.last_command_refusal.clear();
    reply("print", "xyz_ctrl", "7", R"("result":-19,"reason":"busy")");
    reply("print", "set_extrusion_length", "20014", R"("result":0)");
    CHECK(object.last_command_refusal.empty());

    // A start the printer refused says the print did not start, and tells once.
    object.command_notice_presentations = 0;
    reply("print", "gcode_file", "20055", R"("result":-19,"reason":"printer already printing")");
    CHECK(object.last_command_refusal == opcp_refusal_notice("print.gcode_file", "printer already printing"));
    CHECK(object.command_notice_presentations == 1);
    CHECK(opcp_refusal_notice("print.gcode_file", "") != opcp_refusal_notice("print.xyz_ctrl", ""));
    // So does a project's.
    reply("print", "project_file", "20056", R"("result":-19,"reason":"the archive holds no G-code for plate 2")");
    CHECK(object.last_command_refusal == opcp_refusal_notice("print.gcode_file", "the archive holds no G-code for plate 2"));

    // A request the client sends by itself is no user's.
    CHECK(opcp_refusal_notice("print.extrusion_cali_get", "unsupported command").empty());
    CHECK(opcp_refusal_notice("system.get_access_code", "unsupported command").empty());
    CHECK_FALSE(opcp_refusal_notice("system.ledctrl", "").empty());
}

TEST_CASE("A refused print-cache setting is put back, since no OPCP status reports it", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.command_set_save_remote_print_file_to_storage(true);
    REQUIRE(rig.agent->published_message.contains("system"));
    CHECK(object.get_save_remote_print_file_to_storage());
    const std::string sequence_id = rig.agent->published_message["system"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"print_cache_set","sequence_id":")" + sequence_id +
                                           R"(","result":-19,"reason":"no storage"}})") == 0);
    CHECK_FALSE(object.get_save_remote_print_file_to_storage());
    CHECK(object.last_command_refusal == opcp_refusal_notice("system.print_cache_set", "no storage"));

    // An accepted one stands.
    object.command_set_save_remote_print_file_to_storage(true);
    const std::string accepted = rig.agent->published_message["system"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"print_cache_set","sequence_id":")" + accepted + R"(","result":0}})") == 0);
    CHECK(object.get_save_remote_print_file_to_storage());
}

TEST_CASE("An OPCP camera setting is taken only from a successful reply", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_timelapse","sequence_id":"20070","result":-19,"control":"enable"}})") == 0);
    CHECK_FALSE(object.camera_timelapse);
    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_timelapse","sequence_id":"20071","result":0,"control":"enable"}})") == 0);
    CHECK(object.camera_timelapse);
}

TEST_CASE("A failed OPCP camera setting presents one actionable refusal", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;

    REQUIRE(object.command_ipcam_record(true) == 0);
    const std::string record_sequence = rig.agent->published_message["camera"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_record_set","sequence_id":")" + record_sequence +
                                           R"(","result":-19,"reason":"no storage"}})") == 0);
    CHECK(object.last_command_refusal == opcp_refusal_notice("camera.ipcam_record_set", "no storage"));
    CHECK_FALSE(object.last_command_refusal.empty());

    object.last_command_refusal.clear();
    REQUIRE(object.command_ipcam_resolution_set("1080p") == 0);
    const std::string resolution_sequence = rig.agent->published_message["camera"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_resolution_set","sequence_id":")" + resolution_sequence +
                                           R"(","result":-19,"reason":"not supported"}})") == 0);
    CHECK(object.last_command_refusal == opcp_refusal_notice("camera.ipcam_resolution_set", "not supported"));

    // Another client's reply tells nothing.
    object.last_command_refusal.clear();
    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_record_set","sequence_id":"7","result":-19,"reason":"busy"}})") == 0);
    CHECK(object.last_command_refusal.empty());
}

TEST_CASE("An OPCP printer's pressure-advance table is read only while its cali_version is 0 or more", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.cali_version   = 3;
    CHECK(object.take_cali_version_change());
    CHECK_FALSE(object.take_cali_version_change());
    object.cali_version = -1;
    CHECK_FALSE(object.take_cali_version_change());
    object.cali_version = 3;
    CHECK(object.take_cali_version_change());
}

TEST_CASE("An OPCP printer's error-dialog commands go only for a fault it reports", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    auto           sent   = [&rig] {
        const bool any = !rig.agent->published_message.is_null();
        rig.agent->published_message = json();
        return any;
    };
    rig.agent->published_message = json();
    object.print_error           = 0;
    object.command_clean_print_error_uiop(0x03004006);
    object.command_clean_print_error("1186", 0x03004006);
    object.command_hms_idle_ignore(std::to_string(0x03004006), 0);
    object.command_stop_buzzer(0x03004006);
    CHECK_FALSE(sent());

    // The cancel code is no fault.
    object.print_error = 0x0300400C;
    object.command_clean_print_error_uiop(0x0300400C);
    object.command_stop_buzzer(0x0300400C);
    CHECK_FALSE(sent());

    object.print_error = 0x03004006;
    // Never for code 0.
    object.command_clean_print_error_uiop(0);
    object.command_stop_buzzer(0);
    CHECK_FALSE(sent());
    object.command_stop_buzzer(0x03004006);
    REQUIRE(rig.agent->published_message.contains("print"));
    CHECK(rig.agent->published_message["print"]["command"] == "buzzer_ctrl");
    CHECK(sent());
    object.command_clean_print_error_uiop(0x03004006);
    REQUIRE(rig.agent->published_message.contains("system"));
    CHECK(rig.agent->published_message["system"]["err"] == "03004006");
    CHECK(sent());
    object.command_hms_idle_ignore(std::to_string(0x03004006), 0);
    CHECK(sent());

    // An OPCP printer whose manifest offers neither blob nor air-printing detection is sent neither.
    CHECK(object.command_nozzle_blob_detect(true) != 0);
    CHECK(object.command_ams_air_print_detect(true) != 0);
    CHECK_FALSE(sent());
}

TEST_CASE("An OPCP ams_status names a step only with main 0 or 1", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("ams_status":261)"); // 0x0105: a change runs, pushing the new filament
    CHECK(object.ams_status_main == AMS_STATUS_MAIN_FILAMENT_CHANGE);
    CHECK(object.ams_status_sub == 0x05);

    // A reserved main, Bambu's cold pull among them, is read as no ams_status: no step.
    rig.report(1, R"("ams_status":1794)"); // 0x0702
    CHECK(object.ams_status_main == AMS_STATUS_MAIN_UNKNOWN);
    CHECK(object.ams_status_sub == 0);

    rig.report(1, R"("ams_status":0)");
    CHECK(object.ams_status_main == AMS_STATUS_MAIN_IDLE);

    // A full report without it: the printer does not report one.
    rig.report(0, R"("gcode_state":"IDLE")");
    CHECK(object.ams_status_main == AMS_STATUS_MAIN_UNKNOWN);
}

TEST_CASE("An OPCP cfs lists the change steps by sub code, and a bad entry spoils neither it nor the slot group", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}, {{"cfs", json::array({2, 3, "4", 9, 1, 5, 7.5, 8})}}));
    const std::vector<DevFilamentStep> expected = {static_cast<DevFilamentStep>(2), static_cast<DevFilamentStep>(3),
                                                   static_cast<DevFilamentStep>(5), static_cast<DevFilamentStep>(8)};
    CHECK(object.GetFilaSystem()->GetFilamentChangeSteps() == expected);
    CHECK(object.GetFilaSystem()->GetAmsById("0") != nullptr);
    CHECK(object.GetFilaSystem()->GetAmsById("0")->GetTrays().size() == 4);

    // The group comes whole: a report without cfs has none.
    rig.report(1, slot_group({{0, 4}}));
    CHECK(object.GetFilaSystem()->GetFilamentChangeSteps().empty());
}

TEST_CASE("An OPCP unit whose serial changes is another unit, and only a unit that reads tags offers a re-read",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    json           topology = opcp_topology({{0, 4, {"T0"}}, {1, 4, {"T0"}}});
    topology["material_units"][0]["sn"]   = "SN-A0017";
    topology["material_units"][0]["rfid"] = true;
    rig.topology(topology);
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}, {1, 4}}));
    DevAms* unit = object.GetFilaSystem()->GetAmsById("0");
    REQUIRE(unit != nullptr);
    CHECK(unit->GetSerial() == "SN-A0017");

    CHECK(object.opcp_unit_reads_tags(0));
    CHECK_FALSE(object.opcp_unit_reads_tags(1));
    // A spool holder has no topology entry and reads no tag.
    CHECK_FALSE(object.opcp_unit_reads_tags(255));

    // A slot the user just set holds its setting for a few reports, while the unit stays the same.
    unit->GetTray("2")->set_hold_count();
    rig.report(1, slot_group({{0, 4}, {1, 4}}));
    CHECK(unit->GetTray("2")->hold_count == HOLD_COUNT_MAX - 1);

    // Another unit under the same id: the hold ends, and the report is read at once.
    topology["material_units"][0]["sn"] = "SN-B0042";
    rig.topology(topology);
    json group = json::parse("{" + slot_group({{0, 4}, {1, 4}}) + "}");
    group["ams"]["ams"][0]["tray"][2]["tray_type"] = "PETG";
    rig.report(1, group.dump().substr(1, group.dump().size() - 2));
    unit = object.GetFilaSystem()->GetAmsById("0");
    CHECK(unit->GetSerial() == "SN-B0042");
    CHECK(unit->GetTray("2")->hold_count == 0);
    CHECK(unit->GetTray("2")->m_fila_type == "PETG");
}

TEST_CASE("An OPCP load's temperature hints come from the current tool's slot and the target, both or neither",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0", "T1"}}}, 2));
    json tools = opcp_tools(2, 1);
    tools["info"][1]["snow"] = 2; // the current tool, 1, holds unit 0's slot 2
    json group = json::parse("{" + slot_group({{0, 4}}) + "}");
    group["ams"]["ams"][0]["tray"][1]["nozzle_temp_min"] = "240";
    group["ams"]["ams"][0]["tray"][1]["nozzle_temp_max"] = "260";
    group["ams"]["ams"][0]["tray"][3]["nozzle_temp_min"] = "0";
    group["ams"]["ams"][0]["tray"][3]["nozzle_temp_max"] = "0";
    const std::string fields = group.dump();
    rig.report(0, device_fields(tools) + "," + fields.substr(1, fields.size() - 2));

    // curr_temp is the current tool's slot, whichever tool the load names; tar_temp the target's.
    CHECK(object.opcp_load_temp_hints(0, 1) == std::make_pair(210, 250));
    // A slot without a range makes both -1.
    CHECK(object.opcp_load_temp_hints(0, 3) == std::make_pair(-1, -1));
    // A spool holder gives both from its own range.
    CHECK(object.opcp_load_temp_hints(255, 0) == std::make_pair(210, 210));

    // With the current tool empty there is no current slot.
    tools["info"][1]["snow"] = 65535;
    rig.report(1, device_fields(tools));
    CHECK(object.opcp_load_temp_hints(0, 1) == std::make_pair(-1, -1));
}

TEST_CASE("A refused OPCP load tells its soft_temp reason only to the client that sent it", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}));
    const auto refusal = [&object](const std::string& sequence_id) {
        object.last_command_refusal.clear();
        REQUIRE(object.parse_json("lan", R"({"print":{"command":"ams_change_filament","sequence_id":")" + sequence_id +
                                               R"(","result":-19,"err_code":117493761,"reason":"box too hot","soft_temp":45}})") == 0);
        return object.last_command_refusal;
    };

    REQUIRE(object.command_ams_change_filament(true, "0", "1", 210, 210) == 0);
    const wxString own = refusal(rig.agent->published_message["print"]["sequence_id"]);
    CHECK(own.Contains("45"));
    CHECK(own.Contains("AMS"));
    // Another client's refused load is not this user's.
    CHECK(refusal("7").empty());
}

TEST_CASE("An OPCP printer's temperature notices follow err_code, not result", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}));

    auto send_and_reply = [&](const std::string& tail) {
        REQUIRE(object.command_ams_change_filament(true, "0", "1", 210, 210) == 0);
        const std::string sequence_id = rig.agent->published_message["print"]["sequence_id"];
        object.last_command_refusal.clear();
        REQUIRE(object.parse_json("lan", R"({"print":{"command":"ams_change_filament","sequence_id":")" + sequence_id + R"(",)" + tail + "}}") == 0);
        return object.last_command_refusal;
    };

    // Chamber and box softening notices come from level-D err_code on success as well as failure.
    const wxString chamber = send_and_reply(R"("result":0,"err_code":50384897,"soft_temp":50)");
    CHECK(chamber.Contains("chamber"));
    CHECK(chamber.Contains("50"));
    const wxString chamber_no_temp = send_and_reply(R"("result":-19,"err_code":50384897)");
    CHECK_FALSE(chamber_no_temp.empty());
    const wxString box = send_and_reply(R"("result":-19,"err_code":117493761)");
    CHECK(box.Contains("AMS"));

    // set_ctt notices likewise follow err_code 0x0300D002 and 0x0300D003.
    REQUIRE(object.command_set_chamber(45) == 0);
    const std::string set_sequence = rig.agent->published_message["print"]["sequence_id"];
    object.last_command_refusal.clear();
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"set_ctt","sequence_id":")" + set_sequence +
                                           R"(","result":-19,"err_code":50384898}})") == 0);
    CHECK(object.last_command_refusal.empty()); // the notice path, not a generic refusal

    // With no dialog scheduled (headless), a failed reply with a non-temp err_code
    // still tells its refusal notice.
    const wxString refused = send_and_reply(R"("result":-19,"err_code":50348038,"reason":"nozzle clogged")");
    CHECK(refused == opcp_refusal_notice("print.ams_change_filament", "nozzle clogged"));
}

TEST_CASE("An OPCP printer's status error identity and detail follow its reports", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;

    rig.report(0, R"("print_error":117538833,"message":"first detail","err2":{"img_id":"A"})");
    CHECK(object.print_error == 117538833u);
    CHECK(object.m_print_error_raw.empty());
    CHECK(object.m_opcp_error_message == "first detail");
    CHECK(object.m_print_error_img_id == "A");
    CHECK(object.print_error_is_fault());

    // Same identity with new detail replaces it; omitting both in a diff keeps both.
    rig.report(1, R"("print_error":117538833,"message":"second detail")");
    CHECK(object.m_opcp_error_message == "second detail");
    CHECK(object.m_print_error_img_id == "A");
    rig.report(1, R"("print_percent":42)");
    CHECK(object.print_error == 117538833u);
    CHECK(object.m_opcp_error_message == "second detail");

    // A changed identity without detail clears the old detail and snapshot; a
    // restored err2 from the stored copy is not used.
    rig.report(1, R"("print_error":117538834)");
    CHECK(object.print_error == 117538834u);
    CHECK(object.m_opcp_error_message.empty());
    CHECK(object.m_print_error_img_id.empty());
    rig.report(1, R"("print_error":117538834,"err2":{"img_id":"B"})");
    CHECK(object.m_print_error_img_id == "B");

    // A full snapshot omitting detail clears it even for the same identity.
    rig.report(1, R"("print_error":117538834,"message":"diff detail")");
    REQUIRE(object.m_opcp_error_message == "diff detail");
    rig.report(0, R"("print_error":117538834)");
    CHECK(object.m_opcp_error_message.empty());

    // A non-string message clears detail; zero clears identity, detail and frame.
    rig.report(0, R"("print_error":117538834,"message":7)");
    CHECK(object.m_opcp_error_message.empty());
    rig.report(0, R"("print_error":0,"message":"stale detail","err2":{"img_id":"C"})");
    CHECK(object.print_error == 0u);
    CHECK(object.m_print_error_raw.empty());
    CHECK(object.m_opcp_error_message.empty());
    CHECK(object.m_print_error_img_id.empty());
    CHECK_FALSE(object.has_print_error());
    CHECK_FALSE(object.print_error_is_fault());

    // Raw identities are visible faults; changing one clears old detail.
    rig.report(0, R"("print_error":"E-42","message":"door open")");
    CHECK(object.print_error == 0u);
    CHECK(object.m_print_error_raw == "E-42");
    CHECK(object.m_opcp_error_message == "door open");
    CHECK(object.print_error_is_fault());
    rig.report(1, R"("print_error":"E-43")");
    CHECK(object.m_print_error_raw == "E-43");
    CHECK(object.m_opcp_error_message.empty());
    rig.report(1, R"("print_error":0)");
    CHECK(object.print_error == 0u);
    CHECK(object.m_print_error_raw.empty());
    CHECK(object.m_opcp_error_message.empty());
}

TEST_CASE("An OPCP printer counts a fault again after it clears, even with the same code", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    CHECK(object.print_error_episode() == 0);

    rig.report(0, R"("print_error":117538833)");
    const std::uint64_t first = object.print_error_episode();
    CHECK(first == 1);

    // The same identity repeated is not a new fault.
    rig.report(1, R"("print_error":117538833)");
    CHECK(object.print_error_episode() == first);

    // A clear followed by the same code is a new fault, even if the page never polled between them.
    rig.report(1, R"("print_error":0)");
    const std::uint64_t cleared = object.print_error_episode();
    CHECK(cleared == first + 1);
    rig.report(1, R"("print_error":117538833)");
    CHECK(object.print_error_episode() == cleared + 1);

    // A different identity is a new fault too.
    rig.report(1, R"("print_error":117538834)");
    CHECK(object.print_error_episode() == cleared + 2);

    // The cancel code and a D notice are identities too, but they are not dialog faults.
    rig.report(1, R"("print_error":50348044)");
    CHECK_FALSE(object.print_error_is_fault());
    rig.report(1, R"("print_error":50384897)");
    CHECK_FALSE(object.print_error_needs_dialog());
    rig.report(1, R"("print_error":117538833)");
    CHECK(object.print_error_needs_dialog());
}

TEST_CASE("A rejected OPCP status diff leaves the error state unchanged", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.print_error          = 117538833u;
    object.m_opcp_error_message = "kept detail";
    object.m_print_error_img_id = "kept-img";

    CHECK(object.parse_json("lan", R"({"print":{"command":"push_status","msg":1,"print_error":117538834,"message":"rejected","err2":{"img_id":"rejected"}}})") == -1);
    CHECK(object.print_error == 117538833u);
    CHECK(object.m_print_error_raw.empty());
    CHECK(object.m_opcp_error_message == "kept detail");
    CHECK(object.m_print_error_img_id == "kept-img");
}

TEST_CASE("An OPCP reply's err_code is independent of result and never changes status error state", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("print_error":117538833,"message":"status detail")");

    CHECK(object.parse_json("lan", R"({"print":{"command":"set_ctt","sequence_id":"7","result":0,"err_code":50384898}})") == 0);
    CHECK(object.print_error == 117538833u);
    CHECK(object.m_opcp_error_message == "status detail");
    CHECK(object.parse_json("lan", R"({"print":{"command":"set_ctt","sequence_id":"7","result":-19,"err_code":50384898}})") == 0);
    CHECK(object.print_error == 117538833u);
    CHECK(object.m_opcp_error_message == "status detail");
}

TEST_CASE("A forwarded files reply never changes liveness or status error state", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    const bool online_before = object.is_online();

    CHECK(object.parse_json("lan", R"({"files":{"command":"mkdir","sequence_id":"7","result":-19,"reason":"path leaves the root"}})") == 0);
    CHECK(object.is_online() == online_before);
    CHECK(object.last_command_refusal.empty());
    CHECK(object.print_error == 0u);
    CHECK_FALSE(object.has_print_error());

    CHECK(object.parse_json("lan", R"({"files":{"command":"mkdir","sequence_id":"20001","result":0,"err_code":50384898}})") == 0);
    CHECK(object.is_online() == online_before);
    CHECK(object.print_error == 0u);
    CHECK(object.m_opcp_error_message.empty());

    // A failed storage reply with err_code records its refusal in the DeviceManager,
    // independently of whether a dialog or fallback presents it.
    object.last_command_refusal.clear();
    CHECK(object.parse_json("lan", R"({"files":{"command":"mkdir","sequence_id":"20001","result":-19,"reason":"path leaves the root","err_code":50384898}})") == 0);
    CHECK(object.is_online() == online_before);
    CHECK(object.last_command_refusal == opcp_refusal_notice("files.mkdir", "path leaves the root"));
    CHECK_FALSE(object.last_command_refusal.empty());
    CHECK(object.print_error == 0u);
}

TEST_CASE("A partial ams diff replaces the slot group on the native stream",
          "[DeviceManager][OPCP]")
{
    StatusRig opcp;
    opcp.topology(opcp_topology({{0, 4, {"T0"}}}));
    opcp.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}));
    REQUIRE(opcp.object->GetFilaSystem()->GetAmsById("0") != nullptr);
    REQUIRE(opcp.object->parse_json("lan", R"({"print":{"command":"push_status","msg":1,"ams":{"tray_now":"3"}}})") == 0);
    CHECK(opcp.object->GetFilaSystem()->GetAmsById("0") == nullptr);
}

TEST_CASE("Rejected status restoration returns -1 and publishes no frame-local fields",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.print_error          = 100u;
    object.m_opcp_error_message = "kept detail";
    object.m_print_error_img_id = "kept-img";
    object.m_plate_index        = 2;
    object.m_partskip_ids       = {7};
    object.last_update_time     = std::chrono::system_clock::now();

    CHECK(object.parse_json("lan", R"({"print":{"command":"push_status","msg":1,"print_error":200,"message":"rejected","err2":{"img_id":"rejected"},"plate_idx":3,"s_obj":[9]}})") == -1);
    CHECK(object.print_error == 100u);
    CHECK(object.m_opcp_error_message == "kept detail");
    CHECK(object.m_print_error_img_id == "kept-img");
    CHECK(object.m_plate_index == 2);
    CHECK(object.m_partskip_ids == std::vector<int>{7});
    CHECK(object.is_online());
}

TEST_CASE("Manifest replies replace the whole manifest natively",
          "[DeviceManager][OPCP]")
{
    StatusRig opcp;
    opcp.manifest(R"({"flags":{"support_prompt_sound":true,"support_timelapse":true}})");
    CHECK(opcp.object->is_support_prompt_sound);
    CHECK(opcp.object->is_support_timelapse);
    REQUIRE(opcp.object->parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"7","result":-19,"reason":"not ready","capabilities":{"flags":{"support_prompt_sound":false}}}})") == 0);
    CHECK(opcp.object->is_support_prompt_sound);
    CHECK(opcp.object->is_support_timelapse);
}

TEST_CASE("A forwarded files reply is request-scoped on the native stream",
          "[DeviceManager][OPCP]")
{
    StatusRig      opcp;
    MachineObject& object = *opcp.object;
    const auto     update_before = object.last_update_time;
    const auto     lan_before    = object.last_lan_msg_time_;
    const bool     online_before = object.is_online();
    REQUIRE(object.parse_json("lan", R"({"files":{"command":"mkdir","sequence_id":"20001","result":-19,"reason":"path leaves the root"}})") == 0);
    CHECK(object.is_online() == online_before);
    CHECK(object.last_update_time == update_before);
    CHECK(object.last_lan_msg_time_ == lan_before);
    CHECK(object.print_error == 0u);
    CHECK(object.m_opcp_error_message.empty());

    // A reason carrying an invalid UTF-8 byte is repaired before classification, so the files
    // reply is still request-scoped and leaves liveness untouched.
    std::string invalid = R"({"files":{"command":"mkdir","sequence_id":"20001","result":-19,"reason":"bad )";
    invalid.push_back(static_cast<char>(0xff));
    invalid += R"("}})";
    REQUIRE(object.parse_json("lan", invalid) == 0);
    CHECK(object.is_online() == online_before);
    CHECK(object.last_update_time == update_before);
    CHECK(object.last_lan_msg_time_ == lan_before);
}

TEST_CASE("A manifest chamber-edit object keeps its normalized capability and range through refresh",
          "[DeviceManager][integration]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE")");
    REQUIRE_FALSE(object.GetConfig()->SupportChamberEdit());

    REQUIRE(object.parse_json("lan",
        R"({"info":{"command":"get_capabilities","result":0,"capabilities":{"flags":{"support_chamber_temp_edit":{"min":35,"max":65}}}}})") == 0);
    CHECK(object.GetConfig()->SupportChamberEdit());
    CHECK(object.GetConfig()->GetChamberTempEditMin() == 35);
    CHECK(object.GetConfig()->GetChamberTempEditMax() == 65);

    object.reload_printer_settings();
    CHECK(object.GetConfig()->SupportChamberEdit());
    CHECK(object.GetConfig()->GetChamberTempEditMin() == 35);
    CHECK(object.GetConfig()->GetChamberTempEditMax() == 65);
}

TEST_CASE("Reloading printer settings changes no state or traffic", "[DeviceManager][integration]")
{
    StatusRig      opcp;
    MachineObject& native = *opcp.object;
    opcp.report(0, R"("gcode_state":"IDLE")");
    native.set_online_state(false);
    native.xcam_ai_monitoring_hold_start = time(nullptr) - 10;
    const auto native_update_before = native.last_update_time;
    const int  native_parse_before  = native.parse_msg_count;
    const int  native_jobs_before   = native.job_start_count;
    const time_t native_hold_before = native.xcam_ai_monitoring_hold_start;
    native.reload_printer_settings();
    CHECK_FALSE(native.is_online());
    CHECK(native.last_update_time == native_update_before);
    CHECK(native.parse_msg_count == native_parse_before);
    CHECK(native.job_start_count == native_jobs_before);
    CHECK(native.xcam_ai_monitoring_hold_start == native_hold_before);
    CHECK(opcp.agent->sent.empty());
    CHECK(opcp.agent->published_message.is_null());
}

TEST_CASE("Native manifests replace capabilities while failed manifests leave state untouched",
          "[DeviceManager][OPCP]")
{
    ScopedDeviceDirs                 dirs;
    const ScopedPrinterModelRegistry models({{"C11", {"C11", "Bambu Lab P1P"}},
                                             {"C12", {"C12", "Bambu Lab P1P + Upgrade Kit"}}});
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}) +
                      R"(,"support_prompt_sound":true)");
    REQUIRE(object.GetFilaSystem()->GetAmsById("0") != nullptr);

    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"20004","result":0,"capabilities":{
        "machine_model":{"model_id":"Bambu Lab P1P"},
        "flags":{"support_timelapse":true,"support_aux_fan":true},
        "topology":{"tools":[{"id":"T0"}],"material_units":[{"ams_id":0,"model":"Box","lane_count":4,"feeds":["T0"]}]}}}})") == 0);
    CHECK(object.printer_type == "C11");
    CHECK(object.has_advertised_printer_model());
    CHECK(object.reported_printer_model == "Bambu Lab P1P");
    CHECK(object.is_support_timelapse);
    CHECK(object.is_support_prompt_sound); // status-level flag replayed after manifest flags
    CHECK(object.GetFan()->HasManifestFans());
    CHECK(object.GetFan()->ManifestAuxFan());
    REQUIRE(object.GetFilaSystem()->GetAmsById("0") != nullptr);
    CHECK(object.GetFilaSystem()->GetAmsById("0")->GetBindedExtruderSet() == std::set<int>{0});

    // A failed manifest advertises nothing and changes no model, flag, fan or topology.
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"20005","result":-19,"reason":"busy","capabilities":{
        "machine_model":{"model_id":"Bambu Lab P1P + Upgrade Kit"},
        "flags":{"support_timelapse":false,"support_aux_fan":false},
        "topology":{"tools":[{"id":"T0"}],"material_units":[{"ams_id":0,"model":"Box","lane_count":6,"feeds":["T1"]}]}}}})") == 0);
    CHECK(object.printer_type == "C11");
    CHECK(object.reported_printer_model == "Bambu Lab P1P");
    CHECK(object.is_support_timelapse);
    CHECK(object.GetFan()->ManifestAuxFan());
    REQUIRE(object.GetFilaSystem()->GetAmsById("0") != nullptr);
    CHECK(object.GetFilaSystem()->GetAmsById("0")->GetBindedExtruderSet() == std::set<int>{0});
}

TEST_CASE("Version reports parse modules, keep failed modules, and preserve version fallbacks",
          "[DeviceManager][integration]")
{
    ScopedDeviceDirs dirs;
    DevPrinterConfigUtil::InitFilePath(resources_dir());

    StatusRig      opcp;
    MachineObject& object = *opcp.object;
    object.get_version_retry = 4;
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_version","sequence_id":"20003","result":0,"module":[
        {"name":"ota","sw_ver":"01.09.01.00","sw_new_ver":"01.10.00.00","sn":"SN-OTA","hw_ver":"OTA","flag":15,
         "product_name":"Bambu Lab P1S","visible":true},
        {"name":"mcu","sw_ver":"1.0","sn":"SN-MCU","visible":true,"new_ver":"1.1"},
        {"name":"bootloader","sw_ver":"3.0","sn":"SN-BOOT"},
        {}]}})") == 0);
    REQUIRE(object.module_vers.size() == 3);
    CHECK(object.get_version_retry == 0); // valid modules reset retries
    const DevFirmwareVersionInfo& ota = object.module_vers.at("ota");
    CHECK(ota.sw_ver == "01.09.01.00");
    CHECK(ota.sw_new_ver == "01.10.00.00");
    CHECK(ota.sn == "SN-OTA");
    CHECK(ota.hw_ver == "OTA");
    CHECK(ota.firmware_flag == 15);
    CHECK(ota.visible);
    CHECK(ota.product_name == wxString::FromUTF8("Bambu Lab P1S"));
    const DevFirmwareVersionInfo& mcu = object.module_vers.at("mcu");
    CHECK(mcu.sw_new_ver == "1.1"); // visible + new_ver override
    CHECK(mcu.visible);
    CHECK_FALSE(object.module_vers.at("bootloader").visible);
    CHECK(object.parse_version() == "01.09.01.00");
    CHECK(object.get_ota_version() == "01.09.01.00");

    // Numeric failure keeps modules and the retry counter.
    object.get_version_retry = 4;
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_version","sequence_id":"20004","result":-6020,"reason":"firmware not connected"}})") == 0);
    CHECK(object.module_vers.size() == 3);
    CHECK(object.get_version_retry == 4);

    // parse_version() keeps the X1/P1P module fallbacks when OTA is absent.
    object.module_vers.clear();
    object.printer_type = "C11";
    object.module_vers["esp32"].sw_ver = "01.16.37.24";
    CHECK(object.parse_version() == "01.16.37.24");
    object.module_vers["ota"].sw_ver = "01.09.01.00";
    CHECK(object.parse_version() == "01.09.01.00");
    object.module_vers.erase("ota");
    object.module_vers["rv1126"].sw_ver = "02.00.00.00";
    object.module_vers.erase("esp32");
    CHECK(object.parse_version().empty()); // P1P does not fall back to rv1126
    object.printer_type = "BL-P001";
    CHECK(object.parse_version() == "02.00.00.00");
}

TEST_CASE("An OPCP unit's drying offers Stop only while it checks, dries or has failed", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    json           topology = opcp_topology({{0, 4, {"T0"}}});
    topology["material_units"][0]["dryer"]        = true;
    topology["material_units"][0]["dry_temp_min"] = 45;
    topology["material_units"][0]["dry_temp_max"] = 65;
    rig.topology(topology, {{"support_remote_dry", true}});
    const auto stoppable_at = [&](int status) {
        json group = json::parse("{" + slot_group({{0, 4}}) + "}");
        group["ams"]["ams"][0]["dry_status"] = status;
        const std::string fields = group.dump();
        rig.report(0, device_fields(opcp_tools(1)) + "," + fields.substr(1, fields.size() - 2));
        return object.GetFilaSystem()->GetAmsById("0")->CanStopDrying(&object);
    };
    CHECK_FALSE(stoppable_at(0));
    CHECK(stoppable_at(1));
    CHECK(stoppable_at(2));
    CHECK_FALSE(stoppable_at(3));
    CHECK_FALSE(stoppable_at(4));
    CHECK(stoppable_at(5));
    CHECK_FALSE(stoppable_at(6));
}

TEST_CASE("An OPCP printer that takes slot records takes them during a job", "[DeviceManager][OPCP]")
{
    StatusRig opcp;
    opcp.agent->canonical_command_gates = true;
    CHECK_FALSE(opcp.object->allows_slot_edit_while_printing());

    // The printer's agent answers from the manifest it saw pass. support_filament_slots alone does not
    // say the printer takes slot edits during a job; support_filament_setting_while_printing does.
    opcp.agent->deliver_to_sink(opcp.object->get_dev_id(), R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_filament_slots":true}}}})", true);
    CHECK_FALSE(opcp.object->allows_slot_edit_while_printing());
    opcp.agent->deliver_to_sink(opcp.object->get_dev_id(), R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_filament_setting_while_printing":true}}}})", true);
    CHECK_FALSE(opcp.object->allows_slot_edit_while_printing());
    opcp.agent->deliver_to_sink(opcp.object->get_dev_id(), R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_filament_slots":true,"support_filament_setting_while_printing":true}}}})", true);
    CHECK(opcp.object->allows_slot_edit_while_printing());
}

TEST_CASE("An OPCP printer's 32-colour filament limit follows the manifest", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    rig.agent->deliver_to_sink(rig.object->get_dev_id(), R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{"support_filament_32_colors":true}}}})", true);
    CHECK(rig.object->get_max_filament_color_count() == 32);
    rig.agent->deliver_to_sink(rig.object->get_dev_id(), R"({"info":{"command":"get_capabilities","result":0,
        "capabilities":{"flags":{}}}})", true);
    CHECK(rig.object->get_max_filament_color_count() != 32);
}

TEST_CASE("An emergency stop, motors off and a console script go as OPCP's commands", "[DeviceManager][OPCP]")
{
    CHECK(OPCP::print::emergency_stop(20022) == json::parse(R"({"print":{"command":"emergency_stop","sequence_id":"20022"}})"));
    CHECK(OPCP::print::motors_off(20041) == json::parse(R"({"print":{"command":"motors_off","sequence_id":"20041"}})"));
    CHECK(OPCP::print::gcode_line(20011, "M105\n") ==
          json::parse(R"({"print":{"command":"gcode_line","sequence_id":"20011","param":"M105\n"}})"));

    // What a person types or pastes ends each line with "\n", whatever line breaks it had, without
    // blank lines; text with no command is no script.
    CHECK(OPCP::gcode_script("G28") == "G28\n");
    CHECK(OPCP::gcode_script("G28\r\nM105\r\n\r\n  \nG1 X1\rM400\n") == "G28\nM105\nG1 X1\nM400\n");
    CHECK(OPCP::gcode_script("").empty());
    CHECK(OPCP::gcode_script(" \n\t\r\n").empty());

    StatusRig      rig;
    MachineObject& object = *rig.object;
    REQUIRE(object.command_emergency_stop() == 0);
    CHECK(rig.agent->published_message["print"]["command"] == "emergency_stop");
    CHECK(rig.agent->published_message["print"].size() == 2);
    REQUIRE(object.command_motors_off() == 0);
    CHECK(rig.agent->published_message["print"]["command"] == "motors_off");
    REQUIRE(object.command_console_gcode("G28\nM105") == 0);
    CHECK(rig.agent->published_message["print"]["command"] == "gcode_line");
    CHECK(rig.agent->published_message["print"]["param"] == "G28\nM105\n");

    // A console line with no command sends nothing.
    rig.agent->published_message = json();
    CHECK(object.command_console_gcode("  \n") == -1);
    CHECK(rig.agent->published_message.is_null());
}

TEST_CASE("An OPCP printer's motors go off only while no job is preparing, printing or paused", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    for (const char* state : {"PREPARE", "SLICING", "RUNNING", "PAUSE"}) {
        rig.report(0, std::string(R"("gcode_state":")") + state + "\"");
        CHECK_FALSE(object.can_turn_motors_off());
    }
    for (const char* state : {"IDLE", "FINISH", "FAILED"}) {
        rig.report(0, std::string(R"("gcode_state":")") + state + "\"");
        CHECK(object.can_turn_motors_off());
    }
}

TEST_CASE("A control the printer answers \"unsupported command\" is off for the session, and a refused press tells why", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    const auto     reply  = [&object](const std::string& command, const std::string& sequence_id, const std::string& tail) {
        REQUIRE(object.parse_json("lan", R"({"print":{"command":")" + command + R"(","sequence_id":")" + sequence_id + R"(",)" + tail +
                                               "}}") == 0);
    };
    for (const char* command : {"print.emergency_stop", "print.motors_off", "print.gcode_line"})
        CHECK(object.offers_command(command));

    // A refusal for another reason keeps the control and tells the printer's reason.
    reply("motors_off", "20041", R"("result":-19,"reason":"a job is printing")");
    CHECK(object.offers_command("print.motors_off"));
    CHECK(object.last_command_refusal == opcp_refusal_notice("print.motors_off", "a job is printing"));

    // "unsupported command" takes the command away for the session and tells the person who pressed it.
    object.last_command_refusal.clear();
    reply("motors_off", "20042", R"("result":-19,"reason":"unsupported command")");
    CHECK_FALSE(object.offers_command("print.motors_off"));
    CHECK(object.offers_command("print.emergency_stop"));
    CHECK(object.last_command_refusal == "This printer does not support Motors off.");
    // Another client's press takes it away here too, without a notice.
    object.last_command_refusal.clear();
    reply("emergency_stop", "7", R"("result":-19,"reason":"unsupported command")");
    CHECK_FALSE(object.offers_command("print.emergency_stop"));
    CHECK(object.last_command_refusal.empty());
    reply("emergency_stop", "20044", R"("result":-19,"reason":"unsupported command")");
    CHECK(object.last_command_refusal == "This printer does not support Emergency stop. The printer has not been stopped.");
    // The agent still takes both, so the Device tab keeps the buttons, greyed out.
    CHECK(object.printer_supports_command("print.emergency_stop"));
    CHECK(object.printer_supports_command("print.motors_off"));

    // An existing control's refusal still tells the reason.
    reply("xyz_ctrl", "20043", R"("result":-19,"reason":"unsupported command")");
    CHECK(object.last_command_refusal == opcp_refusal_notice("print.xyz_ctrl", "unsupported command"));

    // A new session offers them again.
    object.start_status_session();
    CHECK(object.offers_command("print.motors_off"));
    CHECK(object.offers_command("print.emergency_stop"));
}

TEST_CASE("A failed emergency stop says that the printer may still be running", "[DeviceManager][OPCP]")
{
    CHECK(opcp_refusal_notice("print.emergency_stop", "ERROR STATE") ==
          "The emergency stop failed: ERROR STATE\nThe printer may still be running.");
    CHECK(opcp_refusal_notice("print.emergency_stop", "") == "The emergency stop failed. The printer may still be running.");
}

TEST_CASE("The Device tab offers Emergency stop and Motors off only where the printer's agent takes them", "[DeviceManager][OPCP]")
{
    struct Row
    {
        std::shared_ptr<IPrinterAgent> agent;
        bool                           offered;
    };
    const Row row = GENERATE(Row{std::make_shared<BBLPrinterAgent>(), false}, Row{std::make_shared<MoonrakerPrinterAgent>(""), true},
                             Row{std::make_shared<OrcaPrinterAgent>(""), true});

    ScopedAppConfig app_config;
    NetworkAgent    network(nullptr, row.agent);
    DeviceManager   manager{&network, false, &app_config.config};
    BBLocalMachine  machine;
    machine.dev_id        = "agent-controls-device";
    machine.dev_name      = "Agent controls device";
    machine.dev_ip        = "192.0.2.51";
    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    object->printer_agent_id = row.agent->get_agent_info().id;
    INFO(object->printer_agent_id);

    CHECK(object->offers_command("print.emergency_stop") == row.offered);
    CHECK(object->offers_command("print.motors_off") == row.offered);
    // Every one of them takes G-code, so the console stays.
    CHECK(object->offers_command("print.gcode_line"));
}

TEST_CASE("The console logs what it sent and a refusal, and ignores removed reply fields", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    using Origin          = DevConsoleEntry::Origin;
    const auto lines      = [&object] {
        std::vector<std::pair<Origin, std::string>> out;
        for (const DevConsoleEntry& entry : object.console().entries())
            out.emplace_back(entry.origin, entry.text);
        return out;
    };
    const auto send = [&]() {
        REQUIRE(object.command_console_gcode("M105\nG28") == 0);
        return rig.agent->published_message["print"]["sequence_id"].get<std::string>();
    };
    const auto reply = [&object](const std::string& sequence_id, const std::string& tail) {
        REQUIRE(object.parse_json("lan", R"({"print":{"command":"gcode_line","sequence_id":")" + sequence_id + R"(",)" + tail + "}}") ==
                0);
    };

    const std::string first = send();
    CHECK(lines() == std::vector<std::pair<Origin, std::string>>{{Origin::Sent, "M105\nG28"}});
    // OPCP no longer defines output, output_truncated or running in the reply; unknown fields are ignored.
    reply(first, R"("result":0,"output":["T:25.0 /0.0 B:25.1 /0.0","ok"],"output_truncated":true,"running":true)");
    CHECK(lines() == std::vector<std::pair<Origin, std::string>>{{Origin::Sent, "M105\nG28"}});
    // The request is answered: a second reply to it, and a reply to another client's script, log nothing.
    reply(first, R"("result":0,"output":["again"])");
    reply("31", R"("result":0,"output":["theirs"])");
    CHECK(object.console().total() == 1);

    const std::string second = send();
    reply(second, R"("result":0,"reason":"accepted")");
    CHECK(object.console().total() == 2);

    // A refusal shows in the log with the printer's reason, not as a notification.
    object.last_command_refusal.clear();
    const std::string third = send();
    reply(third, R"("result":-6020,"reason":"firmware not connected")");
    CHECK(object.console().entries().back().origin == Origin::Notice);
    CHECK(object.console().entries().back().level == DevConsoleEntry::Level::Error);
    CHECK(object.console().entries().back().text == GUI::into_u8(opcp_refusal_notice("print.gcode_line", "firmware not connected")));
    CHECK(object.last_command_refusal.empty());

    // A script the printer could not be sent says so.
    rig.agent->reply = -1;
    CHECK(object.command_console_gcode("M114") != 0);
    CHECK(object.console().entries().back().origin == Origin::Notice);
}

namespace {
// The console's entries as "<time> <text>", with "> " before a command, and without the time for an entry
// that only this app knows.
std::vector<std::string> console_texts(const MachineObject& object)
{
    using Origin = DevConsoleEntry::Origin;
    std::vector<std::string> out;
    for (const DevConsoleEntry& entry : object.console().entries()) {
        const bool listed = entry.origin != Origin::Sent && entry.origin != Origin::Notice;
        out.push_back((listed ? std::to_string(entry.time) + " " : "") + (entry.is_command() ? "> " : "") + entry.text);
    }
    return out;
}
using Texts = std::vector<std::string>;
} // namespace

TEST_CASE("The console shows a full snapshot's entries and then each diff's, with their level and source", "[DeviceManager][OPCP][Console]")
{
    using Origin = DevConsoleEntry::Origin;
    using Level  = DevConsoleEntry::Level;
    StatusRig      rig;
    MachineObject& object = *rig.object;

    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":1763020800120,"txt":"Printer is ready"}])");
    rig.report(1, R"("console":[{"t":1763020809480,"txt":"Must home axis first","lvl":"error"},)"
                  R"({"t":1763020809480,"txt":"filament sensor is off","lvl":"warning","src":"firmware"},)"
                  R"({"t":1763020821050,"txt":"timelapse saved","lvl":"info","src":"service"},)"
                  R"({"t":1763020821060,"txt":"a level of a later OPCP","lvl":"debug"},)"
                  R"({"t":1763020821070,"txt":"M105","src":"client"},)"
                  R"({"t":1763020821080,"txt":"a source of a later OPCP","src":"screen"}])");

    const std::deque<DevConsoleEntry> expected = {
        {Origin::Firmware, Level::Info, 1763020800120, "Printer is ready"},
        {Origin::Firmware, Level::Error, 1763020809480, "Must home axis first"},
        {Origin::Firmware, Level::Warning, 1763020809480, "filament sensor is off"},
        {Origin::Service, Level::Info, 1763020821050, "timelapse saved"},
        {Origin::Firmware, Level::Info, 1763020821060, "a level of a later OPCP"},
        {Origin::Client, Level::Info, 1763020821070, "M105"},
        {Origin::Firmware, Level::Info, 1763020821080, "a source of a later OPCP"},
    };
    CHECK((object.console().entries() == expected));
}

TEST_CASE("The console's entries stay out of the merged status, so a later diff does not print them again", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;

    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":1,"txt":"a"}])");
    CHECK_FALSE(object.print_json.merged()["print"].contains("console"));
    rig.report(1, R"("console":[{"t":2,"txt":"b"}])");
    CHECK_FALSE(object.print_json.merged()["print"].contains("console"));
    rig.report(1, R"("gcode_state":"RUNNING")");
    CHECK(console_texts(object) == Texts{"1 a", "2 b"});
}

TEST_CASE("A diff that carries state and an entry together has both read", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}) + R"(,"gcode_state":"RUNNING")");
    DevAmsTray* slot = object.GetFilaSystem()->GetAmsById("0")->GetTray("1");
    REQUIRE(slot != nullptr);
    slot->set_hold_count();

    rig.report(1, R"("gcode_state":"PAUSE","console":[{"t":3,"txt":"Print paused: error 07004021","lvl":"error"}])");
    CHECK(object.print_status == "PAUSE");
    CHECK(console_texts(object) == Texts{"3 Print paused: error 07004021"});
    CHECK_FALSE(object.print_json.merged()["print"].contains("console"));
    // It is a report of state, so it counts toward the hold on what the user just set.
    CHECK(slot->hold_count == HOLD_COUNT_MAX - 1);

    // The next change of state does not print the entry again.
    rig.report(1, R"("gcode_state":"RUNNING")");
    CHECK(object.print_status == "RUNNING");
    CHECK(object.console().total() == 1);
}

TEST_CASE("An entry of several lines keeps its line breaks, with one time, level and source", "[DeviceManager][OPCP][Console]")
{
    using Origin = DevConsoleEntry::Origin;
    using Level  = DevConsoleEntry::Level;
    StatusRig      rig;
    MachineObject& object = *rig.object;
    const std::string answer = R"({"t":1763020830300,"txt":"x: homed\ny: homed\nz: not homed"})";
    const std::string fault  = R"({"t":1763020830400,"txt":"MCU 'mcu' shutdown: Timer too close\n\nOnce the issue is corrected, restart","lvl":"error","src":"service"})";
    const std::deque<DevConsoleEntry> expected = {
        {Origin::Firmware, Level::Info, 1763020830300, "x: homed\ny: homed\nz: not homed"},
        {Origin::Service, Level::Error, 1763020830400, "MCU 'mcu' shutdown: Timer too close\n\nOnce the issue is corrected, restart"},
    };

    rig.report(0, R"("gcode_state":"IDLE")");
    rig.report(1, R"("console":[)" + answer + "]");
    rig.report(1, R"("console":[)" + fault + "]");
    CHECK((object.console().entries() == expected));
    CHECK(object.console().entries().front().line_count() == 3);
    CHECK(object.console().entries().back().line_count() == 3);

    // A full snapshot that repeats them finds them in the log.
    rig.report(0, R"("gcode_state":"IDLE","console":[)" + answer + "," + fault + "]");
    CHECK((object.console().entries() == expected));
    CHECK(object.console().total() == 2);
}

TEST_CASE("A full snapshot adds what is newer than the console's entries and leaves those as they are", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":10,"txt":"a"},{"t":20,"txt":"b"}])");
    REQUIRE(object.command_console_gcode("M114") == 0);
    rig.report(1, R"("console":[{"t":30,"txt":"c"},{"t":30,"txt":"d"}])");
    const std::size_t total  = object.console().total();
    const Texts       before = {"10 a", "20 b", "> M114", "30 c", "30 d"};
    REQUIRE(console_texts(object) == before);
    const auto with = [&before](const Texts& added) {
        Texts out = before;
        out.insert(out.end(), added.begin(), added.end());
        return out;
    };

    SECTION("nothing when it repeats them")
    {
        rig.report(0, R"("console":[{"t":20,"txt":"b"},{"t":30,"txt":"c"},{"t":30,"txt":"d"}])");
        CHECK(console_texts(object) == before);
        CHECK(object.console().total() == total);
    }
    SECTION("the entries missed while the connection was down")
    {
        rig.report(0, R"("console":[{"t":30,"txt":"d"},{"t":40,"txt":"e"},{"t":50,"txt":"f"}])");
        CHECK(console_texts(object) == with({"40 e", "50 f"}));
        CHECK(object.console().total() == total + 2);
        rig.report(1, R"("console":[{"t":60,"txt":"g"}])");
        CHECK(console_texts(object) == with({"40 e", "50 f", "60 g"}));
    }
    SECTION("also when it leaves out the console's last entry, as one too long for it")
    {
        rig.report(0, R"("console":[{"t":20,"txt":"b"},{"t":30,"txt":"c"}])");
        CHECK(console_texts(object) == before);
        rig.report(0, R"("console":[{"t":30,"txt":"c"},{"t":40,"txt":"e"}])");
        CHECK(console_texts(object) == with({"40 e"}));
    }
    SECTION("no entry from before one that the console has")
    {
        rig.report(0, R"("console":[{"t":8,"txt":"older"},{"t":10,"txt":"a"},{"t":30,"txt":"c"},{"t":30,"txt":"lost"},{"t":30,"txt":"d"}])");
        CHECK(console_texts(object) == before);
        CHECK(object.console().total() == total);
    }
    SECTION("an entry that differs only in its level or source")
    {
        rig.report(0, R"("console":[{"t":30,"txt":"d"},{"t":30,"txt":"d","lvl":"error"},{"t":30,"txt":"d","src":"service"}])");
        CHECK(console_texts(object) == with({"30 d", "30 d"}));
    }
    SECTION("all of it after the printer's service restarted with an empty console")
    {
        rig.report(0, R"("gcode_state":"IDLE")");
        CHECK(console_texts(object) == before);
        // It shares no entry with the log, and its clock may be behind the one before the restart.
        rig.report(0, R"("console":[{"t":15,"txt":"started"},{"t":60,"txt":"ready"}])");
        CHECK(console_texts(object) == with({"15 started", "60 ready"}));
        rig.report(0, R"("console":[{"t":15,"txt":"started"},{"t":60,"txt":"ready"},{"t":61,"txt":"next"}])");
        CHECK(console_texts(object) == with({"15 started", "60 ready", "61 next"}));
    }
    SECTION("nothing when it has no console, and the next diff adds to them")
    {
        rig.report(0, R"("gcode_state":"RUNNING")");
        CHECK(object.print_status == "RUNNING");
        CHECK(console_texts(object) == before);
        rig.report(1, R"("console":[{"t":40,"txt":"e"}])");
        CHECK(console_texts(object) == with({"40 e"}));
    }
}

TEST_CASE("A command that another client sent shows as a command, in the printer's order", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":10,"txt":"M140 S60","src":"client"}])");
    REQUIRE(object.command_console_gcode("M114") == 0);
    rig.report(1, R"("console":[{"t":20,"txt":"HOMED_AXES","src":"client"},{"t":21,"txt":"x: homed\ny: homed"}])");
    CHECK(console_texts(object) == Texts{"10 > M140 S60", "> M114", "20 > HOMED_AXES", "21 x: homed\ny: homed"});

    // A full snapshot finds it in the log as it does any other entry.
    rig.report(0, R"("console":[{"t":10,"txt":"M140 S60","src":"client"},{"t":20,"txt":"HOMED_AXES","src":"client"}])");
    CHECK(console_texts(object) == Texts{"10 > M140 S60", "> M114", "20 > HOMED_AXES", "21 x: homed\ny: homed"});
    CHECK(object.console().total() == 4);
}

TEST_CASE("A command sent from the console shows once, where it was sent, when the printer lists it", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":10,"txt":"a"}])");
    const auto send = [&object](const char* script) { REQUIRE(object.command_console_gcode(script) == 0); };

    SECTION("with its answer behind it")
    {
        send("M114");
        REQUIRE(console_texts(object) == Texts{"10 a", "> M114"});
        rig.report(1, R"("console":[{"t":20,"txt":"M114","src":"client"},{"t":21,"txt":"X:0.000"}])");
        CHECK(console_texts(object) == Texts{"10 a", "20 > M114", "21 X:0.000"});
        CHECK(object.console().total() == 3);

        // It is the printer's entry from then on: a full snapshot repeats it, and the same command again is another one.
        rig.report(0, R"("console":[{"t":10,"txt":"a"},{"t":20,"txt":"M114","src":"client"}])");
        CHECK(object.console().total() == 3);
        rig.report(1, R"("console":[{"t":30,"txt":"M114","src":"client"}])");
        CHECK(console_texts(object) == Texts{"10 a", "20 > M114", "21 X:0.000", "30 > M114"});
    }
    SECTION("a script of several lines as the one entry it is")
    {
        send("G28\r\n\r\nM114\n");
        REQUIRE(console_texts(object) == Texts{"10 a", "> G28\nM114"});
        rig.report(1, R"("console":[{"t":20,"txt":"G28\nM114","src":"client"}])");
        CHECK(console_texts(object) == Texts{"10 a", "20 > G28\nM114"});
    }
    SECTION("before what the printer printed in the meantime")
    {
        send("M114");
        rig.report(1, R"("console":[{"t":19,"txt":"b"},{"t":20,"txt":"M114","src":"client"},{"t":21,"txt":"X:0.000"}])");
        CHECK(console_texts(object) == Texts{"10 a", "20 > M114", "19 b", "21 X:0.000"});
    }
    SECTION("each of two equal ones for itself")
    {
        send("M114");
        send("M114");
        rig.report(1, R"("console":[{"t":20,"txt":"M114","src":"client"},{"t":21,"txt":"X:0.000"}])");
        CHECK(object.console().total() == 4);
        rig.report(1, R"("console":[{"t":22,"txt":"M114","src":"client"},{"t":23,"txt":"X:0.000"}])");
        CHECK(object.console().total() == 5);
        rig.report(1, R"("console":[{"t":24,"txt":"M114","src":"client"}])");
        CHECK(object.console().total() == 6);
    }
    SECTION("also after an equal one that the printer never listed")
    {
        send("M114");
        rig.report(1, R"("console":[{"t":20,"txt":"b"}])");
        send("M114");
        rig.report(1, R"("console":[{"t":30,"txt":"M114","src":"client"}])");
        CHECK(console_texts(object) == Texts{"10 a", "> M114", "20 b", "30 > M114"});
    }
}

TEST_CASE("A command that comes back only in a full snapshot shows once", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":10,"txt":"a"}])");
    REQUIRE(object.command_console_gcode("M114") == 0);

    SECTION("with its answer behind it")
    {
        rig.report(0, R"("console":[{"t":10,"txt":"a"},{"t":20,"txt":"M114","src":"client"},{"t":21,"txt":"X:0.000"}])");
        CHECK(console_texts(object) == Texts{"10 a", "20 > M114", "21 X:0.000"});
        CHECK(object.console().total() == 3);
    }
    SECTION("not for an equal one from before it was sent")
    {
        rig.report(0, R"("console":[{"t":5,"txt":"M114","src":"client"},{"t":10,"txt":"a"}])");
        CHECK(console_texts(object) == Texts{"10 a", "> M114"});
        rig.report(1, R"("console":[{"t":20,"txt":"M114","src":"client"}])");
        CHECK(console_texts(object) == Texts{"10 a", "20 > M114"});
    }
    SECTION("both of two equal ones")
    {
        REQUIRE(object.command_console_gcode("M114") == 0);
        rig.report(0, R"("console":[{"t":10,"txt":"a"},{"t":20,"txt":"M114","src":"client"},{"t":20,"txt":"M114","src":"client"}])");
        CHECK(console_texts(object) == Texts{"10 a", "20 > M114", "20 > M114"});
        CHECK(object.console().total() == 3);
    }
}

TEST_CASE("A command that the printer does not list stays where it was sent", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE")");
    REQUIRE(object.command_console_gcode("M114") == 0);

    SECTION("when the printer reports no commands")
    {
        rig.report(1, R"("console":[{"t":20,"txt":"X:0.000"}])");
        rig.report(0, R"("console":[{"t":20,"txt":"X:0.000"}])");
        CHECK(console_texts(object) == Texts{"> M114", "20 X:0.000"});
    }
    SECTION("when it lists others, or prints the same text")
    {
        rig.report(1, R"("console":[{"t":20,"txt":"M115","src":"client"},{"t":21,"txt":"M114"},{"t":22,"txt":"M114","src":"service"}])");
        CHECK(console_texts(object) == Texts{"> M114", "20 > M115", "21 M114", "22 M114"});
    }
    SECTION("after the printer refused it, beside its reason")
    {
        const std::string id = rig.agent->published_message["print"]["sequence_id"].get<std::string>();
        REQUIRE(object.parse_json("lan", R"({"print":{"command":"gcode_line","sequence_id":")" + id +
                                             R"(","result":-6020,"reason":"firmware not connected"}})") == 0);
        const std::string notice = GUI::into_u8(opcp_refusal_notice("print.gcode_line", "firmware not connected"));
        REQUIRE(console_texts(object) == Texts{"> M114", notice});
        rig.report(1, R"("console":[{"t":20,"txt":"M114","src":"client"}])");
        CHECK(console_texts(object) == Texts{"> M114", notice, "20 > M114"});
    }
    SECTION("when it never went out")
    {
        rig.agent->reply = -1;
        REQUIRE(object.command_console_gcode("M115") != 0);
        const Texts before = console_texts(object);
        REQUIRE(before.size() == 3);
        rig.report(1, R"("console":[{"t":20,"txt":"M115","src":"client"}])");
        CHECK(console_texts(object) == Texts{before[0], before[1], before[2], "20 > M115"});
    }
}

TEST_CASE("Console entries before a session's first full snapshot wait for it and ask for none", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.set_online_state(false);
    rig.agent->sent.clear();

    rig.report(1, R"("console":[{"t":3,"txt":"c"}])");
    CHECK(console_texts(object).empty());
    CHECK(rig.agent->sent.empty());
    // It is a sign of life, and no state: the printer is online and its state still to come.
    CHECK(object.is_online());
    CHECK(object.m_push_count == 0);

    // A diff of state still has no base, and an entry beside it waits too.
    CHECK(object.parse_json("lan", R"({"print":{"command":"push_status","msg":1,"gcode_state":"IDLE","console":[{"t":4,"txt":"d"}]}})") == -1);
    REQUIRE(rig.agent->sent.size() == 1);
    CHECK(rig.agent->published_message["pushing"]["command"] == "pushall");
    CHECK(console_texts(object).empty());

    // The snapshot has them, after those from before the session.
    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":2,"txt":"b"},{"t":3,"txt":"c"},{"t":4,"txt":"d"}])");
    CHECK(console_texts(object) == Texts{"2 b", "3 c", "4 d"});

    // The same in the next session: an early diff does not hide what was missed before it.
    object.start_status_session();
    rig.report(1, R"("console":[{"t":7,"txt":"g"}])");
    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":4,"txt":"d"},{"t":5,"txt":"e"},{"t":6,"txt":"f"},{"t":7,"txt":"g"}])");
    CHECK(console_texts(object) == Texts{"2 b", "3 c", "4 d", "5 e", "6 f", "7 g"});
}

TEST_CASE("A diff that holds only console entries uses up no hold on what the user just set", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{0, 4}}) +
                      R"(,"ipcam":{"timelapse":"disable","resolution":"720p"},"upgrade_state":{"status":"IDLE"})");
    DevAmsTray* slot = object.GetFilaSystem()->GetAmsById("0")->GetTray("1");
    REQUIRE(slot != nullptr);
    slot->set_hold_count();
    object.camera_timelapse_hold_count  = HOLD_COUNT_CAMERA;
    object.camera_resolution_hold_count = HOLD_COUNT_CAMERA;
    object.upgrade_display_hold_count   = HOLD_COUNT_MAX;
    const int reports                   = object.m_push_count;

    for (int i = 0; i < 10; ++i)
        rig.report(1, R"("console":[{"t":)" + std::to_string(i) + R"(,"txt":"B:39.7 /80.0 T0:36.1 /270.0"}])");
    CHECK(slot->hold_count == HOLD_COUNT_MAX);
    CHECK(object.camera_timelapse_hold_count == HOLD_COUNT_CAMERA);
    CHECK(object.camera_resolution_hold_count == HOLD_COUNT_CAMERA);
    CHECK(object.upgrade_display_hold_count == HOLD_COUNT_MAX);
    CHECK(object.m_push_count == reports);
    CHECK(object.console().total() == 10);

    // A report of state counts as before.
    rig.report(1, R"("nozzle_temper":25.6)");
    CHECK(slot->hold_count == HOLD_COUNT_MAX - 1);
}

TEST_CASE("The console takes no entries from a report that is neither a full snapshot nor a diff", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE","console":[{"t":1,"txt":"first"}])");

    // 4294967296 and 4294967297 become 0 and 1 when they are cut to 32 bits.
    const std::string msg = GENERATE("2", "-1", "4294967296", "4294967297", R"("0")", "null", "1.0");
    CAPTURE(msg);
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","msg":)" + msg +
                                         R"(,"console":[{"t":2,"txt":"second"}]}})") == 0);
    CHECK(console_texts(object) == Texts{"1 first"});
}

TEST_CASE("The console leaves out what is no entry and keeps each entry whole", "[DeviceManager][OPCP][Console]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("console":["text",{"t":1},{"txt":"no time"},{"t":"2","txt":"time as text"},{"t":-1,"txt":"before 1970"},)"
                  R"({"t":3,"txt":7},{"t":4,"txt":"kept","lvl":2,"src":[]},{"t":5,"txt":"a\tb\r\u001b\u007f\u0000c"},{"t":6,"txt":"<b>bold</b> & 100%"}])");
    CHECK(console_texts(object) == Texts{"4 kept", "5 a\tb    c", "6 <b>bold</b> & 100%"});

    for (const char* console : {"null", "{}", "\"text\"", "[]"}) {
        CAPTURE(console);
        rig.report(1, std::string(R"("console":)") + console);
        rig.report(0, std::string(R"("console":)") + console);
        CHECK(object.console().total() == 3);
    }
}

TEST_CASE("The console keeps a bounded number of lines and counts those it dropped", "[DeviceManager][OPCP][Console]")
{
    DevConsole console;
    json       lines = json::array();
    for (std::size_t i = 0; i < DevConsole::MAX_LINES + 5; ++i)
        lines.push_back({{"t", i}, {"txt", "line " + std::to_string(i)}});
    console.read_report(lines, false);
    CHECK(console.entries().size() == DevConsole::MAX_LINES);
    CHECK(console.entries().front().text == "line 5");
    CHECK(console.total() == DevConsole::MAX_LINES + 5);

    console.add_sent(1, "M105");
    CHECK(console.entries().size() == DevConsole::MAX_LINES);
    CHECK(console.entries().front().text == "line 6");
}

TEST_CASE("The console keeps the latest entries that make up its number of lines, each of them whole", "[DeviceManager][OPCP][Console]")
{
    const auto entry = [](std::size_t time, std::size_t lines) {
        std::string text = "line";
        for (std::size_t i = 1; i < lines; ++i)
            text += "\nline";
        return json{{"t", time}, {"txt", text}};
    };
    const std::size_t fitting = (DevConsole::MAX_LINES + 2) / 3;
    DevConsole        console;
    for (std::size_t i = 0; i < fitting + 10; ++i)
        console.read_report(json::array({entry(i, 3)}), false);
    CHECK(console.entries().size() == fitting);
    CHECK(console.entries().front().time == 10);
    CHECK(console.entries().front().line_count() == 3);
    CHECK(console.total() == fitting + 10);

    // An entry longer than that stays until as many lines follow it.
    console.read_report(json::array({entry(9999, DevConsole::MAX_LINES + 5)}), false);
    REQUIRE(console.entries().size() == 1);
    console.add_sent(1, "M105");
    REQUIRE(console.entries().size() == 2);
    CHECK(console.entries().front().line_count() == DevConsole::MAX_LINES + 5);
}

TEST_CASE("A full snapshot does not bring back what the console dropped for its length", "[DeviceManager][OPCP][Console]")
{
    DevConsole console;
    json       printed = json::array();
    for (std::size_t i = 0; i < 2 * DevConsole::MAX_LINES; ++i)
        printed.push_back({{"t", i}, {"txt", "line"}});
    console.read_report(printed, false);
    REQUIRE(console.entries().size() == DevConsole::MAX_LINES);
    console.read_report(printed, true);
    CHECK(console.entries().size() == DevConsole::MAX_LINES);
    CHECK(console.entries().front().time == std::int64_t(DevConsole::MAX_LINES));
    CHECK(console.total() == 2 * DevConsole::MAX_LINES);
}

TEST_CASE("Clearing the console hides earlier entries but keeps them for a full snapshot", "[DeviceManager][OPCP][Console]")
{
    DevConsole console;
    console.read_report(json::array({json{{"t", 1}, {"txt", "first"}}, json{{"t", 2}, {"txt", "second"}}}), false);
    REQUIRE(console.total() == 2);

    console.clear();
    CHECK(console.visible_from() == 2);
    console.read_report(json::array({json{{"t", 3}, {"txt", "third"}}}), false);
    CHECK(console.visible_from() == 2);
    CHECK(console.total() == 3);

    // A full snapshot repeating the hidden entries adds none of them again.
    console.read_report(json::array({json{{"t", 1}, {"txt", "first"}}, json{{"t", 2}, {"txt", "second"}},
                                     json{{"t", 3}, {"txt", "third"}}}),
                        true);
    CHECK(console.total() == 3);
}

TEST_CASE("The console knows a temperature report by the start of each of its lines", "[DeviceManager][OPCP][Console]")
{
    using Origin = DevConsoleEntry::Origin;
    using Level  = DevConsoleEntry::Level;
    const auto report = [](const std::string& text, Origin origin = Origin::Firmware, Level level = Level::Info) {
        return DevConsoleEntry{origin, level, 0, text}.is_temperature_report();
    };
    for (const char* text : {"B:24.5 /0.0 T0:25.4 /0.0", "T:25.0 /0.0 B:25.1 /0.0", "T12:210.1 /210.0", "C:41.0 /45.0", "T0:-3.1 /0.0",
                             "T0:25.4 /0.0\nT1:25.1 /0.0\nB:24.5 /0.0"}) {
        CAPTURE(text);
        CHECK(report(text));
    }
    for (const char* text : {"", "B", "B:", "T0", "X:0.000 Y:0.000 Z:0.000 E:0.000", "BL-Touch: 3", "Code:QDE_004_013", "T0: ready", "TMC:1",
                             "B:24.5 /0.0\nheater_bed: ready", "Heaters\nB:24.5 /0.0", "B:24.5 /0.0\n"}) {
        CAPTURE(text);
        CHECK_FALSE(report(text));
    }
    // An error is never taken for a report, and neither is a command.
    CHECK_FALSE(report("B:24.5 /0.0", Origin::Firmware, Level::Error));
    CHECK_FALSE(report("T0:1", Origin::Sent));
    CHECK_FALSE(report("T0:1", Origin::Client));
}

TEST_CASE("OPCP extension names, actions and system.ext_cmd follow the protocol", "[DeviceManager][OPCP]")
{
    for (const char* name : {"acme", "my_ext_a", "my-ext-a", "orcasonar.timelapse", "3dlabs"}) {
        INFO(name);
        CHECK(OPCP::extension_identifier_valid(name));
    }
    for (const char* name : {"", " ", "My_Ext", "my ext", "_ext", "ext/a", "ext\nb"}) {
        INFO(name);
        CHECK_FALSE(OPCP::extension_identifier_valid(name));
    }

    CHECK(OPCP::system::ext_cmd(20031, "acme", "purge_nozzle", {{"length_mm", 40}}) ==
          json::parse(R"({"system":{"command":"ext_cmd","sequence_id":"20031","extension":{"length_mm":40,"name":"acme","action":"purge_nozzle"}}})"));
    // Parameters cannot replace the reserved name and action.
    CHECK(OPCP::system::ext_cmd(20031, "acme", "purge_nozzle",
                                 {{"name", "other"}, {"action", "other"}, {"length_mm", 40}}) ==
          json::parse(R"({"system":{"command":"ext_cmd","sequence_id":"20031","extension":{"length_mm":40,"name":"acme","action":"purge_nozzle"}}})"));
}

TEST_CASE("An OPCP printer keeps extension capabilities and state by name, and drops one its manifest no longer lists",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    CHECK(object.opcp_extension_names().empty());
    CHECK_FALSE(object.opcp_extension_state("acme"));

    // Extensions are at the top level of the manifest, beside capabilities, not inside it.
    rig.manifest_fields(R"("capabilities":{"flags":{"support_send_to_sd":true},"extensions":{"nested":{}}},"extensions":{"acme":{"format":"acme.v1","custom_capabilities":{"support_purge_nozzle":true,"purge_length_max_mm":100}},"spool_scale":{}})");
    CHECK(object.opcp_extension_names() == std::vector<std::string>{"acme", "spool_scale"});
    REQUIRE(object.opcp_extension_capabilities("acme"));
    CHECK((*object.opcp_extension_capabilities("acme"))["format"] == "acme.v1");
    CHECK_FALSE(object.opcp_extension_capabilities("nested"));
    CHECK_FALSE(object.opcp_extension_state("acme"));

    // The full snapshot carries each extension's live state under its name.
    rig.report(0, R"("extensions":{"acme":{"filter_hours":118,"purged_mm":0},"spool_scale":{"weight_g":812}})");
    REQUIRE(object.opcp_extension_state("acme"));
    CHECK((*object.opcp_extension_state("acme"))["filter_hours"] == 118);
    CHECK((*object.opcp_extension_state("spool_scale"))["weight_g"] == 812);

    // A diff merges one key of one extension and keeps the rest.
    rig.report(1, R"("extensions":{"acme":{"purged_mm":40}})");
    CHECK((*object.opcp_extension_state("acme"))["filter_hours"] == 118);
    CHECK((*object.opcp_extension_state("acme"))["purged_mm"] == 40);
    CHECK((*object.opcp_extension_state("spool_scale"))["weight_g"] == 812);

    // An unrelated diff changes no extension state.
    rig.report(1, R"("nozzle_temper":25.6)");
    CHECK((*object.opcp_extension_state("acme"))["purged_mm"] == 40);

    // Replies and pending requests belong to the manifest: a removed extension loses both, and
    // a late reply for it is ignored.
    CHECK(object.command_opcp_extension("spool_scale", "weigh") == 0);
    const std::string weighed_id = rig.agent->published_message["system"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"ext_cmd","sequence_id":")" + weighed_id +
                                              R"(","result":0,"extension":{"name":"spool_scale","action":"weigh","weight_g":812}}})") == 0);
    REQUIRE(object.opcp_extension_reply("spool_scale"));
    CHECK(object.command_opcp_extension("spool_scale", "tare") == 0);
    const std::string tare_id = rig.agent->published_message["system"]["sequence_id"];

    // The manifest lists every extension: a pushed manifest without spool_scale drops its state,
    // replies and pending requests, and a later diff does not bring it back.
    rig.manifest_fields(R"("capabilities":{"flags":{"support_send_to_sd":true}},"extensions":{"acme":{"format":"acme.v1"}})");
    CHECK(object.opcp_extension_names() == std::vector<std::string>{"acme"});
    CHECK_FALSE(object.opcp_extension_capabilities("spool_scale"));
    CHECK_FALSE(object.opcp_extension_state("spool_scale"));
    CHECK_FALSE(object.opcp_extension_reply("spool_scale"));
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"ext_cmd","sequence_id":")" + tare_id +
                                              R"(","result":0,"extension":{"name":"spool_scale","action":"tare"}}})") == 0);
    CHECK_FALSE(object.opcp_extension_reply("spool_scale"));
    rig.report(1, R"("extensions":{"acme":{"filter_hours":119}})");
    CHECK(object.opcp_extension_state("spool_scale") == std::nullopt);
    CHECK((*object.opcp_extension_state("acme"))["purged_mm"] == 40);

    // A later full snapshot replaces the state: keys it leaves out are gone.
    rig.report(0, R"("extensions":{"acme":{"filter_hours":120}})");
    CHECK((*object.opcp_extension_state("acme"))["filter_hours"] == 120);
    CHECK_FALSE((*object.opcp_extension_state("acme")).contains("purged_mm"));

    // A failed manifest changes nothing, and a manifest with no extensions drops every extension.
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"20005","result":-1,"reason":"not ready"}})") == 0);
    CHECK(object.opcp_extension_names() == std::vector<std::string>{"acme"});
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_capabilities","sequence_id":"20006","result":0}})") == 0);
    CHECK(object.opcp_extension_names().empty());
    CHECK_FALSE(object.opcp_extension_state("acme"));

    // A new status session drops the extension list and state; the next manifest brings them back.
    rig.manifest_fields(R"("capabilities":{"flags":{}},"extensions":{"acme":{}})");
    rig.report(0, R"("extensions":{"acme":{"filter_hours":12}})");
    REQUIRE(object.opcp_extension_state("acme"));
    object.start_status_session();
    CHECK(object.opcp_extension_names().empty());
    CHECK_FALSE(object.opcp_extension_state("acme"));

    // A report parsed with key_field_only still keeps the extension state in step with the status
    // document, so a later normal diff merges instead of being dropped.
    rig.manifest_fields(R"("capabilities":{"flags":{}},"extensions":{"acme":{}})");
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"push_status","msg":0,"sequence_id":"31001","extensions":{"acme":{"filter_hours":5}}}})", true) == 0);
    rig.report(1, R"("extensions":{"acme":{"purged_mm":1}})");
    REQUIRE(object.opcp_extension_state("acme"));
    CHECK((*object.opcp_extension_state("acme"))["filter_hours"] == 5);
    CHECK((*object.opcp_extension_state("acme"))["purged_mm"] == 1);
}

TEST_CASE("An OPCP extension command is sent only under the manifest and its reply stays separate from state",
          "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;

    CHECK(object.command_opcp_extension("acme", "purge_nozzle") == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(rig.agent->published_message.is_null());

    rig.manifest_fields(R"("capabilities":{"flags":{"support_send_to_sd":true}},"extensions":{"acme":{"format":"acme.v1"},"spool_scale":{}})");
    CHECK(object.command_opcp_extension("acme", "purge_nozzle", {{"length_mm", 40}}) == 0);
    const json request = rig.agent->published_message;
    CHECK(request["system"]["command"] == "ext_cmd");
    CHECK(request["system"]["sequence_id"].is_string());
    CHECK(request["system"]["extension"]["name"] == "acme");
    CHECK(request["system"]["extension"]["action"] == "purge_nozzle");
    CHECK(request["system"]["extension"]["length_mm"] == 40);
    const std::string sequence_id = request["system"]["sequence_id"];

    // Invalid names, actions and parameters never send; an unlisted extension is refused.
    rig.agent->published_message = json();
    CHECK(object.command_opcp_extension("Acme", "purge_nozzle") == -1);
    CHECK(object.command_opcp_extension("acme", "Purge") == -1);
    CHECK(object.command_opcp_extension("acme", "purge_nozzle", json::array()) == -1);
    CHECK(object.command_opcp_extension("other", "purge_nozzle") == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(rig.agent->published_message.is_null());

    // The reply repeats name and action and carries the extension's own fields, which are not state.
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"ext_cmd","sequence_id":")" + sequence_id +
                                              R"(","result":0,"extension":{"name":"acme","action":"purge_nozzle","purged_mm":40}}})") == 0);
    REQUIRE(object.opcp_extension_reply("acme"));
    CHECK(object.opcp_extension_reply("acme")->ok);
    CHECK(object.opcp_extension_reply("acme")->result == 0);
    CHECK(object.opcp_extension_reply("acme")->action == "purge_nozzle");
    CHECK((*object.opcp_extension_reply("acme")).extension["purged_mm"] == 40);
    CHECK_FALSE(object.opcp_extension_state("acme"));

    // A refusal is recorded with its reason and leaves the state alone.
    CHECK(object.command_opcp_extension("acme", "wipe_plate") == 0);
    const std::string refused_id = rig.agent->published_message["system"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"ext_cmd","sequence_id":")" + refused_id +
                                              R"(","result":-19,"reason":"unknown action","extension":{"name":"acme","action":"wipe_plate"}}})") == 0);
    REQUIRE(object.opcp_extension_reply("acme"));
    CHECK_FALSE(object.opcp_extension_reply("acme")->ok);
    CHECK(object.opcp_extension_reply("acme")->result == -19);
    CHECK(object.opcp_extension_reply("acme")->reason == "unknown action");
    CHECK_FALSE(object.opcp_extension_state("acme"));
    CHECK_FALSE(object.last_command_refusal.empty());

    // A reply that echoes garbage is still filed under the pending request's extension and action.
    CHECK(object.command_opcp_extension("acme", "purge_nozzle") == 0);
    const std::string malformed_echo_id = rig.agent->published_message["system"]["sequence_id"];
    REQUIRE(object.parse_json("lan", R"({"system":{"command":"ext_cmd","sequence_id":")" + malformed_echo_id +
                                              R"(","result":0,"extension":{"name":"Bad Name","action":"Bad Action","purged_mm":41}}})") == 0);
    REQUIRE(object.opcp_extension_reply("acme"));
    CHECK(object.opcp_extension_reply("acme")->ok);
    CHECK(object.opcp_extension_reply("acme")->name == "acme");
    CHECK(object.opcp_extension_reply("acme")->action == "purge_nozzle");
    CHECK((*object.opcp_extension_reply("acme")).extension["purged_mm"] == 41);
}

TEST_CASE("An OPCP lamp switch sets chamber_light2 only when the printer lists it", "[DeviceManager][OPCP]")
{
    const auto lit_nodes = [](StatusRig& rig) {
        rig.agent->sent.clear();
        rig.object->GetLamp()->CtrlSetChamberLight(DevLamp::LIGHT_EFFECT_ON);
        std::vector<std::string> nodes;
        for (const auto& [qos, message] : rig.agent->sent)
            nodes.push_back(json::parse(message)["system"]["led_node"]);
        return nodes;
    };
    StatusRig opcp;
    opcp.report(0, R"("lights_report":[{"node":"chamber_light","mode":"off"}])");
    CHECK(lit_nodes(opcp) == std::vector<std::string>{"chamber_light"});
    opcp.report(1, R"("lights_report":[{"node":"chamber_light","mode":"off"},{"node":"chamber_light2","mode":"off"}])");
    CHECK(opcp.object->GetLamp()->IsChamberLight2Listed());
    CHECK(lit_nodes(opcp) == std::vector<std::string>{"chamber_light", "chamber_light2"});
}

TEST_CASE("A slot is checked against the extruder the preset's physical_extruder_map gives its tool", "[DevFilaBlacklist]")
{
    // A printer preset that keeps physical_extruder_map at its default describes one extruder.
    const DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    const auto* map = config.option<ConfigOptionInts>("physical_extruder_map");
    REQUIRE(map != nullptr);
    CHECK(DevFilaBlacklist::preset_extruder_index(map->values, 0) == 0);
    // A tool outside the map is checked against no extruder, T3's included, so PLA is accepted.
    for (const int tool : {1, 3, 8})
        CHECK_FALSE(DevFilaBlacklist::preset_extruder_index(map->values, tool).has_value());

    // A two-nozzle printer maps each tool to its extruder: tool 0 is extruder 1 on an H2D.
    const std::vector<int> two_nozzles{1, 0};
    CHECK(DevFilaBlacklist::preset_extruder_index(two_nozzles, 0) == 1);
    CHECK(DevFilaBlacklist::preset_extruder_index(two_nozzles, 1) == 0);
    // A tool outside the map never shifts the mask.
    CHECK_FALSE(DevFilaBlacklist::preset_extruder_index(two_nozzles, 3).has_value());
    CHECK_FALSE(DevFilaBlacklist::preset_extruder_index(two_nozzles, -1).has_value());
}

TEST_CASE("An OPCP printer's update state offers a forced update and reads consistency_request additively", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("upgrade_state":{"status":"IDLE","new_version_state":1,"force_upgrade":true,"consistency_request":true})");
    CHECK(object.upgrade_new_version);
    CHECK(object.upgrade_force_upgrade);
    // consistency_request is parsed additively when present.
    CHECK(object.upgrade_consistency_request);
}

TEST_CASE("A Bambu printer that asks for a firmware repair takes the confirmation", "[DeviceManager][integration]")
{
    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    const std::string      dev_id = rig.object->get_dev_id();
    // A Bambu report, through its agent's conversion, into the device model.
    const auto report = [&](const json& upgrade_state) {
        const json message{{"print", {{"command", "push_status"}, {"msg", 0}, {"sequence_id", "1"}, {"upgrade_state", upgrade_state}}}};
        const auto result = bbl.ingest_opcp(dev_id, "lan", message.dump());
        REQUIRE(result.status == 0);
        for (const std::string& envelope : result.envelopes)
            REQUIRE(rig.object->parse_json("lan", envelope) == 0);
    };

    // A firmware that never names the request takes no confirmation.
    report({{"status", "IDLE"}});
    CHECK(rig.object->command_consistency_upgrade_confirm() == -1);

    report({{"status", "IDLE"}, {"consistency_request", true}});
    CHECK(rig.object->upgrade_consistency_request);
    REQUIRE(rig.object->command_consistency_upgrade_confirm() == 0);
    // The agent sends it on in the form a Bambu printer reads.
    std::string payload = rig.agent->last_message;
    CHECK(bbl.prepare_outgoing_payload(dev_id, payload) >= 0);
    CHECK(json::parse(payload).at("upgrade").at("command") == "consistency_confirm");
}

TEST_CASE("A Bambu printer's lamp switch leaves its work light alone", "[DeviceManager][BBLPrinterAgent]")
{
    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    ingest_bambu_status(rig, bbl, R"("lights_report":[{"node":"chamber_light","mode":"on"},{"node":"chamber_light2","mode":"on"},
                                                      {"node":"work_light","mode":"flashing"}])");
    CHECK(rig.object->GetLamp()->IsChamberLightOn());

    rig.agent->sent.clear();
    rig.object->GetLamp()->CtrlSetChamberLight(DevLamp::LIGHT_EFFECT_OFF);
    std::vector<std::string> nodes;
    for (const auto& [qos, message] : rig.agent->sent)
        nodes.push_back(json::parse(message)["system"]["led_node"]);
    CHECK(nodes == std::vector<std::string>{"chamber_light", "chamber_light2"});

    // A printer that lists only its work light has no lamp to switch.
    ingest_bambu_status(rig, bbl, R"("lights_report":[{"node":"work_light","mode":"flashing"}])");
    CHECK_FALSE(rig.object->GetLamp()->IsChamberLightListed());
}

TEST_CASE("A Bambu printer with refined detectors offers its spaghetti detector as reported", "[DeviceManager][BBLPrinterAgent]")
{
    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    MachineObject&         object = *rig.object;
    // fun bits 42 to 45 are the spaghetti, pile-up, clumping and air-print detectors. xcam.cfg holds the
    // spaghetti detector's state in bit 7 and its sensitivity in bits 8 and 9; the named fields beside it are
    // the older AI monitoring's and may differ.
    const auto report = [&](const char* fun, unsigned xcam_cfg) {
        ingest_bambu_status(rig, bbl, R"("cfg":"0","fun":")" + std::string(fun) + R"(","aux":"0","stat":"0","xcam":{"printing_monitor":true,
                                          "spaghetti_detector":true,"halt_print_sensitivity":"medium","cfg":)" +
                                          std::to_string(xcam_cfg) + "}");
    };

    report("3C0000000000", (1u << 7) | (2u << 8));
    CHECK(object.is_support_spaghetti_detection);
    CHECK(object.xcam_disable_ai_detection_display);
    CHECK(object.xcam_spaghetti_detection);
    CHECK(object.xcam_spaghetti_detection_sensitivity == "high");

    report("3C0000000000", 0);
    CHECK_FALSE(object.xcam_spaghetti_detection);
    CHECK(object.xcam_spaghetti_detection_sensitivity == "low");

    // A change holds against the status for a moment, and then the printer's own state shows again.
    REQUIRE(object.command_xcam_control_spaghetti_detection(true, "high") == 0);
    report("3C0000000000", 0);
    CHECK(object.xcam_spaghetti_detection);
    CHECK(object.xcam_spaghetti_detection_sensitivity == "high");
    object.xcam_ai_monitoring_hold_start = 0;
    report("3C0000000000", 1u << 7);
    CHECK(object.xcam_spaghetti_detection);
    CHECK(object.xcam_spaghetti_detection_sensitivity == "low");

    // The spaghetti detector is offered without the others.
    report("40000000000", 1u << 7);
    CHECK(object.is_support_spaghetti_detection);
    CHECK(object.xcam_disable_ai_detection_display);

    report("380000000000", 1u << 7);
    CHECK_FALSE(object.is_support_spaghetti_detection);
}

TEST_CASE("A Bambu printer's AI monitoring switch follows its model file and the detectors it reports", "[DeviceManager][BBLPrinterAgent]")
{
    struct Case
    {
        const char* model;
        const char* firmware;
        const char* fields;
        bool        ai_monitoring;
        bool        spaghetti;
    };
    // Every one of these reports printing_monitor, also the printers without AI monitoring. fun bit 42 is the
    // spaghetti detector of the newer firmware, which reports xcam.cfg and has no AI monitoring switch.
    const Case c = GENERATE(
        Case{"BL-P001", "01.09.00.01", R"("fun":"0","xcam":{"printing_monitor":true,"spaghetti_detector":true})", true, false},
        Case{"BL-P001", "01.01.00.00", R"("fun":"0","xcam":{"printing_monitor":true,"spaghetti_detector":true})", false, false},
        Case{"C12", "01.04.02.00", R"("xcam":{"printing_monitor":true,"spaghetti_detector":true})", false, false},
        Case{"O1D", "01.01.02.08", R"("fun":"41AFFF9CFF","xcam":{"printing_monitor":true,"spaghetti_detector":true,"cfg":384})", false, false},
        Case{"N7", "01.01.00.00", R"("fun":"1C0000000000","xcam":{"printing_monitor":true,"spaghetti_detector":true,"cfg":384})", false, true});
    CAPTURE(c.model, c.firmware);

    const ScopedDeviceDirs dirs;
    StatusRig              rig(BBL_PRINTER_AGENT_ID);
    BBLPrinterAgent        bbl;
    const std::string      dev_id = rig.object->get_dev_id();
    bbl.set_device_identity(dev_id, c.model);
    const json version{{"info", {{"command", "get_version"}, {"sequence_id", "1"}, {"result", "success"},
                                 {"module", json::array({{{"name", "ota"}, {"sw_ver", c.firmware}}})}}}};
    // The model file is read for the firmware, which the printer may name only after its first status.
    ingest_bambu_status(rig, bbl, c.fields);
    REQUIRE(bbl.ingest_opcp(dev_id, "lan", version.dump()).status == 0);
    ingest_bambu_status(rig, bbl, c.fields);

    const MachineObject& object = *rig.object;
    CHECK((rig.object->GetConfig()->SupportAIMonitor() && !object.xcam_disable_ai_detection_display) == c.ai_monitoring);
    CHECK(object.is_support_spaghetti_detection == c.spaghetti);
}

TEST_CASE("An OPCP printer's AI monitoring flag does not offer the spaghetti detector", "[DeviceManager][OPCP]")
{
    StatusRig rig;
    rig.manifest(R"({"flags":{"support_ai_monitoring":true,"support_xcam_pileup_detector":true}})");
    rig.report(0, R"("xcam":{"printing_monitor":true})");
    CHECK(rig.object->GetConfig()->SupportAIMonitor());
    CHECK_FALSE(rig.object->xcam_disable_ai_detection_display);
    CHECK_FALSE(rig.object->is_support_spaghetti_detection);
}

TEST_CASE("Bambu's outgoing print_option translates idle heating protection to its legacy command", "[BBLPrinterAgent]")
{
    const ScopedDeviceDirs dirs;
    BBLPrinterAgent        bbl;
    std::string            payload = R"({"print":{"command":"print_option","idle_heating_protection":1,"sequence_id":"20045"}})";
    REQUIRE(bbl.prepare_outgoing_payload("dev-idle", payload) >= 0);
    const json out = json::parse(payload);
    CHECK(out.at("print").at("command") == "set_against_continued_heating_mode");
    CHECK(out.at("print").at("enable") == true);
    CHECK_FALSE(out.at("print").contains("idle_heating_protection"));

    payload = R"({"print":{"command":"print_option","idle_heating_protection":0,"sequence_id":"20046"}})";
    REQUIRE(bbl.prepare_outgoing_payload("dev-idle", payload) >= 0);
    CHECK(json::parse(payload).at("print").at("enable") == false);

    const std::string unchanged = R"({"print":{"command":"print_option","sound_enable":false,"sequence_id":"20047"}})";
    payload = unchanged;
    REQUIRE(bbl.prepare_outgoing_payload("dev-idle", payload) >= 0);
    CHECK(payload == unchanged);
}

TEST_CASE("An OPCP printer's calibration flags are levels, an older true counting as 1", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // A status without the flags, which would otherwise be read again after each manifest.
    rig.report(0, R"("print_options":{})");
    rig.manifest(R"({"flags":{"support_bed_leveling":2,"support_pa_calibration":2,"support_nozzle_offset_calibration":1}})");
    CHECK(object.is_support_bed_leveling == 2);
    CHECK(object.opcp_pa_calibration == 2);
    CHECK(object.is_support_pa_calibration);
    CHECK(object.opcp_nozzle_offset_calibration == 1);
    CHECK(object.GetConfig()->SupportCalibrationNozzleOffset());

    // An older manifest's true is level 1, and an absent flag offers none.
    rig.manifest(R"({"flags":{"support_bed_leveling":true,"support_pa_calibration":true}})");
    CHECK(object.is_support_bed_leveling == 1);
    CHECK(object.opcp_pa_calibration == 1);
    CHECK(object.is_support_pa_calibration);
    CHECK(object.opcp_nozzle_offset_calibration == 0);
    CHECK_FALSE(object.GetConfig()->SupportCalibrationNozzleOffset());

    // Status reports the bed leveling and nozzle offset levels too.
    rig.report(1, R"("support_nozzle_offset_calibration":2,"support_bed_leveling":2)");
    CHECK(object.opcp_nozzle_offset_calibration == 2);
    CHECK(object.GetConfig()->SupportCalibrationNozzleOffset());
    CHECK(object.is_support_bed_leveling == 2);
}

TEST_CASE("The Device tab's slots and units are named for automation as the tab labels them", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{2, 6, {"T0"}}, {5, 4, {"T0"}}}));
    rig.report(0, device_fields(opcp_tools(1)) + "," + slot_group({{2, 6}, {5, 4}}));

    CHECK(object.GetFilaSystem()->GetUnitLabelByPosition(2) == "A");
    CHECK(object.GetFilaSystem()->GetUnitLabelByPosition(5) == "B");
    CHECK(object.GetFilaSystem()->GetUnitLabelByPosition(7).empty());
    CHECK(GUI::slot_automation_name(&object, "2", "5") == "A6");
    CHECK(GUI::slot_automation_name(&object, "5", "0") == "B1");
    CHECK(GUI::unit_automation_name(&object, 5) == "B");
    // One tool's spool holder is "Ext"; with several tools each holder names its tool.
    CHECK(GUI::slot_automation_name(&object, "255", "0") == "Ext");
    rig.report(0, device_fields(opcp_tools(3)) + "," + slot_group({{2, 6}, {5, 4}}));
    CHECK(GUI::slot_automation_name(&object, "255", "0") == "Ext T0");
    CHECK(GUI::slot_automation_name(&object, "253", "0") == "Ext T2");

    // Bambu's two spool holders are named as the mapping popup names them.
    StatusRig bambu(BBL_PRINTER_AGENT_ID);
    CHECK(GUI::slot_automation_name(bambu.object, "255", "0") == "Ext");
}

TEST_CASE("An OPCP printer's print history is asked for by limit and read job by job", "[DeviceManager][OPCP]")
{
    CHECK(OPCP::info::get_print_history(20093, 50) == json::parse(R"({"info":{"command":"get_print_history","sequence_id":"20093","limit":50}})"));
    // The printer takes 1 to 50 jobs.
    CHECK(OPCP::info::get_print_history(1, 0)["info"]["limit"] == 1);
    CHECK(OPCP::info::get_print_history(1, 80)["info"]["limit"] == 50);

    std::vector<OPCP::PrintJob> jobs;
    bool                        truncated = true;
    REQUIRE(OPCP::read_print_history(json::parse(R"({"command":"get_print_history","sequence_id":"20093","result":0,
        "stats":{"total_prints":12,"completed":9,"cancelled":2,"failed":1,"interrupted":0,"total_print_seconds":151200,"success_rate":0.9},
        "jobs":[{"id":"000014","file_name":"benchy.gcode","status":"printing","started_time":1800000000,"ended_time":null,"duration_seconds":null},
                {"id":"000013","file_name":"parts/bracket.gcode","status":"completed","started_time":1799990000,"ended_time":1799997300,"duration_seconds":7140},
                {"id":"000012","file_name":null,"status":"interrupted","started_time":1799980000,"ended_time":1799981000,"duration_seconds":null},
                {"id":"000011","file_name":"x.gcode","status":"queued","started_time":1799970000,"ended_time":null,"duration_seconds":null},
                {"file_name":"y.gcode","status":"failed","started_time":1799960000,"ended_time":1799961000,"duration_seconds":900},
                {"id":"000009","file_name":"z.gcode","status":"failed","ended_time":1799951000,"duration_seconds":900}],
        "truncated":false})"),
                                      jobs, truncated));
    CHECK_FALSE(truncated);
    // A job of a status the protocol does not define, or without an id or a start time, is left out.
    REQUIRE(jobs.size() == 3);
    CHECK(jobs[0].id == "000014");
    CHECK(jobs[0].file_name == std::optional<std::string>("benchy.gcode"));
    CHECK(jobs[0].status == "printing");
    CHECK(jobs[0].started_time == 1800000000);
    CHECK_FALSE(jobs[0].ended_time);
    CHECK_FALSE(jobs[0].duration_seconds);
    CHECK(jobs[1].file_name == std::optional<std::string>("parts/bracket.gcode"));
    CHECK(jobs[1].ended_time == std::optional<std::int64_t>(1799997300));
    CHECK(jobs[1].duration_seconds == std::optional<std::int64_t>(7140));
    CHECK_FALSE(jobs[2].file_name);
    CHECK(jobs[2].status == "interrupted");

    REQUIRE(OPCP::read_print_history(json::parse(R"({"result":0,"stats":{},"jobs":[],"truncated":true})"), jobs, truncated));
    CHECK(jobs.empty());
    CHECK(truncated);
    CHECK_FALSE(OPCP::read_print_history(json::parse(R"({"result":0,"stats":{}})"), jobs, truncated));
    CHECK_FALSE(OPCP::read_print_history(json::parse("[]"), jobs, truncated));
}

TEST_CASE("The History view asks for the print history and takes only the reply to its own latest request", "[DeviceManager][OPCP]")
{
    using State           = MachineObject::PrintHistoryState;
    StatusRig      rig;
    MachineObject& object = *rig.object;
    CHECK(object.print_history_state() == State::None);
    CHECK(object.offers_command("info.get_print_history"));

    REQUIRE(object.command_get_print_history() == 0);
    const json request = rig.agent->published_message;
    CHECK(request["info"]["command"] == "get_print_history");
    CHECK(request["info"]["limit"] == MachineObject::kPrintHistoryLimit);
    const std::string sequence_id = request["info"]["sequence_id"];
    CHECK(object.print_history_state() == State::Waiting);
    const int asked = object.print_history_updates;

    const auto reply = [&object](const std::string& sequence, const std::string& tail) {
        REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_print_history","sequence_id":")" + sequence + R"(",)" + tail + "}}") == 0);
    };
    // Another client's reply is not this view's.
    reply("31", R"("result":0,"stats":{},"jobs":[{"id":"1","file_name":"a.gcode","status":"completed","started_time":1,"ended_time":2,"duration_seconds":1}],"truncated":false)");
    CHECK(object.print_history_state() == State::Waiting);
    CHECK(object.print_history.empty());

    reply(sequence_id, R"("result":0,"stats":{},"jobs":[{"id":"2","file_name":"b.gcode","status":"cancelled","started_time":5,"ended_time":9,"duration_seconds":4}],"truncated":true)");
    CHECK(object.print_history_state() == State::Ready);
    REQUIRE(object.print_history.size() == 1);
    CHECK(object.print_history[0].file_name == std::optional<std::string>("b.gcode"));
    CHECK(object.print_history_truncated);
    CHECK(object.print_history_updates == asked + 1);
    // A second reply to the same request changes nothing.
    reply(sequence_id, R"("result":0,"stats":{},"jobs":[],"truncated":false)");
    CHECK(object.print_history.size() == 1);

    // A refusal says why; a request that goes unanswered fails after the time a printer has to answer.
    REQUIRE(object.command_get_print_history() == 0);
    reply(rig.agent->published_message["info"]["sequence_id"], R"("result":-6020,"reason":"firmware not connected")");
    CHECK(object.print_history_state() == State::Failed);
    CHECK(object.print_history_failure == "firmware not connected");
    CHECK(object.print_history.empty());
    CHECK(object.offers_command("info.get_print_history"));
    REQUIRE(object.command_get_print_history() == 0);
    CHECK(object.print_history_state() == State::Waiting);
    CHECK(object.print_history_failure.empty());
    CHECK(object.print_history_state(std::chrono::steady_clock::now() + MachineObject::kPrintHistoryTimeout) == State::Failed);

    // A printer without the command hides the view for the session, without a notice.
    object.last_command_refusal.clear();
    reply(rig.agent->published_message["info"]["sequence_id"], R"("result":-19,"reason":"unsupported command")");
    CHECK_FALSE(object.offers_command("info.get_print_history"));
    CHECK(object.last_command_refusal.empty());
    object.start_status_session();
    CHECK(object.offers_command("info.get_print_history"));
}

TEST_CASE("A history row shows the job's file, result, times and duration, a dash for what the printer left out",
          "[DeviceManager][OPCP]")
{
    OPCP::PrintJob done;
    done.id               = "13";
    done.file_name        = "parts/bracket.gcode";
    done.status           = "completed";
    done.started_time     = 1799990000;
    done.ended_time       = 1799997300;
    done.duration_seconds = 7140;
    const std::vector<wxString> row = GUI::print_history_row(done);
    REQUIRE(row.size() == 5);
    CHECK(row[0] == "parts/bracket.gcode");
    CHECK(row[1] == "Completed");
    CHECK(row[2] == wxDateTime(time_t(1799990000)).Format("%Y-%m-%d %H:%M"));
    CHECK(row[3] == wxDateTime(time_t(1799997300)).Format("%Y-%m-%d %H:%M"));
    CHECK(row[4] == "1h59m");

    OPCP::PrintJob running;
    running.id           = "14";
    running.status       = "printing";
    running.started_time = 1800000000;
    const std::vector<wxString> live = GUI::print_history_row(running);
    const wxString              dash = wxString::FromUTF8("—");
    CHECK(live[0] == dash);
    CHECK(live[1] == "Printing");
    CHECK(live[3] == dash);
    CHECK(live[4] == dash);

    for (const auto& [status, text] : std::vector<std::pair<std::string, std::string>>{
             {"cancelled", "Canceled"}, {"failed", "Failed"}, {"interrupted", "Interrupted"}, {"paused", "Paused"}}) {
        running.status = status;
        CHECK(GUI::print_history_row(running)[1] == text);
    }
}

TEST_CASE("An OPCP print history query and its deletion build the protocol's forms", "[DeviceManager][OPCP]")
{
    OPCP::info::PrintHistoryQuery query;
    CHECK(OPCP::info::get_print_history(20093, query) ==
          json::parse(R"({"info":{"command":"get_print_history","sequence_id":"20093","limit":50}})"));
    query.filter = "(?i)benchy";
    query.status = {"failed", "cancelled"};
    query.since  = 1790000000;
    query.until  = 1798000000;
    query.offset = 10;
    query.limit  = 20;
    CHECK(OPCP::info::get_print_history(20099, query) ==
          json::parse(R"({"info":{"command":"get_print_history","sequence_id":"20099","filter":"(?i)benchy","status":["failed","cancelled"],"since":1790000000,"until":1798000000,"offset":10,"limit":20}})"));
    CHECK(OPCP::info::get_print_history(1, 80)["info"]["limit"] == 50);
    CHECK(OPCP::print_history_status_valid("interrupted"));
    CHECK_FALSE(OPCP::print_history_status_valid("queued"));

    CHECK(OPCP::info::delete_print_history(20104, {"000013", "000012"}) ==
          json::parse(R"({"info":{"command":"delete_print_history","sequence_id":"20104","ids":["000013","000012"]}})"));
    CHECK(OPCP::info::delete_print_history_range(20105, 1790000000, std::nullopt) ==
          json::parse(R"({"info":{"command":"delete_print_history","sequence_id":"20105","since":1790000000}})"));
    CHECK(OPCP::info::delete_print_history_range(20105, std::nullopt, 1793000000) ==
          json::parse(R"({"info":{"command":"delete_print_history","sequence_id":"20105","until":1793000000}})"));
    CHECK(OPCP::info::delete_print_history_all(20106) ==
          json::parse(R"({"info":{"command":"delete_print_history","sequence_id":"20106","all":true}})"));
}

TEST_CASE("A print history reply gives its total and a deletion reply its failed ids or count", "[DeviceManager][OPCP]")
{
    std::vector<OPCP::PrintJob> jobs;
    bool                        truncated = true;
    std::optional<std::int64_t> total     = 99;
    REQUIRE(OPCP::read_print_history(json::parse(R"({"result":0,"stats":{},"total":13,"jobs":[],"truncated":false})"),
                                     jobs, truncated, &total));
    CHECK(total == 13);
    CHECK_FALSE(truncated);
    REQUIRE(OPCP::read_print_history(json::parse(R"({"result":0,"stats":{},"jobs":[],"truncated":false})"), jobs, truncated, &total));
    CHECK_FALSE(total.has_value());

    OPCP::PrintHistoryDeleteOutcome outcome;
    REQUIRE(OPCP::read_print_history_delete(json::parse(R"({"result":0,"deleted":4})"), outcome));
    CHECK(outcome.result == 0);
    CHECK(outcome.deleted == 4);
    CHECK_FALSE(outcome.has_failed);

    REQUIRE(OPCP::read_print_history_delete(
        json::parse(R"j({"result":-19,"reason":"not deleted: 000014 (the job is still running)","failed":["000014"]})j"), outcome));
    CHECK(outcome.result == -19);
    CHECK(outcome.has_failed);
    CHECK(outcome.failed == std::vector<std::string>{"000014"});
    CHECK(outcome.reason == "not deleted: 000014 (the job is still running)");
    CHECK_FALSE(outcome.deleted.has_value());

    REQUIRE(OPCP::read_print_history_delete(json::parse(R"({"result":-4,"deleted":2})"), outcome));
    CHECK(outcome.result == -4);
    CHECK(outcome.deleted == 2);

    CHECK_FALSE(OPCP::read_print_history_delete(json::parse(R"({"reason":"without result"})"), outcome));
    CHECK_FALSE(OPCP::read_print_history_delete(json::parse("[]"), outcome));
}

TEST_CASE("The History view pages the print history and deletes only under the manifest flag", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;

    OPCP::info::PrintHistoryQuery query;
    query.filter = "benchy";
    query.status = {"failed"};
    query.limit  = 2;
    REQUIRE(object.command_get_print_history(query) == 0);
    json sent = rig.agent->published_message;
    CHECK(sent["info"]["command"] == "get_print_history");
    CHECK(sent["info"]["filter"] == "benchy");
    CHECK(sent["info"]["status"] == json::array({"failed"}));
    CHECK(sent["info"]["limit"] == 2);
    CHECK_FALSE(sent["info"].contains("offset"));
    const std::string first_sequence = sent["info"]["sequence_id"].get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_print_history","sequence_id":")" + first_sequence +
                                          R"(","result":0,"stats":{},"total":3,"jobs":[{"id":"3","file_name":"benchy.gcode","status":"failed","started_time":30,"ended_time":31,"duration_seconds":1},{"id":"2","file_name":"benchy.gcode","status":"failed","started_time":20,"ended_time":21,"duration_seconds":1}],"truncated":true}})") == 0);
    CHECK(object.print_history_state() == MachineObject::PrintHistoryState::Ready);
    CHECK(object.print_history_total == 3);
    CHECK(object.print_history_received == 2);
    CHECK(object.print_history.size() == 2);

    REQUIRE(object.command_more_print_history() == 0);
    sent = rig.agent->published_message;
    CHECK(sent["info"]["offset"] == 2);
    CHECK(sent["info"]["filter"] == "benchy");
    CHECK(sent["info"]["status"] == json::array({"failed"}));
    const std::string second_sequence = sent["info"]["sequence_id"].get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"get_print_history","sequence_id":")" + second_sequence +
                                          R"(","result":0,"stats":{},"total":3,"jobs":[{"id":"1","file_name":"benchy.gcode","status":"failed","started_time":10,"ended_time":11,"duration_seconds":1}],"truncated":false}})") == 0);
    CHECK(object.print_history_received == 3);
    CHECK(object.print_history.size() == 3);
    CHECK(object.print_history.back().id == "1");

    // A malformed query is refused locally.
    OPCP::info::PrintHistoryQuery bad;
    bad.filter = std::string(257, 'a');
    CHECK(object.command_get_print_history(bad) == -1);
    bad = OPCP::info::PrintHistoryQuery{};
    bad.status = {"failed", "completed", "cancelled", "interrupted", "printing", "paused", "failed"};
    CHECK(object.command_get_print_history(bad) == -1);
    bad = OPCP::info::PrintHistoryQuery{};
    bad.offset = -1;
    CHECK(object.command_get_print_history(bad) == -1);

    // Deletion is gated by the manifest flag.
    CHECK_FALSE(object.is_support_print_history_delete);
    CHECK_FALSE(object.supports_print_history_delete());
    CHECK(object.command_delete_print_history_ids({"1"}) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    rig.manifest(R"({"flags":{"support_print_history_delete":true}})");
    CHECK(object.is_support_print_history_delete);
    CHECK(object.supports_print_history_delete());
    CHECK(object.command_delete_print_history_ids({}) == -1);
    CHECK(object.command_delete_print_history_ids({std::string(65, 'a')}) == -1);
    CHECK(object.command_delete_print_history_range(std::nullopt, std::nullopt) == -1);

    REQUIRE(object.command_delete_print_history_ids({"000014", "000013"}) == 0);
    sent = rig.agent->published_message;
    CHECK(sent["info"]["command"] == "delete_print_history");
    CHECK(sent["info"]["ids"] == json::array({"000014", "000013"}));
    const std::string delete_sequence = sent["info"]["sequence_id"].get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"delete_print_history","sequence_id":")" + delete_sequence +
                                          R"j(","result":-19,"reason":"not deleted: 000014 (the job is still running)","failed":["000014"]}})j") == 0);
    CHECK(object.print_history_delete_state() == MachineObject::PrintHistoryDeleteState::Ready);
    CHECK(object.print_history_delete.result == -19);
    CHECK(object.print_history_delete.failed == std::vector<std::string>{"000014"});
    CHECK(object.print_history_delete.reason == "not deleted: 000014 (the job is still running)");

    REQUIRE(object.command_delete_print_history_range(1790000000, std::nullopt) == 0);
    sent = rig.agent->published_message;
    CHECK(sent["info"]["since"] == 1790000000);
    CHECK_FALSE(sent["info"].contains("until"));
    CHECK_FALSE(sent["info"].contains("ids"));
    const std::string range_sequence = sent["info"]["sequence_id"].get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"delete_print_history","sequence_id":")" + range_sequence +
                                          R"(","result":0,"deleted":4}})") == 0);
    CHECK(object.print_history_delete.deleted == 4);
    CHECK(object.print_history_delete.failed.empty());

    REQUIRE(object.command_delete_print_history_all() == 0);
    sent = rig.agent->published_message;
    CHECK(sent["info"]["all"] == true);
    CHECK_FALSE(sent["info"].contains("ids"));
    CHECK_FALSE(sent["info"].contains("since"));

    // A printer that answers "unsupported command" loses the control and records the refusal.
    const std::string last_sequence = sent["info"]["sequence_id"].get<std::string>();
    object.last_command_refusal.clear();
    REQUIRE(object.parse_json("lan", R"({"info":{"command":"delete_print_history","sequence_id":")" + last_sequence +
                                          R"(","result":-19,"reason":"unsupported command"}})") == 0);
    CHECK_FALSE(object.offers_command("info.delete_print_history"));
    CHECK_FALSE(object.supports_print_history_delete());
    CHECK(object.last_command_refusal.empty());
}

TEST_CASE("A refused folder or move tells the printer's reason; a printer without the command loses its control", "[DeviceManager][OPCP]")
{
    CHECK(opcp_refusal_notice("files.mkdir", "path leaves the root") == "The printer did not create the folder: path leaves the root");
    CHECK(opcp_refusal_notice("files.mkdir", "") == "The printer did not create the folder.");
    CHECK(opcp_refusal_notice("files.rmdir", "directory not empty") == "The printer did not delete the folder: directory not empty");
    CHECK(opcp_refusal_notice("files.rmdir", "") == "The printer did not delete the folder.");
    CHECK(opcp_refusal_notice("files.move", "a job is loaded") == "The printer did not move the file: a job is loaded");
    CHECK(opcp_refusal_notice("files.move", "") == "The printer did not move the file.");

    StatusRig      rig;
    MachineObject& object = *rig.object;
    for (const char* command : {"files.move", "files.mkdir", "files.rmdir"}) {
        CHECK(object.offers_command(command));
        // Another refusal keeps the control.
        CHECK_FALSE(object.opcp_note_unsupported(command, -19, "a job is loaded"));
        CHECK(object.offers_command(command));
        CHECK(object.opcp_note_unsupported(command, -19, "unsupported command"));
        CHECK_FALSE(object.offers_command(command));
    }
    object.start_status_session();
    CHECK(object.offers_command("files.mkdir"));
}

TEST_CASE("A print from an OPCP printer's storage checks the timelapse storage when the printer records one", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.camera_timelapse     = true;
    object.is_support_timelapse = false;
    CHECK_FALSE(object.checks_timelapse_storage());
    object.is_support_timelapse = true;
    CHECK(object.checks_timelapse_storage());
    object.camera_timelapse = false;
    CHECK_FALSE(object.checks_timelapse_storage());
    // A print whose own timelapse option says decides it, whatever the printer's setting.
    CHECK(object.checks_timelapse_storage(true));
    object.camera_timelapse = true;
    CHECK_FALSE(object.checks_timelapse_storage(false));
    object.is_support_timelapse = false;
    CHECK_FALSE(object.checks_timelapse_storage(true));
    object.is_support_timelapse = true;

    // The question comes only when the check answered that the storage lacks room and holds videos to delete.
    object.timelapse_storage_check_done   = true;
    object.timelapse_storage_check_result = 0;
    object.timelapse_storage_is_enough    = false;
    object.timelapse_storage_file_count   = 3;
    CHECK(object.timelapse_storage_lacks_room());
    object.timelapse_storage_file_count = 0;
    CHECK_FALSE(object.timelapse_storage_lacks_room());
    object.timelapse_storage_file_count = 3;
    object.timelapse_storage_is_enough  = true;
    CHECK_FALSE(object.timelapse_storage_lacks_room());
    object.timelapse_storage_is_enough    = false;
    object.timelapse_storage_check_result = -19;
    CHECK_FALSE(object.timelapse_storage_lacks_room());
    object.timelapse_storage_check_result = 0;
    object.timelapse_storage_check_done   = false;
    CHECK_FALSE(object.timelapse_storage_lacks_room());
}

TEST_CASE("An OPCP printer whose session ends reads offline at once, whatever refreshes its timer", "[DeviceManager][OPCP]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE")");
    REQUIRE(object.is_connected());
    // The session was lost: the app marks the printer offline.
    object.set_online_state(false);
    CHECK_FALSE(object.is_connected());
    // Showing the Device tab refreshes the timer, which brings back no session.
    object.reset_update_time();
    CHECK_FALSE(object.is_connected());
    // The regained session's first report brings it back.
    rig.report(1, R"("print_percent":1)");
    CHECK(object.is_connected());

    // Another printer waits out its timer, as before.
    StatusRig bambu(BBL_PRINTER_AGENT_ID);
    bambu.object->reset_update_time();
    bambu.object->set_online_state(false);
    CHECK(bambu.object->is_connected());
}


TEST_CASE("Network agent resolves another agent by id and makes it live", "[DeviceManager][integration]")
{
    auto agent_a = std::make_shared<TestPrinterAgent>("agent-a");
    auto agent_b = std::make_shared<TestPrinterAgent>("agent-b");
    NetworkAgent network(nullptr, agent_a);
    network.set_printer_agent_resolver([&](const std::string& id) {
        return id == "agent-b" ? std::static_pointer_cast<IPrinterAgent>(agent_b) : nullptr;
    });
    int changed = 0;
    network.set_on_printer_agent_changed_fn([&] { ++changed; });

    CHECK(network.agent_for("agent-a") == agent_a);
    CHECK(network.agent_for("agent-b") == agent_b);
    CHECK(network.agent_for("agent-c") == nullptr);

    CHECK(network.make_agent_live("agent-a"));
    CHECK(changed == 0);
    CHECK(network.make_agent_live("agent-b"));
    CHECK(network.get_printer_agent() == agent_b);
    CHECK(changed == 1);
    CHECK_FALSE(network.make_agent_live("agent-c"));
    CHECK(network.get_printer_agent() == agent_b);
    CHECK(changed == 1);
}

namespace {
struct CrossAgentRig
{
    ScopedAppConfig app_config;
    std::shared_ptr<TestPrinterAgent> agent_a = std::make_shared<TestPrinterAgent>("agent-a");
    std::shared_ptr<TestPrinterAgent> agent_b = std::make_shared<TestPrinterAgent>("agent-b");
    NetworkAgent network{nullptr, agent_a};
    DeviceManager manager{&network, false, &app_config.config};
    bool b_resolvable = true;

    explicit CrossAgentRig(bool cross_agent)
    {
        app_config.config.set_bool("use_printer_agents", cross_agent);
        network.set_printer_agent_resolver([this](const std::string& id) -> std::shared_ptr<IPrinterAgent> {
            if (id == "agent-a")
                return agent_a;
            return (id == "agent-b" && b_resolvable) ? std::static_pointer_cast<IPrinterAgent>(agent_b) : nullptr;
        });
        // The printer preset names agent-a.
        manager.set_preset_printer_agent_fn([] { return std::string("agent-a"); });
        // Only registered agents' printers are selectable; the resolver above creates the agents.
        for (const char* id : {"agent-a", "agent-b"})
            if (NetworkAgentFactory::register_printer_agent(id, id, [](std::shared_ptr<ICloudServiceAgent>, const std::string&) {
                    return std::shared_ptr<IPrinterAgent>();
                }))
                registered.emplace_back(id);
    }
    // The registry is process-wide, so the agents leave with the rig.
    ~CrossAgentRig()
    {
        for (const std::string& id : registered)
            NetworkAgentFactory::unregister_printer_agent(id);
    }
    CrossAgentRig(const CrossAgentRig&)            = delete;
    CrossAgentRig& operator=(const CrossAgentRig&) = delete;

    std::vector<std::string> registered;

    MachineObject* insert(const std::string& dev_id, const std::string& agent_id = {})
    {
        BBLocalMachine machine;
        machine.dev_id   = dev_id;
        machine.dev_name = dev_id;
        machine.dev_ip   = "192.0.2.20";
        return manager.insert_local_device(machine, "lan", "free", "", "code", false, agent_id);
    }

    // A printer saved before printers were saved with their agent.
    MachineObject* insert_without_agent(const std::string& dev_id)
    {
        MachineObject* obj = insert(dev_id);
        if (obj) {
            obj->printer_agent_id.clear();
            DeviceManager::update_local_machine(*obj, &app_config.config);
        }
        return obj;
    }

    std::string saved_agent(const std::string& dev_id)
    {
        const auto machines = app_config.config.get_local_machines();
        const auto it       = machines.find(dev_id);
        return it != machines.end() ? it->second.printer_agent_id : "(not saved)";
    }
};
} // namespace

TEST_CASE("Selecting another agent's printer makes its agent live", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* b = rig.insert("dev-b", "agent-b");
    REQUIRE(b != nullptr);
    CHECK(b->printer_agent_id == "agent-b");

    REQUIRE(rig.manager.set_selected_machine("dev-b"));
    CHECK(rig.network.get_printer_agent() == rig.agent_b);
    REQUIRE(rig.manager.get_selected_machine() != nullptr);
    CHECK(rig.manager.get_selected_machine()->get_dev_id() == "dev-b");
    CHECK(rig.manager.get_print_target() == rig.manager.get_selected_machine());
    CHECK(rig.manager.get_connected_machines().size() == 1);
}

TEST_CASE("A preset's host keeps the agent it was inserted for and connects through it", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* host = rig.insert("preset-host", "agent-b");
    REQUIRE(host != nullptr);
    CHECK(host->printer_agent_id == "agent-b");

    REQUIRE(rig.manager.set_selected_machine("preset-host"));
    CHECK(rig.network.get_printer_agent() == rig.agent_b);
    const auto connected = rig.manager.get_connected_machines();
    REQUIRE(connected.size() == 1);
    CHECK(connected.front()->get_dev_id() == "preset-host");
}

TEST_CASE("Another agent's printer is not selectable with printer agents off", "[DeviceManager][integration]")
{
    CrossAgentRig rig(false);
    rig.insert("dev-b", "agent-b");
    CHECK_FALSE(rig.manager.set_selected_machine("dev-b"));
    CHECK(rig.network.get_printer_agent() == rig.agent_a);
}

TEST_CASE("With printer agents off and no live agent, selecting a printer leaves the agents alone", "[DeviceManager][integration]")
{
    // With no live agent every agent's printers are listed, as before printer agents existed.
    CrossAgentRig rig(false);
    rig.network.set_printer_agent(nullptr);
    rig.insert("dev-b", "agent-b");
    int changed = 0;
    rig.network.set_on_printer_agent_changed_fn([&] { ++changed; });

    CHECK(rig.manager.set_selected_machine("dev-b"));
    CHECK(rig.network.get_printer_agent() == nullptr);
    CHECK(changed == 0);
}

TEST_CASE("The last connected printer is not recorded with printer agents off", "[DeviceManager][integration]")
{
    CrossAgentRig rig(false);
    rig.insert("dev-a", "agent-a");
    REQUIRE(rig.manager.set_selected_machine("dev-a"));
    CHECK(rig.app_config.config.get("app", "last_connected_printers").empty());
    CHECK(rig.manager.get_user_last_machine() == "dev-a");
}

TEST_CASE("A printer whose agent is gone cannot be selected and the old one stays", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-a");
    rig.insert("dev-b", "agent-b");
    REQUIRE(rig.manager.set_selected_machine("dev-a"));

    rig.b_resolvable = false;
    CHECK_FALSE(rig.manager.set_selected_machine("dev-b"));
    CHECK(rig.network.get_printer_agent() == rig.agent_a);
    REQUIRE(rig.manager.get_selected_machine() != nullptr);
    CHECK(rig.manager.get_selected_machine()->get_dev_id() == "dev-a");
}

TEST_CASE("Inserting a printer for a named agent keeps that owner", "[DeviceManager][integration]")
{
    for (bool cross_agent : {false, true}) {
        CrossAgentRig rig(cross_agent);
        MachineObject* b = rig.insert("dev-b", "agent-b");
        REQUIRE(b != nullptr);
        CHECK(b->printer_agent_id == "agent-b");
        CHECK(rig.manager.get_selectable_machine_list().count("dev-b") == (cross_agent ? 1u : 0u));
    }
}

TEST_CASE("The last connected printer of another agent reconnects at startup", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    REQUIRE(rig.manager.set_selected_machine("dev-b"));
    REQUIRE(rig.network.get_printer_agent() == rig.agent_b);
    CHECK(rig.manager.last_connected_printers() == std::vector<std::string>{"dev-b"});

    // A new session: the preset names agent-a, the config remembers agent-b's printer.
    auto agent_a2 = std::make_shared<TestPrinterAgent>("agent-a");
    NetworkAgent network2{nullptr, agent_a2};
    network2.set_printer_agent_resolver([&](const std::string& id) {
        return id == "agent-b" ? std::static_pointer_cast<IPrinterAgent>(rig.agent_b) : nullptr;
    });
    DeviceManager manager2{&network2, false, &rig.app_config.config};
    BBLocalMachine machine;
    machine.dev_id   = "dev-b";
    machine.dev_name = "dev-b";
    machine.dev_ip   = "192.0.2.20";
    REQUIRE(manager2.insert_local_device(machine, "lan", "free", "", "code", false, "agent-b") != nullptr);

    CHECK(manager2.restore_last_connected_printer("agent-a"));
    CHECK(network2.get_printer_agent() == rig.agent_b);
    REQUIRE(manager2.get_selected_machine() != nullptr);
    CHECK(manager2.get_selected_machine()->get_dev_id() == "dev-b");
}

TEST_CASE("Forgetting the printer removes it from the last connected list", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    REQUIRE(rig.manager.set_selected_machine("dev-b"));
    CHECK(rig.manager.last_connected_printers() == std::vector<std::string>{"dev-b"});
    CHECK(rig.app_config.config.get("app", "last_connected_printers") == "dev-b");

    // Signing out deselects the printer for good.
    rig.manager.clean_user_info(false);
    CHECK(rig.manager.last_connected_printers().empty());
}

TEST_CASE("A printer agent swap with nothing selected leaves the last connected printer", "[DeviceManager][integration]")
{
    // A deselect from a selected printer reaches the sidebar, which needs the app, so the swap is
    // tested with nothing selected, as at startup or after the user deselected.
    CrossAgentRig rig(true);
    rig.app_config.config.set("app", "last_connected_printers", "dev-b");
    rig.app_config.config.set("last_selected_machine", "agent-a", "dev-a");

    rig.manager.deselect_for_agent_swap();
    CHECK(rig.manager.last_connected_printers() == std::vector<std::string>{"dev-b"});
    CHECK(rig.manager.get_user_last_machine() == "dev-a");
}

TEST_CASE("The agent change is announced after the new printer is selected", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    std::vector<std::string> selected_when_told;
    rig.network.set_on_printer_agent_changed_fn([&] {
        MachineObject* selected = rig.manager.get_selected_machine();
        selected_when_told.push_back(selected ? selected->get_dev_id() : std::string());
    });

    REQUIRE(rig.manager.set_selected_machine("dev-b"));
    CHECK(selected_when_told == std::vector<std::string>{"dev-b"});
}

TEST_CASE("A cross-agent rig leaves the printer agent registry as it found it", "[DeviceManager][integration]")
{
    {
        CrossAgentRig rig(true);
        CHECK(NetworkAgentFactory::is_printer_agent_registered("agent-a"));
        CHECK(NetworkAgentFactory::is_printer_agent_registered("agent-b"));
    }
    CHECK_FALSE(NetworkAgentFactory::is_printer_agent_registered("agent-a"));
    CHECK_FALSE(NetworkAgentFactory::is_printer_agent_registered("agent-b"));
}

TEST_CASE("Turning printer agents off forgets the last connected printer", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    REQUIRE(rig.manager.set_selected_machine("dev-b"));
    REQUIRE(rig.manager.last_connected_printers() == std::vector<std::string>{"dev-b"});

    rig.manager.on_printer_agents_setting_changed();
    CHECK(rig.manager.last_connected_printers() == std::vector<std::string>{"dev-b"});

    rig.app_config.config.set_bool("use_printer_agents", false);
    rig.manager.on_printer_agents_setting_changed();
    CHECK(rig.manager.last_connected_printers().empty());
}

TEST_CASE("The last connected printer is not restored with printer agents off", "[DeviceManager][integration]")
{
    CrossAgentRig rig(false);
    rig.app_config.config.set("app", "last_connected_printers", "dev-b");
    rig.insert("dev-b", "agent-b");
    CHECK_FALSE(rig.manager.restore_last_connected_printer("agent-a"));
    CHECK(rig.manager.get_selected_machine() == nullptr);
    CHECK(rig.network.get_printer_agent() == rig.agent_a);
}

TEST_CASE("The last connected printer comes back before the preset's own selection", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    rig.app_config.config.set("app", "last_connected_printers", "dev-b");

    SECTION("a Bambu preset whose own restore is still pending")
    {
        rig.manager.restore_last_machine();
        REQUIRE(rig.manager.has_pending_last_machine_restore());
        CHECK(rig.manager.restore_last_connected_printer(BBL_PRINTER_AGENT_ID));
        CHECK_FALSE(rig.manager.has_pending_last_machine_restore());
    }
    SECTION("a preset that names a host of its own agent")
    {
        rig.insert("preset-host", "agent-a");
        CHECK(rig.manager.restore_last_connected_printer("agent-a"));
    }
    SECTION("a preset whose agent has one printer")
    {
        rig.insert("dev-a", "agent-a");
        CHECK(rig.manager.restore_last_connected_printer("agent-a"));
    }

    CHECK(rig.network.get_printer_agent() == rig.agent_b);
    REQUIRE(rig.manager.get_selected_machine() != nullptr);
    CHECK(rig.manager.get_selected_machine()->get_dev_id() == "dev-b");
}

TEST_CASE("The preset's own selection follows when the last connected printer cannot come back", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-a", "agent-a");
    rig.insert("dev-b", "agent-b");

    SECTION("the printer is no longer in the local list")
    {
        rig.app_config.config.set("app", "last_connected_printers", "dev-gone");
        CHECK_FALSE(rig.manager.restore_last_connected_printer("agent-a"));
    }
    SECTION("its agent cannot be made live")
    {
        rig.app_config.config.set("app", "last_connected_printers", "dev-b");
        rig.b_resolvable = false;
        CHECK_FALSE(rig.manager.restore_last_connected_printer("agent-a"));
    }
    SECTION("it belongs to the preset's own agent")
    {
        rig.app_config.config.set("app", "last_connected_printers", "dev-a");
        CHECK_FALSE(rig.manager.restore_last_connected_printer("agent-a"));
    }

    CHECK(rig.manager.get_selected_machine() == nullptr);
    CHECK(rig.network.get_printer_agent() == rig.agent_a);
}

TEST_CASE("The startup reconnect stops waiting once the selection is touched", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    rig.app_config.config.set("app", "last_connected_printers", "dev-b");
    REQUIRE(rig.manager.restore_last_connected_printer("agent-a"));
    REQUIRE(rig.manager.is_restoring_printer("dev-b"));

    // Moving the selection off the printer is not tested here: it reaches the sidebar, which needs the app.
    SECTION("the printer is picked again by hand")
    {
        REQUIRE(rig.manager.set_selected_machine("dev-b"));
        CHECK_FALSE(rig.manager.is_restoring_printer("dev-b"));
    }
    SECTION("signing out deselects it")
    {
        rig.manager.clean_user_info(false);
        CHECK_FALSE(rig.manager.is_restoring_printer("dev-b"));
    }
}

TEST_CASE("The startup reconnect gives up on a printer that does not connect in time", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    rig.app_config.config.set("app", "last_connected_printers", "dev-b");
    CHECK_FALSE(rig.manager.restore_timed_out(std::chrono::steady_clock::now() + DeviceManager::RESTORE_WAIT));

    const auto started = std::chrono::steady_clock::now();
    REQUIRE(rig.manager.restore_last_connected_printer("agent-a"));
    const auto restored = std::chrono::steady_clock::now();
    CHECK_FALSE(rig.manager.restore_timed_out(started + DeviceManager::RESTORE_WAIT - std::chrono::seconds(1)));
    CHECK(rig.manager.restore_timed_out(restored + DeviceManager::RESTORE_WAIT));

    // A connect ends the wait, and so does any later selection, a reselect of the same printer included.
    const std::string ending = GENERATE(as<std::string>{}, "It connects", "It is picked again by hand");
    CAPTURE(ending);
    if (ending == "It connects")
        rig.manager.clear_restoring_printer();
    else
        REQUIRE(rig.manager.set_selected_machine("dev-b"));
    CHECK_FALSE(rig.manager.restore_timed_out(restored + DeviceManager::RESTORE_WAIT));
}

TEST_CASE("The first last connected printer that can come back is restored", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    rig.app_config.config.set("app", "last_connected_printers", "dev-gone;dev-b");
    CHECK(rig.manager.restore_last_connected_printer("agent-a"));
    REQUIRE(rig.manager.get_selected_machine() != nullptr);
    CHECK(rig.manager.get_selected_machine()->get_dev_id() == "dev-b");
}

TEST_CASE("A printer of an unknown agent is not selectable", "[DeviceManager][integration]")
{
    for (bool cross_agent : {false, true}) {
        CrossAgentRig rig(cross_agent);
        rig.insert("dev-a", "agent-a");
        rig.insert("dev-gone", "agent-gone");

        const auto selectable = rig.manager.get_selectable_machine_list();
        CHECK(selectable.count("dev-a") == 1);
        CHECK(selectable.count("dev-gone") == 0);
        CHECK_FALSE(rig.manager.set_selected_machine("dev-gone"));
        CHECK(rig.manager.get_selected_machine() == nullptr);
    }
}

TEST_CASE("With printer agents off, a printer saved without an agent is not selectable", "[DeviceManager][integration]")
{
    CrossAgentRig rig(false);
    MachineObject* none = rig.insert_without_agent("dev-none");
    REQUIRE(none != nullptr);
    CHECK(rig.manager.printer_owner_agent_id(*none).empty());
    CHECK(rig.manager.get_selectable_machine_list().count("dev-none") == 0);
    CHECK_FALSE(rig.manager.set_selected_machine("dev-none"));
    CHECK(none->printer_agent_id.empty());
    CHECK(rig.saved_agent("dev-none").empty());
    CHECK(rig.manager.can_auto_select(*none));

    // An agent install drops it, as before printers were listed across agents.
    rig.network.set_printer_agent(rig.agent_b);
    rig.manager.clear_other_devices();
    CHECK(rig.manager.get_local_machine("dev-none") == nullptr);
}

TEST_CASE("With printer agents on, a printer saved without an agent is selectable and saved once it connects", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* none = rig.insert_without_agent("dev-none");
    REQUIRE(none != nullptr);
    REQUIRE(rig.saved_agent("dev-none").empty());
    CHECK(rig.manager.printer_owner_agent_id(*none) == "agent-a");
    CHECK(rig.manager.get_selectable_machine_list().count("dev-none") == 1);
    // Listed, but no dialog picks it by itself.
    CHECK_FALSE(rig.manager.can_auto_select(*none));

    const int connects = rig.agent_a->connects;
    REQUIRE(rig.manager.set_selected_machine("dev-none"));
    CHECK(rig.network.get_printer_agent() == rig.agent_a);
    CHECK(rig.agent_a->connects == connects + 1);
    // The live agent's lookups, the connect result's among them, find it before it is saved.
    CHECK(none->printer_agent_id == "agent-a");
    CHECK(rig.manager.get_my_machine("dev-none") == none);
    CHECK(rig.saved_agent("dev-none").empty());

    SECTION("a connect saves it under that agent")
    {
        rig.manager.on_printer_connect_result("dev-none", true);
        CHECK(none->printer_agent_id == "agent-a");
        CHECK(rig.saved_agent("dev-none") == "agent-a");
    }
    SECTION("a failed connect leaves it without an agent")
    {
        rig.manager.on_printer_connect_result("dev-none", false);
        CHECK(none->printer_agent_id.empty());
        CHECK(rig.saved_agent("dev-none").empty());
    }
}

TEST_CASE("With printer agents on, a printer saved without an agent loses the guessed agent when another selection replaces it", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* none = rig.insert_without_agent("dev-none");
    REQUIRE(none != nullptr);
    REQUIRE(rig.manager.set_selected_machine("dev-none"));
    REQUIRE(none->printer_agent_id == "agent-a");

    // A selection change updates the sidebar for a selected printer with access, which needs the app.
    none->revoke_access();
    REQUIRE(rig.manager.set_selected_machine(""));
    CHECK(none->printer_agent_id.empty());
    CHECK(rig.saved_agent("dev-none").empty());

    // A late result for the abandoned pick changes nothing.
    rig.manager.on_printer_connect_result("dev-none", true);
    CHECK(none->printer_agent_id.empty());
    CHECK(rig.saved_agent("dev-none").empty());
}

TEST_CASE("A connect result saves no guessed agent once printer agents are turned off", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* none = rig.insert_without_agent("dev-none");
    REQUIRE(none != nullptr);
    REQUIRE(rig.manager.set_selected_machine("dev-none"));
    REQUIRE(none->printer_agent_id == "agent-a");

    rig.app_config.config.set_bool("use_printer_agents", false);
    SECTION("a successful connect")
    {
        rig.manager.on_printer_connect_result("dev-none", true);
        CHECK(rig.saved_agent("dev-none").empty());
    }
    SECTION("a failed connect still takes the guess away")
    {
        rig.manager.on_printer_connect_result("dev-none", false);
        CHECK(none->printer_agent_id.empty());
        CHECK(rig.saved_agent("dev-none").empty());
    }
}

TEST_CASE("With printer agents on, picking another printer drops the guessed agent of a printer saved without one", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* none = rig.insert_without_agent("dev-none");
    MachineObject* a    = rig.insert("dev-a", "agent-a");
    REQUIRE(none != nullptr);
    REQUIRE(a != nullptr);
    REQUIRE(rig.manager.set_selected_machine("dev-none"));
    REQUIRE(none->printer_agent_id == "agent-a");

    // A selection change updates the sidebar for a selected printer with access, which needs the app.
    none->revoke_access();
    REQUIRE(rig.manager.set_selected_machine("dev-a"));
    CHECK(none->printer_agent_id.empty());
    CHECK(rig.saved_agent("dev-none").empty());
}

TEST_CASE("With printer agents on, a failed selection keeps the guessed agent of the pick in flight", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* none = rig.insert_without_agent("dev-none");
    REQUIRE(none != nullptr);
    REQUIRE(rig.insert("dev-b", "agent-b") != nullptr);
    REQUIRE(rig.manager.set_selected_machine("dev-none"));
    REQUIRE(none->printer_agent_id == "agent-a");

    SECTION("a printer that is not listed")
    {
        CHECK_FALSE(rig.manager.set_selected_machine("dev-missing"));
    }
    SECTION("a printer whose agent cannot be resolved")
    {
        rig.b_resolvable = false;
        CHECK_FALSE(rig.manager.set_selected_machine("dev-b"));
    }
    CHECK(none->printer_agent_id == "agent-a");
    CHECK(rig.manager.get_my_machine("dev-none") == none);
    // Its connect result still lands.
    rig.manager.on_printer_connect_result("dev-none", true);
    CHECK(rig.saved_agent("dev-none") == "agent-a");
}

TEST_CASE("With printer agents on, a printer saved without an agent connects through the preset's agent", "[DeviceManager][integration]")
{
    // Another agent is live, as after a cross-agent pick. Switching from one selected printer to another
    // reaches the sidebar, which needs the app, so the agent is made live directly.
    CrossAgentRig rig(true);
    MachineObject* none = rig.insert_without_agent("dev-none");
    REQUIRE(none != nullptr);
    rig.network.set_printer_agent(rig.agent_b);

    const int a_connects = rig.agent_a->connects;
    const int b_connects = rig.agent_b->connects;
    REQUIRE(rig.manager.set_selected_machine("dev-none"));
    CHECK(rig.network.get_printer_agent() == rig.agent_a);
    CHECK(rig.agent_a->connects == a_connects + 1);
    CHECK(rig.agent_b->connects == b_connects);
    CHECK(none->printer_agent_id == "agent-a");
    rig.manager.on_printer_connect_result("dev-none", true);
    CHECK(rig.saved_agent("dev-none") == "agent-a");
}

TEST_CASE("With printer agents on, a printer saved without an agent stays listed after a printer agent switch", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    rig.insert_without_agent("dev-none");
    rig.network.set_printer_agent(rig.agent_b);
    rig.manager.clear_other_devices();

    CHECK(rig.manager.get_local_machine("dev-none") != nullptr);
    CHECK(rig.manager.get_selectable_machine_list().count("dev-none") == 1);
}

TEST_CASE("Only the preset's agent takes over a printer saved without an agent from discovery", "[DeviceManager][integration]")
{
    CrossAgentRig rig(true);
    MachineObject* none = rig.insert_without_agent("dev-none");
    REQUIRE(none != nullptr);
    rig.network.set_printer_agent(rig.agent_b);

    rig.manager.on_machine_alive(discovery_payload("dev-none", "192.0.2.20"), "agent-b");
    CHECK(none->printer_agent_id.empty());
    CHECK(rig.saved_agent("dev-none").empty());

    rig.manager.on_machine_alive(discovery_payload("dev-none", "192.0.2.20"), "agent-a");
    CHECK(none->printer_agent_id == "agent-a");
    // Only in memory: a successful connect saves the owner.
    CHECK(rig.saved_agent("dev-none").empty());
}

TEST_CASE("A printer of another agent is disconnected through its own agent", "[DeviceManager][integration]")
{
    // What restart_networking() does before it replaces the network agent. Switching from one selected
    // printer to another is not tested here: the change reaches the sidebar, which needs the app.
    CrossAgentRig rig(true);
    rig.insert("dev-b", "agent-b");
    REQUIRE(rig.manager.set_selected_machine("dev-b"));
    MachineObject* selected = rig.manager.get_selected_machine();
    REQUIRE(selected != nullptr);
    const int a_before = rig.agent_a->disconnects;
    const int b_before = rig.agent_b->disconnects;

    rig.manager.disconnect_machine(*selected);
    CHECK(rig.agent_b->disconnects == b_before + 1);
    CHECK(rig.agent_a->disconnects == a_before);
    CHECK(rig.manager.get_selected_machine() == selected);
}

TEST_CASE("A preset's host target changes only when the host does", "[DeviceManager]")
{
    const std::string base = preset_host_target("orca", "192.0.2.5", "80", "k1");
    CHECK_FALSE(base.empty());
    CHECK(preset_host_target("orca", "192.0.2.5", "80", "k1") == base);
    CHECK(preset_host_target("orca", "192.0.2.6", "80", "k1") != base);
    CHECK(preset_host_target("orca", "192.0.2.5", "81", "k1") != base);
    CHECK(preset_host_target("orca", "192.0.2.5", "80", "k2") == base);
    CHECK(preset_host_target(MOONRAKER_PRINTER_AGENT_ID, "192.0.2.5", "80", "k1") !=
          preset_host_target(MOONRAKER_PRINTER_AGENT_ID, "192.0.2.5", "80", "k2"));
    CHECK(preset_host_target("orca", "", "80", "k1").empty());
}

TEST_CASE("With printer agents a discovery does not save an owner onto a device saved without one", "[DeviceManager][integration]")
{
    const bool cross_agent = GENERATE(false, true);
    CAPTURE(cross_agent);
    ScopedAppConfig app_config;
    app_config.config.set_bool("use_printer_agents", cross_agent);
    BBLocalMachine saved;
    saved.dev_id   = "legacy-device";
    saved.dev_ip   = "192.0.2.70";
    saved.dev_name = "Legacy printer";
    app_config.config.update_local_machine(saved);
    // A record saved before agents were recorded keeps its access code in the legacy section; without one it is dropped.
    app_config.config.set("access_code", saved.dev_id, "12345678");

    // A Moonraker printer needs no access code, so its record is saved whenever the device is updated.
    auto          agent = std::make_shared<TestPrinterAgent>(MOONRAKER_PRINTER_AGENT_ID);
    NetworkAgent  network{nullptr, agent};
    DeviceManager manager{&network, false, &app_config.config};
    manager.set_preset_printer_agent_fn([] { return std::string(MOONRAKER_PRINTER_AGENT_ID); });
    REQUIRE(manager.get_local_machine("legacy-device") != nullptr);

    // The agent announces the host it was pointed at, under the preset's name, twice.
    for (int i = 0; i < 2; ++i)
        manager.on_machine_alive(json{{"dev_name", "Generic Klipper Printer"}, {"dev_id", "legacy-device"}, {"dev_ip", "192.0.2.70"},
                                      {"dev_type", ""}, {"dev_signal", "0"}, {"connect_type", "lan"}, {"bind_state", "free"}}
                                     .dump(),
                                 MOONRAKER_PRINTER_AGENT_ID);

    // In memory the device is the finder's either way.
    MachineObject* object = manager.get_local_machine("legacy-device");
    REQUIRE(object != nullptr);
    CHECK(object->printer_agent_id == MOONRAKER_PRINTER_AGENT_ID);
    const BBLocalMachine record = app_config.config.get_local_machines().at("legacy-device");
    if (cross_agent) {
        // Only a successful connect saves an owner.
        CHECK(record.printer_agent_id.empty());
        CHECK(record.dev_name == "Legacy printer");
    } else {
        CHECK(record.printer_agent_id == MOONRAKER_PRINTER_AGENT_ID);
        CHECK(record.dev_name == "Generic Klipper Printer");
    }
}

namespace {

constexpr std::uint32_t notice_code_a = 0x0300D001u;
constexpr std::uint32_t notice_code_b = 0x0300D002u;

// Counts the notice attempts a real caller would make for one printer's OpcpNoticeState.
struct NoticeAttempts
{
    OpcpNoticeState state;
    int             attempts = 0;

    // A status notice is attempted only when it is eligible, begin_status accepts it, and the
    // catalogue does not suppress it.
    void status(std::uint32_t code, bool eligible = true)
    {
        if (!state.begin_status(code, eligible))
            return;
        ++attempts;
        state.status_attempted();
    }

    // Raw and non-D identities clear the notice history by passing code 0.
    void clear() { (void)state.begin_status(0, true); }

    void reply(std::uint32_t code)
    {
        if (state.take_reply(code))
            ++attempts;
    }
};

} // namespace

TEST_CASE("An OPCP status notice is attempted once per distinct active code", "[DeviceManager][Errors][integration]")
{
    SECTION("A clear through code zero lets a repeated status attempt again")
    {
        NoticeAttempts notice;
        notice.status(notice_code_a);
        notice.status(notice_code_a);
        notice.clear();
        notice.status(notice_code_a);
        CHECK(notice.attempts == 2);
    }

    SECTION("A different status code and back to the first code attempt each change")
    {
        NoticeAttempts notice;
        notice.status(notice_code_a);
        notice.status(notice_code_b);
        notice.status(notice_code_a);
        CHECK(notice.attempts == 3);
    }
}

TEST_CASE("An OPCP status notice and matching replies combine in either arrival order",
          "[DeviceManager][Errors][integration]")
{
    SECTION("A reply first, then repeated matching status notices attempt once")
    {
        NoticeAttempts notice;
        notice.reply(notice_code_a);
        notice.status(notice_code_a);
        notice.status(notice_code_a);
        CHECK(notice.attempts == 1);
    }

    SECTION("A status first, then repeated matching replies attempt twice")
    {
        NoticeAttempts notice;
        notice.status(notice_code_a);
        notice.reply(notice_code_a);
        notice.reply(notice_code_a);
        CHECK(notice.attempts == 2);
    }

    SECTION("Three matching replies attempt three times")
    {
        NoticeAttempts notice;
        notice.reply(notice_code_a);
        notice.reply(notice_code_a);
        notice.reply(notice_code_a);
        CHECK(notice.attempts == 3);
    }

    SECTION("A status for A, a reply for B, then a reply for A attempt once each")
    {
        NoticeAttempts notice;
        notice.status(notice_code_a);
        notice.reply(notice_code_b);
        notice.reply(notice_code_a);
        CHECK(notice.attempts == 3);
    }

    SECTION("A clear through code zero after a reply lets the matching status attempt")
    {
        NoticeAttempts notice;
        notice.reply(notice_code_a);
        notice.clear();
        notice.status(notice_code_a);
        CHECK(notice.attempts == 2);
    }

    SECTION("A reply first, then ineligible and eligible matching status notices attempt once")
    {
        NoticeAttempts notice;
        notice.reply(notice_code_a);
        notice.status(notice_code_a, false);
        notice.status(notice_code_a, true);
        CHECK(notice.attempts == 1);
    }
}

TEST_CASE("Ineligible OPCP status notices do not change notice history", "[DeviceManager][Errors][integration]")
{
    SECTION("An ineligible status followed by an eligible status attempts once")
    {
        NoticeAttempts notice;
        notice.status(notice_code_a, false);
        notice.status(notice_code_a, true);
        CHECK(notice.attempts == 1);
    }

    SECTION("An eligible status, ineligible status, then eligible status attempts once")
    {
        NoticeAttempts notice;
        notice.status(notice_code_a, true);
        notice.status(notice_code_a, false);
        notice.status(notice_code_a, true);
        CHECK(notice.attempts == 1);
    }
}

TEST_CASE("An OPCP notice state resets by assignment and stays per printer", "[DeviceManager][Errors][integration]")
{
    SECTION("Assigning an empty state resets the notice history")
    {
        NoticeAttempts notice;
        notice.status(notice_code_a);
        notice.state = {};
        notice.status(notice_code_a);
        CHECK(notice.attempts == 2);
    }

    SECTION("Two printers keep independent notice histories")
    {
        NoticeAttempts first;
        NoticeAttempts second;
        first.reply(notice_code_a);
        second.status(notice_code_a);
        CHECK(first.attempts == 1);
        CHECK(second.attempts == 1);
    }
}

TEST_CASE("OPCP notice pairing compares the full D code across box IDs", "[DeviceManager][Errors][integration]")
{
    constexpr std::uint32_t box_a_code = 0x0701D001u;
    constexpr std::uint32_t box_b_code = 0x0702D001u;

    SECTION("A status from one box does not suppress a reply from another box")
    {
        NoticeAttempts notice;
        notice.status(box_a_code);
        notice.reply(box_b_code);
        CHECK(notice.attempts == 2);
    }

    SECTION("A reply from one box does not suppress a status from another box")
    {
        NoticeAttempts notice;
        notice.reply(box_a_code);
        notice.status(box_b_code);
        CHECK(notice.attempts == 2);
    }
}

TEST_CASE("A catalogue-suppressed OPCP status leaves a same-code reply eligible",
          "[DeviceManager][Errors][integration]")
{
    NoticeAttempts notice;
    REQUIRE(notice.state.begin_status(notice_code_a, true));
    // Deliberately no status_attempted(): the catalogue suppresses this notice.
    CHECK(notice.attempts == 0);
    notice.reply(notice_code_a);
    CHECK(notice.attempts == 1);
}

TEST_CASE("OPCP D-level error codes are notices while other levels are not", "[DeviceManager][Errors][integration]")
{
    CHECK(is_opcp_notice(0x0300D001u));
    CHECK(is_opcp_notice(0x0701D001u));
    CHECK_FALSE(is_opcp_notice(0u));
    CHECK_FALSE(is_opcp_notice(0x03004001u));
    CHECK_FALSE(is_opcp_notice(0x03008001u));
    CHECK_FALSE(is_opcp_notice(0x0300C001u));
}

TEST_CASE("An OPCP numeric D status is a fault without a dialog while a non-D fault needs one",
          "[DeviceManager][Errors][integration]")
{
    SECTION("Status 0x0300D001 is a fault without a dialog")
    {
        StatusRig      rig;
        MachineObject& object = *rig.object;
        rig.report(0, R"("print_error":)" + std::to_string(0x0300D001u));
        CHECK(object.print_error == 0x0300D001u);
        CHECK(object.m_print_error_raw.empty());
        CHECK(object.print_error_is_fault());
        CHECK_FALSE(object.print_error_needs_dialog());
    }

    SECTION("Status 0x0701D001 is a fault without a dialog")
    {
        StatusRig      rig;
        MachineObject& object = *rig.object;
        rig.report(0, R"("print_error":)" + std::to_string(0x0701D001u));
        CHECK(object.print_error == 0x0701D001u);
        CHECK(object.m_print_error_raw.empty());
        CHECK(object.print_error_is_fault());
        CHECK_FALSE(object.print_error_needs_dialog());
    }

    SECTION("A numeric non-D fault needs a dialog")
    {
        StatusRig      rig;
        MachineObject& object = *rig.object;
        rig.report(0, R"("print_error":)" + std::to_string(0x03004006u));
        CHECK(object.print_error == 0x03004006u);
        CHECK(object.m_print_error_raw.empty());
        CHECK(object.print_error_is_fault());
        CHECK(object.print_error_needs_dialog());
    }
}

TEST_CASE("An OPCP raw status identity remains a fault that needs a dialog", "[DeviceManager][Errors][integration]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("print_error":"E-42")");
    CHECK(object.print_error == 0u);
    CHECK(object.m_print_error_raw == "E-42");
    CHECK(object.print_error_is_fault());
    CHECK(object.print_error_needs_dialog());
}

TEST_CASE("An OPCP generic D notice keeps catalogue text and appends a command failure once",
          "[DeviceManager][Errors][integration]")
{
    const auto [result, failure] = GENERATE(table<int, std::string>({
        {0, ""},
        {-19, "Command failed: -19"},
        {-4, "Command failed: -4"},
        {7, "Command failed: 7"},
    }));
    CAPTURE(result);

    PrinterErrorInfo info;
    info.message = std::string("Catalogue text");
    const json reply = {{"command", "mkdir"}, {"result", result}, {"err_code", 0x0300D010u}};
    const OpcpNotice notice = compose_opcp_reply_notice(reply, false, info);
    const std::string text(notice.text.ToUTF8().data());

    CHECK(notice.kind == OpcpNotice::Kind::Generic);
    CHECK(text.find("Catalogue text") != std::string::npos);
    if (failure.empty()) {
        CHECK(notice.text == wxString("Catalogue text"));
    } else {
        CHECK(text.find(failure) != std::string::npos);
        CHECK(text.find(failure) == text.rfind(failure));
        CHECK(text.find("Command failed") != std::string::npos);
        CHECK(text.find("Command failed") == text.rfind("Command failed"));
    }
}

TEST_CASE("An OPCP result -4 without a D err_code is not a temperature notice",
          "[DeviceManager][Errors][integration]")
{
    const std::string command = GENERATE(std::string("ams_change_filament"), std::string("set_ctt"));
    CAPTURE(command);

    PrinterErrorInfo info;
    info.message = std::string("Catalogue text");
    const json reply = {{"command", command}, {"result", -4}};
    const OpcpNotice notice = compose_opcp_reply_notice(reply, true, info);

    CHECK(notice.text.empty());
    CHECK(notice.kind == OpcpNotice::Kind::Generic);
}

TEST_CASE("OPCP print temperature notices use command-specific text for their D codes",
          "[DeviceManager][Errors][integration]")
{
    PrinterErrorInfo info;
    info.message = std::string("Catalogue text");

    SECTION("ams_change_filament D001 uses the chamber text with soft_temp")
    {
        const json reply = {{"command", "ams_change_filament"}, {"result", 0}, {"err_code", 0x0300D001u}, {"soft_temp", 50}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, true, info);
        CHECK(notice.kind == OpcpNotice::Kind::Filament);
        CHECK(notice.text.Contains("chamber temperature is too high"));
        CHECK(notice.text.Contains("50"));
        CHECK_FALSE(notice.text.Contains("Catalogue text"));
    }

    SECTION("ams_change_filament D001 without soft_temp uses the chamber 45C fallback")
    {
        const json reply = {{"command", "ams_change_filament"}, {"result", 0}, {"err_code", 0x0300D001u}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, true, info);
        CHECK(notice.kind == OpcpNotice::Kind::Filament);
        CHECK(notice.text.Contains("45"));
        CHECK(notice.text.Contains("low temperature filament"));
        CHECK_FALSE(notice.text.Contains("Catalogue text"));
    }

    SECTION("ams_change_filament box D001 uses the AMS text with soft_temp")
    {
        const json reply = {{"command", "ams_change_filament"}, {"result", 0}, {"err_code", 0x0701D001u}, {"soft_temp", 50}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, true, info);
        CHECK(notice.kind == OpcpNotice::Kind::Filament);
        CHECK(notice.text.Contains("AMS temperature is too high"));
        CHECK(notice.text.Contains("50"));
        CHECK_FALSE(notice.text.Contains("Catalogue text"));
    }

    SECTION("ams_change_filament box D001 without soft_temp uses the generic box fallback")
    {
        const json reply = {{"command", "ams_change_filament"}, {"result", 0}, {"err_code", 0x0701D001u}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, true, info);
        CHECK(notice.kind == OpcpNotice::Kind::Filament);
        CHECK(notice.text.Contains("AMS temperature is too high"));
        CHECK_FALSE(notice.text.Contains("below"));
        CHECK_FALSE(notice.text.Contains("Catalogue text"));
    }

    SECTION("set_ctt D002 uses the low-temperature filament text")
    {
        const json reply = {{"command", "set_ctt"}, {"result", 0}, {"err_code", 0x0300D002u}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, true, info);
        CHECK(notice.kind == OpcpNotice::Kind::ChamberTarget);
        CHECK(notice.text.Contains("Low temperature filament"));
        CHECK(notice.text.Contains("not allowed to set the chamber temperature"));
        CHECK_FALSE(notice.text.Contains("Catalogue text"));
    }

    SECTION("set_ctt D003 uses the low chamber target text")
    {
        const json reply = {{"command", "set_ctt"}, {"result", 0}, {"err_code", 0x0300D003u}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, true, info);
        CHECK(notice.kind == OpcpNotice::Kind::ChamberTarget);
        CHECK(notice.text.Contains("below 40"));
        CHECK(notice.text.Contains("automatically be set to 0"));
        CHECK_FALSE(notice.text.Contains("Catalogue text"));
    }

    SECTION("ams_change_filament D001 in a non-print namespace uses catalogue text")
    {
        const json reply = {{"command", "ams_change_filament"}, {"result", 0}, {"err_code", 0x0300D001u}, {"soft_temp", 50}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, false, info);
        CHECK(notice.kind == OpcpNotice::Kind::Generic);
        CHECK(notice.text == wxString("Catalogue text"));
    }

    SECTION("set_ctt D002 in a non-print namespace uses catalogue text")
    {
        const json reply = {{"command", "set_ctt"}, {"result", 0}, {"err_code", 0x0300D002u}};
        const OpcpNotice notice = compose_opcp_reply_notice(reply, false, info);
        CHECK(notice.kind == OpcpNotice::Kind::Generic);
        CHECK(notice.text == wxString("Catalogue text"));
    }
}

TEST_CASE("An OPCP D notice suppresses internal and empty catalogue entries and falls back for missing ones",
          "[DeviceManager][Errors][integration]")
{
    const json reply = {{"command", "mkdir"},
                        {"result", 0},
                        {"err_code", 0x0300D0ABu},
                        {"reason", "path leaves the root"}};

    SECTION("An internal catalogue entry suppresses the notice")
    {
        PrinterErrorInfo info;
        info.message = std::string("Catalogue text");
        info.internal = true;
        const OpcpNotice notice = compose_opcp_reply_notice(reply, false, info);
        CHECK(notice.text.empty());
    }

    SECTION("An explicitly empty catalogue entry suppresses the notice")
    {
        PrinterErrorInfo info;
        info.message = std::string();
        const OpcpNotice notice = compose_opcp_reply_notice(reply, false, info);
        CHECK(notice.text.empty());
    }

    SECTION("A missing catalogue entry uses the full code and preserves the reply reason")
    {
        PrinterErrorInfo info;
        const OpcpNotice notice = compose_opcp_reply_notice(reply, false, info);
        const std::string text(notice.text.ToUTF8().data());
        CHECK(notice.kind == OpcpNotice::Kind::Generic);
        CHECK(text.find("Unknown error") != std::string::npos);
        CHECK(text.find("0300D0AB") != std::string::npos);
        CHECK(text.find("path leaves the root") != std::string::npos);
    }
}

TEST_CASE("An independent command failure with a D err_code keeps status, refusal and rollback",
          "[DeviceManager][Errors][integration]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("print_error":117538833,"message":"persistent status detail")");
    rig.manifest(R"({"flags":{"support_door_check":true}})");
    REQUIRE(object.print_error == 117538833u);
    REQUIRE(object.m_opcp_error_message == "persistent status detail");

    SECTION("A refused door change rolls back and records the refusal")
    {
        object.command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT);
        const std::string accepted = rig.agent->published_message.at("system").at("sequence_id").get<std::string>();
        REQUIRE(object.parse_json("lan", R"({"system":{"command":"set_door_stat","sequence_id":")" + accepted +
                                               R"(","result":0}})") == 0);
        object.command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_WARNING);
        const std::string refused = rig.agent->published_message.at("system").at("sequence_id").get<std::string>();
        REQUIRE(object.parse_json("lan", R"({"system":{"command":"set_door_stat","sequence_id":")" + refused +
                                               R"(","result":-19,"reason":"door sensor not ready","err_code":50384897}})") == 0);
        CHECK(object.get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT);
        CHECK(object.last_command_refusal == opcp_refusal_notice("system.set_door_stat", "door sensor not ready"));
        CHECK(object.print_error == 117538833u);
        CHECK(object.m_opcp_error_message == "persistent status detail");
    }

    SECTION("A refused files reply records its refusal and leaves status alone")
    {
        REQUIRE(object.parse_json("lan", R"({"files":{"command":"mkdir","sequence_id":"20001","result":-19,"reason":"path leaves the root","err_code":50384897}})") == 0);
        CHECK(object.last_command_refusal == opcp_refusal_notice("files.mkdir", "path leaves the root"));
        CHECK_FALSE(object.last_command_refusal.Contains("persistent status detail"));
        CHECK(object.print_error == 117538833u);
        CHECK(object.m_opcp_error_message == "persistent status detail");
    }

    SECTION("A refused home reply records its reason without the persistent status detail")
    {
        REQUIRE(object.parse_json("lan", R"({"print":{"command":"home","sequence_id":"20001","result":-19,"reason":"a job is printing","err_code":50384897}})") == 0);
        CHECK(object.last_command_refusal == wxString("The printer refused to home: a job is printing"));
        CHECK_FALSE(object.last_command_refusal.Contains("persistent status detail"));
        CHECK(object.print_error == 117538833u);
        CHECK(object.m_opcp_error_message == "persistent status detail");
    }
}

TEST_CASE("A temperature failure reply keeps its D notice path",
          "[DeviceManager][Errors][integration]")
{
    const json reply = {{"command", "ams_change_filament"},
                        {"sequence_id", "20001"},
                        {"result", -19},
                        {"err_code", 50384897},
                        {"soft_temp", 50},
                        {"reason", "nozzle clogged"}};

    StatusRig      rig;
    MachineObject& object = *rig.object;
    CHECK(object.present_opcp_reply_condition(reply, false, true) == OpcpReplyFeedback::Covered);
    CHECK(object.last_command_refusal.Contains("chamber temperature is too high"));
    CHECK(object.last_command_refusal.Contains("50"));
}

TEST_CASE("Device capabilities allow chamber temperature display and optional external spools", "[DeviceManager][integration]")
{
    DevConfig config(nullptr);
    CHECK_FALSE(config.SupportChamberTempDisplay());
    CHECK_FALSE(config.SupportChamberTempDisplayExplicit());
    CHECK(config.SupportExternalSpool());

    // An enclosure does not imply a chamber temperature sensor (e.g. P1S).
    config.ParseConfig(json{{"support_chamber", true}});
    CHECK(config.SupportChamberTempDisplay());
    CHECK_FALSE(config.SupportChamberTempDisplayExplicit());

    config.ParseConfig(json{{"support_chamber_temp_display", true}, {"support_external_spool", false}});
    CHECK(config.SupportChamberTempDisplay());
    CHECK(config.SupportChamberTempDisplayExplicit());
    CHECK_FALSE(config.SupportExternalSpool());

    // Partial status updates must not reset advertised capabilities.
    config.ParseConfig(json::object());
    CHECK(config.SupportChamberTempDisplay());
    CHECK(config.SupportChamberTempDisplayExplicit());
    CHECK_FALSE(config.SupportExternalSpool());

    config.ParseConfig(json{{"support_chamber_temp_display", false}, {"support_external_spool", true}});
    CHECK_FALSE(config.SupportChamberTempDisplay());
    CHECK_FALSE(config.SupportChamberTempDisplayExplicit());
    CHECK(config.SupportExternalSpool());
}

TEST_CASE("A print host reuses another dev_id's entry for its address only from the active agent", "[DeviceManager][integration]")
{
    ScopedAppConfig app_config;
    auto agent_a = std::make_shared<TestPrinterAgent>("integration-agent-a");
    NetworkAgent network(nullptr, agent_a);
    DeviceManager manager(&network, false, &app_config.config);

    // Bound from the Device tab: saved under the printer's own id, not its address.
    BBLocalMachine machine;
    machine.dev_id   = "integration-serial";
    machine.dev_name = "Integration printer";
    machine.dev_ip   = "192.0.2.10";
    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "access-code") != nullptr);

    std::string dev_id = "192.0.2.10";
    CHECK(manager.find_local_machine_for_host("integration-agent-b", dev_id) == nullptr);
    CHECK(dev_id == "192.0.2.10");

    MachineObject* found = manager.find_local_machine_for_host("integration-agent-a", dev_id);
    REQUIRE(found != nullptr);
    CHECK(found->get_dev_id() == "integration-serial");
    CHECK(dev_id == "integration-serial");

    // An entry saved under dev_id itself is found for any agent.
    dev_id = "integration-serial";
    CHECK(manager.find_local_machine_for_host("integration-agent-b", dev_id) == found);
}

TEST_CASE("Only an unbound or another preset's LAN entry moves to the active printer agent", "[DeviceManager]")
{
    auto [owner, dev_id, connection, expected] = GENERATE(table<std::string, std::string, std::string, bool>({
        {"moonraker", "192.0.2.10", "lan", true},
        {"orca", "192.0.2.10", "lan", true},
        {"orca", "integration-serial", "lan", true},
        {"snapmaker", "192.0.2.10", "lan", false},
        {"bbl", "192.0.2.10", "lan", false},
        {"moonraker", "integration-serial", "lan", false},
        {"moonraker", "192.0.2.10", "cloud", false},
    }));
    CAPTURE(owner, dev_id, connection);

    MachineObject machine(nullptr, nullptr, "Saved printer", dev_id, "192.0.2.10");
    machine.printer_agent_id    = owner;
    machine.dev_connection_type = connection;

    CHECK(DeviceManager::local_machine_needs_rebind(machine, "snapmaker") == expected);
}

// Status fields and manifest flags the device layer reads for the print options, the airflow, the
// extension modules and the printer's own settings.
namespace {
int reported_option(MachineObject* object, PrintOptionEnum option)
{
    const PrintOptionData* data = object->GetPrintOptions()->GetDetectionOption(option);
    REQUIRE(data != nullptr);
    return data->current_detect_value;
}

bool reported_option_offered(MachineObject* object, PrintOptionEnum option)
{
    const PrintOptionData* data = object->GetPrintOptions()->GetDetectionOption(option);
    REQUIRE(data != nullptr);
    return data->is_support_detect;
}
} // namespace

TEST_CASE("An OPCP printer's status fields reach the device model", "[DeviceManager][integration]")
{
    StatusRig rig;
    rig.report(0, R"("gcode_state":"RUNNING","print_percent":42,"stg_cd":95,
        "device":{"mode":"laser","extension_modules":[{"id":"tool","kind":"fan","mount_state":"mounted"}],
                  "airflow":{"mode":"cooling","cooling_filter_enabled":true,
                             "parts":[{"id":"inner","kind":"fan","function":"recirculation","state_percent":50,"min_percent":10,"max_percent":100}],
                             "modes":[{"mode":"cooling","manual_parts":["inner"]}]},
                  "settings":{"door_open_check":2,"save_remote_print_file_to_storage":true,"lamp_close_recheck":true}},
        "upgrade_state":{"consistency_request":true},
        "print_options":{"idle_heating_protection":true,"nozzle_blob_detect":true},
        "xcam":{"plate_offset_switch":true,"fod_check":false,"model_movement_check":true})");
    MachineObject* object = rig.object;

    CHECK(object->mc_print_percent == 42);
    CHECK(object->get_stage_remaining_seconds() == 95);
    CHECK_FALSE(object->is_fdm_type());
    CHECK(object->GetExtensionTool().lock()->IsToolTypeFanF000());
    CHECK(object->GetExtensionTool().lock()->IsMounted());

    const AirDuctData airflow = object->GetFan()->GetAirDuctData();
    CHECK(airflow.curren_mode == 0);
    CHECK(airflow.IsCoolingFilerOn());
    REQUIRE(airflow.modes.size() == 1);
    REQUIRE(airflow.parts.size() == 1);
    CHECK(airflow.modes.at(0).ctrl == std::vector<int>{airflow.parts[0].id});
    CHECK(airflow.parts[0].state == 50);
    CHECK(airflow.parts[0].range_start == 10);
    CHECK(airflow.parts[0].range_end == 100);

    CHECK(object->get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT);
    CHECK(object->get_save_remote_print_file_to_storage());
    CHECK(object->GetLamp()->HasLampCloseRecheck());
    CHECK(object->upgrade_consistency_request);
    CHECK(object->GetPrintOptions()->GetIdelHeatingProtectEenabled() == 1);
    CHECK(reported_option(object, PrintOptionEnum::Smart_Nozzle_Blob_Detection) == 1);
    CHECK(reported_option(object, PrintOptionEnum::Buildplate_Align_Detection) == 1);
    CHECK(reported_option(object, PrintOptionEnum::FOD_Check_Detection) == 0);
    CHECK(reported_option(object, PrintOptionEnum::Displacement_Detection) == 1);
}

TEST_CASE("An OPCP status field of the wrong type is skipped, not the report", "[DeviceManager][integration]")
{
    StatusRig rig;
    rig.report(0, R"("gcode_state":"RUNNING","print_percent":42,"stg_cd":"95",
        "device":{"mode":1,"extension_modules":"fan","airflow":[],
                  "settings":{"door_open_check":7,"save_remote_print_file_to_storage":1,"lamp_close_recheck":"on"}},
        "upgrade_state":{"consistency_request":"yes"},
        "print_options":{"idle_heating_protection":1,"nozzle_blob_detect":9},"xcam":{"plate_offset_switch":1})");
    MachineObject* object = rig.object;

    // The report itself was read.
    CHECK(object->mc_print_percent == 42);
    CHECK(object->get_stage_remaining_seconds() == 0);
    CHECK(object->is_fdm_type());
    CHECK_FALSE(object->GetExtensionTool().lock()->IsToolTypeFanF000());
    CHECK(object->GetFan()->GetAirDuctData().modes.empty());
    CHECK(object->get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_DISABLE);
    CHECK_FALSE(object->get_save_remote_print_file_to_storage());
    CHECK_FALSE(object->GetLamp()->HasLampCloseRecheck());
    CHECK_FALSE(object->upgrade_consistency_request);
    CHECK(object->GetPrintOptions()->GetIdelHeatingProtectEenabled() == -1);
    CHECK(reported_option(object, PrintOptionEnum::Smart_Nozzle_Blob_Detection) == -1);
    CHECK(reported_option(object, PrintOptionEnum::Buildplate_Align_Detection) == -1);
}

TEST_CASE("An OPCP manifest's option flags offer their options", "[DeviceManager][integration]")
{
    StatusRig rig;
    MachineObject* object = rig.object;
    rig.manifest(R"({"flags":{"support_idle_heating_protection":true,"support_cooling_filter":true,"support_airflow_control":true,
                              "support_nozzle_blob_detect":true,"support_xcam_plate_offset_switch":true,
                              "support_xcam_fod_check":true,"support_xcam_model_movement_check":true,
                              "support_filament_change_abort":true}})");
    CHECK(object->is_support_idelheadingprotect_detection);
    CHECK(object->is_support_fila_change_abort);
    REQUIRE(object->opcp_manifest_filament_change_abort.has_value());
    CHECK(*object->opcp_manifest_filament_change_abort);
    CHECK(object->GetFan()->GetAirDuctData().IsSupportCoolingFilter());
    CHECK(object->GetFan()->GetSupportAirduct());
    CHECK(object->is_support_nozzle_blob_detection);
    CHECK(reported_option_offered(object, PrintOptionEnum::Buildplate_Align_Detection));
    CHECK(reported_option_offered(object, PrintOptionEnum::FOD_Check_Detection));
    CHECK(reported_option_offered(object, PrintOptionEnum::Displacement_Detection));

    // An explicit false hides Stop, distinct from a manifest that omits the flag.
    rig.manifest(R"({"flags":{"support_filament_change_abort":false}})");
    CHECK_FALSE(object->is_support_fila_change_abort);
    REQUIRE(object->opcp_manifest_filament_change_abort.has_value());
    CHECK_FALSE(*object->opcp_manifest_filament_change_abort);

    // A manifest is sent whole: one that leaves the flags out, or does not send them as booleans, offers none.
    rig.manifest(R"({"flags":{"support_idle_heating_protection":1,"support_xcam_plate_offset_switch":"true"}})");
    CHECK_FALSE(object->is_support_idelheadingprotect_detection);
    CHECK_FALSE(object->is_support_fila_change_abort);
    CHECK_FALSE(object->opcp_manifest_filament_change_abort.has_value());
    CHECK_FALSE(object->GetFan()->GetAirDuctData().IsSupportCoolingFilter());
    CHECK_FALSE(object->GetFan()->GetSupportAirduct());
    CHECK_FALSE(object->is_support_nozzle_blob_detection);
    CHECK_FALSE(reported_option_offered(object, PrintOptionEnum::Buildplate_Align_Detection));
    CHECK_FALSE(reported_option_offered(object, PrintOptionEnum::FOD_Check_Detection));
    CHECK_FALSE(reported_option_offered(object, PrintOptionEnum::Displacement_Detection));
}

TEST_CASE("Native settings refresh preserves genuine native temperature limits", "[DeviceManager][OPCP][additive]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, R"("gcode_state":"IDLE","bed_temperature_limit":90,"nozzle_temp_range":[0,300],
        "bed_temp_range":[0,120])");
    CHECK(object.bed_temperature_limit == 90);
    CHECK(object.nozzle_temp_range == std::vector<int>{0, 300});
    CHECK(object.bed_temp_range == std::vector<int>{0, 120});

    object.reload_printer_settings();
    CHECK(object.bed_temperature_limit == 90);
    CHECK(object.nozzle_temp_range == std::vector<int>{0, 300});
    CHECK(object.bed_temp_range == std::vector<int>{0, 120});
}

TEST_CASE("Malformed airflow parts are ignored without touching the fan state", "[DeviceManager][OPCP][additive]")
{
    StatusRig rig;
    DevFan&   fan = *rig.object->GetFan();
    rig.manifest(R"({"flags":{"support_airflow_control":true}})");
    rig.report_fields(0, json{{"device", {{"airflow", {{"mode", "cooling"}, {"modes", json::array()},
                                                         {"parts", json::array({json::object()})}}}}}});
    CHECK(fan.GetSupportAirduct());
    CHECK(fan.GetAirDuctData().parts.empty());
    fan.PrepareFanControls();
    CHECK(fan.GetAirDuctData().parts.empty());
}

TEST_CASE("Rejected native tool block retains tools and does not fall through to flat readers",
          "[DeviceManager][OPCP][phase5]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // Seed one canonical tool with filament present and a canonical refill group.
    json seed = opcp_tools(1);
    seed["info"][0]["info"] = (1 << 3) | (1 << 1) | (1 << 16);
    seed["info"][0]["temp"] = 0;
    json seed_fields                    = json::parse("{" + device_fields(seed) + "}");
    seed_fields["nozzle_temper"]        = 20.0;
    seed_fields["nozzle_target_temper"] = 25.0;
    const json backup_group = {{"tool_id", "T0"},
                               {"slots", json::array({json{{"ams_id", 0}, {"slot_id", 0}},
                                                      json{{"ams_id", 0}, {"slot_id", 1}}})}};
    seed_fields["ams"] = json{{"ams", json::array()}, {"backup_groups", json::array({backup_group})}};
    rig.report_fields(0, seed_fields);
    REQUIRE(object.GetExtderSystem()->GetTotalExtderCount() == 1);
    CHECK(object.GetExtderSystem()->GetExtderById(0)->GetCurrentTemp() == 20);
    CHECK(object.GetExtderSystem()->GetExtderById(0)->HasFilamentInExt());
    const auto backup_groups = object.GetExtderSystem()->GetBackupGroupsForTool(0);
    REQUIRE(backup_groups.size() == 1);
    REQUIRE(backup_groups[0].size() == 2);
    CHECK(backup_groups[0][0] == std::make_pair(0, 0));
    CHECK(backup_groups[0][1] == std::make_pair(0, 1));

    // A gapped canonical block is rejected; the flat fields in the same report must not apply.
    json bad = opcp_tools(2);
    bad["info"][1]["id"] = 2;
    json bad_fields = json::parse("{" + device_fields(bad) + "}");
    bad_fields["nozzle_temper"] = 99.0;
    bad_fields["nozzle_target_temper"] = 99.0;
    // Rejection also keeps the previous tool's filament presence and the slot group's refill state.
    bad_fields["ams"] = seed_fields["ams"];
    rig.report_fields(0, bad_fields);
    CHECK(object.GetExtderSystem()->GetTotalExtderCount() == 1);
    CHECK(object.GetExtderSystem()->GetExtderById(0)->GetCurrentTemp() == 20);
    CHECK(object.GetExtderSystem()->GetExtderById(0)->GetTargetTemp() == 25);
    CHECK(object.GetExtderSystem()->GetExtderById(0)->HasFilamentInExt());
    const auto kept_groups = object.GetExtderSystem()->GetBackupGroupsForTool(0);
    REQUIRE(kept_groups.size() == 1);
    REQUIRE(kept_groups[0].size() == 2);
    CHECK(kept_groups[0][0] == std::make_pair(0, 0));
    CHECK(kept_groups[0][1] == std::make_pair(0, 1));

    // A later valid canonical block replaces the tools normally.
    rig.report_fields(0, json::parse("{" + device_fields(opcp_tools(2, 1)) + "}"));
    CHECK(object.GetExtderSystem()->GetTotalExtderCount() == 2);
    CHECK(object.GetExtderSystem()->GetCurrentExtderId() == 1);
    // Its full withdrawal returns to one tool.
    rig.report_fields(0, json{{"gcode_state", "IDLE"}});
    CHECK(object.GetExtderSystem()->GetTotalExtderCount() == 1);
}

TEST_CASE("OPCP spare nozzles reuse accepted-entry decoding and keep canonical IDs",
          "[DeviceManager][OPCP][phase5]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    json nozzle = json::object();
    nozzle["info"] = json::array({
        json{{"id", 0}, {"diameter", 0.4}, {"type", "HS01"}, {"stat", 0}, {"wear", 0.25},
             {"fila_id", "GFA00"}, {"color_m", "FF0000FF"}, {"p_t", 12}, {"temp", 120}},
        json{{"id", 16}, {"diameter", 0.6}, {"type", "HH01"}, {"stat", 0}, {"wear", 0.5},
             {"fila_id", "GFB00"}, {"color_m", "00FF00FF"}, {"p_t", 34}, {"temp", 130}}});
    rig.report_fields(0, json::parse(std::string("{") + device_fields(opcp_tools(1), nozzle) + "}"));
    const auto& mounted = object.GetNozzleSystem()->GetExtNozzles();
    REQUIRE(mounted.size() == 1);
    const auto& spares = object.GetNozzleSystem()->GetOpcpSpareNozzles();
    REQUIRE(spares.size() == 1);
    const DevNozzle& spare = spares.at(16);
    CHECK(spare.GetNozzleId() == 16);
    CHECK(spare.GetNozzleDiameter() == 0.6f);
    CHECK(spare.GetNozzleWear() == 0.5f);
    CHECK(spare.GetFilamentId() == "GFB00");
    CHECK(spare.GetFilamentColor() == "00FF00FF");
    CHECK(spare.GetNozzlePrintTime() == 34);
    CHECK(object.GetNozzleSystem()->GetRackNozzles().empty());
}

TEST_CASE("Native AMS additive masks and zones apply once without deciding tray existence",
          "[DeviceManager][OPCP][phase5]")
{
    StatusRig rig;
    json fields = json::parse("{" + slot_group({{0, 4}}) + "}");
    fields["ams"]["ams_exist_bits"] = "ff";
    fields["ams"]["tray_exist_bits"] = "0";
    fields["ams"]["ams"][0]["zone_info"] = json::array({
        {{"zone_id", 3}, {"zone_slots", json::array({0, 1})}, {"temp", "28.5"}, {"humidity", "2"}}});
    rig.report_fields(0, fields);
    DevAms* unit = rig.object->GetFilaSystem()->GetAmsById("0");
    REQUIRE(unit != nullptr);
    // Four listed trays exist even though the additive mask claims none.
    CHECK(unit->GetTrays().size() == 4);
    CHECK(unit->GetTrays().at("0")->is_exists);
    CHECK(unit->GetTrays().at("3")->is_exists);
    // Additive mask and zone were consumed once by the native domain reader.
    CHECK(rig.object->ams_exist_bits == 0xff);
    CHECK(rig.object->tray_exist_bits == 0);
    REQUIRE(unit->GetZones().count(3) == 1);
    CHECK(unit->GetZones().at(3).zone_slots == std::set<int>{0, 1});
}

TEST_CASE("External slot omission replaces omitted native holders",
          "[DeviceManager][integration][phase5]")
{
    StatusRig rig;
    rig.report_fields(0, json{{"vir_slot", json::array({
        {{"id", "255"}, {"tray_type", "PLA"}, {"tray_info_idx", "OFDSrzZ8"}, {"tray_color", "FF0000FF"}},
        {{"id", "254"}, {"tray_type", "PLA"}, {"tray_info_idx", "OFDSrzZ8"}, {"tray_color", "00FF00FF"}}})}});
    REQUIRE(rig.object->vt_slot.size() >= 2);
    rig.report_fields(1, json{{"vir_slot", json::array({
        {{"id", "255"}, {"tray_type", "PLA"}, {"tray_info_idx", "OFDSrzZ8"}, {"tray_color", "FF0000FF"}}})}});
    CHECK(rig.object->vt_slot.size() == 1);
    CHECK_FALSE(rig.object->vt_slot[0].is_slot_placeholder);
}

TEST_CASE("Manifest topology replay does not consume native tray holds", "[DeviceManager][OPCP][phase5]")
{
    StatusRig rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report_fields(0, json::parse("{" + slot_group({{0, 4}}) + "}"));
    DevAms* unit = object.GetFilaSystem()->GetAmsById("0");
    REQUIRE(unit != nullptr);
    REQUIRE(unit->GetTrays().count("0") == 1);
    unit->GetTrays().at("0")->hold_count = 2;

    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    CHECK(unit->GetTrays().at("0")->hold_count == 2);
}

TEST_CASE("Print replies keep numeric results and err_code independent and string outcomes command-specific",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    // A successful result carrying a D err_code still applies its successful state update.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get_result","sequence_id":"20064",
        "result":0,"err_code":50384898,"nozzle_diameter":"0.4","filaments":[
            {"filament_id":"OFDSrzZ8","setting_id":"","ams_id":0,"slot_id":1,"k_value":"0.038","n_coef":"0","confidence":0}]}})") == 0);
    CHECK(object.get_pa_calib_result);
    REQUIRE(object.pa_calib_results.size() == 1);

    // A legacy string outcome is not synthesized into an OPCP integer result or generic refusal.
    object.last_command_refusal.clear();
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali","sequence_id":"20061",
        "result":"fail","reason":"Selected diameter and machine diameter do not match"}})") == 0);
    CHECK(object.last_command_refusal.empty());
}

TEST_CASE("AMS slot edit acknowledgments resolve the pair, recompute empty state and keep optimistic holds",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    json group = json::parse("{" + slot_group({{0, 4}}) + "}");
    json empty_tray = opcp_tray(2);
    // A configured, explicitly empty slot: empty type/id, zero colour and zero temperatures.
    empty_tray["tray_type"]        = "";
    empty_tray["tray_info_idx"]    = "";
    empty_tray["tray_color"]       = "00000000";
    empty_tray["nozzle_temp_min"]  = "0";
    empty_tray["nozzle_temp_max"]  = "0";
    group["ams"]["ams"][0]["tray"][2] = empty_tray;
    rig.report_fields(0, group);
    DevAms* unit = object.GetFilaSystem()->GetAmsById("0");
    REQUIRE(unit != nullptr);
    REQUIRE(unit->GetTrays().count("0") == 1);
    REQUIRE(unit->GetTrays().count("2") == 1);
    DevAmsTray* slot0 = unit->GetTrays().at("0");
    DevAmsTray* slot2 = unit->GetTrays().at("2");
    REQUIRE(slot2->is_exists);
    REQUIRE(slot2->is_empty);
    const std::string slot0_color = slot0->color;
    const std::string slot0_setting = slot0->setting_id;
    slot0->hold_count = 0;
    slot2->hold_count = 0;

    // OPCP may omit tray_id; ams_id/slot_id name the stored slot alone.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"ams_filament_setting","sequence_id":"20001",
        "result":0,"ams_id":0,"slot_id":2,"setting_id":"preset-2","tray_info_idx":"OFDSrzZ8","tray_type":"PLA",
        "tray_color":"FF0000FF","nozzle_temp_min":190,"nozzle_temp_max":230}})") == 0);
    CHECK(object.ams_version == -1);
    CHECK(slot2->setting_id == "OFDSrzZ8");
    CHECK(slot2->filament_setting_id == "preset-2");
    CHECK(slot2->color == "FF0000FF");
    CHECK(slot2->wx_color.Red() == 0xFF);
    CHECK(slot2->wx_color.Green() == 0);
    CHECK(slot2->wx_color.Blue() == 0);
    CHECK(slot2->nozzle_temp_min == "190");
    CHECK(slot2->nozzle_temp_max == "230");
    CHECK(slot2->is_exists);
    CHECK_FALSE(slot2->is_empty);
    CHECK(slot2->hold_count > 0);
    // Slot 0 was not the addressed slot.
    CHECK(slot0->setting_id == slot0_setting);
    CHECK(slot0->color == slot0_color);
    CHECK(slot0->hold_count == 0);
}

TEST_CASE("Native print option, xcam, camera media and upgrade acknowledgments are echoed once",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.xcam_ai_monitoring_hold_start = 0;
    REQUIRE(object.parse_json("lan", R"({"xcam":{"command":"xcam_control_set","sequence_id":"20002",
        "module_name":"printing_monitor","control":true,"halt_print_sensitivity":"high"}})") == 0);
    CHECK(object.xcam_ai_monitoring);
    CHECK(object.xcam_ai_monitoring_sensitivity == "high");

    object.xcam_auto_recovery_hold_start = 0;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"print_option","sequence_id":"20003",
        "auto_recovery":true}})") == 0);
    CHECK(object.xcam_auto_recovery_step_loss);

    REQUIRE(object.parse_json("lan", R"({"camera":{"command":"ipcam_get_media_info","sub_command":"is_timelapse_storage_enough",
        "result":-1,"is_enough":true,"file_count":3}})") == 0);
    CHECK(object.timelapse_storage_check_done);
    CHECK(object.timelapse_storage_check_result == -1);
    CHECK(object.timelapse_storage_file_count == 3);

    REQUIRE(object.parse_json("lan", R"({"upgrade":{"command":"upgrade_confirm","sequence_id":"20004","result":0}})") == 0);
    CHECK(object.upgrade_display_state == DevFirmwareUpgradingState::UpgradingInProgress);
    CHECK(object.upgrade_display_hold_count == HOLD_COUNT_MAX);
}

TEST_CASE("Project preparation and project file guards keep existing job state",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"project_prepare","job_id":"77","result":0}})") == 0);
    CHECK(object.job_id_ == "77");

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"project_prepare","job_id":"88","result":-19,"reason":"busy"}})") == 0);
    CHECK(object.job_id_ == "77");
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"project_prepare","job_id":"99","result":"FAIL"}})") == 0);
    CHECK(object.job_id_ == "77");

    object.last_command_refusal.clear();
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"project_file","sequence_id":"20005","result":"FAIL"}})") == 0);
    CHECK(object.last_command_refusal.empty());
}

TEST_CASE("Calibration row readers preserve nozzle metadata without inventing missing slot addresses",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(1)));
    object.cali_version = 3;
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string sequence_id = json::parse(rig.agent->sent.back().second).at("print").at("sequence_id");

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + sequence_id +
        R"(","result":0,"filaments":[
          {"filament_id":"OFDSrzZ8","name":"PLA 0.4","cali_idx":3,"nozzle_diameter":"0.4","nozzle_pos":7,
           "nozzle_sn":"SN-7","nozzle_id":"HS00-0.4","k_value":"0.040","n_coef":"0.001","confidence":2},
          {"filament_id":"OFDSrzZ8","name":"ams only","ams_id":1,"nozzle_diameter":"0.4","k_value":0.03,"n_coef":0},
          {"filament_id":"OFDSrzZ8","name":"slot pair","ams_id":1,"slot_id":2,"nozzle_diameter":"0.4","k_value":0.02,"n_coef":0},
          {"filament_id":"OFDSrzZ8","name":"null ams","ams_id":null,"slot_id":2,"nozzle_diameter":"0.4","k_value":0.01,"n_coef":0}]}})") == 0);
    REQUIRE(object.pa_calib_tab.size() == 4);
    const PACalibResult& first = object.pa_calib_tab[0];
    CHECK(first.nozzle_pos_id == 7);
    CHECK(first.nozzle_sn == "SN-7");
    CHECK(first.nozzle_id == "HS00-0.4");
    CHECK(first.confidence == 2);
    CHECK_THAT(first.k_value, Catch::Matchers::WithinAbs(0.040, 1e-6));
    CHECK_THAT(first.n_coef, Catch::Matchers::WithinAbs(0.001, 1e-6));
    CHECK(first.tray_id == -1); // no slot address reported
    CHECK(first.ams_id == -1);
    CHECK(first.slot_id == -1);
    CHECK(object.pa_calib_tab[1].tray_id == -1); // ams_id alone does not invent slot 0
    CHECK(object.pa_calib_tab[1].ams_id == 1);
    CHECK(object.pa_calib_tab[1].slot_id == -1);
    CHECK(object.pa_calib_tab[1].confidence == 0); // omitted confidence is a usable result
    CHECK(object.pa_calib_tab[2].tray_id == opcp_slot_key(1, 2));
    CHECK(object.pa_calib_tab[3].tray_id == -1); // explicit null ams_id never packs a negative slot
    CHECK(object.pa_calib_tab[3].ams_id == -1);
    CHECK(object.pa_calib_tab[3].slot_id == 2);

    // A history edit keeps a known pair but does not fabricate one for a missing address.
    PACalibResult edited = object.pa_calib_tab[0];
    edited.tray_id = -1;
    REQUIRE(object.command_set_pa_calibration({edited}, true) == 0);
    const json missing = rig.agent->published_message.at("print").at("filaments").at(0);
    CHECK_FALSE(missing.contains("ams_id"));
    CHECK_FALSE(missing.contains("slot_id"));
    edited = object.pa_calib_tab[2];
    edited.tray_id = -1;
    REQUIRE(object.command_set_pa_calibration({edited}, true) == 0);
    const json known = rig.agent->published_message.at("print").at("filaments").at(0);
    CHECK(known.at("ams_id") == 1);
    CHECK(known.at("slot_id") == 2);

    // Flow results likewise keep an unknown address unknown instead of defaulting to slot 0,0.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"flowrate_get_result","sequence_id":"20067","result":0,
        "nozzle_diameter":"0.4","filaments":[{"filament_id":"OFDSrzZ8","flow_ratio":"0.975"}]}})") == 0);
    REQUIRE(object.flow_ratio_results.size() == 1);
    CHECK(object.flow_ratio_results[0].tray_id == -1);
    CHECK(object.flow_ratio_results[0].confidence == 0);
}

TEST_CASE("key_field_only keeps partial status fields and defers detailed parsing and state changes",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.m_gcode_file = "auto_cali_for_user.gcode";
    const std::string payload = R"({"print":{"command":"push_status","msg":0,"gcode_state":"FINISH",
        "gcode_file":"auto_cali_for_user.gcode","stg_cur":66,
        "upgrade_state":{"status":"DOWNLOADING"},"print_options":{"sound_enable":true},"chamber_temper":40}})";
    REQUIRE(object.parse_json("lan", payload, true) == 0);
    CHECK(object.stage_curr == 66);
    CHECK(object.upgrade_status == "DOWNLOADING");
    CHECK_FALSE(object.xcam_allow_prompt_sound);
    CHECK(object.chamber_temp != 40.0f);
    CHECK_FALSE(object.calibration_done);

    REQUIRE(object.parse_json("lan", payload, false) == 0);
    CHECK(object.calibration_done);
    CHECK(object.xcam_allow_prompt_sound);
    CHECK(object.chamber_temp == 40.0f);
}

TEST_CASE("Virtual-tray replies are safe when the printer reported no external slots",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(1)));
    object.vt_slot.clear();

    object.extrusion_cali_set_tray_id = -1;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_set","sequence_id":"20001",
        "result":0,"tray_id":255,"k_value":"0.040","n_coef":"0.0"}})") == 0);
    CHECK(object.extrusion_cali_set_tray_id == 255);
    CHECK(object.vt_slot.empty());

    object.ams_version = 5;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"ams_filament_setting","sequence_id":"20002",
        "result":0,"ams_id":255,"slot_id":0,"tray_info_idx":"OFDSrzZ8","tray_type":"PLA",
        "tray_color":"FF0000FF","nozzle_temp_min":190,"nozzle_temp_max":230}})") == 0);
    CHECK(object.ams_version == -1);
    CHECK(object.vt_slot.empty());
}

TEST_CASE("Numeric reply results do not throw and keep later processing",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;

    object.camera_timelapse             = false;
    object.camera_timelapse_hold_count   = 0;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"project_file","sequence_id":"20005","result":0},
        "camera":{"command":"ipcam_timelapse","control":"enable"}})") == 0);
    CHECK(object.camera_timelapse);

    object.camera_timelapse           = false;
    object.camera_timelapse_hold_count = 0;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali","sequence_id":"20061",
        "result":-19,"reason":"x"},"camera":{"command":"ipcam_timelapse","control":"enable"}})") == 0);
    CHECK(object.camera_timelapse);

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get_result","sequence_id":"20064",
        "result":0,"reason":"ok","nozzle_diameter":"0.4","filaments":[
            {"filament_id":"OFDSrzZ8","k_value":"0.030","n_coef":"0","tray_id":5}]}})") == 0);
    CHECK(object.get_pa_calib_result);
    REQUIRE(object.pa_calib_results.size() == 1);
    CHECK(object.pa_calib_results[0].confidence == 0);
    CHECK(object.pa_calib_results[0].tray_id == 5);

    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string success_sequence = rig.agent->published_message.at("print").at("sequence_id").get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + success_sequence +
        R"(","result":0,"reason":"ok","nozzle_diameter":"0.4","filaments":[
            {"filament_id":"OFDSrzZ8","k_value":"0.031","n_coef":"0","ams_id":0,"slot_id":1,"extruder_id":0}]}})") == 0);
    CHECK(object.has_get_pa_calib_tab);
    REQUIRE(object.pa_calib_tab.size() == 1);
    CHECK(object.pa_calib_tab[0].confidence == 0);
    CHECK(object.pa_calib_tab[0].ams_id == 0);
    CHECK(object.pa_calib_tab[0].slot_id == 1);
    CHECK_FALSE(object.request_tab_from_bbs);

    object.cali_version      = 4;
    object.last_cali_version = -2;
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string failure_sequence = rig.agent->published_message.at("print").at("sequence_id").get<std::string>();
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + failure_sequence +
        R"(","result":-19,"reason":"busy","nozzle_diameter":"0.4","filaments":[
            {"filament_id":"OFDSrzZ8","k_value":"0.032","n_coef":"0","ams_id":0,"slot_id":1,"extruder_id":0}]}})") == 0);
    CHECK_FALSE(object.has_get_pa_calib_tab);
    CHECK(object.pa_calib_tab.empty());
    CHECK(object.last_cali_version == -2);
    CHECK_FALSE(object.request_tab_from_bbs);

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get_result","sequence_id":"20067",
        "result":-19,"reason":"busy","nozzle_diameter":"0.4","filaments":[
            {"filament_id":"OFDSrzZ8","k_value":"0.032","n_coef":"0","ams_id":0,"slot_id":1}]}})") == 0);
    CHECK_FALSE(object.get_pa_calib_result);
    CHECK(object.pa_calib_results.empty());
}

TEST_CASE("Flow results map special AMS tray ids without flat multiplication",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"flowrate_get_result","sequence_id":"20067",
        "result":0,"reason":"ok","nozzle_diameter":"0.4","filaments":[
            {"ams_id":128,"slot_id":0,"tray_id":128,"filament_id":"OFDSrzZ8","setting_id":"","flow_ratio":"0.975","confidence":0}]}})") == 0);
    REQUIRE(object.flow_ratio_results.size() == 1);
    CHECK(object.flow_ratio_results[0].tray_id == 128);

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"flowrate_get_result","sequence_id":"20068",
        "result":0,"reason":"ok","nozzle_diameter":"0.4","filaments":[
            {"ams_id":128,"slot_id":0,"filament_id":"OFDSrzZ8","setting_id":"","flow_ratio":"0.980","confidence":0}]}})") == 0);
    REQUIRE(object.flow_ratio_results.size() == 1);
    CHECK(object.flow_ratio_results[0].tray_id == 128);

    // A failed numeric reply does not make results available or import its rows.
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"flowrate_get_result","sequence_id":"20069",
        "result":-19,"reason":"busy","nozzle_diameter":"0.4","filaments":[
            {"ams_id":128,"slot_id":0,"tray_id":128,"filament_id":"OFDSrzZ8","setting_id":"","flow_ratio":"0.990","confidence":0}]}})") == 0);
    CHECK_FALSE(object.get_flow_calib_result);
    CHECK(object.flow_ratio_results.empty());
}

TEST_CASE("Failed native replies do not apply echoed settings or unrelated xcam commands",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.topology(opcp_topology({{0, 4, {"T0"}}}));
    rig.report_fields(0, json::parse("{" + slot_group({{0, 4}}) + "}"));
    DevAms* unit = object.GetFilaSystem()->GetAmsById("0");
    REQUIRE(unit != nullptr);
    DevAmsTray* slot = unit->GetTrays().at("1");
    const std::string old_setting = slot->setting_id;
    const std::string old_color   = slot->color;
    const int         old_cali    = slot->cali_idx;
    slot->hold_count = 0;
    object.ams_version = 5;

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"ams_filament_setting","sequence_id":"20001",
        "result":-19,"ams_id":0,"slot_id":1,"tray_info_idx":"OFYPdQJh","tray_type":"PETG",
        "tray_color":"00FF00FF","nozzle_temp_min":240,"nozzle_temp_max":260}})") == 0);
    CHECK(object.ams_version == 5);
    CHECK(slot->setting_id == old_setting);
    CHECK(slot->color == old_color);
    CHECK(slot->hold_count == 0);

    object.xcam_ai_monitoring             = false;
    object.xcam_ai_monitoring_sensitivity = "low";
    object.xcam_ai_monitoring_hold_start  = 0;
    REQUIRE(object.parse_json("lan", R"({"xcam":{"command":"xcam_control_set","sequence_id":"20002",
        "result":-19,"module_name":"printing_monitor","control":true,"halt_print_sensitivity":"high"}})") == 0);
    CHECK_FALSE(object.xcam_ai_monitoring);
    CHECK(object.xcam_ai_monitoring_sensitivity == "low");

    // An unrelated xcam command carrying detector-like fields changes nothing.
    object.xcam_ai_monitoring_hold_start = 0;
    REQUIRE(object.parse_json("lan", R"({"xcam":{"command":"xcam_get","sequence_id":"20003",
        "module_name":"printing_monitor","control":true,"halt_print_sensitivity":"high"}})") == 0);
    CHECK_FALSE(object.xcam_ai_monitoring);
    CHECK(object.xcam_ai_monitoring_sensitivity == "low");

    object.xcam_auto_recovery_step_loss = false;
    object.xcam_auto_recovery_hold_start = 0;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"print_option","sequence_id":"20004",
        "result":-19,"auto_recovery":true}})") == 0);
    CHECK_FALSE(object.xcam_auto_recovery_step_loss);

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_sel","sequence_id":"20005",
        "result":-19,"ams_id":0,"slot_id":1,"cali_idx":4}})") == 0);
    CHECK(slot->cali_idx == old_cali);

    DevAmsTray* vt = object.get_vt_slot("255");
    REQUIRE(vt != nullptr);
    const float old_k = vt->k;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_set","sequence_id":"20007",
        "result":-19,"tray_id":255,"k_value":"0.040","n_coef":"0.0"}})") == 0);
    CHECK(vt->k == old_k);

    object.upgrade_display_state       = DevFirmwareUpgradingState::UpgradingUnavaliable;
    object.upgrade_display_hold_count  = 0;
    REQUIRE(object.parse_json("lan", R"({"upgrade":{"command":"upgrade_confirm","sequence_id":"20006","result":-19}})") == 0);
    CHECK(object.upgrade_display_state == DevFirmwareUpgradingState::UpgradingUnavaliable);
}

TEST_CASE("Malformed sequence ids do not consume a pending pressure-advance read",
          "[DeviceManager][OPCP][phase6]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    rig.report(0, device_fields(opcp_tools(1)));
    object.cali_version = 3;
    REQUIRE(object.command_get_opcp_pa_table() == 0);
    const std::string sequence_id = json::parse(rig.agent->sent.back().second).at("print").at("sequence_id");

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + sequence_id +
        R"(junk","result":0,"filaments":[{"filament_id":"OFDSrzZ8","k_value":"0.040","n_coef":"0"}]}})") == 0);
    CHECK(object.pa_calib_tab.empty());

    REQUIRE(object.parse_json("lan", R"({"print":{"command":"extrusion_cali_get","sequence_id":")" + sequence_id +
        R"(","result":0,"filaments":[{"filament_id":"OFDSrzZ8","k_value":"0.040","n_coef":"0"}]}})") == 0);
    CHECK(object.pa_calib_tab.size() == 1);
}

TEST_CASE("A Bambu studio-owned temperature reply is presented only once",
          "[DeviceManager][Errors][integration][phase6]")
{
    StatusRig      bambu(BBL_PRINTER_AGENT_ID);
    MachineObject& object = *bambu.object;
    REQUIRE(object.command_set_chamber(45) == 0);
    const std::string sequence_id = bambu.agent->published_message.at("print").at("sequence_id").get<std::string>();

    object.command_notice_presentations = 0;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"set_ctt","sequence_id":")" + sequence_id +
        R"(","result":-19,"errno":-2}})") == 0);
    CHECK(object.command_notice_presentations == 1);

    object.command_notice_presentations = 0;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"ams_change_filament","sequence_id":")" + sequence_id +
        R"(","result":-19,"errno":-2,"soft_temp":45}})") == 0);
    CHECK(object.command_notice_presentations == 1);

    // A distinct valid err_code+err_index keeps its independent actionable condition.
    object.command_notice_presentations      = 0;
    object.last_requested_command_error_code = 0;
    REQUIRE(object.parse_json("lan", R"({"print":{"command":"set_ctt","sequence_id":")" + sequence_id +
        R"(","result":-19,"errno":-2,"err_code":50348038,"err_index":7}})") == 0);
    CHECK(object.command_notice_presentations == 1);
    CHECK(object.last_requested_command_error_code == 50348038u);
}

TEST_CASE("Stored archive plates are adopted with single ownership", "[DeviceManager][integration][StoredPrint]")
{
    auto make_plate = [](int index, std::string gcode) {
        auto plate = std::make_unique<PlateData>();
        plate->plate_index = index;
        plate->gcode_file  = std::move(gcode);
        return plate;
    };

    SECTION("mixed sliced, unsliced and empty entries keep one owner each")
    {
        StoredPrintPlates imported;
        imported.push_back(make_plate(0, "Metadata/plate_0.gcode"));
        imported.push_back(make_plate(1, ""));
        imported.push_back(nullptr);
        imported.push_back(make_plate(2, "Metadata/plate_2.gcode"));
        PlateData* first    = imported[0].get();
        PlateData* unsliced = imported[1].get();
        PlateData* second   = imported[3].get();

        StoredPrintPlates adopted;
        CHECK(Slic3r::GUI::adopt_stored_print_plates(imported, adopted, nullptr) == 2);
        REQUIRE(adopted.size() == 2);
        CHECK(adopted[0].get() == first);
        CHECK(adopted[1].get() == second);
        CHECK(imported[0] == nullptr);
        CHECK(imported[2] == nullptr);
        CHECK(imported[3] == nullptr);
        REQUIRE(imported[1] != nullptr);
        CHECK(imported[1].get() == unsliced);
    }

    SECTION("empty and failed imports leave no retained plates")
    {
        StoredPrintPlates imported;
        imported.push_back(make_plate(0, ""));
        imported.push_back(nullptr);
        PlateData* released = imported[0].get();

        StoredPrintPlates adopted;
        CHECK(Slic3r::GUI::adopt_stored_print_plates(imported, adopted, nullptr) == 0);
        CHECK(adopted.empty());
        REQUIRE(imported.size() == 2);
        CHECK(imported[0].get() == released);
        imported.clear();
        CHECK(imported.empty());
    }

    SECTION("a repeated import replaces the retained plates")
    {
        StoredPrintPlates imported;
        imported.push_back(make_plate(0, "Metadata/plate_0.gcode"));
        PlateData* first = imported[0].get();
        StoredPrintPlates adopted;
        REQUIRE(Slic3r::GUI::adopt_stored_print_plates(imported, adopted, nullptr) == 1);
        REQUIRE(adopted.size() == 1);
        CHECK(adopted[0].get() == first);
        CHECK(imported[0] == nullptr);

        StoredPrintPlates next;
        next.push_back(make_plate(3, "Metadata/plate_3.gcode"));
        PlateData* second = next[0].get();
        CHECK(Slic3r::GUI::adopt_stored_print_plates(next, adopted, nullptr) == 1);
        REQUIRE(adopted.size() == 1);
        CHECK(adopted[0].get() == second);
        CHECK(adopted[0].get() != first);
        CHECK(next[0] == nullptr);
    }
}

TEST_CASE("Direct GUI report entry keeps key_field_only semantics",
          "[DeviceManager][integration][phase7]")
{
    StatusRig      rig;
    MachineObject& object = *rig.object;
    object.curr_layer = 0;
    const std::string payload = R"({"print":{"command":"push_status","msg":0,"gcode_state":"IDLE",
        "print_percent":42,"stg_cur":66,"upgrade_state":{"status":"DOWNLOADING"},
        "chamber_temper":40,"layer_num":12}})";
    REQUIRE(object.parse_json("cloud", payload, true) == 0);
    CHECK(object.stage_curr == 66);
    CHECK(object.upgrade_status == "DOWNLOADING");
    CHECK_FALSE(object.chamber_temp == 40.0f);
    CHECK(object.curr_layer == 0);

    REQUIRE(object.parse_json("cloud", payload, false) == 0);
    CHECK(object.chamber_temp == 40.0f);
    CHECK(object.curr_layer == 12);
}
