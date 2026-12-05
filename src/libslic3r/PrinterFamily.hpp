#pragma once

#include "PrintConfig.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r {

// HTTP's own port, which a URL can leave out.
inline constexpr unsigned http_port = 80;

// The form of a saved printer's native device ID (see saved_printer_device_id()).
enum class PrinterDeviceId {
    serial,    // Its serial: a native device selected directly, with no print host.
    address,   // Its address; the print host adds its own ports.
    host_port, // Its address with the service port, unless that is an implied HTTP port.
    url_host,  // A URL authority: its bracketed host, with the port unless implied.
};

// How a local credential is entered when adding a printer.
enum class PrinterCredential {
    none,     // Not asked when adding; Edit printer can still save one.
    optional, // Asked when adding, but not needed to add the printer.
    required, // Needed to add the printer.
};

// Where a family's local control website is.
enum class PrinterWebsite {
    none,
    address,    // The printer's address on HTTP's port.
    device_id,  // Its device ID, including a saved port.
    print_host, // The web interface its print host reports.
};

// How Porca reaches one family of printers. Data only: the code that discovers,
// saves, checks and connects a printer reads these facts instead of comparing
// family IDs.
struct PrinterFamily
{
    const char* id;          // Stored in saved entries and keys; never renamed.
    const char* label;       // Connection choice, marked for translation.
    unsigned default_port;   // Service port when none is saved.
    bool saved_port;         // A saved port replaces the default.
    unsigned stored_port;    // Port a new or corrected entry stores; 0 leaves it to the default.
    const char* agent;       // printer_agent of an applied connection.
    PrintHostType host_type; // host_type of an applied connection; unused without a print host.
    PrinterDeviceId device_id;
    PrinterCredential credential;
    const char* credential_label;  // Marked for translation.
    std::size_t credential_length; // Exact length a credential needs; 0 accepts any non-empty one.
    // The brand-only model discovery reports. The user's profile choice confirms
    // the model, and the profile choices stay open. Null when discovery reports
    // an identifiable model.
    const char* unconfirmed_model;
    bool model_from_profile; // The saved model comes from the chosen printer profile.
    bool generic_host;       // A generic firmware host: any vendor's profile can apply.
    bool explicit_nozzle;    // The installed nozzle is never preselected; Edit printer can correct it.
    // Discovery reports LAN-only mode and whether the printer protects it with a
    // code. A protected printer needs its credential.
    bool reports_lan_mode;
    PrinterWebsite website;
    unsigned native_views; // Native monitoring views when a native agent serves the family.

    // The port the printer's service uses.
    unsigned port(unsigned saved) const { return saved_port && saved ? saved : default_port; }
    // A URL may leave the port out: the family serves plain HTTP on its default port.
    bool implies(unsigned port) const { return port == http_port && default_port == http_port; }
    bool accepts_credential(const std::string& code) const
    {
        return credential_length ? code.size() == credential_length : !code.empty();
    }
};

// The supported families, in the order the connection choices list them.
const std::vector<PrinterFamily>& printer_families();
// Null for an ID that is not a supported family.
const PrinterFamily* find_printer_family(std::string_view id);
// Unknown IDs, which validation keeps out of saved entries, get a generic web
// host without a native agent, website or credential.
const PrinterFamily& printer_family(std::string_view id);

} // namespace Slic3r
