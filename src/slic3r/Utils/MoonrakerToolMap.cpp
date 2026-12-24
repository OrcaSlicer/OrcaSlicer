#include "MoonrakerToolMap.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r {

namespace {

std::string tool_command(int tool) { return "T" + std::to_string(tool); }

// A lane name goes into a G-code line, so it must be a single word.
bool is_gcode_word(const std::string& value)
{
    return !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-' || c == '.';
    });
}

} // namespace

std::vector<int> parse_tray_mapping(const std::string& ams_mapping)
{
    const auto json = nlohmann::json::parse(ams_mapping, nullptr, false);
    if (!json.is_array())
        return {};

    std::vector<int> mapping;
    mapping.reserve(json.size());
    bool any = false;
    for (const auto& entry : json) {
        const int tray = entry.is_number_integer() ? entry.get<int>() : -1;
        mapping.push_back(tray < 0 ? -1 : tray);
        any = any || tray >= 0;
    }
    return any ? mapping : std::vector<int>();
}

bool build_afc_map_script(const std::vector<int>&         mapping,
                          const std::vector<AfcLane>&     lanes,
                          const std::vector<std::string>& tools,
                          bool                            multiple_mapping,
                          std::string&                    script,
                          std::string&                    error)
{
    script.clear();

    std::set<std::string> known_tools;
    for (const std::string& tool : tools)
        known_tools.insert(boost::to_upper_copy(tool));

    // The lane each tool loads, as the printer reported it before any of the lines run
    std::map<std::string, const AfcLane*> lane_of_tool;
    for (const AfcLane& lane : lanes)
        for (const std::string& tool : lane.maps)
            lane_of_tool[boost::to_upper_copy(tool)] = &lane;

    std::map<const AfcLane*, int> filament_of_lane;
    for (int filament = 0; filament < int(mapping.size()); ++filament) {
        if (mapping[filament] < 0)
            continue;
        const std::string tool = tool_command(filament);
        if (known_tools.count(tool) == 0) {
            error = "AFC has no tool " + tool + " for filament " + std::to_string(filament + 1);
            return false;
        }
        const auto lane_it = lane_of_tool.find(tool_command(mapping[filament]));
        if (lane_it == lane_of_tool.end()) {
            error = "No AFC lane loads " + tool_command(mapping[filament]) + ", picked for filament " + std::to_string(filament + 1) +
                    ". Sync the filaments again.";
            return false;
        }
        const AfcLane& lane = *lane_it->second;
        if (!is_gcode_word(lane.name)) {
            error = "AFC lane name \"" + lane.name + "\" can't be used in a command";
            return false;
        }
        if (const auto [it, inserted] = filament_of_lane.emplace(&lane, filament); !inserted && !multiple_mapping) {
            error = "Filaments " + std::to_string(it->second + 1) + " and " + std::to_string(filament + 1) + " both use AFC lane " +
                    lane.name + ", which needs multiple tool mapping turned on in AFC";
            return false;
        }
        const bool already_mapped = std::any_of(lane.maps.begin(), lane.maps.end(),
                                                [&tool](const std::string& map) { return boost::to_upper_copy(map) == tool; });
        if (already_mapped)
            continue;
        if (!script.empty())
            script += '\n';
        script += "SET_MAP LANE=" + lane.name + " MAP=" + tool;
    }
    return true;
}

std::string build_happy_hare_map_script(const std::vector<int>& mapping)
{
    std::string script;
    for (int filament = 0; filament < int(mapping.size()); ++filament) {
        if (mapping[filament] < 0)
            continue;
        if (!script.empty())
            script += '\n';
        script += "MMU_TTG_MAP TOOL=" + std::to_string(filament) + " GATE=" + std::to_string(mapping[filament]) + " QUIET=1";
    }
    return script;
}

} // namespace Slic3r
