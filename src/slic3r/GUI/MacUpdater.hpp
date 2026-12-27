#ifndef slic3r_MacUpdater_hpp_
#define slic3r_MacUpdater_hpp_

// The macOS update checker, backed by Sparkle. Sparkle owns the download, the signature
// check, the install and the relaunch; this is the whole C++ surface the rest of the GUI
// sees. The Objective-C++ is in MacUpdater.mm, behind these functions only.

namespace Slic3r {
namespace GUI {
namespace MacUpdater {

// Schedules Sparkle's periodic checks, unless the app runs in stealth mode. The updater
// itself is created on this or on the first manual check, whichever comes first.
void start();

// Help > Check for Updates.
void check_now();

// The Preferences channel changed: the next check reads the feed of the new channel.
void channel_changed();

} // namespace MacUpdater
} // namespace GUI
} // namespace Slic3r

#endif // slic3r_MacUpdater_hpp_
