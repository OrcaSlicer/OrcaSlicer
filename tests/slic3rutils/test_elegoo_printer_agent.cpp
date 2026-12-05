#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "slic3r/Utils/ElegooLink.hpp"
#include "slic3r/Utils/ElegooPrinterAgent.hpp"

using namespace Slic3r;

namespace {

std::string tray_json(int id, const char* type, const char* color, int status)
{
    return std::string("{\"tray_id\":") + std::to_string(id) + ",\"brand\":\"Elegoo\",\"filament_type\":\"" + type +
           "\",\"filament_name\":\"" + type + "+\",\"filament_color\":\"" + color +
           "\",\"min_nozzle_temp\":190,\"max_nozzle_temp\":230,\"status\":" + std::to_string(status) + "}";
}

std::string canvas_json(int id, int connected, const std::vector<std::string>& trays)
{
    std::string list;
    for (size_t i = 0; i < trays.size(); ++i)
        list += (i ? "," : "") + trays[i];
    return "{\"canvas_id\":" + std::to_string(id) + ",\"connected\":" + std::to_string(connected) + ",\"tray_list\":[" + list + "]}";
}

std::string response(int ack, const std::vector<std::string>& canvases)
{
    std::string list;
    for (size_t i = 0; i < canvases.size(); ++i)
        list += (i ? "," : "") + canvases[i];
    return "{\"Id\":\"\",\"Data\":{\"Cmd\":324,\"Data\":{\"Ack\":" + std::to_string(ack) +
           ",\"active_canvas_id\":0,\"canvas_list\":[" + list + "]},\"RequestID\":\"x\"},\"Topic\":\"\"}";
}

} // namespace

TEST_CASE("A CANVAS unit with four loaded trays is parsed into four trays", "[ElegooPrinterAgent]")
{
    const std::string body = response(0, {canvas_json(0, 1,
                                                      {tray_json(0, "PLA", "#FF0000", 2), tray_json(1, "PETG", "#00FF00", 2),
                                                       tray_json(2, "ABS", "#0000FF", 1), tray_json(3, "TPU", "#FFFFFF", 2)})});
    std::vector<ElegooCanvasTray> trays;
    int                           canvas_count = -1;
    std::string                   error;
    REQUIRE(ElegooPrinterAgent::parse_canvas_status(body, trays, canvas_count, error));
    REQUIRE(canvas_count == 1);
    REQUIRE(trays.size() == 4);
    CHECK(trays[0].filament_type == "PLA");
    CHECK(trays[0].color_hex == "#FF0000");
    CHECK(trays[0].min_nozzle_temp == 190);
    CHECK(trays[0].max_nozzle_temp == 230);
    CHECK(trays[2].tray_id == 2);
    CHECK(trays[2].filament_type == "ABS");
}

TEST_CASE("A CANVAS unit that is not connected yields no trays", "[ElegooPrinterAgent]")
{
    std::vector<ElegooCanvasTray> trays;
    int                           canvas_count = -1;
    std::string                   error;
    REQUIRE(ElegooPrinterAgent::parse_canvas_status(response(0, {canvas_json(0, 0, {tray_json(0, "PLA", "#FF0000", 2)})}), trays,
                                                    canvas_count, error));
    CHECK(canvas_count == 0);
    CHECK(trays.empty());
}

TEST_CASE("Empty CANVAS trays are skipped and unknown spools are kept", "[ElegooPrinterAgent]")
{
    std::vector<ElegooCanvasTray> trays;
    int                           canvas_count = 0;
    std::string                   error;
    REQUIRE(ElegooPrinterAgent::parse_canvas_status(
        response(0, {canvas_json(0, 1, {tray_json(0, "PLA", "#FF0000", 0), tray_json(1, "", "#123456", 1)})}), trays, canvas_count,
        error));
    REQUIRE(trays.size() == 1);
    CHECK(trays[0].tray_id == 1);
    CHECK(trays[0].filament_type.empty());
    CHECK(trays[0].color_hex == "#123456");
}

TEST_CASE("A second CANVAS unit keeps its canvas id", "[ElegooPrinterAgent]")
{
    std::vector<ElegooCanvasTray> trays;
    int                           canvas_count = 0;
    std::string                   error;
    REQUIRE(ElegooPrinterAgent::parse_canvas_status(
        response(0, {canvas_json(0, 1, {tray_json(0, "PLA", "#FF0000", 2)}), canvas_json(1, 1, {tray_json(3, "PETG", "#00FF00", 2)})}),
        trays, canvas_count, error));
    CHECK(canvas_count == 2);
    REQUIRE(trays.size() == 2);
    CHECK(trays[1].canvas_id == 1);
    CHECK(trays[1].tray_id == 3);
}

TEST_CASE("A refused or malformed CANVAS answer is an error", "[ElegooPrinterAgent]")
{
    std::vector<ElegooCanvasTray> trays;
    int                           canvas_count = 0;
    std::string                   error;

    CHECK_FALSE(ElegooPrinterAgent::parse_canvas_status(response(1, {}), trays, canvas_count, error));
    CHECK_FALSE(error.empty());

    error.clear();
    CHECK_FALSE(ElegooPrinterAgent::parse_canvas_status("not json", trays, canvas_count, error));
    CHECK_FALSE(error.empty());

    error.clear();
    CHECK_FALSE(ElegooPrinterAgent::parse_canvas_status("", trays, canvas_count, error));
    CHECK_FALSE(error.empty());

    error.clear();
    CHECK_FALSE(ElegooPrinterAgent::parse_canvas_status("{\"Data\":{}}", trays, canvas_count, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("The CANVAS status request is the SDCP command 324 with the caller's identifiers", "[ElegooPrinterAgent]")
{
    const auto request = nlohmann::json::parse(ElegooPrinterAgent::build_canvas_request("abc", 1700000000123));
    CHECK(request["Data"]["Cmd"] == 324);
    CHECK(request["Data"]["RequestID"] == "abc");
    CHECK(request["Data"]["TimeStamp"] == 1700000000123);
    CHECK(request["Data"]["From"] == 1);
}

TEST_CASE("A filament without a CANVAS tray is left out of the slot map", "[ElegooPrinterAgent]")
{
    const auto items = ElegooPrinterAgent::build_slot_map(R"([{"ams_id":0,"slot_id":2},{"ams_id":255,"slot_id":255},{"ams_id":1,"slot_id":3}])");
    REQUIRE(items.size() == 2);
    CHECK(items[0].t == 0);
    CHECK(items[0].canvas_id == 0);
    CHECK(items[0].tray_id == 2);
    CHECK(items[1].t == 2);
    CHECK(items[1].canvas_id == 1);
    CHECK(items[1].tray_id == 3);
}

TEST_CASE("An empty or unreadable mapping gives an empty slot map", "[ElegooPrinterAgent]")
{
    CHECK(ElegooPrinterAgent::build_slot_map("").empty());
    CHECK(ElegooPrinterAgent::build_slot_map("not json").empty());
    CHECK(ElegooPrinterAgent::build_slot_map("[]").empty());
    CHECK(ElegooPrinterAgent::build_slot_map(R"([{"ams_id":254,"slot_id":254}])").empty());
    CHECK(ElegooPrinterAgent::slot_map_to_json({}).empty());
}

TEST_CASE("The slot map is written with the keys the printer reads", "[ElegooPrinterAgent]")
{
    const auto list = nlohmann::json::parse(ElegooPrinterAgent::slot_map_to_json({{1, 0, 2}}));
    REQUIRE(list.size() == 1);
    CHECK(list[0]["t"] == 1);
    CHECK(list[0]["canvas_id"] == 0);
    CHECK(list[0]["tray_id"] == 2);
}

TEST_CASE("The start print command carries a slot map only when one is given", "[ElegooPrinterAgent]")
{
    const std::string slot_map = ElegooPrinterAgent::slot_map_to_json({{0, 0, 3}});

    const auto without = nlohmann::json::parse(ElegooLink::build_start_print_request("1", "0", "0", "part.gcode", "id", "123"));
    CHECK(without["Data"]["Cmd"] == 128);
    CHECK(without["Data"]["Data"]["Filename"] == "/local/part.gcode");
    CHECK(without["Data"]["Data"]["Tlp_Switch"] == 1);
    CHECK_FALSE(without["Data"]["Data"].contains("slot_map"));

    const auto with = nlohmann::json::parse(ElegooLink::build_start_print_request("1", "0", "0", "part.gcode", "id", "123", slot_map));
    REQUIRE(with["Data"]["Data"].contains("slot_map"));
    CHECK(with["Data"]["Data"]["slot_map"][0]["tray_id"] == 3);
    CHECK(with["Data"]["Data"]["Filename"] == "/local/part.gcode");
}

TEST_CASE("The flat slot index and the supported models follow the CC1 layout", "[ElegooPrinterAgent]")
{
    CHECK(ElegooPrinterAgent::flat_slot_index(0, 0) == 0);
    CHECK(ElegooPrinterAgent::flat_slot_index(1, 2) == 6);

    CHECK(ElegooPrinterAgent::is_supported_model("Elegoo Centauri Carbon"));
    CHECK_FALSE(ElegooPrinterAgent::is_supported_model("Elegoo Centauri Carbon 2"));
    CHECK_FALSE(ElegooPrinterAgent::is_supported_model("Elegoo Neptune 4 Pro"));
    CHECK_FALSE(ElegooPrinterAgent::is_supported_model(""));
}
