// McpTools.hpp reaches wx's MSW headers through GLCanvas3D.hpp after OCCT has hidden the USER and GDI
// declarations they need; the Windows headers first keep them, as in test_mcp_tools.cpp.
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
#include <catch2/generators/catch_generators.hpp>

#include <slic3r/GUI/DeviceCore/DevConfig.h>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/GUI/Mcp/McpTools.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <slic3r/GUI/Operations/PrinterOps.hpp>
#include <libslic3r/AppConfig.hpp>
#include "catch2/catch_message.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>
#include <slic3r/Utils/OrcaCloudServiceAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>

#include <nlohmann/json.hpp>

#include <memory>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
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

    int send_message(std::string dev_id, std::string json_str, int, int) override
    {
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

    int disconnect_printer() override
    {
        ++disconnects;
        return 0;
    }

    int set_user_selected_machine(std::string dev_id) override
    {
        ++selections;
        return OrcaPrinterAgent::set_user_selected_machine(std::move(dev_id));
    }

    std::string published_device;
    json published_message;
    std::string connected_ca_file;
    int reply = 0; // what a send returns: 0 when the printer took the message
    int connects{0};
    int disconnects{0};
    int selections{0};

private:
    AgentInfo m_info;
};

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
    })");

    CHECK(object->printer_agent_id == "integration-agent-b");
    CHECK(manager.get_my_machine_list("integration-agent-a").empty());
    CHECK(manager.get_my_machine_list("integration-agent-b").count(machine.dev_id) == 1);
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
    std::shared_ptr<TestPrinterAgent> agent = std::make_shared<TestPrinterAgent>("integration-agent");
    NetworkAgent                      network{nullptr, agent};
    DeviceManager                     manager{&network, false, &app_config.config};
    MachineObject                     printer{&manager, &network, "Test printer", "SERIAL-0123", "192.0.2.10"};

    explicit ConnectedPrinter(const std::string& state)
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
    p.printer.mc_print_stage   = 2;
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
    CHECK(reply.at("stage") == 2);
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

TEST_CASE("A lost or failed Bambu LAN connection clears selection without disconnecting the plugin or forgetting the printer", "[DeviceManager][integration][Regression]")
{
    const bool connection_lost = GENERATE(true, false);
    CAPTURE(connection_lost);

    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "bambu-lan-device";
    machine.dev_name     = "Bambu LAN printer";
    machine.dev_ip       = "192.0.2.30";
    machine.printer_type = "C11";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    REQUIRE(manager.set_selected_machine(machine.dev_id));
    REQUIRE(manager.restore_lan_selection_on_reconnect(machine.dev_id));
    REQUIRE(manager.get_selected_machine() == object);
    REQUIRE(manager.get_user_last_machine() == machine.dev_id);

    agent->disconnects = 0;
    CHECK(manager.clear_lan_selection_on_disconnect(machine.dev_id, connection_lost));
    CHECK(agent->disconnects == 0);
    CHECK(manager.get_selected_machine() == nullptr);
    CHECK_FALSE(object->is_online());
    CHECK_FALSE(object->get_lan_mode_connection_state());
    CHECK(manager.get_user_last_machine() == machine.dev_id);
}

TEST_CASE("A lost non-Bambu LAN connection still disconnects its printer agent", "[DeviceManager][integration][Regression]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(MOONRAKER_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id   = "192.0.2.31:7125";
    machine.dev_name = "Moonraker LAN printer";
    machine.dev_ip   = "192.0.2.31:7125";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    REQUIRE(manager.set_selected_machine(machine.dev_id));
    REQUIRE(manager.restore_lan_selection_on_reconnect(machine.dev_id));

    agent->disconnects = 0;
    CHECK(manager.clear_lan_selection_on_disconnect(machine.dev_id, true));
    CHECK(agent->disconnects == 1);
    CHECK(manager.get_selected_machine() == nullptr);
    CHECK(manager.get_user_last_machine() == machine.dev_id);
}

TEST_CASE("A stale LAN disconnect event for another printer leaves the selected printer alone", "[DeviceManager][integration][Regression]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine active;
    active.dev_id       = "bambu-active";
    active.dev_name     = "Active printer";
    active.dev_ip       = "192.0.2.32";
    active.printer_type = "C11";

    BBLocalMachine other;
    other.dev_id       = "bambu-other";
    other.dev_name     = "Other printer";
    other.dev_ip       = "192.0.2.33";
    other.printer_type = "C11";

    MachineObject* active_obj = manager.insert_local_device(active, "lan", "free", "", "access-code");
    REQUIRE(active_obj != nullptr);
    REQUIRE(manager.insert_local_device(other, "lan", "free", "", "access-code") != nullptr);
    REQUIRE(manager.set_selected_machine(active.dev_id));
    REQUIRE(manager.restore_lan_selection_on_reconnect(active.dev_id));

    agent->disconnects = 0;
    CHECK_FALSE(manager.clear_lan_selection_on_disconnect(other.dev_id, true));
    CHECK(agent->disconnects == 0);
    CHECK(manager.get_selected_machine() == active_obj);
    CHECK(active_obj->is_online());
}

TEST_CASE("An automatic LAN reconnect restores a lost printer without starting a second connect", "[DeviceManager][integration][Regression]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine first;
    first.dev_id       = "bambu-first";
    first.dev_name     = "First printer";
    first.dev_ip       = "192.0.2.34";
    first.printer_type = "C11";

    BBLocalMachine second;
    second.dev_id       = "bambu-second";
    second.dev_name     = "Second printer";
    second.dev_ip       = "192.0.2.35";
    second.printer_type = "C11";

    MachineObject* first_obj  = manager.insert_local_device(first, "lan", "free", "", "access-code");
    MachineObject* second_obj = manager.insert_local_device(second, "lan", "free", "", "access-code");
    REQUIRE(first_obj != nullptr);
    REQUIRE(second_obj != nullptr);

    REQUIRE(manager.set_selected_machine(first.dev_id));
    REQUIRE(manager.restore_lan_selection_on_reconnect(first.dev_id));
    REQUIRE(manager.clear_lan_selection_on_disconnect(first.dev_id, true));
    REQUIRE(manager.get_selected_machine() == nullptr);

    agent->connects = 0;
    CHECK(manager.restore_lan_selection_on_reconnect(first.dev_id));
    CHECK(agent->connects == 0);
    CHECK(manager.get_selected_machine() == first_obj);
    CHECK(first_obj->is_online());

    // A manual selection supersedes the lost printer, so a late reconnect must not take over.
    REQUIRE(manager.clear_lan_selection_on_disconnect(first.dev_id, true));
    REQUIRE(manager.set_selected_machine(second.dev_id));
    CHECK_FALSE(manager.restore_lan_selection_on_reconnect(first.dev_id));
    CHECK(manager.get_selected_machine() == second_obj);
}

TEST_CASE("Suspending for sleep disconnects an online Bambu LAN printer and resumes it after wake", "[DeviceManager][integration][Regression]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine machine;
    machine.dev_id       = "bambu-sleep-device";
    machine.dev_name     = "Bambu sleep printer";
    machine.dev_ip       = "192.0.2.36";
    machine.printer_type = "C11";

    MachineObject* object = manager.insert_local_device(machine, "lan", "free", "", "access-code");
    REQUIRE(object != nullptr);
    REQUIRE(manager.set_selected_machine(machine.dev_id));

    // While the initial connect is still in flight, suspending must not call disconnect_printer().
    agent->disconnects = 0;
    manager.suspend_lan_for_sleep();
    CHECK(agent->disconnects == 0);
    CHECK(manager.get_selected_machine() == object);

    // Once ConnectStatusOk has arrived, sleep cleanly disconnects and preserves the remembered printer.
    REQUIRE(manager.restore_lan_selection_on_reconnect(machine.dev_id));
    manager.suspend_lan_for_sleep();
    CHECK(agent->disconnects == 1);
    CHECK(manager.get_selected_machine() == nullptr);
    CHECK_FALSE(object->is_online());
    CHECK(manager.get_user_last_machine() == machine.dev_id);

    // A stale ConnectStatusOk arriving while suspended must not override the suspended state.
    CHECK_FALSE(manager.restore_lan_selection_on_reconnect(machine.dev_id));
    CHECK(manager.get_selected_machine() == nullptr);

    // A second sleep before wake completes leaves the remembered sleep target intact.
    manager.suspend_lan_for_sleep();
    CHECK(agent->disconnects == 1);

    agent->connects = 0;
    manager.resume_lan_after_sleep();
    CHECK(agent->connects == 1);
    CHECK(manager.get_selected_machine() == object);
    CHECK(object->get_lan_mode_connection_state());
}

TEST_CASE("Manual selection before wake finishes cancels the pending sleep resume", "[DeviceManager][integration][Regression]")
{
    ScopedAppConfig app_config;
    auto agent = std::make_shared<TestPrinterAgent>(BBL_PRINTER_AGENT_ID);
    NetworkAgent network(nullptr, agent);
    DeviceManager manager(&network, false, &app_config.config);

    BBLocalMachine first;
    first.dev_id       = "bambu-sleep-a";
    first.dev_name     = "Printer A";
    first.dev_ip       = "192.0.2.37";
    first.printer_type = "C11";

    BBLocalMachine second;
    second.dev_id       = "bambu-sleep-b";
    second.dev_name     = "Printer B";
    second.dev_ip       = "192.0.2.38";
    second.printer_type = "C11";

    MachineObject* first_obj  = manager.insert_local_device(first, "lan", "free", "", "access-code");
    MachineObject* second_obj = manager.insert_local_device(second, "lan", "free", "", "access-code");
    REQUIRE(first_obj != nullptr);
    REQUIRE(second_obj != nullptr);

    REQUIRE(manager.set_selected_machine(first.dev_id));
    REQUIRE(manager.restore_lan_selection_on_reconnect(first.dev_id));
    manager.suspend_lan_for_sleep();
    REQUIRE(manager.get_selected_machine() == nullptr);

    REQUIRE(manager.set_selected_machine(second.dev_id));
    agent->connects = 0;
    manager.resume_lan_after_sleep();
    CHECK(agent->connects == 0);
    CHECK(manager.get_selected_machine() == second_obj);
}
