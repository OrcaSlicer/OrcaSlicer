#pragma once

#include <algorithm>
#include <optional>
#include <string_view>

namespace Slic3r {

struct PluginOpenLink
{
    std::string_view package;
    std::string_view request;
};

inline constexpr std::string_view plugin_open_link_prefix = "orcaslicer://open-plugin/";

inline std::optional<PluginOpenLink> parse_plugin_open_link(std::string_view url)
{
    if (url.substr(0, plugin_open_link_prefix.size()) != plugin_open_link_prefix)
        return std::nullopt;
    url.remove_prefix(plugin_open_link_prefix.size());
    constexpr std::string_view separator = "?request=";
    const auto                 split = url.find(separator);
    if (split == std::string_view::npos)
        return std::nullopt;

    const PluginOpenLink link{url.substr(0, split), url.substr(split + separator.size())};
    const auto alnum = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    if (link.package.empty() || link.package.size() > 128 ||
        !std::all_of(link.package.begin(), link.package.end(), [&](char c) { return alnum(c) || c == '_'; }))
        return std::nullopt;
    if (link.request.empty() || link.request.size() > 8192 ||
        !std::all_of(link.request.begin(), link.request.end(), [&](char c) { return alnum(c) || c == '-' || c == '_'; }))
        return std::nullopt;
    return link;
}

} // namespace Slic3r
