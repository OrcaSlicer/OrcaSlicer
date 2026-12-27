#pragma once

#include <nlohmann/json.hpp>

#include <optional>

namespace Slic3r
{

// Orca: the heater of a filament box that a printer agent other than Bambu's reports (a Qidi Box), from the status
// report's "filament_box_heater". Its target is set directly, like the bed's, unlike an AMS drying program.
struct DevFilamentBoxHeater
{
    int cur_temp    = 0;
    int target_temp = 0;
    int max_temp    = 0; // the highest target the box takes

    // Empty when the report has no such heater
    static std::optional<DevFilamentBoxHeater> Parse(const nlohmann::json& print_json);
};

} // namespace Slic3r
