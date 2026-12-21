#ifndef slic3r_UpdateChannel_hpp_
#define slic3r_UpdateChannel_hpp_

// Resolving an update from the release list served by check-version.orcaslicer.com.
//
// Everything in here is pure: no network, no wx, no globals, no config access.
// The caller decides which channel it wants and what the running install is;
// this decides whether there is something to offer and which file it is.

#include <cstdint>
#include <string>

namespace Slic3r {

enum class UpdateChannel {
    Stable,      // the newest published release
    PreRelease,  // the newest release of any kind, alpha, beta, rc or final
};

// "stable" / "prerelease"; anything else resolves to Stable.
std::string   update_channel_key(UpdateChannel channel);
UpdateChannel update_channel_from_key(const std::string& key);

// The Sparkle channel the feed entries of this channel carry, "" when the feed's
// default channel is the right one.
std::string sparkle_channel_key(UpdateChannel channel);

// How this copy of the application was installed. Decides which artifact to
// pick and whether an in-app install is possible at all.
enum class InstallFlavour {
    WindowsInstaller,
    WindowsPortable,
    MacOSBundle,
    LinuxAppImage,
    Msix,       // Microsoft Store: updates come from the Store
    Flatpak,    // updates come from flatpak
    Other,      // distro package, source build, unknown
};

std::string   install_flavour_key(InstallFlavour flavour);
bool          in_app_install_supported(InstallFlavour flavour);
// The app cannot replace itself, but the matching asset is downloaded directly (WindowsPortable, LinuxAppImage).
bool          is_download_only(InstallFlavour flavour);

// The channel this install may offer, from the stored key. The Store only ships the
// stable channel, so a Store install is Stable whatever the setting says; the setting
// is hidden there. Read where the channel is chosen, not inside resolve_update, which
// would then report a candidate of another channel than the one asked for.
UpdateChannel effective_update_channel(const std::string& stored_key, InstallFlavour flavour);

struct UpdateAsset {
    std::string name;    // e.g. OrcaSlicer_Windows_Installer_V2.5.0_x64.exe
    std::string url;     // browser_download_url
    std::string digest;  // "sha256:<hex>", empty when the release list omits it
    int64_t     size = 0;
};

struct UpdateCandidate {
    // There is something to install right now.
    bool          available = false;
    UpdateChannel channel   = UpdateChannel::Stable;
    // The user switched channel and the candidate sorts below the running build,
    // or the two versions cannot be compared. It is still offered, because that
    // is what the switch asks for, but it is never downloaded in the background.
    bool          is_downgrade = false;
    // The user switched channel and the candidate is the same version as the
    // running build, both versions parseable and comparing equal. It is still
    // offered on a manual check, but never downloaded in the background.
    bool          same_version = false;
    // Release version, e.g. "2.5.0".
    std::string   version;
    // What the dialog shows, e.g. "2.5.0".
    std::string   version_label;
    std::string   release_url;    // html_url, for release notes and fallbacks
    std::string   release_notes;  // markdown body
    UpdateAsset   asset;
    // Why nothing is offered, for the log. Empty when available.
    std::string   reason;

    // The identity of the artifact, used for skip and for "already installed". Falls back to
    // the version when the release list carries no digest, so a skip still sticks.
    std::string   identity() const { return asset.digest.empty() ? version : asset.digest; }
};

// True when the candidate names an artifact the in-app updater can fetch and verify.
bool can_install_in_app(const UpdateCandidate& candidate, InstallFlavour flavour);

// The channel a build belongs to, from its version string, for a build installed outside
// the application and therefore carrying no recorded channel: a "-dev" version is a
// pre-release build, "-rc"/"-beta"/"-alpha" is a pre-release, anything else stable.
UpdateChannel channel_of_version(const std::string& version);

// releases_json is the array returned by /latest (GitHub releases shape).
// running_version is SoftFever_VERSION. installed_artifact and installed_channel describe
// the build that is running now (empty on the first run after this feature ships).
// A switch to another channel is offered even for a lower version, except when the
// current channel had to be inferred from running_version: then the candidate must
// not sort below the running build. A switch that sorts lower, or whose versions
// cannot be compared, is marked UpdateCandidate::is_downgrade; a switch to the
// running build's own parseable version is marked UpdateCandidate::same_version.
UpdateCandidate resolve_update(const std::string& releases_json,
                               UpdateChannel       channel,
                               const std::string&  installed_artifact,
                               const std::string&  installed_channel,
                               const std::string&  running_version,
                               InstallFlavour      flavour,
                               const std::string&  arch);

// True when this candidate is the one the user asked not to see again.
bool update_is_skipped(const UpdateCandidate& candidate,
                       const std::string&     skip_version);

// True when this candidate's reason means the running build had nothing newer to take:
// "up_to_date" outright, "no_release" when the list holds no release for the channel, and
// "no_asset_for_platform"/"no_digest" only in the sense that resolve_update offers those
// reasons as available whenever the release is newer or the channel switched, so they
// reach a caller as not-available only when it is not newer.
// Every other reason is a failed or inconclusive check, not proof of being current.
bool reason_is_up_to_date(const std::string& reason);

// The version to persist when the user skips.
void update_skip_values(const UpdateCandidate& candidate,
                        std::string&           skip_version);

// What the caller does with a candidate. A check may download on its own, but nothing
// installs until the user asks for it.
enum class UpdateAction {
    None,         // nothing to do
    Prefetch,     // fetch and verify now, notify when the artifact is ready
    NotifyReady,  // the verified artifact is in the cache: notify, or open the dialog
};

struct UpdateRequest
{
    bool available      = false;  // resolve_update() found a candidate
    bool skipped        = false;  // update_is_skipped() answered true for this check
    bool user_initiated = false;  // Help > Check for Updates
    bool download_ready = false;  // download_is_verified(): the artifact is in the cache
    bool downgrade      = false;  // the candidate sorts below the running build, or cannot be compared with it
    bool same_version   = false;  // channel switch to the running build's own parseable version
};

UpdateAction update_action(const UpdateRequest& request);

} // namespace Slic3r

#endif // slic3r_UpdateChannel_hpp_
