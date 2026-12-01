#pragma once

#include "Exception.hpp"

#include <cstddef>
#include <stdexcept>
#include <vector>

namespace Slic3r {

class Model;
class DynamicPrintConfig;
struct ModelFilaments;

// Orca: per-plate renumbering of project filaments to dense tool numbers for printers that only
// accept T0..T(n-1). Used mixed slots follow the physical tools.
struct FilamentCompaction
{
    // 0-based project slot per dense tool number. Empty means no renumbering.
    std::vector<int> slot_of_tool;
    // The plate's physical filaments (mixed slots expanded), 0-based, ascending.
    std::vector<int> used_slots;
    // How many used_slots are part filaments.
    size_t           certain_count = 0;

    // The dense tool number that prints a project slot, or -1 when the plate doesn't use it.
    int  tool_of_slot(int slot_0based) const;
    // The 0-based project slot behind a g-code tool; tools outside the compaction are returned unchanged.
    int  project_slot_of_tool(int tool) const;
};

// slot_of_tool stays empty unless the plate's highest physical slot exceeds tool_count; then
// physical slots are packed tier by tier (parts, features, wipe tower, tool changes, support), then
// used mixed slots. `demoted`: slots the last slice showed never print; they move to the end.
FilamentCompaction build_filament_compaction(const ModelFilaments& filaments, const std::vector<int>& demoted,
                                             const DynamicPrintConfig& config, size_t tool_count);

// Renumber every filament reference in `model`, copied from `source`; references to unused slots
// become 0 (inherit). Timestamps are mirrored from `source` so apply() sees no change.
void apply_filament_compaction(Model& model, const Model& source, const FilamentCompaction& compaction);

// Gathers per-filament vectors into dense order and renumbers 1-based filament references.
void apply_filament_compaction(DynamicPrintConfig& config, const FilamentCompaction& compaction);

// Thrown by Print::process when the printed filaments fit the tools but a non-printing filament was
// numbered below one that prints. Applying the same inputs again renumbers so the reslice fits.
class FilamentRenumberRequired : public SlicingError
{
public:
    using SlicingError::SlicingError;
};

} // namespace Slic3r
