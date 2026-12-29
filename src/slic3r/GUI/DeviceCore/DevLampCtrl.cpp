#include <nlohmann/json.hpp>
#include <string>
#include "DevLamp.h"

// TODO: remove this include
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"

using namespace nlohmann;

namespace Slic3r
{


static std::string _light_effect_str(DevLamp::LIGHT_EFFECT effect)
{
    switch (effect)
    {
    case Slic3r::DevLamp::LIGHT_EFFECT_ON:
        return "on";
    case Slic3r::DevLamp::LIGHT_EFFECT_OFF:
        return "off";
    case Slic3r::DevLamp::LIGHT_EFFECT_FLASHING:
        return "flashing";
    default:
        return "unknown";
    }
    return "unknown";
}

void DevLamp::CtrlSetChamberLight(LIGHT_EFFECT effect)
{
    command_set_light("chamber_light", effect);
    // The printer's other lights go with the first.
    static const char* const s_other_lights[] = {"chamber_light2", "toolhead_light", "work_light"};
    for (const char* node : s_other_lights)
        if (m_listed_lights.count(node) != 0)
            command_set_light(node, effect);
}

int DevLamp::command_set_light(const std::string& node, LIGHT_EFFECT effect, int on_time, int off_time, int loops, int interval)
{
    json j = OPCP::system::ledctrl(MachineObject::m_sequence_id++, node, _light_effect_str(effect), on_time, off_time, loops, interval);
    return m_owner->publish_json(j);
}

}