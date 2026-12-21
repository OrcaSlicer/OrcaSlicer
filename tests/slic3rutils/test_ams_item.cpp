// why: match the GUI include order to avoid rpcndr.h byte/std::byte
// ambiguity in the Windows COM headers.
#include "catch2/catch_test_macros.hpp"
#include <cstddef>
#include <slic3r/GUI/DeviceCore/DevDefs.h>
#include <cstdlib>
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_all.hpp>

#include <wx/timer.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

#include "slic3r/GUI/Widgets/AMSItem.hpp"
#include "slic3r/GUI/Widgets/AMSTopology.hpp"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"

using json = nlohmann::json;
using namespace Slic3r;
using namespace Slic3r::GUI;

// A configured slot the wire reports as having no filament (all material fields
// present and empty) is "Empty", not the unknown "?" the UI draws for a tray
// whose info is missing. The distinction must survive into the AMS panel model.
TEST_CASE("Configured empty AMS trays remain distinct from unknown trays", "[AMSItem]")
{
    MachineObject machine(nullptr, nullptr, "test", "test-device", "127.0.0.1");
    machine.printer_agent_id = "orca";
    DevFilaSystemParser::ParseTopology(json::parse(R"({"material_units":[
        {"ams_id":0,"model":"Box 2","lane_count":2,"feeds":["T0"],"dryer":false,"rfid":false}]})"),
                                       machine.GetFilaSystem().get());

    // An OPCP unit and its trays are present because status lists them.
    const json print_json = json::parse(R"({
        "ams": {
            "ams": [ { "id": "0", "tray": [
                { "id": "0", "tag_uid": "0000000000000000", "tray_info_idx": "", "tray_type": "", "tray_color": "00000000" },
                { "id": "1" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseOpcp(print_json, &machine, machine.GetFilaSystem().get(), false);

    const auto& ams_list = machine.GetFilaSystem()->GetAmsList();
    const auto  ams_it   = ams_list.find("0");
    REQUIRE(ams_it != ams_list.end());
    auto* ams = ams_it->second;
    REQUIRE(ams != nullptr);
    REQUIRE(ams->GetTray("0") != nullptr);
    CHECK(ams->GetTray("0")->is_empty);

    AMSinfo info;
    REQUIRE(info.parse_ams_info(&machine, ams));
    REQUIRE(info.cans.size() == 2);

    CHECK(info.cans[0].is_empty);
    CHECK(info.cans[0].material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND);
    CHECK_FALSE(info.cans[1].is_empty);
    CHECK(info.cans[1].material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND);
}

// OPCP lists only a unit's configured slots, so an eight-lane unit may report lanes 0, 2 and 5 alone.
TEST_CASE("An OPCP unit's slots are drawn by their ids, not by their count", "[AMSItem]")
{
    MachineObject machine(nullptr, nullptr, "test", "test-device", "127.0.0.1");
    machine.printer_agent_id = "orca";
    DevFilaSystemParser::ParseTopology(json::parse(R"({"material_units":[
        {"ams_id":0,"model":"Box 8","lane_count":8,"feeds":["T0"],"dryer":false,"rfid":false}]})"),
                                       machine.GetFilaSystem().get());
    const json print_json = json::parse(R"({
        "ams": { "ams": [ { "id": "0", "tray": [
            { "id": "5", "tray_type": "PETG", "tray_info_idx": "OFYPdQJh", "tray_color": "000000FF" },
            { "id": "0", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "FFFFFFFF" },
            { "id": "2", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "FF0000FF" }
        ] } ] }
    })");
    DevFilaSystemParser::ParseOpcp(print_json, &machine, machine.GetFilaSystem().get(), false);
    auto* ams = machine.GetFilaSystem()->GetAmsById("0");
    REQUIRE(ams != nullptr);

    AMSinfo info;
    REQUIRE(info.parse_ams_info(&machine, ams));
    std::vector<std::string> drawn;
    for (const Caninfo& can : info.cans)
        drawn.push_back(can.can_id);
    CHECK(drawn == std::vector<std::string>{"0", "2", "5"});
    CHECK(info.cans[2].material_name == "PETG");

    // The Device tab selects a drawn slot by its position and reports the slot's id, which Load,
    // Unload and the RFID read send: the third drawn slot is lane 5, named A6.
    CHECK(info.can_id_at(2) == "5");
    CHECK(info.can_position("5") == 2);
    // The load path of lane 2 is drawn from the second slot, the one drawn for lane 2.
    CHECK(info.can_position("2") == 1);
    CHECK(info.can_position("1") == -1);
    CHECK(info.can_id_at(3).empty());
    CHECK(machine.GetFilaSystem()->GetSlotLabelByPosition(0, std::stoi(info.can_id_at(2))) == "A6");

    // Lane 5 unconfigured and lane 6 configured instead: same count, other slots, so the drawn slots are rebuilt.
    AMSinfo moved = info;
    moved.cans[2].can_id = "6";
    CHECK(info.same_slots(info));
    CHECK_FALSE(info.same_slots(moved));
}

TEST_CASE("Empty external slots remain distinct from unknown slots", "[AMSItem]")
{
    MachineObject machine(nullptr, nullptr, "test", "test-device", "127.0.0.1");
    machine.printer_agent_id = "orca";

    DevAmsTray empty_slot = machine.parse_vt_tray(json::parse(R"({
        "id": "255", "tag_uid": "0000000000000000", "tray_info_idx": "", "tray_type": "", "tray_color": "00000000"
    })"));
    CHECK(empty_slot.is_empty);

    AMSinfo empty_info;
    empty_info.parse_ext_info(&machine, empty_slot);
    CHECK(empty_info.cans[0].is_empty);
    CHECK(empty_info.cans[0].material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL);

    DevAmsTray unknown_slot = machine.parse_vt_tray(json::parse(R"({"id": "254"})"));
    CHECK_FALSE(unknown_slot.is_empty);

    AMSinfo unknown_info;
    unknown_info.parse_ext_info(&machine, unknown_slot);
    CHECK_FALSE(unknown_info.cans[0].is_empty);
    CHECK(unknown_info.cans[0].material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL);
}

// Only the OrcaSonar agent opts into the "Empty" classification. Bambu and other
// agents keep the unknown "?" for a present-but-blank tray, so they must leave the
// empty flag untouched.
TEST_CASE("Bambu-style agents keep blank AMS trays as unknown", "[AMSItem]")
{
    MachineObject machine(nullptr, nullptr, "test", "test-device", "127.0.0.1");
    machine.printer_agent_id = "bbl";

    const json print_json = json::parse(R"({
        "ams": {
            "ams_exist_bits": "1",
            "tray_exist_bits": "3",
            "ams": [ { "id": "0", "info": "0001", "tray": [
                { "id": "0", "tag_uid": "0000000000000000", "tray_info_idx": "", "tray_type": "", "tray_color": "00000000" },
                { "id": "1" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_json, &machine, machine.GetFilaSystem().get(), false);

    const auto& ams_list = machine.GetFilaSystem()->GetAmsList();
    const auto  ams_it   = ams_list.find("0");
    REQUIRE(ams_it != ams_list.end());
    auto* ams = ams_it->second;
    REQUIRE(ams != nullptr);
    REQUIRE(ams->GetTray("0") != nullptr);
    CHECK_FALSE(ams->GetTray("0")->is_empty);

    AMSinfo info;
    REQUIRE(info.parse_ams_info(&machine, ams));
    REQUIRE(info.cans.size() == 2);
    CHECK_FALSE(info.cans[0].is_empty);
}

TEST_CASE("Bambu-style agents keep blank external slots as unknown", "[AMSItem]")
{
    MachineObject machine(nullptr, nullptr, "test", "test-device", "127.0.0.1");
    machine.printer_agent_id = "bbl";

    DevAmsTray empty_slot = machine.parse_vt_tray(json::parse(R"({
        "id": "255", "tag_uid": "0000000000000000", "tray_info_idx": "", "tray_type": "", "tray_color": "00000000"
    })"));
    CHECK_FALSE(empty_slot.is_empty);

    AMSinfo info;
    info.parse_ext_info(&machine, empty_slot);
    CHECK_FALSE(info.cans[0].is_empty);
}

TEST_CASE("Extra external holders keep their slot ids and resolve only to reported tools", "[AMSItem]")
{
    MachineObject machine(nullptr, nullptr, "test", "extra-holders-device", "127.0.0.1");
    machine.printer_agent_id = "orca";

    const auto add_holders = [&machine](int first_id, int last_id) {
        for (int id = last_id; id >= first_id; --id) {
            json tray_json;
            tray_json["id"]            = std::to_string(id);
            tray_json["tray_type"]     = "PLA";
            tray_json["tray_info_idx"] = "OFDSrzZ8";
            tray_json["tray_color"]    = "FF0000FF";
            DevAmsTray tray = machine.parse_vt_tray(tray_json);
            grow_virtual_tray_slots(machine.vt_slot, static_cast<std::size_t>(id));
            machine.vt_slot[VIRTUAL_TRAY_MAIN_ID - id] = tray;
        }
    };

    SECTION("single tool") {
        REQUIRE(machine.GetExtderSystem()->GetTotalExtderCount() == 1);
        add_holders(247, VIRTUAL_TRAY_MAIN_ID);

        AMSinfo extra_info;
        extra_info.parse_ext_info(&machine, machine.vt_slot[VIRTUAL_TRAY_MAIN_ID - 247]);
        CHECK(extra_info.ams_id == "247");
        CHECK(extra_info.nozzle_id == 0);
        CHECK(extra_info.feeds == std::vector<int>{0});
        CHECK(extra_info.lane_tools == std::vector<std::vector<int>>{{0}});
        CHECK(extra_info.cans[0].tool_ids == std::vector<int>{0});

        AMSTopologyModel model = build_ams_topology(&machine);
        REQUIRE(model.tools.size() == 1);
        REQUIRE(model.externals.size() == 9);
        REQUIRE(model.external(0) != nullptr);
        CHECK(model.external(0)->ams_id == VIRTUAL_TRAY_MAIN_ID);
        for (int id = 247; id <= VIRTUAL_TRAY_MAIN_ID; ++id) {
            const AMSTopologyExternal* ext = model.external_by_slot(id);
            REQUIRE(ext != nullptr);
            CHECK(ext->tool == 0);
            CHECK(ext->present);
        }
    }

    SECTION("several tools") {
        json extruder = {{"state", 2}, {"info", json::array()}};
        for (int tool = 0; tool < 2; ++tool)
            extruder["info"].push_back({{"id", tool}, {"temp", 25}, {"info", 8},
                                        {"snow", (255 - tool) << 8}, {"star", (255 - tool) << 8}, {"spre", (255 - tool) << 8}, {"hnow", tool}});
        REQUIRE(ExtderSystemParser::ParseOpcp(extruder, machine.GetExtderSystem()));
        add_holders(253, VIRTUAL_TRAY_MAIN_ID);

        AMSinfo slot254_info;
        slot254_info.parse_ext_info(&machine, machine.vt_slot[VIRTUAL_TRAY_MAIN_ID - 254]);
        CHECK(slot254_info.nozzle_id == 1);

        AMSinfo extra_info;
        extra_info.parse_ext_info(&machine, machine.vt_slot[VIRTUAL_TRAY_MAIN_ID - 253]);
        CHECK(extra_info.ams_id == "253");
        CHECK(extra_info.nozzle_id == -1);
        CHECK(extra_info.feeds.empty());
        CHECK(extra_info.cans[0].tool_ids.empty());

        AMSinfo bad_info;
        bad_info.parse_ext_info(&machine, machine.parse_vt_tray(json::parse(R"({"id":"247abc"})")));
        CHECK(bad_info.nozzle_id == -1);

        AMSTopologyModel model = build_ams_topology(&machine);
        REQUIRE(model.tools.size() == 2);
        REQUIRE(model.externals.size() == 3);
        CHECK(model.external_by_slot(255)->tool == 0);
        CHECK(model.external_by_slot(254)->tool == 1);
        const AMSTopologyExternal* extra = model.external_by_slot(253);
        REQUIRE(extra != nullptr);
        CHECK(extra->tool == -1);
        CHECK(extra->present);
    }
}


// A lane-split box (feeds T1 and T3) must carry each lane's own tool into the device UI so the
// compact focus map can tag each lane with its reach and wire the box to both tools.
TEST_CASE("A shared OPCP box carries per-lane tool reach into the AMS model", "[AMSItem][OPCP]")
{
    MachineObject machine(nullptr, nullptr, "test", "shared-box-device", "127.0.0.1");
    machine.printer_agent_id = "orca";
    DevFilaSystemParser::ParseTopology(json::parse(R"({"material_units":[
        {"ams_id":2,"model":"Box Turtle","lane_count":4,"feeds":["T1","T3"],
         "lane_feeds":["T1","T1","T3","T3"],"dryer":false,"rfid":false}]})"),
                                       machine.GetFilaSystem().get());
    const json print_json = json::parse(R"({
        "ams": { "ams": [ { "id": "2", "tray": [
            { "id": "0", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "F2C12EFF" },
            { "id": "1", "tray_type": "PETG", "tray_info_idx": "OFYPdQJh", "tray_color": "2850E0FF" },
            { "id": "2", "tray_type": "", "tray_info_idx": "", "tray_color": "00000000" },
            { "id": "3", "tray_type": "ABS", "tray_info_idx": "OFY9muEs", "tray_color": "E0E0E0FF" }
        ] } ] }
    })");
    DevFilaSystemParser::ParseOpcp(print_json, &machine, machine.GetFilaSystem().get(), false);
    auto* unit = machine.GetFilaSystem()->GetAmsById("2");
    REQUIRE(unit != nullptr);

    AMSinfo info;
    REQUIRE(info.parse_ams_info(&machine, unit));
    REQUIRE(info.lane_count == 4);
    REQUIRE(info.lane_tools.size() == 4);
    CHECK(info.lane_tools[0] == std::vector<int>{1});
    CHECK(info.lane_tools[1] == std::vector<int>{1});
    CHECK(info.lane_tools[2] == std::vector<int>{3});
    CHECK(info.lane_tools[3] == std::vector<int>{3});
    CHECK(info.feeds == std::vector<int>{1, 3});
    CHECK(info.is_shared());
    REQUIRE(info.cans.size() == 4);
    CHECK(info.cans[0].tool_ids == std::vector<int>{1});
    CHECK(info.cans[2].tool_ids == std::vector<int>{3});
}

TEST_CASE("The topology overview lists shared, absent and external sources for an OPCP printer", "[AMSItem][OPCP]")
{
    MachineObject machine(nullptr, nullptr, "test", "topology-dialog-device", "127.0.0.1");
    machine.printer_agent_id = "orca";
    json topology = json::parse(R"({
        "tools":[{"id":"T0"},{"id":"T1"},{"id":"T2"},{"id":"T3"}],
        "material_units":[
            {"ams_id":0,"model":"Dryer Box 4","lane_count":4,"feeds":["T0"],"dryer":true,"dry_temp_min":45,"dry_temp_max":65,"rfid":true},
            {"ams_id":1,"model":"Box 9","lane_count":9,"feeds":["T2"],"dryer":false,"rfid":false},
            {"ams_id":2,"model":"Box Turtle","lane_count":4,"feeds":["T1","T3"],"lane_feeds":["T1","T1","T3","T3"],"dryer":false,"rfid":false}
        ]})");
    DevFilaSystemParser::ParseTopology(topology, machine.GetFilaSystem().get());

    // Four reported tools, current tool 0; unit 1 is absent from status, units 0 and 2 present.
    json extruder = {{"state", 4}, {"info", json::array()}};
    for (int tool = 0; tool < 4; ++tool)
        extruder["info"].push_back({{"id", tool}, {"temp", 25}, {"info", 8},
                                    {"snow", (255 - tool) << 8}, {"star", (255 - tool) << 8}, {"spre", (255 - tool) << 8}, {"hnow", tool}});
    REQUIRE(ExtderSystemParser::ParseOpcp(extruder, machine.GetExtderSystem()));
    json print = json::parse(R"({
        "ams": { "ams": [
            { "id": "0", "tray": [ { "id": "0", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "000000FF" } ] },
            { "id": "2", "tray": [
                { "id": "0", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "F2C12EFF" },
                { "id": "1", "tray_type": "PETG", "tray_info_idx": "OFYPdQJh", "tray_color": "2850E0FF" },
                { "id": "2" },
                { "id": "3", "tray_type": "ABS", "tray_info_idx": "OFY9muEs", "tray_color": "E0E0E0FF" }
            ] }
        ] },
        "vir_slot": [
            { "id": "255", "tray_type": "PETG", "tray_info_idx": "OFYPdQJh", "tray_color": "2850E0FF" },
            { "id": "254" },
            { "id": "253" },
            { "id": "252" }
        ]
    })");
    DevFilaSystemParser::ParseOpcp(print, &machine, machine.GetFilaSystem().get(), false);
    for (const auto& entry : print["vir_slot"]) {
        const int tray_id = std::atoi(entry["id"].get<std::string>().c_str());
        auto vslot = machine.parse_vt_tray(entry);
        grow_virtual_tray_slots(machine.vt_slot, static_cast<std::size_t>(tray_id));
        machine.vt_slot[VIRTUAL_TRAY_MAIN_ID - tray_id] = vslot;
    }

    AMSTopologyModel model = build_ams_topology(&machine);
    REQUIRE(model.tools.size() == 4);
    CHECK(model.tools[0].current);
    CHECK(model.tools[0].id == 0);
    CHECK(model.tools[3].id == 3);

    REQUIRE(model.units.size() == 3);
    const AMSTopologyUnit* dry_box = model.unit(0);
    const AMSTopologyUnit* box9    = model.unit(1);
    const AMSTopologyUnit* turtle  = model.unit(2);
    REQUIRE(dry_box != nullptr);
    REQUIRE(box9 != nullptr);
    REQUIRE(turtle != nullptr);
    CHECK(dry_box->present);
    CHECK(dry_box->lane_count == 4);
    CHECK(dry_box->name == "Dryer Box 4");
    CHECK(dry_box->dryer);
    CHECK(dry_box->rfid);
    CHECK_FALSE(box9->present);
    CHECK(box9->has_topology);
    CHECK(box9->lane_count == 9);
    CHECK(turtle->present);
    REQUIRE(turtle->lanes.size() == 4);
    CHECK(turtle->lanes[0].tools == std::vector<int>{1});
    CHECK(turtle->lanes[2].tools == std::vector<int>{3});
    CHECK(turtle->lanes[0].label == "B1");
    CHECK(turtle->lanes[2].label == "B3");
    CHECK(box9->label == "#1");
    // A lane not listed in status is still drawn as an unconfigured lane from lane_count.
    CHECK_FALSE(box9->lanes.empty());
    CHECK_FALSE(box9->lanes[0].configured);

    // One external holder per reported tool, with its own tool id and address.
    REQUIRE(model.externals.size() == 4);
    const AMSTopologyExternal* ext0 = model.external(0);
    const AMSTopologyExternal* ext1 = model.external(1);
    REQUIRE(ext0 != nullptr);
    REQUIRE(ext1 != nullptr);
    CHECK(ext0->ams_id == 255);
    CHECK(ext0->present);
    CHECK(ext0->can.material_name == "PETG");
    CHECK(ext1->ams_id == 254);
    CHECK(ext1->present);
}


TEST_CASE("The topology overview falls back to the shared dialect for other printers", "[AMSItem]")
{
    MachineObject machine(nullptr, nullptr, "test", "bambu-topology-device", "127.0.0.1");
    machine.printer_agent_id = "bbl";
    const json print_json = json::parse(R"({
        "ams": {
            "ams_exist_bits": "1", "tray_exist_bits": "f", "tray_is_bbl_bits": "f",
            "tray_read_done_bits": "f", "tray_reading_bits": "0", "tray_now": "255",
            "tray_pre": "255", "tray_tar": "255",
            "ams": [ { "id": "0", "info": "0001", "humidity": "3", "temp": "24", "tray": [
                { "id": "0", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "FFFFFFFF", "tag_uid": "0000000000000000" },
                { "id": "1" }, { "id": "2" }, { "id": "3" } ] } ]
        }
    })");
    machine.GetExtderSystem();
    DevFilaSystemParser::ParseV1_0(print_json, &machine, machine.GetFilaSystem().get(), false);
    { DevAmsTray tray = machine.parse_vt_tray(json::parse(R"({"id":"255","tray_type":"PLA","tray_info_idx":"OFDSrzZ8","tray_color":"FF0000FF"})")); machine.vt_slot[0] = tray; }

    AMSTopologyModel model = build_ams_topology(&machine);
    REQUIRE(model.tools.size() == 1);
    CHECK(model.tools[0].id == 0);
    REQUIRE(model.units.size() == 1);
    const AMSTopologyUnit* unit = model.unit(0);
    REQUIRE(unit != nullptr);
    CHECK(unit->present);
    CHECK_FALSE(unit->has_topology);
    CHECK(unit->lane_count == 4);
    REQUIRE(unit->lanes.size() == 4);
    CHECK(unit->lanes[0].tools == std::vector<int>{0});
    const AMSTopologyExternal* ext = model.external(0);
    REQUIRE(ext != nullptr);
    CHECK(ext->ams_id == 255);
    CHECK(ext->present);
    CHECK(ext->can.material_name == "PLA");
}


TEST_CASE("An OPCP unit without topology is bound to no tool", "[AMSItem][OPCP]")
{
    MachineObject machine(nullptr, nullptr, "test", "unbound-opcp-device", "127.0.0.1");
    machine.printer_agent_id = "orca";
    const json print_json = json::parse(R"({
        "ams": { "ams": [ { "id": "2", "tray": [
            { "id": "0", "tray_type": "PLA", "tray_info_idx": "OFDSrzZ8", "tray_color": "F2C12EFF" } ] } ] }
    })");
    machine.GetExtderSystem();
    DevFilaSystemParser::ParseOpcp(print_json, &machine, machine.GetFilaSystem().get(), false);
    DevAms* ams = machine.GetFilaSystem()->GetAmsById("2");
    REQUIRE(ams != nullptr);
    AMSinfo info;
    REQUIRE(info.parse_ams_info(&machine, ams, false, false));
    REQUIRE_FALSE(info.lane_tools.empty());
    CHECK(info.lane_tools[0].empty());
    REQUIRE_FALSE(info.cans.empty());
    CHECK(info.cans[0].tool_ids.empty());

    const AMSTopologyModel model = build_ams_topology(&machine);
    const AMSTopologyUnit* unit = model.unit(2);
    REQUIRE(unit != nullptr);
    CHECK(unit->present);
    REQUIRE_FALSE(unit->lanes.empty());
    CHECK(unit->lanes[0].tools.empty());
}

TEST_CASE("A sparse OPCP unit without topology keeps its configured lane", "[AMSItem][OPCP]")
{
    MachineObject machine(nullptr, nullptr, "test", "sparse-unbound-opcp-device", "127.0.0.1");
    machine.printer_agent_id = "orca";
    const json print_json = json::parse(R"({
        "ams": { "ams": [ { "id": "2", "tray": [
            { "id": "5", "tray_type": "PETG", "tray_info_idx": "OFYPdQJh", "tray_color": "2850E0FF" } ] } ] }
    })");
    machine.GetExtderSystem();
    DevFilaSystemParser::ParseOpcp(print_json, &machine, machine.GetFilaSystem().get(), false);
    const AMSTopologyModel model = build_ams_topology(&machine);
    const AMSTopologyUnit* unit = model.unit(2);
    REQUIRE(unit != nullptr);
    CHECK(unit->present);
    CHECK_FALSE(unit->has_topology);
    CHECK(unit->lane_count == 6);
    REQUIRE(unit->lanes.size() == 6);
    CHECK(unit->lanes[5].configured);
    CHECK(unit->lanes[5].can.material_name == "PETG");
    CHECK(unit->lanes[0].tools.empty());
    CHECK(unit->lanes[5].tools.empty());
}
