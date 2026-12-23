#include "DevExtensionTool.h"

#include <memory>
#include <string>
#include <nlohmann/json.hpp>

namespace Slic3r
{

DevExtensionTool::DevExtensionTool(MachineObject* obj) : m_owner(obj)
{
    m_mount_3dp = MOUNT_NOT_MOUNTED;
    m_calib = CALIB_NONE;
    m_tool_type = TOOL_TYPE_EMPTY;
}

void DevExtensionToolParser::ParseOpcp(const nlohmann::json& extension_modules, std::weak_ptr<DevExtensionTool> extension_tool)
{
    auto ext_tool = extension_tool.lock();
    if (!ext_tool || !extension_modules.is_array())
        return;
    ext_tool->m_mount_3dp = DevExtensionTool::MOUNT_NOT_MOUNTED;
    ext_tool->m_calib     = DevExtensionTool::CALIB_NONE;
    ext_tool->m_tool_type = DevExtensionTool::TOOL_TYPE_EMPTY;

    const nlohmann::json* selected = nullptr;
    for (const auto& module : extension_modules) {
        if (!module.is_object())
            continue;
        if (selected == nullptr)
            selected = &module;
        const auto kind_it = module.find("kind");
        if (kind_it != module.end() && kind_it->is_string() &&
            kind_it->get_ref<const std::string&>() != "other") {
            selected = &module;
            break;
        }
    }
    if (selected == nullptr)
        return;
    const nlohmann::json& module = *selected;

    const auto type_from = [&module](const char* key) -> DevExtensionTool::ToolType {
        const auto it = module.find(key);
        if (it == module.end() || !it->is_string())
            return DevExtensionTool::TOOL_TYPE_EMPTY;
        const std::string& value = it->get_ref<const std::string&>();
        if (value == "cutter" || value == "CP00")
            return DevExtensionTool::TOOL_TYPE_CUT_CP00;
        if (value == "laser" || value == "LB00")
            return DevExtensionTool::TOOL_TYPE_LASER_LB00;
        if (value == "fan" || value == "F000")
            return DevExtensionTool::TOOL_TYPE_FAN_F000;
        return DevExtensionTool::TOOL_TYPE_EMPTY;
    };
    ext_tool->m_tool_type = type_from("kind");
    if (ext_tool->m_tool_type == DevExtensionTool::TOOL_TYPE_EMPTY)
        ext_tool->m_tool_type = type_from("model");

    if (const auto it = module.find("mount_state"); it != module.end() && it->is_string()) {
        const std::string& state = it->get_ref<const std::string&>();
        if (state == "not_mounted")
            ext_tool->m_mount_3dp = DevExtensionTool::MOUNT_NOT_MOUNTED;
        else if (state == "mounted")
            ext_tool->m_mount_3dp = DevExtensionTool::MOUNT_MOUNTED;
        else if (state == "missing_module")
            ext_tool->m_mount_3dp = DevExtensionTool::MOUNT_NO_MODULE;
        else if (state == "missing_cable")
            ext_tool->m_mount_3dp = DevExtensionTool::MOUNT_NO_CABLE;
    }
    if (const auto it = module.find("calibration_state"); it != module.end() && it->is_string()) {
        const std::string& state = it->get_ref<const std::string&>();
        if (state == "none")
            ext_tool->m_calib = DevExtensionTool::CALIB_NONE;
        else if (state == "initial")
            ext_tool->m_calib = DevExtensionTool::CALIB_FIRST;
        else if (state == "mount")
            ext_tool->m_calib = DevExtensionTool::CALIB_MOUNT;
    }
}



}