#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {
struct ElegooCanvasSlot {
    unsigned canvas, tray;
    std::string material, color;
    std::string spool_details; // Other identifying fields present in a reviewed printer report.
};
inline bool elegoo_canvas_text_matches(const std::string& lhs, const std::string& rhs)
{
    return lhs.size() == rhs.size() && std::equal(lhs.begin(), lhs.end(), rhs.begin(), [](unsigned char a, unsigned char b) {
        return std::tolower(a) == std::tolower(b);
    });
}
inline bool elegoo_canvas_material_matches(const ElegooCanvasSlot& slot, const std::string& type)
{
    return !slot.material.empty() && !slot.color.empty() && elegoo_canvas_text_matches(slot.material, type);
}
struct ElegooCanvasResult {
    std::vector<ElegooCanvasSlot> slots;
    std::string error;
};
struct ElegooPrintMapping {
    size_t tool;
    ElegooCanvasSlot slot;
};

struct ElegooPlateFilament {
    size_t tool;
    std::string material, color;
};

struct ElegooTrayChoices {
    std::vector<ElegooCanvasSlot> slots;
    std::optional<size_t> suggested;
};

inline ElegooTrayChoices elegoo_tray_choices(const ElegooPlateFilament& filament, const std::vector<ElegooCanvasSlot>& loaded)
{
    ElegooTrayChoices choices;
    size_t exact = 0;
    for (const auto& slot : loaded) {
        if (!elegoo_canvas_material_matches(slot, filament.material)) continue;
        if (elegoo_canvas_text_matches(slot.color, filament.color)) {
            choices.suggested = choices.slots.size();
            ++exact;
        }
        choices.slots.push_back(slot);
    }
    if (exact != 1) choices.suggested.reset();
    return choices;
}
} // namespace Slic3r
