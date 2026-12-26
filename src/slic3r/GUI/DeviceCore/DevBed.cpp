#include "DevBed.h"
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace Slic3r {

void DevBed::ParseOpcp(const json &print_json, DevBed *system)
{
    if (print_json.contains("bed_temper")) {
        if (print_json["bed_temper"].is_number()) { system->bed_temp = print_json["bed_temper"].get<float>(); }
    }
    if (print_json.contains("bed_target_temper")) {
        if (print_json["bed_target_temper"].is_number()) { system->bed_temp_target = print_json["bed_target_temper"].get<float>(); }
    }
}

} // namespace Slic3r