#pragma once

// Status reports of Bambu printers in Bambu's own format, with only the fields the tests need.

#include <map>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace Slic3r::test {

// The printer model and the `print` object of its report.
//  - The low four bits of a unit's `info` are its kind: 1 AMS, 2 AMS Lite, 3 AMS 2, 4 AMS HT, 5 mixed AMS Lite.
//  - Only the newer printers send `cfg`, `fun`, `aux` and `stat`.
//  - The A1, P1S and A2L send a `chamber_temper` although they have no sensor.
inline nlohmann::json bambu_report(const std::string& name)
{
    static const std::map<std::string, const char*> reports{
        {"bambu-a1-ams-lite", R"({"printer_type": "N2S", "print": {
            "command": "push_status", "msg": 0, "chamber_temper": 5,
            "nozzle_type": "stainless_steel", "nozzle_diameter": "0.4", "flag3": 0,
            "ams": {"ams": [{"id": "0", "info": "2", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]}]},
            "vt_tray": {"id": "254"}
        }})"},
        {"bambu-p1s-ams", R"({"printer_type": "C12", "print": {
            "command": "push_status", "msg": 0, "chamber_temper": 5,
            "nozzle_type": "stainless_steel", "nozzle_diameter": "0.4", "flag3": 0,
            "ams": {"ams": [{"id": "0", "info": "1", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]}]},
            "vt_tray": {"id": "254"}
        }})"},
        {"bambu-x1c-three-ams-and-ht", R"({"printer_type": "BL-P001", "print": {
            "command": "push_status", "msg": 0, "cfg": "0", "fun": "0", "aux": "0", "stat": "0",
            "ams": {"ams": [
                {"id": "0", "info": "1", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "1", "info": "1", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "2", "info": "3", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "128", "info": "4", "tray": [{"id": "0"}]}
            ]},
            "vir_slot": [{"id": "255"}],
            "device": {"extruder": {"state": 1, "info": [{"id": 0}]}, "ctc": {"info": {"temp": 25}}}
        }})"},
        // Its air duct has a fan but no modes to choose from.
        {"bambu-a2l-ams-lite-and-ht", R"({"printer_type": "N9", "print": {
            "command": "push_status", "msg": 0, "cfg": "0", "fun": "0", "aux": "0", "stat": "0", "chamber_temper": 5,
            "ams": {"ams": [
                {"id": "128", "info": "4", "tray": [{"id": "0"}]},
                {"id": "16", "info": "5", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]}
            ]},
            "vir_slot": [{"id": "255"}],
            "upgrade_state": {"consistency_request": false},
            "device": {
                "extruder": {"state": 1, "info": [{"id": 0}]},
                "airduct": {"parts": [{"id": 16, "func": 0, "state": 80}]}
            }
        }})"},
        // A full report without `msg`. The chamber's `temp` packs its target, 60, above its temperature, 48;
        // tool 0 has slot 0 of unit 128 loaded (`snow`, 128 << 8) and both tools have a nozzle mounted (bit 3 of `info`).
        // Cooling turns the recirculation fan, part 96, off.
        {"bambu-h2d-ams-and-ht", R"({"printer_type": "O1D", "print": {
            "command": "push_status", "cfg": "0", "fun": "0", "aux": "0", "stat": "0", "chamber_temper": 49,
            "gcode_state": "RUNNING", "mc_percent": 0, "mc_remaining_time": 115, "stg": [13, 4, 14], "stg_cur": 14,
            "xcam": {"printing_monitor": true, "halt_print_sensitivity": "medium", "first_layer_inspector": true},
            "ams": {"ams": [
                {"id": "0", "info": "1", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "128", "info": "4", "tray": [{"id": "0"}]}
            ]},
            "vir_slot": [{"id": "254"}, {"id": "255"}],
            "upgrade_state": {"consistency_request": false},
            "device": {
                "extruder": {"state": 2, "info": [{"id": 0, "info": 8, "snow": 32768}, {"id": 1, "info": 8, "snow": 65279}]},
                "nozzle": {"info": [{"id": 0, "type": "HS01", "diameter": 0.4}, {"id": 1, "type": "HH01", "diameter": 0.4}]},
                "ctc": {"info": {"temp": 3932208}},
                "airduct": {
                    "modeCur": 1,
                    "modeList": [
                        {"modeId": 0, "ctrl": [16, 32, 48], "off": [96]},
                        {"modeId": 1, "ctrl": [16], "off": [32, 48]},
                        {"modeId": 2, "ctrl": [48], "off": []}
                    ],
                    "parts": [
                        {"id": 16, "func": 0, "state": 0}, {"id": 32, "func": 1, "state": 0},
                        {"id": 48, "func": 2, "state": 0}, {"id": 96, "func": 3, "state": 100}
                    ]
                }
            }
        }})"},
        // Bit 46 of `fun` is the cooling filter, which `subMode` 0 turns off, and bit 4 of `fun2` air purification.
        {"bambu-h2c-four-ams-and-ht", R"({"printer_type": "O1C2", "print": {
            "command": "push_status", "msg": 0, "cfg": "0", "fun": "400000000000", "fun2": "10", "aux": "0", "stat": "0",
            "ams": {"ams": [
                {"id": "0", "info": "3", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "1", "info": "3", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "2", "info": "3", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "3", "info": "3", "tray": [{"id": "0"}, {"id": "1"}, {"id": "2"}, {"id": "3"}]},
                {"id": "128", "info": "4", "tray": [{"id": "0"}]}
            ]},
            "vir_slot": [{"id": "254"}, {"id": "255"}],
            "device": {
                "extruder": {"state": 2, "info": [{"id": 0}, {"id": 1}]},
                "airduct": {
                    "modeCur": 0, "subMode": 0,
                    "modeList": [
                        {"modeId": 0, "ctrl": [16, 32, 48], "off": [96]},
                        {"modeId": 1, "ctrl": [16], "off": [32, 48]},
                        {"modeId": 2, "ctrl": [48], "off": []}
                    ],
                    "parts": [
                        {"id": 16, "func": 0, "state": 0}, {"id": 32, "func": 1, "state": 0},
                        {"id": 48, "func": 2, "state": 0}, {"id": 96, "func": 4, "state": 0}
                    ]
                }
            }
        }})"},
    };
    const auto report = reports.find(name);
    if (report == reports.end())
        throw std::invalid_argument("no Bambu report named " + name);
    return nlohmann::json::parse(report->second);
}

} // namespace Slic3r::test
