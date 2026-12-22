#pragma once

#include "slic3r/GUI/CalibrationInterface.hpp"
#include "slic3r/GUI/Operations/Outcome.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class wxWindow;

namespace Slic3r {

struct Calib_Params;

namespace GUI {

class Plater;

struct PluginCalibrationEntry
{
    // The plugin key that owns the calibration, without a prefix.
    std::string provider;
    // The durable identity: "plugin:<provider>/<capability name>".
    std::string id;
    std::string label;
    nlohmann::json defaults;
};

// Identity of one printer-calibration plugin registration. The registration token is unique per
// registry entry creation: disabling and re-enabling the same capability instance removes and adds
// the entry with a new token, so a retained page cannot dispatch to the new registration.
struct PrinterCalibrationPluginTarget
{
    std::string   id;
    std::string   plugin_key;
    std::string   capability_name;
    std::uint64_t instance_id{0};
    std::uint64_t registration_token{0};
};

inline constexpr std::size_t kPrinterCalibrationMaxMessageBytes  = 1024 * 1024;
inline constexpr std::size_t kPrinterCalibrationMaxResponseBytes = 1024 * 1024;
// Raw webview script envelope headroom above the 1 MiB message payload (JSON wrapper + escaping).
inline constexpr std::size_t kPrinterCalibrationMaxEnvelopeBytes = kPrinterCalibrationMaxMessageBytes + 64 * 1024;
// WebView2's NavigateToString takes at most 2 MB including the host's injected bridge script and
// printer snapshot, so the plugin-supplied HTML itself is limited to a conservative 1 MiB.
inline constexpr std::size_t kPrinterCalibrationMaxUiBytes = 1024 * 1024;

// Validates the message depth and encoded size before any caller copies or converts it. Returns
// false with a user-facing error for an excessively nested or larger-than-1-MiB message.
bool validate_printer_calibration_message(const nlohmann::json& message, std::string& error);

// Resolves the exact registered printer calibration target and returns its HTML through a
// short-lived capability hook lease and runtime lease. UI thread only. Returns false with a
// user-facing error when the registration was replaced, the plugin is unavailable, or it has no UI.
bool load_printer_calibration_ui(const PrinterCalibrationPluginTarget& target, std::string& html, std::string& error);

// Dispatches one JSON message to the printer capability's on_message(message, printer) through a
// short-lived capability hook lease and runtime lease, verifying the exact registration token and
// capability instance. UI thread only. The response is bounded by
// kPrinterCalibrationMaxResponseBytes.
bool dispatch_printer_calibration_message(const PrinterCalibrationPluginTarget& target,
                                          const nlohmann::json& message,
                                          const nlohmann::json& printer,
                                          nlohmann::json& response,
                                          std::string& error);

// The enabled plugin calibrations, read from the shared CalibrationRegistry. This is the same set the
// Calibration menu shows; defaults are resolved through each entry's adapter.
std::vector<PluginCalibrationEntry> list_plugin_calibrations();

// Brings the CalibrationRegistry's plugin entries for one plugin in line with its currently enabled
// calibration capabilities: one entry per enabled capability, none for a disabled or unloaded one.
// Runs on the UI thread; a call from another thread is marshalled there. The registry holds an
// identity-resolving adapter, not the capability, so an unloaded plugin is not kept alive.
void reconcile_plugin_calibrations(const std::string& plugin_key);
// Reconciles every plugin, including capabilities that were already loaded when the GUI subscribed to
// plugin lifecycle events. Runtime registration and removal notify the registry's existing menu
// refresh, so no separate menu refresh is needed.
void reconcile_all_plugin_calibrations();

// Called on the UI thread when a GUI-run preparation ends.
using PluginCalibrationCompletion = std::function<void(bool prepared, bool cancelled, std::string error)>;
// A run body's UI marshaller. GUI uses PluginHostUi; MCP supplies ctx.run_ui with the GIL released.
using CalibrationRunUi = std::function<void(const std::function<void()>&)>;

// GUI entry: starts one worker for this calibration and keeps the dialog open until completion.
// `plater_identity` is the address of the window the dialog was opened for, captured while it is
// valid; the run compares it with the current window. `cancel_token` belongs to the dialog; closing
// it cancels at the worker's next UI-thread boundary.
bool start_plugin_calibration(std::uintptr_t plater_identity,
                              const std::string& id,
                              const nlohmann::json& parameters,
                              Ops::Prompts prompts,
                              PluginCalibrationCompletion completion,
                              bool allow_project_discard = false,
                              std::shared_ptr<std::atomic<bool>> cancel_token = nullptr);
// MCP entry: runs the same body directly on the MCP job thread. The caller does not pass a Plater;
// the run resolves and verifies the current window on the UI thread. Every Plater operation goes
// through `run_ui`, and `cancelled` is the job's ctx.cancelled predicate. `id` resolves the currently
// registered plugin entry.
bool run_plugin_calibration(const std::string& id,
                            const nlohmann::json& parameters,
                            Ops::Prompts prompts,
                            bool allow_project_discard,
                            const CalibrationRunUi& run_ui,
                            const std::function<bool()>& cancelled,
                            std::string& error,
                            bool* was_cancelled = nullptr);

// The shared preparation coordinator's synchronous entry for ProjectCalibration::prepare. It applies
// the same admission, parameter-overlay/limit/check, runtime lease and UI marshalling as the GUI and
// MCP runs, and preserves the exact CalibrationPrepareOutcome.
CalibrationPrepareOutcome prepare_plugin_calibration_capability(const std::string& plugin_key,
                                                                const std::string& capability_name,
                                                                std::uint64_t      instance_id,
                                                                Plater&            plater,
                                                                const Calib_Params& params,
                                                                Ops::Prompts        prompts);

// Host-owned dialog implementation used by CalibrationPluginCapability::open_ui. The entry handle
// keeps the selected registration identity across the modal loop.
bool show_plugin_calibration_dialog_host(wxWindow* parent, Plater& plater, const CalibrationEntryHandle& entry);

} // namespace GUI
} // namespace Slic3r
