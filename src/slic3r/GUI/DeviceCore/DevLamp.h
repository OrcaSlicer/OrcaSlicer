#pragma once

#include <string>

namespace Slic3r
{

    class MachineObject;
    class DevLamp
    {
    public:
        DevLamp(MachineObject* obj) : m_owner(obj) {};

    public:
        enum LIGHT_EFFECT
        {
            LIGHT_EFFECT_ON,
            LIGHT_EFFECT_OFF,
            LIGHT_EFFECT_FLASHING,
            LIGHT_EFFECT_UNKOWN,
        };

    public:
        void SetChamberLight(const std::string& status);
        void SetChamberLight(LIGHT_EFFECT effect) { m_chamber_light = effect; }
        bool IsChamberLightOn() const { return m_chamber_light == LIGHT_EFFECT_ON || m_chamber_light == LIGHT_EFFECT_FLASHING; }

        // Whether an OPCP printer's latest lights_report lists its chamber light, which the Device tab
        // then offers to switch; false until a report lists it.
        void SetChamberLightListed(bool listed) { m_chamber_light_listed = listed; }
        bool IsChamberLightListed() const { return m_chamber_light_listed; }
        // Whether that report lists chamber_light2, which the lamp switch then sets with chamber_light.
        void SetChamberLight2Listed(bool listed) { m_chamber_light2_listed = listed; }
        bool IsChamberLight2Listed() const { return m_chamber_light2_listed; }
        // Whether that report lists toolhead_light or work_light, which the lamp switch also sets
        // (OPCP 05, system.ledctrl lists all four nodes).
        void SetToolheadLightListed(bool listed) { m_toolhead_light_listed = listed; }
        void SetWorkLightListed(bool listed) { m_work_light_listed = listed; }

        void SetLampCloseRecheck(bool enable) { m_lamp_close_recheck = enable;};
        bool HasLampCloseRecheck() const { return m_lamp_close_recheck; }

    public:
        void CtrlSetChamberLight(LIGHT_EFFECT effect);

    private:
        int command_set_light(const std::string& node, LIGHT_EFFECT effect, int on_time = 500, int off_time = 500, int loops = 1, int interval = 1000);

    private:
        MachineObject* m_owner = nullptr;

        bool m_lamp_close_recheck = false;
        LIGHT_EFFECT m_chamber_light = LIGHT_EFFECT_UNKOWN;
        bool m_chamber_light_listed = false;
        bool m_chamber_light2_listed = false;
        bool m_toolhead_light_listed = false;
        bool m_work_light_listed = false;
    };
}