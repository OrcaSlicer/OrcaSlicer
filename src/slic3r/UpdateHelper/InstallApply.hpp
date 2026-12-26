#ifndef slic3r_Updater_InstallApply_hpp_
#define slic3r_Updater_InstallApply_hpp_

// The seam between the updater window/downloader and the per-platform install.
// Keeping it this small is what lets each platform's install be written and
// reviewed on its own.

#include <functional>
#include <string>

#include "libslic3r/UpdateHandoff.hpp"

namespace Slic3r {
namespace Updater {

enum class Stage {
    Idle,
    Downloading,
    Verifying,
    Installing,
    Launching,
    Failed,
    Done,
};

const char* stage_key(Stage stage); // "downloading", "verifying", ... for logs

// Everything the install needs from the window: progress reports and a way to
// notice that the user cancelled. Cancelling is only honoured before the install
// starts; once installing begins the call runs to completion or failure.
struct ProgressSink
{
    std::function<void(Stage, int percent, const std::string& message)> report;
    std::function<bool()> cancelled;
    // Called once the new build is in place and recorded, immediately before it is
    // started: the helper releases the install lock here so the new build's own startup
    // can settle the install records instead of finding the lock still held.
    std::function<void()> release_lock;
    // Called when the previous copy was removed but the new version is not in
    // place: the tree must not be started again, even when an executable file
    // is still there beside the files that are gone.
    std::function<void()> previous_copy_removed;

    void say(Stage stage, int percent, const std::string& message) const
    {
        if (report)
            report(stage, percent, message);
    }
};

// Verified artifact in hand: install it into the tree described by `handoff`,
// record it, and launch the new build. Returns false with `error` filled when
// nothing was changed, or when it failed after the previous copy was removed.
bool apply_update(const UpdateHandoff& handoff,
                  const std::string&   artifact_path,
                  ProgressSink&        sink,
                  std::string&         error);

} // namespace Updater
} // namespace Slic3r

#endif // slic3r_Updater_InstallApply_hpp_
