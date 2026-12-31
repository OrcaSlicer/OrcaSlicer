#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <libslic3r/AppConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/DeviceCore/DevDefs.h>
#include <slic3r/GUI/DeviceCore/DevExtruderSystem.h>
#include <slic3r/GUI/DeviceCore/DevFan.h>
#include <slic3r/GUI/DeviceCore/DevFilaSystem.h>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceCore/DevNozzleSystem.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/Utils/BBLPrinterAgent.hpp>
#include <slic3r/Utils/MoonrakerOpcp.hpp>
#include <slic3r/Utils/MoonrakerPrinterAgent.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>

#include "bambu_reports.hpp"
#include "moonraker_agent_access.hpp"

using json = nlohmann::json;
using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

// A Moonraker agent whose external spools a test can store.
class SpoolStoringAgent final : public MoonrakerPrinterAgent
{
public:
    SpoolStoringAgent() : MoonrakerPrinterAgent("") {}
    using MoonrakerPrinterAgent::build_external_payload;
};

// Points resources_dir() at the repository's resources while it lives, and data_dir() at a temporary
// folder holding a copy of their printers folder, as the app copies it into its data folder. The
// device layer reads the printer models' files from the one and each model's settings from the other.
class ScopedRepoResourcesDir
{
public:
    ScopedRepoResourcesDir()
    {
        namespace fs                = boost::filesystem;
        const fs::path    resources = fs::path(PROFILES_DIR).parent_path();
        const fs::path    printers  = m_data / "printers";
        fs::create_directories(printers);
        for (const fs::directory_entry& entry : fs::directory_iterator(resources / "printers"))
            fs::copy_file(entry.path(), printers / entry.path().filename());
        set_resources_dir(resources.string());
        set_data_dir(m_data.string());
    }
    ~ScopedRepoResourcesDir()
    {
        set_resources_dir(m_previous_resources);
        set_data_dir(m_previous_data);
        boost::system::error_code ec;
        boost::filesystem::remove_all(m_data, ec);
    }
    ScopedRepoResourcesDir(const ScopedRepoResourcesDir&)            = delete;
    ScopedRepoResourcesDir& operator=(const ScopedRepoResourcesDir&) = delete;

private:
    std::string             m_previous_resources{resources_dir()};
    std::string             m_previous_data{data_dir()};
    boost::filesystem::path m_data{boost::filesystem::temp_directory_path() /
                                   boost::filesystem::unique_path("orca-device-answers-%%%%-%%%%")};
};

// A LAN printer of `Agent`, with no application running.
template<class Agent> struct AgentPrinter
{
    ScopedRepoResourcesDir resources;
    AppConfig              config;
    std::shared_ptr<Agent> agent = std::make_shared<Agent>();
    NetworkAgent           network;
    DeviceManager          manager;
    MachineObject*         object = nullptr;

    explicit AgentPrinter(bool use_printer_agents) : network(nullptr, agent), manager(&network, false, &config)
    {
        config.set_bool("use_printer_agents", use_printer_agents);
        BBLocalMachine machine;
        machine.dev_id   = "reporting-device";
        machine.dev_name = "Reporting device";
        machine.dev_ip   = "192.0.2.60";
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
        object->printer_agent_id = agent->get_agent_info().id;
        // What the app does with a LAN message an agent delivers.
        agent->set_on_local_message_fn([this](std::string, std::string payload) { CHECK(object->parse_json("lan", payload) == 0); });
    }
};

// A Bambu printer that sends the report named `name`.
struct BambuPrinter : AgentPrinter<BBLPrinterAgent>
{
    json report;

    explicit BambuPrinter(const std::string& name) : AgentPrinter(true), report(test::bambu_report(name))
    {
        object->printer_type = report.at("printer_type").get<std::string>();
        agent->set_device_identity(object->get_dev_id(), object->printer_type);
    }

    void play()
    {
        const auto result = agent->ingest_opcp(object->get_dev_id(), "lan", json{{"print", report.at("print")}}.dump());
        CHECK(result.status == 0);
        CHECK(result.accepted);
        for (const std::string& envelope : result.envelopes)
            CHECK(object->parse_json("lan", envelope) == 0);
    }
};

} // namespace

TEST_CASE("A repeated Moonraker full snapshot keeps reported external holders", "[DeviceManager][Moonraker]")
{
    AgentPrinter<SpoolStoringAgent> printer(false);
    SpoolStoringAgent&              agent  = *printer.agent;
    MachineObject&                  object = *printer.object;

    const json heater{{"temperature", 25.0}, {"target", 0.0}};
    const json status{{"print_stats", {{"state", "standby"}}},
                      {"extruder", heater},
                      {"heater_bed", heater},
                      {"toolhead", {{"extruder", "extruder"}}}};
    MoonrakerPrinterAgentTestAccess::describe(agent, {"print_stats", "extruder", "heater_bed", "toolhead"},
                                              {{"extruder", {{"nozzle_diameter", 0.4}}}});
    MoonrakerPrinterAgentTestAccess::report(agent, object.get_dev_id(), status);

    REQUIRE(object.vt_slot.size() == 1);
    CHECK_FALSE(object.vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(object.vt_slot[0].is_empty);

    // First report an unnamed spool, then a confirmed empty holder. Store each
    // once and send two full reports without reading the filament again.
    MoonrakerOpcp::AmsTrayData tray;
    tray.extruder_id = 0;
    for (const bool present : {true, false}) {
        tray.has_filament = present;
        agent.build_external_payload({tray}, true);

        for (int i = 0; i < 2; ++i) {
            CAPTURE(present, i);
            const int pushes = object.m_push_count;
            MoonrakerPrinterAgentTestAccess::report(agent, object.get_dev_id(), status);
            REQUIRE(object.m_push_count == pushes + 1);
            REQUIRE(object.vt_slot.size() == 1);
            CHECK(object.vt_slot[0].id == "255");
            CHECK_FALSE(object.vt_slot[0].is_slot_placeholder);
            CHECK(object.vt_slot[0].is_empty == !present);
            CHECK_FALSE(object.vt_slot[0].is_tray_info_ready());
        }
    }
}

TEST_CASE("An H2D report without msg replays through the Bambu translation", "[DeviceManager][answers]")
{
    BambuPrinter printer("bambu-h2d-ams-and-ht");
    REQUIRE_FALSE(printer.report.at("print").contains("msg"));
    printer.play();
    printer.play();
    MachineObject& object = *printer.object;
    CHECK(object.print_status == "RUNNING");
    CHECK_FALSE(object.stage_list_info.empty());
    CHECK(object.stage_curr == 14);
    CHECK(object.mc_print_percent == 0);
    CHECK(object.mc_left_time == 115 * 60);
    // The BBL agent's packed device.ctc.info.temp takes precedence over the flat chamber_temper:
    // low 16 bits of 3932208 = 48.
    CHECK(object.chamber_temp == 48.0f);
    const auto tool0 = object.GetExtderSystem()->GetExtderById(0);
    REQUIRE(tool0.has_value());
    CHECK(tool0->GetSlotNow().ams_id == "128");
    CHECK(tool0->GetSlotNow().slot_id == "0");
    CHECK(object.xcam_ai_monitoring);
    CHECK(object.xcam_ai_monitoring_sensitivity == "medium");
    CHECK(object.xcam_first_layer_inspector);
    CHECK(object.GetExtderSystem()->GetTotalExtderCount() == 2);
    CHECK(object.GetNozzleSystem()->GetExtNozzles().size() == 2);
    CHECK(object.GetFilaSystem()->GetAmsList().size() == 2);
}

TEST_CASE("A converted H2D keeps its airflow modes when fan controls are prepared", "[DeviceManager][answers]")
{
    BambuPrinter printer("bambu-h2d-ams-and-ht");
    printer.play();
    MachineObject& object = *printer.object;
    DevFan&        fan    = *object.GetFan();
    const AirDuctData before = fan.GetAirDuctData();
    REQUIRE(before.modes.size() == 3);
    REQUIRE(before.curren_mode == AIR_DUCT_HEATING_INTERNAL_FILT);
    CHECK(fan.GetSupportAirduct());
    REQUIRE(before.parts.size() == 1);
    CHECK(before.parts[0].id == int(AIR_FUN::FAN_INNNER_LOOP_FAN_0_IDX));
    CHECK_FALSE(is_fixed_fan_index(before.parts[0].id));
    CHECK(before.parts[0].state == 100);
    REQUIRE(before.modes.count(AIR_DUCT_COOLING_FILT) == 1);
    CHECK(before.modes.at(AIR_DUCT_COOLING_FILT).off == std::vector<int>{int(AIR_FUN::FAN_INNNER_LOOP_FAN_0_IDX)});

    fan.PrepareFanControls();
    const AirDuctData after = fan.GetAirDuctData();
    CHECK(after.modes.size() == 3);
    CHECK(after.modes == before.modes);
    CHECK(after.parts == before.parts);
    CHECK(after.curren_mode == before.curren_mode);
    CHECK(after.m_sub_mode == before.m_sub_mode);
}

TEST_CASE("A converted H2C keeps its recirculation part and cooling off policy when fan controls are prepared",
          "[DeviceManager][answers]")
{
    BambuPrinter printer("bambu-h2c-four-ams-and-ht");
    printer.play();
    MachineObject& object = *printer.object;
    DevFan&        fan    = *object.GetFan();
    const AirDuctData before = fan.GetAirDuctData();
    REQUIRE(before.modes.size() == 3);
    REQUIRE(before.curren_mode == AIR_DUCT_COOLING_FILT);
    CHECK(fan.GetSupportAirduct());
    REQUIRE(before.parts.size() == 1);
    CHECK(before.parts[0].id == int(AIR_FUN::FAN_INNNER_LOOP_FAN_0_IDX));
    CHECK_FALSE(is_fixed_fan_index(before.parts[0].id));
    CHECK(before.parts[0].state == 0);
    REQUIRE(before.modes.count(AIR_DUCT_COOLING_FILT) == 1);
    CHECK(before.modes.at(AIR_DUCT_COOLING_FILT).off == std::vector<int>{int(AIR_FUN::FAN_INNNER_LOOP_FAN_0_IDX)});

    fan.PrepareFanControls();
    const AirDuctData after = fan.GetAirDuctData();
    CHECK(after.modes == before.modes);
    CHECK(after.parts == before.parts);
}
