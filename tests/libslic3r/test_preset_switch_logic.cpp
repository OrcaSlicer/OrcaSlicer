#include "slic3r/GUI/PresetSwitchLogic.hpp"

#include "libslic3r/Preset.hpp"

#include <catch2/catch_test_macros.hpp>

namespace Slic3r::GUI {

TEST_CASE("Transfer preset origin describes project snapshots and stored preset kinds", "[PresetSwitchLogic]")
{
    Preset system_preset(Preset::TYPE_PRINT, "System process");
    system_preset.is_system = true;

    Preset default_preset(Preset::TYPE_PRINT, "Default process");
    default_preset.is_default = true;

    Preset user_preset(Preset::TYPE_PRINT, "User process");

    Preset bundle_preset(Preset::TYPE_PRINT, "Bundle process");
    bundle_preset.bundle_id = "bundle";

    Preset project_preset(Preset::TYPE_PRINT, "Project process");
    project_preset.is_project_embedded = true;

    REQUIRE(transfer_preset_origin(&system_preset, false, false) == TransferPresetOrigin::System);
    REQUIRE(transfer_preset_origin(&default_preset, false, false) == TransferPresetOrigin::Default);
    REQUIRE(transfer_preset_origin(&user_preset, false, false) == TransferPresetOrigin::User);
    REQUIRE(transfer_preset_origin(&bundle_preset, false, false) == TransferPresetOrigin::Bundle);
    REQUIRE(transfer_preset_origin(&project_preset, false, false) == TransferPresetOrigin::ProjectFile);
    REQUIRE(transfer_preset_origin(&system_preset, true, false) == TransferPresetOrigin::System);
    REQUIRE(transfer_preset_origin(&system_preset, true, true) == TransferPresetOrigin::ProjectFile);
    REQUIRE(transfer_preset_origin(nullptr, true, false) == TransferPresetOrigin::ProjectFile);
    REQUIRE(transfer_preset_origin(nullptr, false, false) == TransferPresetOrigin::Unknown);
}

} // namespace Slic3r::GUI
