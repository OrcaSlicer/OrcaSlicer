#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <libslic3r/AppConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/DeviceCore/DevExtruderSystem.h>
#include <slic3r/GUI/DeviceCore/DevManager.h>
#include <slic3r/GUI/DeviceCore/DevSelectedPreset.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/Utils/BBLPrinterAgent.hpp>
#include <slic3r/Utils/CrealityPrintAgent.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/MoonrakerPrinterAgent.hpp>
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

// The printer preset a test selects, as the device layer reads it.
class TestPreset final : public DevSelectedPreset
{
public:
    TestPreset(bool bbl_vendor, int extruders) : m_bbl_vendor(bbl_vendor), m_extruders(extruders) {}
    bool bbl_vendor() const override { return m_bbl_vendor; }
    int  extruder_count() const override { return m_extruders; }

private:
    bool m_bbl_vendor;
    int  m_extruders;
};

enum class SelectedPreset { none, bambu, other_vendor };

// Selects `preset` for the device layer while it lives. Another vendor's preset has three extruders, so
// its spool holders (255 to 253) differ from Bambu's pair and from every recorded printer's tool count.
class ScopedSelectedPreset
{
public:
    explicit ScopedSelectedPreset(SelectedPreset preset)
    {
        if (preset != SelectedPreset::none)
            set_dev_selected_preset(preset == SelectedPreset::bambu ? &m_bambu : &m_other);
    }
    ~ScopedSelectedPreset() { set_dev_selected_preset(nullptr); }
    ScopedSelectedPreset(const ScopedSelectedPreset&)            = delete;
    ScopedSelectedPreset& operator=(const ScopedSelectedPreset&) = delete;

private:
    TestPreset m_bambu{true, 1};
    TestPreset m_other{false, 3};
};

// The Orca agent, with its inbound path open to tests.
class RecordingOrcaAgent final : public OrcaPrinterAgent
{
public:
    RecordingOrcaAgent() : OrcaPrinterAgent("") {}
    using OrcaPrinterAgent::deliver_to_sink;
};

// A Moonraker-family agent with the id of the agent it stands for. The Snapmaker and Creality agents
// build their status message with this code and override none of what the device layer asks of the
// live agent, so only the Creality unit reader, which is static, is called on its class.
class GenericAgent final : public MoonrakerPrinterAgent
{
public:
    explicit GenericAgent(std::string id) : MoonrakerPrinterAgent(""), m_id(std::move(id)) {}
    AgentInfo get_agent_info() override { return {m_id, "Recorded agent", "1.0", "recorded agent"}; }

    using MoonrakerPrinterAgent::AmsTrayData;
    using MoonrakerPrinterAgent::apply_ams_payload;
    using MoonrakerPrinterAgent::collect_extruder_status;
    using MoonrakerPrinterAgent::dispatch_status;
    using MoonrakerPrinterAgent::make_ams_payload;
    using MoonrakerPrinterAgent::make_external_slots;
    using MoonrakerPrinterAgent::print_task_config_trays;
    using MoonrakerPrinterAgent::resolve_preset_tray_ids;
    using MoonrakerPrinterAgent::update_status_cache;

private:
    std::string m_id;
};

std::shared_ptr<IPrinterAgent> make_agent(const std::string& id)
{
    if (id == ORCA_PRINTER_AGENT_ID)
        return std::make_shared<RecordingOrcaAgent>();
    if (id == BBL_PRINTER_AGENT_ID)
        return std::make_shared<BBLPrinterAgent>();
    return std::make_shared<GenericAgent>(id);
}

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

// A LAN printer of the recorded report's agent, with no application running.
struct RecordedPrinter
{
    ScopedRepoResourcesDir         resources;
    json                           report;
    AppConfig                      config;
    std::shared_ptr<IPrinterAgent> agent;
    NetworkAgent                   network;
    DeviceManager                  manager;
    MachineObject*                 object = nullptr;

    RecordedPrinter(const std::string& name, bool use_printer_agents)
        : report(read_json(report_path(name + ".json")))
        , agent(make_agent(report.at("agent").get<std::string>()))
        , network(nullptr, agent)
        , manager(&network, false, &config)
    {
        config.set_bool("use_printer_agents", use_printer_agents);
        BBLocalMachine machine;
        machine.dev_id   = "recorded-device";
        machine.dev_name = "Recorded device";
        machine.dev_ip   = "192.0.2.60";
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
        object->printer_agent_id = report.at("agent").get<std::string>();
        if (report.contains("printer_type")) {
            object->printer_type = report.at("printer_type").get<std::string>();
            agent->set_device_identity(object->get_dev_id(), report.at("printer_type").get<std::string>());
        }
        // What the app does with a LAN message an agent delivers.
        agent->set_on_local_message_fn([this](std::string, std::string payload) { CHECK(object->parse_json("lan", payload) == 0); });
    }

    // The recorded report, as the printer's session delivers it.
    void play()
    {
        if (auto* orca = dynamic_cast<RecordingOrcaAgent*>(agent.get())) {
            // The agent reads each message first (it keeps its own copy of the manifest).
            for (const json& message : report.at("messages"))
                orca->deliver_to_sink(object->get_dev_id(), message.dump(), true);
        } else if (auto* generic = dynamic_cast<GenericAgent*>(agent.get())) {
            play_generic(*generic);
        } else if (auto* bbl = dynamic_cast<BBLPrinterAgent*>(agent.get())) {
            for (const json& message : report.at("messages")) {
                const auto result = bbl->ingest_opcp(object->get_dev_id(), "lan", message.dump());
                CHECK(result.status == 0);
                CHECK(result.accepted);
                for (const std::string& envelope : result.envelopes)
                    CHECK(object->parse_json("lan", envelope) == 0);
            }
        }
    }

private:
    // The status message the agent builds from the printer's objects, then the units it reads.
    void play_generic(GenericAgent& generic)
    {
        generic.update_status_cache(report.at("status"));
        generic.dispatch_status(object->get_dev_id());

        std::vector<GenericAgent::AmsTrayData> trays;
        int                                    units = 0;
        if (report.contains("snapmaker_filament_status")) {
            // One direct spool per extruder, with no unit, and the tray ids resolved as the commit does.
            int max_lane_index = 0;
            REQUIRE(GenericAgent::print_task_config_trays(report.at("snapmaker_filament_status"), trays, max_lane_index));
            GenericAgent::resolve_preset_tray_ids(trays);
            GenericAgent::apply_ams_payload(object, "", false, generic.collect_extruder_status(), false, json::array(), 0, 0,
                                            GenericAgent::make_external_slots(trays));
            return;
        }
        if (report.contains("cfs_boxs_info")) {
            std::vector<CrealityPrintAgent::CFSSlot> slots;
            std::string                              error;
            REQUIRE(CrealityPrintAgent::parse_cfs_response(report.at("cfs_boxs_info").get<std::string>(), slots, units, error));
            trays = CrealityPrintAgent::cfs_trays(slots, units, nullptr);
        }
        if (units == 0)
            return;
        // The pull-mode commit, with no presets to match the spools to and the agent's default storage state.
        const auto payload = GenericAgent::make_ams_payload(units, static_cast<int>(trays.size()) - 1, trays,
                                                            std::vector<std::string>(units));
        GenericAgent::apply_ams_payload(object, "", false, generic.collect_extruder_status(), false, payload.ams_array,
                                        payload.ams_exist_bits, payload.tray_exist_bits);
    }
};

const char* preset_name(SelectedPreset preset)
{
    switch (preset) {
    case SelectedPreset::bambu: return "bambu";
    case SelectedPreset::other_vendor: return "other_vendor";
    default: return "none";
    }
}

// Plays the report twice, as two full reports, in each of the six states: Use printer agents off and
// on, under a Bambu preset, another vendor's, or none. The answers of each state are stored under
// "<off|on>/<preset>".
// With ORCA_UPDATE_DEVICE_ANSWERS=1 the answers are written to the stored file instead of compared,
// so a change shows as a diff of that file.
void check_recorded_answers(const std::string& name)
{
    json                     actual = json::object();
    std::vector<std::string> skipped;
    for (const bool use_printer_agents : {false, true}) {
        for (const SelectedPreset preset : {SelectedPreset::none, SelectedPreset::bambu, SelectedPreset::other_vendor}) {
#ifndef NDEBUG
            // A five-tool OPCP printer taken for a Bambu one reaches the assert of the main-and-deputy
            // nozzle rule (DevNozzleSystem), which a build with asserts stops at.
            if (name == "opcp-five-tools" && !use_printer_agents && preset == SelectedPreset::bambu) {
                skipped.emplace_back("off/bambu");
                continue;
            }
#endif
            ScopedSelectedPreset selected(preset);
            RecordedPrinter      printer(name, use_printer_agents);
            printer.play();
            printer.play();
            actual[std::string(use_printer_agents ? "on/" : "off/") + preset_name(preset)] = test::device_answers(*printer.object);
        }
    }
    const std::string stored = report_path(name + ".answers.json");
    if (const char* update = std::getenv("ORCA_UPDATE_DEVICE_ANSWERS"); update != nullptr && std::string(update) == "1") {
        if (!skipped.empty())
            FAIL("Write the stored answers from a build without asserts, which plays every state.");
        std::ofstream(stored, std::ios::binary) << actual.dump(1) << '\n';
        return;
    }
    json expected = read_json(stored);
    for (const std::string& state : skipped)
        expected.erase(state);
    INFO(name << ", answers now:\n" << actual.dump(1));
    CHECK(actual == expected);
}

} // namespace

TEST_CASE("A repeated Moonraker full snapshot keeps reported external holders", "[DeviceManager][Moonraker]")
{
    RecordedPrinter printer("moonraker-one-tool", false);
    auto&           agent  = *static_cast<GenericAgent*>(printer.agent.get());
    MachineObject&  object = *printer.object;
    agent.update_status_cache(printer.report.at("status"));

    // A reported id-only holder is unknown. The full snapshot carries the latest external-slot
    // report, so two telemetry pushes leave it unknown rather than replacing it with a placeholder.
    GenericAgent::apply_ams_payload(&object, "", false, agent.collect_extruder_status(), false, json::array(), 0, 0,
                                    json::array({json{{"id", "255"}}}));
    agent.dispatch_status(object.get_dev_id());
    REQUIRE(object.vt_slot.size() == 1);
    CHECK_FALSE(object.vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(object.vt_slot[0].is_empty);
    agent.dispatch_status(object.get_dev_id());
    REQUIRE(object.vt_slot.size() == 1);
    CHECK_FALSE(object.vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(object.vt_slot[0].is_empty);

    // A reported empty holder stays empty and non-placeholder across pushes too.
    GenericAgent::apply_ams_payload(&object, "", false, agent.collect_extruder_status(), false, json::array(), 0, 0,
                                    json::array({json{{"id", "255"},
                                                      {"tray_info_idx", ""},
                                                      {"tray_type", ""},
                                                      {"tray_color", "00000000"},
                                                      {"tag_uid", "0000000000000000"}}}));
    agent.dispatch_status(object.get_dev_id());
    agent.dispatch_status(object.get_dev_id());
    REQUIRE(object.vt_slot.size() == 1);
    CHECK_FALSE(object.vt_slot[0].is_slot_placeholder);
    CHECK(object.vt_slot[0].is_empty);
}

TEST_CASE("Pull-mode external slot growth marks unreported slots synthetic", "[DeviceManager][Moonraker]")
{
    MachineObject object(nullptr, nullptr, "test", "pull-mode", "127.0.0.1");
    const std::map<int, json> extruders{{0, json::object()}, {1, json::object()}};

    // Tool 0's reported id-only holder stays unknown; tool 1 has no reported holder, so the grown
    // slot is synthetic.
    GenericAgent::apply_ams_payload(&object, "", false, extruders, false, json::array(), 0, 0,
                                    json::array({json{{"id", "255"}}}));
    REQUIRE(object.vt_slot.size() == 2);
    CHECK(object.vt_slot[0].id == "255");
    CHECK_FALSE(object.vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(object.vt_slot[0].is_empty);
    CHECK(object.vt_slot[1].id == "254");
    CHECK(object.vt_slot[1].is_slot_placeholder);

    // A refresh that reports no external holders leaves every extruder slot synthetic again.
    GenericAgent::apply_ams_payload(&object, "", false, extruders, false, json::array(), 0, 0, json::array());
    CHECK(object.vt_slot[0].is_slot_placeholder);
    CHECK(object.vt_slot[1].is_slot_placeholder);
}

TEST_CASE("The recorded H2D's missing-msg report replays through the Bambu translation", "[DeviceManager][answers]")
{
    const json recorded = read_json(report_path("bambu-h2d-ams-and-ht.json"));
    REQUIRE(recorded.at("messages").size() == 2);
    const json& status = recorded.at("messages").at(1);
    REQUIRE_FALSE(status.at("print").contains("msg"));

    ScopedSelectedPreset selected(SelectedPreset::none);
    RecordedPrinter      printer("bambu-h2d-ams-and-ht", true);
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

TEST_CASE("The device layer's answers for each recorded printer are as stored", "[DeviceManager][answers]")
{
    // Moonraker, Snapmaker and Creality recordings are omitted until those agents are migrated to
    // canonical OPCP; their fixtures are retained in tests/data/device_reports.
    const std::string name = GENERATE(as<std::string>{}, "opcp-one-tool-six-lane-box", "opcp-five-tools", "bambu-x1c-three-ams-and-ht",
                                      "bambu-p1s-ams", "bambu-a1-ams-lite", "bambu-h2d-ams-and-ht", "bambu-h2c-four-ams-and-ht",
                                      "bambu-a2l-ams-lite-and-ht");
    check_recorded_answers(name);
}
