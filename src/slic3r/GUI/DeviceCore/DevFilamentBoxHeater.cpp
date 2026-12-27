#include "DevFilamentBoxHeater.h"

#include <nlohmann/json.hpp>

#include <optional>

namespace Slic3r
{

std::optional<DevFilamentBoxHeater> DevFilamentBoxHeater::Parse(const nlohmann::json& print_json)
{
    if (!print_json.is_object() || !print_json.contains("filament_box_heater"))
        return std::nullopt;
    const nlohmann::json& report  = print_json["filament_box_heater"];
    const auto            integer = [&](const char* key) { return report.contains(key) && report[key].is_number_integer(); };
    if (!report.is_object() || !integer("temp") || !integer("target") || !integer("max"))
        return std::nullopt;
    return DevFilamentBoxHeater{report["temp"].get<int>(), report["target"].get<int>(), report["max"].get<int>()};
}

} // namespace Slic3r
