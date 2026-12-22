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

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <vector>

#include <wx/timer.h>

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"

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
    ExtderSystemParser::ParseV2_0(extruder, obj.GetExtderSystem());

    const std::vector<DevExtder>& extruders = obj.GetExtderSystem()->GetExtruders();
    REQUIRE(extruders.size() == 1);
    CHECK_FALSE(extruders[0].HasFilamBackup());
    CHECK(extruders[0].GetCurrentTemp() == 162);
}

TEST_CASE("An extruder status with filam_bak keeps its backup slots", "[DevExtderSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json extruder = json::parse(R"({
        "state": 1,
        "info": [
            { "filam_bak": [1, 2], "hnow": 0, "id": 0, "info": 1547, "snow": 8192, "spre": 8192,
              "star": 8192, "stat": 393984, "temp": 162 }
        ]
    })");
    ExtderSystemParser::ParseV2_0(extruder, obj.GetExtderSystem());

    const std::vector<DevExtder>& extruders = obj.GetExtderSystem()->GetExtruders();
    REQUIRE(extruders.size() == 1);
    CHECK(extruders[0].GetFilamBackup() == std::vector<int>{1, 2});
}

namespace {
// The state word of an extruder report: count in bits 0-3, current in 4-7, target in 8-11, switch state in 12-14
int extruder_state(int count, int current, int target, DevExtderSwitchState switch_state)
{
    return count | (current << 4) | (target << 8) | (static_cast<int>(switch_state) << 12);
}

json five_extruders(int current, int target, DevExtderSwitchState switch_state)
{
    json report = {{"state", extruder_state(5, current, target, switch_state)}, {"info", json::array()}};
    for (int i = 0; i < 5; ++i) {
        const int cur = 20 + i, tar = 200 + 10 * i;
        report["info"].push_back(
            {{"id", i}, {"info", 1 << 3}, {"temp", (tar << 16) | cur}, {"spre", 0}, {"snow", 0}, {"star", 0}, {"stat", 0}, {"hnow", i}});
    }
    return report;
}
} // namespace

TEST_CASE("Five extruders are read with each one's temperatures", "[DevExtderSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    ExtderSystemParser::ParseV2_0(five_extruders(3, 3, ES_IDLE), obj.GetExtderSystem());

    const DevExtderSystem* system = obj.GetExtderSystem();
    REQUIRE(system->GetTotalExtderCount() == 5);
    CHECK(system->GetCurrentExtderId() == 3);
    for (int i = 0; i < 5; ++i) {
        CAPTURE(i);
        CHECK(system->GetNozzleTempCurrent(i) == 20 + i);
        CHECK(system->GetNozzleTempTarget(i) == 200 + 10 * i);
    }
}

TEST_CASE("The extruder the PC asked for is released once the switch ends", "[DevExtderSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    ExtderSystemParser::ParseV2_0(five_extruders(1, 1, ES_IDLE), obj.GetExtderSystem());

    SECTION("A switch that ends on another extruder")
    {
        obj.targ_nozzle_id_from_pc = 4;
        ExtderSystemParser::ParseV2_0(five_extruders(1, 4, ES_SWITCHING), obj.GetExtderSystem());
        CHECK(obj.targ_nozzle_id_from_pc == 4);
        ExtderSystemParser::ParseV2_0(five_extruders(4, 4, ES_IDLE), obj.GetExtderSystem());
        CHECK(obj.targ_nozzle_id_from_pc == INVALID_EXTRUDER_ID);
    }
    SECTION("A switch to the extruder already in use")
    {
        obj.targ_nozzle_id_from_pc = 1;
        ExtderSystemParser::ParseV2_0(five_extruders(1, 1, ES_SWITCHING), obj.GetExtderSystem());
        CHECK(obj.targ_nozzle_id_from_pc == 1);
        ExtderSystemParser::ParseV2_0(five_extruders(1, 1, ES_IDLE), obj.GetExtderSystem());
        CHECK(obj.targ_nozzle_id_from_pc == INVALID_EXTRUDER_ID);
    }
    SECTION("A switch that fails, on the first report that says so")
    {
        obj.targ_nozzle_id_from_pc = 2;
        ExtderSystemParser::ParseV2_0(five_extruders(1, 2, ES_SWITCHING_FAILED), obj.GetExtderSystem());
        CHECK(obj.targ_nozzle_id_from_pc == INVALID_EXTRUDER_ID);
    }
    SECTION("A report while nothing switches keeps the request")
    {
        obj.targ_nozzle_id_from_pc = 2;
        ExtderSystemParser::ParseV2_0(five_extruders(1, 1, ES_IDLE), obj.GetExtderSystem());
        CHECK(obj.targ_nozzle_id_from_pc == 2);
    }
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
