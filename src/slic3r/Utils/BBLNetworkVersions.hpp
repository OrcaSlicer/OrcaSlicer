#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "libslic3r/AppConfig.hpp"

namespace Slic3r {

#define BAMBU_NETWORK_LIBRARY               "bambu_networking"
#define BAMBU_NETWORK_AGENT_NAME            "bambu_network_agent"

// The plug-in ABI generation a library speaks. Generations differ in by-value struct layouts and
// function signatures, so a call must go through the matching typedefs (see BBLPrinterAgent) -
// the wrong one corrupts the stack rather than failing cleanly.
enum class NetworkAbi {
    Unsupported, // no generation in this build can call it - never dispatch through it
    Legacy,      // 01.10.01: PrintParams_Legacy; send_message/send_message_to_printer take no flag
    V0203,       // 02.03.00: PrintParams_0203; bind takes no dev_model
    Current,     // 02.08.04: the layouts and signatures this build declares directly
};

struct NetworkLibraryVersion {
    const char* version;
    const char* display_name;
    const char* url_override;
    bool is_latest;
    const char* warning;
    NetworkAbi abi;
};

// Every row names the generation that can call it, so a series can never be offered without a
// host-side ABI for it. Series with no generation - 02.08.01 (whose PrintParams lacks the
// queue_plate_id that 02.08.02 appended, and whose malformed bind table macOS 27 refuses to
// load), 02.01.01, 02.00.02 and older - must stay out; is_supported_network_version() is the
// gate that keeps them from loading.
static const NetworkLibraryVersion AVAILABLE_NETWORK_VERSIONS[] = {
    {"02.08.04", "02.08.04", nullptr, true, nullptr, NetworkAbi::Current},
    {"02.03.00", "02.03.00", nullptr, false,
     "An older plug-in series. Features that need newer plug-in support, such as print-failure "
     "snapshots in the device error dialog, are unavailable.", NetworkAbi::V0203},
    {BAMBU_NETWORK_AGENT_VERSION_LEGACY, BAMBU_NETWORK_AGENT_VERSION_LEGACY " (legacy)", nullptr, false, nullptr, NetworkAbi::Legacy},
};

static const size_t AVAILABLE_NETWORK_VERSIONS_COUNT = sizeof(AVAILABLE_NETWORK_VERSIONS) / sizeof(AVAILABLE_NETWORK_VERSIONS[0]);

inline const char* get_latest_network_version() {
    for (size_t i = 0; i < AVAILABLE_NETWORK_VERSIONS_COUNT; ++i) {
        if (AVAILABLE_NETWORK_VERSIONS[i].is_latest)
            return AVAILABLE_NETWORK_VERSIONS[i].version;
    }
    return AVAILABLE_NETWORK_VERSIONS[0].version;
}

// The AA.BB.CC series of a modern version string - the plug-in's stored identity. The 4th
// component is only which build of the series happens to be installed and is read live from
// the loaded plug-in for display. Legacy keeps its exact string (the shim matches exactly).
inline std::string network_plugin_series(const std::string& version) {
    if (version.empty() || version == BAMBU_NETWORK_AGENT_VERSION_LEGACY)
        return version;
    return version.size() >= 8 ? version.substr(0, 8) : version;
}

// Index of the whitelist entry that can load this version: an exact match, or a build of the same
// AA.BB.CC series as a non-legacy entry (the ABI is stable within a series, and the OTA sync only
// installs same-series updates). Legacy matches exactly only - a sibling build of that series
// would come through the modern layout. AVAILABLE_NETWORK_VERSIONS_COUNT when nothing matches.
inline size_t find_network_version_index(const std::string& version) {
    const std::string series = network_plugin_series(version);
    for (size_t i = 0; i < AVAILABLE_NETWORK_VERSIONS_COUNT; ++i) {
        const std::string base = AVAILABLE_NETWORK_VERSIONS[i].version;
        if (version == base)
            return i;
        if (base == BAMBU_NETWORK_AGENT_VERSION_LEGACY)
            continue;
        if (series == base)
            return i;
    }
    return AVAILABLE_NETWORK_VERSIONS_COUNT;
}

// True when a whitelisted series can load the version through an ABI this build implements.
inline bool is_supported_network_version(const std::string& version) {
    return find_network_version_index(version) < AVAILABLE_NETWORK_VERSIONS_COUNT;
}

// The generation to call a loaded library through. Unsupported for anything the load gate rejects,
// so a mislabelled library reaches no plug-in call instead of a layout it does not share.
inline NetworkAbi network_plugin_abi(const std::string& version) {
    const size_t i = find_network_version_index(version);
    return i < AVAILABLE_NETWORK_VERSIONS_COUNT ? AVAILABLE_NETWORK_VERSIONS[i].abi : NetworkAbi::Unsupported;
}

struct NetworkLibraryVersionInfo {
    std::string version;
    std::string base_version;
    std::string suffix;
    std::string display_name;
    std::string url_override;
    bool is_latest;
    std::string warning;
    bool is_discovered;
    // Whether this is the build currently loaded in this session. Deliberately not
    // "present on disk": switching versions leaves the previous library in place, so
    // an on-disk test marks every version ever selected.
    bool is_loaded = false;

    static NetworkLibraryVersionInfo from_static(const NetworkLibraryVersion& v) {
        return {
            v.version,
            v.version,
            "",
            v.display_name,
            v.url_override ? v.url_override : "",
            false, // assigned by get_all_available_versions() once the list is sorted
            v.warning ? v.warning : "",
            false
        };
    }

    static NetworkLibraryVersionInfo from_discovered(const std::string& full_version,
                                                      const std::string& base,
                                                      const std::string& sfx) {
        return {full_version, base, sfx, full_version, "", false, "", true};
    }
};

inline std::string extract_base_version(const std::string& full_version) {
    auto pos = full_version.find('-');
    return (pos == std::string::npos) ? full_version : full_version.substr(0, pos);
}

inline std::string extract_suffix(const std::string& full_version) {
    auto pos = full_version.find('-');
    return (pos == std::string::npos) ? "" : full_version.substr(pos + 1);
}

// True when the version is a pure dotted-numeric build (AA.BB.CC or AA.BB.CC.DD) whose identity
// collapses to its series - the managed/OTA build. Legacy and any custom-named build
// (02.08.01_custom, 02.08.01.52-dev) are NOT managed: they are genuinely distinct files kept
// under their own name and never folded into the series entry.
inline bool is_series_managed_version(const std::string& version) {
    if (version.empty() || version == BAMBU_NETWORK_AGENT_VERSION_LEGACY)
        return false;
    return version.find_first_not_of("0123456789.") == std::string::npos;
}

// Selectable versions, newest first. Marks the entry matching the plug-in currently
// loaded in this session.
std::vector<NetworkLibraryVersionInfo> get_all_available_versions();
// Same list, resolving is_loaded against an explicitly supplied version rather than the
// live plug-in. Pass an empty string for "nothing loaded".
std::vector<NetworkLibraryVersionInfo> get_all_available_versions(const std::string& loaded_version);

} // namespace Slic3r
