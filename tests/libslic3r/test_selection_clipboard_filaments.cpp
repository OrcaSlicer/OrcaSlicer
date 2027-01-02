#include <catch2/catch_test_macros.hpp>

#include <map>
#include <set>
#include <variant>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboard.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboardFilaments.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

static ClipboardFilament physical(const char* name, const char* colour)
{
    ClipboardFilament filament;
    filament.preset = name;
    filament.type = "PLA";
    filament.colour = colour;
    return filament;
}

TEST_CASE("A selection remaps object, range and painted filament slots together", "[SelectionClipboardFilaments]")
{
    SelectionClipboard selection = ClipboardGeometry{ClipboardGeometry::Mode::Objects, {}, {}};
    auto& model = std::get<ClipboardGeometry>(selection).model;
    auto* object = model.add_object();
    object->config.set("extruder", 1);
    object->config.set("brim_filament_id", 2);
    object->config.set("outer_wall_filament_id", 2);
    object->add_instance();
    object->layer_config_ranges[{1., 2.}].set("extruder", 0);
    auto* volume = object->add_volume(TriangleMesh(its_make_cube(2., 2., 2.)));
    volume->config.set("inner_wall_filament_id", 1);
    volume->mmu_segmentation_facets.set_triangle_from_string(0, "4");

    const std::vector<ClipboardFilament> source{physical("PLA", "red"), physical("PLA", "green")};
    const std::vector<ClipboardFilament> target{source[1], source[0]};
    const auto references = selection_filament_references(selection);
    CHECK(references.slots == std::set<int>{0, 1});
    CHECK(references.physical_only == std::set<int>{1});
    const auto mapping = match_selection_filaments(references, source, target);
    CHECK(mapping == std::map<int, int>{{0, 1}, {1, 0}});
    CHECK_FALSE(remap_selection_filaments(selection, {{0, 1}}, target));
    CHECK(object->config.extruder() == 1);
    REQUIRE(remap_selection_filaments(selection, mapping, target));
    CHECK(object->config.extruder() == 2);
    CHECK(object->config.opt_int("brim_filament_id") == 1);
    CHECK(object->config.opt_int("outer_wall_filament_id") == 1);
    CHECK(object->layer_config_ranges.at({1., 2.}).extruder() == 0);
    CHECK(volume->config.opt_int("inner_wall_filament_id") == 2);
    CHECK(volume->mmu_segmentation_facets.get_triangle_as_string(0) == "8");
}

TEST_CASE("Local paste keeps unmatched eligible slots after a colour change", "[SelectionClipboardFilaments]")
{
    const std::vector<ClipboardFilament> source{physical("PLA", "red"), physical("PLA", "green"), physical("PLA", "blue")};
    auto mix = physical("PLA", "yellow");
    mix.mixed = true;
    const std::vector<ClipboardFilament> target{physical("PLA", "orange"), mix, source[0]};
    const ClipboardFilamentReferences references{{0, 1, 2}, {1}};
    CHECK(match_selection_filaments(references, source, target) == std::map<int, int>{{0, 2}});
    CHECK(match_selection_filaments(references, source, target, true) == std::map<int, int>{{0, 2}, {2, 2}});

    const std::vector<ClipboardFilament> recoloured{physical("PLA", "orange")};
    CHECK(match_selection_filaments({{0, 1}, {}}, source, recoloured, true) == std::map<int, int>{{0, 0}});
}

TEST_CASE("A blend matches by its reordered physical component slots and gradient", "[SelectionClipboardFilaments]")
{
    ClipboardFilament mix;
    mix.mixed = true;
    mix.components = {1, 2};
    mix.ratios = "0.25,0.75";
    mix.gradient = true;
    mix.gradient_range = "0.1,0.8";
    mix.gradient_curve = "0,0.1|0.5,0.6|1,0.8";
    mix.per_part = true;
    const std::vector<ClipboardFilament> source{physical("PLA", "black"), physical("PLA", "white"), mix};
    mix.components = {2, 1};
    auto fixed = mix;
    fixed.gradient = false;
    auto target = std::vector<ClipboardFilament>{source[1], source[0], fixed, mix};
    const ClipboardFilamentReferences references{{2}, {}};
    CHECK(match_selection_filaments(references, source, target) == std::map<int, int>{{2, 3}});
    target[3].per_part = false;
    CHECK(match_selection_filaments(references, source, target).empty());
}

TEST_CASE("Process settings leave extruder inheritance alone and reject mixed support slots", "[SelectionClipboardFilaments]")
{
    SelectionClipboard selection = ClipboardProcessSettings{ClipboardProcessSettings::Level::Part, {}};
    auto& config = std::get<ClipboardProcessSettings>(selection).config;
    config.set_key_value("extruder", new ConfigOptionInt(9));
    config.set_key_value("support_filament", new ConfigOptionInt(2));
    config.set_key_value("inner_wall_filament_id", new ConfigOptionInt(0));

    ClipboardFilament mix;
    mix.mixed = true;
    const std::vector<ClipboardFilament> target{physical("PLA", "black"), mix};
    CHECK(selection_filament_references(selection).slots == std::set<int>{1});
    CHECK_FALSE(remap_selection_filaments(selection, {{1, 1}}, target));
    REQUIRE(remap_selection_filaments(selection, {{1, 0}}, target));
    CHECK(config.opt_int("extruder") == 9);
    CHECK(config.opt_int("support_filament") == 1);
    CHECK(config.opt_int("inner_wall_filament_id") == 0);
}

TEST_CASE("A parts clipboard only maps the slots of the pasted volumes", "[SelectionClipboardFilaments]")
{
    SelectionClipboard selection = ClipboardGeometry{ClipboardGeometry::Mode::Parts, {}, {}};
    auto* object = std::get<ClipboardGeometry>(selection).model.add_object();
    object->config.set("extruder", 2);
    object->layer_config_ranges[{1., 2.}].set("support_filament", 3);
    object->add_instance();
    auto* part = object->add_volume(TriangleMesh(its_make_cube(2., 2., 2.)));
    part->config.set("extruder", 1);

    const auto references = selection_filament_references(selection);
    CHECK(references.slots == std::set<int>{0});
    CHECK(references.physical_only.empty());
    CHECK(remap_selection_filaments(selection, {{0, 0}}, {physical("PLA", "red")}));
}

TEST_CASE("Local filament snapshots detect slot, colour and blend changes", "[SelectionClipboardFilaments]")
{
    const auto red = physical("PLA", "red");
    const auto blue = physical("PLA", "blue");
    ClipboardFilament mix;
    mix.mixed = true;
    mix.components = {1, 2};
    mix.ratios = "0.4,0.6";
    const std::vector<ClipboardFilament> source{red, blue, mix};
    CHECK(source == std::vector<ClipboardFilament>{red, blue, mix});
    CHECK(source != std::vector<ClipboardFilament>{blue, red, mix});
    CHECK(source != std::vector<ClipboardFilament>{red, blue});
    auto changed = source;
    changed.front().colour = "green";
    CHECK(changed != source);
    changed = source;
    changed.back().ratios = "0.7,0.3";
    CHECK(changed != source);
    changed = source;
    changed.back().components = {2, 1};
    CHECK(changed != source);
}
