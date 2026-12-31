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

#include <vector>

#include <wx/timer.h>

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilamentBoxHeater.h"

#include <nlohmann/json.hpp>

using json = nlohmann::json;
using namespace Slic3r;

// An extruder status from a Bambu Lab H3C. Its entry has no filam_bak.
TEST_CASE("An extruder status without filam_bak is read with no filament backup", "[DevExtderSystem][H3C]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json extruder = json::parse(R"({
        "state": 1,
        "info": [
            { "hnow": 0, "hpre": 0, "htar": 0, "id": 0, "info": 1547, "snow": 8192, "spre": 8192,
              "star": 8192, "stat": 393984, "temp": 162, "z_bias": 0.0 }
        ]
    })");
    REQUIRE(ExtderSystemParser::ParseOpcp(extruder, obj.GetExtderSystem()));

    const std::vector<DevExtder>& extruders = obj.GetExtderSystem()->GetExtruders();
    REQUIRE(extruders.size() == 1);
    CHECK_FALSE(extruders[0].HasFilamBackup());
    CHECK(extruders[0].GetCurrentTemp() == 162);
}

// OPCP 1.1 makes filam_bak empty-only: refill candidates come from ams.backup_groups, so a
// non-empty legacy backup list is rejected and the previous tools stay in place.
TEST_CASE("An extruder status with a non-empty filam_bak is rejected", "[DevExtderSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json extruder = json::parse(R"({
        "state": 1,
        "info": [
            { "filam_bak": [1, 2], "hnow": 0, "id": 0, "info": 1547, "snow": 8192, "spre": 8192,
              "star": 8192, "stat": 393984, "temp": 162 }
        ]
    })");
    REQUIRE_FALSE(ExtderSystemParser::ParseOpcp(extruder, obj.GetExtderSystem()));

    const std::vector<DevExtder>& extruders = obj.GetExtderSystem()->GetExtruders();
    REQUIRE(extruders.size() == 1);
    CHECK_FALSE(extruders[0].HasFilamBackup());
}

TEST_CASE("A printer agent's filament box heaters are read from the status report", "[DevFilamentBoxHeater]")
{
    const auto parse = [](const char* print) { return DevFilamentBoxHeater::Parse(json::parse(print)); };

    // An entry of the wrong shape is left out, without its neighbours
    const auto heaters = parse(R"({"filament_box_heaters": [
        {"id": 0, "temp": 27, "target": 50, "max": 65}, {"id": 1, "temp": 27, "target": 50}, 3,
        {"id": -1, "temp": 32, "target": 0, "max": 60},
        {"id": 2, "temp": 30, "target": 0, "max": 70}]})");
    REQUIRE(heaters.size() == 2);
    CHECK(heaters[0].id == 0);
    CHECK(heaters[0].cur_temp == 27);
    CHECK(heaters[0].target_temp == 50);
    CHECK(heaters[0].max_temp == 65);
    CHECK(heaters[1].id == 2);
    CHECK(heaters[1].max_temp == 70);

    // No report, or not a list, so the Device tab shows no control
    CHECK(parse("{}").empty());
    CHECK(parse(R"({"filament_box_heaters": 3})").empty());
    CHECK(parse(R"({"filament_box_heaters": {"id": 0, "temp": 27, "target": 50, "max": 65}})").empty());
}

TEST_CASE("A printer agent's toolheads are read from the status report", "[DevExtderSystem][Toolheads]")
{
    const json print = {{"toolheads",
                         {{"active", 2},
                          {"switch_state", ES_SWITCHING},
                          {"list", {{{"id", 0}, {"temp", 160}, {"target", 160}}, {{"id", 2}, {"temp", 248}, {"target", 250}}, {{"temp", 1}}}}}}};
    const DevAgentToolheads toolheads = DevAgentToolheads::Parse(print);
    REQUIRE(toolheads.list.size() == 2); // the entry without an id is skipped
    CHECK(toolheads.list[1].id == 2);
    CHECK(toolheads.list[1].cur_temp == 248);
    CHECK(toolheads.list[1].target_temp == 250);
    CHECK(toolheads.active_id == 2);
    CHECK(toolheads.switch_state == ES_SWITCHING);

    // No report, or one of the wrong shape
    CHECK(DevAgentToolheads::Parse(json::object()).list.empty());
    CHECK(DevAgentToolheads::Parse({{"toolheads", 3}}).list.empty());
    CHECK(DevAgentToolheads::Parse({{"toolheads", {{"list", {{{"id", 0}}}}, {"switch_state", 9}}}}).switch_state == ES_IDLE);

    // When the toolhead the PC asked for is released
    DevAgentToolheads idle = toolheads, switching = toolheads, failed = toolheads, moved = toolheads;
    idle.switch_state   = ES_IDLE;
    failed.switch_state = ES_SWITCHING_FAILED;
    moved.active_id     = 0;
    CHECK(DevAgentToolheads::SwitchEnded(switching, idle));
    CHECK(DevAgentToolheads::SwitchEnded(idle, failed));
    CHECK(DevAgentToolheads::SwitchEnded(switching, moved));
    CHECK_FALSE(DevAgentToolheads::SwitchEnded(idle, idle));
    CHECK_FALSE(DevAgentToolheads::SwitchEnded(switching, switching));
}
