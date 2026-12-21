#include "DevExtensionTool.h"

#include <memory>
#include <map>
#include <nlohmann/json.hpp>

namespace Slic3r
{

DevExtensionTool::DevExtensionTool(MachineObject* obj) : m_owner(obj)
{
    m_mount_3dp = MOUNT_NOT_MOUNTED;
    m_calib = CALIB_NONE;
    m_tool_type = TOOL_TYPE_EMPTY;
}

void DevExtensionToolParser::ParseV2_0(const nlohmann::json& extension_tool_json, std::weak_ptr<DevExtensionTool> extension_tool)
{
    auto ext_tool = extension_tool.lock();
    if (!ext_tool || !extension_tool_json.is_object())
        return;

    bool has_mount_3d = false;
    DevExtensionTool::MountState mount_3d = ext_tool->m_mount_3dp;
    if (const auto it = extension_tool_json.find("mount_3d"); it != extension_tool_json.end()) {
        if (!it->is_number_integer())
            return;
        try {
            const long long value = it->get<long long>();
            if (value < 0 || value > 3)
                return;
            mount_3d = static_cast<DevExtensionTool::MountState>(value);
        } catch (...) {
            return;
        }
        has_mount_3d = true;
    }

    bool has_calib = false;
    DevExtensionTool::CalibState calib = ext_tool->m_calib;
    if (const auto it = extension_tool_json.find("calib"); it != extension_tool_json.end()) {
        if (!it->is_number_integer())
            return;
        try {
            const long long value = it->get<long long>();
            if (value < 0 || value > 2)
                return;
            calib = static_cast<DevExtensionTool::CalibState>(value);
        } catch (...) {
            return;
        }
        has_calib = true;
    }

    std::string type_str;
    if (const auto it = extension_tool_json.find("type"); it != extension_tool_json.end()) {
        if (!it->is_string())
            return;
        type_str = it->get<std::string>();
    }

    if (has_mount_3d)
        ext_tool->m_mount_3dp = mount_3d;
    if (has_calib)
        ext_tool->m_calib = calib;

    static std::map<std::string, DevExtensionTool::ToolType> s_type_map = {
        {"CP00", DevExtensionTool::TOOL_TYPE_CUT_CP00},
        {"LB00", DevExtensionTool::TOOL_TYPE_LASER_LB00},
        {"F000", DevExtensionTool::TOOL_TYPE_FAN_F000}
    };
    auto iter = s_type_map.find(type_str);
    ext_tool->m_tool_type = iter != s_type_map.end() ? iter->second : DevExtensionTool::TOOL_TYPE_EMPTY;
}

}