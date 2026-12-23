#include "DevChamber.h"

#include "DevConfig.h"
#include "DevUtil.h"

#include <nlohmann/json.hpp>
#include "slic3r/GUI/DeviceManager.hpp"

using json = nlohmann::json;

namespace Slic3r {

bool DevChamber::HasChamber() const { return m_owner->GetConfig()->HasChamber(); }

bool DevChamber::SupportChamberTempDisplay() const { return m_owner->GetConfig()->SupportChamberTempDisplay();}

bool DevChamber::SupportChamberEdit() const { return m_owner->GetConfig()->SupportChamberEdit(); }

int DevChamber::GetChamberTempEditMin() const { return m_owner->GetConfig()->GetChamberTempEditMin(); }

int DevChamber::GetChamberTempEditMax() const { return m_owner->GetConfig()->GetChamberTempEditMax(); }

int DevChamber::GetChamberTempSwitchHeat() const { return m_owner->GetConfig()->GetChamberTempSwitchHeat(); }

void DevChamber::ParseOpcp(const json &print_json)
{
    DevJsonValParser::ParseVal(print_json, "chamber_temper", m_temp);
    DevJsonValParser::ParseVal(print_json, "ctt", m_temp_target);
}

} // namespace Slic3r