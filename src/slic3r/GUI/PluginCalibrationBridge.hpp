#pragma once

#include "Operations/Outcome.hpp"
#include "PluginCalibrationDialog.hpp"

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>

class wxWindow;

namespace Slic3r { namespace GUI {

class Plater;

// These functions must be called on the UI thread. Preparation without opening a dialog is
// available to automation callers, which must obtain their own project-discard authorization.
std::vector<PluginCalibrationEntry> list_plugin_calibrations();
bool plugin_calibration_available(const std::string& provider, const std::string& id);
bool prepare_plugin_calibration(Plater& plater, const std::string& provider, const std::string& id,
                                const nlohmann::json& parameters, Ops::Prompts prompts, std::string& error,
                                bool* cancelled = nullptr);
void show_plugin_calibrations(wxWindow* parent, Plater& plater);

}} // namespace Slic3r::GUI
