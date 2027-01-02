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

#include <catch2/catch_test_macros.hpp>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "libslic3r/ProjectTask.hpp"
#include <optional>
#include <string>
#include <vector>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <catch2/catch_all.hpp>

#include <wx/colour.h>
#include <wx/timer.h>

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

TEST_CASE("AMS tray placeholder state follows the latest status", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json empty_slot = json::parse(R"({
        "ams": {
            "tray_exist_bits": "0",
            "ams": [ { "id": "0", "info": "00000001", "tray": [
                { "id": "0", "tray_slot_placeholder": "1", "tray_color": "00000000" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(empty_slot, &obj, obj.GetFilaSystem().get(), false);

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    REQUIRE(tray->is_slot_placeholder);

    const json loaded_slot = json::parse(R"({
        "ams": {
            "tray_exist_bits": "1",
            "ams": [ { "id": "0", "info": "00000001", "tray": [
                { "id": "0", "tray_color": "FF0000FF" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(loaded_slot, &obj, obj.GetFilaSystem().get(), false);

    CHECK_FALSE(tray->is_slot_placeholder);
}

TEST_CASE("An AMS unit is shown under the name its status gives it", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json named = json::parse(R"({
        "ams": { "ams": [ { "id": "0", "info": "00000001", "display_name": "Qidi Box 1", "tray": [] } ] }
    })");
    DevFilaSystemParser::ParseV1_0(named, &obj, obj.GetFilaSystem().get(), false);

    DevAms* ams = obj.GetFilaSystem()->GetAmsById("0");
    REQUIRE(ams != nullptr);
    CHECK(ams->GetDisplayName().ToStdString() == "Qidi Box 1");

    // Without a name the unit falls back to its type: an AMS (info type 1) with id 0 is AMS-1
    const json unnamed = json::parse(R"({
        "ams": { "ams": [ { "id": "0", "info": "00000001", "tray": [] } ] }
    })");
    DevFilaSystemParser::ParseV1_0(unnamed, &obj, obj.GetFilaSystem().get(), false);

    CHECK(ams->GetDisplayName().ToStdString() == "AMS-1");
}

TEST_CASE("A filament level counts without an RFID tag only when the agent measured it", "[DevFilaSystem]")
{
    // A Bambu printer, or a plugin agent relaying its status, only knows the level of a spool whose
    // RFID tag carries its weight. Another agent has to declare that it measured the spool.
    const bool has_tag  = GENERATE(false, true);
    const bool measured = GENERATE(false, true);
    CAPTURE(has_tag, measured);
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    obj.printer_agent_id = "some_plugin_agent";

    json status = json::parse(R"({
        "ams": {
            "ams_exist_bits": "1",
            "tray_exist_bits": "1",
            "ams": [ { "id": "0", "info": "0001", "tray": [
                { "id": "0", "tray_color": "FA7C0CFF", "remain": 74 }
            ] } ]
        }
    })");
    json& slot = status["ams"]["ams"][0]["tray"][0];
    slot["tag_uid"] = has_tag ? "5A2C1E8F00000000" : "0000000000000000";
    if (measured)
        slot["remain_measured"] = true;
    DevFilaSystemParser::ParseV1_0(status, &obj, obj.GetFilaSystem().get(), false);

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
    DevFilaSystemParser::ParseV1_0(status, &obj, obj.GetFilaSystem().get(), false);
    CHECK(tray->is_remain_known() == has_tag);
}

TEST_CASE("A unit sent as an AMS keeps each slot's reported level", "[DevFilaSystem]")
{
    // The Creality agent sends its CFS as info "0001" so the device page draws it as an AMS,
    // whose view shows the level; the short form has to decode to the same model.
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json cfs = json::parse(R"({
        "ams": {
            "ams_exist_bits": "1",
            "tray_exist_bits": "3",
            "calibrate_remain_flag": true,
            "ams": [ { "id": "0", "info": "0001", "humidity": "-1", "tray": [
                { "id": "0", "tag_uid": "0000000000000000", "tray_type": "PLA", "tray_color": "FA7C0CFF", "remain": 74, "remain_measured": true },
                { "id": "1", "tag_uid": "0000000000000000", "tray_type": "PLA", "tray_color": "000000FF" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(cfs, &obj, obj.GetFilaSystem().get(), false);

    DevAms* ams = obj.GetFilaSystem()->GetAmsById("0");
    REQUIRE(ams != nullptr);
    CHECK(ams->GetAmsType() == DevAms::AMS);
    CHECK(obj.GetFilaSystem()->IsDetectRemainEnabled());

    DevAmsTray* reported = obj.GetFilaSystem()->GetAmsTray("0", "0");
    DevAmsTray* missing  = obj.GetFilaSystem()->GetAmsTray("0", "1");
    REQUIRE(reported != nullptr);
    REQUIRE(missing != nullptr);
    CHECK(reported->remain == 74);
    CHECK(reported->is_remain_known());
    CHECK(missing->remain == -1);
    CHECK_FALSE(missing->is_remain_known());

    // With no humidity reading the unit must not draw a badge; the widget skips anything outside 1..5
    GUI::AMSinfo info;
    info.ams_type     = GUI::AMSModel::GENERIC_AMS;
    info.ams_humidity = ams->GetHumidityLevel();
    CHECK(info.get_humidity_display_idx() == -1);
    info.ams_humidity = 3;
    CHECK(info.get_humidity_display_idx() == 3);
}

TEST_CASE("Toolchanger units past the 32nd report whether they exist and hold filament", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // One unit per lane, as the printer agents send a toolchanger. The exist bitmasks are
    // 32-bit on some platforms, so they only cover the first units; unit 35 is loaded and
    // unit 36 is empty.
    constexpr int unit_count = 40;
    json units = json::array();
    for (int id = 0; id < unit_count; ++id) {
        json tray = {{"id", "0"}, {"tray_color", "00000000"}, {"tray_slot_placeholder", "1"}};
        if (id == 0 || id == 35)
            tray = {{"id", "0"}, {"tray_color", "FF0000FF"}};
        units.push_back({{"id", std::to_string(id)}, {"info", "000F"}, {"tray", json::array({tray})}});
    }
    const json print_push = {{"ams", {{"ams", units}, {"ams_exist_bits", "7FFFFFFF"}, {"tray_exist_bits", "1"}}}};
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.size() == unit_count);
    CHECK(ams_list.at("35")->IsExist());
    CHECK(ams_list.at("39")->IsExist());

    DevAmsTray* loaded = obj.GetFilaSystem()->GetAmsTray("35", "0");
    DevAmsTray* empty  = obj.GetFilaSystem()->GetAmsTray("36", "0");
    REQUIRE(loaded != nullptr);
    REQUIRE(empty != nullptr);
    CHECK(loaded->is_exists);
    CHECK_FALSE(empty->is_exists);
}

TEST_CASE("Switch-bound AMS trays map to the left extruder", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // aux bit 29 = Filament Track Switch installed (DevFilaSwitch.cpp:69-77)
    obj.GetFilaSwitch()->ParseFilaSwitchInfo(json::parse(R"({"aux":"20000000"})"));
    REQUIRE(obj.GetFilaSwitch()->IsInstalled());

    // info bits: 0-3 type(1=AMS), 8-11 extruder(0xE=switch-bound), 24-27 bind_switch_in(0)
    // tray_exist_bits bit 0 marks AMS 0 / tray 0 present so the mapping result survives the
    // is_exists check in is_valid_mapping_result (DevFilaSystem.cpp:769).
    // tray_info_idx/tray_type are intentionally omitted: the tray parse resolves the display
    // filament type via MachineObject::setting_id_to_type(), which reads the GUI preset bundle
    // (wxGetApp().preset_bundle) — unavailable in this headless unit test. The tray filament
    // type (only needed for the type-match below) is set directly after the parse instead.
    json print_push = json::parse(R"({
        "ams": {
            "tray_exist_bits": "1",
            "ams": [ {
                "id": "0",
                "info": "00000E01",
                "tray": [ { "id": "0", "tray_color": "FF0000FF" } ]
            } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().count(MAIN_EXTRUDER_ID) == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().count(DEPUTY_EXTRUDER_ID) == 1);

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    tray->m_fila_type = "PLA";

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "FF0000FF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);       // MappingOption: LEFT_AMS,RIGHT_AMS,LEFT_EXT,RIGHT_EXT (DevMapping.h:13-19)
    map_opt[MappingOption::USE_LEFT_AMS] = true;

    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);

    // A switch-bound AMS feeds BOTH extruders, so a left-only mapping request
    // must still land the filament on the AMS tray.
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == 0);
    CHECK(result[0].ams_id == "0");
}

TEST_CASE("Without a switch the binding set equals the single bound extruder", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    REQUIRE_FALSE(obj.GetFilaSwitch()->IsInstalled());

    // AMS 0: info extruder nibble = MAIN (right). AMS 1: nibble = DEPUTY (left).
    // AMS 2: no "info" key at all (old X1/P1 firmware) -> must default to MAIN.
    // tray_exist_bits: bit ams_id*4+tray_id -> 0x111 marks tray 0 of each AMS.
    json print_push = json::parse(R"({
        "ams": {
            "tray_exist_bits": "111",
            "ams": [
                { "id": "0", "info": "00000001", "tray": [ { "id": "0", "tray_color": "FF0000FF" } ] },
                { "id": "1", "info": "00000101", "tray": [ { "id": "0", "tray_color": "00FF00FF" } ] },
                { "id": "2",                     "tray": [ { "id": "0", "tray_color": "0000FFFF" } ] }
            ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    // The invariant that keeps the binding-set mapping filter behavior-preserving for
    // ordinary printers: GetBindedExtruderSet() == { GetExtruderId() }, info key or not.
    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.count("1") == 1);
    REQUIRE(ams_list.count("2") == 1);
    for (const char* id : {"0", "1", "2"}) {
        const auto& ams = ams_list.at(id);
        INFO("ams " << id);
        REQUIRE(ams->GetBindedExtruderSet().size() == 1);
        REQUIRE(ams->GetBindedExtruderSet().count(ams->GetExtruderId()) == 1);
    }
    REQUIRE(ams_list.at("0")->GetExtruderId() == MAIN_EXTRUDER_ID);
    REQUIRE(ams_list.at("1")->GetExtruderId() == DEPUTY_EXTRUDER_ID);
    REQUIRE(ams_list.at("2")->GetExtruderId() == MAIN_EXTRUDER_ID);

    for (const char* id : {"0", "1", "2"}) {
        DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray(id, "0");
        REQUIRE(tray != nullptr);
        tray->m_fila_type = "PLA";
    }

    // A left-only request must exclude the MAIN-bound AMSes: the red filament exactly
    // matches AMS 0's red tray, so landing anywhere but AMS 1 (or unmapped) means the
    // exclusion is broken.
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
    CHECK(result[0].ams_id != "2");

    // The mirrored right-only request maps to the exact-match MAIN-bound AMS.
    result.clear();
    map_opt[MappingOption::USE_LEFT_AMS]  = false;
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].ams_id == "0");
}

TEST_CASE("Switch-bound AMS with an invalid track is excluded from mapping", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    obj.GetFilaSwitch()->ParseFilaSwitchInfo(json::parse(R"({"aux":"20000000"})"));
    REQUIRE(obj.GetFilaSwitch()->IsInstalled());

    // info bits 24-27 = 0xF: switch-bound (0xE) but the input track is not yet valid -
    // the transient while the device is still homing the switch. The AMS must survive
    // (display keeps working) with an EMPTY binding set that excludes it from mapping.
    json print_push = json::parse(R"({
        "ams": {
            "tray_exist_bits": "1",
            "ams": [ { "id": "0", "info": "0F000E01", "tray": [ { "id": "0", "tray_color": "FF0000FF" } ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().empty());
    REQUIRE_FALSE(ams_list.at("0")->GetSwitcherPos().has_value());
    REQUIRE_FALSE(obj.GetFilaSwitch()->IsReady());

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    tray->m_fila_type = "PLA";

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

    // Without the switch, the same 0xE AMS is dropped from the list entirely.
    MachineObject obj_no_switch(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    REQUIRE_FALSE(obj_no_switch.GetFilaSwitch()->IsInstalled());
    DevFilaSystemParser::ParseV1_0(print_push, &obj_no_switch, obj_no_switch.GetFilaSystem().get(), false);
    REQUIRE(obj_no_switch.GetFilaSystem()->GetAmsList().count("0") == 0);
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

TEST_CASE("The rack type reported in info2 decides a direct-connected rack", "[DevNozzleRack]")
{
    // On a direct-connected rack each AMS slot feeds its own hotend, so the send dialog hides the
    // hotend picker and asks the printer for no nozzle mapping.
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    auto rack = obj.GetNozzleSystem()->GetNozzleRack();
    CHECK_FALSE(rack->IsDirectConnectedRack()); // nothing reported yet

    rack->ParseRackInfo({{"info2", 3}}); // type A (bits 1-4 = 1), calibration bit set
    CHECK(rack->IsDirectConnectedRack());
    rack->ParseRackInfo({{"stat", 0}}); // a report without info2 keeps the last type
    CHECK(rack->IsDirectConnectedRack());

    rack->ParseRackInfo({{"info2", 1}}); // type AB, the H2C-style rack
    CHECK_FALSE(rack->IsDirectConnectedRack());

    rack->ParseRackInfo({{"info2", 3}});
    rack->Reset();
    CHECK_FALSE(rack->IsDirectConnectedRack());
}

TEST_CASE("A direct-connected rack on the only extruder holds every filament", "[DevNozzleRack]")
{
    // The send dialog's rack checks then look for the rack's nozzles on Orca's logical extruder 0.
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    CHECK_FALSE(obj.GetNozzleSystem()->IsRackOnSoleExtruder()); // no rack reported yet

    obj.GetNozzleSystem()->GetNozzleRack()->ParseRackInfo({{"info2", 3}});
    CHECK(obj.GetNozzleSystem()->IsRackOnSoleExtruder());

    obj.GetNozzleSystem()->GetNozzleRack()->ParseRackInfo({{"info2", 1}}); // H2C-style rack
    CHECK_FALSE(obj.GetNozzleSystem()->IsRackOnSoleExtruder());
}

// Device reports from a printer with a direct-connected rack on one extruder (a P3C), cut down to the
// keys the parsers read. "info2" 997 carries rack type 2 in bits 1-4; "hc" 31 marks the holders of
// positions 0-4 connected; "exist" has one bit per hotend id.
static const char* const k_rack_docked_report = R"({"device":{
    "holder":{"info2":997,"pos":2,"stat":0},
    "nozzle":{"exist":2031616,"hc":31,"src_id":255,"tar_id":255,"state":2097152,"info":[
        {"addr_id":0,"color_m":"FFFFFFFF","diameter":0.4,"fila_id":"GFL99","id":16,"snow":8448,"stat":160,"type":"HS01","wear":0.0},
        {"addr_id":1,"color_m":"000000FF","diameter":0.4,"fila_id":"GFL99","id":17,"snow":8449,"stat":160,"type":"HS01","wear":0.0},
        {"addr_id":2,"color_m":"4D3324FF","diameter":0.4,"fila_id":"GFL99","id":18,"snow":8450,"stat":160,"type":"HS01","wear":0.0},
        {"addr_id":3,"color_m":"56B7E6FF","diameter":0.4,"fila_id":"GFL99","id":19,"snow":8451,"stat":160,"type":"HS01","wear":0.0},
        {"addr_id":4,"color_m":"000000FF","diameter":0.4,"fila_id":"GFG99","id":20,"snow":8452,"stat":160,"type":"HS01","wear":0.0}]},
    "extruder":{"state":1,"info":[{"hnow":0,"id":0,"info":1547,"snow":8449,"spre":8449,"star":8449,"stat":393984,"temp":85}]}}})";

// The same printer's AMS-3P, seven slots.
static const char* const k_rack_ams_report = R"({"ams":{"ams_exist_bits":"4000","tray_exist_bits":"fe000000000","ams":[
    {"id":"33","info":"140001007","tray":[{"id":"0"},{"id":"1"},{"id":"2"},{"id":"3"},{"id":"4"},{"id":"5"},{"id":"6"}]}]}})";

// The keys the same printer changed after a cancelled print: the hotend of position 0 stays on the
// toolhead, so it is listed as toolhead nozzle 0 (exist bit 0 instead of 16) and names the rack position
// it came from (src_id/tar_id 16); its holder stays connected ("hc" unchanged).
static json rack_cancelled_report()
{
    json report = json::parse(k_rack_docked_report);
    json& nozzle = report["device"]["nozzle"];
    nozzle["exist"]         = (1 << 0) | (1 << 17) | (1 << 18) | (1 << 19) | (1 << 20);
    nozzle["src_id"]        = 16;
    nozzle["tar_id"]        = 16;
    nozzle["info"][0]["id"] = 0;
    return report;
}

static void parse_device_report(MachineObject& obj, const json& report)
{
    const json& device = report["device"];
    DevNozzleSystemParser::ParseV2_0(device, obj.GetNozzleSystem());
    ExtderSystemParser::ParseV2_0(device["extruder"], obj.GetExtderSystem());
}

TEST_CASE("A docked direct-connected rack on one extruder reports every hotend present", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    parse_device_report(obj, json::parse(k_rack_docked_report));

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
    parse_device_report(obj, rack_cancelled_report());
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
    // Position 0's hotend is on the toolhead, position 3 holds a 0.2 mm hotend, position 4's is pulled out
    // (still listed, exist bit clear), and position 5 was never fitted.
    json  report = rack_cancelled_report();
    json& nozzle = report["device"]["nozzle"];
    nozzle["info"][3]["diameter"] = 0.2;
    nozzle["exist"]               = nozzle["exist"].get<int>() & ~(1 << 20);

    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    parse_device_report(obj, report);
    const DevNozzleSystem* nozzle_sys = obj.GetNozzleSystem();

    CHECK(nozzle_sys->IsMatchingHotendAt(0, NozzleFlowType::S_FLOW, 0.4f));
    CHECK(nozzle_sys->IsMatchingHotendAt(1, NozzleFlowType::S_FLOW, 0.4f));
    CHECK_FALSE(nozzle_sys->IsMatchingHotendAt(3, NozzleFlowType::S_FLOW, 0.4f));
    CHECK(nozzle_sys->IsMatchingHotendAt(3, NozzleFlowType::S_FLOW, 0.2f));
    CHECK_FALSE(nozzle_sys->IsMatchingHotendAt(4, NozzleFlowType::S_FLOW, 0.4f));
    CHECK_FALSE(nozzle_sys->IsMatchingHotendAt(5, NozzleFlowType::S_FLOW, 0.4f));
}

TEST_CASE("A rack AMS slot feeds the rack position with its number", "[DevNozzleRack]")
{
    // The P3C's AMS-3P reports extruder 0 in "info" (bits 8-11), not the H3C's 0xE.
    const std::string info = GENERATE("140001007", "140001e07");
    CAPTURE(info);

    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    parse_device_report(obj, rack_cancelled_report()); // position 0's hotend is on the toolhead, 5 and 6 are empty
    json status = json::parse(k_rack_ams_report);
    status["ams"]["ams"][0]["info"] = info;
    DevFilaSystemParser::ParseV1_0(status, &obj, obj.GetFilaSystem().get(), false);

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
    json report = json::parse(k_rack_docked_report);
    json& extruder = report["device"]["extruder"];
    extruder["state"] = 2; // bits 0-3: two extruders
    json second = extruder["info"][0];
    second["id"] = 1;
    extruder["info"].push_back(second);
    parse_device_report(obj, report);

    REQUIRE(obj.GetExtderSystem()->GetTotalExtderCount() == 2);
    CHECK(obj.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());
    CHECK_FALSE(obj.GetNozzleSystem()->IsRackOnSoleExtruder());
    CHECK(obj.GetNozzleSystem()->GetRackLogicExtruderId() == LOGIC_R_EXTRUDER_ID);
    CHECK(obj.GetFilaSystem()->GetExtruderIdByAmsId("254") == DEPUTY_EXTRUDER_ID);
}

TEST_CASE("External spools on a single-extruder rack share its extruder", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    parse_device_report(obj, json::parse(k_rack_docked_report));
    REQUIRE(obj.GetNozzleSystem()->IsRackOnSoleExtruder());
    obj.vt_slot.emplace_back("254");
    obj.vt_slot.emplace_back("248");
    CHECK(obj.GetFilaSystem()->GetExtruderIdByAmsId("254") == MAIN_EXTRUDER_ID);
    CHECK(obj.GetFilaSystem()->GetExtruderIdByAmsId("248") == MAIN_EXTRUDER_ID);

    MachineObject single(nullptr, nullptr, "test", "single", "127.0.0.1");
    CHECK(single.GetFilaSystem()->GetExtruderIdByAmsId("254") == MAIN_EXTRUDER_ID);
}

TEST_CASE("Auto calibration uses the AMS HT tray address and falls back for an unknown unit", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    const auto report = json::parse(R"({"ams":{"ams_exist_bits":"10","tray_exist_bits":"10000","ams":[
        {"id":"128","info":"4","tray":[{"id":"0"}]}]}})");
    DevFilaSystemParser::ParseV1_0(report, &obj, obj.GetFilaSystem().get(), false);
    auto system = obj.GetFilaSystem();
    CHECK(system->GetCalibrationTrayId(128, 0) == 128);
    CHECK(system->GetCalibrationTrayId(2, 3) == 11);
    CHECK(system->GetCalibrationTrayId(254, 0) == 254);
}

TEST_CASE("Adjacent rack AMS units keep distinct tray addresses above bit 31", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    const auto report = json::parse(R"({"ams":{"ams_exist_bits":"6000","tray_exist_bits":"83000000000","ams":[
        {"id":"32","info":"240002006","tray":[{"id":"4"},{"id":"8"}]},
        {"id":"33","info":"140001007","tray":[{"id":"0"},{"id":"6"}]}]}})");
    auto system = obj.GetFilaSystem();
    DevFilaSystemParser::ParseV1_0(report, &obj, system.get(), false);
    const auto* first = system->GetAmsById("32");
    const auto* second = system->GetAmsById("33");
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(first->GetSidebarTrayId(4) == 32);
    CHECK(first->GetTrayId(8) == 36);
    CHECK(second->GetSidebarTrayId(0) == 37);
    CHECK(system->GetCalibrationTrayId(32, 4) == 32);
    CHECK(system->GetCalibrationTrayId(33, 0) == 37);
    CHECK(second->GetTrayId(6) == 43);
    REQUIRE(first->GetTray("4") != nullptr);
    REQUIRE(first->GetTray("8") != nullptr);
    REQUIRE(second->GetTray("0") != nullptr);
    REQUIRE(second->GetTray("6") != nullptr);
    CHECK_FALSE(first->GetTray("4")->is_exists);
    CHECK(first->GetTray("8")->is_exists);
    CHECK(second->GetTray("0")->is_exists);
    CHECK(second->GetTray("6")->is_exists);
}

TEST_CASE("The slots of a rack AMS have tray ids of their own", "[DevFilaSystem]")
{
    // The send dialog labels a rack AMS tray by its slot: it looks the tray id up in the tray index map.
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    DevFilaSystemParser::ParseV1_0(json::parse(k_rack_ams_report), &obj, obj.GetFilaSystem().get(), false);

    const DevAms* ams = obj.GetFilaSystem()->GetAmsById("33");
    REQUIRE(ams != nullptr);
    CHECK(ams->IsRackAms());

    REQUIRE(ams->GetSlotCount() == 7);
    const auto tray_map = obj.GetFilaSystem()->GetTrayIndexMap();
    for (int slot = 0; slot < ams->GetSlotCount(); ++slot) {
        CAPTURE(slot);
        const auto tray = tray_map.find(ams->GetTrayId(slot));
        REQUIRE(tray != tray_map.end());
        CHECK(tray->second == DevAmsSlotId{33, slot});
    }
}

TEST_CASE("A toolchanger's tools all resolve in filament mapping", "[DevMapping]")
{
    // Guards both the TOOLCHANGER tray-index arm in DevMapping.cpp and its 0-based is_exists bits.
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // info 000F = DevAms::TOOLCHANGER; tray_exist_bits bit n = unit n / slot 0, as build_ams_payload writes.
    json print_push = json::parse(R"({
        "ams": {
            "tray_exist_bits": "F",
            "ams": [
                { "id": "0", "info": "000F", "tray": [ { "id": "0", "tray_color": "FF0000FF" } ] },
                { "id": "1", "info": "000F", "tray": [ { "id": "0", "tray_color": "00FF00FF" } ] },
                { "id": "2", "info": "000F", "tray": [ { "id": "0", "tray_color": "0000FFFF" } ] },
                { "id": "3", "info": "000F", "tray": [ { "id": "0", "tray_color": "FFFF00FF" } ] }
            ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    std::vector<std::string> colors = {"FF0000FF", "00FF00FF", "0000FFFF", "FFFF00FF"};
    std::vector<FilamentInfo> filaments;
    for (int i = 0; i < 4; ++i) {
        REQUIRE(ams_list.count(std::to_string(i)) == 1);
        // TOOLCHANGER units have no extruder nibble and default to MAIN_EXTRUDER_ID.
        REQUIRE(ams_list.at(std::to_string(i))->GetExtruderId() == MAIN_EXTRUDER_ID);

        // Type resolution needs the GUI preset bundle, so it is set directly.
        DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray(std::to_string(i), "0");
        REQUIRE(tray != nullptr);
        tray->m_fila_type = "PLA";

        FilamentInfo fila;
        fila.id    = i;
        fila.type  = "PLA";
        fila.color = colors[i];
        filaments.push_back(fila);
    }

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, filaments, result, map_opt, {}, false);

    REQUIRE(result.size() == 4);
    for (int i = 0; i < 4; ++i) {
        INFO("filament " << i);
        REQUIRE(result[i].tray_id >= 0);
        CHECK(result[i].tray_id == i);
    }
    CHECK(DevMappingUtil::is_valid_mapping_result(&obj, result, true));
}

TEST_CASE("Both AMS unit shapes MoonrakerPrinterAgent::build_ams_payload emits parse into the right unit/tray layout", "[DevMapping]")
{
    SECTION("Toolchanger shape: 4 lanes become 4 one-slot units")
    {
        // build_ams_payload's Toolchanger shape; info 000F == DevAms::TOOLCHANGER.
        json print_push = json::parse(R"({
            "ams": {
                "tray_exist_bits": "F",
                "ams": [
                    { "id": "0", "info": "000F", "tray": [ { "id": "0", "tray_color": "FF0000FF" } ] },
                    { "id": "1", "info": "000F", "tray": [ { "id": "0", "tray_color": "00FF00FF" } ] },
                    { "id": "2", "info": "000F", "tray": [ { "id": "0", "tray_color": "0000FFFF" } ] },
                    { "id": "3", "info": "000F", "tray": [ { "id": "0", "tray_color": "FFFF00FF" } ] }
                ]
            }
        })");

        MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
        DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

        const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
        REQUIRE(ams_list.size() == 4);
        for (int i = 0; i < 4; ++i) {
            INFO("unit " << i);
            REQUIRE(ams_list.count(std::to_string(i)) == 1);
            CHECK(ams_list.at(std::to_string(i))->GetTrays().size() == 1);
        }

        // Global tray index == unit index for TOOLCHANGER (DevFilaSystem.cpp GetTrayIndexMap).
        auto tray_index_map = obj.GetFilaSystem()->GetTrayIndexMap();
        for (int i = 0; i < 4; ++i) {
            INFO("tray index " << i);
            REQUIRE(tray_index_map.count(i) == 1);
            CHECK(tray_index_map.at(i).first == i);   // ams_id
            CHECK(tray_index_map.at(i).second == 0);  // slot_id
            CHECK(ams_list.at(std::to_string(i))->GetTrayId(0) == i);
        }
    }

    SECTION("Box4 shape: 4 slots stay chunked into a single AMS_LITE unit")
    {
        // build_ams_payload's Box4 shape; info 0002 == DevAms::AMS_LITE.
        json print_push = json::parse(R"({
            "ams": {
                "tray_exist_bits": "F",
                "ams": [
                    { "id": "0", "info": "0002", "tray": [
                        { "id": "0", "tray_color": "FF0000FF" },
                        { "id": "1", "tray_color": "00FF00FF" },
                        { "id": "2", "tray_color": "0000FFFF" },
                        { "id": "3", "tray_color": "FFFF00FF" }
                    ] }
                ]
            }
        })");

        MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
        DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

        const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
        REQUIRE(ams_list.size() == 1);
        REQUIRE(ams_list.count("0") == 1);
        CHECK(ams_list.at("0")->GetTrays().size() == 4);

        // Global tray index == ams_id*4 + slot_id for AMS_LITE (DevFilaSystem.cpp GetTrayIndexMap).
        auto tray_index_map = obj.GetFilaSystem()->GetTrayIndexMap();
        for (int i = 0; i < 4; ++i) {
            INFO("tray index " << i);
            REQUIRE(tray_index_map.count(i) == 1);
            CHECK(tray_index_map.at(i).first == 0);   // ams_id
            CHECK(tray_index_map.at(i).second == i);  // slot_id
        }
    }
}
