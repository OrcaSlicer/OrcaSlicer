#include "slic3r/GUI/LaneFeedsDialog.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <cstddef>
#include <string>
#include <vector>

#include <wx/string.h>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

const std::vector<int>      THREE_TOOLHEADS{1, 1, 1};
const std::vector<LaneFeed> ONE_LANE_EACH{{1, 0}, {2, 0}, {3, 0}};

} // namespace

TEST_CASE("The lane list keeps its text until a lane changes", "[LaneFeedsDialog]")
{
    const std::string text = GENERATE(as<std::string>{}, "", " 1 , 1,2", "2,1,1,3,2", "1,2,9");
    CAPTURE(text);
    LaneFeedsModel model(text, THREE_TOOLHEADS, ONE_LANE_EACH);
    if (!model.lanes().empty())
        model.set(0, LaneFeed(model.lanes().front()));
    model.set(99, {1, 0});
    model.remove(99);
    CHECK(model.text() == text);
}

TEST_CASE("An empty text shows the default lanes, and an edit writes them out", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("", THREE_TOOLHEADS, ONE_LANE_EACH);
    CHECK(model.source() == LaneFeedsModel::Source::Default);
    CHECK(model.lanes() == ONE_LANE_EACH);

    SECTION("adding a lane") {
        model.add();
        CHECK(model.text() == "1,2,3,1");
    }
    SECTION("changing a lane, and back") {
        model.set(2, {1, 0});
        CHECK(model.text() == "1,2,1");
        model.set(2, {3, 0});
        CHECK(model.text() == "1,2,3");
    }
    SECTION("removing a lane") {
        model.remove(0);
        CHECK(model.text() == "2,3");
    }
    CHECK(model.source() == LaneFeedsModel::Source::List);
}

TEST_CASE("A text that is no valid list shows no lanes and is replaced by the first added lane", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("1,2,9", THREE_TOOLHEADS, ONE_LANE_EACH);
    CHECK(model.source() == LaneFeedsModel::Source::Unreadable);
    CHECK(model.lanes().empty());
    model.add();
    CHECK(model.source() == LaneFeedsModel::Source::List);
    CHECK(model.text() == "1");
}

TEST_CASE("A typed list replaces the lanes and keeps its spaces", "[LaneFeedsDialog]")
{
    LaneFeedsModel model(GENERATE(as<std::string>{}, "", "2,2", "1,2,9"), THREE_TOOLHEADS, ONE_LANE_EACH);
    model.set_text("3, 1");
    CHECK(model.source() == LaneFeedsModel::Source::List);
    CHECK(model.lanes() == std::vector<LaneFeed>{{3, 0}, {1, 0}});
    CHECK(model.text() == "3, 1");
}

TEST_CASE("A typed entry that can't be read leaves only its own lane without a toolhead", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("1,2,3,2", THREE_TOOLHEADS, ONE_LANE_EACH);
    const std::string entry = GENERATE(as<std::string>{}, "21", "", "2:1", "x");
    CAPTURE(entry);
    model.set_text("1,2,3," + entry);
    CHECK(model.source() == LaneFeedsModel::Source::Invalid);
    CHECK(model.lanes() == std::vector<LaneFeed>{{1, 0}, {2, 0}, {3, 0}, {0, 0}});
    CHECK(model.text() == "1,2,3," + entry);

    SECTION("picking a toolhead for the lane makes the list valid") {
        model.set(3, {3, 0});
        CHECK(model.source() == LaneFeedsModel::Source::List);
        CHECK(model.text() == "1,2,3,3");
    }
    SECTION("removing the lane makes the list valid") {
        model.remove(3);
        CHECK(model.source() == LaneFeedsModel::Source::List);
        CHECK(model.text() == "1,2,3");
    }
    SECTION("editing the other lanes keeps the entry") {
        model.remove(0);
        model.set(0, {1, 0});
        model.add();
        CHECK(model.source() == LaneFeedsModel::Source::Invalid);
        CHECK(model.text() == "1,3," + entry + ",1");
    }
}

TEST_CASE("A typed list over the filament limit is not valid and shows lanes up to the limit", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("", THREE_TOOLHEADS, ONE_LANE_EACH);
    std::string    text = "1";
    for (size_t i = 0; i < MAXIMUM_EXTRUDER_NUMBER; ++i)
        text += ",1";
    model.set_text(text);
    CHECK(model.source() == LaneFeedsModel::Source::Invalid);
    CHECK(model.lanes().size() == MAXIMUM_EXTRUDER_NUMBER);
}

TEST_CASE("Typing the original text again brings it back, even when it can't be read", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("1,2,9", THREE_TOOLHEADS, ONE_LANE_EACH);
    model.set_text("1,2");
    REQUIRE(model.source() == LaneFeedsModel::Source::List);
    model.set_text("1,2,9");
    CHECK(model.source() == LaneFeedsModel::Source::Unreadable);
    CHECK(model.text() == "1,2,9");
}

TEST_CASE("Clearing the text goes back to the default", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("2,1", THREE_TOOLHEADS, ONE_LANE_EACH);
    model.set_text(GENERATE(as<std::string>{}, "", "  "));
    CHECK(model.source() == LaneFeedsModel::Source::Default);
    CHECK(model.lanes() == ONE_LANE_EACH);
    CHECK(model.text().empty());
}

TEST_CASE("Reset and removing the last lane both go back to the default", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("2", THREE_TOOLHEADS, ONE_LANE_EACH);
    if (GENERATE(true, false))
        model.reset();
    else
        model.remove(0);
    CHECK(model.source() == LaneFeedsModel::Source::Default);
    CHECK(model.lanes() == ONE_LANE_EACH);
    CHECK(model.text().empty());
}

TEST_CASE("The lane list stops growing at the filament limit", "[LaneFeedsDialog]")
{
    LaneFeedsModel model("", THREE_TOOLHEADS, {});
    for (size_t i = 0; i < MAXIMUM_EXTRUDER_NUMBER + 5; ++i)
        model.add();
    CHECK(model.lanes().size() == MAXIMUM_EXTRUDER_NUMBER);
    CHECK_FALSE(model.can_add());
}

TEST_CASE("Lane numbers are shortened to ranges of three or more", "[LaneFeedsDialog]")
{
    CHECK(lane_numbers_text({}).empty());
    CHECK(lane_numbers_text({2}) == "2");
    CHECK(lane_numbers_text({2, 3}) == "2, 3");
    CHECK(lane_numbers_text({1, 2, 3, 4, 7}) == "1-4, 7");
    CHECK(lane_numbers_text({1, 3, 4, 6, 7, 8}) == "1, 3, 4, 6-8");
}

TEST_CASE("The selection text names what a lane feeds", "[LaneFeedsDialog]")
{
    const LaneFeed no_target;
    LaneFeedsModel model("2,1", THREE_TOOLHEADS, ONE_LANE_EACH);
    CHECK(lane_selection_text(model, -1, no_target).empty());
    CHECK(lane_selection_text(model, 2, no_target).empty());
    CHECK(lane_selection_text(model, 0, no_target) == wxString::FromUTF8("Selection: Lane 1 → Toolhead 2"));
    model.set_text("2,x");
    CHECK(lane_selection_text(model, 1, no_target) == "Selection: Lane 2 can't be read");

    const LaneFeedsModel racks("1,2,2:3", {1, 6}, {});
    CHECK(lane_selection_text(racks, 1, no_target) == wxString::FromUTF8("Selection: Lane 2 → Toolhead 2, any hotend"));
    CHECK(lane_selection_text(racks, 2, no_target) == wxString::FromUTF8("Selection: Lane 3 → Toolhead 2, hotend 3"));
    CHECK(lane_selection_text(LaneFeedsModel("1:3", {9}, {}), 0, no_target) == wxString::FromUTF8("Selection: Lane 1 → Hotend 3"));
}

TEST_CASE("The selection text lists the lanes that can feed a target", "[LaneFeedsDialog]")
{
    const LaneFeedsModel toolheads("1,2,1,1,1,2", THREE_TOOLHEADS, ONE_LANE_EACH);
    CHECK(lane_selection_text(toolheads, -1, {1, 0}) == wxString::FromUTF8("Selection: Toolhead 1 → 4 lanes (1, 3-5)"));
    CHECK(lane_selection_text(toolheads, -1, {3, 0}) == wxString::FromUTF8("Selection: Toolhead 3 → no lanes"));

    const LaneFeedsModel racks("1,2,2:3", {1, 6}, {});
    CHECK(lane_selection_text(racks, -1, {2, 0}) == wxString::FromUTF8("Selection: Toolhead 2 → 2 lanes (2, 3)"));
    CHECK(lane_selection_text(racks, -1, {2, 3}) == wxString::FromUTF8("Selection: Toolhead 2, hotend 3 → 2 lanes (2, 3)"));
    CHECK(lane_selection_text(racks, -1, {2, 1}) == wxString::FromUTF8("Selection: Toolhead 2, hotend 1 → 1 lane (2)"));
}

TEST_CASE("The summary counts the lanes and what they feed", "[LaneFeedsDialog]")
{
    CHECK(lane_feeds_summary("", THREE_TOOLHEADS) == "Default");
    CHECK(lane_feeds_summary("1,9", THREE_TOOLHEADS) == "Can't be read");
    CHECK(lane_feeds_summary("2,1,1,3,2", THREE_TOOLHEADS) == "5 lanes, 3 toolheads");
    CHECK(lane_feeds_summary("2", THREE_TOOLHEADS) == "1 lane, 1 toolhead");
    CHECK(lane_feeds_summary("1:1,1:1,1:2", {9}) == "3 lanes, 2 hotends");
    CHECK(lane_feeds_summary("1,1:2", {9}) == "2 lanes, 9 hotends");
}
