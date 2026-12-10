#pragma once

#include <functional>
#include <string>
#include <vector>

class wxWindow;

namespace Slic3r { namespace GUI {

// All strings are UTF-8. Provider and id identify the calibration independently
// of its display label.
struct PluginCalibrationEntry
{
    std::string provider;
    std::string id;
    std::string label;
    std::string defaults_json;
};

// The callback validates the JSON and prepares the calibration. On failure it
// returns false and sets error to a user-facing UTF-8 message.
using PluginCalibrationPrepare = std::function<bool(const PluginCalibrationEntry &entry,
                                                     const std::string &parameters_json,
                                                     std::string &error)>;

// Returns true only after successful preparation. Cancel never calls prepare.
bool show_plugin_calibration_dialog(wxWindow *parent, const std::vector<PluginCalibrationEntry> &entries,
                                    const PluginCalibrationPrepare &prepare);

}} // namespace Slic3r::GUI
