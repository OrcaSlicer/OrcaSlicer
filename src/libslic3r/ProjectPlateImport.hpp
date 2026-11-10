#pragma once

#include "Format/bbs_3mf.hpp"
#include "Point.hpp"
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace Slic3r {
class Model;
class DynamicPrintConfig;
class PresetBundle;
struct ConfigSubstitutionContext;

// Saved print settings this version cannot restore, worded for the person importing them.
struct ProjectSettingsReview {
    struct Change {
        std::string label, file_value, used_value;
        bool operator<(const Change& other) const
        { return std::tie(label, file_value, used_value) < std::tie(other.label, other.file_value, other.used_value); }
    };
    std::vector<std::string> unavailable; // Settings without a definition: readable names, sorted and unique.
    std::vector<Change> changed;          // Values replaced by a supported one: sorted and unique.
    bool empty() const { return unavailable.empty() && changed.empty(); }
};

ProjectSettingsReview review_project_settings(const ConfigSubstitutionContext& substitutions);

// What opening a project and importing its plates both warn about in the
// project's shared settings before using them.
struct ProjectSettingsCheck {
    // Each setting whose saved value can't be used, with the reason.
    std::map<std::string, std::string> invalid_values;
    // Printer and filament presets that are neither installed nor based on an
    // installed one, so their G-code differs from anything installed.
    std::vector<std::string> unknown_presets;
    // Custom G-code settings changed from the installed presets they are based on.
    std::vector<std::string> modified_gcode;
};

// Checks the settings read from a project file over the defaults, as opening it
// applies them. The G-code checks run only when check_gcode is set. Turning off
// warn_modified_gcode, as the person can, leaves modified_gcode empty but still
// reports unknown_presets.
ProjectSettingsCheck check_project_settings(PresetBundle& presets, const std::string& file_name,
                                            const DynamicPrintConfig& settings, bool check_gcode,
                                            bool warn_modified_gcode = true);

// Read only the physical source bed, even when full settings cannot be restored.
Pointfs read_project_bed_shape(const std::string& path);

// Keep filament assignments/painting when choosing the current print settings.
void clear_project_print_settings(Model& model);

// Move only this plate's instances, preserving bed-relative transforms and Z.
void relocate_plate_models(Model& model, PlateData& plate, const Vec2d& source, const Vec2d& target);

// Operates on an isolated incoming model. Resolved setups must already be on
// every plate. Remaps stage identities and translates XY only, preserving the
// source layout beside the existing workspace. No live project is touched.
void prepare_project_plate_import(Model& model, std::vector<PlateData>& plates,
                                  const DynamicPrintConfig& source_config,
                                  const Vec2d& minimum, int first_plate_index);
}
