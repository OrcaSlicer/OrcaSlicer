#include "HardwareRegistry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

namespace Slic3r {

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

std::string to_upper(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return value;
}

/// Deep-merge child JSON object onto parent JSON object (child keys win; nested
/// objects such as "materials" or "max_volumetric_flow_mm3_s" merge key-by-key).
json merge_json_objects(const json& parent, const json& child) {
    json result = parent;
    for (auto it = child.begin(); it != child.end(); ++it) {
        if (it.value().is_object() && result.contains(it.key()) && result[it.key()].is_object()) {
            result[it.key()] = merge_json_objects(result[it.key()], it.value());
        } else {
            result[it.key()] = it.value();
        }
    }
    return result;
}

/// Read all *.json files in `dir` into a map keyed by profile `id` (or filename stem).
void collect_raw_json(const fs::path& dir, std::map<std::string, json>& out) {
    if (dir.empty() || !fs::exists(dir) || !fs::is_directory(dir)) {
        return;
    }
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") {
            continue;
        }
        std::ifstream stream(entry.path());
        if (!stream.is_open()) {
            continue;
        }
        json doc;
        stream >> doc;
        if (!doc.is_object()) {
            continue;
        }
        std::string id = doc.value("id", entry.path().stem().string());
        doc["id"] = id;
        // User directory is loaded after system directory, so assigning here lets
        // user profiles cleanly override system profiles with the same ID.
        out[id] = std::move(doc);
    }
}

/// Resolve `"inherits"` chains recursively while detecting inheritance cycles.
json resolve_inheritance(const std::string& id,
                         const std::map<std::string, json>& raw_map,
                         std::set<std::string>& visiting) {
    if (!visiting.insert(id).second) {
        throw std::runtime_error("Cyclic hardware profile inheritance detected at: " + id);
    }
    const json& current = raw_map.at(id);
    std::string parent_id = current.value("inherits", std::string{});
    if (parent_id.empty() || raw_map.find(parent_id) == raw_map.end()) {
        visiting.erase(id);
        return current;
    }
    json resolved_parent = resolve_inheritance(parent_id, raw_map, visiting);
    visiting.erase(id);
    json merged = merge_json_objects(resolved_parent, current);
    merged["id"] = id;
    merged["inherits"] = parent_id;
    return merged;
}

CustomPlateProfile parse_plate(const json& doc) {
    CustomPlateProfile p;
    p.id = doc.value("id", std::string{});
    p.name = doc.value("name", p.id);
    p.vendor = doc.value("vendor", std::string{});
    p.inherits = doc.value("inherits", std::string{});
    p.base_bed_type = doc.value("base_bed_type", std::string{"High Temp Plate"});
    p.notes = doc.value("notes", std::string{});
    if (doc.contains("z_offset_mm") && !doc["z_offset_mm"].is_null()) {
        p.z_offset_mm = doc["z_offset_mm"].get<double>();
    }
    if (doc.contains("materials") && doc["materials"].is_object()) {
        for (auto it = doc["materials"].begin(); it != doc["materials"].end(); ++it) {
            const std::string mat_key = to_upper(it.key());
            if (it.value().is_object()) {
                int initial_c = it.value().value("initial_c", 0);
                int bed_c = it.value().value("bed_c", initial_c);
                p.materials[mat_key] = MaterialBedTemp{initial_c, bed_c};
            } else if (it.value().is_number_integer()) {
                int t = it.value().get<int>();
                p.materials[mat_key] = MaterialBedTemp{t, t};
            }
        }
    }
    return p;
}

CustomHotendProfile parse_hotend(const json& doc) {
    CustomHotendProfile h;
    h.id = doc.value("id", std::string{});
    h.name = doc.value("name", h.id);
    h.vendor = doc.value("vendor", std::string{});
    h.inherits = doc.value("inherits", std::string{});
    h.nozzle_diameter_mm = doc.value("nozzle_diameter_mm", 0.4);
    h.nozzle_material = doc.value("nozzle_material", std::string{"Brass"});
    h.nozzle_temp_offset_c = doc.value("nozzle_temp_offset_c", 0);
    h.notes = doc.value("notes", std::string{});
    if (doc.contains("z_offset_mm") && !doc["z_offset_mm"].is_null()) {
        h.z_offset_mm = doc["z_offset_mm"].get<double>();
    }
    if (doc.contains("max_volumetric_flow_mm3_s") && doc["max_volumetric_flow_mm3_s"].is_object()) {
        for (auto it = doc["max_volumetric_flow_mm3_s"].begin();
             it != doc["max_volumetric_flow_mm3_s"].end(); ++it) {
            if (it.value().is_number()) {
                h.max_volumetric_flow_mm3_s[to_upper(it.key())] = it.value().get<double>();
            }
        }
    }
    return h;
}

} // namespace

HardwareRegistry& HardwareRegistry::global() {
    static HardwareRegistry instance;
    return instance;
}

void HardwareRegistry::clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_plates.clear();
    m_hotends.clear();
}

std::map<std::string, CustomPlateProfile> HardwareRegistry::plates() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_plates;
}

std::map<std::string, CustomHotendProfile> HardwareRegistry::hotends() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_hotends;
}

void HardwareRegistry::load(const fs::path& system_dir, const fs::path& user_dir) {
    std::map<std::string, CustomPlateProfile> loaded_plates;
    std::map<std::string, CustomHotendProfile> loaded_hotends;

    std::map<std::string, json> raw_plates;
    collect_raw_json(system_dir / "plates", raw_plates);
    collect_raw_json(user_dir / "plates", raw_plates);

    for (const auto& [id, _] : raw_plates) {
        std::set<std::string> visiting;
        json resolved = resolve_inheritance(id, raw_plates, visiting);
        if (resolved.value("instantiation", true)) {
            loaded_plates[id] = parse_plate(resolved);
        }
    }

    std::map<std::string, json> raw_hotends;
    collect_raw_json(system_dir / "hotends", raw_hotends);
    collect_raw_json(user_dir / "hotends", raw_hotends);

    for (const auto& [id, _] : raw_hotends) {
        std::set<std::string> visiting;
        json resolved = resolve_inheritance(id, raw_hotends, visiting);
        if (resolved.value("instantiation", true)) {
            loaded_hotends[id] = parse_hotend(resolved);
        }
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_plates = std::move(loaded_plates);
    m_hotends = std::move(loaded_hotends);
}

std::optional<CustomPlateProfile> HardwareRegistry::get_plate(const std::string& id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_plates.find(id);
    if (it == m_plates.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<CustomHotendProfile> HardwareRegistry::get_hotend(const std::string& id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_hotends.find(id);
    if (it == m_hotends.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::string HardwareRegistry::normalize_material(const std::string& raw_filament_type) {
    std::string up = to_upper(raw_filament_type);
    if (up.find("PETG") != std::string::npos) return "PETG";
    if (up.find("PLA") != std::string::npos) return "PLA";
    if (up.find("TPU") != std::string::npos || up.find("TPE") != std::string::npos) return "TPU";
    if (up.find("ASA") != std::string::npos) return "ASA";
    if (up.find("ABS") != std::string::npos) return "ABS";
    if (up.find("PC") != std::string::npos) return "PC";
    if (up == "PA" || up.rfind("PA-", 0) == 0 || up.rfind("PA6", 0) == 0 ||
        up.rfind("PA12", 0) == 0 || up.rfind("PAHT", 0) == 0) {
        return "PA";
    }
    return up;
}

std::optional<MaterialBedTemp> HardwareRegistry::parse_filament_plate_override(
    const std::string& override_json, const std::string& plate_id) {
    if (override_json.empty() || plate_id.empty()) {
        return std::nullopt;
    }
    try {
        json doc = json::parse(override_json);
        if (!doc.is_object() || !doc.contains(plate_id)) {
            return std::nullopt;
        }
        const json& entry = doc.at(plate_id);
        if (entry.is_array() && entry.size() >= 2 && entry[0].is_number_integer() &&
            entry[1].is_number_integer()) {
            return MaterialBedTemp{entry[0].get<int>(), entry[1].get<int>()};
        }
        if (entry.is_object()) {
            int init_c = entry.value("initial_c", 0);
            int bed_c = entry.value("bed_c", init_c);
            return MaterialBedTemp{init_c, bed_c};
        }
    } catch (const json::exception&) {
        return std::nullopt;
    }
    return std::nullopt;
}

std::string HardwareRegistry::set_filament_plate_override(const std::string& override_json,
                                                          const std::string& plate_id,
                                                          int initial_layer_c,
                                                          int bed_c) {
    json doc = json::object();
    if (!override_json.empty()) {
        try {
            json parsed = json::parse(override_json);
            if (parsed.is_object()) {
                doc = std::move(parsed);
            }
        } catch (const json::exception&) {
            doc = json::object();
        }
    }
    doc[plate_id] = json::array({initial_layer_c, bed_c});
    return doc.dump();
}

std::optional<int> HardwareRegistry::resolve_bed_temp_c(
    const std::string& plate_id,
    const std::string& filament_type,
    bool initial_layer,
    const std::string& filament_override_json) const {
    if (auto ov = parse_filament_plate_override(filament_override_json, plate_id)) {
        return initial_layer ? ov->initial_layer_c : ov->bed_c;
    }
    auto plate = get_plate(plate_id);
    if (!plate) {
        return std::nullopt;
    }
    std::string key = normalize_material(filament_type);
    auto it = plate->materials.find(key);
    if (it == plate->materials.end()) {
        return std::nullopt;
    }
    return initial_layer ? it->second.initial_layer_c : it->second.bed_c;
}

int HardwareRegistry::resolve_nozzle_temp_offset_c(const std::string& hotend_id) const {
    auto hotend = get_hotend(hotend_id);
    return hotend ? hotend->nozzle_temp_offset_c : 0;
}

std::optional<int> HardwareRegistry::apply_nozzle_temp_offset_c(const std::string& hotend_id,
                                                                double raw_nozzle_temp_c) const {
    int offset = resolve_nozzle_temp_offset_c(hotend_id);
    if (offset == 0 || raw_nozzle_temp_c < kMinPrintingNozzleTempC) {
        return std::nullopt;
    }
    int adjusted = static_cast<int>(std::lround(raw_nozzle_temp_c + offset));
    return std::min(kMaxSafeNozzleTempC, adjusted);
}

std::optional<double> HardwareRegistry::resolve_combined_z_offset_mm(
    const std::string& plate_id, const std::string& hotend_id) const {
    auto plate = get_plate(plate_id);
    auto hotend = get_hotend(hotend_id);
    std::optional<double> plate_z = plate ? plate->z_offset_mm : std::nullopt;
    std::optional<double> hotend_z = hotend ? hotend->z_offset_mm : std::nullopt;

    if (!plate_z.has_value() && (!hotend_z.has_value() || *hotend_z == 0.0)) {
        return std::nullopt;
    }
    return plate_z.value_or(0.0) + hotend_z.value_or(0.0);
}

} // namespace Slic3r
