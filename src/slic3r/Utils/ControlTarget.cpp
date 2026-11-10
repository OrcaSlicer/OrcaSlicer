#include "ControlTarget.hpp"

#include "libslic3r/SavedPrinters.hpp"

#include <utility>

namespace Slic3r {

void ControlTarget::inspect(DynamicPrintConfig config, std::string device_id)
{
    m_inspected = Inspected{std::move(config), std::move(device_id)};
}

void ControlTarget::stop() { m_inspected.reset(); }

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
