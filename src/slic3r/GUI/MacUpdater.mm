#include "MacUpdater.hpp"

#ifdef ORCA_HAVE_SPARKLE

#import <Cocoa/Cocoa.h>
#import <Sparkle/Sparkle.h>

#include <boost/log/trivial.hpp>
#include <string>

#include "GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/UpdateChannel.hpp"

namespace {

// The bundle advertises the stable feed; the nightly document sits beside it. Deriving
// the nightly URL here keeps the repository named only in version.inc.
std::string feed_for_channel(const std::string& key)
{
    if (Slic3r::update_channel_from_key(key) != Slic3r::UpdateChannel::Nightly)
        return ORCA_SPARKLE_FEED_URL;

    std::string feed = ORCA_SPARKLE_FEED_URL;
    feed.erase(feed.rfind('/') + 1);
    return feed + "appcast-nightly.xml";
}

std::string s_feed_url;
// The feed carries pre-release entries under this channel. Stable is the default channel,
// which Sparkle always reads, so only Pre-Release has to be asked for.
bool s_prerelease = false;

void refresh_feed()
{
    const std::string key = Slic3r::GUI::wxGetApp().app_config->update_channel();
    s_prerelease = Slic3r::update_channel_from_key(key) == Slic3r::UpdateChannel::PreRelease;
    s_feed_url   = feed_for_channel(key);
}

} // namespace

@interface OrcaSparkleFeedDelegate : NSObject <SPUUpdaterDelegate>
@end

@implementation OrcaSparkleFeedDelegate

- (NSString*)feedURLStringForUpdater:(SPUUpdater*)updater
{
    (void)updater;
    // Asked before every check, so a channel change needs nothing beyond the refreshed feed.
    return [NSString stringWithUTF8String:s_feed_url.c_str()];
}

- (NSSet<NSString*>*)allowedChannelsForUpdater:(SPUUpdater*)updater
{
    (void)updater;
    // nil leaves the updater on the default channel alone, which is what Stable and
    // Nightly want: nightlies are their own feed, not a channel in this one.
    return s_prerelease ? [NSSet setWithObject:@"prerelease"] : nil;
}

@end

namespace {

// Both live for the process: Sparkle expects a single updater, and an app that never
// checks creates neither of them.
OrcaSparkleFeedDelegate*      s_delegate   = nil;
SPUStandardUpdaterController* s_controller = nil;

// Sparkle reads both from the bundle. A developer build has an empty SUPublicEDKey, and
// starting the updater there would only report a broken configuration on every launch.
bool configured()
{
    NSDictionary* info = [[NSBundle mainBundle] infoDictionary];
    return [info[@"SUFeedURL"] length] > 0 && [info[@"SUPublicEDKey"] length] > 0;
}

SPUStandardUpdaterController* controller()
{
    if (s_controller != nil)
        return s_controller;
    if (!configured()) {
        BOOST_LOG_TRIVIAL(info) << "Not starting the update checker: this bundle has no SUPublicEDKey";
        return nil;
    }

    refresh_feed();
    s_delegate   = [[OrcaSparkleFeedDelegate alloc] init];
    s_controller = [[SPUStandardUpdaterController alloc] initWithStartingUpdater:YES
                                                                updaterDelegate:s_delegate
                                                             userDriverDelegate:nil];
    // The startup check and Sparkle's schedule follow the same switch: stealth mode
    // keeps the app offline.
    s_controller.updater.automaticallyChecksForUpdates =
        !Slic3r::GUI::wxGetApp().app_config->get_stealth_mode();
    return s_controller;
}

} // namespace

namespace Slic3r {
namespace GUI {
namespace MacUpdater {

void start()
{
    if (Slic3r::GUI::wxGetApp().app_config->get_stealth_mode())
        return;
    controller();
}

void check_now()
{
    SPUStandardUpdaterController* updater_controller = controller();
    if (updater_controller != nil)
        [updater_controller.updater checkForUpdates];
}

void channel_changed()
{
    refresh_feed();
}

} // namespace MacUpdater
} // namespace GUI
} // namespace Slic3r

#else // ORCA_HAVE_SPARKLE

#include <boost/log/trivial.hpp>

namespace Slic3r {
namespace GUI {
namespace MacUpdater {

void start() {}

void check_now()
{
    BOOST_LOG_TRIVIAL(warning) << "This build has no update checker: Sparkle was not found at configure time";
}

void channel_changed() {}

} // namespace MacUpdater
} // namespace GUI
} // namespace Slic3r

#endif // ORCA_HAVE_SPARKLE
