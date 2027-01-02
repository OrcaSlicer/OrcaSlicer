#pragma once

#include <string>

namespace Slic3r {

// A JSON Schema (draft 2020-12) of the process, filament and machine preset files, built from the
// definitions of the settings, so it names every key, the values an enum takes and what each means.
// Unknown keys stay valid, as they are when a preset is loaded.
std::string preset_json_schema();

} // namespace Slic3r
