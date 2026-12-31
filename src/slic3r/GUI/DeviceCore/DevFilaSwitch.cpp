#include "DevExtruderSystem.h"
#include "DevFilaSystem.h"
#include "DevFilaSwitch.h"

#include "slic3r/GUI/DeviceManager.hpp"
#include <algorithm>
#include <cctype>
#include <boost/log/trivial.hpp>
#include <optional>
#include <string>
#include <vector>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <nlohmann/json.hpp>

namespace Slic3r {

DevFilaSwitch::DevFilaSwitch(MachineObject *owner) { m_owner = owner; }

void DevFilaSwitch::Reset()
{
    m_is_installed = false;
    m_has_routing = false;
    m_in_a_has_filament.reset();
    m_in_b_has_filament.reset();
    m_in_a_slot.reset();
    m_in_b_slot.reset();
    m_out_a_extruder_id.reset();
    m_out_b_extruder_id.reset();
    m_cali_status = CaliStatus::CALI_IDLE;
}

bool DevFilaSwitch::IsReady() const
{
    if (!m_is_installed) {
        BOOST_LOG_TRIVIAL(debug) << "[FilaSwitch] IsReady: not installed";
        return false;
    }

    // A switch being calibrated cannot route filament yet.
    if (m_cali_status == CaliStatus::CALI_STEPING) { return false; }
    // Canonical switch status carries the complete routes; a switch without routes has not
    // reported its routing yet (for example the installation flag alone).
    if (!m_has_routing) { return false; }

    if (!m_owner || !m_owner->GetFilaSystem()) { return false; }
    const auto& ams_list = m_owner->GetFilaSystem()->GetAmsList();
    for (const auto& ams_item : ams_list) {
        if (!ams_item.second) { return false; }
        // The unit's tools come from the manifest topology/manifest status, the canonical
        // replacement for the removed vendor switch-track and slot bindings.
        if (ams_item.second->GetBindedExtruderSet().empty()) { return false; }
    }

    return true;
}

std::optional<DevAmsTray> DevFilaSwitch::GetInA_Slot() const
{
    auto ams_id_opt = GetInA_SlotId();
    if (m_owner && ams_id_opt.has_value()) { return m_owner->get_tray(std::to_string(ams_id_opt->first), std::to_string(ams_id_opt->first)); }

    return std::nullopt;
}

std::optional<DevAmsTray> DevFilaSwitch::GetInB_Slot() const
{
    auto ams_id_opt = GetInB_SlotId();
    if (m_owner && ams_id_opt.has_value()) { return m_owner->get_tray(std::to_string(ams_id_opt->first), std::to_string(ams_id_opt->first)); }

    return std::nullopt;
}

std::optional<DevExtder> DevFilaSwitch::GetOutA_Extruder() const
{
    auto ext_id_opt = GetOutA_ExtruderId();
    if (m_owner && ext_id_opt.has_value()) { return m_owner->GetExtderSystem()->GetExtderById(ext_id_opt.value()); }

    return std::nullopt;
}

std::optional<DevExtder> DevFilaSwitch::GetOutB_Extruder() const
{
    auto ext_id_opt = GetOutB_ExtruderId();
    if (m_owner && ext_id_opt.has_value()) { return m_owner->GetExtderSystem()->GetExtderById(ext_id_opt.value()); }

    return std::nullopt;
}

void DevFilaSwitch::ParseFilamentSwitches(const nlohmann::json &print_jj)
{
    if (!print_jj.is_object())
        return;
    const auto device_it = print_jj.find("device");
    if (device_it == print_jj.end() || !device_it->is_object())
        return;
    const auto switches_it = device_it->find("filament_switches");
    if (switches_it == device_it->end() || !switches_it->is_array())
        return;

    Reset();
    const nlohmann::json* selected = nullptr;
    for (const auto& entry : *switches_it) {
        if (!entry.is_object())
            continue;
        if (selected == nullptr)
            selected = &entry;
        if (const auto installed_it = entry.find("installed");
            installed_it != entry.end() && installed_it->is_boolean() && installed_it->get<bool>()) {
            selected = &entry;
            break;
        }
    }
    if (selected == nullptr)
        return;
    const nlohmann::json& sw = *selected;

    if (const auto installed_it = sw.find("installed");
        installed_it != sw.end() && installed_it->is_boolean())
        m_is_installed = installed_it->get<bool>();
    if (!m_is_installed)
        return;

    if (const auto cali_it = sw.find("calibration"); cali_it != sw.end() && cali_it->is_string())
        m_cali_status = cali_it->get_ref<const std::string&>() == "running" ? CaliStatus::CALI_STEPING : CaliStatus::CALI_IDLE;

    if (const auto routes_it = sw.find("routes"); routes_it != sw.end() && routes_it->is_array()) {
        for (const auto& route : *routes_it) {
            if (!route.is_object())
                continue;
            const auto port_it = route.find("port");
            if (port_it == route.end() || !port_it->is_string())
                continue;
            if (!port_it->get_ref<const std::string&>().empty())
                m_has_routing = true;
            const auto present_it = route.find("filament_present");
            const std::optional<bool> present =
                present_it != route.end() && present_it->is_boolean() ? std::make_optional(present_it->get<bool>()) : std::nullopt;

            std::string port = port_it->get<std::string>();
            std::transform(port.begin(), port.end(), port.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const bool is_input  = port.find("in") != std::string::npos;
            const bool is_output = port.find("out") != std::string::npos;
            if (!is_input && !is_output)
                continue;
            // Canonical routes name only a port and optional filament presence. Derive the side
            // from conventional port names, but leave slot/extruder routing unset: those have no
            // canonical fields here.
            bool is_a = false;
            if (port.find('a') != std::string::npos)
                is_a = true;
            else if (port.find('b') != std::string::npos)
                is_a = false;
            else if (port.find('1') != std::string::npos)
                is_a = true;
            else if (port.find('0') != std::string::npos)
                is_a = false;
            else
                continue;

            if (is_input && present) {
                if (is_a)
                    m_in_a_has_filament = *present;
                else
                    m_in_b_has_filament = *present;
            }
        }
    }
}

}; // namespace Slic3r
