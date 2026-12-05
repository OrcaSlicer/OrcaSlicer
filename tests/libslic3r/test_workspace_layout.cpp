#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/WorkspaceLayout.hpp"
#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {
WorkspacePlateBounds bed(const std::string& stage, double x, double y, double width = 200., double depth = 200.,
                         bool locked = false)
{
    return {stage, Vec2d(x, y), BoundingBoxf(Vec2d(x, y), Vec2d(x + width, y + depth)), locked};
}
}

TEST_CASE("A stage frame leaves room for each member bed's title panel and controls", "[WorkspaceLayout]")
{
    // Widths from 60 mm keep the frame above its 200 mm minimum without padding.
    const double width = GENERATE(60., 100., 180., 250., 400.);
    const WorkspaceStage stage{"stage", "Fit check", Vec2d(0, 0)};
    const std::vector<WorkspacePlateBounds> plates{bed("stage", 0., 0., width, 150.)};
    const auto minimum = workspace_stage_minimum_bounds(stage, plates);
    // The title panel spans at least 180 mm, past a narrower bed, and the controls follow the wider of the two.
    const double panel = std::clamp(width, workspace_title_min_width, workspace_title_max_width);
    CHECK_THAT(minimum.max.x(), WithinAbs(std::max(width, panel) + workspace_controls_clearance, 1e-9));
    CHECK_THAT(minimum.max.y(), WithinAbs(150. + workspace_title_clearance, 1e-9));
    CHECK_THAT(minimum.min.x(), WithinAbs(-workspace_stage_margin, 1e-9));
    CHECK_THAT(minimum.min.y(), WithinAbs(-workspace_stage_margin, 1e-9));
    const WorkspaceLayout layout(plates, {stage});
    CHECK_THAT((layout.stage_bounds("stage").max - minimum.max).norm(), WithinAbs(0., 1e-9));
}

TEST_CASE("Other stages keep their gap from a narrow bed's title panel", "[WorkspaceLayout]")
{
    const std::vector<WorkspacePlateBounds> plates{bed("narrow", 0., 0., 100., 100.)};
    const WorkspaceStage narrow{"narrow", "Narrow", Vec2d(0, 0)};
    // 180 mm title panel and 80 mm controls: the frame ends 260 mm right of the bed's edge, not 180 mm.
    const WorkspaceLayout alone(plates, {narrow});
    REQUIRE_THAT(alone.stage_bounds("narrow").max.x(), WithinAbs(260., 1e-9));
    CHECK_FALSE(alone.can_add_stage({"empty", "Empty", Vec2d(279., 0.)}));
    CHECK(alone.can_add_stage({"empty", "Empty", Vec2d(280., 0.)}));

    const WorkspaceLayout layout(plates, {narrow, {"empty", "Empty", Vec2d(600., 0.)}});
    CHECK_FALSE(layout.move_stage("empty", Vec2d(279., 0.)));
    CHECK(layout.move_stage("empty", Vec2d(280., 0.)));
}

TEST_CASE("Moved plates keep a gap from stationary beds and may pass through each other", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("", 0., 0.), bed("", 210., 0.), bed("", 1000., 0.)}, {});
    // Plate 0 enters plate 1's preceding place while plate 1 moves on.
    const auto moved = layout.move_plates({0, 1}, Vec2d(105., 0.));
    REQUIRE(moved);
    REQUIRE(moved->size() == 2);
    CHECK((*moved)[0].first == 0);
    CHECK_THAT(((*moved)[0].second - Vec2d(105., 0.)).norm(), WithinAbs(0., 1e-9));
    CHECK((*moved)[1].first == 1);
    CHECK_THAT(((*moved)[1].second - Vec2d(315., 0.)).norm(), WithinAbs(0., 1e-9));
    CHECK_FALSE(layout.move_plates({0}, Vec2d(105., 0.)));
    // Five millimetres from plate 2's edge at 1000 mm: plate 1 may end at 995 mm.
    CHECK(layout.move_plates({1}, Vec2d(585., 0.)));
    CHECK_FALSE(layout.move_plates({1}, Vec2d(586., 0.)));
}

TEST_CASE("Plate moves refuse locked, repeated, unknown, stationary and unbounded requests", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("", 0., 0.), bed("", 300., 0., 200., 200., true)}, {});
    CHECK(layout.move_plates({0}, Vec2d(0., 300.)));
    CHECK_FALSE(layout.move_plates({1}, Vec2d(0., 300.)));
    CHECK_FALSE(layout.move_plates({0, 0}, Vec2d(0., 300.)));
    CHECK_FALSE(layout.move_plates({0, 2}, Vec2d(0., 300.)));
    CHECK_FALSE(layout.move_plates({}, Vec2d(0., 300.)));
    CHECK_FALSE(layout.move_plates({0}, Vec2d::Zero()));
    CHECK_FALSE(layout.move_plates({0}, Vec2d(0., workspace_coordinate_limit + 1.)));
    CHECK_FALSE(layout.move_plates({0}, Vec2d(std::numeric_limits<double>::quiet_NaN(), 0.)));
}

TEST_CASE("A stage move carries its members and permits heterogeneous beds", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("fit-check", 0., 0., 180., 180.), bed("fit-check", 190., 0., 350., 350.),
                                  bed("final-parts", 1000., 0., 250., 250., true)},
                                 {{"fit-check", "Fit check", Vec2d(0, 0)}, {"final-parts", "Final parts", Vec2d(1000, 0)}});
    const auto moved = layout.move_stage("fit-check", Vec2d(0., 400.));
    REQUIRE(moved);
    REQUIRE(moved->size() == 2);
    CHECK_THAT(((*moved)[0].second - Vec2d(0., 400.)).norm(), WithinAbs(0., 1e-9));
    CHECK_THAT(((*moved)[1].second - Vec2d(190., 400.)).norm(), WithinAbs(0., 1e-9));
    CHECK(layout.move_stage("fit-check", Vec2d(-600., -400.)));
    // Every member is checked against outside beds before anything moves.
    CHECK_FALSE(layout.move_stage("fit-check", Vec2d(500., 0.)));
}

TEST_CASE("A locked member blocks its stage's move while outside locks do not", "[WorkspaceLayout]")
{
    const bool member_locked = GENERATE(false, true);
    const WorkspaceLayout layout({bed("fit-check", 0., 0., 180., 180.), bed("fit-check", 200., 0., 180., 180., member_locked),
                                  bed("other", 1000., 0., 200., 200., true)},
                                 {{"fit-check", "Fit check", Vec2d(0, 0)}});
    CHECK(layout.move_stage("fit-check", Vec2d(0., 300.)).has_value() == !member_locked);
}

TEST_CASE("Stage moves refuse unbounded, stationary and unknown requests", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("fit-check", 99900., 0., 180., 180.)}, {{"fit-check", "Fit check", Vec2d(99900., 0.)},
                                 {"empty-stage", "Empty", Vec2d(0., 0.)}});
    CHECK_FALSE(layout.move_stage("fit-check", Vec2d(100001., 0.)));
    CHECK_FALSE(layout.move_stage("fit-check", Vec2d(99900., std::numeric_limits<double>::infinity())));
    CHECK_FALSE(layout.move_stage("fit-check", Vec2d(std::numeric_limits<double>::quiet_NaN(), 0.)));
    CHECK_FALSE(layout.move_stage("fit-check", Vec2d(99900., 0.)));
    CHECK_FALSE(layout.move_stage("", Vec2d(0., 100.)));
    CHECK_FALSE(layout.move_stage("missing", Vec2d(0., 100.)));
    const auto empty = layout.move_stage("empty-stage", Vec2d(0., 1000.));
    REQUIRE(empty);
    CHECK(empty->empty());
}

TEST_CASE("Stage members keep the physical gap from outside plates", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("stage", 0., 0., 180., 180.), bed("", 300., 0., 180., 180.)},
                                 {{"stage", "Stage", Vec2d(0, 0)}});
    CHECK(layout.move_stage("stage", Vec2d(115., 0.)));
    CHECK_FALSE(layout.move_stage("stage", Vec2d(116., 0.)));
}

TEST_CASE("Only restoring a stage position may deepen an existing overlap", "[WorkspaceLayout]")
{
    // Imported overlapping stages: moving further into the neighbour is refused unless restoring.
    WorkspaceStage left{"left", "Left", Vec2d(0, 0)};
    WorkspaceStage right{"right", "Right", Vec2d(300, 0)};
    const WorkspaceLayout layout({}, {left, right});
    CHECK_FALSE(layout.move_stage("left", Vec2d(100., 0.)));
    CHECK(layout.move_stage("left", Vec2d(100., 0.), false));
    CHECK(layout.move_stage("left", Vec2d(-100., 0.)));
}

TEST_CASE("Resizing retains generous space for the beds and their controls without moving them", "[WorkspaceLayout]")
{
    const WorkspaceStage stage{"stage", "Fit check", Vec2d(0, 0)};
    const std::vector<WorkspacePlateBounds> plates{bed("stage", 0., 0., 180., 180., true), bed("stage", 240., 0., 350., 350.)};
    const WorkspaceLayout layout(plates, {stage});
    const auto minimum = layout.stage_minimum_bounds("stage");
    CHECK_THAT(minimum.min.x(), WithinAbs(-60, 1e-9));
    CHECK_THAT(minimum.min.y(), WithinAbs(-60, 1e-9));
    CHECK_THAT(minimum.max.x(), WithinAbs(670, 1e-9));
    CHECK_THAT(minimum.max.y(), WithinAbs(450, 1e-9));
    CHECK(layout.can_resize_stage("stage", minimum));
    CHECK(layout.can_resize_stage("stage", BoundingBoxf(minimum.min - Vec2d(100, 100), minimum.max + Vec2d(100, 100))));
    CHECK_FALSE(layout.can_resize_stage("stage", BoundingBoxf(minimum.min + Vec2d(1, 0), minimum.max)));
}

TEST_CASE("A corner drag holds a stage to its member enclosure and minimum size", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("stage", 0., 0.)}, {{"stage", "Fit check", Vec2d(0, 0)}});
    const auto start = layout.stage_bounds("stage");
    const auto minimum = layout.stage_minimum_bounds("stage");
    // Corner 0 is front-left: dragging it inwards stops at the beds' padded enclosure.
    const auto shrunk = layout.resize_from_corner("stage", start, 0, Vec2d(500., 500.));
    CHECK(shrunk.contains(minimum));
    CHECK_THAT((shrunk.min - minimum.min).norm(), WithinAbs(0., 1e-9));
    CHECK_THAT((shrunk.max - start.max).norm(), WithinAbs(0., 1e-9));
    // Corner 3 is rear-right: dragging it outwards grows the frame and keeps its front-left corner.
    const auto grown = layout.resize_from_corner("stage", start, 3, Vec2d(100., 50.));
    CHECK_THAT((grown.max - start.max - Vec2d(100., 50.)).norm(), WithinAbs(0., 1e-9));
    CHECK_THAT((grown.min - start.min).norm(), WithinAbs(0., 1e-9));
    CHECK(layout.can_resize_stage("stage", grown));

    // An empty stage stops at the minimum size.
    const WorkspaceLayout empty({}, {{"empty", "Empty", Vec2d(0, 0)}});
    const auto smallest = empty.resize_from_corner("empty", empty.stage_bounds("empty"), 3, Vec2d(-1000., -1000.));
    CHECK_THAT(smallest.size().x(), WithinAbs(workspace_stage_min_size, 1e-9));
    CHECK_THAT(smallest.size().y(), WithinAbs(workspace_stage_min_size, 1e-9));
    CHECK(empty.can_resize_stage("empty", smallest));

    // The current area is no resize.
    WorkspaceStage sized{"sized", "Sized", Vec2d(0, 0)};
    sized.frame = BoundingBoxf(Vec2d(0, 0), Vec2d(300, 300));
    CHECK_FALSE(WorkspaceLayout({}, {sized}).can_resize_stage("sized", BoundingBoxf(Vec2d(0, 0), Vec2d(300, 300))));
}

TEST_CASE("Empty stages resize to smaller areas and keep their size when moved", "[WorkspaceLayout]")
{
    WorkspaceStage stage{"stage", "Fit check", Vec2d(100, -200)};
    const BoundingBoxf requested(Vec2d(-250, -600), Vec2d(0, -300));
    const WorkspaceLayout layout({}, {stage});
    REQUIRE(layout.can_resize_stage("stage", requested));
    REQUIRE_FALSE(layout.can_resize_stage("stage", BoundingBoxf(requested.min, requested.min + Vec2d(199, 300))));
    stage.frame = BoundingBoxf(requested.min - stage.position, requested.max - stage.position);
    REQUIRE_THAT(workspace_stage_bounds(stage, {}).size().x(), WithinAbs(250, 1e-9));
    const Vec2d delta(50, -125);
    stage.position += delta;
    REQUIRE_THAT((workspace_stage_bounds(stage, {}).min - requested.min - delta).norm(), WithinAbs(0, 1e-9));
}

TEST_CASE("Resize preflight rejects nonfinite undefined or excessive stage areas", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({}, {{"stage", "Fit check", Vec2d(0, 0)}});
    CHECK_FALSE(layout.can_resize_stage("stage", {}));
    CHECK_FALSE(layout.can_resize_stage("stage", BoundingBoxf(Vec2d(0, 0), Vec2d(100001, 300))));
    CHECK_FALSE(layout.can_resize_stage("stage", BoundingBoxf(Vec2d(0, 0), Vec2d(300, std::numeric_limits<double>::infinity()))));
    CHECK_FALSE(layout.can_resize_stage("stage", BoundingBoxf(Vec2d(std::numeric_limits<double>::quiet_NaN(), 0), Vec2d(300, 300))));
    CHECK_FALSE(layout.can_resize_stage("missing", BoundingBoxf(Vec2d(0, 0), Vec2d(300, 300))));
}

TEST_CASE("Assigning plates checks the enlarged frame against other stages", "[WorkspaceLayout]")
{
    // Grouping plate 1 stretches stage A to 680 mm; stage B needs its 20 mm gap beyond that.
    const double b = GENERATE(690., 700.);
    const WorkspaceLayout layout({bed("a", 0., 0.), bed("", 400., 0.)},
                                 {{"a", "A", Vec2d(0, 0)}, {"b", "B", Vec2d(b, 0.)}});
    CHECK(layout.can_assign({1}, "a") == (b >= 700.));
    CHECK(layout.can_assign({1}, "b"));
    CHECK(layout.can_assign({0}, ""));
    CHECK_FALSE(layout.can_assign({}, "a"));
    CHECK_FALSE(layout.can_assign({2}, "a"));
    CHECK_FALSE(layout.can_assign({1}, "missing"));
}

TEST_CASE("A pinned frame stays in place and keeps other stages clear while its plate is dragged away", "[WorkspaceLayout]")
{
    const WorkspaceStage a{"a", "A", Vec2d(0, 0)};
    const WorkspaceStage b{"b", "B", Vec2d(400, 0)};
    const auto frame = WorkspaceLayout({bed("a", 0., 0.)}, {a}).stage_bounds("a");
    const std::vector<WorkspacePlateBounds> dragged{bed("a", 1000., 0.)};
    // Unpinned, the frame follows its member bed and stage B may approach the old area.
    const WorkspaceLayout following(dragged, {a, b});
    CHECK(following.stage_bounds("a").min.x() > frame.max.x());
    CHECK(following.move_stage("b", Vec2d(290., 0.)));
    const WorkspaceLayout pinned(dragged, {a, b}, {{"a", frame}});
    CHECK_THAT((pinned.stage_bounds("a").min - frame.min).norm(), WithinAbs(0., 1e-9));
    CHECK_THAT((pinned.stage_bounds("a").max - frame.max).norm(), WithinAbs(0., 1e-9));
    CHECK_FALSE(pinned.move_stage("b", Vec2d(290., 0.)));
    CHECK(pinned.move_stage("b", Vec2d(300., 0.)));
}

TEST_CASE("Arrangement rows avoid locked beds and stages and skip removed plates", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("", 0., 0., 200., 200., true), bed("", 1000., -800.), bed("s", 3000., 500.),
                                  bed("", 2000., -1600.), bed("", 5000., -5000.)},
                                 {{"s", "S", Vec2d(3000., 500.)}});
    const auto rows = layout.arrangement({4});
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].first == 1);
    CHECK(rows[1].first == 3);
    // Stage S's frame reaches 700 + 100 mm of title clearance, above the locked bed's 200 mm.
    const double row_y = 800. + workspace_title_clearance + workspace_plate_gap;
    CHECK_THAT((rows[0].second - Vec2d(0., row_y)).norm(), WithinAbs(0., 1e-9));
    CHECK_THAT((rows[1].second - Vec2d(200. + workspace_controls_clearance, row_y)).norm(), WithinAbs(0., 1e-9));
    CHECK(WorkspaceLayout({bed("", 0., 0., 200., 200., true), bed("s", 400., 0.)}, {{"s", "S", Vec2d(400., 0.)}}).arrangement().empty());
}

TEST_CASE("A new stage plate takes the first free place in the stage grid", "[WorkspaceLayout]")
{
    const BoundingBoxf bed200(Vec2d(0, 0), Vec2d(200, 200));
    // The grid steps by the bed plus 80 mm for controls: 0 and 280 mm are taken.
    const WorkspaceLayout layout({bed("s", 0., 0.), bed("", 280., 0.)}, {{"s", "S", Vec2d(0, 0)}});
    const auto slot = layout.new_plate_slot(Vec2d(0., 0.), bed200);
    REQUIRE(slot);
    CHECK_THAT((*slot - Vec2d(560., 0.)).norm(), WithinAbs(0., 1e-9));
    // Rows step down by the bed plus 100 mm for titles once a row is full.
    const WorkspaceLayout full_row({bed("s", 0., 0., 1100., 200.)}, {{"s", "S", Vec2d(0, 0)}});
    const auto below = full_row.new_plate_slot(Vec2d(0., 0.), bed200);
    REQUIRE(below);
    CHECK_THAT((*below - Vec2d(0., -300.)).norm(), WithinAbs(0., 1e-9));
    CHECK_FALSE(WorkspaceLayout({bed("", -1000., -5000., 3000., 6000.)}, {}).new_plate_slot(Vec2d(0., 0.), bed200));
    CHECK_FALSE(layout.new_plate_slot(Vec2d(0., 0.), BoundingBoxf()));
}

TEST_CASE("Layout edits refuse invalid stages", "[WorkspaceLayout]")
{
    const WorkspaceLayout layout({bed("", 0., 0.)}, {{"stage-1", "Fit check", Vec2d(1000., 0.)}});
    CHECK(layout.can_add_stage({"stage-2", "Final parts", Vec2d(2000., 0.)}));
    CHECK(layout.can_add_stage({"stage-2", "Grouped", Vec2d(0., 0.)}, 0));
    CHECK_FALSE(layout.can_add_stage({"stage-1", "Duplicate", Vec2d(3000., 0.)}));
    CHECK_FALSE(layout.can_add_stage({"stage/2", "Unsafe", Vec2d(3000., 0.)}));
    CHECK_FALSE(layout.can_add_stage({"stage-2", " \t", Vec2d(3000., 0.)}));
    CHECK_FALSE(layout.can_add_stage({"stage-2", "Far", Vec2d(workspace_coordinate_limit + 1., 0.)}));
    CHECK_FALSE(layout.can_add_stage({"stage-2", "Member", Vec2d(3000., 0.)}, 1));
    CHECK_FALSE(layout.move_stage("stage-1", Vec2d(workspace_coordinate_limit + 1., 0.)));

    std::vector<WorkspaceStage> catalog;
    for (size_t i = 0; i + 1 < workspace_stage_capacity; ++i)
        catalog.push_back({"s" + std::to_string(i), "Stage", Vec2d(500. * double(i % 100), 500. * double(i / 100))});
    const WorkspaceStage extra{"extra", "Extra", Vec2d(-5000., -5000.)};
    CHECK(WorkspaceLayout({}, catalog).can_add_stage(extra));
    catalog.push_back({"last", "Last", Vec2d(-10000., -10000.)});
    CHECK_FALSE(WorkspaceLayout({}, catalog).can_add_stage(extra));
}
