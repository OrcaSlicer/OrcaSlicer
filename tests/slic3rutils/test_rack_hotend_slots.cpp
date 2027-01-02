// Same include order as test_dev_extruder_system.cpp: Windows.h first on Windows, and wx/timer.h before
// DeviceManager.hpp.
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
#include <catch2/generators/catch_generators.hpp>

#include <map>
#include <string>
#include <vector>

#include <wx/timer.h>

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"

#include <nlohmann/json.hpp>

using json = nlohmann::json;
using namespace Slic3r;

namespace {

// The slots GetRackHotendSlots() gives a hotend, with whether each takes a place of its own.
std::map<DevAmsSlotId, bool> slots_of(const std::vector<DevNozzleSystem::RackHotendSlot> &slots, int addr_id)
{
    std::map<DevAmsSlotId, bool> found;
    for (const DevNozzleSystem::RackHotendSlot &slot : slots)
        if (slot.addr_id == addr_id)
            found[slot.slot] = slot.own_place;
    return found;
}

// A two-hotend rack as an H3C or P3C reports it, with its rack AMS (id 32 or 33, "info" as the printer sends it) and an
// external spool per hotend. Hotend 1 (address 0) prints from the rack AMS's slot 0. Hotend 2 (address 1) has nothing
// loaded, so its "snow" names no slot, unless hotend_2_snow gives one.
struct TwoHotendRack
{
    MachineObject obj{nullptr, nullptr, "test", "test_dev", "127.0.0.1"};

    TwoHotendRack(int rack_ams_id, const std::string &rack_ams_info, const json &extra_ams = json(), const json &bind_ams = json::array(),
                  int hotend_1_snow = -1, int hotend_2_snow = -1)
    {
        json device = json::parse(R"({
            "holder": { "info": 1, "info2": 16355, "pos": 2, "stat": 0 },
            "nozzle": {
                "exist": 196608, "hc": 511,
                "info": [
                    {"addr_id": 0, "id": 16, "diameter": 0.4, "type": "HS01", "stat": 160},
                    {"addr_id": 1, "id": 17, "diameter": 0.6, "type": "HH01", "stat": 0, "snow": 65279}
                ]
            }
        })");
        device["nozzle"]["info"][0]["snow"]     = hotend_1_snow >= 0 ? hotend_1_snow : (rack_ams_id << 8);
        if (hotend_2_snow >= 0) {
            device["nozzle"]["info"][1]["snow"] = hotend_2_snow;
            device["nozzle"]["info"][1]["stat"] = 160;
        }
        device["nozzle"]["info"][0]["bind_ams"] = bind_ams;
        device["nozzle"]["info"][1]["bind_ams"] = bind_ams;

        json print = json::parse(R"({ "ams": { "ams_exist_bits": "0", "tray_exist_bits": "0", "ams": [] } })");
        json rack_ams = json::parse(R"({"tray": [ {"id": "0"}, {"id": "1"} ]})");
        rack_ams["id"]   = std::to_string(rack_ams_id);
        rack_ams["info"] = rack_ams_info;
        print["ams"]["ams"].push_back(rack_ams);
        if (!extra_ams.is_null())
            print["ams"]["ams"].push_back(extra_ams);

        DevNozzleSystemParser::ParseV2_0(device, obj.GetNozzleSystem());
        DevFilaSystemParser::ParseV1_0(print, &obj, obj.GetFilaSystem().get(), false);
        obj.vt_slot = {obj.parse_vt_tray(json{{"id", "255"}}), obj.parse_vt_tray(json{{"id", "254"}})};
    }
};

// A 4-tray AMS (type 1) reporting extruder 0xE, as a unit added to a rack printer does.
json extra_ams_unit()
{
    return json::parse(R"({"id": "0", "info": "E01", "tray": [ {"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"} ]})");
}

} // namespace

// "info" is as an H3C sends it for its AMS 3H and a P3C for its AMS-3P, both with extruder 0.
TEST_CASE("Each rack hotend can print from its rack AMS lane and external spool, loaded or not", "[DevNozzleSystem][H3C][P3C]")
{
    const auto [ams_id, info] = GENERATE(table<int, std::string>({{32, "240002006"}, {33, "140001007"}}));
    CAPTURE(ams_id, info);
    TwoHotendRack rack(ams_id, info);

    const auto slots = rack.obj.GetNozzleSystem()->GetRackHotendSlots();
    CHECK(slots_of(slots, 0) == std::map<DevAmsSlotId, bool>{{{ams_id, 0}, false}, {{255, 0}, false}});
    // The hotend with nothing loaded still gets its lane.
    CHECK(slots_of(slots, 1) == std::map<DevAmsSlotId, bool>{{{ams_id, 1}, false}, {{254, 0}, false}});
}

TEST_CASE("A unit bound to two rack hotends gives its trays a place of their own on the first only", "[DevNozzleSystem][H3C]")
{
    // Hotend 1 prints from tray 2 of an extra AMS, and both hotends list that AMS in bind_ams.
    TwoHotendRack rack(32, "240002006", extra_ams_unit(), json::array({0}), 2);

    const auto slots    = rack.obj.GetNozzleSystem()->GetRackHotendSlots();
    const auto hotend_1 = slots_of(slots, 0);
    const auto hotend_2 = slots_of(slots, 1);
    for (int tray = 0; tray < 4; ++tray) {
        INFO("tray " << tray);
        REQUIRE(hotend_1.count({0, tray}) == 1);
        CHECK(hotend_1.at({0, tray}));
        REQUIRE(hotend_2.count({0, tray}) == 1);
        CHECK_FALSE(hotend_2.at({0, tray}));
    }
    // The rack lane and the external spool share the hotend's own place.
    CHECK_FALSE(hotend_1.at({32, 0}));
    CHECK_FALSE(hotend_1.at({255, 0}));
}

TEST_CASE("A slot's hotend is the one fed from it now when a unit is bound to two", "[DevNozzleSystem][H3C]")
{
    // Both hotends list the extra AMS in bind_ams, and hotend 2 prints from its tray 2.
    TwoHotendRack rack(32, "240002006", extra_ams_unit(), json::array({0}), -1, 2);
    const DevNozzleSystem* nozzle_sys = rack.obj.GetNozzleSystem();

    const auto [ams_id, slot_id, addr_id] = GENERATE(table<int, int, int>({
        {0, 2, 1},   // feeds hotend 2
        {0, 1, 0},   // feeds none, so the first hotend it is bound to
        {32, 0, 0},  // the rack AMS's lanes
        {32, 1, 1},
        {255, 0, 0}, // the external spools
        {254, 0, 1},
    }));
    CAPTURE(ams_id, slot_id);
    const auto hotend = nozzle_sys->GetNozzleByBindSlot({ams_id, slot_id});
    REQUIRE(hotend.has_value());
    CHECK(hotend->GetAddrId() == addr_id);
}
