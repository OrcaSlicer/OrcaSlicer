#ifndef slic3r_Updater_InstallDecision_hpp_
#define slic3r_Updater_InstallDecision_hpp_

// How the Windows helper runs the downloaded installer.
//
// The helper's target is the tree this copy runs from. A per-user install makes
// it writable by the account that runs it, so that update needs no token. The
// helper prompts only when that tree is not writable, as an all-users tree under
// Program Files never is; the installer then has the token for the whole run,
// including the removal of the previous copy.
//
// Pure, so the answer is tested without Windows.

namespace Slic3r {
namespace Updater {

inline bool install_needs_elevation(bool tree_writable)
{
    return !tree_writable;
}

} // namespace Updater
} // namespace Slic3r

#endif // slic3r_Updater_InstallDecision_hpp_
