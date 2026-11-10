#pragma once

#include "DiscoveredPrinter.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class AppConfig;

// "scanned:<key>" names a saved printer by its local key. Projects store the
// portable form returned by SavedPrinters::destination() instead.
inline constexpr const char* saved_printer_prefix = "scanned:";

// IPv6 literals are bracketed wherever a port follows, as in a URL authority.
std::string saved_printer_host(const std::string& address);
// The native device ID of a print host: the key of its LAN machine record and
// device-scoped transport. Drops a URL scheme and path; a separate port replaces
// an inline one, so a bracketed IPv6 host must carry its port inline.
std::string print_host_device_id(const std::string& host, const std::string& port = {});
// Pure connection projection: a saved printer's native device ID and print host.
// The applied connection stores this ID as print_host with no separate port, and
// print_host_device_id() returns it unchanged: saved addresses are IP literals,
// never URLs. A Bambu printer has no print host; its serial is the selected device.
std::string saved_printer_device_id(const DiscoveredPrinter& printer);

struct SavedPrinterAdd
{
    std::string destination;
    bool reconnect = false; // A code was entered: check the printer again.
};

// A validated edit and its effects, computed before anything is written.
struct SavedPrinterEdit
{
    enum class Error { none, invalid, duplicate };
    Error error = Error::none;
    DiscoveredPrinter current, updated;
    std::string code;              // Newly entered; empty keeps the saved code.
    std::string destination;       // Portable identity, unchanged by the edit.
    std::string forget_device_id;  // Previous native device ID when it changes.
    bool reconnect = false;        // Connection settings or the code changed.
    bool certificate_kept = false; // The pin follows an address (DHCP) edit.
};

// Printers saved on this computer. Their entries, access codes, certificate pins,
// destination aliases and Elegoo panel serials stay in the local application
// configuration; projects refer to a printer only through destination(). Each
// operation keeps those sections consistent and returns the effects callers apply
// to plates and device sessions. Not thread-safe; use from one thread.
class SavedPrinters
{
public:
    // Corrects a stored entry against the profile catalog; true when it changed.
    using PresetRepair = std::function<bool(DiscoveredPrinter&)>;

    explicit SavedPrinters(AppConfig& config) : m_config(config) {}

    // Parsed and merged entries, rebuilt only when the stored section changes.
    // The reference is invalidated by the next write to a saved entry.
    const std::vector<DiscoveredPrinter>& list();
    // Runs the repair once per stored content; true when an entry was rewritten.
    bool repair_presets(const PresetRepair& repair);
    // Resolves "scanned:<key>" and portable "scanned-id:" destinations.
    std::optional<DiscoveredPrinter> find(const std::string& destination);
    // Portable project identity. Can assign a local alias; never changes an entry.
    std::string destination(const DiscoveredPrinter& printer);
    // The saved printer's destination, otherwise the native device's own alias.
    std::string destination_for_device(const std::string& device_id);
    // The native device a destination names: its saved printer's device ID,
    // otherwise the native device it aliases. Empty when it names none here.
    std::string device_for_destination(const std::string& destination);

    std::string code(const DiscoveredPrinter& printer) const;
    std::string certificate(const DiscoveredPrinter& printer) const;
    // The serial an Elegoo control panel needs, shared with ElegooLink by device ID.
    std::string panel_serial(const DiscoveredPrinter& printer) const;
    // Remembers what an authenticated check learned: a certificate to pin (empty
    // keeps the current pin) and, for Elegoo, the serial its panel reported.
    void record_check(const DiscoveredPrinter& printer, const std::string& certificate, const std::string& serial);

    // The printer Devices shows next.
    std::string last_selected() const;
    void select(const std::string& key);

    // Saves an added printer and selects it. An entered code replaces the saved
    // one and drops the certificate pin, so the next check trusts the certificate
    // presented after a reset or replacement. An empty code keeps both.
    SavedPrinterAdd add(const DiscoveredPrinter& printer, const std::string& code);
    // Validates an edit without writing it. The pin follows an address edit, but
    // not a new connection type, serial or code.
    SavedPrinterEdit plan_edit(const DiscoveredPrinter& current, const DiscoveredPrinter& updated,
                               const std::string& code);
    // Writes a valid plan, keeping the destination through a key change.
    void apply(const SavedPrinterEdit& edit);
    // Forgets the entry, code, pin and local machine record; returns the destination
    // its plates used. The alias remains so the printer keeps that identity if it
    // is added again; the panel serial remains in ElegooLink's shared cache.
    std::string remove(const DiscoveredPrinter& printer);
    // Discovery saw an added printer again, e.g. at a new DHCP address. Its
    // profile, code, pin and destination are kept. False when it is not saved.
    bool repair_address(const DiscoveredPrinter& sighting);

private:
    AppConfig& m_config;
    std::map<std::string, std::string> m_raw;
    std::optional<std::map<std::string, std::string>> m_repaired;
    std::vector<DiscoveredPrinter> m_printers;
    std::map<std::string, std::size_t> m_by_key;
    bool m_valid = false;

    void set_panel_serial(const DiscoveredPrinter& printer, const std::string& serial);
};

} // namespace Slic3r
