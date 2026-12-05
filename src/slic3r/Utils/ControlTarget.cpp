#include "ControlTarget.hpp"

#include "libslic3r/SavedPrinters.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <functional>
#include <string>
#include <utility>

namespace Slic3r {

void ControlTarget::inspect(DynamicPrintConfig config, std::string device_id)
{
    m_inspected = Inspected{std::move(config), std::move(device_id)};
}

void ControlTarget::stop() { m_inspected.reset(); }

void ControlTarget::restore_prepare(const std::function<void()>& select_prepare_printer)
{
    // The agent reads Prepare's connection during the switch. Keep its temporary
    // deselection from clearing Prepare's filament list or rebuilding its controls.
    const ScopeGuard restore_updates([this, previous = m_restoring_prepare] { m_restoring_prepare = previous; });
    m_restoring_prepare = true;
    stop();
    select_prepare_printer();
}

const DynamicPrintConfig* ControlTarget::config() const
{
    return m_inspected ? &m_inspected->config : m_prepare.config();
}

std::string ControlTarget::device_id(bool bambu) const
{
    // An inspected configuration's print host yields its saved device ID; see saved_printer_device_id().
    if (m_inspected) return m_inspected->device_id;
    if (bambu) return m_prepare.selected_device();
    const auto* config = m_prepare.config();
    return config ? print_host_device_id(config->opt_string("print_host"), config->opt_string("printhost_port")) : std::string();
}

} // namespace Slic3r
