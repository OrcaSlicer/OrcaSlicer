#include "PrintRequest.hpp"
#include <vector>

#include <cstddef>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "slic3r/GUI/DeviceCore/DevDefs.h"

namespace Slic3r {

int filament_slot_key(const PrintRequest& request, size_t index)
{
    if (index < request.slot_keys.size())
        return request.slot_keys[index];
    const auto& slot = request.filaments.at(index).slot;
    if (!slot)
        return -1;
    // A spool holder (241-255) is keyed by its id alone.
    return slot->ams_id >= 241 && slot->ams_id <= 255 ? slot->ams_id : opcp_slot_key(slot->ams_id, slot->slot_id);
}

std::string filament_slots_json(const std::vector<FilamentAssignment>& filaments)
{
    if (filaments.empty())
        return {};
    nlohmann::json slots = nlohmann::json::array();
    for (const FilamentAssignment& filament : filaments) {
        nlohmann::json slot{{"ams_id", 0xff}, {"slot_id", 0xff}};
        if (filament.slot) {
            slot = {{"ams_id", filament.slot->ams_id}, {"slot_id", filament.slot->slot_id}};
            if (filament.slot->tool)
                slot["extruder_id"] = *filament.slot->tool;
        }
        slots.push_back(std::move(slot));
    }
    return slots.dump();
}

PrinterConnection printer_connection(const std::string& type)
{
    return type == "lan" ? PrinterConnection::Lan : type == "cloud" ? PrinterConnection::Cloud : PrinterConnection::Unknown;
}

} // namespace Slic3r
