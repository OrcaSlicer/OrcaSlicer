#pragma once

#include <string>
#include <vector>

class wxWindow;
class wxPanel;
namespace Slic3r {
class ControlTarget;
class DynamicPrintConfig;
struct PlateSendTarget;
struct PrinterConnectionParams;
namespace GUI {
class MonitorPanel;
template<class Panel> class LazyPage;
bool printer_uses_bambu_cloud(const std::string& device_id);
bool printer_has_fleet_entry(const std::string& device_id);
inline constexpr char saved_printer_fleet_tab[] = "printer_fleet";
enum class PrinterDevicesAction { browse, add, plate_connection };
void open_printer_devices(PrinterDevicesAction action = PrinterDevicesAction::browse, const std::string& device_id = {});
struct SavedPrinterChoice {
    std::string destination, name, model, preset, status;
    std::string vendor, physical_model;
};
struct SavedPrinterStatus {
    enum class Connection { unknown, connected, disconnected };
    std::string label;
    Connection connection = Connection::unknown;
};
// UI-thread snapshot, labelled as Devices labels it. A successful periodic check
// is availability, never a live control connection.
SavedPrinterStatus saved_printer_status(const std::string& destination);
// Read local saved devices and cached status; never starts discovery or a check.
std::vector<SavedPrinterChoice> saved_printer_choices();
// Checks the active upload connection against a saved destination without probing it.
bool saved_printer_matches_connection(const std::string& destination, const DynamicPrintConfig& config);
// The native device a plate with this destination may be sent to; reads local data only.
PlateSendTarget saved_printer_send_target(const std::string& destination);
// Assigns only the active plate. Other plates and model positions are preserved.
bool assign_saved_printer(const std::string& destination);
// Call after choosing a model preset to remove the active job's device routing.
void clear_saved_printer_assignment();
// Creates an empty independent plate for the destination; -1 if unavailable/busy.
int create_saved_printer_plate(const std::string& destination);
std::string scanned_printer_destination(const std::string& device_id);
// Resolves only a locally saved device and an installed FFF profile suitable for planning.
std::string saved_production_destination(const std::string& device_id);
std::string scanned_printer_name(const std::string& destination);
bool missing_scanned_printer(const std::string& destination);
std::string restore_scanned_printer(const std::string& destination, DynamicPrintConfig& config);
void ensure_scanned_printer(const std::string& destination);
void start_scanned_printer_connections(wxWindow* owner);
// What native monitoring and control address: Prepare's destination, or the
// saved printer Devices is inspecting. UI thread only.
ControlTarget& printer_control_target();
// Fills a saved device's connection; the caller's transport supplies params.username.
bool saved_printer_connection_params(const std::string& device_id, PrinterConnectionParams& params);
wxPanel* create_scanned_devices_page(wxWindow* parent, LazyPage<MonitorPanel>* monitor, bool shared_monitor = false);
} // namespace GUI
} // namespace Slic3r
