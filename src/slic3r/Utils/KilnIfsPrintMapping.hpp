#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace Slic3r {

// The dialog's legacy mapping is indexed by slicer tool and uses zero-based tray IDs.
// Kiln names the same lanes with one-based IFS slot numbers.
inline std::optional<std::string> kiln_ifs_mapping_script(const nlohmann::json& ifs, std::string_view selection)
{
    const auto mapping = nlohmann::json::parse(selection, nullptr, false);
    const auto count   = ifs.find("channel_count");
    const auto loaded  = ifs.find("loaded_channels");
    if (!mapping.is_array() || count == ifs.end() || !count->is_number_integer() || *count < 1 || *count > 16 ||
        loaded == ifs.end() || !loaded->is_array())
        return std::nullopt;

    const auto channels = count->get<std::size_t>();
    std::string script;
    for (std::size_t tool = 0; tool < mapping.size(); ++tool) {
        const auto& tray = mapping[tool];
        if (tray.is_number_integer() && tray == -1)
            continue; // Unused entries, including virtual mixing colors.
        if (!tray.is_number_integer() || tray < 0 || tray >= channels || tool >= channels)
            return std::nullopt;

        const auto slot = tray.get<int>() + 1;
        if (std::find(loaded->begin(), loaded->end(), slot) == loaded->end())
            return std::nullopt;
        script += "IFS_MAP_TOOL TOOL=" + std::to_string(tool) + " SLOT=" + std::to_string(slot) + '\n';
    }
    return script;
}

// Keep the original header first and keep every source byte, including line endings.
inline bool write_kiln_ifs_mapped_gcode(std::istream& source, std::ostream& destination, const std::string& script)
{
    std::string first;
    if (!std::getline(source, first))
        return false;
    const bool has_newline = !source.eof();
    const bool has_header = has_newline && !first.empty() && first.front() == ';';
    if (!has_header)
        destination << script;
    destination << first;
    if (has_newline)
        destination.put('\n');
    if (has_header)
        destination << script;
    if (has_newline) {
        std::array<char, 64 * 1024> buffer;
        do {
            source.read(buffer.data(), buffer.size());
            destination.write(buffer.data(), source.gcount());
        } while (source && destination);
    }
    return source.eof() && !source.bad() && destination.good();
}

} // namespace Slic3r
