#ifndef slic3r_BambuFilamentIds_hpp_
#define slic3r_BambuFilamentIds_hpp_

#include <string>
#include <unordered_map>

namespace Slic3r {

// Orca mints its own filament ids ("OFoiVqVM") and keeps Bambu's catalog ids ("GFA00") for every
// filament it ships in resources/printers/bambu_filament_ids.json. Keyed both ways. Loaded once per
// process, on first use. A missing or malformed file logs once and leaves both maps empty, so every
// translation degrades to identity.
struct BambuFilamentIdMap
{
    std::unordered_map<std::string, std::string> to_bambu, to_orca;
};
const BambuFilamentIdMap &bambu_filament_id_map();

// Bambu's catalog id of an Orca filament id, or the id as it is when the map has no row for it.
std::string bambu_filament_id(const std::string &orca_filament_id);

} // namespace Slic3r

#endif // slic3r_BambuFilamentIds_hpp_
