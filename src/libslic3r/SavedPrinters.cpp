#include "SavedPrinters.hpp"
#include "AppConfig.hpp"
#include "PrintConfig.hpp"
#include "PrinterFamily.hpp"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>

namespace Slic3r {
namespace {
// Stored formats and section names are shared with existing installations.
constexpr const char* saved_section = "scanned_printers";
constexpr const char* code_section = "scanned_printer_codes";
// Bambu LAN certificate fingerprints. Local only: never written to projects,
// presets or exported profiles.
constexpr const char* certificate_section = "scanned_printer_certificates";
// Keyed by device ID; ElegooLink reads and refreshes the same entries.
constexpr const char* panel_serial_section = "dev_sn";
constexpr const char* last_selected_key = "last_scanned_printer";

const std::map<std::string, std::string>& entries(const AppConfig& config)
{
    static const std::map<std::string, std::string> empty;
    return config.has_section(saved_section) ? config.get_section(saved_section) : empty;
}
} // namespace

std::string saved_printer_host(const std::string& address)
{
    return address.find(':') == std::string::npos || address.front() == '[' ? address : "[" + address + "]";
}

std::string print_host_device_id(const std::string& host, const std::string& port)
{
    std::string result = host;
    if (result.rfind("http://", 0) == 0)
        result.erase(0, 7);
    else if (result.rfind("https://", 0) == 0)
        result.erase(0, 8);
    if (const auto slash = result.find('/'); slash != std::string::npos) result.resize(slash);
    if (!port.empty()) {
        if (const auto colon = result.find(':'); colon != std::string::npos) result.resize(colon);
        result += ":" + port;
    }
    return result;
}

std::string saved_printer_device_id(const DiscoveredPrinter& p)
{
    const auto& family = printer_family(p.vendor);
    switch (family.device_id) {
    case PrinterDeviceId::serial: return p.serial;
    case PrinterDeviceId::address: return p.address;
    case PrinterDeviceId::host_port:
    case PrinterDeviceId::url_host: {
        const unsigned port = family.port(p.port);
        if (!family.implies(port)) return saved_printer_host(p.address) + ":" + std::to_string(port);
        return family.device_id == PrinterDeviceId::url_host ? saved_printer_host(p.address) : p.address;
    }
    }
    return p.address;
}

const std::vector<DiscoveredPrinter>& SavedPrinters::list()
{
    const auto& raw = entries(m_config);
    if (m_valid && m_raw == raw) return m_printers;
    std::vector<DiscoveredPrinter> printers;
    for (const auto& entry : raw)
        if (auto printer = DiscoveredPrinter::deserialize(entry.second)) merge_discovered_printer(printers, std::move(*printer));
    m_raw = raw;
    m_printers = std::move(printers);
    m_by_key.clear();
    for (std::size_t i = 0; i < m_printers.size(); ++i) m_by_key.emplace(m_printers[i].key(), i);
    m_valid = true;
    return m_printers;
}

bool SavedPrinters::repair_presets(const PresetRepair& repair)
{
    if (m_repaired && *m_repaired == entries(m_config)) return false;
    std::vector<std::pair<std::string, std::string>> repaired;
    for (const auto& entry : entries(m_config))
        if (auto printer = DiscoveredPrinter::deserialize(entry.second); printer && repair(*printer))
            repaired.emplace_back(entry.first, printer->serialize());
    for (const auto& entry : repaired) m_config.set(saved_section, entry.first, entry.second);
    m_repaired = entries(m_config);
    return !repaired.empty();
}

std::optional<DiscoveredPrinter> SavedPrinters::find(const std::string& destination)
{
    const auto& printers = list();
    if (destination.rfind(saved_printer_prefix, 0) == 0) {
        const auto it = m_by_key.find(destination.substr(std::strlen(saved_printer_prefix)));
        if (it != m_by_key.end()) return printers[it->second];
    } else if (destination.rfind("scanned-id:", 0) == 0) {
        // Resolving a portable ID writes only the alias section, never an entry.
        for (const auto& printer : printers)
            if (this->destination(printer) == destination) return printer;
    }
    return std::nullopt;
}

std::string SavedPrinters::destination(const DiscoveredPrinter& printer)
{
    return portable_printer_destination(saved_printer_prefix + printer.key(), m_config);
}

std::string SavedPrinters::destination_for_device(const std::string& device_id)
{
    for (const auto& printer : list())
        if (saved_printer_device_id(printer) == device_id) return destination(printer);
    return portable_printer_destination(device_id, m_config);
}

std::string SavedPrinters::device_for_destination(const std::string& destination)
{
    if (const auto printer = find(destination)) return saved_printer_device_id(*printer);
    if (destination.rfind(saved_printer_prefix, 0) == 0) return {};
    return local_printer_destination(destination, m_config);
}

std::string SavedPrinters::code(const DiscoveredPrinter& printer) const { return m_config.get(code_section, printer.key()); }

std::string SavedPrinters::certificate(const DiscoveredPrinter& printer) const
{
    return m_config.get(certificate_section, printer.key());
}

std::string SavedPrinters::panel_serial(const DiscoveredPrinter& printer) const
{
    return m_config.get(panel_serial_section, saved_printer_device_id(printer));
}

void SavedPrinters::set_panel_serial(const DiscoveredPrinter& printer, const std::string& serial)
{
    if (printer_family(printer.vendor).host_type == htElegooLink && !serial.empty())
        m_config.set(panel_serial_section, saved_printer_device_id(printer), serial);
}

void SavedPrinters::record_check(const DiscoveredPrinter& printer, const std::string& certificate, const std::string& serial)
{
    if (!certificate.empty()) m_config.set(certificate_section, printer.key(), certificate);
    set_panel_serial(printer, serial);
}

std::string SavedPrinters::last_selected() const { return m_config.get(last_selected_key); }

void SavedPrinters::select(const std::string& key) { m_config.set(last_selected_key, key); }

SavedPrinterAdd SavedPrinters::add(const DiscoveredPrinter& printer, const std::string& code)
{
    const auto key = printer.key();
    m_config.set(saved_section, key, printer.serialize());
    set_panel_serial(printer, printer.serial);
    select(key);
    if (!code.empty()) {
        m_config.set(code_section, key, code);
        m_config.erase(certificate_section, key);
    }
    return {destination(printer), !code.empty()};
}

SavedPrinterEdit SavedPrinters::plan_edit(const DiscoveredPrinter& current, const DiscoveredPrinter& updated,
                                          const std::string& code)
{
    SavedPrinterEdit edit{SavedPrinterEdit::Error::none, current, updated, code};
    const auto saved_code = this->code(current);
    const auto& family = printer_family(updated.vendor);
    if (updated.name.empty() || !DiscoveredPrinter::deserialize(updated.serialize()) ||
        (family.device_id == PrinterDeviceId::serial && updated.serial.empty()) ||
        (family.credential == PrinterCredential::required && !family.accepts_credential(code.empty() ? saved_code : code))) {
        edit.error = SavedPrinterEdit::Error::invalid;
        return edit;
    }
    const auto& saved = list();
    if ((updated.key() != current.key() && m_config.has(saved_section, updated.key())) ||
        std::any_of(saved.begin(), saved.end(), [&](const DiscoveredPrinter& other) {
            return other.key() != current.key() && same_discovered_printer(updated, other);
        })) {
        edit.error = SavedPrinterEdit::Error::duplicate;
        return edit;
    }
    edit.destination = destination(current);
    if (saved_printer_device_id(updated) != saved_printer_device_id(current))
        edit.forget_device_id = saved_printer_device_id(current);
    edit.reconnect = updated.address != current.address || updated.vendor != current.vendor ||
        updated.port != current.port || updated.serial != current.serial || (!code.empty() && code != saved_code);
    edit.certificate_kept = !certificate(current).empty() && code.empty() && updated.vendor == current.vendor &&
        updated.serial == current.serial;
    return edit;
}

void SavedPrinters::apply(const SavedPrinterEdit& edit)
{
    if (edit.error != SavedPrinterEdit::Error::none) return;
    const auto old_key = edit.current.key(), key = edit.updated.key();
    // A new key aliases the same portable identity; the old alias is retained.
    if (key != old_key) m_config.set(printer_destination_section, saved_printer_prefix + key, edit.destination);
    if (!edit.forget_device_id.empty()) m_config.erase_local_machine(edit.forget_device_id);
    const auto saved_code = code(edit.current), pin = certificate(edit.current);
    for (const auto* section : {saved_section, code_section, certificate_section}) m_config.erase(section, old_key);
    m_config.set(saved_section, key, edit.updated.serialize());
    set_panel_serial(edit.updated, edit.updated.serial);
    m_config.set(code_section, key, edit.code.empty() ? saved_code : edit.code);
    if (edit.certificate_kept) m_config.set(certificate_section, key, pin);
    select(key);
}

std::string SavedPrinters::remove(const DiscoveredPrinter& printer)
{
    for (const auto* section : {saved_section, code_section, certificate_section}) m_config.erase(section, printer.key());
    m_config.erase_local_machine(saved_printer_device_id(printer));
    return destination(printer);
}

bool SavedPrinters::repair_address(const DiscoveredPrinter& sighting)
{
    if (!DiscoveredPrinter::deserialize(sighting.serialize())) return false;
    auto printers = list();
    const auto saved = std::find_if(printers.begin(), printers.end(), [&sighting](const DiscoveredPrinter& printer) {
        return same_discovered_printer(printer, sighting);
    });
    if (saved == printers.end()) return false;
    merge_discovered_printer(printers, sighting); // Updates *saved in place.
    if (saved->preset.empty()) return false;
    m_config.set(saved_section, saved->key(), saved->serialize());
    return true;
}

} // namespace Slic3r
