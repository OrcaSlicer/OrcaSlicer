#pragma once

#include "Config.hpp"
#include "PrintConfig.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {
class AppConfig;
class PresetCollection;

// Other layouts retain their existing nozzle UI and configuration paths.
bool is_single_extruder_rack(const ConfigBase &config);

// BS's product constraint: 0.2 is Standard only; E3D high flow exists at 0.4/0.6.
inline bool rack_nozzle_variant_exists(const std::string &diameter, NozzleVolumeType type)
{
    return (diameter != "0.2" || type == nvtStandard) &&
           (type != nvtE3DHighFlow || diameter == "0.4" || diameter == "0.6");
}

enum class NozzleSlotStatus { Empty, Normal, Error, Unknown };
struct NozzleSlot
{
    std::string diameter;
    NozzleVolumeType volume_type = nvtStandard;
    NozzleSlotStatus status = NozzleSlotStatus::Empty;
    bool empty() const { return status == NozzleSlotStatus::Empty; }
};
using ExtruderSlots = std::vector<NozzleSlot>;

// Adapted from BS: newest project/machine/user write wins, then model history,
// variant history, then preset defaults. Diameter switches never replace rack slots.
class NozzleInventory
{
public:
    // A value snapshot also restores layer precedence after a rejected project import.
    class Snapshot {
        friend class NozzleInventory;
        struct Layer {
            std::string model;
            ExtruderSlots slots;
            uint64_t stamp = 0;
        };
        std::string m_model, m_history_key, m_diameter;
        int m_slot_count = 0;
        NozzleVolumeType m_default_type = nvtStandard;
        uint64_t m_stamp = 0;
        Layer m_project, m_machine, m_user;
        ExtruderSlots m_slots;
    };
    Snapshot snapshot() const { return m_state; }
    void restore(const Snapshot &snapshot) { m_state = snapshot; refresh_mirror(); }

    explicit NozzleInventory(DynamicPrintConfig &mirror) : m_mirror(mirror) {}
    NozzleInventory(const NozzleInventory &) = delete;
    NozzleInventory &operator=(const NozzleInventory &rhs);
    void set_history(AppConfig *history) { m_history = history; }
    void select_printer(const PresetCollection &printers);
    void open_project(const PresetCollection &printers, const DynamicPrintConfig &file_keys);
    void close_project();
    void sync_machine(const std::string &model, std::vector<ExtruderSlots> layout);
    void user_set_slots(int extruder, ExtruderSlots slots);
    bool active() const { return m_state.m_slot_count > 1; }
    int extruder_count() const { return active() ? 1 : 0; }
    const ExtruderSlots &slots(int extruder) const;
    std::map<NozzleVolumeType, int> counts(int extruder, const std::optional<std::string> &diameter = std::nullopt) const;
    int count(int extruder, std::optional<NozzleVolumeType> type = std::nullopt,
              const std::optional<std::string> &diameter = std::nullopt) const;
    NozzleVolumeType volume_type(int extruder) const;
    void refresh_mirror() { export_to(m_mirror); }
    void export_to(DynamicPrintConfig &config) const;

private:
    using Layer = Snapshot::Layer;
    void write(Layer &layer, const std::string &model, ExtruderSlots slots);
    void resolve();
    DynamicPrintConfig &m_mirror;
    AppConfig *m_history = nullptr; // not copied into scratch bundles
    Snapshot m_state;
};
} // namespace Slic3r
