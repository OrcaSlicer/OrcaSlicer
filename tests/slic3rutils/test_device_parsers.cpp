#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <ios>
#include <memory>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

#include <libslic3r/AppConfig.hpp>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/NetworkAgentFactory.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>

#include "device_answers.hpp"

using json = nlohmann::json;
using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

json read_json(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file.good());
    std::stringstream text;
    text << file.rdbuf();
    return json::parse(text.str());
}

std::string report_path(const std::string& name) { return std::string(TEST_DATA_DIR) + "/device_reports/" + name; }

// The Orca agent, with its inbound path open to tests.
class RecordingAgent final : public OrcaPrinterAgent
{
public:
    RecordingAgent() : OrcaPrinterAgent("") {}
    using OrcaPrinterAgent::deliver_to_sink;
};

// An OPCP printer on the LAN, connected through the Orca agent, with no application running.
struct OpcpPrinter
{
    AppConfig                       config;
    std::shared_ptr<RecordingAgent> agent = std::make_shared<RecordingAgent>();
    NetworkAgent                    network{nullptr, agent};
    DeviceManager                   manager{&network, false, &config};
    MachineObject*                  object = nullptr;

    OpcpPrinter()
    {
        BBLocalMachine machine;
        machine.dev_id   = "recorded-device";
        machine.dev_name = "Recorded device";
        machine.dev_ip   = "192.0.2.60";
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
        object->printer_agent_id = ORCA_PRINTER_AGENT_ID;
        // What the app does with a LAN message the agent delivers: the device layer parses it.
        agent->set_on_local_message_fn([this](std::string, std::string payload) {
            CHECK(object->parse_report("lan", payload) == 0);
        });
    }

    // Each recorded message, in order, as the printer's LAN session delivers it: the agent reads
    // it first (it keeps its own copy of the manifest), then the device layer.
    void play(const json& report)
    {
        for (const json& message : report.at("messages"))
            agent->deliver_to_sink(object->get_dev_id(), message.dump(), true);
    }
};

void check_recorded_answers(const std::string& name)
{
    const json report = read_json(report_path(name + ".json"));
    OpcpPrinter printer;
    printer.play(report);
    // A second full report must not change what the first one built.
    printer.play(report);

    const json actual = test::device_answers(*printer.object);
    INFO(report.at("printer").get<std::string>() << ", answers now:\n" << actual.dump(1));
    CHECK(actual == read_json(report_path(name + ".answers.json")));
}

} // namespace

TEST_CASE("OPCP printer with one tool and a six-lane box: the device layer's answers are as recorded",
          "[DeviceManager][answers][OPCP]")
{
    check_recorded_answers("opcp-one-tool-six-lane-box");
}

TEST_CASE("OPCP printer with five tools: the device layer's answers are as recorded", "[DeviceManager][answers][OPCP]")
{
    check_recorded_answers("opcp-five-tools");
}
