#pragma once

#include <set>
#include <string>

namespace Slic3r { namespace GUI {

// The settings the user starred in the Process, Filament and Printer tabs. Each tab lists its
// starred settings again on a Favorites page, so the few settings someone changes often are in one
// place instead of spread over several pages.
//
// A favorite is an option key without a "#<index>" suffix, so starring a per-extruder setting
// stars it for every extruder. The keys are kept in the app config, not in presets or projects:
// favorites follow the user from preset to preset and never change what is printed.
namespace FavoriteSettings {

// The starred option keys, sorted.
const std::set<std::string>& keys();

bool is_favorite(const std::string& opt_key);

// Stars opt_key, or unstars it if it is starred, and saves the change to the app config.
// Callers refresh the UI that shows favorites; see Tab::toggle_favorite().
void toggle(const std::string& opt_key);

} // namespace FavoriteSettings

}} // namespace Slic3r::GUI
