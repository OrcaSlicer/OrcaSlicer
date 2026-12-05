#pragma once

#include <nlohmann/json.hpp>

namespace Slic3r {

class PresetBundle;

// The raw export behind the profile library (docs/HLSD/profile-library.md), from the presets the
// bundle loaded:
//   "bundles":             each vendor bundle's id and version;
//   "filaments":           every system filament product, by filament_id, with vendor, name and
//                          type;
//   "universal_filaments": the Orca Filament Library products that name no printer at all;
//   "models":              each printer model some system printer preset uses, with its bundle's
//                          display name as vendor, its model_id (empty when the profiles give
//                          none) and the nozzles that have a printer preset;
//   "printers":            every system printer preset with printer_model and printer_variant,
//                          with the filament_ids get_filament_presets_for_printer offers it.
// Two presets on one model and nozzle are both listed; scripts/profile_library.py folds them into
// the published format. The export records what was loaded and judges nothing.
nlohmann::json collect_profile_library(PresetBundle &bundle);

} // namespace Slic3r
