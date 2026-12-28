// Match the include environment that libslic3r_gui TUs get from pchheader.hpp: Windows.h with
// WIN32_LEAN_AND_MEAN/NOMINMAX must come first so rpcndr.h's `byte` is processed before <cstddef>
// makes std::byte a competing candidate (otherwise the Windows COM headers pulled in via
// DeviceManager.hpp error with an ambiguous `byte`). wx/timer.h must precede DeviceManager.hpp,
// which includes DeviceErrorDialog.hpp (uses wxTimerEvent) before its own wx/timer.h include.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <cstddef>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "libslic3r/Config.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectTask.hpp"
#include <optional>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <catch2/catch_all.hpp>

#include <wx/colour.h>
#include <wx/timer.h>

#include "libslic3r/AppConfig.hpp"
#include <slic3r/Utils/IPrinterAgent.hpp>
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/OrcaPrinterAgent.hpp"

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevMapping.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"

#include <nlohmann/json.hpp>
#include "slic3r/GUI/DeviceCore/DevFilaSwitch.h"
#include "slic3r/GUI/DeviceCore/DevUtil.h"
#include "slic3r/GUI/Widgets/AMSItem.hpp"

using json = nlohmann::json;
using namespace Slic3r;

namespace {

// A lane of a unit, or a spool holder: an empty type is nothing loaded.
struct Lane
{
    std::string type;
    std::string color;
    std::string setting_id;
};

// A unit as the topology and the slot group describe it: the tools it feeds and its lanes.
struct Unit
{
    int               ams_id;
    std::vector<int>  feeds;
    std::vector<Lane> lanes;
};

json opcp_tray(const std::string& id, const Lane& lane)
{
    const bool loaded = !lane.type.empty();
    return {{"id", id},
            {"tray_type", lane.type},
            {"tray_info_idx", loaded ? (lane.setting_id.empty() ? "OFDSrzZ8" : lane.setting_id) : ""},
            {"tray_color", loaded ? lane.color : "00000000"},
            {"nozzle_temp_min", loaded ? "190" : "0"},
            {"nozzle_temp_max", loaded ? "230" : "0"},
            {"tag_uid", "0000000000000000"},
            {"setting_id", lane.setting_id}};
}

// Feeds `obj` as an OPCP printer with `tool_count` tools, the given units and one spool holder per
// tool (`holders[tool]`, empty where none is given): the manifest's topology, the slot group and
// the external virtual slots.
void feed_opcp(MachineObject& obj, int tool_count, const std::vector<Unit>& units, const std::vector<Lane>& holders = {})
{
    if (obj.printer_agent_id.empty())
        obj.printer_agent_id = ORCA_PRINTER_AGENT_ID;

    json topology = json::object();
    topology["tools"]          = json::array();
    topology["material_units"] = json::array();
    for (int tool = 0; tool < tool_count; ++tool)
        topology["tools"].push_back(json{{"id", "T" + std::to_string(tool)}});
    for (const Unit& unit : units) {
        json feeds = json::array();
        for (const int tool : unit.feeds)
            feeds.push_back("T" + std::to_string(tool));
        topology["material_units"].push_back(
            json{{"ams_id", unit.ams_id},
                 {"model", "Box"},
                 {"lane_count", static_cast<int>(unit.lanes.size())},
                 {"feeds", feeds},
                 {"dryer", false},
                 {"rfid", false}});
    }
    DevFilaSystemParser::ParseTopology(topology, obj.GetFilaSystem().get());

    json ams_units = json::array();
    for (const Unit& unit : units) {
        json trays = json::array();
        for (std::size_t slot = 0; slot < unit.lanes.size(); ++slot)
            trays.push_back(opcp_tray(std::to_string(slot), unit.lanes[slot]));
        ams_units.push_back(json{{"id", std::to_string(unit.ams_id)}, {"tray", trays}});
    }
    json slot_group = json::object();
    slot_group["ams"] = ams_units;
    json print = json::object();
    print["ams"] = slot_group;
    DevFilaSystemParser::ParseOpcp(print, &obj, obj.GetFilaSystem().get(), false);

    for (int tool = 0; tool < tool_count; ++tool) {
        const int  tray_id  = VIRTUAL_TRAY_MAIN_ID - tool;
        const Lane holder   = tool < static_cast<int>(holders.size()) ? holders[tool] : Lane{};
        DevAmsTray tray     = obj.parse_vt_tray(opcp_tray(std::to_string(tray_id), holder));
        grow_virtual_tray_slots(obj.vt_slot, static_cast<std::size_t>(tray_id));
        obj.vt_slot[static_cast<std::size_t>(VIRTUAL_TRAY_MAIN_ID - tray_id)] = tray;
    }
}

// A push_status report with `tool_count` tools and the given external virtual holders. Goes
// through the real parse_json/status path so vt_slot is built by the parser, not assigned in tests.
void report_external_slots(MachineObject& obj, const json& vir_slot, int tool_count = 1)
{
    json tools = json::array();
    for (int id = 0; id < tool_count; ++id) {
        const int holder = (VIRTUAL_TRAY_MAIN_ID - id) << 8;
        tools.push_back({{"id", id}, {"temp", 25}, {"info", 8}, {"snow", holder}, {"star", holder}, {"spre", holder}, {"hnow", id}});
    }
    json print = {{"command", "push_status"},
                  {"msg", 0},
                  {"sequence_id", "32000"},
                  {"gcode_state", "IDLE"},
                  {"device", {{"extruder", {{"state", tool_count}, {"info", tools}}}}},
                  {"vir_slot", vir_slot}};
    REQUIRE(obj.parse_json("lan", json{{"print", print}}.dump()) == 0);
}

class TestPrinterAgent final : public OrcaPrinterAgent
{
public:
    explicit TestPrinterAgent(std::string id)
        : OrcaPrinterAgent(""), m_info{std::move(id), "Test agent", "1.0", "mapping test agent"}
    {
    }

    AgentInfo get_agent_info() override { return m_info; }

private:
    AgentInfo m_info;
};

// A printer inserted through a real DeviceManager with cross-agent selection on.
// The same OPCP reports are exercised under different printer agent ids.
struct DeviceManagerRig
{
    AppConfig                         config;
    std::shared_ptr<TestPrinterAgent> agent;
    NetworkAgent                      network;
    DeviceManager                     manager;
    MachineObject*                    object = nullptr;

    explicit DeviceManagerRig(const std::string& agent_id)
        : agent(std::make_shared<TestPrinterAgent>(agent_id))
        , network(nullptr, agent)
        , manager(&network, false, &config)
    {
        config.set_bool("use_printer_agents", true);
        BBLocalMachine machine;
        machine.dev_id   = "mapping-device";
        machine.dev_name = "Mapping device";
        machine.dev_ip   = "192.0.2.40";
        object           = manager.insert_local_device(machine, "lan", "free", "", "access-code");
        REQUIRE(object != nullptr);
        object->printer_agent_id = agent_id;
    }
};

} // namespace

TEST_CASE("AMS tray placeholder state follows the latest status", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json empty_slot = json::parse(R"({
        "ams": {
            "ams": [ { "id": "0", "tray": [
                { "id": "0", "tray_slot_placeholder": "1", "tray_color": "00000000" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseOpcp(empty_slot, &obj, obj.GetFilaSystem().get(), false);

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    REQUIRE(tray->is_slot_placeholder);

    const json loaded_slot = json::parse(R"({
        "ams": {
            "ams": [ { "id": "0", "tray": [
                { "id": "0", "tray_color": "FF0000FF" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseOpcp(loaded_slot, &obj, obj.GetFilaSystem().get(), false);

    CHECK_FALSE(tray->is_slot_placeholder);
}

TEST_CASE("A filament level counts without an RFID tag only when the agent measured it", "[DevFilaSystem]")
{
    const bool has_tag  = GENERATE(false, true);
    const bool measured = GENERATE(false, true);
    CAPTURE(has_tag, measured);
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    json status = json::parse(R"({
        "ams": {
            "ams": [ { "id": "0", "tray": [
                { "id": "0", "tag_uid": "0000000000000000", "tray_type": "PLA", "tray_info_idx": "GFL99",
                  "tray_color": "FA7C0CFF", "nozzle_temp_min": "190", "nozzle_temp_max": "230", "remain": 74 }
            ] } ]
        }
    })");
    json& slot = status["ams"]["ams"][0]["tray"][0];
    slot["tag_uid"] = has_tag ? "5A2C1E8F00000000" : "0000000000000000";
    if (measured)
        slot["remain_measured"] = true;
    DevFilaSystemParser::ParseOpcp(status, &obj, obj.GetFilaSystem().get(), false);

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    CHECK(tray->is_remain_known() == (has_tag || measured));

    tray->m_fila_type = "PLA"; // parsing a type needs the running app

    GUI::AMSinfo info;
    REQUIRE(info.parse_ams_info(&obj, obj.GetFilaSystem()->GetAmsById("0"), true));
    REQUIRE(info.cans.size() == 1);
    CHECK(info.cans[0].material_remain == (has_tag || measured ? 74 : 100));

    // The tray is reused across reports, so a later one without the flag withdraws it.
    slot.erase("remain_measured");
    DevFilaSystemParser::ParseOpcp(status, &obj, obj.GetFilaSystem().get(), false);
    CHECK(tray->is_remain_known() == has_tag);
}

TEST_CASE("OPCP filament slots preserve every tool and unit binding", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const auto unit = [](int id, const std::string& type, const std::vector<std::string>& colors) {
        Unit result{id, {id}, {}};
        for (const std::string& color : colors)
            result.lanes.push_back({type, color, ""});
        result.lanes.push_back({});
        return result;
    };
    feed_opcp(obj, 4,
              {unit(0, "PLA", {"FF5733FF", "33C1FFFF", "8D33FFFF"}), unit(1, "ASA", {"33C1FFFF", "8D33FFFF", "FF5733FF"}),
               unit(2, "ABS", {"8D33FFFF", "FF5733FF", "33C1FFFF"}), unit(3, "PETG", {"FF5733FF", "33C1FFFF", "8D33FFFF"})},
              {{"PLA", "FFFFFFFF", "P0"}, {"ASA", "FFFFFFFF", "P1"}, {"", "", "P2"}, {"PETG", "FFFFFFFF", "P3"}});

    REQUIRE(obj.vt_slot.size() == 4);
    CHECK(obj.vt_slot[0].id == "255");
    CHECK(obj.vt_slot[1].id == "254");
    CHECK(obj.vt_slot[2].id == "253");
    CHECK(obj.vt_slot[3].id == "252");
    CHECK(obj.vt_slot[0].setting_id == "P0");
    CHECK(obj.vt_slot[1].setting_id == "P1");
    CHECK(obj.vt_slot[2].setting_id.empty()); // nothing loaded: the tray carries no filament id
    CHECK(obj.vt_slot[3].setting_id == "P3");

    REQUIRE(obj.GetFilaSystem()->GetAmsCount() == 4);
    for (int extruder = 0; extruder < 4; ++extruder) {
        const auto& ams = obj.GetFilaSystem()->GetAmsList().at(std::to_string(extruder));
        CHECK(ams->GetExtruderId() == extruder);
        CHECK(ams->GetBindedExtruderSet() == std::set<int>{extruder});
        REQUIRE(ams->GetTrays().size() == 4);
        CHECK(ams->GetTrays().at("0")->color != ams->GetTrays().at("1")->color);
        CHECK(ams->GetTrays().at("1")->color != ams->GetTrays().at("2")->color);
        CHECK(ams->GetTrays().at("3")->m_fila_type.empty());
    }

    CHECK(obj.contains_tray("253", "0"));
    CHECK(obj.get_tray("253", "0").setting_id.empty());
    CHECK(obj.GetFilaSystem()->GetExtruderIdByAmsId("253") == 2);

    const auto tray_index_map = obj.GetFilaSystem()->GetTrayIndexMap();
    REQUIRE(tray_index_map.count(252) == 1);
    CHECK(tray_index_map.at(252).first == 252);
    CHECK(tray_index_map.at(252).second == 0);
}

TEST_CASE("External virtual tray slots cover each extruder without shifting existing data", "[DevFilaSystem]")
{
    std::vector<DevAmsTray> slots;
    slots.emplace_back("255");
    slots[0].setting_id = "main-spool";

    // Ensure slots for three extruders, preserving the main spool's reported metadata.
    for (int extruder_id = 0; extruder_id < 3; ++extruder_id) {
        grow_virtual_tray_slots(slots, static_cast<std::size_t>(VIRTUAL_TRAY_MAIN_ID - extruder_id));
    }

    REQUIRE(slots.size() == 3);
    CHECK(slots[0].id == "255");
    CHECK(slots[1].id == "254");
    CHECK(slots[2].id == "253");
    CHECK(slots[0].setting_id == "main-spool");

    // Repeating the topology update is idempotent and leaves existing tray data intact.
    slots[2].setting_id = "third-spool";
    for (int extruder_id = 0; extruder_id < 3; ++extruder_id) {
        grow_virtual_tray_slots(slots, static_cast<std::size_t>(VIRTUAL_TRAY_MAIN_ID - extruder_id));
    }
    REQUIRE(slots.size() == 3);
    CHECK(slots[2].setting_id == "third-spool");
}

TEST_CASE("Sparse external spool reports retain their tool slot IDs", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    feed_opcp(obj, 3, {}, {{"PLA", "FFFFFFFF", "main-spool"}, {}, {"PETG", "FFFFFFFF", "third-spool"}});

    REQUIRE(obj.vt_slot.size() == 3);
    CHECK(obj.vt_slot[0].id == "255");
    CHECK(obj.vt_slot[0].setting_id == "main-spool");
    CHECK(obj.vt_slot[1].id == "254");
    CHECK(obj.vt_slot[2].id == "253");
    CHECK(obj.vt_slot[2].setting_id == "third-spool");
}

TEST_CASE("OPCP tray index map keys each lane by its unit and slot", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    std::vector<Unit> units;
    for (int ams_id = 0; ams_id < 2; ++ams_id)
        units.push_back({ams_id, {ams_id}, std::vector<Lane>(5)});
    feed_opcp(obj, 2, units);

    const auto tray_index_map = obj.GetFilaSystem()->GetTrayIndexMap();
    REQUIRE(tray_index_map.size() == 12);
    CHECK(tray_index_map.at(opcp_slot_key(0, 0)).first == 0);
    CHECK(tray_index_map.at(opcp_slot_key(0, 0)).second == 0);
    CHECK(tray_index_map.at(opcp_slot_key(0, 4)).first == 0);
    CHECK(tray_index_map.at(opcp_slot_key(0, 4)).second == 4);
    CHECK(tray_index_map.at(opcp_slot_key(1, 0)).first == 1);
    CHECK(tray_index_map.at(opcp_slot_key(1, 0)).second == 0);
    CHECK(tray_index_map.at(opcp_slot_key(1, 4)).first == 1);
    CHECK(tray_index_map.at(opcp_slot_key(1, 4)).second == 4);
}

TEST_CASE("OPCP tray index map handles unequal per-unit slot counts", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    feed_opcp(obj, 2, {{0, {0}, std::vector<Lane>(4)}, {1, {1}, std::vector<Lane>(12)}});

    const auto tray_index_map = obj.GetFilaSystem()->GetTrayIndexMap();
    REQUIRE(tray_index_map.size() == 18);
    // A unit's lanes keep their own numbers, whatever the units before it hold: unit 1's lane 0 is
    // not the fifth lane overall.
    CHECK(tray_index_map.at(opcp_slot_key(0, 3)).first == 0);
    CHECK(tray_index_map.at(opcp_slot_key(0, 3)).second == 3);
    CHECK(tray_index_map.at(opcp_slot_key(1, 0)).first == 1);
    CHECK(tray_index_map.at(opcp_slot_key(1, 0)).second == 0);
    CHECK(tray_index_map.at(opcp_slot_key(1, 11)).first == 1);
    CHECK(tray_index_map.at(opcp_slot_key(1, 11)).second == 11);
    CHECK(tray_index_map.count(4) == 0);
}

TEST_CASE("An OPCP unit reports its tray count", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    feed_opcp(obj, 2, {{0, {0}, std::vector<Lane>(8)}, {1, {1}, std::vector<Lane>(1)}});

    // Units are not capped at the four-slot contract; the reported tray count wins.
    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.at("0")->GetSlotCount() == 8);
    REQUIRE(ams_list.at("1")->GetSlotCount() == 1);
}

TEST_CASE("An AMS unit is shown under the name its topology gives it", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    obj.printer_agent_id = ORCA_PRINTER_AGENT_ID;

    DevFilaSystemParser::ParseTopology(json::parse(R"({"material_units":[
        {"ams_id":0,"model":"Box 2","lane_count":4,"feeds":["T0"],"unit_name":"Qidi Box 1","dryer":false,"rfid":false}]})"),
                                       obj.GetFilaSystem().get());
    DevFilaSystemParser::ParseOpcp(json::parse(R"({"ams":{"ams":[{"id":"0","tray":[]}]}})"), &obj,
                                   obj.GetFilaSystem().get(), false);

    DevAms* ams = obj.GetFilaSystem()->GetAmsById("0");
    REQUIRE(ams != nullptr);
    CHECK(ams->GetDisplayName().ToStdString() == "Qidi Box 1");

    // Without a topology name the unit falls back to its type: an AMS with id 0 is AMS-1.
    MachineObject unnamed(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    unnamed.printer_agent_id = ORCA_PRINTER_AGENT_ID;
    DevFilaSystemParser::ParseOpcp(json::parse(R"({"ams":{"ams":[{"id":"0","tray":[]}]}})"), &unnamed,
                                   unnamed.GetFilaSystem().get(), false);

    DevAms* fallback = unnamed.GetFilaSystem()->GetAmsById("0");
    REQUIRE(fallback != nullptr);
    CHECK(fallback->GetDisplayName().ToStdString() == "AMS-1");
}

TEST_CASE("A unit behind a switch maps to either tool it feeds", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    feed_opcp(obj, 2, {{0, {0, 1}, {{"PLA", "FF0000FF", ""}}}});

    obj.GetFilaSwitch()->ParseFilamentSwitches(json::parse(R"({"device":{"filament_switches":[
        {"installed":true,"routes":[{"port":"in_a","filament_present":true},{"port":"out_a","filament_present":true}]}]}})"));
    REQUIRE(obj.GetFilaSwitch()->IsInstalled());
    REQUIRE(obj.GetFilaSwitch()->HasRouting());

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().count(MAIN_EXTRUDER_ID) == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().count(DEPUTY_EXTRUDER_ID) == 1);

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "FF0000FF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);       // MappingOption: LEFT_AMS,RIGHT_AMS,LEFT_EXT,RIGHT_EXT (DevMapping.h:13-19)
    map_opt[MappingOption::USE_LEFT_AMS] = true;

    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);

    // A unit that feeds BOTH tools must still land the filament on its tray when only one side is
    // requested.
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == opcp_slot_key(0, 0));
    CHECK(result[0].ams_id == "0");
}

TEST_CASE("The binding set equals the tool a unit feeds when it feeds one", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    REQUIRE_FALSE(obj.GetFilaSwitch()->IsInstalled());

    // Unit 0 feeds tool 0 (right), unit 1 feeds tool 1 (left).
    feed_opcp(obj, 2, {{0, {0}, {{"PLA", "FF0000FF", ""}}}, {1, {1}, {{"PLA", "00FF00FF", ""}}}});

    // The invariant that keeps the binding-set mapping filter behavior-preserving for ordinary
    // printers: GetBindedExtruderSet() == { GetExtruderId() }.
    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.count("1") == 1);
    for (const char* id : {"0", "1"}) {
        const auto& ams = ams_list.at(id);
        INFO("ams " << id);
        REQUIRE(ams->GetBindedExtruderSet().size() == 1);
        REQUIRE(ams->GetBindedExtruderSet().count(ams->GetExtruderId()) == 1);
    }
    REQUIRE(ams_list.at("0")->GetExtruderId() == MAIN_EXTRUDER_ID);
    REQUIRE(ams_list.at("1")->GetExtruderId() == DEPUTY_EXTRUDER_ID);

    // A left-only request must exclude the MAIN-bound unit: the red filament exactly matches unit
    // 0's red tray, so landing anywhere but unit 1 (or unmapped) means the exclusion is broken.
    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "FF0000FF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_LEFT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].ams_id != "0");

    // The mirrored right-only request maps to the exact-match MAIN-bound unit.
    result.clear();
    map_opt[MappingOption::USE_LEFT_AMS]  = false;
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].ams_id == "0");
}

TEST_CASE("A unit the topology does not describe is excluded from mapping", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    feed_opcp(obj, 2, {});

    // The status lists unit 0, but the topology describes no unit: the unit survives (display keeps
    // working) with an EMPTY binding set that excludes it from mapping.
    const json print_json = json::parse(R"({
        "ams": { "ams": [ { "id": "0", "tray": [
            { "id": "0", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "FF0000FF" } ] } ] }
    })");
    DevFilaSystemParser::ParseOpcp(print_json, &obj, obj.GetFilaSystem().get(), false);

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().empty());

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "FF0000FF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_LEFT_AMS]  = true;
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == -1);
}

TEST_CASE("External spools map by their virtual tray id", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // One external spool per tool: 255 -> tool 0, 254 -> 1, 253 -> 2, 252 -> 3.
    feed_opcp(obj, 4, {},
              {{"PLA", "FF5733FF", "P0"}, {"ASA", "33C1FFFF", "P1"}, {"ABS", "8D33FFFF", "P2"}, {"PETG", "44AA22FF", "P3"}});
    REQUIRE(obj.vt_slot.size() == 4);
    REQUIRE(obj.vt_slot[2].id == "253");

    // Matches only tool 2's external spool (ABS / 8D33FFFF).
    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "ABS";
    fila.color = "8D33FFFF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_LEFT_EXT] = true;
    map_opt[MappingOption::USE_RIGHT_EXT] = true;

    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);

    REQUIRE(result.size() == 1);
    // The external spool keeps its virtual tray id (253), never a unit's slot key.
    CHECK(result[0].tray_id == 253);
    CHECK(result[0].ams_id == "253");
}

TEST_CASE("Mapping validation accepts only reported virtual slots", "[DevMapping]")
{
    DeviceManagerRig rig(ORCA_PRINTER_AGENT_ID);
    MachineObject&   obj = *rig.object;

    report_external_slots(obj, json::array({opcp_tray("255", {"PLA", "FFFFFFFF", "P0"}),
                                            opcp_tray("254", {"ASA", "FFFFFFFF", "P1"}),
                                            opcp_tray("253", {"ABS", "FFFFFFFF", "P2"})}), 3);
    REQUIRE(obj.vt_slot.size() == 3);

    FilamentInfo reported;
    reported.id      = 0;
    reported.tray_id = 253;
    reported.ams_id  = "253"; // tool 2's external slot, present in vt_slot
    reported.slot_id = "0";
    {
        std::vector<FilamentInfo> result{reported};
        CHECK(DevMappingUtil::is_valid_mapping_result(&obj, result, false));
        CHECK(DevMappingUtil::is_valid_mapping_result(&obj, result, false));
    }

    // A virtual id the printer never reported is rejected and fully cleared, so validating the
    // same mapping result again keeps rejecting it instead of treating stale ids as unmapped.
    FilamentInfo missing;
    missing.id      = 1;
    missing.tray_id = 252;
    missing.ams_id  = "252";
    missing.slot_id = "0";
    {
        std::vector<FilamentInfo> result{missing};
        CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, result, false));
        CHECK(result[0].tray_id == -1);
        CHECK(result[0].ams_id.empty());
        CHECK(result[0].slot_id.empty());
        CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, result, false));
    }
}

TEST_CASE("An empty slot keeps the project's filament on a printer that is not Bambu's", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    json unnamed             = opcp_tray("1", {"PETG", "FF0000FF", ""});
    unnamed["tray_info_idx"] = "";
    const json trays = json::array({opcp_tray("0", {}), unnamed, json{{"id", "2"}, {"tray_slot_placeholder", "1"}}});
    const json print = {{"ams", {{"ams", json::array({json{{"id", "0"}, {"tray", trays}}})}}}};
    DevFilaSystemParser::ParseOpcp(print, &obj, obj.GetFilaSystem().get(), false);

    const DevAmsTray* empty = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(empty != nullptr);
    CHECK_FALSE(empty->has_spool());
    CHECK(empty->keeps_project_filament(false));
    CHECK_FALSE(empty->keeps_project_filament(true));

    const DevAmsTray* petg = obj.GetFilaSystem()->GetAmsTray("0", "1");
    REQUIRE(petg != nullptr);
    CHECK(petg->has_spool());
    CHECK_FALSE(petg->keeps_project_filament(false));
    CHECK_FALSE(petg->keeps_project_filament(true));

    const DevAmsTray* placeholder = obj.GetFilaSystem()->GetAmsTray("0", "2");
    REQUIRE(placeholder != nullptr);
    CHECK(placeholder->keeps_project_filament(true));
}

TEST_CASE("An empty box slot between loaded ones keeps its position in a filament sync", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    feed_opcp(obj, 1, {{0, {0}, {{"PETG", "FF0000FF", ""}, {}, {"PLA", "0000FFFF", ""}}}});

    PresetBundle bundle;
    bundle.set_num_filaments(3, std::string("#111111"));
    for (int slot = 0; slot < 3; ++slot) {
        const DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", std::to_string(slot));
        REQUIRE(tray != nullptr);
        DynamicPrintConfig config;
        config.set_key_value("filament_id", new ConfigOptionStrings{tray->setting_id});
        config.set_key_value("filament_type", new ConfigOptionStrings{tray->m_fila_type});
        config.set_key_value("filament_colour", new ConfigOptionStrings{"#" + tray->color.substr(0, 6)});
        config.set_key_value("filament_colour_type", new ConfigOptionStrings{"1"});
        config.set_key_value("filament_multi_colour", new ConfigOptionStrings{});
        config.set_key_value("ams_id", new ConfigOptionStrings{"0"});
        config.set_key_value("slot_id", new ConfigOptionStrings{std::to_string(slot)});
        tray->write_sync_flags(config, false);
        bundle.filament_ams_list.emplace(slot, std::move(config));
    }

    std::vector<std::pair<DynamicPrintConfig*, std::string>> unknowns;
    std::map<int, AMSMapInfo>                                maps;
    MergeFilamentInfo                                        merge_info;
    CHECK(bundle.sync_ams_list(unknowns, false, maps, true, merge_info, false) == 3);
    CHECK(bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values ==
          std::vector<std::string>{"#FF0000", "#111111", "#0000FF"});
}

TEST_CASE("A filament cannot be mapped to an empty slot", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    feed_opcp(obj, 1, {{0, {0}, {{}, {"PLA", "FF0000FF", ""}}}});

    FilamentInfo empty;
    empty.id      = 0;
    empty.tray_id = opcp_slot_key(0, 0);
    empty.ams_id  = "0";
    empty.slot_id = "0";
    {
        std::vector<FilamentInfo> result{empty};
        CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, result, true));
        CHECK(result[0].tray_id == -1);
    }

    FilamentInfo loaded = empty;
    loaded.tray_id      = opcp_slot_key(0, 1);
    loaded.slot_id      = "1";
    {
        std::vector<FilamentInfo> result{loaded};
        CHECK(DevMappingUtil::is_valid_mapping_result(&obj, result, true));
    }
}

TEST_CASE("OPCP units on every tool join the mapping", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const std::vector<std::string> materials = {"PLA", "ASA", "ABS", "PETG", "TPU"};
    const std::vector<std::string> colors    = {"FF5733FF", "33C1FFFF", "8D33FFFF", "44AA22FF", "FFAA00FF"};

    std::vector<Unit> units;
    for (int extruder = 0; extruder < 5; ++extruder)
        units.push_back({extruder, {extruder}, {{materials[extruder], colors[extruder], ""}}});
    feed_opcp(obj, 5, units);
    REQUIRE(obj.GetFilaSystem()->GetAmsCount() == 5);

    // PETG / 44AA22FF is tool 3's unit slot.
    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PETG";
    fila.color = "44AA22FF";

    // The sidebar sync enables both legacy AMS flags, so every tool participates.
    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_LEFT_AMS]  = true;
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].ams_id == "3");
    CHECK(result[0].tray_id == opcp_slot_key(3, 0));

    // A legacy right-side-only request passes only the right flag: tool 3's unit stays out and
    // nothing in tool 0's unit matches PETG, so the filament is left unmapped.
    std::vector<FilamentInfo> split_result;
    map_opt[MappingOption::USE_LEFT_AMS] = false;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, split_result, map_opt, {}, false);
    REQUIRE(split_result.size() == 1);
    CHECK(split_result[0].tray_id == -1);

    // The send dialog names the filament's own tool instead of a legacy side. Only tool 3's
    // sources are candidates, so the same filament maps to that tool's unit.
    map_opt.assign(4, true); // both AMS flags and both external flags, as SelectMachine builds them
    std::vector<FilamentInfo> per_extruder_result;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, per_extruder_result, map_opt, {}, false, 3);
    REQUIRE(per_extruder_result.size() == 1);
    CHECK(per_extruder_result[0].ams_id == "3");
    CHECK(per_extruder_result[0].tray_id == opcp_slot_key(3, 0));
}

TEST_CASE("A per-extruder mapping request uses only that extruder's filament sources", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // Three tools with one unit each, plus a reported external spool on tool 1 only.
    feed_opcp(obj, 3,
              {{0, {0}, {{"PLA", "FF0000FF", ""}}}, {1, {1}, {{"ABS", "00FF00FF", ""}}}, {2, {2}, {{"PETG", "0000FFFF", ""}}}},
              {{}, {"ASA", "FFFF00FF", ""}, {}});
    REQUIRE(obj.GetFilaSystem()->GetAmsCount() == 3);
    REQUIRE(obj.vt_slot.size() == 3);
    CHECK(obj.vt_slot[1].id == "254");

    // Enable every source. The send dialog enables both AMS flags and, for an extruder without AMS,
    // both external flags; enabling all four here leaves the extruder filter as the only variable.
    const std::vector<bool> all_sources(4, true);

    // ABS is tool 1's unit colour. Asking for tool 2 must not borrow it.
    FilamentInfo abs;
    abs.id    = 0;
    abs.type  = "ABS";
    abs.color = "#00FF00FF";

    std::vector<FilamentInfo> foreign;
    DevMappingUtil::ams_filament_mapping(&obj, {abs}, foreign, all_sources, {}, false, 2);
    REQUIRE(foreign.size() == 1);
    CHECK(foreign[0].tray_id == -1);

    // The same request for tool 1 uses that tool's own unit.
    std::vector<FilamentInfo> own;
    DevMappingUtil::ams_filament_mapping(&obj, {abs}, own, all_sources, {}, false, 1);
    REQUIRE(own.size() == 1);
    CHECK(own[0].ams_id == "1");
    CHECK(own[0].tray_id == opcp_slot_key(1, 0));

    // With AMS disabled, tool 1's external spool (254) is its only candidate.
    FilamentInfo asa;
    asa.id    = 1;
    asa.type  = "ASA";
    asa.color = "#FFFF00FF";
    std::vector<bool> external_only(4, false);
    external_only[MappingOption::USE_LEFT_EXT]  = true;
    external_only[MappingOption::USE_RIGHT_EXT] = true;
    std::vector<FilamentInfo> external;
    DevMappingUtil::ams_filament_mapping(&obj, {asa}, external, external_only, {}, false, 1);
    REQUIRE(external.size() == 1);
    CHECK(external[0].ams_id == "254");
    CHECK(external[0].tray_id == 254);
}

TEST_CASE("The mapping status separates an empty request from an attempted mapping", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    std::vector<bool> ams_only(4, false);
    ams_only[MappingOption::USE_LEFT_AMS]  = true;
    ams_only[MappingOption::USE_RIGHT_AMS] = true;

    // No filaments: the matcher did not run.
    std::vector<FilamentInfo> empty_result;
    CHECK(DevMappingUtil::ams_filament_mapping(&obj, {}, empty_result, ams_only, {}, false, 0) == -1);
    CHECK(empty_result.empty());

    // A non-empty request always reports 0 once attempted, even when no slot matches. Validity is
    // the caller's separate check, so a caller aggregating several extruders must not read 0 as
    // "every extruder mapped".
    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "#FF0000FF";
    std::vector<FilamentInfo> result;
    CHECK(DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, ams_only, {}, false, 0) == 0);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == -1);
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, result, true));
}

TEST_CASE("An external spool is suppressed when its tool has unit filament", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // One unit on tool 2 (red ABS) plus one external spool per tool; tool 2's external spool is
    // green ABS, which is what the sliced filament matches exactly.
    feed_opcp(obj, 5, {{2, {2}, {{"ABS", "FF0000FF", ""}}}},
              {{"PLA", "FF5733FF", ""}, {"ASA", "33C1FFFF", ""}, {"ABS", "00FF00FF", ""}, {"PETG", "44AA22FF", ""}, {"TPU", "FFAA00FF", ""}});
    REQUIRE(obj.vt_slot.size() == 5);
    REQUIRE(obj.vt_slot[2].id == "253");

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "ABS";
    // FilamentInfo.color carries the "#RRGGBBAA" form the GUI builds for a sliced filament
    // (SelectMachine/SyncAmsInfoDialog); tray colors are the bare RRGGBBAA DevAmsTray::decode_color
    // consumes. A bare string here is not parsed by wxColour's hex branch and reads as black.
    fila.color = "#00FF00FF";

    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_LEFT_AMS]  = true;
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    map_opt[MappingOption::USE_LEFT_EXT]  = true;
    map_opt[MappingOption::USE_RIGHT_EXT] = true;

    // With suppression off the exact-match external spool (253) wins over the red unit tray.
    std::vector<FilamentInfo> result;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == 253);
    CHECK(result[0].ams_id == "253");

    // With suppression on, tool 2 already has unit filament in this mapping, so its external
    // spool is dropped and the unit tray is the only candidate left.
    std::vector<FilamentInfo> suppressed;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, suppressed, map_opt, {}, true);
    REQUIRE(suppressed.size() == 1);
    CHECK(suppressed[0].ams_id == "2");
    CHECK(suppressed[0].tray_id == opcp_slot_key(2, 0));
}

TEST_CASE("A reported unknown external spool is usable for every printer agent while a confirmed empty one is not",
          "[DevMapping]")
{
    const std::string agent_id = GENERATE(std::string(ORCA_PRINTER_AGENT_ID),
                                          std::string(BBL_PRINTER_AGENT_ID),
                                          std::string(MOONRAKER_PRINTER_AGENT_ID));
    INFO("agent=" << agent_id);

    DeviceManagerRig rig(agent_id);
    MachineObject&   obj = *rig.object;

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "#FF0000FF";
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_RIGHT_EXT] = true;

    // A reported id-only external holder goes through the status parser and stays an unknown
    // reported slot, not a placeholder: it is a mapping and validation candidate for every agent.
    report_external_slots(obj, json::array({json{{"id", "255"}}}));
    REQUIRE(obj.vt_slot.size() == 1);
    CHECK(obj.vt_slot[0].id == "255");
    CHECK_FALSE(obj.vt_slot[0].is_empty);
    CHECK_FALSE(obj.vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(obj.vt_slot[0].is_tray_info_ready());

    std::vector<FilamentInfo> result;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == 255);
    CHECK(result[0].ams_id == "255");
    CHECK(DevMappingUtil::is_valid_mapping_result(&obj, result, true));
    CHECK(DevMappingUtil::is_valid_mapping_result(&obj, result, true));

    // A reported external slot with explicit empty material data is a confirmed empty slot: it is
    // neither a mapping candidate nor a valid target, and rejection clears every target id.
    report_external_slots(obj, json::array({json{{"id", "255"},
                                                 {"tray_info_idx", ""},
                                                 {"tray_type", ""},
                                                 {"tray_color", "00000000"},
                                                 {"tag_uid", "0000000000000000"}}}));
    REQUIRE(obj.vt_slot.size() == 1);
    CHECK_FALSE(obj.vt_slot[0].is_slot_placeholder);
    CHECK(obj.vt_slot[0].is_empty);

    result.clear();
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == -1);

    FilamentInfo empty_target;
    empty_target.id      = 0;
    empty_target.tray_id = 255;
    empty_target.ams_id  = "255";
    empty_target.slot_id = "0";
    std::vector<FilamentInfo> to_validate{empty_target};
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, to_validate, true));
    CHECK(to_validate[0].tray_id == -1);
    CHECK(to_validate[0].ams_id.empty());
    CHECK(to_validate[0].slot_id.empty());
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, to_validate, true));
}

TEST_CASE("Mapping validation rejects a synthetic placeholder and clears the target every time", "[DevMapping]")
{
    const std::string agent_id = GENERATE(std::string(ORCA_PRINTER_AGENT_ID), std::string(MOONRAKER_PRINTER_AGENT_ID));
    INFO("agent=" << agent_id);

    DeviceManagerRig rig(agent_id);
    MachineObject&   obj = *rig.object;
    // Two tools, only tool 0's holder reported: the shared topology fills tool 1's slot as an
    // omitted placeholder, which must not be a valid mapping target.
    report_external_slots(obj, json::array({json{{"id", "255"}}}), 2);
    REQUIRE(obj.vt_slot.size() == 2);
    CHECK_FALSE(obj.vt_slot[0].is_slot_placeholder);
    CHECK(obj.vt_slot[1].is_slot_placeholder);
    CHECK(obj.vt_slot[1].id == "254");

    FilamentInfo placeholder_target;
    placeholder_target.id      = 0;
    placeholder_target.tray_id = 254;
    placeholder_target.ams_id  = "254";
    placeholder_target.slot_id = "0";
    std::vector<FilamentInfo> to_validate{placeholder_target};
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, to_validate, true));
    CHECK(to_validate[0].tray_id == -1);
    CHECK(to_validate[0].ams_id.empty());
    CHECK(to_validate[0].slot_id.empty());
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, to_validate, true));
}

TEST_CASE("An unreported main external slot is excluded until the printer reports it", "[DevMapping]")
{
    const std::string agent_id = GENERATE(std::string(ORCA_PRINTER_AGENT_ID),
                                          std::string(BBL_PRINTER_AGENT_ID),
                                          std::string(MOONRAKER_PRINTER_AGENT_ID));
    INFO("agent=" << agent_id);

    DeviceManagerRig rig(agent_id);
    MachineObject&   obj = *rig.object;

    // The seeded slot 255 is synthetic topology, not a reported holder: it is neither an automatic
    // mapping candidate nor a valid mapping target while the printer has not reported it.
    REQUIRE(obj.vt_slot.size() == 1);
    CHECK(obj.vt_slot[0].id == "255");
    CHECK(obj.vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(obj.vt_slot[0].is_empty);

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "#FF0000FF";
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_RIGHT_EXT] = true;
    std::vector<FilamentInfo> result;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == -1);
    CHECK(result[0].ams_id.empty());

    FilamentInfo unreported_target;
    unreported_target.id      = 0;
    unreported_target.tray_id = 255;
    unreported_target.ams_id  = "255";
    unreported_target.slot_id = "0";
    std::vector<FilamentInfo> to_validate{unreported_target};
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, to_validate, true));
    CHECK(to_validate[0].tray_id == -1);
    CHECK(to_validate[0].ams_id.empty());
    CHECK(to_validate[0].slot_id.empty());
    CHECK_FALSE(DevMappingUtil::is_valid_mapping_result(&obj, to_validate, true));

    // An explicitly reported id-only holder is unknown, not synthetic: it stays pickable and is
    // accepted by auto-mapping and validation.
    report_external_slots(obj, json::array({json{{"id", "255"}}}));
    REQUIRE(obj.vt_slot.size() == 1);
    CHECK_FALSE(obj.vt_slot[0].is_slot_placeholder);
    CHECK_FALSE(obj.vt_slot[0].is_empty);

    result.clear();
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == 255);
    CHECK(result[0].ams_id == "255");
    CHECK(DevMappingUtil::is_valid_mapping_result(&obj, result, true));

    FilamentInfo reported_target;
    reported_target.id      = 0;
    reported_target.tray_id = 255;
    reported_target.ams_id  = "255";
    reported_target.slot_id = "0";
    std::vector<FilamentInfo> report_check{reported_target};
    CHECK(DevMappingUtil::is_valid_mapping_result(&obj, report_check, true));
}

TEST_CASE("Tray colours decode with or without a leading hash", "[DevFilaSystem]")
{
    // The printer reports "RRGGBBAA"; the send dialog stores a picked slot's colour as "#RRGGBBAA".
    const wxColour red(0xE0, 0x30, 0x20, 0xFF);
    CHECK(DevAmsTray::decode_color("E03020FF") == red);
    CHECK(DevAmsTray::decode_color("#E03020FF") == red);
    CHECK(DevAmsTray::decode_color("#E03020") == wxColour(255, 255, 255, 255));
    CHECK(DevAmsTray::decode_color("") == wxColour(255, 255, 255, 255));
}

// Sets the rack topology: a direct-connected rack feeds each hotend from its own AMS slot,
// while a shared rack (H2C) takes hotends from either.
static void set_rack_topology(MachineObject& obj, bool direct, int positions = 5)
{
    json position_list = json::array();
    for (int id = 0; id < positions; ++id)
        position_list.push_back({{"id", id}, {"tools", {"T0"}}});
    json rack = {{"id", "rack0"}, {"kind", direct ? "direct" : "shared"}, {"positions", position_list}};
    obj.GetNozzleSystem()->ParseOpcpRackTopology(json{{"nozzle_racks", json::array({rack})}});
}

static bool parse_opcp_extruders(MachineObject& obj, int count, int mounted_nozzle)
{
    json info = json::array();
    for (int id = 0; id < count; ++id) {
        const bool mounted = id == 0 && mounted_nozzle >= 0;
        info.push_back({{"id", id},
                        {"temp", 0},
                        {"info", mounted ? 1 << 3 : 0},
                        {"snow", 65535},
                        {"star", 65535},
                        {"spre", 65535},
                        {"hnow", mounted ? mounted_nozzle : 0}});
    }
    return ExtderSystemParser::ParseOpcp(json{{"state", count}, {"info", info}}, obj.GetExtderSystem());
}

// A canonical device.nozzle with one nozzle at each occupied position; `occupied` maps rack
// position to nozzle id, and positions not listed are empty.
static json opcp_nozzle_report(const std::map<int, int>& occupied)
{
    json info = json::array();
    json positions = json::array();
    for (const auto& [position, nozzle] : occupied) {
        info.push_back({{"id", nozzle},
                        {"diameter", 0.4},
                        {"type", "HS01"},
                        {"home_position", {{"rack_id", "rack0"}, {"position_id", position}}}});
    }
    for (int position = 0; position < 7; ++position) {
        json entry = {{"id", position}, {"occupied", false}, {"connected", true}};
        if (const auto it = occupied.find(position); it != occupied.end()) {
            entry["occupied"]  = true;
            entry["nozzle_id"] = it->second;
        }
        positions.push_back(std::move(entry));
    }
    json rack = {{"id", "rack0"},
                 {"position", "center"},
                 {"state", "idle"},
                 {"calibrated", true},
                 {"positions", positions}};
    return json{{"info", info}, {"racks", json::array({rack})}};
}

static void parse_device_report(MachineObject& obj, const json& nozzle, int extruder_count, int mounted_nozzle)
{
    REQUIRE(DevNozzleSystemParser::ParseOpcp(nozzle, obj.GetNozzleSystem()));
    REQUIRE(parse_opcp_extruders(obj, extruder_count, mounted_nozzle));
    DevNozzleSystemParser::MountOpcp(obj.GetNozzleSystem(), obj.GetExtderSystem()->GetOpcpMountedNozzles());
}

TEST_CASE("The rack topology kind decides a direct-connected rack", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    auto rack = obj.GetNozzleSystem()->GetNozzleRack();
    CHECK_FALSE(rack->IsDirectConnectedRack());

    set_rack_topology(obj, true);
    CHECK(rack->IsDirectConnectedRack());

    set_rack_topology(obj, false);
    CHECK_FALSE(rack->IsDirectConnectedRack());

    rack->Reset();
    CHECK_FALSE(rack->IsDirectConnectedRack());
}

TEST_CASE("A direct-connected rack on the only extruder holds every filament", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    CHECK_FALSE(obj.GetNozzleSystem()->IsRackOnSoleExtruder());

    set_rack_topology(obj, true);
    CHECK(obj.GetNozzleSystem()->IsRackOnSoleExtruder());
    CHECK(obj.GetNozzleSystem()->GetRackLogicExtruderId() == LOGIC_UNIQUE_EXTRUDER_ID);

    REQUIRE(parse_opcp_extruders(obj, 2, -1));
    CHECK_FALSE(obj.GetNozzleSystem()->IsRackOnSoleExtruder());
    CHECK(obj.GetNozzleSystem()->GetRackLogicExtruderId() == LOGIC_R_EXTRUDER_ID);
}

TEST_CASE("A docked direct-connected rack on one extruder reports every hotend present", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    set_rack_topology(obj, true);
    parse_device_report(obj, opcp_nozzle_report({{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 4}}), 1, -1);

    const auto rack = obj.GetNozzleSystem()->GetNozzleRack();
    CHECK(rack->IsDirectConnectedRack());
    CHECK(obj.GetNozzleSystem()->IsRackOnSoleExtruder());
    CHECK(obj.GetNozzleSystem()->GetRackLogicExtruderId() == LOGIC_UNIQUE_EXTRUDER_ID);
    CHECK(obj.GetNozzleSystem()->GetExtNozzles().empty());

    const auto& rack_nozzles = rack->GetRackNozzles();
    CHECK(rack_nozzles.size() == 5);
    for (const auto& [id, nozzle] : rack_nozzles) {
        CAPTURE(id);
        CHECK(nozzle.IsExist());
        CHECK_FALSE(nozzle.IsToolLostInHolder());
    }
}

TEST_CASE("A hotend left on the toolhead after a cancelled print is not reported lost", "[DevNozzleRack][Regression]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    set_rack_topology(obj, true);
    parse_device_report(obj, opcp_nozzle_report({{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 4}}), 1, 0);
    const DevNozzleSystem* nozzle_sys = obj.GetNozzleSystem();

    // The toolhead holds a hotend, so Send does not report that no hotend is available.
    const auto& toolhead = nozzle_sys->GetExtNozzles();
    REQUIRE(toolhead.count(0) == 1);
    CHECK(toolhead.at(0).IsExist());
    CHECK(toolhead.at(0).IsHotend());

    // Its holder stays connected, but no rack entry is left without its hotend.
    const auto& rack_nozzles = nozzle_sys->GetNozzleRack()->GetRackNozzles();
    CHECK(rack_nozzles.size() == 4);
    for (const auto& [id, nozzle] : rack_nozzles) {
        CAPTURE(id);
        CHECK_FALSE(nozzle.IsToolLostInHolder());
    }

    // The toolhead hotend is still found by the rack position it came from.
    const auto at_position_0 = nozzle_sys->GetNozzleByAddrId(0);
    REQUIRE(at_position_0.has_value());
    CHECK(at_position_0->GetNozzleId() == 0);
}

TEST_CASE("A slot's hotend must itself match the sliced nozzle", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    set_rack_topology(obj, true);
    json nozzle = opcp_nozzle_report({{0, 0}, {1, 1}, {2, 2}, {3, 3}});
    for (auto& entry : nozzle["info"])
        if (entry["id"].get<int>() == 3)
            entry["diameter"] = 0.2;
    // Position 4 is occupied by a hotend whose identity the printer did not report.
    nozzle["racks"][0]["positions"][4]["occupied"] = true;
    parse_device_report(obj, nozzle, 1, 0);
    const DevNozzleSystem* nozzle_sys = obj.GetNozzleSystem();

    CHECK(nozzle_sys->IsMatchingHotendAt(0, NozzleFlowType::S_FLOW, 0.4f));
    CHECK(nozzle_sys->IsMatchingHotendAt(1, NozzleFlowType::S_FLOW, 0.4f));
    CHECK_FALSE(nozzle_sys->IsMatchingHotendAt(3, NozzleFlowType::S_FLOW, 0.4f));
    CHECK(nozzle_sys->IsMatchingHotendAt(3, NozzleFlowType::S_FLOW, 0.2f));
    CHECK_FALSE(nozzle_sys->IsMatchingHotendAt(4, NozzleFlowType::S_FLOW, 0.4f));
    CHECK_FALSE(nozzle_sys->IsMatchingHotendAt(5, NozzleFlowType::S_FLOW, 0.4f));
}

static void parse_rack_ams(MachineObject& obj)
{
    json unit = {{"ams_id", 33}, {"model", "AMS-3P"}, {"lane_count", 7}, {"feeds", {"T0"}}};
    DevFilaSystemParser::ParseTopology(json{{"material_units", json::array({unit})}}, obj.GetFilaSystem().get());
    json slot = {{"id", "33"}, {"tray", json::array()}};
    DevFilaSystemParser::ParseOpcp(json{{"ams", {{"ams", json::array({slot})}}}}, &obj, obj.GetFilaSystem().get(), false);
}

TEST_CASE("A rack AMS slot feeds the rack position with its number", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    set_rack_topology(obj, true, 7);
    parse_device_report(obj, opcp_nozzle_report({{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 4}}), 1, 0);
    parse_rack_ams(obj);

    // One external spool per position, as the printer reports them: 255 down to 249.
    obj.vt_slot.clear();
    for (int id = 255; id >= 249; --id)
        obj.vt_slot.emplace_back(std::to_string(id));

    const DevNozzleSystem* nozzle_sys = obj.GetNozzleSystem();
    for (int position = 0; position < 7; ++position) {
        CAPTURE(position);
        const std::optional<int> hotend = position < 5 ? std::optional<int>(position) : std::nullopt;
        for (const DevAmsSlotId& slot : {DevAmsSlotId{33, position}, DevAmsSlotId{255 - position, 0}}) {
            CHECK(nozzle_sys->GetRackPositionByBindSlot(slot) == std::optional<int>(position));
            CHECK(nozzle_sys->GetAddrIdByBindSlot(slot) == hotend);
        }
    }
    CHECK_FALSE(nozzle_sys->GetRackPositionByBindSlot({33, 7}).has_value());
}

TEST_CASE("A direct-connected rack on a printer with two extruders does not hold every filament", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    set_rack_topology(obj, true);
    REQUIRE(parse_opcp_extruders(obj, 2, -1));

    REQUIRE(obj.GetExtderSystem()->GetTotalExtderCount() == 2);
    CHECK(obj.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());
    CHECK_FALSE(obj.GetNozzleSystem()->IsRackOnSoleExtruder());
    CHECK(obj.GetNozzleSystem()->GetRackLogicExtruderId() == LOGIC_R_EXTRUDER_ID);
}

TEST_CASE("The slots of a rack AMS have tray ids of their own", "[DevFilaSystem]")
{
    // The send dialog labels a rack AMS tray by its unit and slot, never a flat index.
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    parse_rack_ams(obj);

    const DevAms* ams = obj.GetFilaSystem()->GetAmsById("33");
    REQUIRE(ams != nullptr);
    CHECK(ams->IsRackAms());
    REQUIRE(ams->GetSlotCount() == 7);

    const auto tray_map = obj.GetFilaSystem()->GetTrayIndexMap();
    for (int slot = 0; slot < ams->GetSlotCount(); ++slot) {
        CAPTURE(slot);
        const auto tray = tray_map.find(opcp_slot_key(33, slot));
        REQUIRE(tray != tray_map.end());
        CHECK(tray->second == DevAmsSlotId{33, slot});
    }
}
