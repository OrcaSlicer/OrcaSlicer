#include <catch2/catch_test_macros.hpp>

#include <string>

#include <wx/string.h>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/SavePresetDialog.hpp"

using namespace Slic3r;
using GUI::PresetNameStatus;

namespace {

void add_user_filament(PresetCollection &filaments, const std::string &name)
{
    DynamicPrintConfig config(filaments.default_preset().config);
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value.clear();
    Preset &preset = filaments.load_preset(std::string(), name, config, /*select=*/false);
    filaments.get_preset_alias(preset);
}

} // namespace

TEST_CASE("A new name for a preset can be its own alias but not one another preset uses", "[Preset][Rename]")
{
    PresetCollection filaments(Preset::TYPE_FILAMENT, Preset::filament_options(),
                               static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()));
    add_user_filament(filaments, "My PETG @Mine");
    add_user_filament(filaments, "My ABS @Mine");
    filaments.select_preset_by_name("My PETG @Mine", true);
    const auto check = [&filaments](const std::string &name, bool renaming) {
        wxString info;
        return GUI::check_preset_name(filaments, name, info, renaming);
    };

    CHECK(check("My PETG", true) == PresetNameStatus::Valid);
    CHECK(check("My ABS", true) == PresetNameStatus::Invalid);
    // Another preset's name can be saved over, but not taken by a rename.
    CHECK(check("My ABS @Mine", false) == PresetNameStatus::Warning);
    CHECK(check("My ABS @Mine", true) == PresetNameStatus::Invalid);
    CHECK(check("My PETG @Mine", true) == PresetNameStatus::Invalid);
    // A copy can't take the alias of the preset it is saved from.
    CHECK(check("My PETG", false) == PresetNameStatus::Invalid);

    add_user_filament(filaments, "My PETG @Other");
    CHECK(check("My PETG", true) == PresetNameStatus::Invalid);
}
