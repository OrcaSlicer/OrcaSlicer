#ifndef slic3r_Updater_InstallDecision_hpp_
#define slic3r_Updater_InstallDecision_hpp_

// How the Windows helper runs the downloaded installer.
//
// The record in the machine hive used to decide this too: a tree the record
// named was replaced through the administrator prompt even when this user
// could write to it, because the entry had to be rewritten. An unelevated
// install now writes only inside the tree, so being unable to write it is the
// whole question.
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
