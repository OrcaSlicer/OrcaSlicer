#pragma once

#include "CalibrationWizard.hpp"
#include "PluginCalibrationBridge.hpp"

#include <nlohmann/json.hpp>

#include <string>

#include <wx/string.h>

namespace Slic3r { namespace GUI {

class PrinterCalibrationPluginPage;

// Builds the hosted document from plugin HTML and the current snapshot: keeps a leading simple
// HTML doctype in first position (complex/malformed doctypes lose precedence to the preamble) and
// inserts the trusted CSP meta + printer bridge preamble before all plugin-controlled
// executable/resource content, even when the HTML omits <html> and <head>.
std::string build_printer_calibration_page(std::string plugin_html, const nlohmann::json& snapshot);

// Whether a browser URL belongs to the hosted printer calibration document. Fragments are ignored,
// including WebView2's about:blank#fragment same-document navigation.
bool printer_calibration_navigation_allowed(const wxString& url);

// Host-owned persistent page for one printer calibration plugin entry. The wizard owns the single
// HTML step and builds the web view only when the page is first shown; it never holds the Python
// capability while idle. Printer updates come from the selected MachineObject snapshot, and plugin
// dispatch re-resolves the exact capability instance and registration token on each message.
//
// Page bridge (injected before the plugin HTML, on top of the shared window.orca bridge):
//   window.orcaPrinterCalibration = {api: 1, printer: <snapshot>};
//   window.orca.postMessage({type: "printer_calibration.message", data: <json>})
// Host replies through window.orca.onMessage with:
//   {type: "printer_calibration.response", data: <json>}
//   {type: "printer_calibration.error", message: <string>}
// Visible printer changes push {type: "printer_calibration.printer", printer: <snapshot>}, which
// updates window.orcaPrinterCalibration.printer and calls onPrinter() callbacks. Snapshot keys:
// connected, online, ready, busy, agent, model_id, connection, state, stage, progress, layer,
// total_layers, temperatures{nozzles[{current,target}], bed, chamber}, support{pa_calibration,
// flow_calibration, auto_recovery_step_loss, motor_noise_calibration, layer_num, ams, multi_extruder}.
class PrinterCalibrationPluginWizard : public CalibrationWizard
{
public:
    PrinterCalibrationPluginWizard(wxWindow* parent, PrinterCalibrationPluginTarget target);
    ~PrinterCalibrationPluginWizard() override;

    // Neither base connection handler may run: it restores built-in calibration state into the
    // machine. This page only mirrors a sanitized snapshot of the selected printer.
    void update(MachineObject* obj) override;
    void on_device_connected(MachineObject* obj) override;
    void update_print_error_info(int code, std::string msg, std::string extra) override;

    bool Show(bool show = true) override;

    const PrinterCalibrationPluginTarget& target() const { return m_target; }
    const nlohmann::json& printer_snapshot() const { return m_printer_snapshot; }

    // Main thread only. Reads the selected printer (or `obj`) into a sanitized snapshot, stores it,
    // and optionally pushes it to a visible page when it changed.
    nlohmann::json refresh_printer_snapshot(MachineObject* obj = nullptr, bool push = false);

private:
    friend class PrinterCalibrationPluginPage;

    void schedule_browser_dispose();
    void relayout_for_page();

    PrinterCalibrationPluginTarget m_target;
    CalibrationWizardPageStep*     m_plugin_step{nullptr};
    PrinterCalibrationPluginPage*  m_plugin_page{nullptr};
    nlohmann::json                 m_printer_snapshot;
};

}} // namespace Slic3r::GUI
