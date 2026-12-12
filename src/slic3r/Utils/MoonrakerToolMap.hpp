#pragma once

#include <string>
#include <vector>

namespace Slic3r {

// A lane of the AFC Klipper add-on and the tool commands (T0, T1, ...) that load it.
struct AfcLane
{
    std::string              name;
    std::vector<std::string> maps;
};

// Parses the send dialog's tray mapping: one entry per filament, the tray picked for it, or -1 when none.
// Returns an empty list when no filament has a tray, so the printer's own mapping is left alone.
std::vector<int> parse_tray_mapping(const std::string& ams_mapping);

// AFC publishes a lane under the tool that loads it, so a tray is tool T<tray>. Builds the SET_MAP lines
// that make tool T<n> load the lane picked for filament n. AFC swaps tools between lanes, so the lines hold
// as long as no two filaments share a lane, which AFC only allows with multiple tool mapping.
// tools: the tool commands AFC has. Returns false, with error set, when the mapping cannot be applied.
bool build_afc_map_script(const std::vector<int>&         mapping,
                          const std::vector<AfcLane>&     lanes,
                          const std::vector<std::string>& tools,
                          bool                            multiple_mapping,
                          std::string&                    script,
                          std::string&                    error);

// Happy Hare publishes a gate as its tray. Builds the MMU_TTG_MAP lines that make tool T<n> load the gate
// picked for filament n; several tools may share a gate.
std::string build_happy_hare_map_script(const std::vector<int>& mapping);

} // namespace Slic3r
