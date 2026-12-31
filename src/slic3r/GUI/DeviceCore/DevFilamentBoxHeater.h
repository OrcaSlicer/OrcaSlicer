#pragma once

#include <nlohmann/json.hpp>

#include <vector>

namespace Slic3r
{

// Orca: the heater of a filament box, from the OPCP status field "filament_box_heaters". Its target is set
// directly, like the bed's, unlike an AMS drying program.
struct DevFilamentBoxHeater
{
    int id          = 0; // the agent's id for it, sent back with a target
    int cur_temp    = 0;
    int target_temp = 0;
    int max_temp    = 0; // the highest target the box takes

    // The reported heaters, without those that miss a field
    static std::vector<DevFilamentBoxHeater> Parse(const nlohmann::json& print_json);
};

} // namespace Slic3r
