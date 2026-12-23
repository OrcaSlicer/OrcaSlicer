#pragma once
#include <nlohmann/json.hpp>

namespace Slic3r {

class MachineObject;

class DevBed
{
public:
    DevBed(MachineObject *obj) : bed_temp(0.0f), bed_temp_target(0.0f) {}

    float GetBedTemp() { return bed_temp; };
    float GetBedTempTarget() { return bed_temp_target; };

public:

    static void ParseOpcp(const nlohmann::json &print_json, DevBed *system);

private:

    float bed_temp;
    float bed_temp_target;
};

} // namespace Slic3r