#pragma once

#include "libslic3r/ProductionPlanning.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace Slic3r {

// Null means no recognized report. An empty vector is an explicit report with
// no usable loaded slots; callers must not fall back to yesterday's palette.
inline std::optional<std::vector<LoadedFilament>> production_filament_report(const std::string& body)
{
    using Json = nlohmann::json;
    const auto json = Json::parse(body, nullptr, false);
    if (json.is_discarded()) return std::nullopt;
    const auto at = [](const Json& value, const std::string& path) -> const Json& {
        static const Json missing;
        const Json::json_pointer pointer(path);
        return value.contains(pointer) ? value.at(pointer) : missing;
    };
    const auto text = [](const Json& value) { return value.is_string() ? value.get<std::string>() : std::string{}; };
    std::vector<LoadedFilament> slots;
    const auto add = [&](std::string slot, std::string material, std::string color) {
        const auto normalized = production_color(color);
        material = production_material_name(material);
        if (normalized && !material.empty()) slots.push_back({std::move(slot), std::move(material), *normalized});
    };
    const auto& task = at(json, "/result/status/print_task_config");
    if (task.is_object() && at(task, "/filament_exist").is_array()) {
        const auto& present = task.at("filament_exist");
        if (present.size() > 64) return std::nullopt;
        for (size_t i = 0; i < present.size(); ++i) {
            if (!present[i].is_boolean() || !present[i].get<bool>()) continue;
            const auto index = "/" + std::to_string(i);
            auto material = production_material_name(text(at(task, "/filament_type" + index)));
            const auto subtype = production_material_name(text(at(task, "/filament_sub_type" + index)));
            // A subtype such as CF is a requirement, not an interchangeable PLA.
            if (material.empty()) continue;
            if (!subtype.empty() && subtype != material && subtype != "BASIC" && subtype != "NONE") {
                if (subtype == "CF" || subtype == "GF") material += "-" + subtype;
                else if (subtype == "HS" || subtype == "SNAPSPEED") material += " HIGH SPEED";
                else material += " " + subtype;
            }
            add("tool:" + std::to_string(i), material, text(at(task, "/filament_color_rgba" + index)));
        }
        return slots;
    }
    const auto& mmu = at(json, "/result/status/mmu");
    if (mmu.is_object() && at(mmu, "/gate_status").is_array()) {
        const auto& present = mmu.at("gate_status");
        if (present.size() > 64) return std::nullopt;
        for (size_t i = 0; i < present.size(); ++i) {
            if (!present[i].is_number_integer()) continue;
            const auto status = present[i].get<int>();
            if (status != 1 && status != 2) continue;
            const auto index = "/" + std::to_string(i);
            add("gate:" + std::to_string(i), text(at(mmu, "/gate_material" + index)), text(at(mmu, "/gate_color" + index)));
        }
        return slots;
    }
    const auto& variables = at(json, "/result/status/save_variables/variables");
    if (variables.is_object()) {
        for (int i = 0; i < 16; ++i) {
            const auto key = std::to_string(i);
            const auto& presence = at(json, "/result/status/box_stepper slot" + key + "/runout_button");
            if (!presence.is_number_integer() || presence.get<int>() != 0) continue;
            const auto& colors = at(variables, "/color_slot" + key);
            // Numeric dictionary indexes and multi-color spools need their own
            // decoder; never substitute PLA or white for those unknown values.
            if (!colors.is_array() || colors.size() != 1) continue;
            add("slot:" + key,
                text(at(json, "/result/status/multi_color_controller/box/box" + std::to_string(i / 4) +
                              "_filament_info_" + std::to_string(i % 4) + "_filament_type")), text(colors[0]));
        }
        return slots;
    }
    return std::nullopt;
}

// Read the original push, before native status reconstruction fills in fields
// from previous pushes. Only a fresh inventory may refresh its palette.
class BambuProductionFilamentReport {
public:
    using Clock = std::chrono::steady_clock;

    template<class ResolveMaterial>
    void update(const nlohmann::json& message, Clock::time_point received, ResolveMaterial resolve_material)
    {
        const auto& print = field(message, "print");
        if (field(print, "command") != "push_status") return;
        const bool full = field(print, "msg") == 0;
        const auto& ams = field(print, "ams");
        const auto& units = field(ams, "ams");
        if (full || (print.contains("ams") && !ams.is_object()) || ams.contains("ams") ||
            ams.contains("ams_exist_bits") || ams.contains("tray_exist_bits")) {
            m_ams.reset();
            const auto unit_bits = number(field(ams, "ams_exist_bits"), 16);
            const auto tray_bits = number(field(ams, "tray_exist_bits"), 16);
            if (unit_bits && tray_bits && units.is_array()) {
                m_ams.emplace(Report{received, {}});
                for (const auto& unit : units) {
                    const auto id = number(field(unit, "id"));
                    if (!id) continue;
                    const auto info = number(field(unit, "info"), 16);
                    if (unit.contains("info") && !info) continue;
                    const auto type = info ? *info & 0xF : DevAmsType::AMS;
                    // The binding occupies bits 8–11. Leave switch and
                    // uninitialized bindings unknown until a route is confirmed.
                    const int binding = info ? int((*info >> 8) & 0xF) : -1;
                    const int extruder = binding == MAIN_EXTRUDER_ID || binding == DEPUTY_EXTRUDER_ID ? binding : -1;
                    const auto& trays = field(unit, "tray");
                    if (!trays.is_array()) continue;
                    for (const auto& tray : trays) {
                        const auto slot = number(field(tray, "id"));
                        if (!slot) continue;
                        if (type == DevAmsType::AMS_LITE_MIXED && *slot < 4)
                            add_ams(12, AMS_LITE_MIXED_TRAY_INDEX_OFFSET + *slot, *id, *slot, tray, *unit_bits, *tray_bits, resolve_material, extruder);
                        else if (type == DevAmsType::N3S && *id >= 128 && *id <= 135 && *slot == 0)
                            add_ams(4 + *id - 128, 16 + *id - 128, *id, *slot, tray, *unit_bits, *tray_bits, resolve_material, extruder);
                        else if (type >= DevAmsType::AMS && type <= DevAmsType::N3F && *id < 4 && *slot < 4)
                            add_ams(*id, 4 * *id + *slot, *id, *slot, tray, *unit_bits, *tray_bits, resolve_material, extruder);
                    }
                }
            }
        }

        const auto& virtual_trays = field(print, "vir_slot");
        const auto& virtual_tray = field(print, "vt_tray");
        const auto& extruder = field(field(print, "device"), "extruder");
        const bool has_virtual_trays = print.contains("vir_slot") || print.contains("vt_tray");
        // Legacy printers report the extruder sensor plus current feed source.
        // Newer ones identify the source and sensor on each individual extruder.
        const auto legacy_source = number(field(ams, "tray_now"));
        const auto& sensor = field(print, "hw_switch_state");
        const auto& extruders = field(extruder, "info");
        const bool legacy = !extruder.contains("info");
        if (full || has_virtual_trays) m_external.reset();
        if (has_virtual_trays) {
            const bool loading_reported = legacy ? (sensor == 0 || sensor == 1) && legacy_source.has_value() :
                extruders.is_array() && std::any_of(extruders.begin(), extruders.end(), [](const auto& item) {
                    return number(field(item, "info")) && number(field(item, "snow"));
                });
            if (loading_reported && (virtual_trays.is_array() || virtual_tray.is_object()))
                m_external.emplace(Report{received, {}});
        }
        if (!m_external) return;

        auto external_loaded = [&](std::uint64_t id) {
            if (legacy) return id == VIRTUAL_TRAY_MAIN_ID && sensor == 1 && legacy_source == VIRTUAL_TRAY_DEPUTY_ID;
            if (extruders.is_array()) {
                for (const auto& item : extruders) {
                    const auto info = number(field(item, "info"));
                    const auto source = number(field(item, "snow"));
                    if (info && (*info & 2) && source && *source == (id << 8)) return true;
                }
            }
            return false;
        };
        if (has_virtual_trays) {
            if (virtual_trays.is_array()) {
                for (const auto& tray : virtual_trays) {
                    const auto id = number(field(tray, "id"));
                    if (id && (*id == VIRTUAL_TRAY_MAIN_ID || *id == VIRTUAL_TRAY_DEPUTY_ID) && external_loaded(*id))
                        add(m_external->slots, "external:" + std::to_string(*id), tray, resolve_material);
                }
            } else if (virtual_tray.is_object() && external_loaded(VIRTUAL_TRAY_MAIN_ID)) {
                add(m_external->slots, "external:" + std::to_string(VIRTUAL_TRAY_MAIN_ID), virtual_tray, resolve_material);
            }
        } else if (print.contains("hw_switch_state") || ams.contains("tray_now") || extruder.contains("info")) {
            // An unload or changed feed source invalidates the previous virtual
            // spool. Sensor updates never extend the age of its material/color.
            auto& slots = m_external->slots;
            slots.erase(std::remove_if(slots.begin(), slots.end(), [&](const auto& slot) {
                if (extruder.contains("info"))
                    return !external_loaded(slot.slot == "external:255" ? VIRTUAL_TRAY_MAIN_ID : VIRTUAL_TRAY_DEPUTY_ID);
                return (print.contains("hw_switch_state") && sensor != 1) ||
                    (ams.contains("tray_now") && legacy_source != VIRTUAL_TRAY_DEPUTY_ID);
            }), slots.end());
        }
    }

    std::optional<std::vector<LoadedFilament>> fresh(Clock::time_point now) const
    {
        std::optional<std::vector<LoadedFilament>> slots;
        for (const auto* report : {&m_ams, &m_external}) {
            if (!*report || now < (*report)->received || now - (*report)->received >= std::chrono::seconds(30)) continue;
            if (!slots) slots.emplace();
            slots->insert(slots->end(), (*report)->slots.begin(), (*report)->slots.end());
        }
        return slots;
    }

private:
    using Json = nlohmann::json;
    struct Report { Clock::time_point received; std::vector<LoadedFilament> slots; };
    std::optional<Report> m_ams, m_external;

    static const Json& field(const Json& value, const char* key)
    {
        static const Json missing;
        const auto item = value.find(key);
        return item != value.end() ? *item : missing;
    }
    static std::optional<std::uint64_t> number(const Json& value, int base = 10)
    {
        if (value.is_number_unsigned()) return value.get<std::uint64_t>();
        if (value.is_number_integer() && value.get<std::int64_t>() >= 0) return value.get<std::uint64_t>();
        if (!value.is_string()) return std::nullopt;
        const auto& text = value.get_ref<const std::string&>();
        std::uint64_t result = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result, base);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
        return result;
    }
    template<class ResolveMaterial>
    static void add(std::vector<LoadedFilament>& slots, std::string id, const Json& tray, ResolveMaterial resolve_material,
                    int physical_extruder = -1)
    {
        const auto& colors = field(tray, "cols");
        const auto& type = field(tray, "tray_type");
        const auto& color = field(tray, "tray_color");
        if (tray.contains("tray_slot_placeholder") || (tray.contains("cols") && (!colors.is_array() || colors.size() > 1)) ||
            !type.is_string() || !color.is_string()) return;
        const auto normalized = production_color(color.get<std::string>());
        const auto& setting = field(tray, "tray_info_idx");
        auto material = production_material_name(resolve_material(setting.is_string() ? setting.get<std::string>() : std::string{},
                                                                  type.get<std::string>()));
        if (normalized && !material.empty()) slots.push_back({std::move(id), std::move(material), *normalized, physical_extruder});
    }
    template<class ResolveMaterial>
    void add_ams(std::uint64_t unit_bit, std::uint64_t tray_bit, std::uint64_t id, std::uint64_t slot, const Json& tray,
                 std::uint64_t units, std::uint64_t trays, ResolveMaterial resolve_material, int physical_extruder)
    {
        if ((units & (std::uint64_t(1) << unit_bit)) && (trays & (std::uint64_t(1) << tray_bit)))
            add(m_ams->slots, std::to_string(id) + ":" + std::to_string(slot), tray, resolve_material, physical_extruder);
    }
};

} // namespace Slic3r
