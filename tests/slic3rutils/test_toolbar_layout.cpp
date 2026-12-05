// wx pulls in <windows.h>; keep WIN32_LEAN_AND_MEAN / NOMINMAX ahead of it.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/ToolbarLayout.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r::GUI;

TEST_CASE("ToolbarLayout empty or bad value gives stock", "[ToolbarLayout]")
{
    CHECK(parse_toolbar_layout("") == stock_toolbar_layout());
    CHECK(parse_toolbar_layout("{not json") == stock_toolbar_layout());
    CHECK(parse_toolbar_layout("[1,2]") == stock_toolbar_layout());
}

TEST_CASE("ToolbarLayout merge drops unknown ids and duplicates", "[ToolbarLayout]")
{
    const ToolbarGroupLayout g = merge_toolbar_group({"a", "b", "c"}, {"c", "zz", "c", "a", "b"}, {"zz", "b"});
    CHECK(g.order == std::vector<std::string>{"c", "a", "b"});
    CHECK(g.hidden == std::set<std::string>{"b"});
}

TEST_CASE("ToolbarLayout merge inserts new stock ids after their stock predecessor", "[ToolbarLayout]")
{
    CHECK(merge_toolbar_group({"a", "b", "new", "c"}, {"c", "b", "a"}, {}).order == std::vector<std::string>{"c", "b", "new", "a"});
    CHECK(merge_toolbar_group({"new", "a", "b"}, {"b", "a"}, {}).order == std::vector<std::string>{"new", "b", "a"});
}

TEST_CASE("ToolbarLayout keeps the separator token", "[ToolbarLayout]")
{
    const ToolbarLayout l = parse_toolbar_layout(R"({"version":1,"main":["|","add"],"main_hidden":["|"]})");
    CHECK(l.main.order.front() == TOOLBAR_SEPARATOR_ID);
    CHECK(l.main.hidden.count(TOOLBAR_SEPARATOR_ID) == 1);
}

TEST_CASE("ToolbarLayout serialises stock as empty", "[ToolbarLayout]")
{
    CHECK(serialize_toolbar_layout(stock_toolbar_layout()).empty());
}

TEST_CASE("ToolbarLayout round-trips a change and writes only differing parts", "[ToolbarLayout]")
{
    ToolbarLayout l = stock_toolbar_layout();
    l.gizmos.hidden.insert("brim_ears");
    const nlohmann::json j = nlohmann::json::parse(serialize_toolbar_layout(l));
    CHECK(j["version"] == 1);
    CHECK(!j.contains("main"));
    CHECK(!j.contains("main_hidden"));
    CHECK(!j.contains("gizmos"));
    CHECK(j["gizmos_hidden"] == nlohmann::json::array({"brim_ears"}));
    CHECK(parse_toolbar_layout(j.dump()) == l);
}

TEST_CASE("ToolbarLayout keeps unknown fields and a newer version", "[ToolbarLayout]")
{
    ToolbarLayout l = parse_toolbar_layout(R"({"version":2,"future":[{"id":"x"}],"gizmos_hidden":["seam"]})");
    CHECK(l.version == 2);
    l.gizmos.hidden.insert("cut");
    const nlohmann::json j = nlohmann::json::parse(serialize_toolbar_layout(l));
    CHECK(j["version"] == 2);
    CHECK(j["future"][0]["id"] == "x");

    // Stock lists with unknown fields still serialise, so a newer build's data is never dropped silently.
    ToolbarLayout s = stock_toolbar_layout();
    s.extra   = l.extra;
    s.version = 2;
    CHECK(!serialize_toolbar_layout(s).empty());
}

TEST_CASE("ToolbarLayout allows every item hidden", "[ToolbarLayout]")
{
    ToolbarLayout l = stock_toolbar_layout();
    for (const std::string& id : stock_gizmo_bar_ids())
        l.gizmos.hidden.insert(id);
    CHECK(parse_toolbar_layout(serialize_toolbar_layout(l)).gizmos.hidden.size() == stock_gizmo_bar_ids().size());
}

TEST_CASE("ToolbarLayout gizmo ids cover the bar without svg and simplify", "[ToolbarLayout]")
{
    CHECK(gizmo_ids_in_etype_order().size() == 18);
    CHECK(stock_gizmo_bar_ids().size() == 16);
    CHECK(std::count(stock_gizmo_bar_ids().begin(), stock_gizmo_bar_ids().end(), "svg") == 0);
    CHECK(parse_toolbar_layout(R"({"gizmos":["simplify","move"]})").gizmos.order.front() == "move");
}

// The id list is a hand-kept copy of the gizmo enum: a gizmo added to the enum, or inserted mid-enum, fails here.
TEST_CASE("ToolbarLayout gizmo ids follow the gizmo enum", "[ToolbarLayout]")
{
    using G = GLGizmosManager;
    const std::vector<std::pair<G::EType, std::string>> ids{
        {G::Move, "move"},
        {G::Rotate, "rotate"},
        {G::Scale, "scale"},
        {G::Flatten, "flatten"},
        {G::Cut, "cut"},
        {G::MeshBoolean, "mesh_boolean"},
        {G::FdmSupports, "fdm_supports"},
        {G::Seam, "seam"},
        {G::FuzzySkin, "fuzzy_skin"},
        {G::MmSegmentation, "mmu_segmentation"},
        {G::PaintedModifier, "painted_modifier"},
        {G::TextureDisplacement, "texture_displacement"},
        {G::Emboss, "emboss"},
        {G::Svg, "svg"},
        {G::Measure, "measure"},
        {G::Assembly, "assembly"},
        {G::Simplify, "simplify"},
        {G::BrimEars, "brim_ears"},
    };
    CHECK(ids.size() == static_cast<size_t>(G::Undefined));
    for (const auto& [type, id] : ids) {
        CHECK(G::gizmo_id(type) == id);
        CHECK(G::gizmo_type_of(id) == type);
    }
}

TEST_CASE("ToolbarLayout user groups round-trip", "[ToolbarLayout]")
{
    ToolbarLayout l = stock_toolbar_layout();
    l.groups.push_back({"Surface", {"fuzzy_skin", "texture_displacement"}});
    normalize_toolbar_groups(l);
    const ToolbarLayout back = parse_toolbar_layout(serialize_toolbar_layout(l));
    CHECK(back == l);
    REQUIRE(back.groups.size() == 1);
    CHECK(back.groups[0].name == "Surface");
}

TEST_CASE("ToolbarLayout user groups drop bad members", "[ToolbarLayout]")
{
    const ToolbarLayout l = parse_toolbar_layout(R"({"version":1,"groups":[
        {"name":"A","members":["seam","nope","fdm_supports"]},
        {"name":"B","members":["seam","fuzzy_skin"]},
        {"name":"C","members":["move","svg"]}]})");
    // B loses seam to A and keeps one member, so it is dropped; svg is not a bar id, so C is dropped too.
    REQUIRE(l.groups.size() == 1);
    CHECK(l.groups[0] == ToolbarIconGroup{"A", {"fdm_supports", "seam"}});
}

TEST_CASE("ToolbarLayout user group members are made contiguous", "[ToolbarLayout]")
{
    const ToolbarLayout l = parse_toolbar_layout(R"({"version":1,"groups":[{"name":"G","members":["move","brim_ears"]}]})");
    const std::vector<std::string>& o = l.gizmos.order;
    const auto at = std::find(o.begin(), o.end(), "move") - o.begin();
    CHECK(o[static_cast<size_t>(at) + 1] == "brim_ears");
}

TEST_CASE("ToolbarLayout keeps other group entries and writes no empty groups", "[ToolbarLayout]")
{
    const ToolbarLayout l = parse_toolbar_layout(R"({"version":1,"groups":[{"id":"paint"}]})");
    CHECK(l.groups.empty());
    CHECK(serialize_toolbar_layout(l).find("\"paint\"") != std::string::npos);
    CHECK(serialize_toolbar_layout(stock_toolbar_layout()).empty());
}

TEST_CASE("ToolbarLayout bad groups keep other settings", "[ToolbarLayout]")
{
    const ToolbarLayout l = parse_toolbar_layout(R"({"version":1,"main":["layersediting","add"],"gizmos_hidden":["move"],
        "groups":[{"name":"X","members":["nope","svg"]},{"name":"Y","members":"seam"}]})");
    CHECK(l.groups.empty());
    CHECK(l.gizmos.hidden.count("move") == 1);
    CHECK(l.main.order.front() == "layersediting");
}

namespace {

// A short gizmo order so the edit rules are easy to follow.
ToolbarLayout six_gizmos()
{
    ToolbarLayout l   = stock_toolbar_layout();
    l.gizmos.order    = {"move", "rotate", "scale", "seam", "fdm_supports", "fuzzy_skin"};
    return l;
}

using Order = std::vector<std::string>;

ToolbarRow plain(const std::string& id) { return {ToolbarRowKind::Plain, id, -1}; }
ToolbarRow member(const std::string& id, int group) { return {ToolbarRowKind::Member, id, group}; }
ToolbarRow header(int group) { return {ToolbarRowKind::Header, "", group}; }

} // namespace

TEST_CASE("Gizmo groups: grouping gathers members under a header", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"scale", "move"}, "G"));
    CHECK(toolbar_rows(l, l.gizmos) == std::vector<ToolbarRow>{header(0), member("move", 0), member("scale", 0), plain("rotate"), plain("seam"),
                                                         plain("fdm_supports"), plain("fuzzy_skin")});
    CHECK(l.groups[0] == ToolbarIconGroup{"G", {"move", "scale"}});
    CHECK_FALSE(group_icons(l, {"seam"}, "One"));
    CHECK_FALSE(group_icons(l, {"move", "rotate"}, "Taken"));
    CHECK_FALSE(group_icons(l, {"svg", "rotate"}, "Not on the bar"));
    CHECK(l.groups.size() == 1);
}

TEST_CASE("Gizmo groups: adding puts rows after the group's last member", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "scale"}, "G"));
    REQUIRE(add_to_group(l, 0, {"fuzzy_skin"}));
    CHECK(l.gizmos.order == Order{"move", "scale", "fuzzy_skin", "rotate", "seam", "fdm_supports"});
    CHECK(l.groups[0].members == Order{"move", "scale", "fuzzy_skin"});
}

TEST_CASE("Gizmo groups: adding rejects a row of another group", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "rotate"}, "A"));
    REQUIRE(group_icons(l, {"seam", "fdm_supports"}, "B"));
    CHECK_FALSE(add_to_group(l, 0, {"seam"}));
    CHECK(l.groups[1].members == Order{"seam", "fdm_supports"});
}

TEST_CASE("Gizmo groups: ungrouping keeps the order", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "scale"}, "G"));
    REQUIRE(ungroup_icons(l, 0));
    CHECK(l.groups.empty());
    CHECK(l.gizmos.order == Order{"move", "scale", "rotate", "seam", "fdm_supports", "fuzzy_skin"});
}

TEST_CASE("Gizmo groups: renaming trims, and a blank name falls back", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "scale"}, "G"));
    REQUIRE(rename_group(l, 0, "  X "));
    CHECK(l.groups[0].name == "X");
    CHECK_FALSE(rename_group(l, 0, "   "));
    CHECK(l.groups[0].name == "X");
    CHECK_FALSE(rename_group(l, 5, "Y"));
    CHECK_FALSE(ungroup_icons(l, 5));
    CHECK_FALSE(add_to_group(l, 5, {"seam"}));
}

TEST_CASE("Gizmo groups: the default name takes the lowest free number", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    l.groups        = {{"Group 1", {"move", "rotate"}}, {"Group 3", {"seam", "fdm_supports"}}};
    CHECK(default_group_name(l, [](int n) { return "Group " + std::to_string(n); }) == "Group 2");
}

TEST_CASE("Gizmo groups: a header moves the whole group", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "rotate"}, "G"));
    CHECK_FALSE(move_toolbar_row(l, header(0), -1));
    REQUIRE(move_toolbar_row(l, header(0), 1));
    CHECK(l.gizmos.order == Order{"scale", "move", "rotate", "seam", "fdm_supports", "fuzzy_skin"});
}

TEST_CASE("Gizmo groups: a header jumps a whole neighbouring group", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "rotate"}, "A"));
    REQUIRE(group_icons(l, {"scale", "seam"}, "B"));
    REQUIRE(move_toolbar_row(l, header(0), 1));
    CHECK(l.gizmos.order == Order{"scale", "seam", "move", "rotate", "fdm_supports", "fuzzy_skin"});
    CHECK(l.groups[0].name == "B");
}

TEST_CASE("Gizmo groups: a plain row jumps a whole group", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"rotate", "scale"}, "G"));
    REQUIRE(move_toolbar_row(l, plain("seam"), -1));
    CHECK(l.gizmos.order == Order{"move", "seam", "rotate", "scale", "fdm_supports", "fuzzy_skin"});
    CHECK(l.groups[0].members == Order{"rotate", "scale"});
}

TEST_CASE("Gizmo groups: a member swaps inside its group", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "rotate", "scale"}, "G"));
    REQUIRE(move_toolbar_row(l, member("rotate", 0), 1));
    CHECK(l.groups[0].members == Order{"move", "scale", "rotate"});
}

TEST_CASE("A member stops at its group's first and last place", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"rotate", "scale", "seam"}, "G"));
    const ToolbarLayout grouped = l;
    CHECK_FALSE(move_toolbar_row(l, member("rotate", 0), -1));
    CHECK_FALSE(move_toolbar_row(l, member("seam", 0), 1));
    CHECK(l == grouped);
}

TEST_CASE("Members taken out of a group go right below it and the rest stay grouped", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "rotate", "scale", "seam", "fdm_supports"}, "G"));
    // The group's first member and one further down: both go below, not one on each side.
    REQUIRE(remove_from_group(l, 0, {"scale", "move"}));
    CHECK(l.groups[0] == ToolbarIconGroup{"G", {"rotate", "seam", "fdm_supports"}});
    CHECK(l.gizmos.order == Order{"rotate", "seam", "fdm_supports", "move", "scale", "fuzzy_skin"});
}

TEST_CASE("A group left with fewer than two members is removed and no row moves", "[ToolbarLayout]")
{
    const Order leaving = GENERATE(Order{"rotate", "scale"}, Order{"rotate", "scale", "seam"});
    ToolbarLayout l     = six_gizmos();
    REQUIRE(group_icons(l, {"rotate", "scale", "seam"}, "G"));
    REQUIRE(remove_from_group(l, 0, leaving));
    CHECK(l.groups.empty());
    CHECK(l.gizmos.order == six_gizmos().gizmos.order);
}

TEST_CASE("Only a group's own members can be taken out of it", "[ToolbarLayout]")
{
    ToolbarLayout l = six_gizmos();
    REQUIRE(group_icons(l, {"move", "rotate", "scale"}, "G"));
    const ToolbarLayout grouped = l;
    CHECK_FALSE(remove_from_group(l, 0, {}));
    CHECK_FALSE(remove_from_group(l, 0, {"rotate", "seam"}));
    CHECK_FALSE(remove_from_group(l, 0, {"rotate", "rotate"}));
    CHECK_FALSE(remove_from_group(l, 1, {"move"}));
    CHECK(l == grouped);
}

TEST_CASE("Main toolbar groups: grouping, moving and leaving work on the main order", "[ToolbarLayout]")
{
    ToolbarLayout l = stock_toolbar_layout();
    REQUIRE(group_icons(l, {"more", "orient", "fewer"}, "M"));
    CHECK(l.main.order == Order{"add", "addplate", "orient", "more", "fewer", "arrange", "|", "splitobjects", "splitvolumes", "layersediting"});
    CHECK(l.gizmos.order == stock_gizmo_bar_ids());
    CHECK(toolbar_rows(l, l.main)[2] == header(0));
    CHECK(toolbar_rows(l, l.gizmos).size() == stock_gizmo_bar_ids().size());

    REQUIRE(move_toolbar_row(l, header(0), -1));
    CHECK(l.main.order == Order{"add", "orient", "more", "fewer", "addplate", "arrange", "|", "splitobjects", "splitvolumes", "layersediting"});
    REQUIRE(remove_from_group(l, 0, {"fewer"}));
    CHECK(l.groups[0].members == Order{"orient", "more"});
    REQUIRE(add_to_group(l, 0, {"arrange"}));
    CHECK(l.groups[0].members == Order{"orient", "more", "arrange"});
}

TEST_CASE("Main toolbar groups: no separator, no mixing with gizmos", "[ToolbarLayout]")
{
    ToolbarLayout l = stock_toolbar_layout();
    CHECK_FALSE(group_icons(l, {"arrange", TOOLBAR_SEPARATOR_ID}, "Sep"));
    CHECK_FALSE(group_icons(l, {"arrange", "move"}, "Mixed"));
    REQUIRE(group_icons(l, {"move", "rotate"}, "G"));
    CHECK_FALSE(add_to_group(l, 0, {"arrange"}));
    REQUIRE(group_icons(l, {"splitobjects", "splitvolumes"}, "Split"));
    // The main toolbar's groups come first.
    CHECK(l.groups[0].name == "Split");
    CHECK(l.groups[1].name == "G");
}

TEST_CASE("Main toolbar groups round-trip, and a saved mixed group keeps its first member's list", "[ToolbarLayout]")
{
    ToolbarLayout l = stock_toolbar_layout();
    REQUIRE(group_icons(l, {"more", "fewer"}, "Instances"));
    CHECK(parse_toolbar_layout(serialize_toolbar_layout(l)) == l);

    const ToolbarLayout mixed = parse_toolbar_layout(R"({"version":1,"groups":[{"name":"X","members":["arrange","move","orient"]}]})");
    REQUIRE(mixed.groups.size() == 1);
    CHECK(mixed.groups[0].members == Order{"orient", "arrange"});
}

TEST_CASE("Gizmo bar slots without groups are one per id", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "seam"}, {}, "", {});
    REQUIRE(slots.size() == 2);
    CHECK(slots[1] == ToolbarBarSlot{"seam", {}, -1});
}

TEST_CASE("Gizmo bar group slot sits at its first member and lists members in bar order", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "seam", "rotate", "fdm_supports", "fuzzy_skin"},
                                               {{"P", {"seam", "fdm_supports", "fuzzy_skin"}}}, "", {});
    REQUIRE(slots.size() == 3);
    CHECK(slots[0].shown == "move");
    CHECK(slots[1] == ToolbarBarSlot{"seam", {"seam", "fdm_supports", "fuzzy_skin"}, 0});
    CHECK(slots[2].shown == "rotate");
}

TEST_CASE("Gizmo bar adjacent groups stay separate slots", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "rotate", "scale", "seam"}, {{"A", {"move", "rotate"}}, {"B", {"scale", "seam"}}}, "", {});
    REQUIRE(slots.size() == 2);
    CHECK(slots[0] == ToolbarBarSlot{"move", {"move", "rotate"}, 0});
    CHECK(slots[1] == ToolbarBarSlot{"scale", {"scale", "seam"}, 1});
}

TEST_CASE("Gizmo bar hidden member between groups", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "scale", "seam", "fdm_supports"},
                                               {{"A", {"move", "rotate", "scale"}}, {"B", {"seam", "fdm_supports"}}}, "", {});
    REQUIRE(slots.size() == 2);
    CHECK(slots[0] == ToolbarBarSlot{"move", {"move", "scale"}, 0});
    CHECK(slots[1] == ToolbarBarSlot{"seam", {"seam", "fdm_supports"}, 1});
}

TEST_CASE("Gizmo bar group with one bar member is a plain icon", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "scale"}, {{"A", {"move", "rotate"}}}, "", {});
    REQUIRE(slots.size() == 2);
    CHECK(slots[0] == ToolbarBarSlot{"move", {}, -1});
}

TEST_CASE("Gizmo bar group slot shows the open, then the recent openable, then the first openable member", "[ToolbarLayout]")
{
    const std::vector<std::string>       ids{"seam", "fdm_supports", "fuzzy_skin"};
    const std::vector<ToolbarIconGroup> groups{{"P", ids}};
    CHECK(compute_bar_slots(ids, groups, "fuzzy_skin", {"fdm_supports"}, {"fuzzy_skin"})[0].shown == "fuzzy_skin");
    CHECK(compute_bar_slots(ids, groups, "move", {"fdm_supports"})[0].shown == "fdm_supports");
    CHECK(compute_bar_slots(ids, groups, "", {"fuzzy_skin", "fdm_supports"}, {"fuzzy_skin"})[0].shown == "fdm_supports");
    CHECK(compute_bar_slots(ids, groups, "", {}, {"seam"})[0].shown == "fdm_supports");
    CHECK(compute_bar_slots(ids, groups, "", {"fdm_supports"}, {"seam", "fdm_supports", "fuzzy_skin"})[0].shown == "fdm_supports");
}

TEST_CASE("Gizmo bar group slot ignores a recent member that is not on the bar", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"seam", "fdm_supports"}, {{"P", {"seam", "fdm_supports", "fuzzy_skin"}}}, "", {"fuzzy_skin"});
    CHECK(slots[0].shown == "seam");
}

TEST_CASE("Gizmo bar slot lookup maps a grouped member to the group slot", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "seam", "fdm_supports"}, {{"P", {"seam", "fdm_supports"}}}, "", {});
    CHECK(bar_slot_shown_for(slots, "fdm_supports") == "seam");
    CHECK(bar_slot_shown_for(slots, "move") == "move");
    CHECK(bar_slot_shown_for(slots, "cut").empty());
}

TEST_CASE("Gizmo cycling without groups goes round the whole bar", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "rotate", "scale", "flatten"}, {}, "scale", {});
    CHECK(bar_cycle_order(slots, "scale", false, true, {}) == std::vector<std::string>{"flatten", "move", "rotate"});
    CHECK(bar_cycle_order(slots, "scale", false, false, {}) == std::vector<std::string>{"rotate", "move", "flatten"});
    // Between slots is the same walk when every slot is one icon.
    CHECK(bar_cycle_order(slots, "scale", true, true, {}) == bar_cycle_order(slots, "scale", false, true, {}));
}

TEST_CASE("Gizmo cycling within a group stays in the group", "[ToolbarLayout]")
{
    const std::vector<ToolbarIconGroup> groups{{"Transform", {"move", "rotate", "scale"}}};
    const auto slots = compute_bar_slots({"move", "rotate", "scale", "flatten", "cut"}, groups, "scale", {});
    CHECK(bar_cycle_order(slots, "scale", false, true, {}) == std::vector<std::string>{"move", "rotate"});
    CHECK(bar_cycle_order(slots, "move", false, false, {}) == std::vector<std::string>{"scale", "rotate"});
}

TEST_CASE("Gizmo cycling between slots enters a group at the member its slot shows", "[ToolbarLayout]")
{
    const std::vector<ToolbarIconGroup> groups{{"Transform", {"move", "rotate", "scale"}}, {"Paint", {"seam", "fdm_supports"}}};
    const std::vector<std::string>      bar{"move", "rotate", "scale", "flatten", "seam", "fdm_supports"};
    const auto slots = compute_bar_slots(bar, groups, "rotate", {"fdm_supports"});
    CHECK(bar_cycle_order(slots, "rotate", true, true, {}) == std::vector<std::string>{"flatten", "fdm_supports"});
    CHECK(bar_cycle_order(slots, "rotate", true, false, {}) == std::vector<std::string>{"fdm_supports", "flatten"});
    // A gizmo in no group cycles the slots with either shortcut.
    const auto from_flatten = compute_bar_slots(bar, groups, "flatten", {"rotate", "fdm_supports"});
    CHECK(bar_cycle_order(from_flatten, "flatten", false, true, {}) == std::vector<std::string>{"fdm_supports", "rotate"});
}

TEST_CASE("Gizmo cycling skips what cannot open and needs the open gizmo on the bar", "[ToolbarLayout]")
{
    const auto slots = compute_bar_slots({"move", "rotate", "scale", "flatten"}, {}, "move", {});
    CHECK(bar_cycle_order(slots, "move", false, true, {"rotate", "flatten"}) == std::vector<std::string>{"scale"});
    CHECK(bar_cycle_order(slots, "move", false, true, {"rotate", "scale", "flatten"}).empty());
    CHECK(bar_cycle_order(slots, "emboss", false, true, {}).empty());
}

TEST_CASE("ToolbarLayout user groups survive a saved groups value that is not an array", "[ToolbarLayout]")
{
    ToolbarLayout l = parse_toolbar_layout(R"({"version":1,"groups":"weird"})");
    REQUIRE(group_icons(l, {"seam", "fuzzy_skin"}, "G"));
    const ToolbarLayout back = parse_toolbar_layout(serialize_toolbar_layout(l));
    REQUIRE(back.groups.size() == 1);
    CHECK(back.groups[0].name == "G");
}
