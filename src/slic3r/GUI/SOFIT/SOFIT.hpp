
#pragma once

#include <string>
#include <map>
#include <vector>
#include <cstdint>

namespace Slic3r { struct GCodeProcessorResult; }
namespace Slic3r::GUI { class Plater; }

class wxWindow;

namespace Slic3r::GUI::SOFIT {

// Shared guard for explicit physical filament preset assignments.
bool confirm_preset_replacement(const std::string& printer, int slot,
                                const std::string& previous, const std::string& next,
                                wxWindow* parent);

// Called once after a user commits a single-plate operation.
// Unsupported and inactive inventory operations are ignored.
void deduct_committed_plate(Slic3r::GUI::Plater* plater, int plate_index);

// Commit an explicit set of included plates, or all printable plates.
void deduct_committed_plates(Plater* plater, const std::vector<int>& plate_indices);
void deduct_committed_all_plates(Plater* plater);

// In-process revision of successfully saved inventory. GUI-thread use.
std::uint64_t revision();

// Return the first successfully committed projection for this slice, if any.
bool committed_projection(const std::string& printer, const std::string& filament,
                          int plate_index, std::uint64_t result_id, double& remaining);

// Read-only combined projection for the exact set of sliced results.
std::map<std::string, double> all_plates_projection(const std::vector<const GCodeProcessorResult*>& results);

// Zero-based project filament slot; persisted as a one-based string key.
inline std::string slot_key(int slot) { return slot < 0 ? std::string{} : std::to_string(slot + 1); }

struct InventoryRecord {
    double starting = 0.0;
    double used = 0.0;

    double current() const {
        return starting - used;
    }

    bool active() const {
        return starting > 0.0;
    }
};

class Inventory {
public:
    // Load and save SOFIT's independent inventory file.
    bool load();
    bool save() const;

    // Look up a printer/filament combination.
    InventoryRecord get(
        const std::string& printer,
        const std::string& filament) const;

    // Committing Starting always represents a new spool.
    bool set_starting(
        const std::string& printer,
        const std::string& filament,
        double grams);

    // Manually adjust the amount used.
    bool set_used(
        const std::string& printer,
        const std::string& filament,
        double grams);

    // Deduct filament for a committed print.
    bool deduct(
        const std::string& printer,
        const std::string& filament,
        double grams);

    // Save all active slot deductions together, returning pre-deduction projections.
    bool deduct_slots(const std::string& printer, const std::map<std::string, double>& grams,
                      std::map<std::string, double>& projections);

    // Remove one inventory record.
    bool clear(
        const std::string& printer,
        const std::string& filament);

    // Explicit physical slot deletion: erase it and follow Orca's renumbering
    // of the remaining visible physical slots in one inventory save.
    bool remove_slot(const std::string& printer, int slot, int physical_count);

    // Remove all SOFIT inventory records.
    bool reset_all();

private:
    using FilamentRecords = std::map<std::string, InventoryRecord>;
    std::map<std::string, FilamentRecords> m_records;
};

} // namespace Slic3r::GUI::SOFIT
