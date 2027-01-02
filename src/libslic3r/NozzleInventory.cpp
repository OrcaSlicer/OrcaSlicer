#include "NozzleInventory.hpp"

#include "AppConfig.hpp"
#include "Config.hpp"
#include "LocalesUtils.hpp"
#include "Preset.hpp"
#include "PrintConfig.hpp"

#include <algorithm>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <cmath>
#include <cstddef>
#include <exception>
#include <string>
#include <optional>
#include <map>
#include <utility>
#include <boost/algorithm/string.hpp>
#include <vector>

namespace Slic3r {
namespace {
std::string diameter_text(const std::string &text)
{
    try {
        size_t end = 0;
        const double value = string_to_double_decimal_point(text, &end);
        if (end != text.size() || !std::isfinite(value) || value <= 0 || value > 10) return {};
        std::string result = float_to_string_decimal_point(value, 2);
        while (result.back() == '0') result.pop_back();
        if (result.back() == '.') result.pop_back();
        return result;
    } catch (const std::exception &) { return {}; }
}

// BS history encoding: slots separated by '|', with empty tokens for empty slots.
std::string encode_slots(const ExtruderSlots &slots, bool with_diameter)
{
    std::string value;
    for (size_t i = 0; i < slots.size(); ++i) {
        if (i) value += '|';
        if (!slots[i].empty() && !slots[i].diameter.empty()) {
            if (with_diameter) value += slots[i].diameter + " ";
            value += get_nozzle_volume_type_string(slots[i].volume_type);
        }
    }
    return value;
}

std::optional<ExtruderSlots> decode_slots(const std::string &value, const std::string &diameter, bool full, int capacity)
{
    if (value.empty()) return std::nullopt;
    std::vector<std::string> tokens;
    boost::split(tokens, value, boost::is_any_of("|"));
    if (tokens.size() > size_t(capacity)) return std::nullopt;
    ExtruderSlots slots;
    for (std::string token : tokens) {
        boost::trim(token);
        if (token.empty()) { slots.emplace_back(); continue; }
        std::string slot_diameter = diameter;
        if (full) {
            const auto space = token.find(' ');
            if (space == std::string::npos) return std::nullopt;
            slot_diameter = diameter_text(token.substr(0, space));
            token.erase(0, space + 1);
        }
        std::optional<NozzleVolumeType> type;
        for (auto candidate : get_valid_nozzle_volume_type())
            if (token == get_nozzle_volume_type_string(candidate)) type = candidate;
        if (slot_diameter.empty() || !type) return std::nullopt;
        slots.push_back({slot_diameter, *type, NozzleSlotStatus::Normal});
    }
    if (!full && !slots.empty()) slots.resize(capacity, slots.back());
    else slots.resize(capacity);
    return slots;
}

// Counts alone carry no positions. Preserve an ordered preset with the same mix, otherwise
// pack the legacy counts in their canonical order, bounded by the rack capacity.
ExtruderSlots slots_from_counts(const std::map<NozzleVolumeType, int> &counts, const ExtruderSlots &defaults,
                                const std::string &diameter)
{
    std::map<NozzleVolumeType, int> preset_counts;
    for (const auto &slot : defaults)
        if (!slot.empty())
            ++preset_counts[slot.volume_type];
    if (counts == preset_counts)
        return defaults;

    ExtruderSlots slots(defaults.size());
    size_t next = 0;
    for (const auto &[type, count] : counts)
        for (int i = 0; i < count && next < slots.size(); ++i)
            slots[next++] = {diameter, type, NozzleSlotStatus::Normal};
    return slots;
}

const char *const per_slot_keys[] = {
    "extruder_nozzle_count", "extruder_nozzle_diameter", "extruder_nozzle_volume_type",
    "extruder_nozzle_slot", "extruder_nozzle_status"
};
} // namespace

bool is_single_extruder_rack(const ConfigBase &config)
{
    const auto *diameters = config.option<ConfigOptionFloats>("nozzle_diameter");
    const auto *counts = config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
    const auto *handle = config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    return diameters && diameters->values.size() == 1 && counts && counts->values.size() == 1 &&
           !counts->is_nil(0) && counts->values[0] > 1 && handle && handle->value;
}

NozzleInventory &NozzleInventory::operator=(const NozzleInventory &rhs)
{
    m_state = rhs.m_state;
    return *this;
}

void NozzleInventory::select_printer(const PresetCollection &printers)
{
    const auto &config = printers.get_edited_preset().config;
    if (!is_single_extruder_rack(config)) {
        if (active()) {
            for (const char *key : per_slot_keys) m_mirror.erase(key);
            m_mirror.erase("extruder_nozzle_stats");
        }
        m_state.m_slot_count = 0;
        m_state.m_slots.clear();
        return;
    }
    m_state.m_model = config.opt_string("printer_model");
    const Preset &selected = printers.get_selected_preset();
    const Preset *base = printers.get_preset_base(selected);
    m_state.m_history_key = base ? base->name : selected.name;
    m_state.m_diameter = diameter_text(config.opt_string("printer_variant"));
    if (m_state.m_diameter.empty()) m_state.m_diameter = diameter_text(float_to_string_decimal_point(config.opt_float("nozzle_diameter", 0)));
    m_state.m_slot_count = config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count")->values[0];
    // A mixed rack's flow types are ordered by dock. Aggregate counts cannot locate a dedicated TPU hotend.
    m_state.m_default_slots.clear();
    for (NozzleVolumeType type : get_default_nozzle_volume_slots(config, 0)) {
        if (!get_valid_nozzle_volume_type().count(type)) type = nvtStandard;
        m_state.m_default_slots.push_back({m_state.m_diameter, type, NozzleSlotStatus::Normal});
    }
    const auto *types = config.option<ConfigOptionEnumsGeneric>("default_nozzle_volume_type");
    const auto *legacy = config.option<ConfigOptionStrings>("default_extruder_nozzle_stats");
    if ((!types || types->size() <= 1) && legacy && legacy->size() == 1) {
        const auto stats = get_extruder_nozzle_stats(legacy->values);
        if (stats.front().size() > 1)
            m_state.m_default_slots = slots_from_counts(stats.front(), m_state.m_default_slots, m_state.m_diameter);
    }
    resolve();
}

void NozzleInventory::write(Layer &layer, const std::string &model, ExtruderSlots slots)
{
    for (auto &slot : slots) {
        slot.diameter = diameter_text(slot.diameter);
        if (slot.empty() || (slot.diameter.empty() && slot.status == NozzleSlotStatus::Normal) ||
            !get_valid_nozzle_volume_type().count(slot.volume_type)) slot = {};
    }
    layer = {model, std::move(slots), ++m_state.m_stamp};
    resolve();
    // Opening a project must not overwrite the user's saved hardware setup.
    if (active() && model == m_state.m_model && &layer != &m_state.m_project && m_history) {
        m_history->set("nozzle_slots", m_state.m_model, encode_slots(m_state.m_slots, true));
        m_history->set("nozzle_volume_types", m_state.m_history_key, encode_slots(m_state.m_slots, false));
    }
}

void NozzleInventory::resolve()
{
    if (!active()) return;
    const Layer *top = nullptr;
    for (const auto *layer : {&m_state.m_project, &m_state.m_machine, &m_state.m_user})
        if (layer->stamp && layer->model == m_state.m_model && (!top || layer->stamp > top->stamp)) top = layer;
    if (top) m_state.m_slots = top->slots;
    else {
        std::optional<ExtruderSlots> saved;
        if (m_history) {
            saved = decode_slots(m_history->get("nozzle_slots", m_state.m_model), m_state.m_diameter, true, m_state.m_slot_count);
            if (!saved) saved = decode_slots(m_history->get("nozzle_volume_types", m_state.m_history_key), m_state.m_diameter, false, m_state.m_slot_count);
        }
        m_state.m_slots = saved ? std::move(*saved) : m_state.m_default_slots;
    }
    m_state.m_slots.resize(m_state.m_slot_count);
    for (auto &slot : m_state.m_slots)
        if (!slot.empty() && !rack_nozzle_variant_exists(slot.diameter, slot.volume_type)) slot.volume_type = nvtStandard;
    refresh_mirror();
}

void NozzleInventory::open_project(const PresetCollection &printers, const DynamicPrintConfig &keys)
{
    // Preserve the file keys if the caller passes the mirror itself.
    DynamicPrintConfig file;
    for (const char *key : per_slot_keys)
        if (keys.has(key)) file.set_key_value(key, keys.option(key)->clone());
    for (const char *key : {"extruder_nozzle_stats", "nozzle_volume_type"})
        if (keys.has(key)) file.set_key_value(key, keys.option(key)->clone());
    select_printer(printers);
    m_state.m_project = {};
    if (!active()) return;
    const auto *counts = file.option<ConfigOptionInts>("extruder_nozzle_count");
    const auto *diameters = file.option<ConfigOptionFloats>("extruder_nozzle_diameter");
    const auto *types = file.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type");
    const auto *ids = file.option<ConfigOptionInts>("extruder_nozzle_slot");
    const auto *statuses = file.option<ConfigOptionInts>("extruder_nozzle_status");
    bool valid = counts && counts->values.size() == 1 && counts->values[0] >= 0 && counts->values[0] <= m_state.m_slot_count &&
                 diameters && types && ids && diameters->values.size() == size_t(counts->values[0]) &&
                 types->values.size() == diameters->values.size() && ids->values.size() == diameters->values.size() &&
                 (!statuses || statuses->values.size() == diameters->values.size());
    ExtruderSlots slots(m_state.m_slot_count);
    if (valid) {
        std::vector<bool> seen(m_state.m_slot_count, false);
        for (size_t i = 0; i < ids->values.size(); ++i) {
            const int id = ids->values[i];
            const int status = statuses ? statuses->values[i] : int(NozzleSlotStatus::Normal);
            const auto diameter = diameter_text(float_to_string_decimal_point(diameters->values[i]));
            if (id < 0 || id >= m_state.m_slot_count || seen[id] ||
                (diameter.empty() && status == int(NozzleSlotStatus::Normal)) ||
                !get_valid_nozzle_volume_type().count(NozzleVolumeType(types->values[i])) ||
                status < int(NozzleSlotStatus::Normal) || status > int(NozzleSlotStatus::Unknown)) { valid = false; break; }
            seen[id] = true;
            slots[id] = {diameter, NozzleVolumeType(types->values[i]), NozzleSlotStatus(status)};
        }
    }
    if (valid) { write(m_state.m_project, m_state.m_model, std::move(slots)); return; }
    // Older Orca projects describe counts without physical slot identities.
    const auto *legacy = file.option<ConfigOptionStrings>("extruder_nozzle_stats");
    if (legacy && legacy->values.size() == 1 && !legacy->values[0].empty()) {
        const auto stats = get_extruder_nozzle_stats(legacy->values);
        write(m_state.m_project, m_state.m_model, slots_from_counts(stats.front(), m_state.m_default_slots, m_state.m_diameter));
    } else if (const auto *volume = file.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
               volume && volume->values.size() == 1 &&
               (volume->values[0] == nvtHybrid || get_valid_nozzle_volume_type().count(NozzleVolumeType(volume->values[0])))) {
        // Hybrid describes a mix, not a physical nozzle; without counts BS uses preset defaults.
        const auto type = NozzleVolumeType(volume->values[0]);
        write(m_state.m_project, m_state.m_model, type == nvtHybrid ? m_state.m_default_slots :
              ExtruderSlots(m_state.m_slot_count, {m_state.m_diameter, type, NozzleSlotStatus::Normal}));
    } else resolve();
}

void NozzleInventory::close_project() { m_state.m_project = {}; resolve(); }
void NozzleInventory::sync_machine(const std::string &model, std::vector<ExtruderSlots> layout)
{
    if (layout.size() == 1) write(m_state.m_machine, model, std::move(layout.front()));
}
void NozzleInventory::user_set_slots(int extruder, ExtruderSlots slots)
{
    if (extruder != 0 || !active()) return;
    slots.resize(m_state.m_slot_count);
    write(m_state.m_user, m_state.m_model, std::move(slots));
}
const ExtruderSlots &NozzleInventory::slots(int extruder) const
{
    static const ExtruderSlots empty;
    return active() && extruder == 0 ? m_state.m_slots : empty;
}
std::map<NozzleVolumeType, int> NozzleInventory::counts(int extruder, const std::optional<std::string> &diameter) const
{
    std::map<NozzleVolumeType, int> counts;
    const std::string wanted = diameter ? diameter_text(*diameter) : m_state.m_diameter;
    for (const auto &slot : slots(extruder))
        if (!slot.empty() && !slot.diameter.empty() && slot.diameter == wanted) ++counts[slot.volume_type];
    // BS retains installed nozzles in grouping when the selected diameter has none.
    if (!diameter && counts.empty())
        for (const auto &slot : slots(extruder))
            if (!slot.empty() && !slot.diameter.empty()) ++counts[slot.volume_type];
    return counts;
}
int NozzleInventory::count(int extruder, std::optional<NozzleVolumeType> type, const std::optional<std::string> &diameter) const
{
    int total = 0;
    for (const auto &[volume, count] : counts(extruder, diameter))
        if (!type || *type == nvtHybrid || *type == volume) total += count;
    return total;
}
NozzleVolumeType NozzleInventory::volume_type(int extruder) const
{
    const auto types = counts(extruder);
    return types.empty() ? nvtStandard : types.size() == 1 ? types.begin()->first : nvtHybrid;
}
void NozzleInventory::export_to(DynamicPrintConfig &config) const
{
    if (!active()) return;
    std::vector<double> diameters;
    std::vector<int> types, ids, statuses;
    for (size_t i = 0; i < m_state.m_slots.size(); ++i) {
        const auto &slot = m_state.m_slots[i];
        if (slot.empty()) continue;
        diameters.push_back(slot.diameter.empty() ? 0. : string_to_double_decimal_point(slot.diameter));
        types.push_back(slot.volume_type);
        ids.push_back(int(i));
        statuses.push_back(int(slot.status));
    }
    config.set_key_value("extruder_nozzle_count", new ConfigOptionInts{int(ids.size())});
    config.set_key_value("extruder_nozzle_slot", new ConfigOptionInts(std::move(ids)));
    config.set_key_value("extruder_nozzle_status", new ConfigOptionInts(std::move(statuses)));
    config.set_key_value("extruder_nozzle_diameter", new ConfigOptionFloats(std::move(diameters)));
    config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type", true)->values = std::move(types);
    config.set_key_value("extruder_nozzle_stats", new ConfigOptionStrings(save_extruder_nozzle_stats_to_string({counts(0)})));
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {volume_type(0)};
}
} // namespace Slic3r
