#include "slic3r/Utils/ProductionFilamentReport.hpp"
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <chrono>
#include <string>

using namespace Slic3r;

TEST_CASE("Loaded toolheads require a reported material and opaque color", "[ProductionFilamentReport]")
{
    auto slots = production_filament_report(R"({"result":{"status":{"print_task_config":{
        "filament_exist":[true,true,true,false],"filament_type":["PLA","","PETG","PLA"],
        "filament_sub_type":["NONE","NONE","NONE","NONE"],
        "filament_color_rgba":["F00000FF","00FF00FF",null,"FFFFFFFF"]}}}})");
    REQUIRE(slots);
    REQUIRE(slots->size() == 1);
    CHECK(slots->front().slot == "tool:0");
    CHECK(slots->front().material == "PLA");
    CHECK(slots->front().color == "#F00000");
}

TEST_CASE("An explicitly emptied feeder replaces the old loaded palette", "[ProductionFilamentReport]")
{
    const auto slots = production_filament_report(R"({"result":{"status":{"mmu":{
        "gate_status":[0,-1],"gate_material":["PLA","PLA"],"gate_color":["FF0000","FFFFFF"]}}}})");
    REQUIRE(slots);
    CHECK(slots->empty());
    CHECK_FALSE(production_filament_report("not JSON"));
    CHECK_FALSE(production_filament_report(R"({"error":"offline"})"));
}

TEST_CASE("Filament subtypes retain their material requirements", "[ProductionFilamentReport]")
{
    const auto slots = production_filament_report(R"({"result":{"status":{"print_task_config":{
        "filament_exist":[true,true],"filament_type":["PLA","PETG"],
        "filament_sub_type":["CF","HS"],"filament_color_rgba":["000000FF","FFFFFFFF"]}}}})");
    REQUIRE(slots);
    REQUIRE(slots->size() == 2);
    CHECK(slots->at(0).material == "PLA-CF");
    CHECK(slots->at(1).material == "PETG HIGH SPEED");
}

TEST_CASE("Unknown feeder status cannot become an available filament", "[ProductionFilamentReport]")
{
    auto slots = production_filament_report(R"({"result":{"status":{"mmu":{
        "gate_status":[null,"1",1,2,5],"gate_material":["PLA","PLA","PETG","PLA","PLA"],
        "gate_color":["FF0000","FFFFFF","0000FFFF","00FF00FF","FFFFFF"]}}}})");
    REQUIRE(slots);
    REQUIRE(slots->size() == 2);
    CHECK(slots->at(0).slot == "gate:2");
    CHECK(slots->at(1).slot == "gate:3");
}

TEST_CASE("Undecoded Qidi dictionary entries stay unknown", "[ProductionFilamentReport]")
{
    auto slots = production_filament_report(R"({"result":{"status":{
        "save_variables":{"variables":{"color_slot0":1,"color_slot1":["FFFFFFFF"]}},
        "box_stepper slot0":{"runout_button":0},"box_stepper slot1":{"runout_button":0},
        "multi_color_controller":{"box":{"box0_filament_info_0_filament_type":"PLA",
        "box0_filament_info_1_filament_type":"PETG"}}}}})");
    REQUIRE(slots);
    REQUIRE(slots->size() == 1);
    CHECK(slots->front().slot == "slot:1");
    CHECK(slots->front().material == "PETG");
}

namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;
const auto reported_type = [](const std::string&, const std::string& type) { return type; };
}

TEST_CASE("Bambu status updates without filament inventory do not extend its lifetime", "[ProductionFilamentReport]")
{
    BambuProductionFilamentReport report;
    const auto now = BambuProductionFilamentReport::Clock::now();
    report.update(Json::parse(R"({"print":{"command":"push_status","msg":0,"ams":{
        "ams_exist_bits":"1","tray_exist_bits":"13","ams":[
            {"id":"0","tray":[{"id":"0","tray_type":"PLA","tray_color":"FF0000FF"},
                               {"id":"1","tray_type":"PLA","tray_color":"FF0000FF","tray_slot_placeholder":"1"}]},
            {"id":"1","tray":[{"id":"0","tray_type":"PLA","tray_color":"FFFFFFFF"}]}
        ]}}})"), now, reported_type);
    auto slots = report.fresh(now);
    REQUIRE(slots);
    REQUIRE(slots->size() == 1);
    CHECK(slots->front().slot == "0:0");
    report.update(Json::parse(R"({"print":{"command":"push_status","msg":1,"nozzle_temper":35,"ams":{"cali_stat":0}}})"),
                  now + 29s, reported_type);
    REQUIRE(report.fresh(now + 29s));
    CHECK_FALSE(report.fresh(now + 30s));
}

TEST_CASE("A partial Bambu tray update does not revalidate an old palette", "[ProductionFilamentReport]")
{
    BambuProductionFilamentReport report;
    const auto now = BambuProductionFilamentReport::Clock::now();
    report.update(Json::parse(R"({"print":{"command":"push_status","ams":{
        "ams_exist_bits":"1","tray_exist_bits":"1","ams":[
            {"id":"0","tray":[{"id":"0","tray_type":"PLA","tray_color":"FF0000FF"}]}
        ]}}})"), now, reported_type);
    REQUIRE(report.fresh(now));
    report.update(Json::parse(R"({"print":{"command":"push_status","msg":1,"ams":{"tray_exist_bits":"0"}}})"),
                  now + 1s, reported_type);
    CHECK_FALSE(report.fresh(now + 1s));
}

TEST_CASE("Bambu reports which nozzle an AMS can feed", "[ProductionFilamentReport]")
{
    BambuProductionFilamentReport report;
    const auto now = BambuProductionFilamentReport::Clock::now();
    auto payload = Json::parse(R"({"print":{"command":"push_status","ams":{
        "ams_exist_bits":"1","tray_exist_bits":"1","ams":[
            {"id":"0","info":"11001103","tray":[{"id":"0","tray_type":"PETG","tray_color":"A03CF7FF"}]}
        ]}}})");
    report.update(payload, now, reported_type);
    const auto connected = report.fresh(now);
    REQUIRE(connected);
    REQUIRE(connected->size() == 1);
    CHECK(connected->front().physical_extruder == 1);

    payload["print"]["ams"]["ams"][0]["info"] = "11001E03";
    report.update(payload, now + 1s, reported_type);
    const auto unknown = report.fresh(now + 1s);
    REQUIRE(unknown);
    REQUIRE(unknown->size() == 1);
    CHECK(unknown->front().physical_extruder == -1);
}

TEST_CASE("A Bambu virtual tray requires filament at the extruder from the external spool", "[ProductionFilamentReport]")
{
    BambuProductionFilamentReport report;
    const auto now = BambuProductionFilamentReport::Clock::now();
    auto payload = Json::parse(R"({"print":{"command":"push_status","vt_tray":{
        "tray_type":"PETG","tray_color":"0000FFFF"}}})");
    report.update(payload, now, reported_type);
    CHECK_FALSE(report.fresh(now));

    payload["print"]["ams"]["tray_now"] = "254";
    payload["print"]["hw_switch_state"] = 1;
    report.update(payload, now + 1s, reported_type);
    const auto slots = report.fresh(now + 1s);
    REQUIRE(slots);
    REQUIRE(slots->size() == 1);
    CHECK(slots->front().slot == "external:255");

    report.update(Json::parse(R"({"print":{"command":"push_status","msg":1,"hw_switch_state":0}})"),
                  now + 2s, reported_type);
    REQUIRE(report.fresh(now + 2s));
    CHECK(report.fresh(now + 2s)->empty());
}

TEST_CASE("A Bambu extruder confirms only its current external spool", "[ProductionFilamentReport]")
{
    BambuProductionFilamentReport report;
    const auto now = BambuProductionFilamentReport::Clock::now();
    report.update(Json::parse(R"({"print":{"command":"push_status","vir_slot":[
        {"id":"255","tray_type":"PLA","tray_color":"FF0000FF"},
        {"id":"254","tray_type":"PETG","tray_color":"0000FFFF"}],
        "device":{"extruder":{"info":[{"info":0,"snow":65280},{"info":2,"snow":65024}]}}}})"), now, reported_type);
    const auto slots = report.fresh(now);
    REQUIRE(slots);
    REQUIRE(slots->size() == 1);
    CHECK(slots->front().slot == "external:254");
}
