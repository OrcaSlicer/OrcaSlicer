#pragma once

#include "ExtrusionEntity.hpp"
#include "Point.hpp"
#include "PrintBase.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class ConfigBase;
class Layer;
class Print;
class PrintConfig;
struct PrintEstimatedStatistics;

// An object layer in the G-code of a print, and where its copies are printed.
struct SlicingExtensionLayer
{
    const Layer       *layer = nullptr;
    // Added to the coordinates of the layer, in mm, to get those in the G-code. One per copy.
    std::vector<Vec2d> shifts;
};

// What the G-code generator knows at the point where an extension adds its own G-code.
struct SlicingExtensionGCodeState
{
    // The settings in effect, with the changes made by the filament and the object being printed.
    const PrintConfig         &config;
    // Position of the plate, in mm. G-code coordinates are print coordinates minus this.
    Vec2d                      plate_offset = Vec2d::Zero();
    // Nozzle position in G-code coordinates.
    Vec3d                      position = Vec3d::Zero();
    // Whether the G-code selects tools at all. It does not if the print only uses the first one.
    bool                       selects_tools = false;
    // Index into the settings that have one value per filament.
    std::function<size_t(int)> filament_config_index;
    // What the preview tags before this point describe.
    ExtrusionRole              role   = erNone;
    double                     width  = 0.;
    double                     height = 0.;
    // Time and material of the print. Only set for finish_gcode().
    const PrintEstimatedStatistics *statistics = nullptr;
};

// Slicing steps that only some printers need, such as those of a second print process in the same machine. The printer
// option `slicing_extension` names the extension of a printer. See docs/HLSD/slicing-extensions.md.
//
// Extensions have no state: one instance serves all prints, from several threads.
class SlicingExtension
{
public:
    virtual ~SlicingExtension() = default;

    // Value of the printer option. It is stored in profiles and projects, so it never changes.
    virtual std::string id() const = 0;

    // Print and printer options that only this extension reads.
    virtual std::vector<std::string> option_keys() const { return {}; }
    // Why the settings tabs hide an option of option_keys(), marked for translation, or an empty string to show it.
    // `config` is that of the preset the option belongs to, `active` tells if the printer uses this extension.
    virtual std::string hidden_option_reason(const std::string &opt_key, const ConfigBase &config, bool active) const;

    // Called for every print, also those of printers without this extension (`active` is false). That is the place to refuse
    // settings of the extension that the printer would ignore.
    virtual StringObjectException validate(const Print &print, bool active) const;

    // The hooks below are only called for printers that use the extension.

    // After the walls of all layers of an object were made. Called for each layer, in parallel, so that only `layer` may be changed.
    virtual void after_perimeters(Layer &layer) const;
    // After the start G-code, before the first tool is selected.
    virtual std::string gcode_before_first_tool(const Print &print, const SlicingExtensionGCodeState &state) const;
    // At the end of a layer. The G-code has to leave the machine with the tool, position and preview tags it found.
    // It bypasses the cooling, pressure and fan filters.
    virtual std::string layer_gcode(const Print &print, const std::vector<SlicingExtensionLayer> &layers, const SlicingExtensionGCodeState &state) const;
    // The finished file, after the preview and the estimates were made from it. Returns its new content, or nothing to keep it.
    // Throwing SlicingError fails the export and leaves no file behind.
    //
    // If the content is replaced, new_lines receives for every line of `gcode` the number of the last line written for it, or
    // of the line before if it was dropped. Lines count from 1 and new_lines[0] stands for the first one.
    virtual std::optional<std::string> finish_gcode(const Print &print, const SlicingExtensionGCodeState &state, const std::string &gcode,
                                                    std::vector<size_t> &new_lines) const;
};

// All extensions, built-in ones first.
const std::vector<std::unique_ptr<const SlicingExtension>>& slicing_extensions();
// The extension with that id, or null.
const SlicingExtension* find_slicing_extension(const std::string &id);
// Not while a print is processed.
void register_slicing_extension(std::unique_ptr<const SlicingExtension> extension);
void unregister_slicing_extension(const std::string &id);

// The checks of all extensions, and that of the printer's extension being known.
StringObjectException validate_slicing_extensions(const Print &print);

// Tags that tell the preview what the moves after them print.
std::string preview_tags(ExtrusionRole role, double width, double height);

// Hide the G-code of an extension from the filters every layer passes through, which do not know it, inside comments.
std::string hide_extension_gcode(const std::string &gcode);
// Undo hide_extension_gcode() after the filters, and give the moves that follow the speed that was set before.
std::string reveal_extension_gcode(std::string gcode);

} // namespace Slic3r
