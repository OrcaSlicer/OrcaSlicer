#include <catch2/catch_test_macros.hpp>

#include "libslic3r/HardwareRegistry.hpp"

#include <filesystem>
#include <fstream>

using namespace Slic3r;
namespace fs = std::filesystem;

namespace {

fs::path make_temp_hardware_tree() {
    fs::path root = fs::temp_directory_path() / "orca_hw_registry_test";
    fs::remove_all(root);
    fs::create_directories(root / "plates");
    fs::create_directories(root / "hotends");

    std::ofstream(root / "plates" / "base.json") << R"json({
        "id": "bambu_smooth_pei",
        "name": "Bambu Smooth PEI Plate",
        "vendor": "Bambu Lab",
        "base_bed_type": "High Temp Plate",
        "z_offset_mm": 0.0,
        "materials": {
            "PLA": { "initial_c": 55, "bed_c": 55 },
            "PETG": { "initial_c": 70, "bed_c": 70 },
            "PC": { "initial_c": 100, "bed_c": 100 }
        }
    })json";

    std::ofstream(root / "plates" / "glacier.json") << R"json({
        "id": "biqu_cryogrip_pro_glacier",
        "name": "BIQU CryoGrip Pro Glacier",
        "vendor": "BIQU",
        "inherits": "bambu_smooth_pei",
        "z_offset_mm": null,
        "materials": {
            "PLA": { "initial_c": 35, "bed_c": 35 },
            "PETG": { "initial_c": 50, "bed_c": 50 }
        }
    })json";

    std::ofstream(root / "hotends" / "tz4.json") << R"json({
        "id": "trianglelab_tz_4_0_04",
        "name": "Trianglelab TZ 4.0 (0.4 mm)",
        "vendor": "Trianglelab",
        "nozzle_diameter_mm": 0.4,
        "nozzle_temp_offset_c": 0,
        "z_offset_mm": 0.0
    })json";

    std::ofstream(root / "hotends" / "tz4_hs.json") << R"json({
        "id": "trianglelab_tz_4_0_04_hardened",
        "name": "Trianglelab TZ 4.0 (0.4 mm Hardened Steel)",
        "inherits": "trianglelab_tz_4_0_04",
        "nozzle_material": "Hardened Steel",
        "nozzle_temp_offset_c": 5
    })json";

    return root;
}

} // namespace

TEST_CASE("HardwareRegistry resolves plate inheritance and material overrides", "[HardwareRegistry]") {
    fs::path root = make_temp_hardware_tree();
    HardwareRegistry registry;
    registry.load(root);

    auto glacier = registry.get_plate("biqu_cryogrip_pro_glacier");
    REQUIRE(glacier.has_value());
    CHECK(glacier->base_bed_type == "High Temp Plate");
    CHECK_FALSE(glacier->z_offset_mm.has_value());

    // Overridden materials
    CHECK(registry.resolve_bed_temp_c("biqu_cryogrip_pro_glacier", "PLA-CF", true) == 35);
    CHECK(registry.resolve_bed_temp_c("biqu_cryogrip_pro_glacier", "PETG", false) == 50);
    // Inherited material from bambu_smooth_pei
    CHECK(registry.resolve_bed_temp_c("biqu_cryogrip_pro_glacier", "PC", false) == 100);

    // Per-filament override takes precedence over plate default
    std::string ov = HardwareRegistry::set_filament_plate_override("{}", "biqu_cryogrip_pro_glacier", 40, 38);
    CHECK(registry.resolve_bed_temp_c("biqu_cryogrip_pro_glacier", "PLA", true, ov) == 40);
    CHECK(registry.resolve_bed_temp_c("biqu_cryogrip_pro_glacier", "PLA", false, ov) == 38);

    fs::remove_all(root);
}

TEST_CASE("HardwareRegistry applies hotend offset only to printing temperatures", "[HardwareRegistry]") {
    fs::path root = make_temp_hardware_tree();
    HardwareRegistry registry;
    registry.load(root);

    // 140 C probing temp and 0 C cooldown must remain untouched.
    CHECK_FALSE(registry.apply_nozzle_temp_offset_c("trianglelab_tz_4_0_04_hardened", 0.0).has_value());
    CHECK_FALSE(registry.apply_nozzle_temp_offset_c("trianglelab_tz_4_0_04_hardened", 140.0).has_value());
    // 245 C printing temp receives +5 C offset.
    CHECK(registry.apply_nozzle_temp_offset_c("trianglelab_tz_4_0_04_hardened", 245.0) == 250);

    fs::remove_all(root);
}
