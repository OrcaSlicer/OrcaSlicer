#include "DevFilamentBoxHeater.h"

#include <nlohmann/json.hpp>

#include <vector>

namespace Slic3r
{

std::vector<DevFilamentBoxHeater> DevFilamentBoxHeater::Parse(const nlohmann::json& print_json)
{
    std::vector<DevFilamentBoxHeater> heaters;
    if (!print_json.is_object() || !print_json.contains("filament_box_heaters") || !print_json["filament_box_heaters"].is_array())
        return heaters;
    for (const nlohmann::json& item : print_json["filament_box_heaters"]) {
        const auto integer = [&item](const char* key) { return item.contains(key) && item[key].is_number_integer(); };
        if (integer("id") && item["id"].get<int>() >= 0 && integer("temp") && integer("target") && integer("max"))
            heaters.push_back({item["id"].get<int>(), item["temp"].get<int>(), item["target"].get<int>(), item["max"].get<int>()});
    }
    return heaters;
}

} // namespace Slic3r
