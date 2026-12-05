#pragma once

#include "libslic3r/Config.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/PlatePrintBatch.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PrinterFamily.hpp"
#include "libslic3r/SavedPrinters.hpp"
#include <string>
#include <cmath>
#include <initializer_list>

namespace Slic3r {
// An explicit nozzle correction changes only printer identity/nozzle fields.
// Keep the plate's process/material edits and geometry; callers invalidate its slice.
inline bool apply_confirmed_printer_nozzle(DynamicPrintConfig& plate, const DynamicPrintConfig& target,
                                           const std::string& preset_name)
{
    const auto* nozzle = target.option<ConfigOptionFloats>("nozzle_diameter");
    if (plate.opt_string("printer_model") != target.opt_string("printer_model") || !nozzle ||
        nozzle->values.size() != 1 || !std::isfinite(nozzle->values[0]) || nozzle->values[0] <= 0) return false;
    plate.set_key_value("nozzle_diameter", nozzle->clone());
    if (const auto* variant = target.option("printer_variant")) plate.set_key_value("printer_variant", variant->clone());
    plate.set_key_value("printer_settings_id", new ConfigOptionString(preset_name));
    return true;
}
// A native device routes through its selection, not print_host. An empty host
// alone cannot establish identity: every saved device of its family shares that value.
inline bool saved_printer_connection_matches(const DiscoveredPrinter& printer, const DynamicPrintConfig& config,
                                             const std::string& selected_device_id)
{
    const auto id = saved_printer_device_id(printer);
    if (id.empty()) return false;
    const auto& family = printer_family(printer.vendor);
    if (family.device_id == PrinterDeviceId::serial)
        return config.opt_string("print_host").empty() && config.opt_string("printer_agent") == family.agent &&
               selected_device_id == id;
    return config.opt_string("print_host") == id;
}
// Where a plate with this destination may be sent: anywhere without one, otherwise
// only to its printer's native device, by the same rule as the applied connection.
inline PlateSendTarget plate_send_target(const std::string& destination, SavedPrinters& saved)
{
    if (destination.empty()) return {};
    return {true, saved.device_for_destination(destination)};
}
inline void apply_saved_printer_connection(const DiscoveredPrinter& p, const std::string& code, DynamicPrintConfig& config)
{
    const auto& family = printer_family(p.vendor);
    const bool native = family.device_id == PrinterDeviceId::serial;
    const auto id = saved_printer_device_id(p);
    config.set_key_value("print_host", new ConfigOptionString(native ? "" : id));
    config.set_key_value("print_host_webui", new ConfigOptionString(native ? "" : "http://" + id));
    config.set_key_value("printhost_port", new ConfigOptionString());
    config.set_key_value("printhost_apikey", new ConfigOptionString(code));
    if (family.host_type == htPrusaLink)
        config.set_key_value("printhost_authorization_type", new ConfigOptionEnum<AuthorizationType>(atKeyPassword));
    for (const auto* key : {"printhost_user", "printhost_password", "printhost_cafile"})
        config.set_key_value(key, new ConfigOptionString());
    config.set_key_value("flashforge_serial_number", new ConfigOptionString(family.host_type == htFlashforge ? p.serial : ""));
    config.set_key_value("printer_agent", new ConfigOptionString(family.agent));
    config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(family.host_type));
}
} // namespace Slic3r
