// why: match the GUI include order to avoid rpcndr.h byte/std::byte
// ambiguity in the Windows COM headers.
#include "catch2/catch_test_macros.hpp"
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
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"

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
