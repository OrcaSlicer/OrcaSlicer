#include "DevAxis.h"
#include "DevUtil.h"

#include <algorithm>
#include <cctype>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"

using json = nlohmann::json;

namespace Slic3r
{

void DevAxis::ParseAxis(const json& print_json)
{
    if (const auto it = print_json.find("homed_axes"); it != print_json.end() && it->is_string()) {
        std::string homed = it->get<std::string>();
        std::transform(homed.begin(), homed.end(), homed.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        m_homed_axes = std::move(homed);
    }
}

bool DevAxis::IsArchCoreXY() const
{
    return m_owner->get_printer_arch() == PrinterArch::ARCH_CORE_XY;
}

} // namespace Slic3r