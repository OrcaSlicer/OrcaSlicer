#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r {

// Result of translating ams_mapping2 under the confirmed SEMM assumption that
// AMS slot n is printer command T<n>. Pure and wxWidgets-free so both the agent
// and the GUI send gate can use the same validation.
struct SeMmLaneMapping
{
    bool                                   ok = true;
    std::string                            error;
    std::vector<std::pair<int, int>>       mapping; // logical T<source> -> slot/T<target>
};

// Empty, null, an empty array and a {255,255}-only array are "nothing mapped".
// A malformed entry, an address outside 0..255, an external-spool address
// (ams_id >= 240), or entries spanning more than one AMS box is refused.
inline SeMmLaneMapping parse_se_mm_lane_mapping(const std::string& ams_mapping2)
{
    SeMmLaneMapping result;

    auto fail = [&result](std::string reason) {
        result.ok    = false;
        result.error = std::move(reason);
        result.mapping.clear();
        return result;
    };

    if (ams_mapping2.empty())
        return result;

    const nlohmann::json parsed = nlohmann::json::parse(ams_mapping2, nullptr, false);
    if (parsed.is_discarded())
        return fail("ams_mapping2 is not valid JSON");
    if (parsed.is_null())
        return result;
    if (!parsed.is_array())
        return fail("ams_mapping2 is not a JSON array");

    auto read_slot = [](const nlohmann::json& value) -> std::optional<int> {
        if (!value.is_number_integer())
            return std::nullopt;
        if (value.is_number_unsigned()) {
            const auto number = value.get<std::uint64_t>();
            if (number > 255)
                return std::nullopt;
            return static_cast<int>(number);
        }
        const auto number = value.get<std::int64_t>();
        if (number < 0 || number > 255)
            return std::nullopt;
        return static_cast<int>(number);
    };

    int box_id = -1;
    for (std::size_t i = 0; i < parsed.size(); ++i) {
        const nlohmann::json& entry = parsed[i];
        if (!entry.is_object())
            return fail("entry is not an object");

        const auto ams_it  = entry.find("ams_id");
        const auto slot_it = entry.find("slot_id");
        if (ams_it == entry.end() || slot_it == entry.end())
            return fail("entry address is missing");
        const std::optional<int> ams_id  = read_slot(*ams_it);
        const std::optional<int> slot_id = read_slot(*slot_it);
        if (!ams_id || !slot_id)
            return fail("entry address is not an integer in 0..255");

        if (*ams_id == 255 && *slot_id == 255)
            continue; // unmatched/unused sentinel: no tool request

        if (i > 255)
            return fail("source tool index is outside 0..255");
        // 240..255 name an external spool, not an AMS box.
        if (*ams_id >= 240)
            return fail("external-spool address cannot be a tool mapping target");
        if (box_id < 0)
            box_id = *ams_id;
        else if (box_id != *ams_id)
            return fail("entries span more than one AMS box");

        result.mapping.push_back({static_cast<int>(i), *slot_id});
    }
    return result;
}

} // namespace Slic3r
