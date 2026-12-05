#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_all.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <libslic3r/AppConfig.hpp>
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>
#include <slic3r/Utils/OrcaCloudServiceAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>

#include <nlohmann/json.hpp>

#include <memory>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "slic3r/Utils/BambuFleet.hpp"

using namespace Slic3r;
using json = nlohmann::json;

namespace {

class StubCloudAgent : public OrcaCloudServiceAgent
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

    int send_message(std::string dev_id, std::string json_str, int, int) override
    {
        published_device = std::move(dev_id);
        published_message = json::parse(json_str);
        return 0;
    }

    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override
    {
        return send_message(std::move(dev_id), std::move(json_str), qos, flag);
    }

    std::string published_device;
    json published_message;

private:
    AgentInfo m_info;
};

// OrcaPrinterAgent's connection/callback methods are inert stubs. These overrides
// reject requests without opening a transport, starting workers or launching wx.
class UnsupportedPrinterAgent final : public OrcaPrinterAgent
{
public:
    explicit UnsupportedPrinterAgent(int error) : OrcaPrinterAgent(""), m_error(error) {}
    AgentInfo get_agent_info() override { return {"unsupported", "Offline test", "1", ""}; }
    int send_message(std::string, std::string, int, int) override { return m_error; }
    int send_message_to_printer(std::string, std::string, int, int) override { return m_error; }

private:
    int m_error;
};

// LAN commands are routed through a registered session. The fake agent uses
// OrcaPrinterAgent's inert connect method and records the outgoing payload.
void bind_test_printer(NetworkAgent& network, MachineObject& object, const std::shared_ptr<TestPrinterAgent>& agent)
{
    if (object.is_lan_mode_printer()) {
        PrinterConnectionParams params;
        params.dev_id = object.get_dev_id();
        REQUIRE(network.connect_printer(params, agent) == 0);
    }
}

struct ScopedAppConfig
{
    AppConfig config;
};

std::string machine_list_response(const std::string& provider, const std::string& agent_id,
                                  std::uint64_t generation, const std::string& name)
{
    json machine;
    machine["dev_id"]      = "integration-device";
    machine["dev_name"]    = name;
    machine["dev_online"]  = true;
    machine["task_status"] = "idle";

    json response;
    response["provider"]   = provider;
    response["agent_id"]   = agent_id;
    response["generation"] = generation;
    response["devices"]    = json::array({machine});
    return response.dump();
}

} // namespace

TEST_CASE("Cloud accounts are optional and legacy Orca entries are ignored", "[LocalAccounts]")
{
    AppConfig config;
    CHECK(config.get_cloud_providers().empty());
    config.set_cloud_providers({"orca", "bbl"});
    CHECK(config.get_cloud_providers() == std::vector<std::string>{"bbl"});
    CHECK_FALSE(config.has_cloud_provider("orca"));
    config.remove_cloud_provider("bbl");
    CHECK(config.get_cloud_providers().empty());
    config.add_cloud_provider("orca");
    CHECK(config.get_cloud_providers().empty());
    config.add_cloud_provider("bbl");
    CHECK(config.has_cloud_provider("bbl"));
}

TEST_CASE("Old cloud settings do not start Orca services or change the local preset folder", "[LocalAccounts]")
{
    AppConfig config;
    config.set("preset_folder", "saved-local-presets");
    config.set_cloud_providers({"orca"});
    config.set_bool("sync_user_preset", true);
    CHECK(NetworkAgentFactory::create_cloud_agent(ORCA_CLOUD_PROVIDER, "") == nullptr);
    auto network = create_agent_from_config("", &config);
    REQUIRE(network != nullptr);
    CHECK(network->get_cloud_agent() == nullptr);
    CHECK_FALSE(network->is_user_login());
    CHECK(config.get("preset_folder") == "saved-local-presets");
}

TEST_CASE("Automatic printer requests preserve errors without opening control warnings", "[DeviceManager][DeviceRequestFeedback]")
{
    const int error = GENERATE(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE);
    const std::string connection = GENERATE(std::string("lan"), std::string("cloud"));
    const bool background = GENERATE(false, true);
    auto printer = std::make_shared<UnsupportedPrinterAgent>(error);
    NetworkAgent network(nullptr, printer);
    PrinterConnectionParams params;
    params.dev_id = "offline-device";
    REQUIRE(network.connect_printer(params, printer) == 0);
    if (background)
        network.set_printer_agent(std::make_shared<TestPrinterAgent>("other-printer"));
    MachineObject machine(nullptr, &network, "Offline printer", params.dev_id, "");
    machine.dev_connection_type = connection;

    // No wx application runs here: reaching show_unsupported_dlg would attempt to
    // construct a window. A retained LAN session rejects credential requests in
    // NetworkAgent before the fake transport is called.
    CHECK(machine.command_get_version() == error);
    CHECK(machine.command_get_version(false) == error);
    const int access_error = background && connection == "lan" ? ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE : error;
    CHECK(machine.command_get_access_code() == access_error);
    CHECK(machine.command_request_push_all(true) == error);
    CHECK_FALSE(machine.m_unsupported_dlg_shown);
}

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

TEST_CASE("Inspect only a printer from the signed-in Bambu account", "[DeviceOwnership]")
{
    struct SignedInBambu final : StubCloudAgent {
        bool is_user_login() override { return true; }
        std::string get_user_id() override { return "owner"; }
    };
    AppConfig config;
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("bbl"));
    network.add_cloud_agent(BBL_CLOUD_PROVIDER, std::make_shared<SignedInBambu>());
    DeviceManager manager(&network, false, &config);
    BambuAccountPrinter entry;
    entry.printer.vendor = "bambu";
    entry.printer.name = "Studio";
    entry.printer.serial = "SERIAL1";
    entry.online = false;
    CHECK_FALSE(manager.inspect_bambu_account_printer(entry, "other"));
    auto* machine = manager.inspect_bambu_account_printer(entry, "owner");
    REQUIRE(machine);
    CHECK(machine->get_dev_id() == "SERIAL1");
    CHECK(machine->connection_type() == "cloud");
    CHECK(machine->get_dev_ip().empty());
    CHECK_FALSE(manager.get_local_machine("SERIAL1"));
    CHECK(manager.inspect_bambu_account_printer(entry, "owner") == machine);
    CHECK(manager.get_user_machinelist().size() == 1);
    network.set_printer_agent(std::make_shared<TestPrinterAgent>("other"));
    CHECK_FALSE(manager.inspect_bambu_account_printer(entry, "owner"));
}

TEST_CASE("Device manager filters and rehomes devices by printer-agent ownership", "[DeviceManager][DeviceOwnership][integration]")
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
    })");

    CHECK(object->printer_agent_id == "integration-agent-b");
    CHECK(manager.get_my_machine_list("integration-agent-a").empty());
    CHECK(manager.get_my_machine_list("integration-agent-b").count(machine.dev_id) == 1);
}

TEST_CASE("Delayed discovery does not reassign a retained printer to the visible backend", "[DeviceManager][DeviceOwnership][integration]")
{
    ScopedAppConfig app_config;
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("visible"));
    BBLocalMachine saved;
    saved.dev_id = "background";
    saved.dev_ip = "192.0.2.10";
    saved.dev_name = "Background printer";
    saved.printer_type = "C11";
    saved.printer_agent_id = "retained";
    saved.access_code = "offline-test-code";
    app_config.config.update_local_machine(saved);
    DeviceManager manager(&network, false, &app_config.config);
    manager.on_machine_alive(R"({
        "dev_name":"Background printer", "dev_id":"background", "dev_ip":"192.0.2.10",
        "dev_type":"C11", "dev_signal":"strong", "connect_type":"lan", "bind_state":"free",
        "__porca_printer_agent_id":"retained"
    })");
    REQUIRE(manager.get_local_machine("background") != nullptr);
    CHECK(manager.get_local_machine("background")->printer_agent_id == "retained");
    CHECK(manager.get_my_machine_list("visible").empty());
    CHECK(manager.get_my_machine_list("retained").count("background") == 1);
}

TEST_CASE("Saved sessions keep their own printer agent while another backend is visible", "[DeviceManager][DeviceOwnership][integration]")
{
    ScopedAppConfig app_config;
    NetworkAgent network(nullptr, std::make_shared<TestPrinterAgent>("visible"));
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id           = "background-session";
    machine.dev_name         = "Background session";
    machine.dev_ip           = "192.0.2.20";
    machine.printer_type     = "C11";
    machine.printer_agent_id = "retained";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "offline-test-code");
    REQUIRE(object != nullptr);
    CHECK(object->printer_agent_id == "retained");
    CHECK(manager.get_my_machine_list("retained").count(machine.dev_id) == 1);
    CHECK(manager.get_my_machine_list("visible").empty());

    // Reusing the entry for another session start keeps the saved owner.
    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "offline-test-code") == object);
    CHECK(object->printer_agent_id == "retained");

    // Callers without a saved owner still follow the visible backend.
    machine.printer_agent_id.clear();
    REQUIRE(manager.insert_local_device(machine, "lan", "free", "", "offline-test-code") == object);
    CHECK(object->printer_agent_id == "visible");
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

TEST_CASE("AMS filament settings keep legacy single-color commands compatible", "[DeviceManager][AMSMaterialsSetting][integration]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);
    MachineObject object(&manager, &network, "Test printer", "integration-device", "192.0.2.10");
    object.dev_connection_type = GENERATE("lan", "cloud");
    bind_test_printer(network, object, agent);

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
    bind_test_printer(network, object, agent);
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
    bind_test_printer(network, object, agent);
    const std::vector<std::string> colors{"FF000080"};

    REQUIRE(object.command_ams_filament_settings(1, 2, "filament-id", "setting-id", colors.front(), "PLA", 190, 220,
                                                 colors) == 0);

    const json& payload = agent->published_message.at("print");
    CHECK(payload.at("cols").get<std::vector<std::string>>() == colors);
    CHECK(payload.at("ctype") == 2);
}
