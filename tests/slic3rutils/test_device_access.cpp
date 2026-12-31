#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include "slic3r/Utils/AgentResult.hpp"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <memory>

#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/MoonrakerPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"

using namespace Slic3r;

namespace {

class RecordingAgent : public MoonrakerPrinterAgent
{
public:
    RecordingAgent() : MoonrakerPrinterAgent("") {}
    int         connections = 0;
    std::string port;
    AgentResult connect_printer(const PrinterConnectionParams& params) override
    {
        ++connections;
        port = params.port;
        return {};
    }
    AgentResult disconnect_printer() override { return {}; }
};

} // namespace

TEST_CASE("Moonraker permits an empty access code", "[DeviceAccess]")
{
    MachineObject machine(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    machine.printer_agent_id = MOONRAKER_PRINTER_AGENT_ID;
    machine.set_access_code("", false);

    REQUIRE(machine.has_access_right());
}

TEST_CASE("Moonraker logout revokes access until explicitly rebound", "[DeviceAccess]")
{
    MachineObject machine(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    machine.printer_agent_id = MOONRAKER_PRINTER_AGENT_ID;
    const std::string code = GENERATE("", "configured-key");
    machine.set_access_code(code, false);
    REQUIRE(machine.has_access_right());

    machine.revoke_access();
    REQUIRE(machine.get_access_code().empty());
    REQUIRE_FALSE(machine.has_access_right());

    machine.set_access_code(code, false);
    REQUIRE(machine.has_access_right());
    REQUIRE(machine.get_access_code() == code);
}

TEST_CASE("Revoked access prevents calls to the printer agent", "[DeviceAccess]")
{
    auto agent = std::make_shared<RecordingAgent>();
    NetworkAgent network(nullptr, agent);
    MachineObject machine(nullptr, &network, "test", "test_dev", "127.0.0.1");
    machine.printer_agent_id = GENERATE(BBL_PRINTER_AGENT_ID, ORCA_PRINTER_AGENT_ID, MOONRAKER_PRINTER_AGENT_ID);
    machine.set_access_code("configured-key", false);
    REQUIRE(machine.connect() == 0);
    REQUIRE(agent->connections == 1);

    machine.revoke_access();
    REQUIRE(machine.connect() == -1);
    REQUIRE(agent->connections == 1);

    machine.set_access_code("configured-key", false);
    REQUIRE(machine.connect() == 0);
    REQUIRE(agent->connections == 2);
}

TEST_CASE("A saved print host without a port connects on the port in its dev_id", "[DeviceAccess]")
{
    auto agent = std::make_shared<RecordingAgent>();
    NetworkAgent network(nullptr, agent);
    MachineObject machine(nullptr, &network, "test", "192.0.2.10:7125", "192.0.2.10");
    machine.set_access_code("configured-key", false);

    SECTION("Agents that connect like Moonraker repair the record")
    {
        machine.printer_agent_id = GENERATE(as<std::string>{}, MOONRAKER_PRINTER_AGENT_ID, QIDI_PRINTER_AGENT_ID,
                                            SNAPMAKER_PRINTER_AGENT_ID, CREALITYPRINT_PRINTER_AGENT_ID);
        REQUIRE(machine.connect() == 0);
        REQUIRE(agent->port == "7125");
    }

    SECTION("Other agents keep the saved address as it is")
    {
        machine.printer_agent_id = BBL_PRINTER_AGENT_ID;
        REQUIRE(machine.connect() == 0);
        REQUIRE(agent->port.empty());
    }
}

TEST_CASE("The web interface of a Moonraker-based printer opens on the default HTTP port", "[DeviceAccess]")
{
    const std::string host = GENERATE(as<std::string>{}, "192.0.2.10", "[2001:db8::10]");
    MachineObject machine(nullptr, nullptr, "test", host + ":7125", host + ":7125");
    machine.printer_agent_id =
        GENERATE(as<std::string>{}, MOONRAKER_PRINTER_AGENT_ID, QIDI_PRINTER_AGENT_ID, SNAPMAKER_PRINTER_AGENT_ID);

    REQUIRE(machine.get_web_ui_host() == host);
}

TEST_CASE("Other printers open their web interface at the saved address", "[DeviceAccess]")
{
    MachineObject machine(nullptr, nullptr, "test", "test_dev", "192.0.2.10:8080");
    machine.printer_agent_id = GENERATE(as<std::string>{}, "", BBL_PRINTER_AGENT_ID, ORCA_PRINTER_AGENT_ID,
                                        CREALITYPRINT_PRINTER_AGENT_ID, "plugin");

    REQUIRE(machine.get_web_ui_host() == "192.0.2.10:8080");
}

TEST_CASE("Other printer agents require an access code", "[DeviceAccess]")
{
    MachineObject machine(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    machine.printer_agent_id = GENERATE(
        BBL_PRINTER_AGENT_ID, ORCA_PRINTER_AGENT_ID, QIDI_PRINTER_AGENT_ID, SNAPMAKER_PRINTER_AGENT_ID, CREALITYPRINT_PRINTER_AGENT_ID, "plugin",
        "unknown");

    machine.set_access_code("", false);
    REQUIRE_FALSE(machine.has_access_right());

    machine.set_access_code("88888888", false);
    REQUIRE(machine.has_access_right());
}

TEST_CASE("Rebinding Moonraker with an empty key saves the machine", "[DeviceAccess]")
{
    AppConfig config;
    DeviceManager manager(nullptr, false, &config);
    MachineObject machine(&manager, nullptr, "test", "test_dev", "127.0.0.1");
    machine.printer_agent_id    = MOONRAKER_PRINTER_AGENT_ID;
    machine.dev_connection_type = "lan";
    machine.revoke_access();

    machine.set_access_code("");
    const auto& machines = config.get_local_machines();
    REQUIRE(machines.count("test_dev") == 1);
    REQUIRE(machines.at("test_dev").printer_agent_id == MOONRAKER_PRINTER_AGENT_ID);
    REQUIRE(machines.at("test_dev").access_code.empty());
}

TEST_CASE("Moonraker discovery leaves another agent's saved machine alone", "[DeviceAccess]")
{
    AppConfig config;
    NetworkAgent network(nullptr, std::make_shared<MoonrakerPrinterAgent>(""));
    DeviceManager manager(&network, false, &config);

    // An empty owner is a device saved before agents were recorded: nobody owns it, so the finder may.
    const std::string owner = GENERATE(as<std::string>{}, ORCA_PRINTER_AGENT_ID, MOONRAKER_PRINTER_AGENT_ID, "");
    BBLocalMachine saved;
    saved.dev_id           = "192.0.2.10:7125";
    saved.dev_ip           = saved.dev_id;
    saved.printer_agent_id = owner;
    config.update_local_machine(saved);

    manager.on_machine_alive(R"({"dev_name":"Klipper","dev_id":"192.0.2.10:7125","dev_ip":"192.0.2.10:7125",
        "dev_type":"","dev_signal":"0","connect_type":"lan","bind_state":"free"})",
                           MOONRAKER_PRINTER_AGENT_ID);
    CAPTURE(owner);
    REQUIRE((manager.get_local_machine(saved.dev_id) != nullptr) == (owner != ORCA_PRINTER_AGENT_ID));
}
