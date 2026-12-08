#ifndef slic3r_Updater_InstallDecision_hpp_
#define slic3r_Updater_InstallDecision_hpp_

// How the Windows helper runs the downloaded installer.
//
// A fresh install is per-user, under %LOCALAPPDATA%, so the tree is in the
// user's profile and writable by the account that runs it: an update of it needs
// no token. A tree outside the profile - Program Files, which the CPack
// installer used - is not writable, and replacing it goes through the
// administrator prompt. A shared tree that happens to be writable still takes
// that prompt, from the installer rather than from here.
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
