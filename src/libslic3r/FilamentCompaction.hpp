#pragma once

#include "Exception.hpp"

#include <cstddef>
#include <stdexcept>
#include <vector>

namespace Slic3r {

class Model;
class DynamicPrintConfig;
struct ModelFilaments;

// Orca: assigns a plate's filaments to the printer's tools T0..T(n-1); the project may hold more.
// Used mixed slots follow the physical tools.
struct FilamentCompaction
{
    // 0-based project slot per tool number; -1 is a filler tool no filament takes (its config column
    // copies the first used slot's). Empty means no renumbering.
    std::vector<int> slot_of_tool;
    // The plate's physical filaments (mixed slots expanded), 0-based, ascending.
    std::vector<int> used_slots;
    // How many used_slots are part filaments.
    size_t           certain_count = 0;
    // Set where the printer takes a filament mapping, so T numbers name filaments: the 0-based extruder
    // each T number prints from, -1 for one no used filament takes. All -1 where a changer feeds the
    // extruders and a used filament has no synced toolhead, or the plate has a manual map: the grouping
    // or that map decides there. Empty where a T number is an extruder.
    std::vector<int> extruder_of_tool;
    // A changer feeds the extruders, so several filaments may print from one.
    bool             changer = false;

    // Whether the extruder of each used filament is chosen here.
    bool plans_extruders() const;
    // The same, with an extruder for each filament alone.
    bool one_filament_per_extruder() const { return plans_extruders() && !changer; }
    // The tool that prints a project slot, or -1 when the plate doesn't use it.
    int  tool_of_slot(int slot_0based) const;
    // The 0-based extruder that prints a project slot, or -1 when none is chosen here.
    int  extruder_of_slot(int slot_0based) const;
    // The 0-based project slot behind a g-code tool; tools outside the compaction are returned unchanged.
    int  project_slot_of_tool(int tool) const;
    // The assignment as the slice info stores it: a 1-based extruder per project filament. A filament
    // with no extruder reports 1. Without a renumbering, filament i is extruder i within the extruders.
    std::vector<int> project_filament_map(size_t filament_count, size_t extruder_count) const;
};

// Thrown by resolve_filament_tools when two used filaments are pinned to one tool.
class DuplicateToolAssignment : public SlicingError
{
public:
    DuplicateToolAssignment(int tool, int slot_a, int slot_b);
    int tool;   // 0-based
    int slot_a; // 0-based project slots
    int slot_b;
};

// The tool of every used physical slot of one plate. `order`: the used 0-based slots, surest to
// print first. `pinned`: a 0-based extruder per project slot, -1 = automatic; empty means every
// slot is automatic. `demoted`: slots the last slice showed never print; they are placed after
// every other slot and keep neither their pin nor their own tool. Returns slot_of_tool over tools
// 0..tool_count-1, trailing free tools trimmed, then the slots that found no tool. A pinned
// slot takes its tool; a slot numbered within the tools keeps its own when free; the rest take
// the lowest free tool in order. A tool below the highest taken one that no used slot takes holds
// an unused project slot (its own number when possible), or -1 when none is left: a filler the
// printer is never told about.
std::vector<int> resolve_filament_tools(const std::vector<int>& order, const std::vector<int>& pinned, const std::vector<int>& demoted,
                                        size_t tool_count, size_t filament_count);

// slot_of_tool is resolve_filament_tools() over the plate's physical slots, surest tier first
// (parts, features, wipe tower, tool changes, support), pinned by filament_synced_toolhead, then used
// mixed slots; empty when that is the identity.
// `demoted`: slots the last slice showed never print; they are numbered last.
// Where the config takes a filament mapping, the synced toolheads, or the plate's manual `filament_map`,
// pin extruder_of_tool instead, resolved by the same rules over the nozzles, and slot_of_tool only
// brings T numbers within `tool_count`.
FilamentCompaction build_filament_compaction(const ModelFilaments& filaments, const std::vector<int>& demoted,
                                             const DynamicPrintConfig& config, size_t tool_count);

// Renumber every filament reference in `model`, copied from `source`; references to unused slots
// become 0 (inherit). Timestamps are mirrored from `source` so apply() sees no change.
void apply_filament_compaction(Model& model, const Model& source, const FilamentCompaction& compaction);

// Gathers per-filament vectors into dense order and renumbers 1-based filament references.
// extruder_of_tool goes into filament_map later, with set_planned_filament_map().
void apply_filament_compaction(DynamicPrintConfig& config, const FilamentCompaction& compaction);

// Writes extruder_of_tool as the config's manual filament_map; does nothing when it chose no extruder.
void set_planned_filament_map(DynamicPrintConfig& config, const FilamentCompaction& compaction);

// Thrown by Print::process when the printed filaments fit the tools but a non-printing filament was
// numbered below one that prints. Applying the same inputs again renumbers so the reslice fits.
class FilamentRenumberRequired : public SlicingError
{
public:
    using SlicingError::SlicingError;
};

} // namespace Slic3r
