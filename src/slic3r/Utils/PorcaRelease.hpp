#pragma once

#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace Slic3r {

// Porca release tags are "porca-v<semver>", for example "porca-v1.0.0-beta.1".
// Returns the version part of such a tag. Date-stamped preview tags and any
// other tags in the release feed are not Porca versions and return nothing.
inline std::optional<std::string> porca_release_version(std::string_view tag)
{
    constexpr std::string_view prefix = "porca-v";
    if (tag.size() <= prefix.size() || tag.substr(0, prefix.size()) != prefix)
        return std::nullopt;
    const std::string_view version = tag.substr(prefix.size());
    if (!std::isdigit(static_cast<unsigned char>(version.front())))
        return std::nullopt;
    return std::string(version);
}

} // namespace Slic3r
