#pragma once

#include "slic3r/GUI/Operations/Outcome.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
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

std::vector<PluginCalibrationEntry> list_plugin_calibrations();
bool is_plugin_calibration(const std::string& id);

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
// through `run_ui`, and `cancelled` is the job's ctx.cancelled predicate.
bool run_plugin_calibration(const std::string& id,
                            const nlohmann::json& parameters,
                            Ops::Prompts prompts,
                            bool allow_project_discard,
                            const CalibrationRunUi& run_ui,
                            const std::function<bool()>& cancelled,
                            std::string& error,
                            bool* was_cancelled = nullptr);

bool show_plugin_calibration_dialog(wxWindow* parent, Plater& plater, const std::string& id);

// Host-owned dialog implementation used by CalibrationPluginCapability::open_ui.
bool show_plugin_calibration_dialog_host(wxWindow* parent, Plater& plater, const std::string& id);

} // namespace GUI
} // namespace Slic3r
