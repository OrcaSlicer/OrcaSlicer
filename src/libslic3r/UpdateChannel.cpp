#include "UpdateChannel.hpp"

#include "Semver.hpp"
#include "UpdateHandoff.hpp"

#include <cstdint>
#include <exception>
#include <locale>
#include <string>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r {

namespace {

using nlohmann::json;

std::string string_field(const json& object, const char* key)
{
    auto it = object.find(key);
    if (it == object.end() || !it->is_string())
        return std::string();
    return it->get<std::string>();
}

bool bool_field(const json& object, const char* key)
{
    auto it = object.find(key);
    return it != object.end() && it->is_boolean() && it->get<bool>();
}

int64_t integer_field(const json& object, const char* key)
{
    auto it = object.find(key);
    if (it == object.end() || !it->is_number())
        return 0;
    // A number above INT64_MAX parses as unsigned and get<int64_t>() throws.
    try {
        return it->get<int64_t>();
    } catch (const std::exception&) {
        return 0;
    }
}

std::string strip_version_prefix(const std::string& tag)
{
    if (!tag.empty() && (tag.front() == 'v' || tag.front() == 'V'))
        return tag.substr(1);
    return tag;
}

bool parse_tag_version(const std::string& tag, Semver& out)
{
    auto parsed = Semver::parse(strip_version_prefix(tag));
    if (!parsed)
        return false;
    out = *parsed;
    return true;
}

bool asset_is_excluded(const std::string& name)
{
    return boost::algorithm::contains(name, "profile_validator") || boost::algorithm::contains(name, "Debug_PDB") ||
           boost::algorithm::contains(name, "preset_tests");
}

bool asset_matches_arch(const std::string& name, const std::string& arch)
{
    if (arch == "x86_64")
        return boost::algorithm::contains(name, "_x64");
    if (arch == "arm64")
        return boost::algorithm::contains(name, "_arm64");
    return false;
}

bool asset_matches_flavour(const std::string& name, InstallFlavour flavour, const std::string& arch)
{
    const bool is_x64 = arch == "x86_64";
    const bool is_arm = arch == "arm64";

    switch (flavour) {
    case InstallFlavour::WindowsInstaller:
        if (!boost::algorithm::contains(name, "Windows_Installer") || !boost::algorithm::ends_with(name, ".exe"))
            return false;
        return asset_matches_arch(name, arch);
    case InstallFlavour::WindowsPortable:
        if (!boost::algorithm::contains(name, "portable") || !boost::algorithm::ends_with(name, ".zip"))
            return false;
        return asset_matches_arch(name, arch);
    case InstallFlavour::MacOSBundle:
        return boost::algorithm::contains(name, "Mac_universal") && boost::algorithm::ends_with(name, ".dmg");
    case InstallFlavour::LinuxAppImage:
        if (!boost::algorithm::ends_with(name, ".AppImage"))
            return false;
        // _belt builds are discontinued; their assets are never refreshed.
        if (boost::algorithm::contains(name, "_belt"))
            return false;
        return is_arm ? boost::algorithm::contains(name, "aarch64")
                      : (is_x64 ? !boost::algorithm::contains(name, "aarch64") : false);
    case InstallFlavour::Msix:
    case InstallFlavour::Flatpak:
    case InstallFlavour::Other:
        return false;
    }
    return false;
}

// The release asset that belongs to a channel.
bool asset_matches_channel(const std::string& name, const std::string& version)
{
    if (version.empty())
        return false;
    // Case-insensitive: the v2.3.2-rc release shipped its assets spelled V2.3.2-RC.
    // The classic locale, because the global one may fold 'I' to a dotless 'i'.
    return boost::algorithm::contains(boost::algorithm::to_lower_copy(name, std::locale::classic()),
                                      "v" + boost::algorithm::to_lower_copy(version, std::locale::classic()));
}

UpdateAsset pick_asset(const json& release, const std::string& version, InstallFlavour flavour,
                       const std::string& arch)
{
    auto assets = release.find("assets");
    if (assets == release.end() || !assets->is_array())
        return UpdateAsset();

    for (const auto& entry : *assets) {
        if (!entry.is_object())
            continue;
        const std::string name = string_field(entry, "name");
        if (name.empty() || asset_is_excluded(name))
            continue;
        if (!asset_matches_flavour(name, flavour, arch))
            continue;
        if (!asset_matches_channel(name, version))
            continue;

        UpdateAsset asset;
        asset.name   = name;
        asset.url    = string_field(entry, "browser_download_url");
        asset.digest = string_field(entry, "digest");
        asset.size   = integer_field(entry, "size");
        return asset;
    }
    return UpdateAsset();
}

bool is_newer_version(const std::string& candidate_version, const std::string& running_version)
{
    auto candidate = Semver::parse(candidate_version);
    auto running   = Semver::parse(running_version);
    if (!candidate || !running)
        return false;
    return *candidate > *running;
}

bool is_same_version(const std::string& candidate_version, const std::string& running_version)
{
    auto candidate = Semver::parse(candidate_version);
    auto running   = Semver::parse(running_version);
    if (!candidate || !running)
        return false;
    return *candidate == *running;
}

} // namespace

std::string update_channel_key(UpdateChannel channel)
{
    switch (channel) {
    case UpdateChannel::PreRelease: return "prerelease";
    case UpdateChannel::Stable:     return "stable";
    }
    return "stable";
}

UpdateChannel update_channel_from_key(const std::string& key)
{
    if (key == "prerelease")
        return UpdateChannel::PreRelease;
    return UpdateChannel::Stable;
}

UpdateChannel effective_update_channel(const std::string& stored_key, InstallFlavour flavour)
{
    if (flavour == InstallFlavour::Msix)
        return UpdateChannel::Stable;
    return update_channel_from_key(stored_key);
}

std::string sparkle_channel_key(UpdateChannel channel)
{
    // Pre-Release is a channel inside the one feed, on top of the default channel
    // Sparkle always reads.
    if (channel == UpdateChannel::PreRelease)
        return "prerelease";
    return std::string();
}

std::string install_flavour_key(InstallFlavour flavour)
{
    switch (flavour) {
    case InstallFlavour::WindowsInstaller: return "windows_installer";
    case InstallFlavour::WindowsPortable:  return "windows_portable";
    case InstallFlavour::MacOSBundle:      return "macos_bundle";
    case InstallFlavour::LinuxAppImage:    return "linux_appimage";
    case InstallFlavour::Msix:             return "msix";
    case InstallFlavour::Flatpak:          return "flatpak";
    case InstallFlavour::Other:            return "other";
    }
    return "other";
}

bool in_app_install_supported(InstallFlavour flavour)
{
    switch (flavour) {
    case InstallFlavour::WindowsInstaller:
    case InstallFlavour::MacOSBundle:
        return true;
    case InstallFlavour::WindowsPortable:
    case InstallFlavour::LinuxAppImage:
    case InstallFlavour::Msix:
    case InstallFlavour::Flatpak:
    case InstallFlavour::Other:
        return false;
    }
    return false;
}

bool is_download_only(InstallFlavour flavour)
{
    switch (flavour) {
    case InstallFlavour::WindowsPortable:
    case InstallFlavour::LinuxAppImage:
        return true;
    case InstallFlavour::WindowsInstaller:
    case InstallFlavour::MacOSBundle:
    case InstallFlavour::Msix:
    case InstallFlavour::Flatpak:
    case InstallFlavour::Other:
        return false;
    }
    return false;
}

bool can_install_in_app(const UpdateCandidate& candidate, InstallFlavour flavour)
{
    // The helper refuses a URL that is not the named asset of an OrcaSlicer release and a
    // digest it cannot verify as sha256, so deciding here lets the caller fall back to the
    // browser or the notification instead of handing that job to the helper. The helper
    // lowercases the digest (classic locale) before checking the "sha256:" prefix and
    // rejects an empty hex part afterwards, so mirror both here.
    const std::string prefix       = "sha256:";
    const std::string lower_digest = boost::algorithm::to_lower_copy(candidate.asset.digest, std::locale::classic());
    const bool        has_sha256   = lower_digest.size() > prefix.size() &&
                                     boost::algorithm::starts_with(lower_digest, prefix);
    // A zero size can never be reported complete by prepare_download_dir, so the artifact
    // would be swept and fetched again on every start.
    return in_app_install_supported(flavour) && !candidate.asset.name.empty() && !candidate.asset.url.empty() &&
           has_sha256 && is_release_download_url(candidate.asset.url, candidate.asset.name) &&
           candidate.asset.size > 0;
}

UpdateChannel channel_of_version(const std::string& version)
{
    // "-dev" first: 2.6.0-dev parses as a semver prerelease, but it is a nightly build,
    // which follows the newest release of any kind rather than only the stable ones.
    const std::string lower = boost::algorithm::to_lower_copy(version, std::locale::classic());
    if (boost::algorithm::contains(lower, "-dev") || boost::algorithm::contains(lower, "-rc") ||
        boost::algorithm::contains(lower, "-beta") || boost::algorithm::contains(lower, "-alpha"))
        return UpdateChannel::PreRelease;
    return UpdateChannel::Stable;
}

UpdateCandidate resolve_update(const std::string& releases_json,
                               UpdateChannel       channel,
                               const std::string&  installed_artifact,
                               const std::string&  installed_channel,
                               const std::string&  running_version,
                               InstallFlavour      flavour,
                               const std::string&  arch)
{
    UpdateCandidate candidate;
    candidate.channel = channel;

    // The Store only ships the stable channel.
    if (flavour == InstallFlavour::Msix && channel != UpdateChannel::Stable) {
        candidate.reason = "store_channel";
        return candidate;
    }

    // An empty body is what the update service answers when nothing is newer, and the
    // 2.5.x updater read it the same way. A proxy's empty reply cannot be told apart from
    // it, and reporting a failed check every time is worse than offering nothing.
    if (boost::algorithm::trim_copy(releases_json).empty()) {
        candidate.reason = "up_to_date";
        return candidate;
    }

    json releases;
    try {
        releases = json::parse(releases_json);
    } catch (const std::exception&) {
        // Not a release list at all: the caller treats this as a failed check, not as
        // "nothing newer", so a proxy's page or a truncated reply keeps the offer alive.
        candidate.reason = "unreadable";
        return candidate;
    }
    if (releases.is_object() && !string_field(releases, "tag_name").empty()) {
        // A custom version_check_url endpoint may return the single newest release
        // as one object rather than a list; treat it as a one-element list. The
        // tag_name gate matters because error bodies are objects too: a GitHub
        // {"message":"rate limited"} reply must stay unreadable, not become an
        // empty release list.
        releases = json::array({releases});
    }
    if (!releases.is_array()) {
        candidate.reason = "unreadable";
        return candidate;
    }

    const json* release = nullptr;
    // Stable never offers a prerelease. Pre-Release offers the newest release of
    // either kind. The nightly release is not semver, so neither channel picks it up.
    Semver best;
    for (const auto& entry : releases) {
        if (!entry.is_object())
            continue;
        Semver parsed;
        if (!parse_tag_version(string_field(entry, "tag_name"), parsed))
            continue;
        // Stable never offers a prerelease, whichever way the entry says so. The flag is one
        // checkbox on the release page and is often missed, while the version suffix is what
        // channel_of_version() reads everywhere else.
        if (channel == UpdateChannel::Stable && (bool_field(entry, "prerelease") || parsed.prerelease() != nullptr))
            continue;
        if (release == nullptr || parsed > best) {
            best    = parsed;
            release = &entry;
        }
    }
    if (release == nullptr) {
        candidate.reason = "no_release";
        return candidate;
    }
    candidate.version       = strip_version_prefix(string_field(*release, "tag_name"));
    candidate.version_label = candidate.version;

    candidate.release_url   = string_field(*release, "html_url");
    candidate.release_notes = string_field(*release, "body");
    candidate.asset         = pick_asset(*release, candidate.version, flavour, arch);

    // Switching channel normally offers that channel's current artifact even when it sorts
    // lower. Pre-Release is the exception: its candidate is the newest release of any kind,
    // so the override could only hand back something older than what is running.
    // A build installed by hand has no recorded channel, so its version says where it came from.
    const bool        inferred_channel = installed_channel.empty();
    const std::string source_channel =
        inferred_channel ? update_channel_key(channel_of_version(running_version)) : installed_channel;
    bool channel_switch = channel != UpdateChannel::PreRelease && source_channel != update_channel_key(channel);
    // An inferred switch must not downgrade: it would otherwise offer a hand-installed
    // 2.6.0-rc1 the newest stable, and a click would replace a newer build with an older one.
    // A version that cannot be compared takes no switch either: offering a channel's current
    // build without an ordering test is the same downgrade.
    if (channel_switch && inferred_channel)
        channel_switch = is_newer_version(candidate.version, running_version);

    bool release_is_newer = is_newer_version(candidate.version, running_version);
    bool release_is_same  = is_same_version(candidate.version, running_version);
    // A switch that does not sort above the running build is still offered,
    // because that is what the user asked for, but it must be called out:
    // strictly older is a downgrade, and so is a version that cannot be
    // compared at all (fail closed, as the inferred-channel path above does).
    // Only a parseable-equal version is neither: it is a same_version switch,
    // a repair/reinstall of that version, offered on a manual check but never
    // fetched in the background.
    candidate.same_version = channel_switch && release_is_same;
    candidate.is_downgrade = channel_switch && !release_is_newer && !release_is_same;

    // Whether the release itself is worth offering, whether or not an asset fits this flavour.
    if (candidate.asset.name.empty() || candidate.asset.digest.empty()) {
        // Offer the release even without an installable asset: the caller opens the Store or
        // the release page instead, so the update is not hidden forever.
        candidate.reason    = candidate.asset.name.empty() ? "no_asset_for_platform" : "no_digest";
        candidate.available = release_is_newer || channel_switch;
        return candidate;
    }
    // The digest identifies which artifact installed this build. It is trusted only while
    // the release is not newer than the running build: a downgrade or a repair leaves the
    // old digest behind, and trusting it would hide every newer release.
    if (!installed_artifact.empty() && installed_artifact == candidate.asset.digest && !release_is_newer) {
        candidate.reason = "up_to_date";
        return candidate;
    }
    if (channel_switch) {
        candidate.available = true;
        candidate.reason    = "channel_switch";
        return candidate;
    }
    if (!release_is_newer) {
        candidate.reason = "up_to_date";
        return candidate;
    }

    candidate.available = true;
    return candidate;
}

bool update_is_skipped(const UpdateCandidate& candidate,
                       const std::string&     skip_version)
{
    if (skip_version.empty() || candidate.version.empty())
        return false;
    auto candidate_semver = Semver::parse(candidate.version);
    auto skipped_semver   = Semver::parse(skip_version);
    if (candidate_semver && skipped_semver)
        return *candidate_semver <= *skipped_semver;
    return candidate.version <= skip_version;
}

bool reason_is_up_to_date(const std::string& reason)
{
    // no_release: the list holds nothing this channel can offer, which is as conclusive
    // as being current. A manual check says so instead of reporting a failed check.
    return reason == "up_to_date" || reason == "no_release" || reason == "no_asset_for_platform" ||
           reason == "no_digest";
}

void update_skip_values(const UpdateCandidate& candidate,
                        std::string&           skip_version)
{
    skip_version = candidate.version;
}

UpdateAction update_action(const UpdateRequest& request)
{
    if (!request.available)
        return UpdateAction::None;

    // A manual check ignores a skip: its dialog decides, and the user can still decline there.
    if (request.skipped && !request.user_initiated)
        return UpdateAction::None;

    // A switch that goes back in version, or to the same version, is never
    // fetched in the background: the user has to see it and ask for it.
    if ((request.downgrade || request.same_version) && !request.user_initiated)
        return UpdateAction::None;

    if (request.download_ready)
        return UpdateAction::NotifyReady;

    return UpdateAction::Prefetch;
}

} // namespace Slic3r
