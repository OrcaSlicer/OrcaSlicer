#ifndef slic3r_HardwareRegistry_hpp_
#define slic3r_HardwareRegistry_hpp_

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

struct MaterialBedTemp {
    int initial_layer_c{0};
    int bed_c{0};
};

struct CustomPlateProfile {
    std::string id;
    std::string name;
    std::string vendor;
    std::string inherits;
    // Maps to OrcaSlicer's built-in BedType enum name (e.g. "High Temp Plate", "Textured PEI Plate").
    std::string base_bed_type{"High Temp Plate"};
    std::optional<double> z_offset_mm;
    std::string notes;
    std::map<std::string, MaterialBedTemp> materials;
};

struct CustomHotendProfile {
    std::string id;
    std::string name;
    std::string vendor;
    std::string inherits;
    double nozzle_diameter_mm{0.4};
    std::string nozzle_material{"Brass"};
    int nozzle_temp_offset_c{0};
    std::optional<double> z_offset_mm;
    std::map<std::string, double> max_volumetric_flow_mm3_s;
    std::string notes;
};

/// Modular registry for third-party build plates and aftermarket hotends.
///
/// Loads system and user JSON profiles with single-parent `"inherits"` resolution,
/// mirroring OrcaSlicer's existing PresetBundle inheritance model without coupling
/// to GUI / wxWidgets classes.
class HardwareRegistry {
public:
    static constexpr double kMinPrintingNozzleTempC = 170.0;
    static constexpr int kMaxSafeNozzleTempC = 320;

    /// Process-wide registry populated by PresetBundle::load_presets().
    static HardwareRegistry& global();

    /// Load profiles from a system directory (resources/profiles/hardware) and an
    /// optional user directory (user/<id>/hardware). User profiles override system
    /// profiles with the same ID.
    void load(const std::filesystem::path& system_dir,
              const std::filesystem::path& user_dir = {});

    void clear();

    std::map<std::string, CustomPlateProfile> plates() const;
    std::map<std::string, CustomHotendProfile> hotends() const;

    std::optional<CustomPlateProfile> get_plate(const std::string& id) const;
    std::optional<CustomHotendProfile> get_hotend(const std::string& id) const;

    /// Resolve the canonical material key (e.g. "PLA-CF" -> "PLA", "PETG-HF" -> "PETG").
    static std::string normalize_material(const std::string& raw_filament_type);

    /// Parse a per-filament JSON override map (e.g. `{"biqu_cryogrip_pro_glacier":[35,35]}`)
    /// and return the override temperatures for `plate_id`, if present.
    static std::optional<MaterialBedTemp> parse_filament_plate_override(
        const std::string& override_json, const std::string& plate_id);

    /// Return a new JSON string with `plate_id` set to `[initial_layer_c, bed_c]`.
    static std::string set_filament_plate_override(const std::string& override_json,
                                                   const std::string& plate_id,
                                                   int initial_layer_c,
                                                   int bed_c);

    /// Look up the target bed temperature (in C) for a plate + filament type.
    /// If `filament_override_json` contains an entry for `plate_id`, it takes precedence.
    std::optional<int> resolve_bed_temp_c(const std::string& plate_id,
                                          const std::string& filament_type,
                                          bool initial_layer,
                                          const std::string& filament_override_json = {}) const;

    /// Return the nozzle temperature offset (in C) for the selected hotend, or 0.
    int resolve_nozzle_temp_offset_c(const std::string& hotend_id) const;

    /// Compute the adjusted printing nozzle temperature, leaving cooldown (0 C)
    /// and bed-probing/wipe standby temperatures (< 170 C) untouched.
    std::optional<int> apply_nozzle_temp_offset_c(const std::string& hotend_id,
                                                  double raw_nozzle_temp_c) const;

    /// Combine optional plate and hotend Z-offsets in millimetres.
    std::optional<double> resolve_combined_z_offset_mm(const std::string& plate_id,
                                                       const std::string& hotend_id) const;

private:
    mutable std::mutex m_mutex;
    std::map<std::string, CustomPlateProfile> m_plates;
    std::map<std::string, CustomHotendProfile> m_hotends;
};

} // namespace Slic3r

#endif // slic3r_HardwareRegistry_hpp_
