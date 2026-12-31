#include "DevUpgrade.h"

#include <nlohmann/json.hpp>
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"

using json = nlohmann::json;

namespace Slic3r {

int DevUpgrade::CtrlUpgradeConfirm()
{
    json j = OPCP::upgrade::upgrade_confirm(MachineObject::m_sequence_id++);
    return m_owner->publish_json(j);
}

int DevUpgrade::CtrlUpgradeConsistencyConfirm()
{
    json j = OPCP::upgrade::consistency_confirm(MachineObject::m_sequence_id++);
    return m_owner->publish_json(j);
}

} // namespace Slic3r
