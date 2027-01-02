// Orca: This suite links libslic3r_gui; the Design tab's sketch tool needs no wx application or GL
// context until it renders.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    // Match the GUI precompiled header: wx/msw/wrapcctl.h needs HDITEM from CommCtrl.h.
    #include <CommCtrl.h>
#endif

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include <cstddef>
#include <math.h>

#include <imgui/imgui.h>
#include <wx/gdicmn.h>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/CAD/CadDocument.hpp"
#include "slic3r/GUI/CAD/DesignRibbonTable.hpp"
#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/CAD/DesignCardModel.hpp"
#include "slic3r/GUI/CAD/DesignSketchTool.hpp"
#include "slic3r/GUI/CAD/SketchInlineEditor.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "test_utils.hpp"
#include "slic3r/GUI/CAD/DesignOffer.hpp"
#include <catch2/catch_message.hpp>

using namespace Slic3r;
using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

SketchEntity circle(const Vec2d& c, double r)
{
    SketchEntity e;
    e.type   = SketchEntity::Type::Circle;
    e.center = e.p0 = c;
    e.radius = r;
    return e;
}

// Two committed sketches on XY: feature 1 a 10 mm circle at (50, 20), feature 2 a 5 mm one at (-60, 0).
void show_two_sketches(DesignSketchTool& tool)
{
    tool.set_display_sketches({ { { circle({ 50., 20. }, 10.) }, SketchPlane::XY(), 1 },
                                { { circle({ -60., 0. }, 5.) }, SketchPlane::XY(), 2 } });
}

// The Design tab's base planes, all through one origin, as DesignPanel shows them.
std::vector<SketchPlane> base_planes() { return { SketchPlane::XY(), SketchPlane::XZ(), SketchPlane::YZ() }; }

// The squares the base planes are drawn as, through a modeling origin at `origin`.
std::vector<SketchPlane> reference_squares(const Vec3d& origin, double half)
{
    std::vector<SketchPlane> squares;
    for (SketchPlane plane : base_planes()) {
        plane.origin += origin;
        squares.push_back(reference_square(plane, int(squares.size()), half));
    }
    return squares;
}

struct View
{
    Vec3d eye;
    Vec3d forward;
    bool  perspective;
};

// Eyes in four octants, off every plane, plus two orthographic directions.
const View kViews[] = {
    { Vec3d(300., -400., 250.), Vec3d(-300., 400., -250.).normalized(), true },
    { Vec3d(-350., -200., 300.), Vec3d(350., 200., -300.).normalized(), true },
    { Vec3d(250., 300., -200.), Vec3d(-250., -300., 200.).normalized(), true },
    { Vec3d(-300., 350., -250.), Vec3d(300., -350., 250.).normalized(), true },
    { Vec3d::Zero(), Vec3d(-0.5, 0.7, -0.5).normalized(), false },
    { Vec3d::Zero(), Vec3d(0.3, 0.4, 0.85).normalized(), false },
};

double area(const PlanePiece& piece, const SketchPlane& plane)
{
    Vec3d sum = Vec3d::Zero();
    for (size_t i = 0; i < piece.corners.size(); ++i)
        sum += piece.corners[i].cross(piece.corners[(i + 1) % piece.corners.size()]);
    return 0.5 * std::abs(sum.dot(plane.x_axis.cross(plane.y_axis)));
}

// How far along the ray (from, unit dir) it crosses `piece`, or nothing if it misses.
std::optional<double> hit_distance(const PlanePiece& piece, const SketchPlane& plane, const Vec3d& from, const Vec3d& dir)
{
    const Vec3d  n  = plane.x_axis.cross(plane.y_axis);
    const double dn = n.dot(dir);
    if (std::abs(dn) < 1e-9)
        return std::nullopt;
    const double t = n.dot(piece.corners.front() - from) / dn;
    if (t <= 0.)
        return std::nullopt;
    const Vec3d x  = from + dir * t;
    double      lo = 0., hi = 0.;
    for (size_t i = 0; i < piece.corners.size(); ++i) {
        const Vec3d& a = piece.corners[i];
        const Vec3d& b = piece.corners[(i + 1) % piece.corners.size()];
        const double s = (b - a).cross(x - a).dot(n);
        lo = std::min(lo, s);
        hi = std::max(hi, s);
    }
    if (lo < 0. && hi > 0.)
        return std::nullopt;   // outside one of the edges
    return t;
}

struct SightLines
{
    int overlapping  = 0;   // sight lines through two or more pieces, where draw order matters
    int out_of_order = 0;   // ...of which meet a nearer piece before a farther one
};

// Translucent pieces blend correctly only if, along every line of sight, each piece is drawn after
// every piece behind it. The lines of sight aim at points of the box [lo, hi].
SightLines sight_lines(const std::vector<SketchPlane>& planes, double half, const View& view, const Vec3d& lo, const Vec3d& hi)
{
    const std::vector<PlanePiece> pieces = planes_back_to_front(planes, half, view.eye, view.forward, view.perspective);
    std::mt19937                           rng(7);
    std::uniform_real_distribution<double> unit(0., 1.);
    SightLines                             seen;
    for (int r = 0; r < 500; ++r) {
        const Vec3d target = lo + (hi - lo).cwiseProduct(Vec3d(unit(rng), unit(rng), unit(rng)));
        const Vec3d from = view.perspective ? view.eye : Vec3d(target - view.forward * (10. * half));
        const Vec3d dir  = (target - from).normalized();
        double      last = std::numeric_limits<double>::max();
        int         hits = 0;
        bool        ok   = true;
        for (const PlanePiece& piece : pieces)
            if (const std::optional<double> t = hit_distance(piece, planes[piece.plane], from, dir)) {
                ok   = ok && *t <= last + 1e-6 * half;
                last = *t;
                ++hits;
            }
        if (hits >= 2) {
            ++seen.overlapping;
            seen.out_of_order += ok ? 0 : 1;
        }
    }
    return seen;
}

// The sketch's value field in a fresh ImGui context, as at launch: its window has never been drawn.
// Sized as at 150 % display scaling: the app's 18 px font at 27 px and the window style scaled by
// 1.5. The font atlas is built on the CPU, so frames run without OpenGL.
struct ValueFieldFrames
{
    static constexpr float kScale = 1.5f;

    ImGuiWrapper          imgui;
    SketchInlineEditor    field;
    std::optional<double> committed;

    ValueFieldFrames()
    {
        imgui.set_display_size(1600.f, 1000.f);
        ImFontConfig font;
        font.SizePixels = 18.f * kScale;
        ImGui::GetIO().Fonts->AddFontDefault(&font);
        unsigned char* pixels = nullptr;
        int            width = 0, height = 0;
        ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    }

    void open(double prefill)
    {
        committed.reset();
        field.open(wxPoint(800, 500), prefill, "Width", [this](double v) { committed = v; }, [] {});
    }

    void frames(int n)
    {
        for (int i = 0; i < n; ++i) {
            ImGui::NewFrame();
            field.render(imgui, kScale);
            ImGui::EndFrame();
        }
    }

    // Types `digits` with no click, the way the canvas hands ImGui a key's characters, and draws the
    // frame that reads them.
    void type(const char* digits)
    {
        for (const char* c = digits; *c != '\0'; ++c)
            ImGui::GetIO().AddInputCharacter(static_cast<unsigned int>(*c));
        frames(1);
    }

    // Return, routed as the Design panel routes it: to the field while it holds the keyboard, else
    // to commit(), which takes what the field shows.
    void enter()
    {
        if (!field.has_focus()) {
            field.commit();
            return;
        }
        ImGuiIO& io = ImGui::GetIO();
        io.KeysDown[io.KeyMap[ImGuiKey_Enter]] = true;
        frames(1);
        io.KeysDown[io.KeyMap[ImGuiKey_Enter]] = false;
    }
};

} // namespace

TEST_CASE("Fit frames the picked sketch region, not the other sketches", "[DesignSketchTool]")
{
    DesignSketchTool   tool;
    GLVolumeCollection no_bodies;
    show_two_sketches(tool);
    tool.set_display_pick(1, 0);

    const BoundingBoxf3 box = tool.fit_box(no_bodies);
    REQUIRE(box.defined);
    CHECK_THAT(box.min.x(), WithinAbs(40., 0.5));
    CHECK_THAT(box.max.x(), WithinAbs(60., 0.5));
    CHECK_THAT(box.min.y(), WithinAbs(10., 0.5));
    CHECK_THAT(box.max.y(), WithinAbs(30., 0.5));
    // Zoom to selection frames the same region, the padding left to the canvas.
    CHECK_THAT(tool.selection_box().min.x(), WithinAbs(40., 0.5));
    CHECK_THAT(tool.selection_box().size().z(), WithinAbs(0., 1e-9));
}

TEST_CASE("Fit frames every sketch when nothing is picked", "[DesignSketchTool]")
{
    DesignSketchTool   tool;
    GLVolumeCollection no_bodies;
    show_two_sketches(tool);

    const BoundingBoxf3 box = tool.fit_box(no_bodies);
    REQUIRE(box.defined);
    CHECK_THAT(box.min.x(), WithinAbs(-65., 0.5));
    CHECK_THAT(box.max.x(), WithinAbs(60., 0.5));
    // Zoom to selection has no such fallback.
    CHECK_FALSE(tool.selection_box().defined);
}

TEST_CASE("Fit frames the sketch being drawn along with the committed ones", "[DesignSketchTool]")
{
    DesignSketchTool   tool;
    GLVolumeCollection no_bodies;
    show_two_sketches(tool);
    // A 100 mm line up the XZ plane, whose y axis is world Z.
    SketchEntity line;
    line.p0 = { 0., 0. };
    line.p1 = { 0., 100. };
    tool.begin_edit({ line }, {}, SketchPlane::XZ());

    const BoundingBoxf3 box = tool.fit_box(no_bodies);
    REQUIRE(box.defined);
    CHECK_THAT(box.max.z(), WithinAbs(100., 1e-6));
    CHECK_THAT(box.min.x(), WithinAbs(-65., 0.5));
}

TEST_CASE("Fit gives a flat sketch depth, so it can be framed edge-on", "[DesignSketchTool]")
{
    DesignSketchTool   tool;
    GLVolumeCollection no_bodies;
    show_two_sketches(tool);
    tool.set_display_pick(2, 0);

    const BoundingBoxf3 box = tool.fit_box(no_bodies);
    REQUIRE(box.defined);
    CHECK(box.size().z() > 0.);
    CHECK_THAT(box.center().z(), WithinAbs(0., 1e-9));
}

TEST_CASE("Fit frames nothing when the Design tab shows nothing", "[DesignSketchTool]")
{
    DesignSketchTool   tool;
    GLVolumeCollection no_bodies;
    CHECK_FALSE(tool.fit_box(no_bodies).defined);
}

TEST_CASE("A sketch's box lies on its own plane", "[DesignSketchTool]")
{
    // A 5 mm circle at (10, 20) on XZ, whose y axis is world Z.
    const BoundingBoxf3 box = DesignSketchTool::sketch_box({ circle({ 10., 20. }, 5.) }, SketchPlane::XZ());
    REQUIRE(box.defined);
    CHECK_THAT(box.min.x(), WithinAbs(5., 0.05));
    CHECK_THAT(box.max.x(), WithinAbs(15., 0.05));
    CHECK_THAT(box.min.z(), WithinAbs(15., 0.05));
    CHECK_THAT(box.max.z(), WithinAbs(25., 0.05));
    CHECK_THAT(box.size().y(), WithinAbs(0., 1e-9));
    CHECK_FALSE(DesignSketchTool::sketch_box({}, SketchPlane::XY()).defined);

    SketchEntity point;
    point.type = SketchEntity::Type::Point;
    point.p0   = { 3., 4. };
    const BoundingBoxf3 dot = DesignSketchTool::sketch_box({ point }, SketchPlane::XY());
    REQUIRE(dot.defined);
    CHECK_THAT(dot.min.x(), WithinAbs(3., 1e-9));
    CHECK_THAT(dot.min.y(), WithinAbs(4., 1e-9));
}

TEST_CASE("A face's box comes from the pick mesh, on a hidden body too", "[DesignSketchTool]")
{
    // One triangle per body: body 0 near the origin, body 1, hidden, 100 mm along X.
    indexed_triangle_set its;
    its.vertices = { { 0.f, 0.f, 0.f }, { 10.f, 0.f, 0.f }, { 0.f, 10.f, 5.f },
                     { 100.f, 0.f, 0.f }, { 110.f, 0.f, 0.f }, { 100.f, 10.f, 5.f } };
    its.indices  = { { 0, 1, 2 }, { 3, 4, 5 } };
    const TriangleMesh          mesh(its);
    const std::vector<CadBody>  bodies(2);
    const std::vector<int>      tri_face{ 0, 0 };
    const std::vector<int>      tri_body{ 0, 1 };
    const std::vector<bool>     visible{ true, false };
    DesignSketchTool            tool;
    tool.set_solid_pick(&bodies, &mesh, &tri_face, &tri_body, &visible);

    const BoundingBoxf3 box = tool.faces_box({ { 1, 0 } });
    REQUIRE(box.defined);
    CHECK_THAT(box.min.x(), WithinAbs(100., 1e-6));
    CHECK_THAT(box.max.x(), WithinAbs(110., 1e-6));
    CHECK_THAT(box.max.z(), WithinAbs(5., 1e-6));
    CHECK_FALSE(tool.faces_box({}).defined);

    // CadDocument::faces_made_by may list a body's faces after a later body's.
    const BoundingBoxf3 both = tool.faces_box({ { 1, 0 }, { 0, 0 } });
    REQUIRE(both.defined);
    CHECK_THAT(both.min.x(), WithinAbs(0., 1e-6));
    CHECK_THAT(both.max.x(), WithinAbs(110., 1e-6));
}

TEST_CASE("A face, edges or a vertex is selected by id only where a click could pick it", "[DesignSketchTool]")
{
    // Two 40 x 20 x 10 boxes, the second 100 mm along X.
    CadDocument doc;
    doc.add_extrude(doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 20, 0, "Sketch"), 10.0, false,
                    BooleanMode::New, "Extrude");
    SketchPlane beside = SketchPlane::XY();
    beside.origin += Vec3d(100., 0., 0.);
    doc.add_extrude(doc.add_sketch(SketchShape::Rectangle, beside, 40, 20, 0, "Sketch"), 10.0, false, BooleanMode::New,
                    "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    using Sel = DesignSketchTool::SolidSel;
    DesignSketchTool tool;
    int              fired = 0;
    tool.on_solid_selection_changed = [&fired](int, int, int, int) { ++fired; };

    // With no pick shapes there is nothing a click picks: the check says why, and selecting changes nothing.
    std::string why;
    CHECK_FALSE(tool.can_select_solid(Sel::Face, 0, 0, {}, &why));
    CHECK_FALSE(why.empty());
    CHECK_FALSE(tool.select_solid(Sel::Face, 0, 0, {}, Vec3d::Zero()));
    CHECK_FALSE(tool.has_solid_selection());

    std::vector<bool> visible{true, true};
    tool.set_solid_pick(&doc.bodies, &doc.display_mesh, &doc.display_tri_face, &doc.display_tri_body, &visible);
    REQUIRE(tool.select_solid(Sel::Face, 0, 0, {}, Vec3d::Zero()));
    CHECK(fired == 1);
    // Each refusal is decided by the check select_solid() makes, and leaves the face selected and nothing fired.
    const auto refused = [&](Sel kind, int body, int face, const std::vector<int>& edges) {
        std::string reason;
        CHECK_FALSE(tool.can_select_solid(kind, body, face, edges, &reason));
        CHECK_FALSE(reason.empty());
        CHECK_FALSE(tool.select_solid(kind, body, face, edges, Vec3d::Zero()));
        CHECK(tool.selected_faces() == std::vector<std::pair<int, int>>{{0, 0}});
        CHECK(fired == 1);
    };
    refused(Sel::Face, 0, 99, {});
    refused(Sel::Edge, 0, -1, {});
    refused(Sel::Edge, 0, -1, {1, 1});
    refused(Sel::Edge, 0, -1, {999});
    refused(Sel::Face, 2, 0, {});
    // An id the body does not have is the pick's; the body still takes picks, which design_select tells apart from the
    // view's state.
    CHECK(tool.body_takes_pick(0));
    CHECK(tool.body_takes_pick(1));
    // A hidden body takes no click, nor does one a pick is held off (a card's focus on another body): the view's state,
    // whatever the ids.
    visible[1] = false;
    refused(Sel::Vertex, 1, -1, {});
    std::string state;
    CHECK_FALSE(tool.body_takes_pick(1, &state));
    CHECK_THAT(state, Catch::Matchers::ContainsSubstring("takes no click"));
    CHECK(tool.body_takes_pick(0));
    visible[1] = true;
    tool.set_pick_only_body(0);
    refused(Sel::Face, 1, 0, {});
    CHECK_FALSE(tool.body_takes_pick(1));
    tool.set_pick_only_body(-1);
    CHECK(tool.can_select_solid(Sel::Edge, 1, -1, {0, 1}));
    // A body the pick shapes do not have has no shape in the view.
    CHECK_FALSE(tool.body_takes_pick(2, &state));
    CHECK_THAT(state, Catch::Matchers::ContainsSubstring("has no shape in the view"));
}

TEST_CASE("Padding a box to frame gives every axis a small extent and leaves a long one alone", "[DesignSketchTool]")
{
    BoundingBoxf3 box;
    box.merge(Vec3d(0., 0., 3.));
    box.merge(Vec3d(100., 4., 3.));
    DesignSketchTool::pad_box(box);
    CHECK_THAT(box.size().x(), WithinAbs(100., 1e-9));
    CHECK_THAT(box.size().y(), WithinAbs(10., 1e-9));
    CHECK_THAT(box.size().z(), WithinAbs(10., 1e-9));
    CHECK_THAT(box.center().z(), WithinAbs(3., 1e-9));

    BoundingBoxf3 none;
    DesignSketchTool::pad_box(none);
    CHECK_FALSE(none.defined);
}

TEST_CASE("Crossing base planes are drawn back to front from any viewpoint", "[DesignSketchTool]")
{
    const View&      view = kViews[GENERATE(range(0, int(std::size(kViews))))];
    const SightLines seen = sight_lines(base_planes(), 75., view, Vec3d::Constant(-0.95 * 75.), Vec3d::Constant(0.95 * 75.));
    CHECK(seen.overlapping >= 200);   // of the 500: most lines of sight into the planes cross two
    CHECK(seen.out_of_order == 0);
}

TEST_CASE("Datum planes are drawn back to front among the base planes", "[DesignSketchTool]")
{
    // A datum parallel to XY 30 mm up, and one tilted 30 degrees about X through (0, 0, 10).
    std::vector<SketchPlane> planes = base_planes();
    SketchPlane              raised = SketchPlane::XY();
    raised.origin                   = Vec3d(0., 0., 30.);
    SketchPlane tilted;
    tilted.origin = Vec3d(0., 0., 10.);
    tilted.y_axis = Vec3d(0., std::cos(M_PI / 6.), std::sin(M_PI / 6.));
    tilted.normal = tilted.x_axis.cross(tilted.y_axis);
    planes.push_back(raised);
    planes.push_back(tilted);

    const View&      view = kViews[GENERATE(range(0, int(std::size(kViews))))];
    const SightLines seen = sight_lines(planes, 75., view, Vec3d::Constant(-0.95 * 75.), Vec3d::Constant(0.95 * 75.));
    CHECK(seen.overlapping >= 200);
    CHECK(seen.out_of_order == 0);
}

TEST_CASE("Cutting the base planes along each other keeps every plane whole", "[DesignSketchTool]")
{
    const std::vector<SketchPlane> planes = base_planes();
    const double                   half   = 75.;
    const View&                    view   = kViews[0];
    std::vector<double>            covered(planes.size(), 0.);
    for (const PlanePiece& piece : planes_back_to_front(planes, half, view.eye, view.forward, view.perspective))
        covered[piece.plane] += area(piece, planes[piece.plane]);
    for (double a : covered)
        CHECK_THAT(a, WithinRel(4. * half * half, 1e-9));
}

TEST_CASE("Base reference planes sit in the octant their names face, clear of the axes", "[DesignSketchTool]")
{
    // Each square is flat in one coordinate and at least `gap` out along the other two, toward
    // (+X, -Y, +Z), so no two of them meet: a point of XY has z = 0, every point of XZ and YZ has
    // z >= gap.
    const Vec3d                    origin(128., 128., 0.), octant(1., -1., 1.);
    const double                   half = 32., gap = reference_square_gap(half);
    const std::vector<SketchPlane> squares = reference_squares(origin, half);
    const int                      flat[] = { 2, 1, 0 };   // XY in z, XZ in y, YZ in x
    for (int i = 0; i < 3; ++i) {
        // The side a name reads from faces into the same octant.
        CHECK(squares[i].x_axis.cross(squares[i].y_axis).dot(octant) > 0.);
        for (const Vec2d& corner : { Vec2d(-half, -half), Vec2d(half, -half), Vec2d(half, half), Vec2d(-half, half) }) {
            const Vec3d x = squares[i].to_world(corner) - origin;
            for (int k = 0; k < 3; ++k)
                if (k == flat[i])
                    CHECK_THAT(x[k], WithinAbs(0., 1e-9));
                else {
                    CHECK(octant[k] * x[k] >= gap - 1e-9);
                    CHECK(octant[k] * x[k] <= gap + 2. * half + 1e-9);
                }
        }
    }
}

TEST_CASE("From the front no base reference plane stands behind another", "[DesignSketchTool]")
{
    // Looking from the front and above, as the Design tab opens: XY lies below the X axis on screen
    // and XZ above it, and YZ is seen edge-on, so no line of sight crosses two squares.
    const double                   half = 32., e = reference_square_gap(half) + 2. * half;
    const std::vector<SketchPlane> squares = reference_squares(Vec3d::Zero(), half);
    const double                   elevation = M_PI / 180. * GENERATE(20., 45., 70.);
    const View                     front{ Vec3d::Zero(), Vec3d(0., std::cos(elevation), -std::sin(elevation)), false };
    CHECK(sight_lines(squares, half, front, Vec3d(0., -e, 0.), Vec3d(e, 0., e)).overlapping == 0);
}

TEST_CASE("A datum's reference square stays centred on its origin", "[DesignSketchTool]")
{
    SketchPlane datum = SketchPlane::XY();
    datum.origin      = Vec3d(10., 20., 30.);
    CHECK((reference_square(datum, 3, 32.).origin - datum.origin).norm() < 1e-12);
}

TEST_CASE("Base reference planes are drawn back to front without being cut", "[DesignSketchTool]")
{
    const double                   half    = 32.;
    const std::vector<SketchPlane> squares = reference_squares(Vec3d::Zero(), half);
    int                            overlapping = 0;
    for (const View& view : kViews) {
        const std::vector<PlanePiece> pieces = planes_back_to_front(squares, half, view.eye, view.forward, view.perspective);
        CHECK(pieces.size() == 3);
        for (const PlanePiece& piece : pieces)
            CHECK(piece.corners.size() == 4);
        const double     e    = reference_square_gap(half) + 2. * half;
        const SightLines seen = sight_lines(squares, half, view, Vec3d(0., -e, 0.), Vec3d(e, 0., e));
        CHECK(seen.out_of_order == 0);
        overlapping += seen.overlapping;
    }
    // These views do see squares behind one another, so the order is actually put to the test.
    CHECK(overlapping >= 50);
}

TEST_CASE("A click takes the nearest reference square along the ray", "[DesignSketchTool]")
{
    const double                   half    = 32.;   // the squares span 8..72 out along both their axes
    const std::vector<SketchPlane> squares = reference_squares(Vec3d::Zero(), half);
    // From the front left through YZ (x = 0) at (0, -20, 40), then on through XZ (y = 0) at (20, 0, 40).
    const Vec3d along(1., 1., 0.);
    CHECK(pick_reference_square(squares, half, Vec3d(-40., -60., 40.), along) == 2);
    // The same line walked the other way meets XZ first.
    CHECK(pick_reference_square(squares, half, Vec3d(60., 40., 40.), -along) == 1);
    // Straight down onto XY, and down the gap beside it, which holds nothing.
    CHECK(pick_reference_square(squares, half, Vec3d(40., -40., 100.), Vec3d(0., 0., -1.)) == 0);
    CHECK(pick_reference_square(squares, half, Vec3d(4., -40., 100.), Vec3d(0., 0., -1.)) == -1);
    // Looking away from the squares.
    CHECK(pick_reference_square(squares, half, Vec3d(40., -40., 100.), Vec3d(0., 0., 1.)) == -1);
}

TEST_CASE("A base plane's name lies inside its own square", "[DesignSketchTool]")
{
    const double                   half    = 32.;
    const std::vector<SketchPlane> squares = reference_squares(Vec3d(128., 128., 0.), half);
    const char*                    names[] = { "XY", "XZ", "YZ" };
    for (int i = 0; i < 3; ++i)
        for (const Vec3d& corner : reference_label_box(squares[i], half, names[i])) {
            const Vec3d d = corner - squares[i].origin;
            CHECK_THAT(d.dot(squares[i].x_axis.cross(squares[i].y_axis)), WithinAbs(0., 1e-9));
            CHECK(std::abs(d.dot(squares[i].x_axis)) < half);
            CHECK(std::abs(d.dot(squares[i].y_axis)) < half);
        }
}

TEST_CASE("A move arrow drag moves the body by the cursor's travel, wherever the arrow is grabbed", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    Transform3d      moved = Transform3d::Identity();
    tool.on_body_move_changed = [&moved](int, const Transform3d& xform) { moved = xform; };
    tool.set_move_gizmo(0, Vec3d::Zero(), Transform3d::Identity(), 10.);
    // Looking straight down onto the X arrow, the cursor over x = `x` on it.
    const auto ray_at = [](double x) { return Linef3(Vec3d(x, 0., 100.), Vec3d(x, 0., 0.)); };

    // Grabbed 12 mm out from the body centre: a 1 mm move moves the body 1 mm, not 13.
    tool.grab_move_arrow(0, ray_at(12.));
    tool.drag_move_arrow(ray_at(13.));
    CHECK_THAT(moved.translation().x(), WithinAbs(1., 1e-9));
    tool.drag_move_arrow(ray_at(17.));
    CHECK_THAT(moved.translation().x(), WithinAbs(5., 1e-9));

    // The next drag carries on from where the body was left: grabbed 3 mm past it, moved 2 mm.
    tool.grab_move_arrow(0, ray_at(8.));
    tool.drag_move_arrow(ray_at(10.));
    CHECK_THAT(moved.translation().x(), WithinAbs(7., 1e-9));
}

TEST_CASE("A move arrow pressed while looking down its axis does not jump on the first move", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    Transform3d      moved = Transform3d::Identity();
    tool.on_body_move_changed = [&moved](int, const Transform3d& xform) { moved = xform; };
    tool.set_move_gizmo(0, Vec3d::Zero(), Transform3d::Identity(), 10.);
    const auto ray_at = [](double x) { return Linef3(Vec3d(x, 0., 100.), Vec3d(x, 0., 0.)); };

    // The press projects nowhere on the X axis, so the first move only finds where it was grabbed.
    tool.grab_move_arrow(0, Linef3(Vec3d(100., 0., 0.), Vec3d::Zero()));
    tool.drag_move_arrow(ray_at(13.));
    CHECK_THAT(moved.translation().x(), WithinAbs(0., 1e-9));
    tool.drag_move_arrow(ray_at(15.));
    CHECK_THAT(moved.translation().x(), WithinAbs(2., 1e-9));
}

TEST_CASE("Every value field takes typed digits from the first one after launch on", "[DesignSketchTool]")
{
    ValueFieldFrames f;
    // Each field is typed into a few frames after it opens, with no click, and Return commits it.
    f.open(120.171);
    f.frames(3);
    f.type("120");
    f.enter();
    REQUIRE(f.committed.has_value());
    CHECK_THAT(*f.committed, WithinAbs(120., 1e-12));

    f.open(80.5);
    f.frames(3);
    f.type("80");
    f.enter();
    REQUIRE(f.committed.has_value());
    CHECK_THAT(*f.committed, WithinAbs(80., 1e-12));
}


// Item 2 (ribbon): the table is derived from the atlas, so every verb is reachable, exactly once.
TEST_CASE("The ribbon table reaches every offer verb exactly once", "[Ribbon]")
{
    using namespace Slic3r::GUI;
    const std::vector<RibbonTab> tabs = build_ribbon_table();
    REQUIRE(tabs.size() == 4);
    std::vector<int> seen(kDesignToolCount, 0);
    for (const RibbonTab& t : tabs)
        for (const RibbonGroup& g : t.groups) {
            CHECK_FALSE(g.verbs.empty());
            for (const DesignTool* v : g.verbs) ++seen[v - kDesignTools];
        }
    for (int i = 0; i < kDesignToolCount; ++i)
    {
        INFO("verb " << kDesignTools[i].id << " appears " << seen[i] << " times");
        CHECK(seen[i] == (kDesignTools[i].row < 0 ? 0 : 1));   // a command with no menu item is on no tab
    }

    auto find_group = [&](const char* name) -> const RibbonGroup* {
        for (const RibbonTab& t : tabs) for (const RibbonGroup& g : t.groups) if (g.name == name) return &g;
        return nullptr;
    };
    const RibbonGroup* add = find_group("Add material");
    REQUIRE(add != nullptr);
    CHECK(add->verbs.size() >= 4);                    // Extrude | Revolve | Sweep | Loft: one split button
    const RibbonGroup* dress = find_group("Dress-up");
    REQUIRE(dress != nullptr);
    CHECK(dress->verbs.size() >= 3);                  // Fillet | Chamfer | Draft
    // Sketch-mode verbs live on the Sketch tab only; model verbs never do.
    for (const RibbonGroup& g : tabs[2].groups) for (const DesignTool* v : g.verbs) CHECK(v->sketch_mode);
    for (int t : {0, 1, 3})
        for (const RibbonGroup& g : tabs[t].groups) for (const DesignTool* v : g.verbs) CHECK_FALSE(v->sketch_mode);
}

namespace {

// A 100 x 60 mm rectangle in a fresh Select-mode session on XY, its four sides added as one drawn
// gesture adds them, top side first, so the tool infers what a drawn one gets: a Coincident at each
// corner and a Horizontal or Vertical on each side.
void draw_rectangle(DesignSketchTool& tool)
{
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Select);
    const Vec2d               corners[] = { { -50., 30. }, { 50., 30. }, { 50., -30. }, { -50., -30. } };
    std::vector<SketchEntity> sides;
    for (int i = 0; i < 4; ++i) {
        SketchEntity e;
        e.type = SketchEntity::Type::Line;
        e.p0   = corners[i];
        e.p1   = corners[(i + 1) % 4];
        sides.push_back(e);
    }
    tool.add_entities_scripted(sides);
}

// The index of the constraint of type `type` on side `side`, or -1.
int constraint_on(const DesignSketchTool& tool, SketchConstraintType type, int side)
{
    const std::vector<SketchEntityConstraintDef>& cons = tool.constraints();
    for (size_t i = 0; i < cons.size(); ++i)
        if (cons[i].type == type && cons[i].ea == side)
            return int(i);
    return -1;
}

// The view's scale for the badge clicks below: half a millimetre per pixel.
constexpr double kUnitPerPx = 0.5;

} // namespace

TEST_CASE("A click on a constraint badge selects that constraint and keeps it", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    const size_t count = tool.constraints().size();
    const int    top   = constraint_on(tool, SketchConstraintType::Horizontal, 0);
    REQUIRE(top >= 0);
    const std::optional<Vec2d> badge = tool.constraint_badge(top, kUnitPerPx);
    REQUIRE(badge.has_value());

    CHECK(tool.click_constraint_badge(*badge, kUnitPerPx));
    CHECK(tool.selected_constraint() == top);
    CHECK(tool.constraints().size() == count);
}

TEST_CASE("A click off every constraint badge selects no constraint", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);

    CHECK_FALSE(tool.click_constraint_badge(Vec2d(0., 0.), kUnitPerPx));
    CHECK(tool.selected_constraint() == -1);
}

TEST_CASE("A badge click reports the constraint it selected", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    std::vector<int> reported;
    tool.on_constraint_selected = [&reported](int con) { reported.push_back(con); };
    const int top = constraint_on(tool, SketchConstraintType::Horizontal, 0);
    REQUIRE(top >= 0);
    const std::optional<Vec2d> badge = tool.constraint_badge(top, kUnitPerPx);
    REQUIRE(badge.has_value());

    tool.click_constraint_badge(*badge, kUnitPerPx);
    CHECK(reported == std::vector<int>{ top });
}

TEST_CASE("Deleting the selected constraint removes only that one and drops the selection", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    const size_t count = tool.constraints().size();
    const int    top   = constraint_on(tool, SketchConstraintType::Horizontal, 0);
    REQUIRE(top >= 0);
    tool.select_constraint(top);

    // What Delete does with a constraint selected (DesignPanel::delete_sketch_selection).
    CHECK(tool.remove_constraint(tool.selected_constraint()));
    CHECK(tool.constraints().size() == count - 1);
    CHECK(constraint_on(tool, SketchConstraintType::Horizontal, 0) == -1);
    CHECK(constraint_on(tool, SketchConstraintType::Horizontal, 2) >= 0);
    CHECK(tool.selected_constraint() == -1);
}

TEST_CASE("Picking geometry drops the selected constraint", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    tool.select_constraint(constraint_on(tool, SketchConstraintType::Horizontal, 0));
    REQUIRE(tool.selected_constraint() >= 0);

    tool.select_indices({ 1 });
    CHECK(tool.selected_constraint() == -1);
}

TEST_CASE("Selecting a constraint drops the picked geometry", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    tool.select_indices({ 1 });
    REQUIRE_FALSE(tool.selection().empty());

    tool.select_constraint(constraint_on(tool, SketchConstraintType::Horizontal, 0));
    CHECK(tool.selection().empty());
}

TEST_CASE("Clearing the sketch selection drops a selected constraint", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    tool.select_constraint(constraint_on(tool, SketchConstraintType::Horizontal, 0));
    // Esc asks this before deciding whether it has a selection to drop.
    REQUIRE(tool.sketch_has_selection());

    tool.clear_selection();
    CHECK(tool.selected_constraint() == -1);
}

TEST_CASE("The selected constraint stays selected when an earlier one is deleted", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    const int top = constraint_on(tool, SketchConstraintType::Horizontal, 0);
    REQUIRE(top > 0);
    tool.select_constraint(top);

    tool.remove_constraint(0);
    REQUIRE(tool.selected_constraint() == top - 1);
    CHECK(tool.constraints()[top - 1].type == SketchConstraintType::Horizontal);
    CHECK(tool.constraints()[top - 1].ea == 0);
}

TEST_CASE("Undoing the geometry a selected constraint binds drops the selection", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    // Undo takes away at least the side drawn last, the left one.
    tool.select_constraint(constraint_on(tool, SketchConstraintType::Vertical, 3));
    REQUIRE(tool.selected_constraint() >= 0);

    REQUIRE(tool.undo_last_entity());
    CHECK(tool.selected_constraint() == -1);
}

TEST_CASE("Switching tools drops the selected constraint", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    draw_rectangle(tool);
    tool.select_constraint(constraint_on(tool, SketchConstraintType::Horizontal, 0));
    REQUIRE(tool.selected_constraint() >= 0);

    tool.set_tool(DesignSketchTool::Mode::Move);
    CHECK(tool.selected_constraint() == -1);
}

namespace {

// The rectangle of draw_rectangle() opened in Constrain mode as a committed sketch, its constraints
// on show as the Design panel shows them.
void constrain_rectangle(DesignSketchTool& tool)
{
    DesignSketchTool drawn;
    draw_rectangle(drawn);
    tool.begin_constrain_entities(drawn.entities(), SketchPlane::XY());
    tool.set_constraint_glyphs(drawn.constraints());
}

} // namespace

TEST_CASE("Selecting a constraint in Constrain mode drops the entity picks", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    constrain_rectangle(tool);
    tool.constrain_pick(Vec2d(0., 30.), 1.);   // the top side's middle
    int e0 = -1, e1 = -1;
    REQUIRE(tool.selected_constrain_entities(e0, e1));

    tool.select_constraint(0);
    REQUIRE(tool.selected_constraint() == 0);
    CHECK_FALSE(tool.selected_constrain_entities(e0, e1));
}

TEST_CASE("A Constrain-mode pick drops the selected constraint", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    constrain_rectangle(tool);
    tool.select_constraint(0);
    REQUIRE(tool.selected_constraint() == 0);

    tool.constrain_pick(Vec2d(0., 30.), 1.);
    CHECK(tool.selected_constraint() == -1);
}

TEST_CASE("A Constrain-mode click on empty space drops the selected constraint", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    constrain_rectangle(tool);
    tool.select_constraint(0);
    REQUIRE(tool.selected_constraint() == 0);

    tool.constrain_pick(Vec2d(0., 0.), 1.);   // the rectangle's centre, 30 mm from every side
    CHECK(tool.selected_constraint() == -1);
}

TEST_CASE("A sketch value reads a point or a comma as the decimal separator in a comma locale", "[DesignSketchTool]")
{
    CommaNumericLocale comma;
    CNumericLocalesSetter outer;
    if (!comma.apply())
        SKIP("no locale with a comma decimal separator is installed");

    const auto [text, expected] = GENERATE(table<const char*, double>({
        {"10", 10.},
        {"10.5", 10.5},
        {"10,5", 10.5},
        {"-2.25", -2.25},
        {" 3.5 ", 3.5},
    }));
    double value = 0.;
    REQUIRE(SketchInlineEditor::parse_value(text, value));
    CHECK_THAT(value, WithinAbs(expected, 1e-12));
}

TEST_CASE("A sketch value refuses text that is not only a number", "[DesignSketchTool]")
{
    const char* text = GENERATE("", "abc", "12mm", "1.5.2");
    double value = 7.;
    CHECK_FALSE(SketchInlineEditor::parse_value(text, value));
    CHECK_THAT(value, WithinAbs(7., 1e-12));
}

namespace {
SketchEntity line_of(const Vec2d& a, const Vec2d& b)
{
    SketchEntity e;
    e.type = SketchEntity::Type::Line;
    e.p0   = a;
    e.p1   = b;
    return e;
}
} // namespace

// Behaviour decision: one undo takes one drawn line away, as the wx sketcher's did and the MCP tests pin.
TEST_CASE("A polyline chain's lines are one undo step each", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Polyline);
    tool.undo_last_entity();             // nothing to undo yet: takes the baseline, as the first mouse event does
    tool.set_profile_points({ { 0., 0. }, { 40., 0. }, { 40., 30. } });
    REQUIRE(tool.end_chain());

    REQUIRE(tool.undo_last_entity());
    CHECK(tool.has_entities());          // the first line is still there
    REQUIRE(tool.undo_last_entity());
    CHECK_FALSE(tool.has_entities());
}

// Behaviour decision: a value typed into the field a drawn shape opened changes that shape, in the step that drew it.
TEST_CASE("A value typed after a drawn line joins the line's undo step", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Select);
    tool.add_entities_scripted({ line_of({ 0., 0. }, { 10., 0. }) });   // an earlier line: its own step
    tool.add_entities_scripted({ line_of({ 0., 5. }, { 10., 5. }) });   // the line just drawn, which opens its value field
    tool.note_drawn_field();
    tool.set_inline_busy(true);
    tool.add_entities_scripted({ line_of({ 0., 8. }, { 10., 8. }) });   // the edit the typed value makes
    tool.set_inline_busy(false);

    REQUIRE(tool.undo_last_entity());    // drawn line and its typed value together
    CHECK(tool.has_entities());
    REQUIRE(tool.undo_last_entity());    // the earlier line
    CHECK_FALSE(tool.has_entities());
}

// Behaviour decision: a line drawn near an axis is held on the axis, even when another line of the sketch lies within the
// parallel guide's window of it (a slanted line drawn earlier, anywhere in the sketch, must not take the new line off horizontal).
TEST_CASE("A line drawn near horizontal stays horizontal beside a slanted line", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Select);
    tool.add_entities_scripted({ line_of({ 100., 100. }, { 140., 106. }) });   // 8.5 degrees
    // 4.8 degrees: inside the axis snap's 5 and the guide's 4 degrees around the slanted line
    const Vec2d snapped = tool.snapped_direction({ 0., 0. }, { 43.3, 3.64 });
    CHECK(snapped.y() == Catch::Approx(0.).margin(1e-9));
    // away from the axes the guide still takes the direction: 10 degrees is within 4 of the slanted line's 8.53, outside the axis snap
    const Vec2d along = tool.snapped_direction({ 0., 0. }, { 40., 7.05 });
    CHECK(std::atan2(along.y(), along.x()) == Catch::Approx(std::atan2(6., 40.)).margin(1e-9));
    // and 16.2 degrees is in neither window
    const Vec2d beside = tool.snapped_direction({ 0., 0. }, { 40., 11.6 });   // 16.2 degrees: not within 4 of 8.5, nothing to snap to
    CHECK(beside.y() == Catch::Approx(11.6).margin(1e-9));
}

TEST_CASE("Undoing a split restores the whole line", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Select);
    tool.add_entities_scripted({ line_of({ 0., 0. }, { 10., 0. }) });
    int picked = -1, second = -1;
    REQUIRE(tool.split_scripted({ 5., 0. }, 1.0, picked, second));
    REQUIRE(tool.entities().size() == 2);

    REQUIRE(tool.undo_last_entity());
    REQUIRE(tool.entities().size() == 1);
    CHECK(tool.entities()[0].p0.x() == Catch::Approx(0.).margin(1e-9));
    CHECK(tool.entities()[0].p1.x() == Catch::Approx(10.).margin(1e-9));
}

TEST_CASE("Undoing a fillet restores both legs", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Select);
    // crossing, no shared endpoint: no corner constraint, so only the step itself says the legs were cut
    tool.add_entities_scripted({ line_of({ -2., 0. }, { 10., 0. }), line_of({ 0., -2. }, { 0., 10. }) });
    REQUIRE(tool.fillet_scripted(0, 1, 2., false));
    REQUIRE(tool.entities().size() == 3);

    REQUIRE(tool.undo_last_entity());
    REQUIRE(tool.entities().size() == 2);
    CHECK(tool.entities()[0].p0.x() == Catch::Approx(-2.).margin(1e-9));
    CHECK(tool.entities()[1].p0.y() == Catch::Approx(-2.).margin(1e-9));
}

TEST_CASE("A value typed into a field no drawn shape opened is its own undo step", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Select);
    tool.add_entities_scripted({ line_of({ 0., 0. }, { 10., 0. }) });
    tool.add_entities_scripted({ line_of({ 0., 5. }, { 10., 5. }) });   // the shape drawn last
    tool.set_inline_busy(true);                                        // a quote of the first line, clicked
    tool.add_entities_scripted({ line_of({ 0., 8. }, { 10., 8. }) });   // the edit the typed value makes
    tool.set_inline_busy(false);

    REQUIRE(tool.undo_last_entity());
    CHECK(tool.entities().size() == 2);   // the drawn line stays
}

TEST_CASE("Deleting a constraint keeps each quote on its own constraint", "[DesignSketchTool]")
{
    DesignSketchTool tool;
    tool.begin(SketchPlane::XY(), DesignSketchTool::Mode::Select);
    tool.add_entities_scripted({ line_of({ 0., 0. }, { 10., 0. }), line_of({ 0., 20. }, { 10., 27. }) }, false);
    const auto con = [](SketchConstraintType t, int e, double v) {
        SketchEntityConstraintDef c;
        c.type = t; c.ea = c.eb = e; c.ra = SketchPointRole::P0; c.rb = SketchPointRole::P1; c.value = v;
        return c;
    };
    REQUIRE(tool.try_add_constraints({ con(SketchConstraintType::Horizontal, 0, 0.) }));
    REQUIRE(tool.try_add_constraints({ con(SketchConstraintType::Distance, 0, 10.) }));
    REQUIRE(tool.try_add_constraints({ con(SketchConstraintType::Distance, 1, std::hypot(10., 7.)) }));
    tool.set_dim_labels({ { 1, { "first", 10. } }, { 2, { "second", std::hypot(10., 7.) } } });
    tool.set_show_dim_names(true);
    REQUIRE(tool.quoted_constraints() == std::vector<int>{ 1, 2 });

    REQUIRE(tool.remove_constraint(0));
    CHECK(tool.quoted_constraints() == std::vector<int>{ 0, 1 });
}

TEST_CASE("A commit that is not a Tab forgets the Tab before it", "[DesignSketchTool]")
{
    ValueFieldFrames f;
    f.open(10.);
    f.frames(3);
    ImGuiIO& io = ImGui::GetIO();
    io.KeysDown[io.KeyMap[ImGuiKey_Tab]] = true;
    f.frames(1);
    io.KeysDown[io.KeyMap[ImGuiKey_Tab]] = false;
    REQUIRE(f.committed.has_value());
    REQUIRE(f.field.last_commit_dir() == 1);

    f.open(20.);
    f.frames(3);
    f.field.commit();   // a click elsewhere
    CHECK(f.field.last_commit_dir() == 0);
}

TEST_CASE("Picking the selected row of an editable list replaces the typed text", "[DesignSketchTool]")
{
    ChoiceField c;
    c.Append("width");
    c.SetEditable(true);
    c.SetSelection(0);
    c.SetValue("typed");
    c.user_select(0);
    CHECK(c.GetValue() == "width");
}

TEST_CASE("A card names its first required reference that is still missing", "[DesignSketchTool]")
{
    CardModel  card("design_revolve", "Revolve");
    SlotField* profile = card.slot("Profile", "Click a sketch");
    SlotField* axis    = card.slot("Axis", "Click a line");
    bool       has_profile = false, has_axis = false;
    CHECK(card.missing().empty());
    CHECK_FALSE(profile->required());

    card.require(profile, [&] { return has_profile; }, "Select the profile");
    card.require(axis, [&] { return has_axis; }, "Select the axis");
    CHECK(profile->required());
    CHECK(card.missing() == "Select the profile");
    has_profile = true;
    CHECK(card.missing() == "Select the axis");
    has_axis = true;
    CHECK(card.missing().empty());
}

TEST_CASE("The navigator corner preference moves only the Design tab's cube", "[DesignSketchTool]")
{
    CHECK(GLCanvas3D::navigator_corner_right(true, "bottom_right"));
    CHECK_FALSE(GLCanvas3D::navigator_corner_right(true, "bottom_left"));
    // Prepare and Preview: the layer slider's buttons are in the bottom-right corner.
    CHECK_FALSE(GLCanvas3D::navigator_corner_right(false, "bottom_right"));
}
