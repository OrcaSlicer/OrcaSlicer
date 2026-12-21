#ifndef slic3r_Updater_InstallPlatform_hpp_
#define slic3r_Updater_InstallPlatform_hpp_

// Per-platform halves of apply_update(). Exactly one is compiled for real in a
// given binary; the others compile to nothing so the target builds everywhere.

#include <string>

#include "libslic3r/UpdateHandoff.hpp"
#include "slic3r/UpdateHelper/InstallApply.hpp"

namespace Slic3r {
namespace Updater {

// Returns false with `error` filled when the install did not happen, or when it
// failed after the previous copy was removed. Starts the new build once it is in
// place.
bool apply_windows_install(const UpdateHandoff& handoff, const std::string& artifact_path, ProgressSink& sink, std::string& error);

// Shared: launch the new build detached.
bool launch_detached(const std::string& exe_path, std::string& error);

} // namespace Updater
} // namespace Slic3r

#endif // slic3r_Updater_InstallPlatform_hpp_
