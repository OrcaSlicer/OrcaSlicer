#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/MoonrakerOpcp.hpp>

using namespace Slic3r::MoonrakerOpcp;
using Slic3r::CameraStreamMode;
using nlohmann::json;

namespace {

// A printer with this many extruders, printing nothing, its readings taken.
PrinterState printer(int extruders = 1, std::set<std::string> others = {"heater_bed", "toolhead", "print_stats"})
{
    std::set<std::string> objects = std::move(others);
    json                  settings = {{"heater_bed", {{"max_temp", 110}}}};
    PrinterState          state;
    for (int i = 0; i < extruders; ++i) {
        const std::string name = i == 0 ? "extruder" : "extruder" + std::to_string(i);
        objects.insert(name);
        settings[name]       = {{"nozzle_diameter", 0.4}, {"max_temp", 270}};
        state.objects[name]  = {{"temperature", 25.0}, {"target", 0.0}};
    }
    state.objects["print_stats"] = {{"state", "standby"}};
    state.objects["toolhead"]    = {{"extruder", "extruder"}};
    state.config                 = read_config(settings, objects);
    state.available              = objects;
    return state;
}

json report(const PrinterState& state) { return status(state).at("print"); }

} // namespace

TEST_CASE("Tools are numbered without gaps and keep Klipper's names", "[MoonrakerOpcp]")
{
    const PrinterConfig config = read_config(json::object(), {"extruder10", "extruder", "extruder4", "extruder_stepper x"});

    REQUIRE(config.tools.size() == 3);
    CHECK(config.tools[0].extruder == "extruder");
    CHECK(config.tools[1].extruder == "extruder4");
    CHECK(config.tools[2].extruder == "extruder10");
    CHECK(config.tools[0].number == 0);
    CHECK(config.tools[1].number == 4);
    CHECK(config.tools[2].number == 10);
    CHECK(opcp_tool(config, 4) == 1);
    CHECK(opcp_tool(config, 2) == -1);
}

TEST_CASE("The limits come from the printer's config", "[MoonrakerOpcp]")
{
    SECTION("numbers")
    {
        const json settings = {{"extruder", {{"nozzle_diameter", 0.4}, {"max_temp", 270}, {"max_extrude_only_distance", 101.5}}},
                               {"heater_bed", {{"max_temp", 120}}}};
        const PrinterConfig config = read_config(settings, {"extruder", "heater_bed"});
        REQUIRE(config.tools.size() == 1);
        CHECK(config.tools[0].nozzle_diameter == 0.4f);
        CHECK(config.tools[0].max_temp == 270);
        CHECK(config.tools[0].max_extrude_only_distance == 101.5f);
        CHECK(config.bed_max_temp == 120);
    }
    SECTION("the text of a raw config, under the owner's spelling")
    {
        const json settings = {{"Extruder", {{"nozzle_diameter", "0.4"}, {"max_temp", "270"}}}, {"heater_bed", {{"max_temp", "120.0"}}}};
        const std::set<std::string> objects = GENERATE(std::set<std::string>{"extruder"}, std::set<std::string>{});
        const PrinterConfig         config  = read_config(settings, objects);
        REQUIRE(config.tools.size() == 1);
        CHECK(config.tools[0].nozzle_diameter == 0.4f);
        CHECK(config.tools[0].max_temp == 270);
        CHECK(config.bed_max_temp == 120);
    }
    SECTION("a missing section or a value that is none")
    {
        const json settings = GENERATE(json(json::object()), json(nullptr),
                                       json({{"extruder", {{"nozzle_diameter", nullptr}, {"max_temp", "hot"}, {"max_extrude_only_distance", true}}},
                                             {"heater_bed", 120}}),
                                       json({{"extruder", {{"nozzle_diameter", "0,4"}, {"max_temp", 1e300}, {"max_extrude_only_distance", json::array()}}}}));
        CAPTURE(settings.dump());
        const PrinterConfig config = read_config(settings, {"extruder"});
        REQUIRE(config.tools.size() == 1);
        CHECK_FALSE(config.tools[0].nozzle_diameter);
        CHECK_FALSE(config.tools[0].max_temp);
        CHECK(config.tools[0].max_extrude_only_distance == 50.f);
        CHECK_FALSE(config.bed_max_temp);
    }
}

TEST_CASE("Fans are found by their usual names", "[MoonrakerOpcp]")
{
    struct Row {
        const char*              printer;
        std::set<std::string>    objects;
        std::vector<std::string> part;
        std::string              aux;
        std::string              chamber;
        bool                     has_m106;
    };
    const Row row = GENERATE(
        Row{"one fan", {"extruder", "fan"}, {"fan"}, "", "", true},
        Row{"Snapmaker", {"extruder", "extruder1", "fan", "fan_generic e1_fan"}, {"fan", "fan_generic e1_fan"}, "", "", true},
        Row{"Qidi",
            {"extruder", "fan_generic cooling_fan", "fan_generic auxiliary_cooling_fan", "fan_generic auxiliary_cooling_fan2",
             "fan_generic chamber_circulation_fan", "gcode_macro M106"},
            {"fan_generic cooling_fan"}, "fan_generic auxiliary_cooling_fan", "fan_generic chamber_circulation_fan", true},
        Row{"Creality", {"extruder", "output_pin fan0", "output_pin fan1", "output_pin fan2"}, {"output_pin fan0"},
            "output_pin fan2", "output_pin fan1", false},
        Row{"Sovol", {"extruder", "fan_generic fan0", "fan_generic fan1", "fan_generic fan2", "fan_generic fan3"}, {""}, "", "", false},
        Row{"self-driven fans", {"extruder", "heater_fan aux_fan", "temperature_fan chamber_fan", "controller_fan part_fan"}, {""}, "", "", false},
        Row{"other spelling", {"extruder", "fan_generic Aux-Fan"}, {""}, "fan_generic Aux-Fan", "", false},
        Row{"tool markers", {"extruder", "extruder1", "extruder11", "fan_generic T0_PartCoolingFan", "fan_generic part-fan-t1",
             "fan_generic t11_cooling_fan"},
            {"fan_generic T0_PartCoolingFan", "fan_generic part-fan-t1", "fan_generic t11_cooling_fan"}, "", "", false},
        Row{"a marked fan beats the shared one", {"extruder", "extruder1", "fan", "fan_generic Part_Fan_T1"},
            {"fan", "fan_generic Part_Fan_T1"}, "", "", true});
    CAPTURE(row.printer);

    const PrinterConfig config = read_config(json::object(), row.objects);
    std::vector<std::string> part;
    for (const Tool& tool : config.tools)
        part.push_back(tool.part_fan);
    CHECK(part == row.part);
    CHECK(config.aux_fan == row.aux);
    CHECK(config.chamber_fan == row.chamber);
    CHECK(config.has_m106 == row.has_m106);
}

TEST_CASE("An output pin keeps its scale", "[MoonrakerOpcp]")
{
    const json settings = {{"output_pin fan0", {{"scale", 255.0}}}, {"output_pin led", json::object()}, {"output_pin fan2", {{"scale", "255"}}}};
    const PrinterConfig config = read_config(settings, {"output_pin fan0", "output_pin LED", "output_pin fan2"});
    CHECK(config.pin_scale == std::map<std::string, float>{{"output_pin fan0", 255.f}, {"output_pin LED", 1.f}, {"output_pin fan2", 255.f}});
}

TEST_CASE("The chamber's heater and sensor", "[MoonrakerOpcp]")
{
    SECTION("Creality K2 Pro")
    {
        const PrinterConfig config = read_config({{"heater_generic chamber_heater", {{"max_temp", 80.0}}}},
                                                 {"heater_generic chamber_heater", "heater_fan chamber_fan", "temperature_fan chamber_fan",
                                                  "temperature_sensor chamber_temp"});
        CHECK(config.chamber_heater == "heater_generic chamber_heater");
        CHECK(config.chamber_sensor == "temperature_sensor chamber_temp");
        CHECK(config.chamber_max_temp == 80);
    }
    SECTION("Snapmaker U1")
    {
        const PrinterConfig config = read_config(json::object(), {"temperature_sensor cavity", "fan_generic cavity_fan"});
        CHECK(config.chamber_heater.empty());
        CHECK(config.chamber_sensor == "temperature_sensor cavity");
        CHECK_FALSE(config.chamber_max_temp);
    }
    SECTION("only a temperature fan")
    {
        const PrinterConfig config = read_config(json::object(), {"temperature_fan chamber_fan"});
        CHECK(config.chamber_heater.empty());
        CHECK(config.chamber_sensor == "temperature_fan chamber_fan");
    }
    SECTION("only a heater, under the owner's spelling")
    {
        const PrinterConfig config = read_config({{"heater_generic chamber", {{"max_temp", "65"}}}}, {"heater_generic Chamber"});
        CHECK(config.chamber_heater == "heater_generic Chamber");
        CHECK(config.chamber_sensor == "heater_generic Chamber");
        CHECK(config.chamber_max_temp == 65);
    }
    SECTION("Qidi's thermistor that protects the heater")
    {
        const PrinterConfig config = read_config(json::object(), {"heater_generic chamber", "temperature_sensor Chamber_Thermal_Protection_Sensor"});
        CHECK(config.chamber_heater == "heater_generic chamber");
        CHECK(config.chamber_sensor == "heater_generic chamber");
        CHECK(read_config(json::object(), {"temperature_sensor Chamber_Thermal_Protection_Sensor"}).chamber_sensor.empty());
    }
    SECTION("SET_CTT")
    {
        CHECK_FALSE(read_config(json::object(), {"gcode_macro M106"}).has_set_ctt);
        CHECK(read_config(json::object(), {"gcode_macro SET_CTT"}).has_set_ctt);
        CHECK(read_config({{"gcode_macro set_ctt", json::object()}}, {}).has_set_ctt);
        const char* section = GENERATE("heater_air", "heater_feng chamber", "set_ctt");
        CHECK(read_config({{section, json::object()}}, {}).has_set_ctt);
    }
}

TEST_CASE("A report carries the job in OPCP's names", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.objects["virtual_sdcard"] = {{"progress", 0.4}};
    state.objects["print_stats"] = {{"state", "printing"}, {"print_duration", 240.0}, {"filename", "a.gcode"},
                                    {"info", {{"current_layer", 3}, {"total_layer", 20}}}};
    state.objects["toolhead"]["homed_axes"] = "xyz";
    state.thumbnail_url = "http://printer/a.png";
    state.has_storage   = true;

    const json message = status(state);
    CHECK(message["t_utc"].is_number_integer());
    const json& print = message["print"];
    CHECK(print["command"] == "push_status");
    CHECK(print["msg"] == 0);
    CHECK(print["gcode_state"] == "RUNNING");
    for (const auto& [key, value] : std::map<std::string, int>{{"print_percent", 40}, {"print_remain_time", 6}, {"layer_num", 3},
                                                               {"total_layer_num", 20}, {"print_error", 0}}) {
        CAPTURE(key);
        CHECK(print[key].is_number_integer());
        CHECK(print[key] == value);
    }
    CHECK(print["gcode_file"] == "a.gcode");
    CHECK(print["subtask_name"] == "a.gcode");
    CHECK(print["task_id"] == "a.gcode");
    CHECK(print["thumbnail_url"] == "http://printer/a.png");
    CHECK(print["sdcard"] == true);
    CHECK(print["homed_axes"] == "xyz");
    CHECK(print["hms"] == json::array());
    CHECK(print["support_send_to_sd"] == true);
    CHECK(print["support_bed_leveling"] == 0);
    for (const char* key : {"mc_percent", "mc_remaining_time", "mc_print_stage", "mc_print_error_code", "home_flag", "nozzle_diameter",
                            "nozzle_type", "support_mqtt_alive", "cfg", "fun", "aux", "stat", "message"}) {
        CAPTURE(key);
        CHECK_FALSE(print.contains(key));
    }
    CHECK_FALSE(print["device"]["extruder"]["info"][0].contains("stat"));

    state.has_storage = false;
    state.thumbnail_url.clear();
    CHECK(report(state)["sdcard"] == false);
    CHECK(report(state)["thumbnail_url"] == "");

    const char* levelling = GENERATE("bed_mesh", "probe");
    state.available.insert(levelling);
    CHECK(report(state)["support_bed_leveling"] == 1);
    state.available.clear();
    CHECK_FALSE(report(state).contains("support_bed_leveling"));

    state.objects["virtual_sdcard"]["progress"] = 0.01;
    CHECK(report(state)["print_remain_time"] == 0);
}

TEST_CASE("A report uses the file's estimated print time and marks measured filament levels", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.objects["print_stats"]    = {{"state", "printing"}, {"print_duration", 414.0}, {"filename", "a.gcode"}};
    state.objects["virtual_sdcard"] = {{"progress", 0.017}};
    state.objects["display_status"] = {{"progress", 0.017}};
    state.estimated_time            = 1871.0;
    CHECK(status(state)["print"]["print_remain_time"] == 30);

    AmsTrayData tray;
    tray.slot_index   = 0;
    tray.extruder_id  = 0;
    tray.has_filament = true;
    tray.tray_type    = "PLA";
    tray.tray_color   = "#FF0000";
    tray.remain       = 74;
    state.slots       = units_of_four(1, 3, {tray}, {"Box"}, "Box");
    const json print  = status(state)["print"];
    CHECK(print["ams"]["calibrate_remain_flag"] == true);
    CHECK(print["ams"]["ams"][0]["tray"][0]["remain"] == 74);
    CHECK(print["ams"]["ams"][0]["tray"][0]["remain_measured"] == true);
}

TEST_CASE("The time left follows the slicer's estimate and M73 progress when the printer has them", "[MoonrakerOpcp]")
{
    const auto remaining = [](double duration, double file_progress, std::optional<double> display_progress,
                              std::optional<double> estimated_time) {
        PrinterState state              = printer();
        state.objects["print_stats"]    = {{"state", "printing"}, {"print_duration", duration}};
        state.objects["virtual_sdcard"] = {{"progress", file_progress}};
        if (display_progress)
            state.objects["display_status"] = {{"progress", *display_progress}};
        state.estimated_time = estimated_time;
        return report(state)["print_remain_time"].get<int>();
    };
    CHECK(remaining(414., 0.017, 0.017, 1871.) == 30);
    // Without M73 progress, or with no usable estimate, it is the file progress over the time spent
    CHECK(remaining(600., 0.25, std::nullopt, 1871.) == 30);
    CHECK(remaining(600., 0.25, 0.5, std::nullopt) == 30);
    CHECK(remaining(600., 0.25, 0.5, 0.) == 30);
    CHECK(remaining(600., 0.25, 0.5, std::numeric_limits<double>::infinity()) == 30);
    CHECK(remaining(600., 0.25, -1., 1871.) == 30);
    // A finished file has none left, and neither has M73 progress past the end
    CHECK(remaining(600., 1., 0.5, 1871.) == 0);
    CHECK(remaining(600., 0.5, 1.5, 1871.) == 0);
}

TEST_CASE("The states of a job", "[MoonrakerOpcp]")
{
    const auto [klipper, opcp] = GENERATE(table<const char*, const char*>({{"standby", "IDLE"},
                                                                           {"printing", "RUNNING"},
                                                                           {"paused", "PAUSE"},
                                                                           {"complete", "FINISH"},
                                                                           {"cancelled", "FAILED"},
                                                                           {"error", "FAILED"}}));
    PrinterState state = printer();
    state.objects["print_stats"]["state"] = klipper;
    CHECK(report(state)["gcode_state"] == opcp);
}

TEST_CASE("Each kind of failure has its code", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.objects["print_stats"] = {{"state", "cancelled"}};
    CHECK(report(state)["print_error"] == 50348044);
    CHECK_FALSE(report(state).contains("message"));

    state.objects["print_stats"] = {{"state", "error"}, {"message", "Move out of range"}};
    CHECK(report(state)["print_error"] == 50350082);
    CHECK(report(state)["message"] == "Move out of range");

    state.klippy         = GENERATE(Klippy::shutdown, Klippy::error);
    state.klippy_message = "Timer too close";
    CHECK(report(state)["print_error"] == 50350083);
    CHECK(report(state)["message"] == "Timer too close");
    CHECK(report(state)["gcode_state"] == "FAILED");

    state.objects["print_stats"] = {{"state", "standby"}};
    state.klippy                 = Klippy::disconnected;
    CHECK(report(state)["print_error"] == 50350081);
    CHECK(report(state)["gcode_state"] == "FAILED");
}

TEST_CASE("A dismissed error stays away until it changes", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.objects["print_stats"] = {{"state", "error"}, {"message", "Move out of range"}};
    state.dismissed              = fault(state);
    CHECK(report(state)["print_error"] == 0);
    CHECK_FALSE(report(state).contains("message"));
    CHECK(report(state)["gcode_state"] == "FAILED");

    state.objects["print_stats"]["message"] = "Heater not heating";
    CHECK(report(state)["print_error"] == 50350082);
    CHECK(report(state)["message"] == "Heater not heating");
}

// The job's error is then from before Klipper went away.
TEST_CASE("While Klipper starts there is no error", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.objects["print_stats"] = {{"state", "error"}, {"message", "Move out of range"}};
    const Fault failure          = fault(state);
    state.klippy                 = Klippy::startup;
    CHECK(report(state)["print_error"] == 0);
    CHECK_FALSE(report(state).contains("message"));
    CHECK(fault(state) == failure); // So that a dismissal of it holds when only Moonraker had restarted
}

TEST_CASE("While Klipper is away the last readings stay", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.klippy = GENERATE(Klippy::startup, Klippy::disconnected);
    CHECK(report(state)["nozzle_temper"] == 25.0);
}

TEST_CASE("The homed axes are Klipper's while it is ready or shut down", "[MoonrakerOpcp]")
{
    const auto [klippy, homed] = GENERATE(table<Klippy, const char*>({{Klippy::ready, "xyz"},
                                                                      {Klippy::shutdown, "xyz"},
                                                                      {Klippy::startup, ""},
                                                                      {Klippy::error, ""},
                                                                      {Klippy::disconnected, ""}}));
    PrinterState state = printer();
    state.objects["toolhead"]["homed_axes"] = "xyz";
    state.klippy                            = klippy;
    CHECK(report(state)["homed_axes"] == homed);
}

TEST_CASE("Temperature limits come from the config", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.objects["heater_bed"] = {{"temperature", 60.5}, {"target", 65.0}};
    state.objects["extruder"]["target"] = 210.0;
    const json print = report(state);
    CHECK(print["nozzle_temp_range"] == json({0, 270}));
    CHECK(print["bed_temp_range"] == json({0, 110}));
    CHECK(print["nozzle_temper"] == 25.0);
    CHECK(print["nozzle_target_temper"] == 210.0);
    CHECK(print["bed_temper"] == 60.5);
    CHECK(print["bed_target_temper"] == 65.0);

    state.config = read_config(json::object(), state.available);
    CHECK(report(state)["nozzle_temp_range"] == json({100, 370}));
    CHECK(report(state)["bed_temp_range"] == json({0, 120}));

    // The range is the current tool's.
    state = printer(2);
    state.config.tools[1].max_temp          = 300;
    state.objects["toolhead"]["extruder"] = "extruder1";
    CHECK(report(state)["nozzle_temp_range"] == json({0, 300}));
}

TEST_CASE("Speed, fans and chamber", "[MoonrakerOpcp]")
{
    PrinterState state = printer(1, {"fan", "fan_generic aux_fan", "output_pin fan1", "heater_generic chamber",
                                     "temperature_sensor chamber"});
    CHECK_FALSE(report(state).contains("fan_gear"));
    CHECK_FALSE(report(state).contains("spd_mag"));

    state.objects["gcode_move"] = {{"speed_factor", 1.24}};
    CHECK(report(state)["spd_mag"] == 124);
    CHECK(report(state)["spd_lvl"] == 3);
    state.objects["gcode_move"] = {{"speed_factor", 1.1}};
    CHECK(report(state)["spd_mag"] == 110);
    CHECK_FALSE(report(state).contains("spd_lvl"));

    state.objects["fan"]                 = {{"speed", 0.5}};
    state.objects["fan_generic aux_fan"] = {{"speed", 1.0}};
    state.objects["output_pin fan1"]     = {{"value", 0.2}};
    CHECK(report(state)["fan_gear"] == 0x33FF80);
    state.objects.erase("fan");
    state.objects.erase("fan_generic aux_fan");
    state.objects["output_pin fan1"] = {{"value", 0.5}};
    CHECK(report(state)["fan_gear"] == 0x800000);

    state.objects["temperature_sensor chamber"] = {{"temperature", 41.6}};
    state.objects["heater_generic chamber"]     = {{"target", 60.0}};
    CHECK(report(state)["chamber_temper"] == 41.6);
    CHECK(report(state)["ctt"] == 60.0);

    state.config.chamber_heater.clear();
    CHECK(report(state)["chamber_temper"] == 41.6);
    CHECK_FALSE(report(state).contains("ctt"));
}

TEST_CASE("The light and the camera", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    CHECK(report(state)["lights_report"] == json::array());
    CHECK(report(state)["ipcam"] == json({{"ipcam_dev", "0"}, {"streams", json::array()}}));

    state.available.insert("output_pin caselight");
    CHECK(report(state)["lights_report"] == json({{{"node", "chamber_light"}, {"mode", "off"}}}));
    state.light_on = true;
    CHECK(report(state)["lights_report"][0]["mode"] == "on");

    const auto [mode, name] = GENERATE(table<CameraStreamMode, const char*>(
        {{CameraStreamMode::http, "http"}, {CameraStreamMode::http_snapshot, "http_snapshot"}, {CameraStreamMode::rtsp, "rtsp"}}));
    state.webcam_mode = mode;
    state.webcam_url  = "http://192.168.1.5/webcam/?action=stream";
    CHECK(report(state)["ipcam"]["ipcam_dev"] == "1");
    CHECK(report(state)["ipcam"]["streams"] == json({{{"mode", name}, {"url", state.webcam_url}}}));

    for (const char* url : {"http://user:pass@192.168.1.5/webcam", "http://localhost/webcam", "http://127.0.0.1:8080/?action=stream",
                            "rtsp://[::1]:8554/cam", "http://0.0.0.0/webcam", "/webcam/?action=stream",
                            "http://cam/videostream.cgi?user=a&pwd=b", "http://cam/s?access_token=x"}) {
        CAPTURE(url);
        state.webcam_url = url;
        CHECK(report(state)["ipcam"] == json({{"ipcam_dev", "1"}, {"streams", json::array()}}));
    }
}

TEST_CASE("Light names", "[MoonrakerOpcp]")
{
    CHECK(is_light_name("caselight"));
    CHECK(is_light_name("LED_STRIP"));
    CHECK_FALSE(is_light_name("beeper"));
    CHECK(is_light_name("FLASHLIGHT_SWITCH"));
    CHECK(is_light_name("MODLELIGHT_SWITCH"));
}

TEST_CASE("The G-code that switches the light", "[MoonrakerOpcp]")
{
    PrinterState state;
    const auto   gcode = [&state](std::set<std::string> objects, bool on) {
        state.available = std::move(objects);
        return light_gcode(state, on);
    };
    CHECK(gcode({"output_pin beeper", "gcode_macro PAUSE"}, true).empty());
    CHECK(gcode({"output_pin caselight", "led case_led"}, true) == "SET_PIN PIN=caselight VALUE=1");
    CHECK(gcode({"neopixel case_led", "gcode_macro LIGHT_ON"}, false) == "SET_LED LED=case_led RED=0 GREEN=0 BLUE=0 WHITE=0");
    CHECK(gcode({"gcode_macro LIGHT_OFF", "gcode_macro LIGHT_ON"}, true) == "LIGHT_ON");
    CHECK(gcode({"gcode_macro LIGHT_OFF", "gcode_macro LIGHT_ON"}, false) == "LIGHT_OFF");
    CHECK(gcode({"gcode_macro LIGHT_SWITCH"}, true) == "LIGHT_SWITCH");
    // A name that would not stay one G-code word is not used.
    CHECK(gcode({"output_pin case light", "output_pin z_light"}, true) == "SET_PIN PIN=z_light VALUE=1");
}

TEST_CASE("What a light's reading says", "[MoonrakerOpcp]")
{
    CHECK(light_reading({{"value", 0.4}}) == true);
    CHECK(light_reading({{"value", 0.0}}) == false);
    CHECK(light_reading({{"color_data", {{0.0, 0.0, 0.0, 0.0}, {0.0, 0.2, 0.0, 0.0}}}}) == true);
    CHECK(light_reading({{"color_data", {{0.0, 0.0, 0.0, 0.0}}}}) == false);
    CHECK(light_reading({{"color_data", {"red", {nullptr, "1"}}}}) == false);
    for (const json& silent : {json(nullptr), json::object(), json({{"value", nullptr}}), json({{"color_data", nullptr}}),
                               json({{"color_data", 1.0}})}) {
        CAPTURE(silent.dump());
        CHECK_FALSE(light_reading(silent).has_value());
    }
}

TEST_CASE("Tools are OPCP's tool block", "[MoonrakerOpcp]")
{
    PrinterState state = printer(4);
    state.objects["toolhead"]["extruder"] = "extruder2";
    state.objects["extruder2"]            = {{"temperature", 209.6}, {"target", 210.0}};

    const json device = report(state)["device"];
    CHECK(device["extruder"]["state"] == (4 | 2 << 4 | 2 << 8));
    REQUIRE(device["extruder"]["info"].size() == 4);
    CHECK(device["extruder"]["info"][2] == json({{"id", 2}, {"temp", 210 | 210 << 16}, {"info", 8}, {"snow", 65535},
                                                  {"star", 65535}, {"spre", 65535}, {"hnow", 2}}));
    CHECK(device["nozzle"]["info"][2] == json({{"id", 2}, {"diameter", 0.4}, {"type", "N/A"}}));

    state.config.tools[1].nozzle_diameter.reset();
    CHECK_FALSE(report(state).contains("device"));

    // Tools have no gaps, and keep Klipper's names.
    state.config = read_config({{"extruder", {{"nozzle_diameter", 0.4}}}, {"extruder4", {{"nozzle_diameter", 0.6}}}},
                               {"extruder", "extruder4"});
    state.objects["toolhead"]["extruder"] = "extruder4";
    state.objects["extruder4"]            = {{"temperature", 30.0}, {"target", 0.0}};
    CHECK(report(state)["device"]["extruder"]["info"][1]["id"] == 1);
    CHECK(report(state)["device"]["extruder"]["state"] == (2 | 1 << 4 | 1 << 8));

    state = printer(16);
    state.objects["toolhead"]["extruder"] = "extruder3";
    const json one = report(state)["device"];
    CHECK(one["extruder"]["state"] == 1);
    CHECK(one["extruder"]["info"].size() == 1);
    CHECK(one["nozzle"]["info"].size() == 1);
}

TEST_CASE("Tools wait until their readings and the current one are known", "[MoonrakerOpcp]")
{
    PrinterState state = printer(2);
    if (GENERATE(false, true))
        state.objects["extruder1"].erase("temperature");
    else
        state.objects["toolhead"].erase("extruder");
    CHECK_FALSE(report(state).contains("device"));
}

TEST_CASE("Readings Klipper sends as null are left out", "[MoonrakerOpcp]")
{
    PrinterState state = printer(2, {"fan", "heater_bed", "heater_generic chamber", "toolhead", "print_stats"});
    state.objects      = {{"print_stats", {{"state", nullptr}, {"filename", nullptr}, {"message", nullptr}, {"print_duration", nullptr},
                                           {"info", {{"current_layer", nullptr}, {"total_layer", nullptr}}}}},
                          {"virtual_sdcard", {{"progress", nullptr}}},
                          {"toolhead", {{"extruder", nullptr}, {"homed_axes", nullptr}}},
                          {"extruder", {{"temperature", nullptr}, {"target", nullptr}}},
                          {"heater_bed", {{"temperature", nullptr}, {"target", nullptr}}},
                          {"heater_generic chamber", {{"temperature", nullptr}, {"target", nullptr}}},
                          {"fan", {{"speed", nullptr}}},
                          {"gcode_move", {{"speed_factor", nullptr}}}};
    if (GENERATE(false, true))
        for (auto& object : state.objects)
            object = nullptr;

    json print;
    REQUIRE_NOTHROW(print = report(state));
    CHECK(print["gcode_state"] == "IDLE");
    for (const char* key : {"layer_num", "total_layer_num", "nozzle_temper", "bed_temper", "chamber_temper", "fan_gear", "spd_mag"}) {
        CAPTURE(key);
        CHECK_FALSE(print.contains(key));
    }
}

namespace {

AmsTrayData spool(int slot, int extruder = 0)
{
    AmsTrayData tray;
    tray.slot_index    = slot;
    tray.extruder_id   = extruder;
    tray.has_filament  = true;
    tray.tray_type     = "PLA";
    tray.tray_color    = "#FF0000";
    tray.tray_info_idx = "OGFL99";
    tray.nozzle_temp   = 220;
    return tray;
}

json empty_tray(const std::string& id)
{
    return {{"id", id},
            {"tag_uid", "0000000000000000"},
            {"tray_type", ""},
            {"tray_info_idx", ""},
            {"tray_color", "00000000"},
            {"nozzle_temp_min", "0"},
            {"nozzle_temp_max", "0"}};
}

// A holder whose contents are unknown.
json unknown_holder(const std::string& id)
{
    return {{"id", id}};
}

// The one spool of a printer with one holder, as reported.
json reported_spool(AmsTrayData tray)
{
    PrinterState state = printer();
    state.slots        = direct_spools({std::move(tray)});
    return report(state)["vir_slot"][0];
}

} // namespace

TEST_CASE("A report always carries the whole slot group", "[MoonrakerOpcp]")
{
    PrinterState state = printer(3);
    if (GENERATE(false, true))
        state.slots = Slots{};

    CHECK(report(state)["ams"] == json({{"ams", json::array()}, {"calibrate_remain_flag", false}}));
    CHECK(report(state)["vir_slot"] == json::array({unknown_holder("255"), unknown_holder("254"), unknown_holder("253")}));

    state.config.tools[1].nozzle_diameter.reset();
    CHECK(report(state)["vir_slot"] == json::array({unknown_holder("255")}));

    state.config = {};
    CHECK(report(state)["vir_slot"] == json::array({unknown_holder("255")}));
}

TEST_CASE("A loaded slot", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.slots        = units_of_four(1, 1, {spool(1)}, {}, "CFS");

    const json tray = report(state)["ams"]["ams"][0]["tray"][1];
    CHECK(tray == json({{"id", "1"},
                        {"tag_uid", "0000000000000000"},
                        {"tray_type", "PLA"},
                        {"tray_info_idx", "OGFL99"},
                        {"tray_color", "FF0000FF"},
                        {"nozzle_temp_min", "0"},
                        {"nozzle_temp_max", "220"},
                        {"cols", {"FF0000FF"}},
                        {"ctype", 1}}));

    AmsTrayData two     = spool(0);
    two.tray_colors     = {"#FF0000", "0x00FF00"};
    two.colors_gradient = true;
    two.bed_temp        = 60;
    const json multi    = reported_spool(two);
    CHECK(multi["cols"] == json({"FF0000FF", "00FF00FF"}));
    CHECK(multi["ctype"] == 0);
    CHECK(multi["bed_temp"] == "60");
    two.colors_gradient = false;
    CHECK(reported_spool(two)["ctype"] == 1);

    AmsTrayData black = spool(0);
    black.tray_color  = "#000000";
    CHECK(reported_spool(black)["tray_color"] == "000000FF");
    CHECK(reported_spool(black)["cols"] == json({"000000FF"}));

    AmsTrayData unknown = spool(0);
    unknown.tray_color  = "";
    CHECK(reported_spool(unknown)["tray_color"] == "00000000");
    CHECK(reported_spool(unknown)["cols"] == json({"00000000"}));
    // Without a name, zeros would say that the slot is empty.
    unknown.tray_type     = "";
    unknown.tray_info_idx = GENERATE("", "__unknown__");
    CHECK(reported_spool(unknown)["tray_color"] == "000000FF");
    CHECK(reported_spool(unknown)["cols"] == json({"000000FF"}));

    AmsTrayData clear = spool(0);
    clear.tray_color  = "#FFFFFF80";
    CHECK(reported_spool(clear)["tray_color"] == "FFFFFF80");
}

TEST_CASE("An empty slot has OPCP's empty form", "[MoonrakerOpcp]")
{
    AmsTrayData tray  = spool(0);
    tray.has_filament = false;
    tray.bed_temp     = 60;
    CHECK(reported_spool(tray) == empty_tray("255"));
}

TEST_CASE("A spool without a preset names none", "[MoonrakerOpcp]")
{
    AmsTrayData tray   = spool(0);
    tray.tray_info_idx = GENERATE("", "__unknown__");

    const json reported = reported_spool(tray);
    CHECK(reported["tray_info_idx"] == "");
    CHECK(reported["tray_type"] == "PLA");
    CHECK(reported["tray_color"] == "FF0000FF");
    CHECK_FALSE(reported.contains("tray_slot_placeholder"));
}

TEST_CASE("Units by source", "[MoonrakerOpcp]")
{
    PrinterState state = printer();

    SECTION("boxes of four")
    {
        state.slots = units_of_four(2, 6, {spool(1), spool(4)}, {"", "Second"}, "CFS");
        REQUIRE(state.slots->units.size() == 2);
        CHECK(state.slots->units[0].model == "CFS");
        CHECK(state.slots->units[0].name.empty());
        CHECK(state.slots->units[1].name == "Second");
        CHECK(state.slots->units[0].feeds == std::vector<int>{0});

        const json units = report(state)["ams"]["ams"];
        REQUIRE(units.size() == 2);
        CHECK(units[0]["id"] == "0");
        CHECK(units[1]["id"] == "1");
        REQUIRE(units[0]["tray"].size() == 4);
        REQUIRE(units[1]["tray"].size() == 3);
        CHECK(units[0]["tray"][0] == empty_tray("0"));
        CHECK(units[0]["tray"][1]["tray_type"] == "PLA");
        CHECK(units[1]["tray"][0]["tray_type"] == "PLA");
    }
    SECTION("lanes without an extruder")
    {
        state.slots = units_by_extruder({spool(1), spool(0)}, "AFC");
        REQUIRE(state.slots->units.size() == 1);
        CHECK(state.slots->units[0].model == "AFC");
        CHECK(state.slots->units[0].feeds == std::vector<int>{0});
        CHECK(state.slots->units[0].trays[0].slot_index == 0);
        CHECK(state.slots->units[0].trays[1].slot_index == 1);
    }
    SECTION("lanes of two extruders")
    {
        state.slots = units_by_extruder({spool(0, 0), spool(1, 4), spool(2, 0)}, "Happy Hare");
        REQUIRE(state.slots->units.size() == 2);
        CHECK(state.slots->units[0].feeds == std::vector<int>{0});
        CHECK(state.slots->units[1].feeds == std::vector<int>{4});

        const json units = report(state)["ams"]["ams"];
        REQUIRE(units.size() == 2);
        REQUIRE(units[0]["tray"].size() == 2);
        REQUIRE(units[1]["tray"].size() == 1);
        CHECK(units[0]["tray"][1]["id"] == "1");
        CHECK(units[1]["tray"][0]["id"] == "0");
    }

    const json print = report(state);
    for (const char* key : {"ams_exist_bits", "tray_exist_bits"})
        CHECK_FALSE(print["ams"].contains(key));
    for (const json& unit : print["ams"]["ams"]) {
        CHECK_FALSE(unit.contains("info"));
        CHECK_FALSE(unit.contains("display_name"));
    }
}

TEST_CASE("Direct spools", "[MoonrakerOpcp]")
{
    AmsTrayData empty = spool(1, 1);
    empty.has_filament = false;
    PrinterState state = printer(4);
    // The third tool's holder is not spoken of, and an extruder the printer does not have gets none.
    state.slots = direct_spools({spool(0, 0), empty, spool(3, 3), spool(4, 9), spool(5, -1)});
    CHECK(state.slots->units.empty());

    json print = report(state);
    CHECK(print["ams"] == json({{"ams", json::array()}, {"calibrate_remain_flag", false}}));
    REQUIRE(print["vir_slot"].size() == 4);
    CHECK(print["vir_slot"][0]["id"] == "255");
    CHECK(print["vir_slot"][0]["tray_type"] == "PLA");
    CHECK(print["vir_slot"][1] == empty_tray("254"));
    CHECK(print["vir_slot"][2] == unknown_holder("253"));
    CHECK(print["vir_slot"][3]["id"] == "252");
    for (const json& tool : print["device"]["extruder"]["info"])
        CHECK(tool["info"] == 8);

    state.slots->tells_filament_present = true;
    const json tools = report(state)["device"]["extruder"]["info"];
    CHECK(tools[0]["info"] == 65546);
    CHECK(tools[1]["info"] == 65544);
    CHECK(tools[2]["info"] == 8);
    CHECK(tools[3]["info"] == 65546);

    // While the tools are held back, tool 0's holder alone is sent.
    state.config.tools[2].nozzle_diameter.reset();
    print = report(state);
    REQUIRE(print["vir_slot"].size() == 1);
    CHECK(print["vir_slot"][0]["tray_type"] == "PLA");
}

TEST_CASE("A box and an external spool", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.slots        = units_of_four(1, 3, {spool(0)}, {"Qidi Box 1"}, "QIDI Box");
    state.slots->holders = {spool(0)};

    const json print = report(state);
    CHECK(print["ams"]["ams"].size() == 1);
    CHECK(print["vir_slot"][0]["id"] == "255");
    CHECK(print["vir_slot"][0]["tray_type"] == "PLA");
}

TEST_CASE("At most 64 slots", "[MoonrakerOpcp]")
{
    std::vector<AmsTrayData> lanes;
    for (int i = 0; i < 70; ++i)
        lanes.push_back(spool(i, i < 62 ? 0 : i < 68 ? 1 : 2));

    // The cut is over all units, and one with nothing left is left out.
    const Slots grouped = units_by_extruder(lanes, "AFC");
    REQUIRE(grouped.units.size() == 2);
    CHECK(grouped.units[0].trays.size() == 62);
    CHECK(grouped.units[1].trays.size() == 2);

    const Slots boxes = units_of_four(18, 69, lanes, {}, "CFS");
    REQUIRE(boxes.units.size() == 16);
    CHECK(boxes.units.back().trays.size() == 4);
    CHECK(units_of_four(3, 3, lanes, {}, "CFS").units.size() == 1);
}

TEST_CASE("A printer with more than 15 tools reports the units of tool 0", "[MoonrakerOpcp]")
{
    PrinterState state = printer(16);
    state.slots        = units_by_extruder({spool(0, 0), spool(1, 1)}, "AFC");
    state.slots->holders = {spool(0, 0), spool(1, 1)};

    const json print = report(state);
    REQUIRE(print["ams"]["ams"].size() == 1);
    CHECK(print["ams"]["ams"][0]["id"] == "0");
    CHECK(print["vir_slot"].size() == 1);
}

namespace {

// Four tools, a bed mesh, a chamber sensor and a part fan per tool.
PrinterState snapmaker()
{
    return printer(4, {"heater_bed", "toolhead", "print_stats", "bed_mesh", "temperature_sensor cavity", "fan",
                       "fan_generic e1_fan", "fan_generic e2_fan", "fan_generic e3_fan"});
}

json flags_of(const PrinterState& state) { return capabilities(state).at("flags"); }

json topology_of(const PrinterState& state) { return capabilities(state).at("topology"); }

} // namespace

TEST_CASE("The manifest says what the printer has", "[MoonrakerOpcp]")
{
    PrinterState state = snapmaker();
    const json   flags = {{"support_send_to_sd", true},
                          {"support_bed_leveling", 1},
                          {"support_filament_slots", false},
                          {"support_fms", false},
                          {"support_filament_mapping", false},
                          {"support_tool_select", true},
                          {"support_chamber", true},
                          {"support_aux_fan", false},
                          {"support_chamber_fan", false}};
    CHECK(flags_of(state) == flags);
    CHECK(capabilities(state) == capabilities(state));

    SECTION("a chamber heater")
    {
        state.config.chamber_heater   = "heater_generic chamber";
        state.config.chamber_max_temp = 80;
        CHECK(flags_of(state)["support_chamber_temp_edit"] == json({{"min", 0}, {"max", 80}}));

        // Its name could not be put into G-code, unless the printer has a macro that needs no name.
        state.config.chamber_heater = "heater_generic chamber heater";
        CHECK_FALSE(flags_of(state).contains("support_chamber_temp_edit"));
        state.config.has_set_ctt = true;
        CHECK(flags_of(state)["support_chamber_temp_edit"] == json({{"min", 0}, {"max", 80}}));

        state.config.chamber_max_temp.reset();
        CHECK_FALSE(flags_of(state).contains("support_chamber_temp_edit"));
    }
    SECTION("tools to select")
    {
        CHECK(flags_of(printer())["support_tool_select"] == false);
        CHECK(flags_of(printer(15))["support_tool_select"] == true);
        CHECK(flags_of(printer(16))["support_tool_select"] == false);
        state.config = {};
        CHECK_FALSE(flags_of(state).contains("support_tool_select"));
    }
    SECTION("the object list unread")
    {
        state.available.clear();
        for (const char* key : {"support_bed_leveling", "support_aux_fan", "support_chamber_fan", "support_chamber"})
            CHECK_FALSE(flags_of(state).contains(key));
    }
}

TEST_CASE("The topology", "[MoonrakerOpcp]")
{
    PrinterState state = printer(2, {"heater_bed", "toolhead", "print_stats", "fan"});
    state.config.tools[1].part_fan.clear();
    CHECK(topology_of(state) == json({{"tools", {{{"id", "T0"}, {"part_fan", true}}, {{"id", "T1"}, {"part_fan", false}}}},
                                      {"material_units", json::array()}}));

    state.slots = units_of_four(1, 3, {spool(0)}, {}, "CFS");
    CHECK(topology_of(state)["material_units"] ==
          json::array({{{"ams_id", 0}, {"model", "CFS"}, {"lane_count", 4}, {"feeds", {"T0"}}, {"dryer", false}, {"rfid", false}}}));

    state.slots = units_of_four(1, 3, {}, {"Qidi Box 1"}, "QIDI Box");
    CHECK(topology_of(state)["material_units"][0]["unit_name"] == "Qidi Box 1");

    // Of an unknown make: the app then gives it a title of its own.
    state.slots = units_by_extruder({spool(0)}, "");
    CHECK(topology_of(state)["material_units"] ==
          json::array({{{"ams_id", 0}, {"lane_count", 1}, {"feeds", {"T0"}}, {"dryer", false}, {"rfid", false}}}));

    // A unit is on the tool that its extruder is.
    state              = printer(1, {"heater_bed", "toolhead", "print_stats", "extruder4"});
    state.config       = read_config({{"extruder", {{"nozzle_diameter", 0.4}}}, {"extruder4", {{"nozzle_diameter", 0.4}}}},
                                     {"extruder", "extruder4"});
    state.slots        = units_by_extruder({spool(0, 4), spool(1, 7)}, "AFC");
    const json units   = topology_of(state)["material_units"];
    REQUIRE(units.size() == 2);
    CHECK(units[0]["feeds"] == json({"T1"}));
    CHECK(units[1]["feeds"] == json::array());

    state.config.tools[1].nozzle_diameter.reset();
    CHECK_FALSE(topology_of(state).contains("tools"));
    state.config = {};
    CHECK_FALSE(topology_of(state).contains("tools"));
}

TEST_CASE("The topology of a printer with more than 15 tools lists every tool and unit", "[MoonrakerOpcp]")
{
    PrinterState state = printer(16);
    state.slots        = units_by_extruder({spool(0, 0)}, "AFC");
    state.slots->units.insert(state.slots->units.begin(), SlotUnit{"AFC", {}, {5}, {spool(1)}});

    const json topology = topology_of(state);
    REQUIRE(topology["tools"].size() == 16);
    for (int i = 0; i < 16; ++i)
        CHECK(topology["tools"][i]["id"] == "T" + std::to_string(i));
    REQUIRE(topology["material_units"].size() == 2);
    CHECK(topology["material_units"][0]["ams_id"] == 0);
    CHECK(topology["material_units"][0]["feeds"] == json({"T5"}));
    CHECK(topology["material_units"][1]["ams_id"] == 1);
    CHECK(topology["material_units"][1]["feeds"] == json({"T0"}));

    // Status leaves out the unit that cannot reach tool 0, and the other keeps its id.
    const json units = report(state)["ams"]["ams"];
    REQUIRE(units.size() == 1);
    CHECK(units[0]["id"] == "1");

    state.config.tools[5].nozzle_diameter.reset();
    CHECK_FALSE(topology_of(state).contains("tools"));
}

TEST_CASE("A box feeds tool 0 while the config is unread", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    state.config       = {};
    state.slots        = units_of_four(1, 3, {spool(0)}, {}, "CFS");

    const json topology = topology_of(state);
    CHECK_FALSE(topology.contains("tools"));
    REQUIRE(topology["material_units"].size() == 1);
    CHECK(topology["material_units"][0]["feeds"] == json({"T0"}));
    const json units = report(state)["ams"]["ams"];
    REQUIRE(units.size() == 1);
    CHECK(units[0]["id"] == "0");
}

TEST_CASE("The model is what the printer reported", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    CHECK_FALSE(capabilities(state).contains("machine_model"));
    state.model = "Qidi-Q2";
    CHECK(capabilities(state)["machine_model"] == json({{"model_id", "Qidi-Q2"}}));
}

TEST_CASE("Replies repeat the request's sequence_id", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    const json   caps  = capabilities(state);

    const json pushed = manifest(caps)["info"];
    CHECK(pushed == json({{"command", "get_capabilities"},
                          {"result", 0},
                          {"protocol_version", "1.1.0"},
                          {"schema_version", "1.1.0"},
                          {"capabilities", caps}}));
    CHECK(manifest(caps, "20004")["info"]["sequence_id"] == "20004");

    json module = {{"name", "ota"}, {"sw_ver", "1.0.0"}, {"product_name", "Moonraker"}};
    CHECK(version(state) == json({{"info", {{"command", "get_version"}, {"result", 0}, {"module", json::array({module})}}}}));
    state.version = "v0.9.3";
    module["sw_ver"] = "v0.9.3";
    const json asked = version(state, "20003")["info"];
    CHECK(asked["sequence_id"] == "20003");
    CHECK(asked["module"] == json::array({module}));

    const json request = {{"print", {{"command", "pause"}, {"sequence_id", "7"}, {"param", ""}}}};
    CHECK(reply(request, -19, "why") ==
          json({{"print", {{"command", "pause"}, {"sequence_id", "7"}, {"result", -19}, {"reason", "why"}}}}));
    CHECK(reply(request, 0) == json({{"print", {{"command", "pause"}, {"sequence_id", "7"}, {"result", 0}}}}));
    CHECK_FALSE(reply(request, 0, "why")["print"].contains("reason"));
    CHECK(reply({{"system", {{"command", "uiop"}}}}, 0) == json({{"system", {{"command", "uiop"}, {"result", 0}}}}));
}

namespace {

json print_command(const char* command, json fields = json::object())
{
    fields["command"] = command;
    return {{"print", std::move(fields)}};
}

json led(const char* node, const char* mode) { return {{"system", {{"command", "ledctrl"}, {"led_node", node}, {"led_mode", mode}}}}; }

json fan(int index, int speed) { return print_command("set_fan", {{"fan_index", index}, {"speed", speed}}); }

json extrude(int tool, double length) { return print_command("set_extrusion_length", {{"extruder_index", tool}, {"length", length}}); }

json select(int tool) { return print_command("select_extruder", {{"extruder_index", tool}}); }

void job(PrinterState& state, const char* job_state) { state.objects["print_stats"]["state"] = job_state; }

// Two tools, the second Klipper's extruder4, the first one current.
PrinterState toolchanger()
{
    PrinterState state = printer();
    state.config       = read_config(json::object(), {"extruder", "extruder4"});
    return state;
}

void with_chamber(PrinterState& state)
{
    state.config.chamber_heater   = "heater_generic chamber_heater";
    state.config.chamber_max_temp = 65;
}

void with_light(PrinterState& state) { state.available.insert("output_pin caselight"); }

} // namespace

TEST_CASE("Each command becomes the printer's own", "[MoonrakerOpcp]")
{
    struct Row {
        json          request;
        Action::Kind  kind;
        std::string   script;
        void (*setup)(PrinterState&) = [](PrinterState&) {};
    };
    using Kind = Action::Kind;
    const std::string extrusion = "SAVE_GCODE_STATE NAME=orca_extrude\nM83\nG1 E-10.000 F300\nRESTORE_GCODE_STATE NAME=orca_extrude";

    const Row row = GENERATE_REF(
        Row{fan(1, 50), Kind::gcode, "M106 S128", [](PrinterState& s) { s.config.has_m106 = true; }},
        Row{fan(1, 50), Kind::gcode, "SET_PIN PIN=fan0 VALUE=127.500",
            [](PrinterState& s) {
                s.config.tools[0].part_fan           = "output_pin fan0";
                s.config.pin_scale["output_pin fan0"] = 255.f;
            }},
        Row{fan(1, 40), Kind::gcode, "SET_FAN_SPEED FAN=e0_fan SPEED=0.400",
            [](PrinterState& s) { s.config.tools[0].part_fan = "fan_generic e0_fan"; }},
        Row{fan(2, 100), Kind::gcode, "SET_FAN_SPEED FAN=auxiliary_cooling_fan SPEED=1.000",
            [](PrinterState& s) { s.config.aux_fan = "fan_generic auxiliary_cooling_fan"; }},
        Row{fan(3, 50), Kind::gcode, "SET_PIN PIN=fan1 VALUE=0.500", [](PrinterState& s) { s.config.chamber_fan = "output_pin fan1"; }},
        Row{print_command("print_speed", {{"param", "1"}}), Kind::gcode, "M220 S50"},
        Row{print_command("print_speed", {{"param", "2"}}), Kind::gcode, "M220 S100"},
        Row{print_command("print_speed", {{"param", "3"}}), Kind::gcode, "M220 S124"},
        Row{print_command("print_speed", {{"param", "4"}}), Kind::gcode, "M220 S166"},
        Row{print_command("set_ctt", {{"ctt_val", 60}}), Kind::gcode, "SET_CTT TARGET=60.0",
            [](PrinterState& s) {
                with_chamber(s);
                s.config.has_set_ctt = true;
            }},
        Row{print_command("set_ctt", {{"ctt_val", 60}}), Kind::gcode, "SET_HEATER_TEMPERATURE HEATER=chamber_heater TARGET=60.0",
            with_chamber},
        Row{extrude(0, -10), Kind::gcode, extrusion},
        Row{extrude(0, -10), Kind::gcode, extrusion, [](PrinterState& s) { job(s, "paused"); }},
        Row{print_command("motors_off"), Kind::gcode, "M84"},
        Row{print_command("set_bed_temp", {{"temp", 60}}), Kind::gcode, "SET_HEATER_TEMPERATURE HEATER=heater_bed TARGET=60"},
        Row{print_command("set_nozzle_temp", {{"extruder_index", 1}, {"target_temp", 210}}), Kind::gcode,
            "SET_HEATER_TEMPERATURE HEATER=extruder4 TARGET=210", [](PrinterState& s) { s = toolchanger(); }},
        Row{print_command("set_nozzle_temp", {{"target_temp", 215.5}}), Kind::gcode,
            "SET_HEATER_TEMPERATURE HEATER=extruder TARGET=215.5"},
        Row{print_command("set_nozzle_temp", {{"extruder_index", 0}, {"target_temp", 210}}), Kind::gcode,
            "SET_HEATER_TEMPERATURE HEATER=extruder TARGET=210", [](PrinterState& s) { s.config = {}; }},
        Row{select(1), Kind::gcode, "T4", [](PrinterState& s) { s = toolchanger(); }},
        Row{select(1), Kind::gcode, "T4",
            [](PrinterState& s) {
                s = toolchanger();
                job(s, "paused");
            }},
        Row{print_command("gcode_line", {{"param", "G28\n"}}), Kind::gcode, "G28\n"},
        Row{print_command("pause"), Kind::print_action, "pause"},
        Row{print_command("resume"), Kind::print_action, "resume"},
        Row{print_command("stop"), Kind::print_action, "cancel"},
        Row{print_command("emergency_stop"), Kind::emergency_stop, ""},
        Row{print_command("clean_print_error"), Kind::dismiss_error, ""},
        Row{{{"system", {{"command", "uiop"}, {"name", "print_error"}, {"action", "close"}}}}, Kind::dismiss_error, ""},
        Row{{{"system", {{"command", "uiop"}, {"name", "print_error"}, {"action", "open"}}}}, Kind::done, ""},
        Row{{{"system", {{"command", "uiop"}}}}, Kind::done, ""},
        Row{led("chamber_light", "on"), Kind::gcode, "SET_PIN PIN=caselight VALUE=1", with_light},
        Row{led("chamber_light", "flashing"), Kind::gcode, "SET_PIN PIN=caselight VALUE=1", with_light},
        Row{led("chamber_light", "on"), Kind::done, "",
            [](PrinterState& s) {
                with_light(s);
                s.light_on = true;
            }},
        Row{{{"pushing", {{"command", "pushall"}}}}, Kind::report, ""},
        Row{{{"pushing", {{"command", "start"}}}}, Kind::done, ""},
        Row{{{"info", {{"command", "get_version"}}}}, Kind::version, ""},
        Row{{{"info", {{"command", "get_capabilities"}}}}, Kind::capabilities, ""},
        Row{{{"system", {{"command", "get_access_code"}}}}, Kind::access_code, ""},
        Row{print_command("home"), Kind::unsupported, ""},
        Row{print_command("ams_change_filament"), Kind::unsupported, ""},
        Row{{{"camera", {{"command", "ipcam_timelapse"}}}}, Kind::unsupported, ""});

    CAPTURE(row.request.dump());
    PrinterState state = printer();
    row.setup(state);
    const Action action = command(state, row.request);
    CHECK(action.kind == row.kind);
    CHECK(action.script == row.script);
}

TEST_CASE("What a command leaves behind", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    with_chamber(state);
    with_light(state);

    CHECK(command(state, extrude(0, 5)).recover == "RESTORE_GCODE_STATE NAME=orca_extrude");
    CHECK(command(state, print_command("motors_off")).recover.empty());
    CHECK(command(state, print_command("set_ctt", {{"ctt_val", 40}})).refused_result == -1);
    CHECK(command(state, print_command("motors_off")).refused_result == -4);
    CHECK(command(state, led("chamber_light", "on")).light_on == true);
    CHECK_FALSE(command(state, print_command("motors_off")).light_on);
    state.light_on = true;
    CHECK(command(state, led("chamber_light", "off")).light_on == false);

    // A light Klipper reports is what Klipper says it is, and it is set again even when it looks set already
    state.objects["output_pin caselight"] = {{"value", 1.0}};
    for (const char* mode : {"on", "off"}) {
        CAPTURE(mode);
        CHECK(command(state, led("chamber_light", mode)).kind == Action::Kind::gcode);
        CHECK_FALSE(command(state, led("chamber_light", mode)).light_on.has_value());
    }
}

TEST_CASE("A command the printer cannot take now is refused with a reason", "[MoonrakerOpcp]")
{
    struct Row {
        const char* why;
        json        request;
        void (*setup)(PrinterState&) = [](PrinterState&) {};
    };
    const auto running = [](PrinterState& s) { job(s, "printing"); };
    const auto paused  = [](PrinterState& s) { job(s, "paused"); };
    const auto two     = [](PrinterState& s) { s = toolchanger(); };
    const auto sixteen = [](PrinterState& s) { s = printer(16); };

    const Row row = GENERATE_COPY(
        Row{"extruding while printing", extrude(0, 10), running},
        Row{"extruding on a tool that is not current", extrude(1, 10), two},
        Row{"extruding with the current tool unknown", extrude(0, 10),
            [](PrinterState& s) {
                s = toolchanger();
                s.objects.erase("toolhead");
            }},
        Row{"extruding on a tool it lacks", extrude(1, 10)},
        Row{"extruding cold", extrude(0, 10), [](PrinterState& s) { s.objects["extruder"]["can_extrude"] = false; }},
        Row{"extruding too far", extrude(0, 51)},
        Row{"retracting too far", extrude(0, -51)},
        Row{"a length that is no number", extrude(0, std::numeric_limits<double>::quiet_NaN())},
        Row{"a switch while printing", select(1),
            [](PrinterState& s) {
                s = toolchanger();
                job(s, "printing");
            }},
        Row{"a tool out of range", select(5), two},
        Row{"a negative tool", select(-1), two},
        Row{"a switch with one tool", select(0)},
        Row{"a switch with 16 tools", select(0), sixteen},
        Row{"a target for tool 1 of 16",
            print_command("set_nozzle_temp", {{"extruder_index", 1}, {"target_temp", 200}}), sixteen},
        Row{"a target for a tool it lacks", print_command("set_nozzle_temp", {{"extruder_index", 1}, {"target_temp", 200}})},
        Row{"a target for tool 1 with no config",
            print_command("set_nozzle_temp", {{"extruder_index", 1}, {"target_temp", 200}}), [](PrinterState& s) { s.config = {}; }},
        Row{"a nozzle above its maximum", print_command("set_nozzle_temp", {{"target_temp", 271}})},
        Row{"a negative bed target", print_command("set_bed_temp", {{"temp", -1}})},
        Row{"a bed above its maximum", print_command("set_bed_temp", {{"temp", 111}})},
        Row{"a bed target without end", print_command("set_bed_temp", {{"temp", std::numeric_limits<double>::infinity()}})},
        Row{"motors off while printing", print_command("motors_off"), running},
        Row{"motors off in a pause", print_command("motors_off"), paused},
        Row{"a part fan it lacks", fan(1, 50)},
        Row{"a part fan with the current tool unknown", fan(1, 50),
            [](PrinterState& s) {
                s = toolchanger();
                s.objects.erase("toolhead");
                s.config.tools[0].part_fan = "fan_generic e0_fan";
            }},
        Row{"an auxiliary fan it lacks", fan(2, 50)},
        Row{"a fan number that is none", fan(4, 50)},
        Row{"a speed over 100", fan(1, 101), [](PrinterState& s) { s.config.has_m106 = true; }},
        Row{"a negative speed", fan(1, -1), [](PrinterState& s) { s.config.has_m106 = true; }},
        Row{"a chamber without a heater", print_command("set_ctt", {{"ctt_val", 40}})},
        Row{"a chamber above its maximum", print_command("set_ctt", {{"ctt_val", 66}}), with_chamber},
        Row{"a speed level that is none", print_command("print_speed", {{"param", "5"}})},
        Row{"a printer without a light", led("chamber_light", "off")},
        Row{"a light it does not list", led("chamber_light2", "on"), with_light});

    CAPTURE(row.why);
    PrinterState state = printer();
    row.setup(state);
    const Action action = command(state, row.request);
    CHECK(action.kind == Action::Kind::refuse);
    CHECK_FALSE(action.reason.empty());
    CHECK(action.reason != "unsupported command");
    CHECK(action.script.empty());
}

TEST_CASE("A light the printer lacks is refused by its name", "[MoonrakerOpcp]")
{
    PrinterState state = printer();
    CHECK(command(state, led("chamber_light", "on")).reason == "no light on chamber_light");
    with_light(state);
    CHECK(command(state, led("work_light", "on")).reason == "no light on work_light");
}

TEST_CASE("Fields of the wrong type are invalid", "[MoonrakerOpcp]")
{
    const json request = GENERATE(print_command("gcode_line"), print_command("gcode_line", {{"param", 1}}),
                                  print_command("select_extruder", {{"extruder_index", "1"}}),
                                  print_command("set_fan", {{"fan_index", 1}}), print_command("set_fan", {{"speed", 50}}),
                                  print_command("print_speed", {{"param", 2}}), print_command("set_ctt"),
                                  print_command("set_bed_temp", {{"temp", "60"}}), print_command("set_nozzle_temp"),
                                  print_command("set_nozzle_temp", {{"extruder_index", 0.5}, {"target_temp", 200}}),
                                  print_command("set_extrusion_length", {{"length", 10}}),
                                  print_command("set_extrusion_length", {{"extruder_index", 0}}),
                                  json({{"system", {{"command", "ledctrl"}, {"led_node", "chamber_light"}}}}),
                                  json({{"print", {{"command", 5}}}}), json::object(), json("pause"), json(nullptr));
    CAPTURE(request.dump());
    CHECK(command(printer(), request).kind == Action::Kind::invalid);
}

TEST_CASE("Names that are not plain never reach G-code", "[MoonrakerOpcp]")
{
    PrinterState state          = printer();
    state.config.aux_fan        = GENERATE("fan_generic aux fan;M112", "output_pin aux\nM112");
    state.config.chamber_heater = "heater_generic chamber heater";

    CHECK(command(state, fan(2, 50)).kind == Action::Kind::refuse);
    CHECK(command(state, print_command("set_ctt", {{"ctt_val", 40}})).kind == Action::Kind::refuse);
}

TEST_CASE("What the agent offers and what it does agree", "[MoonrakerOpcp]")
{
    const std::set<std::string> listed = {
        "print.set_fan", "print.print_speed", "print.set_ctt", "print.set_extrusion_length", "print.motors_off",
        "print.set_bed_temp", "print.set_nozzle_temp", "print.select_extruder", "print.gcode_line", "print.pause",
        "print.resume", "print.stop", "print.emergency_stop", "print.clean_print_error", "system.uiop", "system.ledctrl",
        "system.get_access_code", "pushing.pushall", "pushing.start", "info.get_version", "info.get_capabilities"};
    const std::set<std::string> others = {"print.home", "print.ams_change_filament", "camera.ipcam_timelapse", "pushing.stop",
                                          "system.set_fan", "set_fan", ""};
    std::set<std::string> names = listed;
    names.insert(others.begin(), others.end());

    for (const std::string& name : names) {
        CAPTURE(name);
        const size_t dot     = name.find('.');
        const json   request = {{name.substr(0, dot), {{"command", name.substr(dot + 1)}}}};
        CHECK(supports_command(name) == (listed.count(name) != 0));
        CHECK(supports_command(name) == (command(printer(), request).kind != Action::Kind::unsupported));
    }
}
