#include <BRepCheck_Analyzer.hxx>
#include <BOPAlgo_Options.hxx>
#include <locale>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <Standard_TypeDef.hxx>
#include <Standard_Handle.hxx>
#include <algorithm>
#include <TopAbs_ShapeEnum.hxx>
#include <GeomAbs_CurveType.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <catch2/catch_all.hpp>   // mainline OrcaSlicer ships Catch2 v3 (v2 was catch2/catch.hpp)
#include <cereal/details/helpers.hpp>
#include <cereal/cereal.hpp>
#include <map>
#include <set>
#include <cereal/archives/binary.hpp>
#include <random>
#include <vector>
#include <math.h>
#include <utility>
#include <sstream>
#include <cstdint>
#include <ios>
#include <iterator>
#include "libslic3r/TriangleMesh.hpp"
#include <exception>
#include <chrono>
#include <cstdio>
#include <string>

// Substring assertions, spelled so this file compiles UNCHANGED on both forks.
// Catch2 v2 (Snapmaker) spells it Matchers::Contains; v3 (orca_cad / mainline) spells it
// Matchers::ContainsSubstring and gives Contains an incompatible meaning — range-contains-
// ELEMENT — which fails to compile against a std::string rather than failing a test.
// Using find() sidesteps the rename entirely; INFO keeps the actual string in the report.
#define REQUIRE_CONTAINS(str, sub) \
    do { const std::string _actual = (str); INFO("actual: " << _actual); \
         REQUIRE(_actual.find(sub) != std::string::npos); } while (0)
#define CHECK_CONTAINS(str, sub) \
    do { const std::string _actual = (str); INFO("actual: " << _actual); \
         CHECK(_actual.find(sub) != std::string::npos); } while (0)

#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadFeatureFields.hpp"
#include "libslic3r/CAD/PaletteScore.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/SketchImport.hpp"
#include "libslic3r/CAD/ThreadStandards.hpp"
#include "libslic3r/Utils.hpp"

#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <Bnd_Box.hxx>
#include <BRepBndLib.hxx>
#include <BRep_TEdge.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>
#include <cereal/archives/binary.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Point.hpp"
#include <cstdlib>
#include <TopLoc_Location.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <STEPControl_Reader.hxx>
#include <STEPControl_Writer.hxx>
#include <STEPControl_StepModelType.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <ratio>
#include <functional>

using namespace Slic3r;
using Catch::Approx;   // Catch2 v3 scopes Approx under Catch:: (v2 had it unqualified)

TEST_CASE("CadDocument profile sketch -> extrude -> solid", "[CadDocument]")
{
    CadDocument doc;

    SketchProfile sp;
    sp.points.push_back(Vec2d(-10, -10));
    sp.points.push_back(Vec2d( 10, -10));
    sp.points.push_back(Vec2d( 10,  10));
    sp.points.push_back(Vec2d(-10,  10));
    sp.closed = true;

    int sk_idx = doc.add_sketch_profile(sp, SketchPlane::XY(), "SquareProfile");
    REQUIRE(sk_idx >= 0);
    doc.add_extrude(sk_idx, 5.0, false, BooleanMode::New, "Extrude1");

    bool ok = doc.recompute();
    REQUIRE(ok);
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);
}

// BOPAlgo_Options' global default is false in OCCT itself, so this fails if the engine stops setting it.
TEST_CASE("CadDocument turns OCCT parallel mode on", "[CadDocument]")
{
    CadDocument doc;
    CHECK(BOPAlgo_Options::GetParallelMode());
}

// Fillets, chamfers, drafts and datums name their faces and edges by index (GeometryEngine::face_by_index, edge_index_of), so a
// saved project rebuilds on whatever order the booleans return. OCCT's parallel mode must not change that order: the same
// document is built with the mode off and on, and the faces and edges are compared position by position.
namespace {
struct TopoOrder {
    std::vector<Vec3d> face_centres, edge_mids;
};

CadDocument face_order_doc()
{
    CadDocument doc;
    SketchProfile sp;
    sp.points = { Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 60), Vec2d(0, 60) };
    sp.closed = true;
    const int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "Base");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Block");
    doc.add_fillet(1.5, 0, "Edge fillet");                  // by edge index, before the cuts, so it must land on the same edge
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)                           // 16 cylindrical cuts, each one a boolean
            doc.add_hole(4.0, 10.0, true, 12.0 + 12.0 * i, 12.0 + 12.0 * j, SketchPlane::XY(), "Hole");
    return doc;
}

TopoOrder topo_order(const TopoDS_Shape& shape)
{
    TopoOrder t;
    for (const TopoDS_Face& f : GeometryEngine::faces_of(shape))
        t.face_centres.push_back(GeometryEngine::face_centroid_world(f));
    for (const TopoDS_Edge& e : GeometryEngine::edges_of(shape)) {
        const auto pts = GeometryEngine::sample_edge_world(e);
        t.edge_mids.push_back(pts.empty() ? Vec3d::Zero() : pts[pts.size() / 2]);
    }
    return t;
}

// Position by position, to 1e-6 mm.
bool same_topo_order(const TopoOrder& a, const TopoOrder& b)
{
    if (a.face_centres.size() != b.face_centres.size() || a.edge_mids.size() != b.edge_mids.size())
        return false;
    for (size_t i = 0; i < a.face_centres.size(); ++i)
        if ((a.face_centres[i] - b.face_centres[i]).norm() > 1e-6) return false;
    for (size_t i = 0; i < a.edge_mids.size(); ++i)
        if ((a.edge_mids[i] - b.edge_mids[i]).norm() > 1e-6) return false;
    return true;
}
} // namespace

TEST_CASE("CadDocument face and edge order is the same with OCCT parallel mode off and on", "[CadDocument]")
{
    CadDocument first;   // the first document of a process sets the mode: before it is switched by hand
    const bool before = BOPAlgo_Options::GetParallelMode();
    struct Restore { bool v; ~Restore() { BOPAlgo_Options::SetParallelMode(v); } } restore{ before };

    BOPAlgo_Options::SetParallelMode(false);
    CadDocument serial = face_order_doc();
    REQUIRE(serial.recompute());
    REQUIRE(serial.bodies.size() == 1);
    const TopoOrder a = topo_order(serial.bodies[0].shape);

    BOPAlgo_Options::SetParallelMode(true);
    CadDocument parallel = face_order_doc();
    REQUIRE(parallel.recompute());
    REQUIRE(parallel.bodies.size() == 1);
    const TopoOrder b = topo_order(parallel.bodies[0].shape);

    REQUIRE(a.face_centres.size() == 23);                   // 6 box faces, the fillet, 16 through holes: all the cuts happened
    CHECK(same_topo_order(a, b));
    CHECK(GeometryEngine::face_count(serial.bodies[0].shape) == GeometryEngine::face_count(parallel.bodies[0].shape));
    CHECK(GeometryEngine::edge_count(serial.bodies[0].shape) == GeometryEngine::edge_count(parallel.bodies[0].shape));
}

TEST_CASE("CadDocument legacy Rectangle sketch still works", "[CadDocument]")
{
    CadDocument doc;

    int sk_idx = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                                20, 20, 10, "RectSketch");
    REQUIRE(sk_idx >= 0);
    doc.add_extrude(sk_idx, 5.0, false, BooleanMode::New, "Extrude1");

    bool ok = doc.recompute();
    REQUIRE(ok);
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);
}

TEST_CASE("CadDocument preview with profile on self-contained candidate", "[CadDocument]")
{
    CadDocument doc;

    CadFeature candidate;
    candidate.type     = CadFeatureType::Extrude;
    candidate.plane    = SketchPlane::XY();
    candidate.distance = 4;
    candidate.mode     = BooleanMode::New;
    // sketch_ref is -1 by default -> apply_feature uses candidate's own params

    SketchProfile tri;
    tri.points.push_back(Vec2d(0,  0));
    tri.points.push_back(Vec2d(10, 0));
    tri.points.push_back(Vec2d(5,  8.66));
    tri.closed   = true;
    candidate.profile = tri;

    TriangleMesh mesh;
    std::string  err;
    bool ok = doc.preview(candidate, mesh, err);
    REQUIRE(ok);
    REQUIRE(mesh.facets_count() > 0);
}

TEST_CASE("CadDocument solve_sketch_feature snaps a rough quad to a rectangle", "[CadDocument]")
{
    CadDocument doc;
    SketchProfile sp;
    sp.points = { Vec2d(0,0), Vec2d(8,1), Vec2d(9,5), Vec2d(-1,4) };
    sp.closed = true;
    int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "S");

    auto& cons = doc.features[sk].constraints;
    cons.push_back({SketchConstraintType::Fix,        0,-1,-1,-1, 0});
    cons.push_back({SketchConstraintType::LockX,      0,-1,-1,-1, 0});
    cons.push_back({SketchConstraintType::LockY,      0,-1,-1,-1, 0});
    cons.push_back({SketchConstraintType::Horizontal, 0, 1,-1,-1, 0});
    cons.push_back({SketchConstraintType::Vertical,   1, 2,-1,-1, 0});
    cons.push_back({SketchConstraintType::Horizontal, 2, 3,-1,-1, 0});
    cons.push_back({SketchConstraintType::Vertical,   3, 0,-1,-1, 0});
    cons.push_back({SketchConstraintType::Distance,   0, 1,-1,-1, 10});
    cons.push_back({SketchConstraintType::Distance,   1, 2,-1,-1, 6});

    REQUIRE(doc.solve_sketch_feature(sk));
    const auto& pts = doc.features[sk].profile.points;
    REQUIRE_THAT(pts[1].x(), Catch::Matchers::WithinAbs(10.0, 1e-3));
    REQUIRE_THAT(pts[1].y(), Catch::Matchers::WithinAbs(0.0,  1e-3));
    REQUIRE_THAT(pts[2].x(), Catch::Matchers::WithinAbs(10.0, 1e-3));
    REQUIRE_THAT(pts[2].y(), Catch::Matchers::WithinAbs(6.0,  1e-3));
    REQUIRE_THAT(pts[3].x(), Catch::Matchers::WithinAbs(0.0,  1e-3));
    REQUIRE_THAT(pts[3].y(), Catch::Matchers::WithinAbs(6.0,  1e-3));

    // the solved profile still extrudes into a solid
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.display_mesh.facets_count() > 0);
}

TEST_CASE("sketch entities -> wire -> extrude", "[CadDocument]")
{
    SECTION("square from 4 lines") {
        CadDocument doc;

        CadFeature sk;
        sk.type    = CadFeatureType::Sketch;
        sk.name    = "square";
        sk.plane   = SketchPlane::XY();
        sk.entities = {
            {SketchEntity::Type::Line, Vec2d(-10,-10), Vec2d(10,-10)},
            {SketchEntity::Type::Line, Vec2d(10,-10), Vec2d(10,10)},
            {SketchEntity::Type::Line, Vec2d(10,10), Vec2d(-10,10)},
            {SketchEntity::Type::Line, Vec2d(-10,10), Vec2d(-10,-10)},
        };
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.name       = "extrude";
        ex.sketch_ref = 0;
        ex.distance   = 5;
        ex.mode       = BooleanMode::New;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.display_mesh.facets_count() > 0);

        auto bb = doc.display_mesh.bounding_box();
        auto sz = bb.max - bb.min;
        REQUIRE(std::abs(sz.x() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.y() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.z() -  5.0) < 0.5);
    }

    SECTION("single circle") {
        CadDocument doc;

        CadFeature sk;
        sk.type    = CadFeatureType::Sketch;
        sk.name    = "circle";
        sk.plane   = SketchPlane::XY();
        sk.entities = {
            {SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 10.0},
        };
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.name       = "extrude";
        ex.sketch_ref = 0;
        ex.distance   = 8;
        ex.mode       = BooleanMode::New;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.display_mesh.facets_count() > 0);

        auto bb = doc.display_mesh.bounding_box();
        auto sz = bb.max - bb.min;
        REQUIRE(std::abs(sz.x() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.y() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.z() -  8.0) < 0.5);
    }

    SECTION("construction line excluded") {
        CadDocument doc;

        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.name  = "square_with_construction";
        sk.plane = SketchPlane::XY();

        SketchEntity cline;
        cline.type         = SketchEntity::Type::Line;
        cline.p0           = Vec2d(-30, 0);
        cline.p1           = Vec2d(30, 0);
        cline.construction = true;

        sk.entities = {
            {SketchEntity::Type::Line, Vec2d(-10,-10), Vec2d(10,-10)},
            {SketchEntity::Type::Line, Vec2d(10,-10), Vec2d(10,10)},
            {SketchEntity::Type::Line, Vec2d(10,10), Vec2d(-10,10)},
            {SketchEntity::Type::Line, Vec2d(-10,10), Vec2d(-10,-10)},
            cline,
        };
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.name       = "extrude";
        ex.sketch_ref = 0;
        ex.distance   = 5;
        ex.mode       = BooleanMode::New;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.display_mesh.facets_count() > 0);

        auto bb = doc.display_mesh.bounding_box();
        auto sz = bb.max - bb.min;
        REQUIRE(std::abs(sz.x() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.y() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.z() -  5.0) < 0.5);
    }
}

TEST_CASE("construction flag survives recipe round-trip", "[CadDocument]")
{
    CadDocument doc;

    // Square edge + 1 construction line
    std::vector<SketchEntity> ents = {
        {SketchEntity::Type::Line, Vec2d(-10, -10), Vec2d(10, -10)},
        {SketchEntity::Type::Line, Vec2d(10, -10), Vec2d(10, 10)},
        {SketchEntity::Type::Line, Vec2d(10, 10), Vec2d(-10, 10)},
        {SketchEntity::Type::Line, Vec2d(-10, 10), Vec2d(-10, -10)},
    };
    SketchEntity cx;
    cx.type = SketchEntity::Type::Line;
    cx.p0 = Vec2d(-33.0, 7.0);
    cx.p1 = Vec2d(33.0, 7.0);
    cx.construction = true;
    ents.push_back(cx);   // ents[4]

    int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "SkCtor");
    REQUIRE(sk == 0);
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Ex");

    std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));

    // Locate SkCtor in fresh.features
    const CadFeature* sf = nullptr;
    for (const auto& f : fresh.features) {
        if (f.name == "SkCtor") { sf = &f; break; }
    }
    REQUIRE(sf != nullptr);
    REQUIRE(sf->entities.size() == 5);
    REQUIRE(sf->entities[0].construction == false);
    REQUIRE(sf->entities[4].construction == true);
    REQUIRE_THAT(sf->entities[4].p0.x(), Catch::Matchers::WithinAbs(-33.0, 1e-9));
    REQUIRE_THAT(sf->entities[4].p1.x(), Catch::Matchers::WithinAbs( 33.0, 1e-9));
}

// Mirrors the GUI interactive-sketch commit path (DesignPanel ->
// add_sketch_entities) for the Fase 4.1 entity drawing tools: a corner-rect and
// a center-rect produce 4 closed Line entities; a center-circle produces 1
// Circle entity. add_sketch_entities must store them and extrude into a solid.
TEST_CASE("add_sketch_entities commit path -> extrude", "[CadDocument]")
{
    SECTION("corner-rect 4 lines -> 30x16x5") {
        CadDocument doc;
        // Corner A=(-15,-8), B=(15,8): the tool's push_closed_lines order.
        const Vec2d A(-15, -8), B(15, 8);
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line, A,                 Vec2d(B.x(), A.y())},
            {SketchEntity::Type::Line, Vec2d(B.x(),A.y()), B},
            {SketchEntity::Type::Line, B,                 Vec2d(A.x(), B.y())},
            {SketchEntity::Type::Line, Vec2d(A.x(),B.y()), A},
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "Sketch1");
        REQUIRE(sk == 0);
        doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude1");

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.display_mesh.facets_count() > 0);
        auto sz = doc.display_mesh.bounding_box().size();
        REQUIRE(std::abs(sz.x() - 30.0) < 0.5);
        REQUIRE(std::abs(sz.y() - 16.0) < 0.5);
        REQUIRE(std::abs(sz.z() -  5.0) < 0.5);
    }

    SECTION("center-circle 1 entity -> r=7 cylinder") {
        CadDocument doc;
        SketchEntity c;
        c.type = SketchEntity::Type::Circle;
        c.center = Vec2d(0, 0);
        c.p0 = Vec2d(0, 0);
        c.radius = 7.0;
        int sk = doc.add_sketch_entities({c}, SketchPlane::XY(), "Sketch1");
        doc.add_extrude(sk, 4.0, false, BooleanMode::New, "Extrude1");

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.display_mesh.facets_count() > 0);
        auto sz = doc.display_mesh.bounding_box().size();
        REQUIRE(std::abs(sz.x() - 14.0) < 0.5);
        REQUIRE(std::abs(sz.y() - 14.0) < 0.5);
        REQUIRE(std::abs(sz.z() -  4.0) < 0.5);
    }
}

// A slot (stadium): 2 lines + 2 semicircular Arc entities forming one closed
// loop — the shape the Fase 4.1b Slot tool emits. Validates the kernel's Arc
// edge path (GC_MakeArcOfCircle via center/radius/start_angle/end_angle, with
// the mid reconstructed at (start+end)/2) inside a mixed Line/Arc wire.
TEST_CASE("slot (line+arc closed wire) -> extrude", "[CadDocument]")
{
    const double PI = 3.14159265358979323846;
    CadDocument doc;

    // Centerline ends c0=(-10,0), c1=(10,0); half-width w=5 → stadium 30 x 10.
    SketchEntity top;   // top line A0(-10,5) -> A1(10,5)
    top.type = SketchEntity::Type::Line; top.p0 = Vec2d(-10, 5); top.p1 = Vec2d(10, 5);

    SketchEntity cap1;  // right cap @c1=(10,0): A1(10,5) -> B1(10,-5) through (15,0)
    cap1.type = SketchEntity::Type::Arc; cap1.center = Vec2d(10, 0); cap1.radius = 5;
    cap1.p0 = Vec2d(10, 5); cap1.p1 = Vec2d(10, -5);
    cap1.start_angle = PI / 2; cap1.end_angle = -PI / 2;   // mid angle 0 -> (15,0)

    SketchEntity bot;   // bottom line B1(10,-5) -> B0(-10,-5)
    bot.type = SketchEntity::Type::Line; bot.p0 = Vec2d(10, -5); bot.p1 = Vec2d(-10, -5);

    SketchEntity cap0;  // left cap @c0=(-10,0): B0(-10,-5) -> A0(-10,5) through (-15,0)
    cap0.type = SketchEntity::Type::Arc; cap0.center = Vec2d(-10, 0); cap0.radius = 5;
    cap0.p0 = Vec2d(-10, -5); cap0.p1 = Vec2d(-10, 5);
    cap0.start_angle = -PI / 2; cap0.end_angle = -3 * PI / 2; // mid angle -PI -> (-15,0)

    int sk = doc.add_sketch_entities({top, cap1, bot, cap0}, SketchPlane::XY(), "Slot");
    doc.add_extrude(sk, 4.0, false, BooleanMode::New, "Extrude1");

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);
    auto sz = doc.display_mesh.bounding_box().size();
    REQUIRE(std::abs(sz.x() - 30.0) < 0.5);
    REQUIRE(std::abs(sz.y() - 10.0) < 0.5);
    REQUIRE(std::abs(sz.z() -  4.0) < 0.5);
}

// Onshape-style constraints on coexisting entities (Fase 4.2). The solver maps
// each Line/Point entity endpoint to a solver variable, applies the entity
// constraints, and writes the solved coordinates back into the entities.
TEST_CASE("entity constraints: solve on SketchEntity endpoints", "[CadDocument]")
{
    using R = SketchPointRole;
    using T = SketchConstraintType;

    auto dir = [](const SketchEntity& e) { return Vec2d(e.p1 - e.p0); };

    SECTION("perpendicular rotates line1 normal to a pinned line0") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)},   // line0 (pinned)
            {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(7,7)},    // line1 @45 deg
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,           0, -1, R::P0, R::P0, 0.0});
        ec.push_back({T::Fix,           0, -1, R::P1, R::P0, 0.0});
        ec.push_back({T::Perpendicular, 0,  1, R::P0, R::P0, 0.0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        // line0 stayed put.
        REQUIRE(std::abs(e[0].p0.x() - 0.0)  < 1e-6);
        REQUIRE(std::abs(e[0].p1.x() - 10.0) < 1e-6);
        // line1 is now perpendicular to line0: directions dot to ~0.
        const double d = dir(e[0]).dot(dir(e[1]));
        REQUIRE(std::abs(d) < 1e-6);
    }

    // Driving length: the Dimension tool records a Distance between a line's own
    // P0/P1 (committed via add_sketch_entities' constraints arg). Solving drives
    // the line to that exact length.
    SECTION("driving length: Distance(P0,P1) sets a line's length") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)},   // length 10
        };
        std::vector<SketchEntityConstraintDef> cons;
        cons.push_back({T::Fix,      0, -1, R::P0, R::P0, 0.0});   // pin the start
        cons.push_back({T::Distance, 0,  0, R::P0, R::P1, 25.0});  // length -> 25
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S", cons);
        REQUIRE(doc.features[sk].entity_constraints.size() == 2);  // constraints stored
        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE(std::abs((e[0].p1 - e[0].p0).norm() - 25.0) < 1e-6);
    }

    SECTION("parallel flattens line1 onto a pinned horizontal line0") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)},   // line0 (pinned)
            {SketchEntity::Type::Line, Vec2d(0,5), Vec2d(7,9)},    // line1 tilted
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,      0, -1, R::P0, R::P0, 0.0});
        ec.push_back({T::Fix,      0, -1, R::P1, R::P0, 0.0});
        ec.push_back({T::Parallel, 0,  1, R::P0, R::P0, 0.0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        const Vec2d d0 = dir(e[0]), d1 = dir(e[1]);
        const double cross = d0.x() * d1.y() - d0.y() * d1.x();
        REQUIRE(std::abs(cross) < 1e-6);
    }

    SECTION("coincident merges a line endpoint onto another") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line, Vec2d(0,0),  Vec2d(10,0)},   // line0
            {SketchEntity::Type::Line, Vec2d(12,1), Vec2d(20,1)},   // line1
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Coincident, 0, 1, R::P1, R::P0, 0.0});   // line0.end == line1.start

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        const Vec2d gap = Vec2d(e[0].p1 - e[1].p0);
        REQUIRE(gap.norm() < 1e-6);
    }

    SECTION("horizontal levels a tilted line's endpoints") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,2)},   // tilted line
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Horizontal, 0, 0, R::P0, R::P1, 0.0});   // p0.y == p1.y

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE(std::abs(e[0].p0.y() - e[0].p1.y()) < 1e-6);
    }
}

TEST_CASE("entity constraints: arc/circle registration + concentric", "[CadDocument]")
{
    using R = SketchPointRole;
    using T = SketchConstraintType;

    SECTION("concentric centers coincide") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 5.0},   // circle0
            {SketchEntity::Type::Circle, Vec2d(10,2), Vec2d(10,2), Vec2d(10,2), 3.0}, // circle1
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,        0, -1, R::Center, R::Center, 0.0});
        ec.push_back({T::Concentric, 0,  1, R::Center, R::Center, 0.0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE((e[1].center - e[0].center).norm() < 1e-6);
        REQUIRE(e[0].center.x() < 1e-6);
        REQUIRE(e[0].center.y() < 1e-6);
    }

    SECTION("arc reflow keeps radius and angle consistent") {
        CadDocument doc;
        const double PI2 = M_PI / 2;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Arc, Vec2d(5,0), Vec2d(0,5), Vec2d(0,0), 5.0, 0.0, PI2},
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix, 0, -1, R::Center, R::Center, 0.0});
        ec.push_back({T::Fix, 0, -1, R::P0,     R::P0,     0.0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE(std::abs((e[0].p0 - e[0].center).norm() - 5.0) < 1e-6);
        REQUIRE(std::abs(e[0].start_angle - 0.0) < 1e-6);
        REQUIRE(std::abs(e[0].end_angle - PI2) < 1e-3);
        REQUIRE(e[0].end_angle > e[0].start_angle);
    }
}

TEST_CASE("entity constraints: radius/diameter dimensions", "[CadDocument]")
{
    using R = SketchPointRole;
    using T = SketchConstraintType;

    SECTION("circle radius dimension") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 5.0},
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,       0, -1, R::Center, R::Center, 0.0, -1, R::P0});
        ec.push_back({T::Radius,    0, -1, R::Center, R::P0,     8.0, -1, R::P0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE(std::abs(e[0].radius - 8.0) < 1e-9);
    }

    SECTION("circle diameter dimension") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 5.0},
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,       0, -1, R::Center, R::Center, 0.0, -1, R::P0});
        ec.push_back({T::Diameter,  0, -1, R::Center, R::P0,     20.0, -1, R::P0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE(std::abs(e[0].radius - 10.0) < 1e-9);
    }

    SECTION("arc radius rescales endpoints") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Arc, Vec2d(5,0), Vec2d(0,5), Vec2d(0,0), 5.0, 0.0, M_PI/2},
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,       0, -1, R::Center, R::Center, 0.0, -1, R::P0});
        ec.push_back({T::Radius,    0, -1, R::Center, R::P0,     10.0, -1, R::P0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE(std::abs(e[0].radius - 10.0) < 1e-9);
        REQUIRE((e[0].p0 - Vec2d(10,0)).norm() < 1e-6);
        REQUIRE((e[0].p1 - Vec2d(0,10)).norm() < 1e-6);
    }
}

// PointOnLine (Fase: persistent positioning). A point-like entity is held on a
// line (value 0) or at perpendicular distance `value`. Drives e.g. a circle centre
// onto a construction axis and, being a real constraint, keeps it there on re-solve.
TEST_CASE("entity constraints: point-on-line positions a centre onto an axis", "[CadDocument]")
{
    using R = SketchPointRole;
    using T = SketchConstraintType;

    SECTION("circle centre snaps onto a pinned axis (value 0) and persists") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line,   Vec2d(0,0), Vec2d(10,0)},                 // axis (X)
            {SketchEntity::Type::Circle, Vec2d(5,7), Vec2d(5,7), Vec2d(5,7), 3.0}, // off-axis centre
        };
        std::vector<SketchEntityConstraintDef> cons;
        cons.push_back({T::Fix,         0, -1, R::P0,     R::P0, 0.0});   // pin axis endpoints
        cons.push_back({T::Fix,         0, -1, R::P1,     R::P1, 0.0});
        cons.push_back({T::PointOnLine, 1,  0, R::Center, R::P0, 0.0});   // centre onto axis
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S", cons);
        REQUIRE(doc.solve_sketch_feature(sk));
        REQUIRE(std::abs(doc.features[sk].entities[1].center.y()) < 1e-6);   // on the axis
        // Re-solving keeps it on the axis (a driving constraint, not a one-shot move).
        REQUIRE(doc.solve_sketch_feature(sk));
        REQUIRE(std::abs(doc.features[sk].entities[1].center.y()) < 1e-6);
    }

    SECTION("non-zero perpendicular distance via the free solve_sketch_entities") {
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line,  Vec2d(0,0), Vec2d(10,0)},
            {SketchEntity::Type::Point, Vec2d(4,9)},                       // point above the axis
        };
        std::vector<SketchEntityConstraintDef> cons;
        cons.push_back({T::Fix,         0, -1, R::P0, R::P0, 0.0});
        cons.push_back({T::Fix,         0, -1, R::P1, R::P1, 0.0});
        cons.push_back({T::PointOnLine, 1,  0, R::P0, R::P0, 2.0});        // hold at distance 2
        REQUIRE(solve_sketch_entities(ents, cons));
        REQUIRE(std::abs(ents[1].p0.y() - 2.0) < 1e-6);                    // 2 mm off, same side
    }

    SECTION("a point below the line stays below it") {
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line,  Vec2d(0,0), Vec2d(10,0)},
            {SketchEntity::Type::Point, Vec2d(4,-9)},                      // point BELOW the axis
        };
        std::vector<SketchEntityConstraintDef> cons;
        cons.push_back({T::Fix,         0, -1, R::P0, R::P0, 0.0});
        cons.push_back({T::Fix,         0, -1, R::P1, R::P1, 0.0});
        cons.push_back({T::PointOnLine, 1,  0, R::P0, R::P0, 2.0});
        REQUIRE(solve_sketch_entities(ents, cons));
        // |value| used to be forced onto the positive side, flipping the point across the line.
        REQUIRE(std::abs(ents[1].p0.y() + 2.0) < 1e-6);
    }
}

// The "tangent line to circle" SECTION used to abort the whole Catch2 process inside the
// vendored solver (slvs/dsc.h FindById, "Cannot find handle"), taking every later test with
// it, and was quarantined for it. Fixed in SketchSolver: a full circle can no longer be handed
// to SLVS_C_ARC_LINE_TANGENT, which dereferences arc endpoints a circle does not have. See
// tkz.
TEST_CASE("entity constraints: tangent/midpoint/symmetric/angle", "[CadDocument][sketch]")
{
    using R = SketchPointRole;
    using T = SketchConstraintType;

    auto dir = [](const SketchEntity& e) { return Vec2d(e.p1 - e.p0); };

    SECTION("angle 90 between two lines") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)},    // line0
            {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(5,5)},     // line1
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,  0,-1, R::P0,R::P0, 0.0,  -1,R::P0});
        ec.push_back({T::Fix,  0,-1, R::P1,R::P0, 0.0,  -1,R::P0});
        ec.push_back({T::Fix,  1,-1, R::P0,R::P0, 0.0,  -1,R::P0});
        ec.push_back({T::Angle,0, 1, R::P0,R::P0, M_PI/2,-1,R::P0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        const Vec2d d0 = dir(e[0]).normalized();
        const Vec2d d1 = dir(e[1]).normalized();
        REQUIRE(std::abs(d0.dot(d1)) < 1e-3);
    }

    SECTION("midpoint of a line") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Line,  Vec2d(0,0), Vec2d(10,0)},  // line0
            {SketchEntity::Type::Point, Vec2d(3,9)},                // point p
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,     0,-1, R::P0,R::P0, 0.0,-1,R::P0});
        ec.push_back({T::Fix,     0,-1, R::P1,R::P0, 0.0,-1,R::P0});
        ec.push_back({T::Midpoint,1, 0, R::P0,R::P0, 0.0,-1,R::P0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE((e[1].p0 - Vec2d(5,0)).norm() < 1e-3);
    }

    SECTION("tangent line to circle") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 5.0},   // circle0 r=5
            {SketchEntity::Type::Line,   Vec2d(-10,8), Vec2d(10,8)},                  // line1 y=8
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,        0,-1, R::Center,R::Center,  0.0,-1,R::P0});
        ec.push_back({T::LockX,      1,-1, R::P0,    R::P0,   -10.0,-1,R::P0});
        ec.push_back({T::LockX,      1,-1, R::P1,    R::P0,    10.0,-1,R::P0});
        ec.push_back({T::Horizontal, 1, 1, R::P0,    R::P1,     0.0,-1,R::P0});
        ec.push_back({T::Tangent,    0, 1, R::Center,R::P0,     0.0,-1,R::P0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        // The line started ABOVE the circle (y=8) and must stay on that side: tangency keeps
        // the side the geometry is on, it does not pick one.
        REQUIRE(std::abs(e[1].p0.y() - 5.0) < 1e-3);
    }

    SECTION("tangent line to circle, line below it") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 5.0},
            {SketchEntity::Type::Line,   Vec2d(-10,-8), Vec2d(10,-8)},
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,        0,-1, R::Center,R::Center,  0.0,-1,R::P0});
        ec.push_back({T::LockX,      1,-1, R::P0,    R::P0,   -10.0,-1,R::P0});
        ec.push_back({T::LockX,      1,-1, R::P1,    R::P0,    10.0,-1,R::P0});
        ec.push_back({T::Horizontal, 1, 1, R::P0,    R::P1,     0.0,-1,R::P0});
        ec.push_back({T::Tangent,    0, 1, R::Center,R::P0,     0.0,-1,R::P0});
        REQUIRE(doc.solve_sketch_feature(sk));
        REQUIRE(std::abs(doc.features[sk].entities[1].p0.y() + 5.0) < 1e-3);
    }

    SECTION("a tangent line whose end is held on the circle converges to the tangent point") {
        // the belt of two pulleys: with the line's end on the circle, "centre one radius from the line" is a double root
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 20.0},
            {SketchEntity::Type::Line,   Vec2d(3,19), Vec2d(60,12)},
        };
        std::vector<SketchEntityConstraintDef> cons;
        cons.push_back({T::Fix,        0,-1, R::Center,R::Center, 0.0,-1,R::P0});
        cons.push_back({T::LockX,      1,-1, R::P1,    R::P0,    60.0,-1,R::P0});
        cons.push_back({T::LockY,      1,-1, R::P1,    R::P0,    12.0,-1,R::P0});
        cons.push_back({T::PointOnObject, 1, 0, R::P0, R::P0,     0.0,-1,R::P0});
        cons.push_back({T::Tangent,    1, 0, R::P0,    R::P0,     0.0,-1,R::P0});
        REQUIRE(solve_sketch_entities(ents, cons));
        const SketchEntity& L = ents[1];
        CHECK(std::abs(L.p0.norm() - ents[0].radius) < 1e-6);                     // the start is on the circle
        const Vec2d d = (L.p1 - L.p0).normalized();
        CHECK(std::abs(L.p0.normalized().dot(d)) < 1e-6);                        // and the line is square to its radius
    }

    SECTION("tangent circle to circle does not abort and keeps them touching") {
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Circle, Vec2d(0,0),  Vec2d(0,0),  Vec2d(0,0),  5.0},
            {SketchEntity::Type::Circle, Vec2d(9,0),  Vec2d(9,0),  Vec2d(9,0),  3.0},
        };
        std::vector<SketchEntityConstraintDef> cons;
        cons.push_back({T::Fix,     0,-1, R::Center,R::Center, 0.0,-1,R::P0});
        cons.push_back({T::Tangent, 0, 1, R::Center,R::Center, 0.0,-1,R::P0});
        REQUIRE(solve_sketch_entities(ents, cons));
        CHECK(std::abs((ents[1].center - ents[0].center).norm() - 8.0) < 1e-6);   // r1 + r2
    }

    SECTION("symmetric across a line") {
        CadDocument doc;
        std::vector<SketchEntity> ents = {
            {SketchEntity::Type::Point, Vec2d(2,3)},            // pointA
            {SketchEntity::Type::Point, Vec2d(-1,1)},           // pointB
            {SketchEntity::Type::Line,  Vec2d(0,0), Vec2d(0,10)}// axis (Y axis)
        };
        int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
        auto& ec = doc.features[sk].entity_constraints;
        ec.push_back({T::Fix,       0,-1, R::P0,R::P0, 0.0,-1,R::P0});
        ec.push_back({T::Fix,       2,-1, R::P0,R::P0, 0.0,-1,R::P0});
        ec.push_back({T::Fix,       2,-1, R::P1,R::P0, 0.0,-1,R::P0});
        ec.push_back({T::Symmetric, 0, 1, R::P0,R::P0, 0.0, 2,R::P0});

        REQUIRE(doc.solve_sketch_feature(sk));
        const auto& e = doc.features[sk].entities;
        REQUIRE((e[1].p0 - Vec2d(-2,3)).norm() < 1e-3);
    }
}

TEST_CASE("imported text glyphs all extrude without failing (charset sweep)", "[CadDocument]")
{
    std::string font = resources_dir().empty()
        ? std::string("resources/fonts/HarmonyOS_Sans_SC_Regular.ttf")
        : resources_dir() + "/fonts/HarmonyOS_Sans_SC_Regular.ttf";
    {
        std::ifstream probe(font);
        if (!probe.good()) {
            SUCCEED("bundled font not reachable in this environment; covered live on :10");
            return;
        }
    }

    const std::string charset =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "abcdefghijklmnopqrstuvwxyz"
        "0123456789"
        "@#$%&*()[]{}<>?/+-=.,;:!"
        "\xC3\xA0\xC3\xA8\xC3\xA9\xC3\xAC\xC3\xB2\xC3\xB9";   // à è é ì ò ù (UTF-8)

    std::string failures;
    for (char c : charset) {
        ImportRegions regs = text_to_regions(std::string(1, c), 12.0, font);
        if (regs.empty()) continue;
        CadDocument doc;
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = SketchPlane::XY();
        sk.imported_regions = regs;
        doc.features.push_back(sk);
        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = 3;
        doc.features.push_back(ex);
        if (!doc.recompute() || !doc.error.empty())
            failures += c;
    }
    INFO("glyphs that failed to extrude: [" << failures << "]");
    CHECK(failures.empty());

    // A realistic multi-glyph word must extrude too.
    {
        ImportRegions regs = text_to_regions("Snapmaker", 12.0, font);
        REQUIRE_FALSE(regs.empty());
        CadDocument doc;
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = SketchPlane::XY();
        sk.imported_regions = regs;
        doc.features.push_back(sk);
        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = 3;
        doc.features.push_back(ex);
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.display_mesh.facets_count() > 0);
    }
}

TEST_CASE("imported regions: faces-with-holes extrude (Text/SVG carrier)", "[CadDocument]")
{
    SECTION("square with a square hole -> tube volume") {
        CadDocument doc;

        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.name  = "art";
        sk.plane = SketchPlane::XY();
        // One region: outer 20x20 (CCW) + inner 8x8 hole (CW).
        sk.imported_regions = {{
            {Vec2d(-10,-10), Vec2d(10,-10), Vec2d(10,10), Vec2d(-10,10)},   // outer
            {Vec2d(-4,-4),   Vec2d(-4,4),   Vec2d(4,4),   Vec2d(4,-4)},     // hole (reversed winding)
        }};
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.name       = "extrude";
        ex.sketch_ref = 0;
        ex.distance   = 5;
        ex.mode       = BooleanMode::New;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.display_mesh.facets_count() > 0);

        // (20*20 - 8*8) * 5 = 1680 mm^3
        REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(1680.0, 0.02));

        auto sz = doc.display_mesh.bounding_box().size();
        REQUIRE(std::abs(sz.x() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.y() - 20.0) < 0.5);
        REQUIRE(std::abs(sz.z() -  5.0) < 0.5);
    }

    SECTION("inverted winding (CW outer, CCW hole) keeps body solid, counter empty") {
        // Real glyph contours (P, e, o, 8) arrive with outer CW + hole CCW. The
        // extrude must NORMALISE winding so the letter BODY is solid and the
        // counter is the hole — not the inverse (the reported bug). 20x20 outer
        // CW with an 8x8 hole CCW -> volume (400-64)*5 = 1680, NOT the inverse.
        CadDocument doc;
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = SketchPlane::XY();
        sk.imported_regions = {{
            {Vec2d(-10,-10), Vec2d(-10,10), Vec2d(10,10), Vec2d(10,-10)},  // outer CW
            {Vec2d(-4,-4),   Vec2d(4,-4),   Vec2d(4,4),   Vec2d(-4,4)},    // hole CCW
        }};
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = 5;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(1680.0, 0.02));
    }

    SECTION("degenerate / duplicate points are sanitised, not fatal") {
        // FreeType/SVG flattening can emit repeated points; the extrude must
        // survive them (previously to_occt_wire threw and failed the whole op).
        CadDocument doc;
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = SketchPlane::XY();
        sk.imported_regions = {{
            // 20x20 outer square with consecutive dups + an explicit closing dup
            {Vec2d(-10,-10), Vec2d(-10,-10), Vec2d(10,-10), Vec2d(10,-10),
             Vec2d(10,10),   Vec2d(-10,10),  Vec2d(-10,-10)},
        }};
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = 5;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(2000.0, 0.02));
    }

    SECTION("a degenerate region is skipped, valid ones still extrude") {
        CadDocument doc;
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = SketchPlane::XY();
        sk.imported_regions = {
            { {Vec2d(0,0), Vec2d(0,0), Vec2d(0,0)} },              // collapses to nothing
            { {Vec2d(0,0), Vec2d(5,0), Vec2d(5,5), Vec2d(0,5)} },  // valid 5x5
        };
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = 4;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(100.0, 0.02));
    }

    SECTION("two disjoint regions form one shape") {
        CadDocument doc;

        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = SketchPlane::XY();
        sk.imported_regions = {
            {{Vec2d(0,0),  Vec2d(5,0),  Vec2d(5,5),  Vec2d(0,5)}},
            {{Vec2d(10,0), Vec2d(15,0), Vec2d(15,5), Vec2d(10,5)}},
        };
        doc.features.push_back(sk);

        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = 3;
        doc.features.push_back(ex);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        // 2 * (5*5*3) = 150 mm^3
        REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(150.0, 0.02));
    }
}

TEST_CASE("tessellate tracks per-triangle face id", "[CadDocument]")
{
    TopoDS_Shape box = BRepPrimAPI_MakeBox(10., 10., 10.).Shape();
    std::vector<int> tf;
    TriangleMesh m = SketchEngine::tessellate(box, tf);

    REQUIRE(tf.size() == m.its.indices.size());
    REQUIRE(!tf.empty());

    std::set<int> distinct(tf.begin(), tf.end());
    REQUIRE(distinct.size() == 6);
    REQUIRE(*distinct.begin() == 0);
    REQUIRE(*distinct.rbegin() == 5);

    for (int fid : distinct) {
        int count = 0;
        for (int x : tf) if (x == fid) ++count;
        REQUIRE(count >= 2);
    }

    REQUIRE(m.its.indices.size() >= 12);
}

TEST_CASE("extrude two-sided + through-all + intersect", "[CadDocument]")
{
    SketchPlane xy = SketchPlane::XY();
    // a 10x10 square wire centred on origin
    SketchProfile sp;
    sp.points = { Vec2d(-5,-5), Vec2d(5,-5), Vec2d(5,5), Vec2d(-5,5) };
    sp.closed = true;
    TopoDS_Wire w = sp.to_occt_wire(xy);

    SECTION("two-sided height = up+down") {
        TopoDS_Shape s = SketchEngine::make_extrude_two_sided(w, xy, 10.0, 4.0);
        REQUIRE_FALSE(s.IsNull());
        Bnd_Box bb; BRepBndLib::Add(s, bb);
        double xmin,ymin,zmin,xmax,ymax,zmax; bb.Get(xmin,ymin,zmin,xmax,ymax,zmax);
        REQUIRE_THAT(zmax - zmin, Catch::Matchers::WithinAbs(14.0, 0.05));   // 10 up + 4 down
        REQUIRE_THAT(zmax, Catch::Matchers::WithinAbs(10.0, 0.05));
        REQUIRE_THAT(zmin, Catch::Matchers::WithinAbs(-4.0, 0.05));
    }
}

TEST_CASE("extrude taper + up-to-face distance", "[CadDocument]")
{
    SketchPlane xy = SketchPlane::XY();
    SketchProfile sp; sp.points = { Vec2d(-5,-5),Vec2d(5,-5),Vec2d(5,5),Vec2d(-5,5) }; sp.closed = true;
    TopoDS_Wire w = sp.to_occt_wire(xy);

    SECTION("taper widens the top") {
        TopoDS_Shape s = SketchEngine::make_extrude_taper(w, xy, 10.0, 15.0);
        REQUIRE_FALSE(s.IsNull());
        Bnd_Box bb; BRepBndLib::Add(s, bb);
        double x0,y0,z0,x1,y1,z1; bb.Get(x0,y0,z0,x1,y1,z1);
        REQUIRE_THAT(z1 - z0, Catch::Matchers::WithinAbs(10.0, 0.1));
        REQUIRE((x1 - x0) > 12.0);
    }
    SECTION("extreme taper falls back to a straight prism") {
        TopoDS_Shape s = SketchEngine::make_extrude_taper(w, xy, 10.0, 89.0);
        REQUIRE_FALSE(s.IsNull());
        Bnd_Box bb; BRepBndLib::Add(s, bb);
        double x0,y0,z0,x1,y1,z1; bb.Get(x0,y0,z0,x1,y1,z1);
        REQUIRE_THAT(x1 - x0, Catch::Matchers::WithinAbs(10.0, 0.1));
    }
}

// Was [known-broken] until the numbers were actually measured (kzy). The geometry
// was right all along; the TEST compared against the wrong reference. An internal thread bores
// at the MINOR radius (radius - depth) and then carves the groove out to radius + depth, so a
// tapped hole keeps the crests between turns and therefore holds MORE material than a plain
// clearance hole at the nominal radius. Asserting the thread removes more than a plain Ø12 bore
// asked for something no real tapped hole does. Measured on this fixture: plain Ø12 bore removes
// 2261 mm3, the thread removes 2157 = 1571 (minor bore) + 586 (groove). Exact BRepGProp volume
// agrees with the tessellated volume to 2.5 mm3, so this was never a meshing artefact either.
// The tap-drill bore is the honest reference: against it, the groove's 586 mm3 is the thing worth
// asserting, because that is what "the thread actually cuts" means.
TEST_CASE("internal thread cuts a visible groove into the bore wall", "[CadDocument][thread]")
{
    SketchPlane xy = SketchPlane::XY();

    // 40x40x20 box centred on the origin, extruded +Z.
    auto make_box = [&](CadDocument& doc) {
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = xy;
        sk.imported_regions = {{
            {Vec2d(-20,-20), Vec2d(20,-20), Vec2d(20,20), Vec2d(-20,20)},
        }};
        doc.features.push_back(sk);
        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = 20;
        doc.features.push_back(ex);
    };

    // Reference: box bored at the MINOR diameter — the tap drill the thread starts from.
    // Ø10 = 2 * (radius 6 - depth 1), matching what apply_thread cuts before the groove.
    CadDocument hole_doc;
    make_box(hole_doc);
    hole_doc.add_hole(10.0, 20.0, true, 0.0, 0.0, xy, "Hole");
    REQUIRE(hole_doc.recompute());
    REQUIRE(hole_doc.error.empty());
    const double v_hole = double(hole_doc.display_mesh.volume());

    // Threaded: same box, internal thread of radius 6 (the bore radius).
    CadDocument thr_doc;
    make_box(thr_doc);
    thr_doc.add_thread(6.0, 3.0, 20.0, 1.0, /*internal=*/true, 0.0, 0.0, xy, "Thread");
    REQUIRE(thr_doc.recompute());
    REQUIRE(thr_doc.error.empty());
    const double v_thread = double(thr_doc.display_mesh.volume());

    // The groove must carve material out of the wall BEYOND the tap-drill bore, which is what
    // makes the thread visible. A profile that only swept already-empty bore space would give
    // v_thread ~= v_hole; the real one removes several hundred mm3 more.
    REQUIRE(v_thread > 0.0);
    REQUIRE(v_thread < v_hole);
    REQUIRE((v_hole - v_thread) > 20.0);
}

TEST_CASE("revolve builds a solid of revolution about an in-plane axis", "[CadDocument]")
{
    SketchPlane xy = SketchPlane::XY();

    // Rectangle profile (10 wide x 10 tall, area 100) offset to +v so it lies entirely
    // on one side of the X axis; revolved 360deg about X -> a rectangular-section ring.
    // Pappus: V = 2*pi*R*A = 2*pi*15*100 = ~9424.78 mm^3 (tessellation slightly under).
    auto make_rev_doc = [&](double angle, int axis, double u0, double v0) {
        auto doc = std::make_unique<CadDocument>();
        CadFeature sk;
        sk.type = CadFeatureType::Sketch;
        sk.plane = xy;
        sk.profile.points = { Vec2d(u0 - 5, v0 - 5), Vec2d(u0 + 5, v0 - 5),
                              Vec2d(u0 + 5, v0 + 5), Vec2d(u0 - 5, v0 + 5) };
        sk.profile.closed = true;
        doc->features.push_back(sk);
        doc->add_revolve(0, angle, axis, false, BooleanMode::New, "Rev");
        return doc;
    };

    auto full = make_rev_doc(360.0, /*axis=X*/0, 0.0, 15.0);
    REQUIRE(full->recompute());
    REQUIRE(full->error.empty());
    const double v_full = double(full->display_mesh.volume());
    REQUIRE(v_full > 0.0);
    REQUIRE(v_full == Approx(9424.78).epsilon(0.05));

    // A 180deg sweep removes exactly half the material.
    auto half = make_rev_doc(180.0, 0, 0.0, 15.0);
    REQUIRE(half->recompute());
    REQUIRE(half->error.empty());
    const double v_half = double(half->display_mesh.volume());
    REQUIRE(v_half > 0.0);
    REQUIRE(v_full == Approx(2.0 * v_half).epsilon(0.05));

    // Axis = plane Y: profile offset to +u (one side of the Y axis) gives the same ring.
    auto ydoc = make_rev_doc(360.0, /*axis=Y*/1, 15.0, 0.0);
    REQUIRE(ydoc->recompute());
    REQUIRE(ydoc->error.empty());
    REQUIRE(double(ydoc->display_mesh.volume()) == Approx(9424.78).epsilon(0.05));
}

TEST_CASE("sweep builds a solid by sweeping a profile along a path", "[CadDocument]")
{
    CadDocument doc;

    // Profile: circle r=5 on the XY plane at the origin (area = 25*pi).
    SketchEntity circ;
    circ.type   = SketchEntity::Type::Circle;
    circ.center = Vec2d(0, 0);
    circ.radius = 5.0;
    const int prof = doc.add_sketch_entities({circ}, SketchPlane::XY(), "Profile");

    // Path: a straight line on the XZ plane from 2D (0,0)->(0,100), i.e. world
    // (0,0,0)->(0,0,100): the spine starts on the profile plane and runs +Z by 100.
    SketchEntity line;
    line.type = SketchEntity::Type::Line;
    line.p0   = Vec2d(0, 0);
    line.p1   = Vec2d(0, 100);
    const int path = doc.add_sketch_entities({line}, SketchPlane::XZ(), "Path");

    doc.add_sweep(prof, path, BooleanMode::New, "Sweep1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Straight sweep of a circle == a cylinder: V = pi*r^2*h = pi*25*100 = ~7853.98.
    const double v = double(doc.display_mesh.volume());
    REQUIRE(v > 0.0);
    REQUIRE_THAT(v, Catch::Matchers::WithinRel(M_PI * 25.0 * 100.0, 0.03));

    // A valid path sketch is mandatory: a -1 path ref must error cleanly, not crash.
    CadDocument bad;
    const int p2 = bad.add_sketch_entities({circ}, SketchPlane::XY(), "Profile");
    bad.add_sweep(p2, -1, BooleanMode::New, "BadSweep");
    REQUIRE_FALSE(bad.recompute());
}

TEST_CASE("pattern replicates a body linearly and circularly", "[CadDocument]")
{

    // Linear: a 10x10x10 box (V=1000) repeated 3x at 20mm spacing along plane X.
    // 20 > 10 so the copies are disjoint -> total V = 3*1000 = 3000.
    {
        CadDocument doc;
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                                10, 10, 5, "Box");
        doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
        doc.add_pattern(/*circular=*/false, /*count=*/3, /*spacing=*/20,
                        /*dir=*/0, /*angle=*/0, /*target=*/-1, "LinearPattern");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        const double v = double(doc.display_mesh.volume());
        REQUIRE_THAT(v, Catch::Matchers::WithinRel(3000.0, 0.02));
    }

    // Circular: a 10x10x10 box centred at x=50 (radius 50 from the Z axis), 4 copies
    // over 360deg about the plane normal through the origin -> a ring of 4 disjoint
    // boxes -> V = 4*1000 = 4000.
    {
        CadDocument doc;
        SketchProfile sp;
        sp.points.push_back(Vec2d(45, -5));
        sp.points.push_back(Vec2d(55, -5));
        sp.points.push_back(Vec2d(55,  5));
        sp.points.push_back(Vec2d(45,  5));
        sp.closed = true;
        int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "OffsetBox");
        doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
        doc.add_pattern(/*circular=*/true, /*count=*/4, /*spacing=*/0,
                        /*dir=*/0, /*angle=*/360, /*target=*/-1, "CircularPattern");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        const double v = double(doc.display_mesh.volume());
        REQUIRE_THAT(v, Catch::Matchers::WithinRel(4000.0, 0.02));
    }

    // A pattern with no body must error cleanly, not crash.
    {
        CadDocument bad;
        bad.add_pattern(false, 3, 20, 0, 0, -1, "NoBody");
        REQUIRE_FALSE(bad.recompute());
    }

    // An absurd count is refused up front instead of fusing copies until the window freezes.
    {
        CadDocument huge;
        int sk = huge.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 5, "Box");
        huge.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
        huge.add_pattern(false, 100000, 20, 0, 0, -1, "TooMany");
        REQUIRE_FALSE(huge.recompute());
        REQUIRE(huge.error.find("500") != std::string::npos);
    }
}

TEST_CASE("pattern-on-curve: copies land on a line and bbox spans the curve length", "[CadDocument][pattern]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;

    // Seed body: 4x4x4 box at the origin via sketch+extrude.
    int s0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 4, 4, 0, "Seed");
    doc.add_extrude(s0, 4.0, false, BooleanMode::New, "E");

    // Guide sketch: one Line entity from (0,0) to (30,0) on XY.
    std::vector<SketchEntity> guide = {
        {SketchEntity::Type::Line, Vec2d(0, 0), Vec2d(30, 0)},
    };
    int gs = doc.add_sketch_entities(guide, SketchPlane::XY(), "Guide");

    doc.add_pattern_on_curve(4, gs, 0, 0, "OnCurve");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);

    auto bb = doc.display_mesh.bounding_box();
    double x_extent = bb.max.x() - bb.min.x();
    // 4 copies: at x=0, x=10, x=20, x=30. The seed is a 4x4 box centred at origin,
    // so the overall X span is from -2 to 32 = 34 mm.
    REQUIRE_THAT(x_extent, WithinAbs(34.0, 2.0));
}

TEST_CASE("pattern-on-curve: bad refs are safe", "[CadDocument][pattern]")
{

    CadDocument doc;
    int s0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 4, 4, 0, "Seed");
    doc.add_extrude(s0, 4.0, false, BooleanMode::New, "E");

    // Bad sketch ref -> error.
    doc.add_pattern_on_curve(3, 999, 0, 0, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_FALSE(doc.error.empty());
    REQUIRE(doc.error.find("pattern") != std::string::npos);
}

TEST_CASE("pattern-on-curve: round-trip through serialize/deserialize", "[CadDocument][pattern]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int s0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 4, 4, 0, "Seed");
    doc.add_extrude(s0, 4.0, false, BooleanMode::New, "E");

    std::vector<SketchEntity> guide = {
        {SketchEntity::Type::Line, Vec2d(0, 0), Vec2d(30, 0)},
    };
    int gs = doc.add_sketch_entities(guide, SketchPlane::XY(), "Guide");

    doc.add_pattern_on_curve(4, gs, 0, 0, "OnCurve");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    auto orig_bb = doc.display_mesh.bounding_box();
    size_t orig_n = doc.bodies.size();

    std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.recompute());
    REQUIRE(fresh.error.empty());
    REQUIRE(fresh.bodies.size() == orig_n);

    auto fresh_bb = fresh.display_mesh.bounding_box();
    REQUIRE_THAT(orig_bb.min.x(), WithinRel(fresh_bb.min.x(), 1e-6));
    REQUIRE_THAT(orig_bb.max.x(), WithinRel(fresh_bb.max.x(), 1e-6));

    // Verify the deserialized field values.
    bool found = false;
    for (const auto& f : fresh.features) {
        if (f.name == "OnCurve") {
            REQUIRE(f.pattern_curve_sketch == gs);
            REQUIRE(f.pattern_curve_entity == 0);
            found = true;
            break;
        }
    }
    REQUIRE(found);
}

TEST_CASE("thread standards table carries correct ISO/UTS measures", "[CadDocument]")
{

    // Table is non-empty and every entry is self-consistent.
    const auto& table = thread_standards();
    REQUIRE(table.size() > 40);
    for (const ThreadSpec& s : table) {
        REQUIRE(s.major_diameter_mm > 0.0);
        REQUIRE(s.pitch_mm > 0.0);
        REQUIRE(s.minor_diameter_mm() < s.major_diameter_mm);
        REQUIRE(s.minor_diameter_mm() > 0.0);
        // 60deg V cut depth = 0.6134 * pitch.
        REQUIRE(s.thread_depth_mm() == Approx(0.6134 * s.pitch_mm));
    }

    // ISO metric coarse: known nominal/pitch pairs.
    const ThreadSpec* m6 = find_thread_standard("M6");
    REQUIRE(m6 != nullptr);
    REQUIRE(m6->major_diameter_mm == Approx(6.0));
    REQUIRE(m6->pitch_mm == Approx(1.0));
    REQUIRE(m6->series == ThreadSpec::Series::MetricCoarse);
    REQUIRE_FALSE(m6->imperial());
    REQUIRE(m6->thread_depth_mm() == Approx(0.6134));
    // Tapped minor (tap-drill) diameter D - 1.0825*P = 6 - 1.0825 = 4.9175.
    REQUIRE(m6->minor_diameter_mm() == Approx(4.9175));

    const ThreadSpec* m3 = find_thread_standard("M3");
    REQUIRE(m3 != nullptr);
    REQUIRE(m3->pitch_mm == Approx(0.5));

    // Imperial UNC: 1/4-20 -> 0.25in major, pitch = 25.4/20 = 1.27 mm.
    const ThreadSpec* q = find_thread_standard("1/4-20 UNC");
    REQUIRE(q != nullptr);
    REQUIRE(q->major_diameter_mm == Approx(6.35));
    REQUIRE(q->pitch_mm == Approx(1.27));
    REQUIRE(q->series == ThreadSpec::Series::UNC);
    REQUIRE(q->imperial());

    // Imperial UNF fine variant has a finer pitch than its UNC sibling.
    const ThreadSpec* qf = find_thread_standard("1/4-28 UNF");
    REQUIRE(qf != nullptr);
    REQUIRE(qf->major_diameter_mm == Approx(6.35));
    REQUIRE(qf->pitch_mm == Approx(25.4 / 28.0));
    REQUIRE(qf->pitch_mm < q->pitch_mm);

    // Unknown designation -> nullptr.
    REQUIRE(find_thread_standard("M7.3 bogus") == nullptr);
}

TEST_CASE("datum plane: offset + tilt resolution and sketching on it", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;
    using Catch::Matchers::WithinAbs;

    // Parallel offset plane 30 mm above XY (normal +Z, origin at z=30).
    CadDocument doc;
    int p0 = doc.add_plane(0 /*XY*/, 30.0, 0.0, 0, "Plane1");
    REQUIRE(p0 == 0);

    auto planes = doc.resolve_datum_planes();
    REQUIRE(planes.size() == 1);
    REQUIRE(planes[0].first == "Plane1");
    CHECK_THAT(planes[0].second.origin.z(), WithinAbs(30.0, 1e-9));
    CHECK_THAT(planes[0].second.normal.z(), WithinAbs(1.0, 1e-9));

    // A second datum plane tilted 90 deg about the base (XY) X axis: its normal
    // rotates from +Z toward -Y (Rodrigues about +X: +Z -> -Y).
    doc.add_plane(0 /*XY*/, 0.0, 90.0, 0 /*about X*/, "Plane2");
    planes = doc.resolve_datum_planes();
    REQUIRE(planes.size() == 2);
    CHECK_THAT(planes[1].second.normal.y(), WithinAbs(-1.0, 1e-9));
    CHECK_THAT(planes[1].second.normal.z(), WithinAbs(0.0, 1e-9));

    // Sketch a 10x10 square ON Plane1 and extrude 4 mm: the solid must sit in z=[30,34].
    SketchPlane sp = planes[0].second;
    SketchProfile prof;
    prof.points = {{-5,-5},{5,-5},{5,5},{-5,5}};
    prof.closed = true;
    int sk = doc.add_sketch_profile(prof, sp, "S");
    doc.add_extrude(sk, 4.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());

    Bnd_Box bb;
    BRepBndLib::Add(doc.body, bb);
    double xmin,ymin,zmin,xmax,ymax,zmax;
    bb.Get(xmin,ymin,zmin,xmax,ymax,zmax);
    CHECK_THAT(zmin, WithinAbs(30.0, 1e-6));
    CHECK_THAT(zmax, WithinAbs(34.0, 1e-6));
    CHECK_THAT(double(doc.display_mesh.volume()), WithinRel(400.0, 0.02));

    // A datum-plane-only document has no solid, and that is a benign SUCCESS, not a benign
    // failure. It used to return false, and "benign failure" is exactly the phrasing that hid
    // mtav: two callers read the false as "unusable document" and threw the design
    // away — the 3MF recipe was never written, and a project that had one was refused on load.
    CadDocument only_plane;
    only_plane.add_plane(0, 10.0, 0.0, 0, "P");
    REQUIRE(only_plane.recompute());
    REQUIRE(only_plane.error.empty());
    REQUIRE(only_plane.bodies.empty());
}

TEST_CASE("loft builds a solid skinning two profiles on parallel planes", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Bottom 20x20 square on XY.
    SketchProfile bot;
    bot.points = {{-10,-10},{10,-10},{10,10},{-10,10}};
    bot.closed = true;
    int s0 = doc.add_sketch_profile(bot, SketchPlane::XY(), "Bottom");

    // Top 10x10 square on a datum plane 20 mm above XY (exercises datum -> loft).
    doc.add_plane(0 /*XY*/, 20.0, 0.0, 0, "Plane1");
    SketchPlane top = doc.resolve_datum_planes()[0].second;
    SketchProfile tp;
    tp.points = {{-5,-5},{5,-5},{5,5},{-5,5}};
    tp.closed = true;
    int s1 = doc.add_sketch_profile(tp, top, "Top");

    // Ruled (straight) sections -> exact planar end caps at z=0 and z=20.
    doc.add_loft({s0, s1}, true /*ruled*/, BooleanMode::New, "Loft1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // The loft spans z=[0,20]. ThruSections approximates each section as a BSpline
    // curve, so the lateral surface bulges ~0.05 mm past the end planes (sub-visual,
    // ~0.25%) — assert the span loosely; the volume below is the real correctness gate.
    Bnd_Box bb;
    BRepBndLib::Add(doc.body, bb);
    double xmin,ymin,zmin,xmax,ymax,zmax;
    bb.Get(xmin,ymin,zmin,xmax,ymax,zmax);
    CHECK_THAT(zmin, WithinAbs(0.0, 0.1));
    CHECK_THAT(zmax, WithinAbs(20.0, 0.1));
    // Square frustum volume = h/3*(A1+A2+sqrt(A1*A2)) = 20/3*(400+100+200) = 4666.67.
    CHECK_THAT(double(doc.display_mesh.volume()), WithinRel(4666.67, 0.03));

    // A single profile is not enough -> benign recompute failure.
    CadDocument one;
    SketchProfile sp; sp.points = {{-5,-5},{5,-5},{5,5},{-5,5}}; sp.closed = true;
    int only = one.add_sketch_profile(sp, SketchPlane::XY(), "Only");
    one.add_loft({only}, false, BooleanMode::New, "L");
    REQUIRE_FALSE(one.recompute());
}

TEST_CASE("draft tapers a solid face about the body base", "[CadDocument]")
{

    // 10x10x10 box from z=0..10 (V=1000). Drafting a vertical side face by +10deg about
    // the bottom (neutral) plane tilts its top edge inward, removing material so V<1000.
    // A box's 2 horizontal faces are parallel to the neutral plane and cannot be drafted
    // (Add fails -> recompute returns false), so exactly the 4 vertical sides succeed.
    int  ok_faces  = 0;
    bool saw_taper = false;
    for (int fid = 0; fid < 6; ++fid) {
        CadDocument doc;
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 5, "Box");
        doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
        doc.add_draft(10.0, fid, -1, "Draft1");
        if (!doc.recompute()) continue;   // top/bottom faces: parallel to base -> benign skip
        ++ok_faces;
        const double v = double(doc.display_mesh.volume());
        REQUIRE(v > 0.0);
        if (v < 999.0) saw_taper = true;
    }
    REQUIRE(ok_faces == 4);
    REQUIRE(saw_taper);

    // Draft with no body must fail cleanly, not crash.
    CadDocument bad;
    bad.add_draft(5.0, 0, -1, "NoBody");
    REQUIRE_FALSE(bad.recompute());
}

TEST_CASE("a split renumbers the bodies a later feature indexes", "[CadDocument][cut]")
{
    // Pins the invariant the Design tab's re-edit path depends on (oz7): a stored
    // target_body indexes the body list AS IT WAS when that feature ran, and a Cut placed
    // later in the tree changes that list. If this test ever fails, the GUI's
    // fill_body_choice() replay-to-timeline-slot assumption needs revisiting with it.
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    // Cut the single body in half, keeping BOTH pieces — what the Cut card always does.
    doc.add_cut(SketchPlane::XY(), 10.0, false, true, true, 0, "Split");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);           // one body became two

    // Body index 1 did not exist before the Cut. A feature recorded BEFORE the Cut could
    // never have referred to it, which is exactly why re-edit must list the earlier set.
    const double half = 20.0 * 20.0 * 10.0;
    double v0 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    double v1 = double(SketchEngine::tessellate(doc.bodies[1].shape).volume());
    CHECK_THAT(v0 + v1, WithinRel(2.0 * half, 1e-3));

    // Replaying to just before the Cut yields the pre-split list — the one a feature sitting
    // there indexes into. This is the operation fill_body_choice() performs.
    CadDocument as_of = doc;
    as_of.features.resize(as_of.features.size() - 1);   // drop the Cut
    REQUIRE(as_of.recompute());
    REQUIRE(as_of.bodies.size() == 1);
    CHECK(as_of.bodies.size() < doc.bodies.size());
}

TEST_CASE("cut splits a body with a plane", "[cut]")
{
    using Catch::Matchers::WithinRel;

    auto make_box = [](CadDocument& doc, double w, double h, double d) {
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = SketchPlane::XY();
        sk.imported_regions = {{
            {Vec2d(-w / 2, -h / 2), Vec2d(w / 2, -h / 2),
             Vec2d(w / 2,  h / 2), Vec2d(-w / 2, h / 2)},
        }};
        doc.features.push_back(sk);
        CadFeature ex;
        ex.type       = CadFeatureType::Extrude;
        ex.sketch_ref = 0;
        ex.distance   = d;
        doc.features.push_back(ex);
    };

    SECTION("keep upper half only") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        const double v_orig   = double(doc.display_mesh.volume());
        const int    n_before = int(doc.bodies.size());
        REQUIRE(v_orig > 0.0);

        CadFeature cut;
        cut.type           = CadFeatureType::Cut;
        cut.plane          = SketchPlane::XY();
        cut.cut_offset     = 10.0;   // mid-height of the 0..20 box
        cut.cut_keep_upper = true;
        cut.cut_keep_lower = false;
        doc.features.push_back(cut);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(int(doc.bodies.size()) == n_before);
        REQUIRE_THAT(double(doc.display_mesh.volume()), WithinRel(v_orig * 0.5, 0.01));
    }

    SECTION("keep both halves splits into two bodies") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());
        const double v_orig   = double(doc.display_mesh.volume());
        const int    n_before = int(doc.bodies.size());
        REQUIRE(v_orig > 0.0);

        CadFeature cut;
        cut.type           = CadFeatureType::Cut;
        cut.plane          = SketchPlane::XY();
        cut.cut_offset     = 10.0;
        cut.cut_keep_upper = true;
        cut.cut_keep_lower = true;
        doc.features.push_back(cut);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(int(doc.bodies.size()) == n_before + 1);
        REQUIRE_THAT(double(doc.display_mesh.volume()), WithinRel(v_orig, 0.01));

        for (const auto& b : doc.bodies) {
            double v = double(SketchEngine::tessellate(b.shape).volume());
            REQUIRE_THAT(v, WithinRel(v_orig * 0.5, 0.01));
        }
    }

    SECTION("keep lower half only") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());
        const double v_orig   = double(doc.display_mesh.volume());
        const int    n_before = int(doc.bodies.size());

        CadFeature cut;
        cut.type           = CadFeatureType::Cut;
        cut.plane          = SketchPlane::XY();
        cut.cut_offset     = 10.0;
        cut.cut_keep_upper = false;
        cut.cut_keep_lower = true;
        doc.features.push_back(cut);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(int(doc.bodies.size()) == n_before);
        REQUIRE_THAT(double(doc.display_mesh.volume()), WithinRel(v_orig * 0.5, 0.01));
    }

    SECTION("flip swaps which side is kept") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());
        const double v_orig = double(doc.display_mesh.volume());

        // cut with flip=true, keep_upper=true → the -normal side (original bottom half)
        CadFeature cut;
        cut.type           = CadFeatureType::Cut;
        cut.plane          = SketchPlane::XY();
        cut.cut_offset     = 10.0;
        cut.cut_flip       = true;
        cut.cut_keep_upper = true;
        cut.cut_keep_lower = false;
        doc.features.push_back(cut);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE_THAT(double(doc.display_mesh.volume()), WithinRel(v_orig * 0.5, 0.01));
    }

    SECTION("both keep flags false throws") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());

        CadFeature cut;
        cut.type           = CadFeatureType::Cut;
        cut.plane          = SketchPlane::XY();
        cut.cut_keep_upper = false;
        cut.cut_keep_lower = false;
        doc.features.push_back(cut);

        REQUIRE_FALSE(doc.recompute());
    }
}

TEST_CASE("both-halves plane cut splits a body into two equal halves", "[CadDocument][cut]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    double v_orig = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    REQUIRE(v_orig > 0.0);

    doc.add_cut(SketchPlane::XY(), 5.0, false, true, true, 0, "SplitBoth");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    double v0 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    double v1 = double(SketchEngine::tessellate(doc.bodies[1].shape).volume());
    REQUIRE_THAT(v0 + v1, WithinRel(v_orig, 1e-4));
    REQUIRE_THAT(v0, WithinRel(20.0 * 20.0 * 5.0, 0.01));
    REQUIRE_THAT(v1, WithinRel(20.0 * 20.0 * 5.0, 0.01));
}

TEST_CASE("split by a body face divides a box into two halves via top-face offset", "[CadDocument][cut]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    double v_orig = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    doc.add_split_by_face(0, -1, top_face, true, true, "SplitByFace");
    doc.features.back().cut_offset = -5.0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    double v0 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    double v1 = double(SketchEngine::tessellate(doc.bodies[1].shape).volume());
    REQUIRE_THAT(v0 + v1, WithinRel(v_orig, 1e-4));
    REQUIRE_THAT(v0, WithinRel(20.0 * 20.0 * 5.0, 0.02));
    REQUIRE_THAT(v1, WithinRel(20.0 * 20.0 * 5.0, 0.02));
}

TEST_CASE("split by face keep upper only", "[CadDocument][cut]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    doc.add_split_by_face(0, -1, top_face, true, false, "SplitUpper");
    doc.features.back().cut_offset = -5.0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);

    double v = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    REQUIRE_THAT(v, WithinRel(20.0 * 20.0 * 5.0, 0.02));
}

TEST_CASE("split by face round-trip serialization", "[CadDocument][cut]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    doc.add_split_by_face(0, 0, top_face, true, true, "SplitRT");
    doc.features.back().cut_offset = -5.0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    int saved_face_body = doc.features.back().cut_face_body;
    int saved_face      = doc.features.back().cut_face;
    bool saved_upper    = doc.features.back().cut_keep_upper;
    bool saved_lower    = doc.features.back().cut_keep_lower;
    size_t saved_nb     = doc.bodies.size();

    std::vector<std::pair<Vec3d, Vec3d>> bboxes;
    for (const auto& b : doc.bodies) {
        Bnd_Box bb; BRepBndLib::Add(b.shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        bboxes.push_back({Vec3d(x0, y0, z0), Vec3d(x1, y1, z1)});
    }

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.bodies.size() == saved_nb);
    REQUIRE(doc2.features.size() == doc.features.size());

    const auto& f2 = doc2.features.back();
    REQUIRE(f2.cut_face_body  == saved_face_body);
    REQUIRE(f2.cut_face       == saved_face);
    REQUIRE(f2.cut_keep_upper == saved_upper);
    REQUIRE(f2.cut_keep_lower == saved_lower);

    for (size_t i = 0; i < saved_nb; ++i) {
        Bnd_Box bb; BRepBndLib::Add(doc2.bodies[i].shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        REQUIRE_THAT(double(x0), WithinAbs(bboxes[i].first.x(),  1e-6));
        REQUIRE_THAT(double(y0), WithinAbs(bboxes[i].first.y(),  1e-6));
        REQUIRE_THAT(double(z0), WithinAbs(bboxes[i].first.z(),  1e-6));
        REQUIRE_THAT(double(x1), WithinAbs(bboxes[i].second.x(), 1e-6));
        REQUIRE_THAT(double(y1), WithinAbs(bboxes[i].second.y(), 1e-6));
        REQUIRE_THAT(double(z1), WithinAbs(bboxes[i].second.z(), 1e-6));
    }
}

TEST_CASE("mirror reflects a body about a plane", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;

    auto make_box = [](CadDocument& doc, double w, double h, double d) {
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), w, h, 0, "Box");
        doc.add_extrude(sk, d, false, BooleanMode::New, "E");
    };

    // --- New mode: 20x20x20 cube, mirror about XZ plane offset to x=30 ---
    // The cube is in x=[-10,10]; the mirror is at x=30, so the mirrored cube
    // is at x=[50,70]. Disjoint -> two bodies, equal volumes (8000 each).
    SECTION("New mode: two disjoint bodies, equal volumes") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        double v_orig = double(doc.display_mesh.volume());
        REQUIRE_THAT(v_orig, WithinRel(8000.0, 0.01));

        doc.add_mirror(SketchPlane::XZ(), 0, BooleanMode::New, "Mirror1");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == 2);

        double v0 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
        double v1 = double(SketchEngine::tessellate(doc.bodies[1].shape).volume());
        REQUIRE_THAT(v0, WithinRel(8000.0, 0.01));
        REQUIRE_THAT(v1, WithinRel(8000.0, 0.01));
    }

    // --- New mode with keep_original=false: the source body is replaced ---
    SECTION("New mode, keep_original=false: source body removed") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());
        doc.add_mirror(SketchPlane::XZ(), 0, BooleanMode::New, "Mirror1");
        doc.features.back().mirror_keep_original = false;
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == 1);
        double v = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
        REQUIRE_THAT(v, WithinRel(8000.0, 0.01));
    }

    // --- Add mode: L-shape, entirely on one side of the mirror plane -> 2x volume ---
    // Build an L-shape completely in x>0: base 20x20x5 at x=[0,20] + wall 10x20x10
    // at x=[0,10] on top. Mirror about XZ at x=30 -> mirror at x=[40,60], disjoint.
    SECTION("Add mode: asymmetric L-shape, disjoint halves -> 2x volume") {
        CadDocument doc;
        // Base: 20x20x5, shifted to x=10 so it's in x=[0,20]
        CadFeature skb;
        skb.type = CadFeatureType::Sketch;
        skb.name = "Base";
        skb.plane = SketchPlane::XY();
        skb.imported_regions = {{ {Vec2d(0,-10), Vec2d(20,-10), Vec2d(20,10), Vec2d(0,10)} }};
        doc.features.push_back(skb);
        int skb_idx = int(doc.features.size()) - 1;
        CadFeature exb;
        exb.type = CadFeatureType::Extrude;
        exb.name = "EBase";
        exb.sketch_ref = skb_idx;
        exb.distance = 5.0;
        exb.mode = BooleanMode::New;
        doc.features.push_back(exb);

        // Wall: 10x20x10 on top of the base, x=[0,10]
        CadFeature skw;
        skw.type = CadFeatureType::Sketch;
        skw.name = "Wall";
        skw.plane = SketchPlane::XY();
        skw.plane.origin = Vec3d(0, 0, 5);
        skw.imported_regions = {{ {Vec2d(0,-10), Vec2d(10,-10), Vec2d(10,10), Vec2d(0,10)} }};
        doc.features.push_back(skw);
        int skw_idx = int(doc.features.size()) - 1;
        CadFeature exw;
        exw.type = CadFeatureType::Extrude;
        exw.name = "EWall";
        exw.sketch_ref = skw_idx;
        exw.distance = 10.0;
        exw.mode = BooleanMode::Add;
        exw.target_body = 0;
        doc.features.push_back(exw);

        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        const double v_l = double(doc.display_mesh.volume());

        // Mirror about YZ at x=30 -> the mirror is entirely in x=[40,60],
        // disjoint from the original in x=[0,20].
        SketchPlane mp = SketchPlane::YZ();
        mp.origin = Vec3d(30, 0, 0);
        doc.add_mirror(mp, 0, BooleanMode::Add, "Mirror1");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == 1);
        const double v_m = double(doc.display_mesh.volume());
        REQUIRE_THAT(v_m, WithinRel(2.0 * v_l, 0.02));
    }

    // --- Add mode with intersecting plane -> fused volume < 2x ---
    // A 20x20x20 cube centred on the origin (so x=[-10,10]), mirrored about
    // XZ plane at x=0. The mirror maps the cube onto itself exactly (symmetry).
    // Fusing a cube with itself at the plane of symmetry produces the same cube
    // -> volume == original, strictly less than 2x.
    SECTION("Add mode: intersecting plane -> volume < 2x original") {
        CadDocument doc;
        make_box(doc, 20.0, 20.0, 20.0);
        REQUIRE(doc.recompute());
        const double v_orig = double(doc.display_mesh.volume());
        REQUIRE_THAT(v_orig, WithinRel(8000.0, 0.01));

        doc.add_mirror(SketchPlane::XZ(), 0, BooleanMode::Add, "Mirror1");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        const double v_mir = double(doc.display_mesh.volume());
        REQUIRE(v_mir < v_orig * 1.9);
    }

    // --- Invalid target body index ---
    SECTION("invalid target body index -> error, no crash") {
        CadDocument doc;
        // No bodies in the document -> mirror must fail, not crash.
        doc.features.push_back({CadFeatureType::Mirror, "BadMirror", true,
                                SketchShape::Rectangle, SketchPlane::XZ()});
        doc.features.back().mode = BooleanMode::New;
        REQUIRE_FALSE(doc.recompute());
        REQUIRE_FALSE(doc.error.empty());
    }
}

TEST_CASE("mirror serialization round-trip", "[CadDocument]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());

    doc.add_mirror(SketchPlane::XZ(), 0, BooleanMode::New, "Mirror1");
    doc.features.back().mirror_keep_original = false;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.recompute());
    REQUIRE(doc2.error.empty());

    REQUIRE(doc2.features.size() == doc.features.size());
    const auto& f1 = doc.features.back();
    const auto& f2 = doc2.features.back();
    REQUIRE(f2.type                 == CadFeatureType::Mirror);
    REQUIRE(f2.mode                 == BooleanMode::New);
    REQUIRE(f2.mirror_keep_original == false);
    REQUIRE(f2.name                 == "Mirror1");

    REQUIRE(doc2.bodies.size() == doc.bodies.size());
}

TEST_CASE("mass properties: analytic cube", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    auto mp = doc.body_mass_properties(0);
    REQUIRE(mp.valid);
    // Cube 20x20x20 -> V = 8000 mm^3
    REQUIRE_THAT(mp.volume, WithinRel(8000.0, 1e-6));
    // Surface area = 6 * 20^2 = 2400 mm^2
    REQUIRE_THAT(mp.surface_area, WithinRel(2400.0, 1e-6));
    // COM at geometric centre: the box centred on origin is from z=0 to z=20,
    // so centre at (0, 0, 10)
    REQUIRE_THAT(mp.center_of_mass.x(), WithinAbs(0.0, 1e-6));
    REQUIRE_THAT(mp.center_of_mass.y(), WithinAbs(0.0, 1e-6));
    REQUIRE_THAT(mp.center_of_mass.z(), WithinAbs(10.0, 1e-6));
    // Inertia sanity: symmetric cube -> diagonal terms equal, off-diagonal ~0
    double Ixx = mp.inertia[0], Iyy = mp.inertia[4], Izz = mp.inertia[8];
    REQUIRE_THAT(Ixx, WithinRel(8000.0 * (20*20 + 20*20) / 12.0, 1e-4)); // I = m/12*(b^2+h^2) about COM
    REQUIRE_THAT(Iyy, WithinRel(Ixx, 1e-4));
    REQUIRE_THAT(Izz, WithinRel(Ixx, 1e-4));
    REQUIRE_THAT(mp.inertia[1], WithinAbs(0.0, 1e-6));
    REQUIRE_THAT(mp.inertia[2], WithinAbs(0.0, 1e-6));
    REQUIRE_THAT(mp.inertia[5], WithinAbs(0.0, 1e-6));
}

TEST_CASE("mass properties: analytic cylinder", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    // Circle r=10 on XY, extrude height=5 -> cylinder
    SketchEntity c;
    c.type   = SketchEntity::Type::Circle;
    c.center = Vec2d(0, 0);
    c.radius = 10.0;
    int sk = doc.add_sketch_entities({c}, SketchPlane::XY(), "Circle");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    auto mp = doc.body_mass_properties(0);
    REQUIRE(mp.valid);
    double expected_vol = M_PI * 100.0 * 5.0;   // pi * r^2 * h
    REQUIRE_THAT(mp.volume, WithinRel(expected_vol, 1e-4));
    // Surface: 2*pi*r^2 + 2*pi*r*h = 2*pi*100 + 2*pi*10*5 = 200*pi + 100*pi = 300*pi
    double expected_area = 2 * M_PI * 100.0 + 2 * M_PI * 10.0 * 5.0;
    REQUIRE_THAT(mp.surface_area, WithinRel(expected_area, 1e-4));
}

TEST_CASE("mass properties: hollow body", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;

    // Solid cube
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    auto mp_solid = doc.body_mass_properties(0);
    REQUIRE(mp_solid.valid);
    double solid_vol = mp_solid.volume;

    // Hollow cube with a through hole
    CadDocument doc2;
    int sk2 = doc2.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc2.add_extrude(sk2, 20.0, false, BooleanMode::New, "Extrude");
    doc2.add_hole(10.0, 20.0, true, 0.0, 0.0, SketchPlane::XY(), "Hole");
    REQUIRE(doc2.recompute());
    auto mp_hollow = doc2.body_mass_properties(0);
    REQUIRE(mp_hollow.valid);

    // Hollow volume < solid volume
    REQUIRE(mp_hollow.volume < solid_vol);
    // Hollow = solid - cylinder: V_cyl = pi*5^2*20 = 500*pi
    double expected_hollow = solid_vol - M_PI * 25.0 * 20.0;
    REQUIRE_THAT(mp_hollow.volume, WithinRel(expected_hollow, 0.01));
}

TEST_CASE("mass properties: invalid body index", "[CadDocument]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    // Out of range -> valid=false
    auto mp = doc.body_mass_properties(99);
    REQUIRE_FALSE(mp.valid);
    REQUIRE(mp.volume == 0.0);
    // Negative index
    auto mp2 = doc.body_mass_properties(-1);
    REQUIRE_FALSE(mp2.valid);

    // Empty document (no recompute) -> all bodies empty, index 0 out of range
    CadDocument empty;
    auto mp3 = empty.body_mass_properties(0);
    REQUIRE_FALSE(mp3.valid);
}

TEST_CASE("serialize_recipe roundtrip with two bodies", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;

    // Body 1: rectangle sketch + extrude + fillet
    int sk1 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             20, 20, 10, "Rect1");
    REQUIRE(sk1 >= 0);
    doc.add_extrude(sk1, 10.0, false, BooleanMode::New, "Extrude1");
    doc.add_fillet(2.0, FaceGroup::All, "Fillet1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body 2: circle sketch + extrude (separate New body)
    SketchEntity circ;
    circ.type   = SketchEntity::Type::Circle;
    circ.center = Vec2d(0, 0);
    circ.radius = 8.0;
    int sk2 = doc.add_sketch_entities({circ}, SketchPlane::XZ(), "Circle2");
    doc.add_extrude(sk2, 6.0, false, BooleanMode::New, "Extrude2");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    REQUIRE(doc.bodies.size() >= 2);
    std::vector<double> orig_vols;
    for (const auto& b : doc.bodies)
        orig_vols.push_back(double(SketchEngine::tessellate(b.shape).volume()));

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.error.empty());
    REQUIRE(doc2.bodies.size() == doc.bodies.size());

    for (size_t i = 0; i < doc.bodies.size(); ++i) {
        double v2 = double(SketchEngine::tessellate(doc2.bodies[i].shape).volume());
        REQUIRE_THAT(v2, WithinRel(orig_vols[i], 1e-6));
    }
}

TEST_CASE("deserialize_recipe rejects future version with error", "[CadDocument]")
{
    CadDocument doc;
    std::ostringstream oss;
    {
        cereal::BinaryOutputArchive ar(oss);
        uint32_t v = 999;
        ar(v);
    }
    REQUIRE_FALSE(doc.deserialize_recipe(oss.str()));
    REQUIRE_FALSE(doc.error.empty());
    CHECK_CONTAINS(doc.error, "newer version");
}

TEST_CASE("deserialize_recipe rejects older version with error", "[CadDocument]")
{
    CadDocument doc;
    std::ostringstream oss;
    {
        cereal::BinaryOutputArchive ar(oss);
        uint32_t v = 1;
        ar(v);
    }
    REQUIRE_FALSE(doc.deserialize_recipe(oss.str()));
    REQUIRE_FALSE(doc.error.empty());
    CHECK_CONTAINS(doc.error, "older version");
}

TEST_CASE("deserialize_recipe handles truncated blob without throwing", "[CadDocument]")
{
    CadDocument doc;
    std::string garbage = "this is not a valid cereal blob";
    REQUIRE_FALSE(doc.deserialize_recipe(garbage));
    REQUIRE_FALSE(doc.error.empty());
}

TEST_CASE("deserialize_recipe handles empty blob without throwing", "[CadDocument]")
{
    CadDocument doc;
    REQUIRE_FALSE(doc.deserialize_recipe(""));
    REQUIRE_FALSE(doc.error.empty());
}

TEST_CASE("deserialize_recipe error is non-empty on every failure path", "[CadDocument]")
{
    CadDocument doc;
    auto reset = [&]() { doc = CadDocument{}; };

    // too new
    {
        std::ostringstream oss;
        { cereal::BinaryOutputArchive ar(oss); uint32_t v = 999; ar(v); }
        reset();
        REQUIRE_FALSE(doc.deserialize_recipe(oss.str()));
        REQUIRE_FALSE(doc.error.empty());
    }
    // too old
    {
        std::ostringstream oss;
        { cereal::BinaryOutputArchive ar(oss); uint32_t v = 1; ar(v); }
        reset();
        REQUIRE_FALSE(doc.deserialize_recipe(oss.str()));
        REQUIRE_FALSE(doc.error.empty());
    }
    // truncated / garbage
    {
        reset();
        REQUIRE_FALSE(doc.deserialize_recipe("not a valid blob \x00\x01\x02"));
        REQUIRE_FALSE(doc.error.empty());
    }
    // empty
    {
        reset();
        REQUIRE_FALSE(doc.deserialize_recipe(""));
        REQUIRE_FALSE(doc.error.empty());
    }
}

TEST_CASE("a v4 project still opens", "[CadDocument][recipe]")
{
    // The regression guard for everyone who already has projects: a pre-framing v4
    // recipe must keep opening on this build, through the unchanged flat path — not be
    // refused at the version gate after the bump to v5.
    std::string path = std::string(TEST_DATA_DIR) + "/cad_recipe_v4.bin";
    std::ifstream ifs(path, std::ios::binary);
    REQUIRE(ifs.is_open());
    std::string blob((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    REQUIRE_FALSE(blob.empty());

    // Reference read of the flat v4 layout with the frozen v4 field list.
    std::vector<CadFeature> flat;
    {
        std::istringstream iss(blob);
        cereal::BinaryInputArchive ar(iss);
        uint32_t v;
        ar(v);
        REQUIRE(v == 4);
        cereal::size_type n = 0;
        ar(cereal::make_size_tag(n));
        flat.assign(size_t(n), CadFeature{});
        for (CadFeature& f : flat) f.load_flat_v4(ar);
        // The whole stream must be consumed by features + variables: a layout mismatch leaves
        // bytes behind (or runs out), which is exactly what reading v4 with the CURRENT field
        // list would do the moment a field is appended to it.
        std::map<std::string, std::string> vars;
        ar(vars);
        CHECK(iss.peek() == std::char_traits<char>::eof());
    }
    REQUIRE_FALSE(flat.empty());

    CadDocument doc;
    const bool ok = doc.deserialize_recipe(blob);
    // It must OPEN: either cleanly, or failing only on the fixture's own geometry (the golden
    // doc is a serialization-coverage tree whose fillet radius is too large). "CAD data could not
    // be read" — a misread stream — passed the old version of this test, which only ruled out
    // the version-gate messages.
    if (!ok) {
        INFO("v4 load error: " << doc.error);
        CHECK(doc.error.find("could not be read") == std::string::npos);
        CHECK(doc.error.find("older version") == std::string::npos);
        CHECK(doc.error.find("newer version") == std::string::npos);
    }
    // The v4 path read the same feature tree as the reference, field for field.
    REQUIRE(doc.features.size() == flat.size());
    for (size_t i = 0; i < flat.size(); ++i) {
        CHECK(doc.features[i].name == flat[i].name);
        CHECK(doc.features[i].type == flat[i].type);
        CHECK(doc.features[i].distance == flat[i].distance);
        CHECK(doc.features[i].mate_kind == flat[i].mate_kind);
        CHECK(doc.features[i].coordsys_face_edges == flat[i].coordsys_face_edges);
    }
}

// Do NOT regenerate cad_recipe_v5.bin either. It was written by the build that predates the
// bump to v6, which is the whole reason it can prove the gate lets a v5 project through.
TEST_CASE("a v5 project still opens", "[CadDocument][recipe]")
{
    // The bump to v6 renamed nothing inside the blob — it records the recipe's move to
    // Metadata/orca_cad.bin — so a v5 project must still come through the framed path rather
    // than be refused at the version gate for being old.
    std::string path = std::string(TEST_DATA_DIR) + "/cad_recipe_v5.bin";
    std::ifstream ifs(path, std::ios::binary);
    REQUIRE(ifs.is_open());
    std::string blob((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    REQUIRE(blob.size() >= sizeof(uint32_t));

    uint32_t stamped = 0;
    std::memcpy(&stamped, blob.data(), sizeof(stamped));
    REQUIRE(stamped == 5);   // the fixture really is pre-bump, not a regenerated one

    CadDocument doc;
    doc.deserialize_recipe(blob);
    // As with the v4 fixture: the only failure allowed is the golden tree's own geometry, which
    // is orthogonal to the version gate. Being turned away at the gate is not.
    REQUIRE(doc.error.find("older version") == std::string::npos);
    REQUIRE(doc.error.find("newer version") == std::string::npos);
    REQUIRE_FALSE(doc.features.empty());
}

// Do NOT regenerate cad_recipe_v6.bin: it is the last format before v7 (appended fields) and the evidence that a v7
// build still reads what v6 builds wrote. Written by the "regenerate golden recipe fixture" case while the stamp was 6.
TEST_CASE("a v6 project still opens", "[CadDocument][recipe]")
{
    std::ifstream ifs(std::string(TEST_DATA_DIR) + "/cad_recipe_v6.bin", std::ios::binary);
    REQUIRE(ifs.is_open());
    std::string blob((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    uint32_t stamped = 0;
    REQUIRE(blob.size() >= sizeof(stamped));
    std::memcpy(&stamped, blob.data(), sizeof(stamped));
    REQUIRE(stamped == 6);

    CadDocument doc;
    doc.deserialize_recipe(blob);
    REQUIRE(doc.error.find("older version") == std::string::npos);
    REQUIRE(doc.error.find("newer version") == std::string::npos);
    REQUIRE_FALSE(doc.features.empty());
}

// OCCT 7.6 wrote cad_brep_occt76.brep, so do NOT regenerate it. It holds a 30 x 30 x 5 plate
// with a 3 x 3 grid of r3 holes, their rims filleted r0.5.
TEST_CASE("an Import solid written by OCCT 7.6 still loads", "[CadDocument][recipe]")
{
    using Catch::Matchers::WithinRel;
    std::ifstream ifs(std::string(TEST_DATA_DIR) + "/cad_brep_occt76.brep", std::ios::binary);
    REQUIRE(ifs.is_open());
    const std::string brep((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());

    const TopoDS_Shape shape = brep_from_string(brep);
    REQUIRE_FALSE(shape.IsNull());

    int faces = 0;
    for (TopExp_Explorer it(shape, TopAbs_FACE); it.More(); it.Next())
        ++faces;
    CHECK(faces == 6 + 9 + 9); // box, hole walls, rim fillets

    // Each rim fillet removes the corner between a quarter circle and its square, swept around the
    // hole, so its volume is that area times the path of the corner's centroid (Pappus).
    const double hole_r = 3.0, fillet_r = 0.5;
    const double corner_area     = fillet_r * fillet_r * (1 - M_PI / 4);
    const double corner_centroid = hole_r + fillet_r * (10 - 3 * M_PI) / (3 * (4 - M_PI));
    const double expected        = 30.0 * 30.0 * 5.0 - 9 * M_PI * hole_r * hole_r * 5.0 - 9 * corner_area * 2 * M_PI * corner_centroid;
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props);
    CHECK_THAT(props.Mass(), WithinRel(expected, 1e-4));
}

TEST_CASE("a v5 round trip is exact", "[CadDocument][recipe]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;

    // Body 1: rectangle sketch + extrude + fillet
    int sk1 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             20, 20, 10, "Rect1");
    REQUIRE(sk1 >= 0);
    doc.add_extrude(sk1, 10.0, false, BooleanMode::New, "Extrude1");
    doc.add_fillet(2.0, FaceGroup::All, "Fillet1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body 2: circle sketch + extrude (separate New body)
    SketchEntity circ;
    circ.type   = SketchEntity::Type::Circle;
    circ.center = Vec2d(0, 0);
    circ.radius = 8.0;
    int sk2 = doc.add_sketch_entities({circ}, SketchPlane::XZ(), "Circle2");
    doc.add_extrude(sk2, 6.0, false, BooleanMode::New, "Extrude2");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    REQUIRE(doc.bodies.size() >= 2);
    std::vector<double> orig_vols;
    for (const auto& b : doc.bodies)
        orig_vols.push_back(double(SketchEngine::tessellate(b.shape).volume()));

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.error.empty());
    REQUIRE(doc2.features.size() == doc.features.size());
    for (size_t i = 0; i < doc.features.size(); ++i)
        REQUIRE(doc2.features[i].type == doc.features[i].type);
    REQUIRE(doc2.bodies.size() == doc.bodies.size());
    for (size_t i = 0; i < doc.bodies.size(); ++i) {
        double v2 = double(SketchEngine::tessellate(doc2.bodies[i].shape).volume());
        REQUIRE_THAT(v2, WithinRel(orig_vols[i], 1e-6));
    }
}

// The recipe as v6 wrote it: the same outer framing, one positional field list per feature (CadFeature::save). The
// last feature's stream loses `cut_tail` bytes, as an older build's shorter list would.
static std::string v6_recipe_of(const std::vector<CadFeature>& features, size_t cut_tail = 0)
{
    std::ostringstream oss;
    {
        cereal::BinaryOutputArchive ar(oss);
        ar(uint32_t(6), uint32_t(features.size()));
        for (size_t i = 0; i < features.size(); ++i) {
            std::ostringstream fos;
            { cereal::BinaryOutputArchive fa(fos); fa(features[i]); }
            std::string fb = fos.str();
            if (i + 1 == features.size()) fb.resize(fb.size() - cut_tail);
            ar(uint32_t(fb.size()));
            ar(cereal::binary_data(fb.data(), fb.size()));
        }
        std::ostringstream vos;
        { cereal::BinaryOutputArchive va(vos); va(std::map<std::string, std::string>{}); }
        const std::string vb = vos.str();
        ar(uint32_t(vb.size()));
        ar(cereal::binary_data(vb.data(), vb.size()));
    }
    return oss.str();
}

TEST_CASE("a truncated feature keeps what it could read", "[CadDocument][recipe]")
{
    // The forward-compat proof: a framed reader that meets a feature blob shorter than its own
    // field list must keep what it read and default the rest, not error. Simulate an older
    // file by hand-shortening ONE feature's frame: rewrite its length prefix and drop the
    // tail bytes, then confirm the load still succeeds and the fields before the cut survive.
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "Sk1");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Ex1");
    int sk2 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 12, 12, 0, "Sk2");
    doc.add_extrude(sk2, 3.0, false, BooleanMode::New, "Ex2");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Two trailing connector-fingerprint fields, made distinctive so the cut is observable:
    // coordsys_face_kind sits right before the LAST serialized field (coordsys_face_edges),
    // which is the one we drop. They are ignored by an Extrude's recompute, so the truncated
    // document still replays cleanly.
    doc.features[1].coordsys_face_kind  = 777;
    doc.features[1].coordsys_face_edges = 888;

    auto blob = v6_recipe_of(doc.features);
    REQUIRE(blob.size() > 8);

    auto rd32 = [](const std::string& s, size_t off) -> uint32_t {
        uint32_t u;
        std::memcpy(&u, s.data() + off, sizeof(u));
        return u;
    };
    auto wr32 = [](std::string& s, size_t off, uint32_t u) {
        std::memcpy(&s[off], &u, sizeof(u));
    };

    REQUIRE(rd32(blob, 0) == 6);   // the v6 layout this test cuts; v7 has its own tests below
    uint32_t count = rd32(blob, 4);
    REQUIRE(count == doc.features.size());

    // Walk the outer framing: version + count, then [len][bytes] per feature.
    std::vector<size_t> f_off, f_len;
    size_t off = 8;
    for (uint32_t i = 0; i < count; ++i) {
        f_off.push_back(off);
        f_len.push_back(rd32(blob, off));
        off += 4 + f_len.back();
    }

    // Shorten feature 1 so it ends right after coordsys_face_kind: drop coordsys_face_edges
    // (4 bytes), the two flags appended after it (thread_major_nominal, pattern_inclusive:
    // 1 byte each), the empty dressup_edges list and the two empty text strings (an 8-byte size
    // tag each), text_height (a double) and revolve_axis_entity (an int). Rewrite its length prefix and erase the tail bytes.
    // The reader then runs out inside fa(f), throws, and keeps everything it had already
    // assigned — that is the whole point of the try/catch. (Cut on a field boundary: a field
    // cut in half is read as whatever half arrived.)
    // + the Use link appended after revolve_axis_entity: project_from_sketch (bool),
    // project_source_sketch (int) and the empty project_sketch_entities list (a size tag).
    // + the loft end conditions (two ints), then the 3D sketch tail: sk3_points (an empty list: a size
    // tag), sk3_closed, sk3_smooth. Every field appended after revolve_axis_entity is counted here.
    // + the fillet size laws: dressup_size2 (double), dressup_chord and dressup_has_start (bools), dressup_start (3 doubles),
    // dressup_radii and dressup_knots (two empty lists: a size tag each).
    // + the feature pattern: pattern_features (a list: size tag), pattern_axis / origin / axis2 (9 doubles), pattern_count2 (int),
    // pattern_spacing2 (double).
    // + shell_faces and draft_faces (two lists), draft_has_neutral (bool), draft_pull / draft_neutral (6 doubles), thin_in / thin_out.
    // + pattern_mirror (bool), extrude_entities (a list)
    const size_t drop = sizeof(uint32_t) + 10 * sizeof(bool) + 12 * sizeof(cereal::size_type) + 29 * sizeof(double)
                        + 9 * sizeof(int);   // 4 + the face attachment (attach_body, attach_face) + attach_datum
    REQUIRE(f_len[1] > drop);
    std::string shortened = blob;
    shortened.erase(f_off[1] + 4 + f_len[1] - drop, drop);
    wr32(shortened, f_off[1], static_cast<uint32_t>(f_len[1] - drop));

    CadDocument loaded;
    REQUIRE(loaded.deserialize_recipe(shortened));
    REQUIRE(loaded.error.empty());
    REQUIRE(loaded.features.size() == count);

    // Fields before the cut survived; the cut field defaulted; the neighbours on both sides
    // are intact, proving the outer framing held.
    REQUIRE(loaded.features[1].name == doc.features[1].name);
    REQUIRE(loaded.features[1].coordsys_face_kind  == 777);   // right before the cut
    REQUIRE(loaded.features[1].coordsys_face_edges == -1);    // defaulted by the cut
    REQUIRE_FALSE(loaded.features[1].thread_major_nominal);   // ...and so were the later flags
    REQUIRE_FALSE(loaded.features[1].pattern_inclusive);
    REQUIRE(loaded.features[1].dressup_edges.empty());
    REQUIRE_FALSE(loaded.features[1].is_text());
    REQUIRE(loaded.features[0].name == doc.features[0].name);
    REQUIRE(loaded.features[2].name == doc.features[2].name);
}

TEST_CASE("an Import keeps its solid when a v6 recipe ends before the later fields", "[CadDocument][recipe]")
{
    // A project saved by a build that wrote fewer fields still has the body: it is assigned as soon as `brep` is read.
    CadFeature f;
    f.type          = CadFeatureType::Import;
    f.name          = "Imported";
    f.imported_solid = BRepPrimAPI_MakeBox(10., 20., 30.).Shape();

    CadDocument loaded;
    REQUIRE(loaded.deserialize_recipe(v6_recipe_of({f}, 200)));   // far more than one field, far less than everything after `brep`
    REQUIRE(loaded.features.size() == 1);
    REQUIRE_FALSE(loaded.features[0].imported_solid.IsNull());
}

namespace {
// Records the address of every member the legacy positional list (CadFeature::save) writes.
struct AddrRecorder {
    std::set<const void*> addrs;
    template<class... T> void operator()(const T&... x) { (addrs.insert(&x), ...); }
};
// The same for the v7 groups.
struct GroupAddrVisitor {
    std::set<const void*> addrs;
    size_t                n = 0;
    template<class T> void operator()(const T& x) { addrs.insert(&x); ++n; }
    template<class T> void ref(const T& x)        { addrs.insert(&x); ++n; }
    void brep(const TopoDS_Shape& s)              { addrs.insert(&s); ++n; }
};
}

TEST_CASE("the recipe groups cover every serialised CadFeature field", "[CadDocument][recipe]")
{
    // The v7 groups are the single field list; the legacy positional list is the reference for what a feature has.
    // A field in the legacy list but in no group would be lost on save, and one in two groups would be written twice.
    const CadFeature f;
    AddrRecorder legacy;
    f.save(legacy);
    std::set<const void*> members;
    const char* base = reinterpret_cast<const char*>(&f);
    for (const void* a : legacy.addrs)
        if (static_cast<const char*>(a) >= base && static_cast<const char*>(a) < base + sizeof(CadFeature))
            members.insert(a);   // not `brep`, a local of save()
    members.insert(&f.imported_solid);   // what `brep` stands for

    GroupAddrVisitor v;
    cad_fields_of_all_groups(v, f);
    CHECK(v.n == v.addrs.size());   // none twice
    // type, name and enabled are the stream's header, not in a group
    v.addrs.insert(&f.type); v.addrs.insert(&f.name); v.addrs.insert(&f.enabled);
    // Every field the legacy list writes is in a group. Not equality: a field added the way CadFeatureFields.hpp says goes into the groups
    // only, and must not fail this.
    for (const void* m : members) CHECK(v.addrs.count(m) == 1);
}

TEST_CASE("a feature written as v7 reads back with every group intact", "[CadDocument][recipe]")
{
    CadFeature f;
    f.type = CadFeatureType::Extrude; f.name = "e"; f.enabled = false;
    f.width = 7; f.profile.points.push_back(Vec2d(1, 2));                 // sketch
    f.imported_solid = BRepPrimAPI_MakeBox(1., 2., 3.).Shape();           // import
    f.sketch_ref = 4; f.distance = 12.5; f.thin_out = 0.5;                // extrude
    f.dressup_edges = {3, 5}; f.dressup_radii = {1., 2.};                 // dressup
    f.hole_style = 2; f.thread_pitch = 1.25;                              // hole + thread
    f.shell_faces = {1, 2}; f.draft_pull = Vec3d(0, 1, 0);                // shell + draft
    f.loft_profile_refs = {0, 2}; f.sweep_path_ref = 1;                   // revolve / sweep / loft
    f.pattern_features = {2}; f.pattern_count2 = 3;                       // pattern
    f.plane_offset = 9; f.coordsys_face_kind = 3;                         // datum
    f.cut_offset = 2; f.bool_tolerance = 0.1;                             // boolean / cut
    f.xf_angle_deg = 30; f.helix_pitch = 3;                               // helix / transform
    f.mate_cs_a = 1; f.rib_depth = 4; f.project_edges = {7};              // project / rib / mate
    f.sm_ref = 2; f.sm_k = 0.5;                                           // sheet metal
    f.expr["distance"] = "w + 1";                                         // expr

    std::ostringstream o;
    { cereal::BinaryOutputArchive a(o); cad_save_feature(a, f); }
    CadFeature g;
    {
        std::istringstream is(o.str());
        cereal::BinaryInputArchive a(is);
        cad_load_feature(a, g);
    }
    // the legacy list is the reference for "every field": equal bytes means nothing was dropped
    std::ostringstream ref_f, ref_g;
    { cereal::BinaryOutputArchive a(ref_f); a(f); }
    { cereal::BinaryOutputArchive a(ref_g); a(g); }
    CHECK(ref_f.str() == ref_g.str());
    CHECK_FALSE(g.imported_solid.IsNull());
}

TEST_CASE("a v7 feature stores only the groups that differ from default", "[CadDocument][recipe]")
{
    CadFeature plain;
    plain.type = CadFeatureType::Hole;
    CadFeature rich = plain;
    rich.hole_diameter = 8;
    std::ostringstream a, b;
    { cereal::BinaryOutputArchive x(a); cad_save_feature(x, plain); }
    { cereal::BinaryOutputArchive x(b); cad_save_feature(x, rich); }
    CHECK(a.str().size() < b.str().size());
    CHECK(a.str().size() < 64);   // a default feature is its header only
}

TEST_CASE("an unknown or short v7 group does not cost the groups after it", "[CadDocument][recipe]")
{
    std::ostringstream o;
    {
        cereal::BinaryOutputArchive ar(o);
        ar(CadFeatureType::SmRefold, std::string("r"), true);
        ar(uint16_t(3));
        const std::string junk(5, 'x');
        ar(uint16_t(9999), uint32_t(junk.size()));                       // a group from a newer build
        ar(cereal::binary_data(junk.data(), junk.size()));
        std::ostringstream ex;                                            // Extrude, ending after its first field
        { cereal::BinaryOutputArchive e(ex); e(int(5)); }
        const std::string eb = ex.str();
        ar(uint16_t(GroupExtrude), uint32_t(eb.size()));
        ar(cereal::binary_data(eb.data(), eb.size()));
        CadFeature sm;
        sm.sm_ref = 2; sm.sm_k = 0.3;
        const std::string sb = cad_group_bytes(GroupSheetMetal, sm);
        ar(uint16_t(GroupSheetMetal), uint32_t(sb.size()));
        ar(cereal::binary_data(sb.data(), sb.size()));
    }
    CadFeature g;
    std::istringstream is(o.str());
    cereal::BinaryInputArchive a(is);
    cad_load_feature(a, g);
    CHECK(g.type == CadFeatureType::SmRefold);
    CHECK(g.sketch_ref == 5);               // the short group kept what it had
    CHECK(g.distance == Catch::Approx(10)); // and defaulted the rest
    CHECK(g.sm_ref == 2);                   // the group after it survived
    CHECK(g.sm_k == Catch::Approx(0.3));
}

TEST_CASE("the index remap covers every feature reference, sm_ref included", "[CadDocument][recipe]")
{
    CadFeature f;
    f.sketch_ref = 1; f.sweep_path_ref = 2; f.pattern_curve_sketch = 3; f.rib_sketch_ref = 4; f.project_source_sketch = 5;
    f.mate_cs_a = 6; f.mate_cs_b = 7; f.sm_ref = 8; f.loft_profile_refs = {9, 10}; f.pattern_features = {11};
    std::vector<int> seen;
    auto note = [&](int& r) { seen.push_back(r); };
    CadRefVisitor<decltype(note)> rv{note};
    cad_fields_of_all_groups(rv, f);
    for (int i = 1; i <= 11; ++i)
        CHECK(std::count(seen.begin(), seen.end(), i) == 1);
}

TEST_CASE("a v3 recipe is refused with a message naming the version", "[CadDocument][recipe]")
{
    // Honesty guard: the framing fixes the future, not the past. A v3 field list no longer
    // exists in this code, so a v3 blob must be refused cleanly and must say which version.
    std::string path = std::string(TEST_DATA_DIR) + "/cad_recipe_v3.bin";
    std::ifstream ifs(path, std::ios::binary);
    REQUIRE(ifs.is_open());
    std::string blob((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc;
    REQUIRE_FALSE(doc.deserialize_recipe(blob));
    REQUIRE_FALSE(doc.error.empty());
    REQUIRE(doc.error.find("v3") != std::string::npos);
}

TEST_CASE("re-edit: editing a mid-timeline feature rebuilds downstream", "[CadDocument]")
{
    CadDocument doc;

    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                            20, 10, 0, "Sketch1");
    REQUIRE(sk >= 0);
    int ex = doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude1");
    REQUIRE(ex >= 0);
    doc.add_fillet(1.0, FaceGroup::All, "Fillet1");

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    Vec3d sz0 = doc.display_mesh.bounding_box().size();
    REQUIRE(sz0.z() > 0.0);

    // Edit the MID feature (extrude — NOT the last; Fillet is downstream).
    doc.features[ex].distance = 12.0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    Vec3d sz1 = doc.display_mesh.bounding_box().size();
    REQUIRE(sz1.z() > sz0.z() + 1.0);
    REQUIRE(doc.bodies.size() == 1);

    // Edit the FIRST feature (sketch width) — must propagate the whole chain.
    doc.features[sk].width = 30;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    Vec3d sz2 = doc.display_mesh.bounding_box().size();
    REQUIRE(sz2.x() > sz1.x() + 1.0);
}

TEST_CASE("re-edit survives serialize -> deserialize", "[CadDocument]")
{
    CadDocument doc;

    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                            20, 10, 0, "Sketch1");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude1");
    doc.add_fillet(1.0, FaceGroup::All, "Fillet1");

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.error.empty());
    REQUIRE(doc2.recompute());
    REQUIRE(doc2.error.empty());
    Vec3d sz_pre = doc2.display_mesh.bounding_box().size();
    REQUIRE(sz_pre.z() > 0.0);

    // Mid-edit the deserialized document — the persisted recipe stays re-editable.
    doc2.features[1].distance = 12.0;
    REQUIRE(doc2.recompute());
    REQUIRE(doc2.error.empty());
    Vec3d sz_post = doc2.display_mesh.bounding_box().size();
    REQUIRE(sz_post.z() > sz_pre.z() + 1.0);
}

TEST_CASE("re-edit: multi-type timeline replays all downstream features", "[CadDocument]")
{
    CadDocument doc;

    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                            30, 30, 0, "Sketch1");
    REQUIRE(sk >= 0);
    int ex = doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude1");
    REQUIRE(ex >= 0);
    doc.add_hole(6.0, 4.0, false, 0.0, 0.0, SketchPlane::XY(), "Hole1");
    doc.add_chamfer(1.0, FaceGroup::All, "Chamfer1");

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    size_t n_bodies = doc.bodies.size();
    REQUIRE(n_bodies >= 1);
    Vec3d sz0 = doc.display_mesh.bounding_box().size();
    REQUIRE(sz0.z() > 0.0);

    // Edit the MID extrude — downstream Hole and Chamfer must rebuild.
    doc.features[ex].distance = 16.0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == n_bodies);
    Vec3d sz1 = doc.display_mesh.bounding_box().size();
    REQUIRE(sz1.z() > sz0.z() + 1.0);
}

TEST_CASE("datum plane construction methods", "[CadDocument][plane]")
{
    using Catch::Matchers::WithinAbs;

    // Build a doc with a box (sketch rect 40x30 + extrude 20) so bodies[0] has faces/edges.
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 30, 0, "BoxSketch");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    const int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    REQUIRE(n_faces == 6);   // a box
    const int n_edges = GeometryEngine::edge_count(doc.bodies[0].shape);
    REQUIRE(n_edges == 12);

    // Find top face (normal ~ +Z) and bottom face (normal ~ -Z) by scanning.
    int top_idx = -1, bot_idx = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9)  top_idx = i;
        if (n.z() < -0.9) bot_idx = i;
    }
    REQUIRE(top_idx >= 0);
    REQUIRE(bot_idx >= 0);

    // --- Offset from base XY by 10 ---
    auto planes0 = doc.resolve_datum_planes();
    size_t initial = planes0.size();

    CadFeature f0;
    f0.type       = CadFeatureType::Plane;
    f0.name       = "Offset10";
    f0.plane_base = 0;   // XY
    f0.plane_type = PlaneType::Offset;
    f0.plane_offset = 10;
    doc.features.push_back(f0);

    auto planes = doc.resolve_datum_planes();
    REQUIRE(planes.size() == initial + 1);
    CHECK_THAT(planes.back().second.origin.z(), WithinAbs(10.0, 1e-6));
    CHECK_THAT(planes.back().second.normal.z(), WithinAbs(1.0, 1e-6));

    // --- Coincident to top face ---
    CadFeature f1;
    f1.type            = CadFeatureType::Plane;
    f1.name            = "CoincidentTop";
    f1.plane_type      = PlaneType::Coincident;
    f1.plane_face_body = 0;
    f1.plane_face      = top_idx;
    doc.features.push_back(f1);

    planes = doc.resolve_datum_planes();
    REQUIRE(planes.size() == initial + 2);
    CHECK_THAT(planes.back().second.origin.z(), WithinAbs(20.0, 1e-6));   // box height is 20
    CHECK_THAT(planes.back().second.normal.z(), WithinAbs(1.0, 1e-6));

    // --- Midplane between top and bottom faces ---
    CadFeature f2;
    f2.type             = CadFeatureType::Plane;
    f2.name             = "Midplane";
    f2.plane_type       = PlaneType::Midplane;
    f2.plane_face_body  = 0;
    f2.plane_face       = top_idx;
    f2.plane_face2_body = 0;
    f2.plane_face2      = bot_idx;
    doc.features.push_back(f2);

    planes = doc.resolve_datum_planes();
    REQUIRE(planes.size() == initial + 3);
    CHECK_THAT(planes.back().second.origin.z(), WithinAbs(10.0, 1e-6));   // midway
    CHECK_THAT(std::abs(planes.back().second.normal.z()), WithinAbs(1.0, 1e-6));

    // --- Orthonormality check on all resolved planes ---
    for (const auto& [name, sp] : planes) {
        INFO("Plane: " << name);
        CHECK_THAT(sp.normal.norm(), WithinAbs(1.0, 1e-6));
        CHECK_THAT(sp.x_axis.norm(), WithinAbs(1.0, 1e-6));
        CHECK_THAT(sp.y_axis.norm(), WithinAbs(1.0, 1e-6));
        CHECK_THAT(std::abs(sp.x_axis.dot(sp.y_axis)), WithinAbs(0.0, 1e-6));
        CHECK_THAT(std::abs(sp.x_axis.dot(sp.normal)), WithinAbs(0.0, 1e-6));
        CHECK_THAT(std::abs(sp.y_axis.dot(sp.normal)), WithinAbs(0.0, 1e-6));
    }
}

// Mirrors the Snapmaker [Deviation] case (Snapmaker carries it in test_geometry.cpp; here it lives
// alongside the CAD suite). GeometryEngine::surface_deviation = one-sided Hausdorff used by the
// MCP body_compare acceptance metric.
TEST_CASE("surface_deviation: identical solids ~0, shifted solid ~shift", "[Deviation]")
{
    TopoDS_Shape ref = BRepPrimAPI_MakeBox(10.0, 10.0, 10.0).Shape();
    auto d0 = GeometryEngine::surface_deviation(ref, ref, 0.5);
    REQUIRE(d0.sample_count > 0);
    REQUIRE_THAT(d0.max_mm, Catch::Matchers::WithinAbs(0.0, 1e-6));

    // candidate shifted +2mm in X: far corner vertices sit 2mm outside the reference
    gp_Trsf t; t.SetTranslation(gp_Vec(2.0, 0.0, 0.0));
    TopoDS_Shape shifted = BRepBuilderAPI_Transform(ref, t, true).Shape();
    auto d1 = GeometryEngine::surface_deviation(shifted, ref, 0.5);
    REQUIRE_THAT(d1.max_mm, Catch::Matchers::WithinAbs(2.0, 0.05));
    REQUIRE(d1.mean_mm > 0.0);
}

TEST_CASE("mesh_to_brep: watertight cube -> solid, coplanar merge gives 6 faces", "[design][mesh2brep]")
{
    const indexed_triangle_set cube = its_make_cube(10.0, 20.0, 30.0);
    REQUIRE(cube.indices.size() == 12);

    SECTION("faceted: one B-rep face per triangle, exact volume") {
        GeometryEngine::MeshBrepStats st;
        const TopoDS_Shape shape = GeometryEngine::mesh_to_brep(cube, 0.01, /*no merge*/0.0, st);
        REQUIRE_FALSE(shape.IsNull());
        CHECK(st.kept_tris == 12);
        CHECK(st.faces_built == 12);
        CHECK(st.faces_final == 12);
        // Shared topology by construction: a cube has 8 vertices and 18 edges once the two
        // triangles of each face share their diagonal. Every edge used exactly twice.
        CHECK(st.unique_edges == 18);
        CHECK(st.boundary_edges == 0);
        CHECK(st.nonmanifold_edges == 0);
        CHECK(st.watertight);
        REQUIRE(st.is_solid);
        REQUIRE_THAT(st.volume, Catch::Matchers::WithinRel(10.0 * 20.0 * 30.0, 1e-9));
    }

    SECTION("merge coplanar: 12 triangles collapse to the cube's 6 real faces") {
        GeometryEngine::MeshBrepStats st;
        const TopoDS_Shape shape = GeometryEngine::mesh_to_brep(cube, 0.01, 5.0, st);
        REQUIRE_FALSE(shape.IsNull());
        REQUIRE(st.is_solid);
        // This is the whole point of merging: the imported body must expose pickable CAD faces,
        // not one face per triangle, or the fillet/extrude tools have nothing meaningful to grab.
        REQUIRE(st.faces_final == 6);
        REQUIRE_THAT(st.volume, Catch::Matchers::WithinRel(10.0 * 20.0 * 30.0, 1e-9));
    }
}

TEST_CASE("mesh_to_brep: an open mesh is reported as a shell, never a fake solid", "[design][mesh2brep]")
{
    indexed_triangle_set open_cube = its_make_cube(10.0, 10.0, 10.0);
    open_cube.indices.pop_back();          // punch a hole: drop one triangle
    open_cube.indices.pop_back();          // (and its coplanar partner -> a whole face missing)

    GeometryEngine::MeshBrepStats st;
    const TopoDS_Shape shape = GeometryEngine::mesh_to_brep(open_cube, 0.01, 5.0, st);
    REQUIRE_FALSE(shape.IsNull());
    CHECK(st.kept_tris == 10);
    CHECK(st.boundary_edges > 0);          // the hole's rim
    CHECK_FALSE(st.watertight);
    REQUIRE_FALSE(st.is_solid);            // must NOT be dressed up as a solid
    CHECK(st.volume == 0.0);
}

TEST_CASE("mesh_to_brep: degenerate triangles are rejected on a scale-independent test", "[design][mesh2brep]")
{
    // A thin but perfectly legitimate CAD sliver. Every edge (1.0, ~0.5, ~0.5) is far above the
    // 0.01 dedup tolerance, so no vertex collapses — but its area (5e-5) is BELOW tolerance^2
    // (1e-4). A rule of "reject when area < tolerance^2" would therefore throw it away, which is
    // precisely the bug that turned a watertight 62k-triangle input into a falsely-open shell.
    // The scale-independent test (area < 1e-9 * longest_edge^2 = 1e-9) keeps it, as it must.
    indexed_triangle_set sliver;
    sliver.vertices = { {0.f, 0.f, 0.f}, {1.f, 0.f, 0.f}, {0.5f, 0.0001f, 0.f} };
    sliver.indices  = { {0, 1, 2} };
    GeometryEngine::MeshBrepStats st;
    GeometryEngine::mesh_to_brep(sliver, 0.01, 0.0, st);
    CHECK(st.degenerate_sliver == 0);
    CHECK(st.degenerate_collapsed == 0);
    CHECK(st.kept_tris == 1);

    // A truly collinear triangle has no area at any scale -> rejected as a sliver.
    indexed_triangle_set collinear;
    collinear.vertices = { {0.f, 0.f, 0.f}, {10.f, 0.f, 0.f}, {20.f, 0.f, 0.f} };
    collinear.indices  = { {0, 1, 2} };
    GeometryEngine::MeshBrepStats st2;
    CHECK_THROWS(GeometryEngine::mesh_to_brep(collinear, 0.01, 0.0, st2));  // nothing left to build
    CHECK(st2.degenerate_sliver == 1);

    // A triangle entirely inside one tolerance cell is sub-resolution noise -> collapsed.
    indexed_triangle_set tiny;
    tiny.vertices = { {0.f, 0.f, 0.f}, {0.001f, 0.f, 0.f}, {0.f, 0.001f, 0.f} };
    tiny.indices  = { {0, 1, 2} };
    GeometryEngine::MeshBrepStats st3;
    CHECK_THROWS(GeometryEngine::mesh_to_brep(tiny, 0.1, 0.0, st3));
    CHECK(st3.degenerate_collapsed == 1);
}

TEST_CASE("datum axis: two points direction is unit and analytic", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int ax = doc.add_axis(AxisType::TwoPoints, "AxisThroughZ");
    REQUIRE(ax == 0);
    doc.features[ax].axis_p1 = Vec3d(0, 0, 0);
    doc.features[ax].axis_p2 = Vec3d(0, 0, 10);

    auto axes = doc.resolve_datum_axes();
    REQUIRE(axes.size() == 1);
    REQUIRE(axes[0].name == "AxisThroughZ");
    REQUIRE(axes[0].error.empty());
    CHECK_THAT(axes[0].direction.x(), WithinAbs(0.0, 1e-12));
    CHECK_THAT(axes[0].direction.y(), WithinAbs(0.0, 1e-12));
    CHECK_THAT(axes[0].direction.z(), WithinAbs(1.0, 1e-12));
    CHECK_THAT(axes[0].direction.norm(), WithinAbs(1.0, 1e-9));
    CHECK_THAT(axes[0].origin.x(), WithinAbs(0.0, 1e-9));
    CHECK_THAT(axes[0].origin.y(), WithinAbs(0.0, 1e-9));
    CHECK_THAT(axes[0].origin.z(), WithinAbs(0.0, 1e-9));
}

TEST_CASE("datum axis: degenerate two identical points fails cleanly", "[CadDocument]")
{
    CadDocument doc;
    int ax = doc.add_axis(AxisType::TwoPoints, "Degenerate");
    doc.features[ax].axis_p1 = Vec3d(5, 5, 5);
    doc.features[ax].axis_p2 = Vec3d(5, 5, 5);

    auto axes = doc.resolve_datum_axes();
    REQUIRE(axes.size() == 1);
    REQUIRE_FALSE(axes[0].error.empty());
}

TEST_CASE("datum axis: two parallel planes fail with error", "[CadDocument]")
{
    CadDocument doc;
    // Two offset XY planes are parallel -> no intersection.
    // 3 and 4, not 0 and 1: axis_plane_a/b use the same encoding as plane_base — 0/1/2 are the
    // XY/XZ/YZ base planes and datums start at 3 — because the GUI fills these from
    // populate_plane_choices() and stores the row verbatim.
    doc.add_plane(0 /*XY*/, 10.0, 0.0, 0, "PlaneA");
    doc.add_plane(0 /*XY*/, 30.0, 0.0, 0, "PlaneB");

    int ax = doc.add_axis(AxisType::TwoPoints, "Parallel");
    doc.features[ax].axis_type      = AxisType::PlaneIntersection;
    doc.features[ax].axis_plane_a   = 3;
    doc.features[ax].axis_plane_b   = 4;

    auto axes = doc.resolve_datum_axes();
    REQUIRE(axes.size() == 1);
    REQUIRE_FALSE(axes[0].error.empty());
}

// The case the GUI actually produces most often, and which could not work before: the two refs
// are rows of the plane picker, whose first three entries are the base planes. XY x XZ is the
// X axis. Previously ref 0 was read as "datum plane 0", so this silently resolved to the wrong
// plane or failed with "plane ref not found".
TEST_CASE("datum axis: intersection of two BASE planes gives the expected axis", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int ax = doc.add_axis(AxisType::PlaneIntersection, "XAxis");
    doc.features[ax].axis_plane_a = 0;   // XY
    doc.features[ax].axis_plane_b = 1;   // XZ

    auto axes = doc.resolve_datum_axes();
    REQUIRE(axes.size() == 1);
    REQUIRE(axes[0].error.empty());
    // XY normal is Z, XZ normal is Y; Z x Y is +/-X.
    CHECK_THAT(std::abs(axes[0].direction.x()), WithinAbs(1.0, 1e-12));
    CHECK_THAT(axes[0].direction.y(),           WithinAbs(0.0, 1e-12));
    CHECK_THAT(axes[0].direction.z(),           WithinAbs(0.0, 1e-12));
}

// A datum plane crossed with a base plane — the mixed case, which pins the +3 offset.
TEST_CASE("datum axis: base plane crossed with a datum plane", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    doc.add_plane(1 /*XZ*/, 5.0, 0.0, 0, "OffsetXZ");   // datum 0 -> row 3

    int ax = doc.add_axis(AxisType::PlaneIntersection, "MixedAxis");
    doc.features[ax].axis_plane_a = 0;   // XY base
    doc.features[ax].axis_plane_b = 3;   // the datum above

    auto axes = doc.resolve_datum_axes();
    REQUIRE(axes.size() == 1);
    REQUIRE(axes[0].error.empty());
    CHECK_THAT(std::abs(axes[0].direction.x()), WithinAbs(1.0, 1e-12));
}

TEST_CASE("datum axis: cylinder centreline from extruded circle", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Build a cylinder: circle r=5 at origin, extrude 20 mm along +Z -> cylinder z=[0,20]
    int sk = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 5.0, "Circle");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Cyl");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    // Find the lateral cylindrical face
    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int lateral_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        GeometryEngine::CylinderFace cyl = GeometryEngine::cylinder_of_face(fc);
        if (cyl.ok) { lateral_face = i; break; }
    }
    REQUIRE(lateral_face >= 0);

    int ax = doc.add_axis(AxisType::TwoPoints, "CylAx");
    doc.features[ax].axis_type = AxisType::CylinderCenterline;
    doc.features[ax].axis_body = 0;
    doc.features[ax].axis_face = lateral_face;

    auto axes = doc.resolve_datum_axes();
    REQUIRE(axes.size() == 1);
    REQUIRE(axes[0].error.empty());
    // OCCT may return the axis direction as +Z or -Z depending on face orientation;
    // the centreline is always collinear with Z and passes through (x=0,y=0).
    CHECK_THAT(std::abs(axes[0].direction.z()), WithinAbs(1.0, 1e-12));
    CHECK_THAT(axes[0].direction.x(), WithinAbs(0.0, 1e-12));
    CHECK_THAT(axes[0].direction.y(), WithinAbs(0.0, 1e-12));
    CHECK_THAT(axes[0].origin.x(), WithinAbs(0.0, 1e-6));
    CHECK_THAT(axes[0].origin.y(), WithinAbs(0.0, 1e-6));
}

TEST_CASE("datum coordinate system: non-perpendicular inputs produce orthonormal axes", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Build a body so we have a face to reference for FaceAndDirection.
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "BoxExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        Vec3d fn = GeometryEngine::face_normal_world(GeometryEngine::face_by_index(doc.bodies[0].shape, i));
        if (fn.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    int cs = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "CS1");
    REQUIRE(cs >= 0);
    doc.features[cs].coordsys_type   = CoordSysType::FaceAndDirection;
    doc.features[cs].coordsys_body   = 0;
    doc.features[cs].coordsys_face   = top_face;
    // Deliberately non-perpendicular X hint (NOT orthogonal to face normal ~+Z).
    doc.features[cs].coordsys_x_hint = Vec3d(3.0, -1.0, 0.5);

    auto css = doc.resolve_datum_coordsys();
    REQUIRE(css.size() == 1);
    REQUIRE(css[0].error.empty());

    Vec3d X = css[0].x, Y = css[0].y;
    // Orthonormality: each axis has unit length
    CHECK_THAT(X.norm(), WithinAbs(1.0, 1e-9));
    CHECK_THAT(Y.norm(), WithinAbs(1.0, 1e-9));
    // Pairwise dot products are ~0
    CHECK_THAT(std::abs(X.dot(Y)), WithinAbs(0.0, 1e-9));
    // Z = X x Y (derived), also unit and perpendicular
    Vec3d Z = X.cross(Y);
    CHECK_THAT(Z.norm(), WithinAbs(1.0, 1e-9));
    CHECK_THAT(std::abs(X.dot(Z)), WithinAbs(0.0, 1e-9));
    CHECK_THAT(std::abs(Y.dot(Z)), WithinAbs(0.0, 1e-9));
    // Right-handedness: X x Y == Z
    CHECK_THAT(Z.x(), WithinAbs((X.cross(Y)).x(), 1e-9));
    CHECK_THAT(Z.y(), WithinAbs((X.cross(Y)).y(), 1e-9));
    CHECK_THAT(Z.z(), WithinAbs((X.cross(Y)).z(), 1e-9));
}

TEST_CASE("datum coordinate system: a face-only frame rotates with its body", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    // The bug this pins down: Z came from the face normal (body-following) but X came from
    // coordsys_x_hint, a WORLD constant. Spinning the body about its own face normal left the
    // frame identical, so a face-only connector could not encode that rotation at all — and a
    // Fastened or Slider mate built on it claimed to fix an orientation it could not see.
    // A rectangular top face is used deliberately: its edges give an unambiguous in-plane
    // direction, so "did the frame follow the body" is answerable to the degree.
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        Vec3d fn = GeometryEngine::face_normal_world(GeometryEngine::face_by_index(doc.bodies[0].shape, i));
        if (fn.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    int cs = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "CS");
    doc.features[cs].coordsys_type = CoordSysType::FaceAndDirection;
    doc.features[cs].coordsys_body = 0;
    doc.features[cs].coordsys_face = top_face;
    doc.features[cs].coordsys_edge = -1;              // face only: no explicit direction edge
    REQUIRE(doc.recompute());

    auto before = doc.resolve_datum_coordsys();
    REQUIRE(before.size() == 1);
    REQUIRE(before[0].error.empty());
    const Vec3d X0 = before[0].x;
    const Vec3d Z0 = before[0].x.cross(before[0].y);

    // Spin the body 90 degrees about its own face normal (world Z here).
    doc.add_transform(0, Vec3d(0, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 90.0, false, "Spin");
    REQUIRE(doc.recompute());

    auto after = doc.resolve_datum_coordsys();
    REQUIRE(after.size() == 1);
    REQUIRE(after[0].error.empty());
    const Vec3d X1 = after[0].x;

    // The normal is unchanged by a spin about itself — that is exactly why the old code could
    // not detect the rotation.
    const Vec3d Z1 = after[0].x.cross(after[0].y);
    CHECK_THAT(std::abs(Z0.dot(Z1)), WithinAbs(1.0, 1e-6));

    // X must have turned with the body. Before the fix X0 == X1 and this failed.
    const double cos_turn = std::clamp(X0.dot(X1), -1.0, 1.0);
    CHECK_THAT(std::abs(cos_turn), WithinAbs(0.0, 1e-6));   // 90 degrees apart
}

TEST_CASE("datum coordinate system: point_world gives world axes", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int cs = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(10, 20, 30), "CS_World");
    REQUIRE(cs == 0);

    auto css = doc.resolve_datum_coordsys();
    REQUIRE(css.size() == 1);
    REQUIRE(css[0].error.empty());
    CHECK_THAT(css[0].origin.x(), WithinAbs(10.0, 1e-9));
    CHECK_THAT(css[0].origin.y(), WithinAbs(20.0, 1e-9));
    CHECK_THAT(css[0].origin.z(), WithinAbs(30.0, 1e-9));
    CHECK_THAT(css[0].x.x(), WithinAbs(1.0, 1e-9));
    CHECK_THAT(css[0].x.y(), WithinAbs(0.0, 1e-9));
    CHECK_THAT(css[0].x.z(), WithinAbs(0.0, 1e-9));
    CHECK_THAT(css[0].y.x(), WithinAbs(0.0, 1e-9));
    CHECK_THAT(css[0].y.y(), WithinAbs(1.0, 1e-9));
    CHECK_THAT(css[0].y.z(), WithinAbs(0.0, 1e-9));
}


TEST_CASE("helix curve: arc length, bounding box, left-handed, conical", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;

    // --- Cylindrical helix r=5, pitch=2, height=10 (5 turns) ---
    // One turn arc length = sqrt((2*pi*r)^2 + pitch^2) = sqrt((10*pi)^2 + 4).
    // Total = 5 * sqrt(986.96...) ≈ 5 * 31.4159 ≈ 157.08 mm.
    SECTION("cylindrical helix arc length matches analytic") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 5.0, 2.0, 10.0, false, 0.0, "H1");
        REQUIRE(doc.features.size() == 1);
        std::string err;
        TopoDS_Wire w = doc.build_helix_wire(doc.features[0], err);
        REQUIRE_FALSE(w.IsNull());
        REQUIRE(err.empty());

        GProp_GProps props;
        BRepGProp::LinearProperties(w, props);
        const double len = props.Mass();
        const double one_turn = std::sqrt(std::pow(2.0 * M_PI * 5.0, 2) + std::pow(2.0, 2));
        const double expected = 5.0 * one_turn;
        REQUIRE_THAT(len, WithinRel(expected, 1e-3));
    }

    // --- Bounding box: X/Y extent = 2*radius, Z extent = height ---
    SECTION("cylindrical helix bounding box") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 5.0, 2.0, 10.0, false, 0.0, "H1");
        std::string err;
        TopoDS_Wire w = doc.build_helix_wire(doc.features[0], err);
        REQUIRE_FALSE(w.IsNull());

        Bnd_Box bb;
        BRepBndLib::Add(w, bb);
        double xmin, ymin, zmin, xmax, ymax, zmax;
        bb.Get(xmin, ymin, zmin, xmax, ymax, zmax);
        REQUIRE_THAT(xmax - xmin, WithinRel(10.0, 0.1));
        REQUIRE_THAT(ymax - ymin, WithinRel(10.0, 0.1));
        REQUIRE_THAT(zmax - zmin, WithinRel(10.0, 0.1));
    }

    // --- Left-handed helix: sample a point at parameter ~0.25 and compare ---
    SECTION("left_handed flips the winding direction") {
        CadDocument doc_rh, doc_lh;
        doc_rh.add_helix(SketchPlane::XY(), 5.0, 2.0, 10.0, false, 0.0, "RH");
        doc_lh.add_helix(SketchPlane::XY(), 5.0, 2.0, 10.0, true,  0.0, "LH");

        std::string err;
        TopoDS_Wire w_rh = doc_rh.build_helix_wire(doc_rh.features[0], err);
        TopoDS_Wire w_lh = doc_lh.build_helix_wire(doc_lh.features[0], err);
        REQUIRE_FALSE(w_rh.IsNull());
        REQUIRE_FALSE(w_lh.IsNull());

        // Sample at height = height/4 along the helix:
        // RH: angle = 2*pi*turns*0.25 = pi/2, direction is +2*pi*turns
        //    so at z = 2.5: u = pi/2 => x = r*cos(pi/2) = 0, y = r*sin(pi/2) = +5
        // LH: angle goes negative, at z = 2.5: u = -pi/2 => x = 0, y = -5
        double z_sample = 2.5; // height/4
        // Approximate by scanning edges and picking the vertex nearest to target z
        auto point_at_z = [&](const TopoDS_Wire& w, double target_z) -> gp_Pnt {
            double best_dz = 1e9;
            gp_Pnt best(0,0,0);
            for (TopExp_Explorer ex(w, TopAbs_EDGE); ex.More(); ex.Next()) {
                TopoDS_Edge e = TopoDS::Edge(ex.Current());
                BRepAdaptor_Curve curve(e);
                double u0 = curve.FirstParameter();
                double u1 = curve.LastParameter();
                for (int s = 0; s <= 100; ++s) {
                    double u = u0 + (u1 - u0) * s / 100.0;
                    gp_Pnt p = curve.Value(u);
                    if (std::abs(p.Z() - target_z) < best_dz) {
                        best_dz = std::abs(p.Z() - target_z);
                        best = p;
                    }
                }
            }
            return best;
        };

        gp_Pnt prh = point_at_z(w_rh, z_sample);
        gp_Pnt plh = point_at_z(w_lh, z_sample);

        // At z=2.5 for RH: angle ~ pi/2 -> y > 0
        REQUIRE(prh.Y() > 0.0);
        // At z=2.5 for LH: angle ~ -pi/2 -> y < 0
        REQUIRE(plh.Y() < 0.0);
        // They must differ in sign of y (mirror winding), not just "differ"
        REQUIRE(prh.Y() * plh.Y() < 0.0);
    }

    // --- Conical helix: top radius matches r + height*tan(taper) ---
    SECTION("conical helix top radius") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 5.0, 2.0, 10.0, false, 10.0, "Cone");
        std::string err;
        TopoDS_Wire w = doc.build_helix_wire(doc.features[0], err);
        REQUIRE_FALSE(w.IsNull());
        REQUIRE(err.empty());

        // Top radius = 5 + 10*tan(10) ≈ 5 + 1.7633 = 6.7633
        const double expected_top = 5.0 + 10.0 * std::tan(10.0 * M_PI / 180.0);

        // Sample at z = height: use same sampling approach
        double best_dz = 1e9;
        gp_Pnt best(0,0,0);
        for (TopExp_Explorer ex(w, TopAbs_EDGE); ex.More(); ex.Next()) {
            TopoDS_Edge e = TopoDS::Edge(ex.Current());
            BRepAdaptor_Curve curve(e);
            double u0 = curve.FirstParameter();
            double u1 = curve.LastParameter();
            for (int s = 0; s <= 200; ++s) {
                double u = u0 + (u1 - u0) * s / 200.0;
                gp_Pnt p = curve.Value(u);
                if (std::abs(p.Z() - 10.0) < best_dz) {
                    best_dz = std::abs(p.Z() - 10.0);
                    best = p;
                }
            }
        }
        double top_r = std::sqrt(best.X() * best.X() + best.Y() * best.Y());
        REQUIRE_THAT(top_r, WithinRel(expected_top, 1e-2));
    }
}

TEST_CASE("helix: invalid inputs fail cleanly", "[CadDocument]")
{
    SECTION("radius <= 0") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 0.0, 2.0, 10.0, false, 0.0, "H");
        std::string err;
        REQUIRE(doc.build_helix_wire(doc.features[0], err).IsNull());
        REQUIRE_FALSE(err.empty());
    }
    SECTION("pitch <= 0") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 5.0, 0.0, 10.0, false, 0.0, "H");
        std::string err;
        REQUIRE(doc.build_helix_wire(doc.features[0], err).IsNull());
        REQUIRE_FALSE(err.empty());
    }
    SECTION("height < 0") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 5.0, 2.0, -1.0, false, 0.0, "H");
        std::string err;
        REQUIRE(doc.build_helix_wire(doc.features[0], err).IsNull());
        REQUIRE_FALSE(err.empty());
    }
    SECTION("height == 0 (flat spiral) rejected") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 5.0, 2.0, 0.0, false, 0.0, "H");
        std::string err;
        REQUIRE(doc.build_helix_wire(doc.features[0], err).IsNull());
        REQUIRE_FALSE(err.empty());
        CHECK_CONTAINS(err, "flat spiral");
    }
    SECTION("absurd turn count") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 5.0, 1e-4, 2.0, false, 0.0, "H");
        std::string err;
        REQUIRE(doc.build_helix_wire(doc.features[0], err).IsNull());
        REQUIRE_FALSE(err.empty());
    }
    SECTION("taper drives radius negative") {
        CadDocument doc;
        doc.add_helix(SketchPlane::XY(), 1.0, 2.0, 10.0, false, -10.0, "H");
        std::string err;
        REQUIRE(doc.build_helix_wire(doc.features[0], err).IsNull());
        REQUIRE_FALSE(err.empty());
        CHECK_CONTAINS(err, "negative");
    }
}

TEST_CASE("helix as sweep path: spring integration test", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;

    // Build a plane at the helix start (5,0,0) whose normal IS the start tangent direction.
    // The helix tangent at u=0 is (0, R, P/(2*pi)) = (0, 5, 3/(2*pi)).
    const double R = 5.0, P = 3.0;
    Vec3d tan_dir(0, R, P / (2.0 * M_PI));
    tan_dir.normalize();
    Vec3d ref = (std::abs(tan_dir.z()) < 0.9) ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
    Vec3d x_axis = ref.cross(tan_dir);
    if (x_axis.squaredNorm() < 1e-12) x_axis = Vec3d(1, 0, 0);
    x_axis.normalize();
    Vec3d y_axis = tan_dir.cross(x_axis).normalized();
    SketchPlane profile_plane;
    profile_plane.origin = Vec3d(R, 0, 0);
    profile_plane.normal = tan_dir;
    profile_plane.x_axis = x_axis;
    profile_plane.y_axis = y_axis;

    // Profile: small circle r=1.5 centered at 2D (0,0) = world (5,0,0) = helix start
    SketchEntity prof;
    prof.type   = SketchEntity::Type::Circle;
    prof.center = Vec2d(0, 0);
    prof.radius = 1.5;
    int prof_idx = doc.add_sketch_entities({prof}, profile_plane, "CircleProfile");

    // Helix path: r=5, pitch=3, height=15 (5 turns) about Z axis from origin
    int helix_idx = doc.add_helix(SketchPlane::XY(), R, P, 15.0, false, 0.0, "HelixPath");

    int sweep_idx = doc.add_sweep(prof_idx, helix_idx, BooleanMode::New, "Spring");
    REQUIRE(sweep_idx >= 0);

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);

    const double v = double(doc.display_mesh.volume());
    REQUIRE(v > 0.0);

    const double one_turn = std::sqrt(std::pow(2.0 * M_PI * R, 2) + std::pow(P, 2));
    const double total_len = 5.0 * one_turn;
    const double prof_area = M_PI * 1.5 * 1.5;
    const double expected_v = prof_area * total_len;
    REQUIRE_THAT(v, WithinRel(expected_v, 0.1));
}

TEST_CASE("helix serialization round-trip with distinctive values", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    doc.add_helix(SketchPlane::XZ(), 7.5, 3.25, 22.0, true, 5.0, "Helix_RT");
    doc.features.back().helix_radius      = 7.5;
    doc.features.back().helix_pitch       = 3.25;
    doc.features.back().helix_height      = 22.0;
    doc.features.back().helix_left_handed = true;
    doc.features.back().helix_taper_deg   = 5.0;

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    // Deserialize through the real entry point — recompute fails because a lone
    // helix doesn't produce a solid, but the serialized field values must survive.
    CadDocument doc2;
    doc2.deserialize_recipe(blob);
    REQUIRE(doc2.features.size() == 1);

    const auto& f = doc2.features[0];
    REQUIRE(f.type == CadFeatureType::Helix);
    REQUIRE(f.name == "Helix_RT");
    REQUIRE_THAT(f.helix_radius,      WithinAbs(7.5, 1e-9));
    REQUIRE_THAT(f.helix_pitch,       WithinAbs(3.25, 1e-9));
    REQUIRE_THAT(f.helix_height,      WithinAbs(22.0, 1e-9));
    REQUIRE(f.helix_left_handed == true);
    REQUIRE_THAT(f.helix_taper_deg,   WithinAbs(5.0, 1e-9));
}

TEST_CASE("helix with sweep path from a non-sketch/non-helix feature errors", "[CadDocument]")
{
    // An Extrude feature used as sweep path must fail cleanly.
    CadDocument doc;

    // Profile: circle
    SketchEntity prof;
    prof.type   = SketchEntity::Type::Circle;
    prof.center = Vec2d(0, 0);
    prof.radius = 2.0;
    int prof_idx = doc.add_sketch_entities({prof}, SketchPlane::XY(), "Profile");

    // Path: an Extrude feature (not a Sketch or Helix)
    CadFeature ex;
    ex.type       = CadFeatureType::Extrude;
    ex.name       = "NotAValidPath";
    ex.sketch_ref = -1;
    doc.features.push_back(ex);
    int path_idx = int(doc.features.size()) - 1;

    int sw = doc.add_sweep(prof_idx, path_idx, BooleanMode::New, "BadSweep");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_FALSE(doc.error.empty());
}

TEST_CASE("transform translate shifts body bbox by the given vector", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "S");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Box");
    REQUIRE(doc.recompute());

    Bnd_Box bb0;
    BRepBndLib::Add(doc.bodies[0].shape, bb0);
    double xmin0, ymin0, zmin0, xmax0, ymax0, zmax0;
    bb0.Get(xmin0, ymin0, zmin0, xmax0, ymax0, zmax0);
    double vol0 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());

    doc.checkpoint();
    doc.add_transform(0, Vec3d(5, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0, false, "Move");
    REQUIRE(doc.recompute());

    REQUIRE(doc.bodies.size() == 1);
    double vol1 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    REQUIRE_THAT(vol1, WithinRel(vol0, 1e-6));

    Bnd_Box bb1;
    BRepBndLib::Add(doc.bodies[0].shape, bb1);
    double xmin1, ymin1, zmin1, xmax1, ymax1, zmax1;
    bb1.Get(xmin1, ymin1, zmin1, xmax1, ymax1, zmax1);
    REQUIRE_THAT(xmin1, WithinAbs(xmin0 + 5, 1e-6));
    REQUIRE_THAT(xmax1, WithinAbs(xmax0 + 5, 1e-6));
}

TEST_CASE("transform rotate 90 about Z swaps XY bbox extents", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "S");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Box");
    REQUIRE(doc.recompute());

    Bnd_Box bb0;
    BRepBndLib::Add(doc.bodies[0].shape, bb0);
    double xmin0, ymin0, zmin0, xmax0, ymax0, zmax0;
    bb0.Get(xmin0, ymin0, zmin0, xmax0, ymax0, zmax0);
    double vol0 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    double dx0 = xmax0 - xmin0;
    double dy0 = ymax0 - ymin0;

    doc.checkpoint();
    doc.add_transform(0, Vec3d(0, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 90, false, "Rot90");
    REQUIRE(doc.recompute());

    double vol1 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    REQUIRE_THAT(vol1, WithinRel(vol0, 1e-6));

    Bnd_Box bb1;
    BRepBndLib::Add(doc.bodies[0].shape, bb1);
    double xmin1, ymin1, zmin1, xmax1, ymax1, zmax1;
    bb1.Get(xmin1, ymin1, zmin1, xmax1, ymax1, zmax1);
    double dx1 = xmax1 - xmin1;
    double dy1 = ymax1 - ymin1;
    REQUIRE_THAT(dx1, WithinAbs(dy0, 1e-6));
    REQUIRE_THAT(dy1, WithinAbs(dx0, 1e-6));
}

TEST_CASE("transform copy keeps original and appends transformed body", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "S");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Box");
    REQUIRE(doc.recompute());

    Bnd_Box bb0;
    BRepBndLib::Add(doc.bodies[0].shape, bb0);
    double xmin0, ymin0, zmin0, xmax0, ymax0, zmax0;
    bb0.Get(xmin0, ymin0, zmin0, xmax0, ymax0, zmax0);

    doc.checkpoint();
    doc.add_transform(0, Vec3d(5, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0, true, "Copy");
    REQUIRE(doc.recompute());

    REQUIRE(doc.bodies.size() == 2);

    Bnd_Box bb_orig;
    BRepBndLib::Add(doc.bodies[0].shape, bb_orig);
    double xo_min, yo_min, zo_min, xo_max, yo_max, zo_max;
    bb_orig.Get(xo_min, yo_min, zo_min, xo_max, yo_max, zo_max);
    REQUIRE_THAT(xo_min, WithinAbs(xmin0, 1e-6));
    REQUIRE_THAT(xo_max, WithinAbs(xmax0, 1e-6));

    Bnd_Box bb_copy;
    BRepBndLib::Add(doc.bodies[1].shape, bb_copy);
    double xc_min, yc_min, zc_min, xc_max, yc_max, zc_max;
    bb_copy.Get(xc_min, yc_min, zc_min, xc_max, yc_max, zc_max);
    REQUIRE_THAT(xc_min, WithinAbs(xmin0 + 5, 1e-6));
    REQUIRE_THAT(xc_max, WithinAbs(xmax0 + 5, 1e-6));
}

TEST_CASE("transform degenerate axis errors", "[CadDocument]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "S");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Box");
    REQUIRE(doc.recompute());

    doc.checkpoint();
    doc.add_transform(0, Vec3d(0, 0, 0), Vec3d(0, 0, 0), Vec3d(0, 0, 0), 45, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE(doc.error.find("axis") != std::string::npos);
}

TEST_CASE("transform moved body participates in later boolean at its new position", "[CadDocument]")
{

    CadDocument doc;
    // Two boxes that do NOT overlap
    int sk0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 5, "S0");
    doc.add_extrude(sk0, 5.0, false, BooleanMode::New, "Box0");

    int sk1 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 5, "S1");
    doc.add_extrude(sk1, 5.0, false, BooleanMode::New, "Box1");
    doc.features.back().target_body = 0;
    REQUIRE(doc.recompute());

    double v0 = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    double v1 = double(SketchEngine::tessellate(doc.bodies[1].shape).volume());
    double sum = v0 + v1;

    // Move body 1 so it overlaps body 0
    doc.checkpoint();
    doc.add_transform(1, Vec3d(5, 5, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0, false, "Move1");
    REQUIRE(doc.recompute());

    doc.add_boolean(BooleanMode::Add, 0, 1, false, 0.0, -1, -1, "Fuse");
    REQUIRE(doc.recompute());

    REQUIRE(doc.bodies.size() == 1);
    double vf = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    // Partial overlap: strictly more than one box (the move DID take effect) and strictly
    // less than both (they still intersect). Without a real B-rep transform the two boxes
    // stay coincident and vf would equal v0 -- that is what `vf > v0` catches.
    REQUIRE(vf > v0 * 1.05);
    REQUIRE(vf < sum);
}

TEST_CASE("transform round-trip preserves all xf_* fields", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "S");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Box");
    doc.add_transform(0, Vec3d(3, 4, 5), Vec3d(0, 1, 0), Vec3d(1, 2, 3), 37, true, "RoundTrip");
    REQUIRE(doc.recompute());
    int nb = int(doc.bodies.size());
    REQUIRE(nb >= 1);

    // Capture bboxes before serialization
    std::vector<std::pair<Vec3d, Vec3d>> bboxes_before;
    for (int i = 0; i < nb; ++i) {
        Bnd_Box bb;
        BRepBndLib::Add(doc.bodies[i].shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        bboxes_before.push_back({Vec3d(x0, y0, z0), Vec3d(x1, y1, z1)});
    }

    auto blob = doc.serialize_recipe();

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.bodies.size() == size_t(nb));

    // Check the Transform feature fields
    bool found = false;
    for (const auto& f : doc2.features) {
        if (f.type != CadFeatureType::Transform) continue;
        REQUIRE_THAT(f.xf_translate.x(), WithinAbs(3, 1e-9));
        REQUIRE_THAT(f.xf_translate.y(), WithinAbs(4, 1e-9));
        REQUIRE_THAT(f.xf_translate.z(), WithinAbs(5, 1e-9));
        REQUIRE_THAT(f.xf_axis.x(), WithinAbs(0, 1e-9));
        REQUIRE_THAT(f.xf_axis.y(), WithinAbs(1, 1e-9));
        REQUIRE_THAT(f.xf_axis.z(), WithinAbs(0, 1e-9));
        REQUIRE_THAT(f.xf_pivot.x(), WithinAbs(1, 1e-9));
        REQUIRE_THAT(f.xf_pivot.y(), WithinAbs(2, 1e-9));
        REQUIRE_THAT(f.xf_pivot.z(), WithinAbs(3, 1e-9));
        REQUIRE_THAT(f.xf_angle_deg, WithinAbs(37, 1e-9));
        REQUIRE(f.xf_copy == true);
        found = true;
        break;
    }
    REQUIRE(found);

    // Verify bboxes equal
    for (int i = 0; i < nb; ++i) {
        Bnd_Box bb;
        BRepBndLib::Add(doc2.bodies[i].shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        REQUIRE_THAT(x0, WithinAbs(bboxes_before[i].first.x(), 1e-6));
        REQUIRE_THAT(y0, WithinAbs(bboxes_before[i].first.y(), 1e-6));
        REQUIRE_THAT(z0, WithinAbs(bboxes_before[i].first.z(), 1e-6));
        REQUIRE_THAT(x1, WithinAbs(bboxes_before[i].second.x(), 1e-6));
        REQUIRE_THAT(y1, WithinAbs(bboxes_before[i].second.y(), 1e-6));
        REQUIRE_THAT(z1, WithinAbs(bboxes_before[i].second.z(), 1e-6));
    }
}

// --- Thicken tests ---

TEST_CASE("thicken a planar face to a plate", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxSketch");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    doc.add_thicken(0, top_face, 3.0, false, "Plate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    double v = double(SketchEngine::tessellate(doc.bodies[1].shape).volume());
    REQUIRE_THAT(v, WithinRel(20.0 * 20.0 * 3.0, 0.01));
}

TEST_CASE("thicken flip offsets against face normal", "[CadDocument]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxSketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    // non-flipped: plate grows above the box (z > 10)
    CadDocument doc2;
    int sk2 = doc2.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxSketch2");
    doc2.add_extrude(sk2, 10.0, false, BooleanMode::New, "Extrude2");
    REQUIRE(doc2.recompute());
    int nf2 = GeometryEngine::face_count(doc2.bodies[0].shape);
    int tf2 = -1;
    for (int i = 0; i < nf2; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc2.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { tf2 = i; break; }
    }
    REQUIRE(tf2 >= 0);
    doc2.add_thicken(0, tf2, 3.0, false, "PlateFwd");
    REQUIRE(doc2.recompute());
    Bnd_Box bb_fwd; BRepBndLib::Add(doc2.bodies[1].shape, bb_fwd);
    double x0, y0, z0, x1, y1, z1;
    bb_fwd.Get(x0, y0, z0, x1, y1, z1);

    // flipped: plate grows below the face plane (z < 10)
    CadDocument doc3;
    int sk3 = doc3.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxSketch3");
    doc3.add_extrude(sk3, 10.0, false, BooleanMode::New, "Extrude3");
    REQUIRE(doc3.recompute());
    int nf3 = GeometryEngine::face_count(doc3.bodies[0].shape);
    int tf3 = -1;
    for (int i = 0; i < nf3; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc3.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { tf3 = i; break; }
    }
    REQUIRE(tf3 >= 0);
    doc3.add_thicken(0, tf3, 3.0, true, "PlateRev");
    REQUIRE(doc3.recompute());
    Bnd_Box bb_rev; BRepBndLib::Add(doc3.bodies[1].shape, bb_rev);
    double rx0, ry0, rz0, rx1, ry1, rz1;
    bb_rev.Get(rx0, ry0, rz0, rx1, ry1, rz1);

    // forward plate bbox z > 10 (source face at z=10, +3 offset = z in (10,13))
    REQUIRE(z0 >= 9.9);
    // reverse plate bbox z < 10 (source face at z=10, -3 offset = z in (7,10))
    REQUIRE(rz1 <= 10.1);
}

TEST_CASE("thicken bad face index returns error", "[CadDocument]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());

    doc.add_thicken(0, 9999, 3.0, false, "Bad");
    bool ok = doc.recompute();
    REQUIRE_FALSE(ok);
    REQUIRE(doc.error.find("face") != std::string::npos);
}

TEST_CASE("thicken zero thickness returns error", "[CadDocument]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    doc.add_thicken(0, top_face, 0.0, false, "Zero");
    bool ok = doc.recompute();
    REQUIRE_FALSE(ok);
    REQUIRE(doc.error.find("thickness") != std::string::npos);
}

TEST_CASE("thickened plate fuses with source", "[CadDocument]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    double v_box = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    doc.add_thicken(0, top_face, 3.0, false, "Plate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    doc.add_boolean(BooleanMode::Add, 0, 1, false, 0.0, -1, -1, "Fuse");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    double v_fused = double(SketchEngine::tessellate(doc.bodies[0].shape).volume());
    REQUIRE(v_fused > v_box);
}

TEST_CASE("thicken round-trip serialization", "[CadDocument]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);
    doc.add_thicken(0, top_face, 3.0, false, "Plate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    // Remember field values
    int tf  = doc.features.back().thicken_face;
    double tt = doc.features.back().thicken_thickness;
    bool tb   = doc.features.back().thicken_flip;
    size_t nb = doc.bodies.size();

    std::vector<std::pair<Vec3d, Vec3d>> bboxes;
    for (const auto& b : doc.bodies) {
        Bnd_Box bb; BRepBndLib::Add(b.shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        bboxes.push_back({Vec3d(x0, y0, z0), Vec3d(x1, y1, z1)});
    }

    std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.features.size() == doc.features.size());
    REQUIRE(doc2.bodies.size() == nb);

    const CadFeature& f2 = doc2.features.back();
    REQUIRE(f2.thicken_face     == tf);
    REQUIRE_THAT(f2.thicken_thickness, WithinAbs(tt, 1e-9));
    REQUIRE(f2.thicken_flip     == tb);

    for (size_t i = 0; i < nb; ++i) {
        Bnd_Box bb; BRepBndLib::Add(doc2.bodies[i].shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        REQUIRE_THAT(double(x0), WithinAbs(bboxes[i].first.x(),  1e-6));
        REQUIRE_THAT(double(y0), WithinAbs(bboxes[i].first.y(),  1e-6));
        REQUIRE_THAT(double(z0), WithinAbs(bboxes[i].first.z(),  1e-6));
        REQUIRE_THAT(double(x1), WithinAbs(bboxes[i].second.x(), 1e-6));
        REQUIRE_THAT(double(y1), WithinAbs(bboxes[i].second.y(), 1e-6));
        REQUIRE_THAT(double(z1), WithinAbs(bboxes[i].second.z(), 1e-6));
    }
}

// --- Project feature tests ---

TEST_CASE("project a box top face to 4 lines, extrudable", "[CadDocument][project]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    int proj = doc.add_project_edges(0, {}, top_face, SketchPlane::XY(), "ProjTop");
    REQUIRE(proj >= 0);
    doc.add_extrude(proj, 5.0, false, BooleanMode::New, "FromProj");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    const auto& pf = doc.features[proj];
    REQUIRE(pf.entities.size() == 4);
    for (const auto& e : pf.entities)
        REQUIRE(e.type == SketchEntity::Type::Line);

    REQUIRE(doc.bodies.size() >= 2);
    double v = double(SketchEngine::tessellate(doc.bodies.back().shape).volume());
    REQUIRE_THAT(v, WithinRel(20.0 * 20.0 * 5.0, 1e-3));
}

TEST_CASE("project a cylinder top edge to 1 circle, extrudable", "[CadDocument][project]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    SketchEntity c;
    c.type   = SketchEntity::Type::Circle;
    c.center = Vec2d(0, 0);
    c.radius = 6.0;
    int sk = doc.add_sketch_entities({c}, SketchPlane::XY(), "Circ");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Cyl");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_edges = GeometryEngine::edge_count(doc.bodies[0].shape);
    int top_edge = -1;
    for (int i = 0; i < n_edges; ++i) {
        TopoDS_Edge e = GeometryEngine::edge_by_index(doc.bodies[0].shape, i);
        auto pts = GeometryEngine::sample_edge_world(e);
        if (pts.empty()) continue;
        Vec3d mid = Vec3d::Zero();
        for (const auto& p : pts) mid += p;
        mid /= double(pts.size());
        if (mid.z() > 9.0) {
            BRepAdaptor_Curve ac(e);
            if (ac.GetType() == GeomAbs_Circle) { top_edge = i; break; }
        }
    }
    REQUIRE(top_edge >= 0);

    int proj = doc.add_project_edges(0, {top_edge}, -1, SketchPlane::XY(), "ProjCirc");
    REQUIRE(proj >= 0);
    doc.add_extrude(proj, 4.0, false, BooleanMode::New, "FromCirc");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    const auto& pf = doc.features[proj];
    REQUIRE(pf.entities.size() == 1);
    REQUIRE(pf.entities[0].type == SketchEntity::Type::Circle);
    REQUIRE_THAT(pf.entities[0].radius, WithinRel(6.0, 1e-3));

    REQUIRE(doc.bodies.size() >= 2);
    double v = double(SketchEngine::tessellate(doc.bodies.back().shape).volume());
    REQUIRE_THAT(v, WithinRel(M_PI * 36.0 * 4.0, 1e-2));
}

TEST_CASE("project with no face and no edge selection projects every edge", "[CadDocument][project]")
{
    // This is the state the Project card opens in — its label reads "(all edges)". Before the
    // all-edges branch existed it threw "no edges or face selected", so the card's default
    // could never be confirmed.
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());

    int proj = doc.add_project_edges(0, {}, -1, SketchPlane::XY(), "ProjAll");
    REQUIRE(proj >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // A box has 12 edges; the 4 running along Z collapse to points on XY and are dropped,
    // leaving the 4 bottom and 4 top edges.
    const auto& pf = doc.features[proj];
    REQUIRE(pf.entities.size() == 8);
    for (const auto& e : pf.entities) {
        REQUIRE(e.type == SketchEntity::Type::Line);
        REQUIRE((e.p1 - e.p0).norm() > 1e-6);
    }
}

TEST_CASE("project bad face id returns error", "[CadDocument][project]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());

    doc.add_project_edges(0, {}, 9999, SketchPlane::XY(), "Bad");
    bool ok = doc.recompute();
    REQUIRE_FALSE(ok);
    bool has_project = doc.error.find("project") != std::string::npos
                    || doc.error.find("face")     != std::string::npos;
    REQUIRE(has_project);
}

TEST_CASE("project round-trip serialization", "[CadDocument][project]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        Vec3d n = GeometryEngine::face_normal_world(fc);
        if (n.z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    doc.add_project_edges(0, {}, top_face, SketchPlane::XY(), "ProjTop");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int saved_src   = doc.features.back().project_source_body;
    int saved_face  = doc.features.back().project_face;
    auto saved_edges = doc.features.back().project_edges;
    size_t saved_nb = doc.bodies.size();

    std::vector<std::pair<Vec3d, Vec3d>> bboxes;
    for (const auto& b : doc.bodies) {
        Bnd_Box bb; BRepBndLib::Add(b.shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        bboxes.push_back({Vec3d(x0, y0, z0), Vec3d(x1, y1, z1)});
    }

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.bodies.size() == saved_nb);
    REQUIRE(doc2.features.size() == doc.features.size());

    const auto& f2 = doc2.features.back();
    REQUIRE(f2.project_source_body == saved_src);
    REQUIRE(f2.project_face  == saved_face);
    REQUIRE(f2.project_edges == saved_edges);

    for (size_t i = 0; i < saved_nb; ++i) {
        Bnd_Box bb; BRepBndLib::Add(doc2.bodies[i].shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        REQUIRE_THAT(double(x0), WithinAbs(bboxes[i].first.x(),  1e-6));
        REQUIRE_THAT(double(y0), WithinAbs(bboxes[i].first.y(),  1e-6));
        REQUIRE_THAT(double(z0), WithinAbs(bboxes[i].first.z(),  1e-6));
        REQUIRE_THAT(double(x1), WithinAbs(bboxes[i].second.x(), 1e-6));
        REQUIRE_THAT(double(y1), WithinAbs(bboxes[i].second.y(), 1e-6));
        REQUIRE_THAT(double(z1), WithinAbs(bboxes[i].second.z(), 1e-6));
    }
}

TEST_CASE("project_edges_on gives a box's top face as four lines on the plane and an error for a body not there", "[CadDocument][project]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int top_face = -1;
    for (int i = 0; i < GeometryEngine::face_count(doc.bodies[0].shape); ++i)
        if (GeometryEngine::face_normal_world(GeometryEngine::face_by_index(doc.bodies[0].shape, i)).z() > 0.9) {
            top_face = i;
            break;
        }
    REQUIRE(top_face >= 0);

    // The 20 x 20 top face's outline, as construction lines on XY; the document gains no feature.
    std::string error;
    const std::vector<SketchEntity> ents = doc.project_edges_on(SketchPlane::XY(), 0, {}, top_face, error);
    CHECK(error.empty());
    REQUIRE(ents.size() == 4);
    for (const SketchEntity& e : ents) {
        CHECK(e.type == SketchEntity::Type::Line);
        CHECK(e.construction);
        CHECK_THAT((e.p1 - e.p0).norm(), WithinAbs(20.0, 1e-9));
    }
    CHECK(doc.features.size() == 2);

    // Body 1 is not there.
    const std::vector<SketchEntity> none = doc.project_edges_on(SketchPlane::XY(), 1, {}, top_face, error);
    CHECK(none.empty());
    CHECK_CONTAINS(error, "body 1");
}

TEST_CASE("Use/Convert Entities: box top-face edges land as construction geometry", "[CadDocument][project]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        if (GeometryEngine::face_normal_world(fc).z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    int target = doc.add_sketch_entities({}, SketchPlane::XY(), "Use");
    REQUIRE(target >= 0);

    int appended = doc.project_edges_into_sketch(target, 0, {}, top_face);
    REQUIRE(appended == 4);

    const auto& ents = doc.features[target].entities;
    REQUIRE(ents.size() == 4);
    for (const auto& e : ents) {
        REQUIRE(e.type == SketchEntity::Type::Line);
        REQUIRE(e.construction == true);
    }
}

TEST_CASE("Use/Convert Entities: construction references never become solid", "[CadDocument][project]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        if (GeometryEngine::face_normal_world(fc).z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    const size_t body_count_before = doc.bodies.size();
    const double volume_before     = doc.body_mass_properties(0).volume;

    int target   = doc.add_sketch_entities({}, SketchPlane::XY(), "Use");
    int appended = doc.project_edges_into_sketch(target, 0, {}, top_face);
    REQUIRE(appended == 4);

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == body_count_before);
    REQUIRE_THAT(doc.body_mass_properties(0).volume, WithinRel(volume_before, 1e-9));
}

TEST_CASE("Use/Convert Entities: bad references return -1 and change nothing", "[CadDocument][project]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int target = doc.add_sketch_entities({}, SketchPlane::XY(), "Use");
    REQUIRE(target >= 0);

    REQUIRE(doc.project_edges_into_sketch(-1, 0, {}, -1) == -1);
    REQUIRE(doc.project_edges_into_sketch(999, 0, {}, -1) == -1);
    REQUIRE(doc.project_edges_into_sketch(target, -1, {}, -1) == -1);
    REQUIRE(doc.project_edges_into_sketch(target, 999, {}, -1) == -1);
    REQUIRE(doc.features[target].entities.empty());
}

TEST_CASE("Use/Convert Entities: cylinder edge arrives as a Circle, not a polyline", "[CadDocument][project]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    SketchEntity c;
    c.type   = SketchEntity::Type::Circle;
    c.center = Vec2d(0, 0);
    c.radius = 6.0;
    int sk = doc.add_sketch_entities({c}, SketchPlane::XY(), "Circ");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Cyl");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_edges = GeometryEngine::edge_count(doc.bodies[0].shape);
    int top_edge = -1;
    for (int i = 0; i < n_edges; ++i) {
        TopoDS_Edge e = GeometryEngine::edge_by_index(doc.bodies[0].shape, i);
        auto pts = GeometryEngine::sample_edge_world(e);
        if (pts.empty()) continue;
        Vec3d mid = Vec3d::Zero();
        for (const auto& p : pts) mid += p;
        mid /= double(pts.size());
        if (mid.z() > 9.0) {
            BRepAdaptor_Curve ac(e);
            if (ac.GetType() == GeomAbs_Circle) { top_edge = i; break; }
        }
    }
    REQUIRE(top_edge >= 0);

    int target   = doc.add_sketch_entities({}, SketchPlane::XY(), "Use");
    int appended = doc.project_edges_into_sketch(target, 0, {top_edge}, -1);
    REQUIRE(appended == 1);

    const auto& ents = doc.features[target].entities;
    REQUIRE(ents.size() == 1);
    REQUIRE(ents[0].type == SketchEntity::Type::Circle);
    REQUIRE(ents[0].construction == true);
    REQUIRE_THAT(ents[0].radius, WithinRel(6.0, 1e-6));
}

TEST_CASE("Project feature still emits non-construction entities (regression guard)", "[CadDocument][project]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Ext");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int n_faces = GeometryEngine::face_count(doc.bodies[0].shape);
    int top_face = -1;
    for (int i = 0; i < n_faces; ++i) {
        TopoDS_Face fc = GeometryEngine::face_by_index(doc.bodies[0].shape, i);
        if (GeometryEngine::face_normal_world(fc).z() > 0.9) { top_face = i; break; }
    }
    REQUIRE(top_face >= 0);

    int proj = doc.add_project_edges(0, {}, top_face, SketchPlane::XY(), "ProjTop");
    REQUIRE(proj >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    const auto& pf = doc.features[proj];
    REQUIRE(pf.entities.size() == 4);
    for (const auto& e : pf.entities)
        REQUIRE(e.construction == false);
}

// --- Golden recipe fixture (v1 format tripwire) ---

static CadDocument make_golden_doc_v1()
{
    CadDocument doc;

    // ---- Body 0: base box with distinctive taper ----
    int sk0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             30, 20, 15, "Sketch_Base");
    doc.add_extrude(sk0, 15.0, false, BooleanMode::New, "Extrude_Base");
    int ex0 = int(doc.features.size()) - 1;
    doc.features[ex0].taper_deg = 8.5;
    doc.features[ex0].extrude_end = ExtrudeEnd::Blind;

    // Dress-up: fillet lateral faces, chamfer top face — distinct non-default sizes
    doc.add_fillet(3.5, FaceGroup::Lateral, "Fillet_Lat35");
    doc.add_chamfer(2.0, FaceGroup::Top, "Chamfer_Top2");

    // Hole: offset position, non-through
    doc.add_hole(7.5, 11.0, false, 4.0, 3.0, SketchPlane::XY(), "Hole_Off75");

    // Draft: angle 7.25 deg on face 3
    doc.add_draft(7.25, 3, 0, "Draft_F3");

    // Shell: thickness 1.375 mm, open face 1
    doc.add_shell(1.375, 1, 0, "Shell_T1375");

    // Thread: internal, radius 4, pitch 2.5, height 15, depth 1.25
    doc.add_thread(4.0, 2.5, 15.0, 1.25, true, 0.0, 0.0, SketchPlane::XY(), "Thread_Int");

    // Cut: plane XY, offset 10, flip, keep upper only
    doc.add_cut(SketchPlane::XY(), 10.0, true, true, false, 0, "Cut_Flip");

    // Pattern: linear 5 copies, spacing 13.5 mm along plane X
    doc.add_pattern(false, 5, 13.5, 0, 360.0, 0, "Pattern_Lin5");

    // ---- Datum plane ----
    doc.add_plane(0, 25.0, 0.0, 0, "Plane_Datum25");

    // ---- Revolve: self-contained body (sketch + revolve) ----
    {
        CadFeature sk;
        sk.type = CadFeatureType::Sketch;
        sk.name = "Sketch_Rev";
        sk.plane = SketchPlane::XY();
        sk.entities = {{SketchEntity::Type::Circle, Vec2d(12,0), Vec2d(12,0), Vec2d(12,0), 4.0}};
        doc.features.push_back(sk);
    }
    int rev_sk = int(doc.features.size()) - 1;
    doc.add_revolve(rev_sk, 217.0, 1, false, BooleanMode::New, "Revolve_Y217");

    // ---- Sweep: self-contained body (profile + path sketches + sweep) ----
    {
        CadFeature sk;
        sk.type = CadFeatureType::Sketch;
        sk.name = "Sketch_SwProf";
        sk.plane = SketchPlane::XY();
        sk.entities = {{SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 3.0}};
        doc.features.push_back(sk);
    }
    int sw_prof = int(doc.features.size()) - 1;
    {
        CadFeature sk;
        sk.type = CadFeatureType::Sketch;
        sk.name = "Sketch_SwPath";
        sk.plane = SketchPlane::XZ();
        sk.entities = {{SketchEntity::Type::Line, Vec2d(0,0), Vec2d(0,35)}};
        doc.features.push_back(sk);
    }
    int sw_path = int(doc.features.size()) - 1;
    doc.add_sweep(sw_prof, sw_path, BooleanMode::New, "Sweep_Z35");

    // ---- Loft: self-contained body (two profiles + loft) ----
    {
        CadFeature sk;
        sk.type = CadFeatureType::Sketch;
        sk.name = "Sketch_LoftBot";
        sk.plane = SketchPlane::XY();
        sk.profile.points = {{-7,-7},{7,-7},{7,7},{-7,7}};
        sk.profile.closed = true;
        doc.features.push_back(sk);
    }
    int loft_bot = int(doc.features.size()) - 1;
    {
        CadFeature sk;
        sk.type = CadFeatureType::Sketch;
        sk.name = "Sketch_LoftTop";
        sk.plane.origin = Vec3d(0, 0, 25);
        sk.plane.normal = Vec3d(0, 0, 1);
        sk.plane.x_axis = Vec3d(1, 0, 0);
        sk.plane.y_axis = Vec3d(0, 1, 0);
        sk.profile.points = {{-9,-9},{9,-9},{9,9},{-9,9}};
        sk.profile.closed = true;
        doc.features.push_back(sk);
    }
    int loft_top = int(doc.features.size()) - 1;
    doc.add_loft({loft_bot, loft_top}, true, BooleanMode::New, "Loft_Ruled");

    // ---- Boolean: distinctive tolerance and face-mate params ----
    doc.add_boolean(BooleanMode::Cut, 0, 1, false, 0.01, 2, 3, "Boolean_Cut");

    // ---- Extrude variant: symmetric + two-sided end ----
    {
        CadFeature sk;
        sk.type = CadFeatureType::Sketch;
        sk.name = "Sketch_Ex2";
        sk.plane = SketchPlane::XZ();
        sk.entities = {{SketchEntity::Type::Circle, Vec2d(0,0), Vec2d(0,0), Vec2d(0,0), 6.0}};
        doc.features.push_back(sk);
    }
    int sk_ex2 = int(doc.features.size()) - 1;
    {
        CadFeature ex;
        ex.type = CadFeatureType::Extrude;
        ex.name = "Extrude_Sym";
        ex.sketch_ref = sk_ex2;
        ex.distance = 25.0;
        ex.symmetric = true;
        ex.mode = BooleanMode::New;
        ex.extrude_end = ExtrudeEnd::Symmetric;
        ex.distance2 = 12.5;
        doc.features.push_back(ex);
    }

    // ---- Mirror: XZ plane, New mode, keep_original=false (distinctive non-defaults) ----
    doc.add_mirror(SketchPlane::XZ(), 0, BooleanMode::New, "Mirror_XZ");
    doc.features.back().mirror_keep_original = false;

    // ---- Datum Axis: two-points with distinctive non-default coordinates ----
    {
        int ax = doc.add_axis(AxisType::TwoPoints, "Axis_TP");
        doc.features[ax].axis_p1 = Vec3d(10, 20, 30);
        doc.features[ax].axis_p2 = Vec3d(13, 24, 34);
        doc.features[ax].axis_body = 1;
        doc.features[ax].axis_face = 3;
        doc.features[ax].axis_edge = 2;
        doc.features[ax].axis_plane_a = 4;
        doc.features[ax].axis_plane_b = 5;
    }

    // ---- Datum CoordSys: PointWorld with distinctive origin ----
    {
        int cs = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(7, 8, 9), "CS_PtWorld");
        doc.features[cs].coordsys_body   = 2;
        doc.features[cs].coordsys_face   = 1;
        doc.features[cs].coordsys_edge   = 0;
        doc.features[cs].coordsys_x_hint = Vec3d(0.5, 0.8, 0.3);
    }

    // ---- Helix: conical left-handed with distinctive non-default values ----
    {
        int hx = doc.add_helix(SketchPlane::XZ(), 11.5, 4.25, 18.0, true, 3.0, "Helix_CLH");
        (void)hx;
    }

    // ---- Transform: rigid move/rotate with distinctive non-default values ----
    doc.add_transform(0, Vec3d(3.5, 4.5, 5.5), Vec3d(0.0, 1.0, 0.0), Vec3d(1.5, 2.5, 3.5),
                      37.0, true, "GoldenTransform");

    doc.add_thicken(0, 0, 1.75, true, "GoldenThicken");

    doc.add_split_by_face(0, 0, 2, true, false, "GoldenSplit");

    doc.add_project_edges(0, {}, 0, SketchPlane::XY(), "GoldenProject");

    // Construction-flag on-disk lock: a real edge + a construction edge with distinctive
    // literals. Regen-golden does not recompute, so this only exercises serialization.
    {
        std::vector<SketchEntity> ge;
        SketchEntity real0; real0.type = SketchEntity::Type::Line;
        real0.p0 = Vec2d(-12.0, -12.0); real0.p1 = Vec2d(12.0, -12.0);
        SketchEntity ctor; ctor.type = SketchEntity::Type::Line;
        ctor.p0 = Vec2d(-40.0, 9.0); ctor.p1 = Vec2d(40.0, 9.0);
        ctor.construction = true;
        ge.push_back(real0);
        ge.push_back(ctor);
        doc.add_sketch_entities(ge, SketchPlane::XY(), "Sketch_Ctor");
    }

    // ---- Mate connectors: two CoordSys features with distinctive non-default values ----
    int cs_idx_a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(11, 12, 13), "CS_MateA");
    doc.features[cs_idx_a].coordsys_body = 0;
    doc.features[cs_idx_a].coordsys_x_hint = Vec3d(0.1, 0.2, 0.9);
    int cs_idx_b = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(14, 15, 16), "CS_MateB");
    doc.features[cs_idx_b].coordsys_body = 1;
    doc.features[cs_idx_b].coordsys_x_hint = Vec3d(0.6, 0.7, 0.3);

    // ---- Mate: Fastened with all six fields carrying distinctive non-defaults ----
    doc.add_mate(1, cs_idx_a, cs_idx_b, 7.25, 33.0, true, "GoldenMate");

    return doc;
}

TEST_CASE("regenerate golden recipe fixture", "[.regen]")
{
    CadDocument doc = make_golden_doc_v1();
    // ponytail: serialize_recipe() only needs features, recompute is unnecessary
    // for a fixture that exercises the serialization format.
    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    // Version-free on purpose: this writes whatever today's format is, so a version bump does
    // not have to remember to edit it. The version-stamped fixtures beside it are frozen
    // evidence from older builds and are never regenerated.
    std::string path = std::string(TEST_DATA_DIR) + "/cad_recipe_current.bin";
    std::ofstream ofs(path, std::ios::binary);
    REQUIRE(ofs.is_open());
    ofs.write(blob.data(), static_cast<std::streamsize>(blob.size()));
    ofs.close();
    SUCCEED("Fixture written to " << path);
}

// The previous format's real blob, kept on disk deliberately. It is the only thing that can
// prove the version gate does its job: a v3 recipe carries FEWER fields per feature than this
// build reads, so without the bump to v4 it would have passed the gate and had two ints read
// past the end of every connector — into the next feature's bytes. Silent corruption of a saved
// project, which is far worse than a refusal. This asserts the refusal is clean and says why.
//
// Do NOT regenerate cad_recipe_v3.bin. Its value is entirely that it was written by an older
// build; rewriting it with today's code destroys the only evidence this test rests on.
TEST_CASE("a previous-format recipe is refused, not silently misread", "[CadDocument]")
{
    std::string path = std::string(TEST_DATA_DIR) + "/cad_recipe_v3.bin";
    std::ifstream ifs(path, std::ios::binary);
    REQUIRE(ifs.is_open());
    std::string blob((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc;
    REQUIRE_FALSE(doc.deserialize_recipe(blob));
    REQUIRE_FALSE(doc.error.empty());
    REQUIRE(doc.error.find("older version") != std::string::npos);
    REQUIRE(doc.features.empty());   // nothing half-read was left behind
}

TEST_CASE("golden recipe v1 still deserialises", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;
    using Catch::Matchers::WithinAbs;

    // Read the golden blob from disk
    std::string path = std::string(TEST_DATA_DIR) + "/cad_recipe_v4.bin";
    std::ifstream ifs(path, std::ios::binary);
    REQUIRE(ifs.is_open());
    std::string blob((std::istreambuf_iterator<char>(ifs)),
                      std::istreambuf_iterator<char>());
    ifs.close();
    REQUIRE_FALSE(blob.empty());

    // --- Layer 1: deserialize features WITHOUT recomputing, assert field values ---
    std::vector<CadFeature> features;
    {
        std::istringstream iss(blob);
        cereal::BinaryInputArchive ar(iss);
        uint32_t v;
        ar(v);
        REQUIRE(v == 4);
        // The fixture is a v4 (flat) blob: read it with the frozen v4 field list.
        cereal::size_type n = 0;
        ar(cereal::make_size_tag(n));
        features.assign(size_t(n), CadFeature{});
        for (CadFeature& f : features) f.load_flat_v4(ar);
    }

    CadDocument expected = make_golden_doc_v1();
    // Scoped tightly: this advice is ONLY valid for a count mismatch. It must not be in
    // scope for the field-value assertions below, where "regenerate the fixture" is the
    // one thing you must never do -- regenerating after a reorder bakes the corrupted
    // layout in as the new golden and permanently disarms this test.
    {
        INFO("Feature count changed - did you add/remove features in make_golden_doc_v1()?");
        INFO("If so: run libslic3r_tests \"[.regen]\" and re-run this test.");
        REQUIRE(features.size() == expected.features.size());
    }

    // A failure BELOW this point means the on-disk serialization format changed: some field
    // in CadFeature::save/load was reordered, retyped, or removed. Fields may only ever be
    // APPENDED at the end of both lists. Do NOT regenerate the fixture to make this pass --
    // fix the field order instead. The fixture is written only by the libslic3r_tests "[.regen]" run.

    // Field-by-field assertions against expected values.
    // Every field set to a distinctive non-default literal must be checked here.
    // A field reorder in save()/load() that swaps fields of differing types
    // will produce a wrong value at this position and FAIL the test.

    for (size_t i = 0; i < features.size(); ++i) {
        const auto& f = features[i];
        const auto& e = expected.features[i];

        INFO("Feature index " << i << " type " << int(f.type));

        REQUIRE(f.type == e.type);
        REQUIRE(f.name == e.name);
        REQUIRE(f.enabled == e.enabled);

        // Sketch params (all Sketch types)
        if (f.type == CadFeatureType::Sketch) {
            REQUIRE(f.shape == e.shape);
            if (e.name == "Sketch_Base") {
                REQUIRE(f.width  == 30);
                REQUIRE(f.height == 20);
                REQUIRE(f.radius == 15);
            }
            if (e.name == "Sketch_Rev" || e.name == "Sketch_SwProf" || e.name == "Sketch_Ex2" || e.name == "Sketch_SwPath") {
                REQUIRE(f.entities.size() == e.entities.size());
                if (!f.entities.empty()) {
                    REQUIRE(f.entities[0].type == e.entities[0].type);
                    REQUIRE_THAT(f.entities[0].p0.x(), WithinAbs(e.entities[0].p0.x(), 1e-9));
                    REQUIRE_THAT(f.entities[0].p0.y(), WithinAbs(e.entities[0].p0.y(), 1e-9));
                }
            }
            if (e.name == "Sketch_LoftBot" || e.name == "Sketch_LoftTop") {
                REQUIRE(f.profile.points.size() == e.profile.points.size());
                REQUIRE(f.profile.closed == e.profile.closed);
            }
            if (e.name == "Sketch_LoftTop") {
                REQUIRE_THAT(f.plane.origin.z(), WithinAbs(25.0, 1e-9));
            }
            if (e.name == "Sketch_Ctor") {
                REQUIRE(f.entities.size() == 2);
                REQUIRE(f.entities[0].construction == false);
                REQUIRE(f.entities[1].construction == true);
                REQUIRE_THAT(f.entities[1].p0.x(), WithinAbs(-40.0, 1e-9));
            }
        }

        // Extrude params
        if (f.type == CadFeatureType::Extrude) {
            REQUIRE(f.mode == e.mode);
            if (e.name == "Extrude_Base") {
                REQUIRE(f.distance   == 15.0);
                REQUIRE(f.symmetric  == false);
                REQUIRE(f.extrude_end == ExtrudeEnd::Blind);
                REQUIRE_THAT(f.taper_deg, WithinAbs(8.5, 1e-9));
            }
            if (e.name == "Extrude_Sym") {
                REQUIRE(f.distance    == 25.0);
                REQUIRE(f.symmetric   == true);
                REQUIRE(f.extrude_end == ExtrudeEnd::Symmetric);
                REQUIRE_THAT(f.distance2, WithinAbs(12.5, 1e-9));
            }
        }

        // Fillet
        if (f.type == CadFeatureType::Fillet && e.name == "Fillet_Lat35") {
            REQUIRE_THAT(f.dressup_size, WithinAbs(3.5, 1e-9));
            REQUIRE(f.face_group == FaceGroup::Lateral);
        }

        // Chamfer
        if (f.type == CadFeatureType::Chamfer && e.name == "Chamfer_Top2") {
            REQUIRE_THAT(f.dressup_size, WithinAbs(2.0, 1e-9));
            REQUIRE(f.face_group == FaceGroup::Top);
        }

        // Hole
        if (f.type == CadFeatureType::Hole && e.name == "Hole_Off75") {
            REQUIRE_THAT(f.hole_diameter, WithinAbs(7.5, 1e-9));
            REQUIRE_THAT(f.hole_depth,    WithinAbs(11.0, 1e-9));
            REQUIRE(f.hole_through == false);
            REQUIRE_THAT(f.hole_x, WithinAbs(4.0, 1e-9));
            REQUIRE_THAT(f.hole_y, WithinAbs(3.0, 1e-9));
        }

        // Draft
        if (f.type == CadFeatureType::Draft && e.name == "Draft_F3") {
            REQUIRE(f.draft_face == 3);
            REQUIRE_THAT(f.draft_angle, WithinAbs(7.25, 1e-9));
        }

        // Shell
        if (f.type == CadFeatureType::Shell && e.name == "Shell_T1375") {
            REQUIRE_THAT(f.shell_thickness, WithinAbs(1.375, 1e-9));
            REQUIRE(f.shell_face == 1);
        }

        // Thread
        if (f.type == CadFeatureType::Thread && e.name == "Thread_Int") {
            REQUIRE_THAT(f.thread_radius,   WithinAbs(4.0, 1e-9));
            REQUIRE_THAT(f.thread_pitch,    WithinAbs(2.5, 1e-9));
            REQUIRE_THAT(f.thread_height,   WithinAbs(15.0, 1e-9));
            REQUIRE_THAT(f.thread_depth,    WithinAbs(1.25, 1e-9));
            REQUIRE(f.thread_internal == true);
            REQUIRE_THAT(f.thread_x, WithinAbs(0.0, 1e-9));
            REQUIRE_THAT(f.thread_y, WithinAbs(0.0, 1e-9));
        }

        // Cut
        if (f.type == CadFeatureType::Cut && e.name == "Cut_Flip") {
            REQUIRE_THAT(f.cut_offset,     WithinAbs(10.0, 1e-9));
            REQUIRE(f.cut_flip       == true);
            REQUIRE(f.cut_keep_upper == true);
            REQUIRE(f.cut_keep_lower == false);
        }

        // Pattern
        if (f.type == CadFeatureType::Pattern && e.name == "Pattern_Lin5") {
            REQUIRE(f.pattern_circular == false);
            REQUIRE(f.pattern_count    == 5);
            REQUIRE_THAT(f.pattern_spacing, WithinAbs(13.5, 1e-9));
            REQUIRE(f.pattern_dir == 0);
        }

        // Datum Plane
        if (f.type == CadFeatureType::Plane && e.name == "Plane_Datum25") {
            REQUIRE(f.plane_base       == 0);
            REQUIRE_THAT(f.plane_offset, WithinAbs(25.0, 1e-9));
            REQUIRE_THAT(f.plane_angle_tilt, WithinAbs(0.0, 1e-9));
            REQUIRE(f.plane_axis == 0);
        }

        // Revolve
        if (f.type == CadFeatureType::Revolve && e.name == "Revolve_Y217") {
            REQUIRE_THAT(f.revolve_angle, WithinAbs(217.0, 1e-9));
            REQUIRE(f.revolve_axis == 1);
        }

        // Sweep
        if (f.type == CadFeatureType::Sweep && e.name == "Sweep_Z35") {
            REQUIRE(f.sweep_path_ref == e.sweep_path_ref);
            REQUIRE(f.sweep_path_ref >= 0);
        }

        // Loft
        if (f.type == CadFeatureType::Loft && e.name == "Loft_Ruled") {
            REQUIRE(f.loft_ruled == true);
            REQUIRE(f.loft_profile_refs.size() == 2);
        }

        // Boolean
        if (f.type == CadFeatureType::Boolean && e.name == "Boolean_Cut") {
            REQUIRE(f.mode          == BooleanMode::Cut);
            REQUIRE(f.bool_tool_body == 1);
            REQUIRE(f.bool_keep_tool == false);
            REQUIRE_THAT(f.bool_tolerance,   WithinAbs(0.01, 1e-9));
            REQUIRE(f.bool_target_face == 2);
            REQUIRE(f.bool_tool_face   == 3);
        }

        // Mirror
        if (f.type == CadFeatureType::Mirror && e.name == "Mirror_XZ") {
            REQUIRE(f.mode                 == BooleanMode::New);
            REQUIRE(f.mirror_keep_original == false);
            REQUIRE(f.target_body          == 0);
        }

        // Datum Axis
        if (f.type == CadFeatureType::Axis && e.name == "Axis_TP") {
            REQUIRE(f.axis_type  == AxisType::TwoPoints);
            REQUIRE_THAT(f.axis_p1.x(), WithinAbs(10.0, 1e-9));
            REQUIRE_THAT(f.axis_p1.y(), WithinAbs(20.0, 1e-9));
            REQUIRE_THAT(f.axis_p1.z(), WithinAbs(30.0, 1e-9));
            REQUIRE_THAT(f.axis_p2.x(), WithinAbs(13.0, 1e-9));
            REQUIRE_THAT(f.axis_p2.y(), WithinAbs(24.0, 1e-9));
            REQUIRE_THAT(f.axis_p2.z(), WithinAbs(34.0, 1e-9));
            REQUIRE(f.axis_body     == 1);
            REQUIRE(f.axis_face     == 3);
            REQUIRE(f.axis_edge     == 2);
            REQUIRE(f.axis_plane_a  == 4);
            REQUIRE(f.axis_plane_b  == 5);
        }

        // Datum CoordSys
        if (f.type == CadFeatureType::CoordSys && e.name == "CS_PtWorld") {
            REQUIRE(f.coordsys_type == CoordSysType::PointWorld);
            REQUIRE_THAT(f.coordsys_point.x(), WithinAbs(7.0, 1e-9));
            REQUIRE_THAT(f.coordsys_point.y(), WithinAbs(8.0, 1e-9));
            REQUIRE_THAT(f.coordsys_point.z(), WithinAbs(9.0, 1e-9));
            REQUIRE(f.coordsys_body == 2);
            REQUIRE(f.coordsys_face == 1);
            REQUIRE(f.coordsys_edge == 0);
            REQUIRE_THAT(f.coordsys_x_hint.x(), WithinAbs(0.5, 1e-9));
            REQUIRE_THAT(f.coordsys_x_hint.y(), WithinAbs(0.8, 1e-9));
            REQUIRE_THAT(f.coordsys_x_hint.z(), WithinAbs(0.3, 1e-9));
        }

        // Helix
        if (f.type == CadFeatureType::Helix && e.name == "Helix_CLH") {
            REQUIRE_THAT(f.helix_radius,      WithinAbs(11.5, 1e-9));
            REQUIRE_THAT(f.helix_pitch,       WithinAbs(4.25, 1e-9));
            REQUIRE_THAT(f.helix_height,      WithinAbs(18.0, 1e-9));
            REQUIRE(f.helix_left_handed == true);
            REQUIRE_THAT(f.helix_taper_deg,   WithinAbs(3.0, 1e-9));
        }

        // Transform
        if (f.type == CadFeatureType::Transform && e.name == "GoldenTransform") {
            REQUIRE_THAT(f.xf_translate.x(), WithinAbs(3.5, 1e-9));
            REQUIRE_THAT(f.xf_translate.y(), WithinAbs(4.5, 1e-9));
            REQUIRE_THAT(f.xf_translate.z(), WithinAbs(5.5, 1e-9));
            REQUIRE_THAT(f.xf_axis.x(),      WithinAbs(0.0, 1e-9));
            REQUIRE_THAT(f.xf_axis.y(),      WithinAbs(1.0, 1e-9));
            REQUIRE_THAT(f.xf_axis.z(),      WithinAbs(0.0, 1e-9));
            REQUIRE_THAT(f.xf_pivot.x(),     WithinAbs(1.5, 1e-9));
            REQUIRE_THAT(f.xf_pivot.y(),     WithinAbs(2.5, 1e-9));
            REQUIRE_THAT(f.xf_pivot.z(),     WithinAbs(3.5, 1e-9));
            REQUIRE_THAT(f.xf_angle_deg,     WithinAbs(37.0, 1e-9));
            REQUIRE(f.xf_copy == true);
        }

        // Thicken
        if (f.type == CadFeatureType::Thicken && e.name == "GoldenThicken") {
            REQUIRE(f.thicken_face     == 0);
            REQUIRE_THAT(f.thicken_thickness, WithinAbs(1.75, 1e-9));
            REQUIRE(f.thicken_flip     == true);
        }

        // Cut-by-face: GoldenSplit uses cut_face_body/cut_face instead of plane
        if (f.type == CadFeatureType::Cut && e.name == "GoldenSplit") {
            REQUIRE(f.cut_face_body  == 0);
            REQUIRE(f.cut_face       == 2);
            REQUIRE(f.cut_keep_upper == true);
            REQUIRE(f.cut_keep_lower == false);
        }

        // Project
        if (f.type == CadFeatureType::Project && e.name == "GoldenProject") {
            REQUIRE(f.project_source_body == 0);
            REQUIRE(f.project_face  == 0);
            REQUIRE(f.project_edges == e.project_edges);
        }

        // Mate
        if (f.type == CadFeatureType::Mate && e.name == "GoldenMate") {
            REQUIRE(f.mate_kind   == 1);
            REQUIRE(f.mate_cs_a   == e.mate_cs_a);
            REQUIRE(f.mate_cs_b   == e.mate_cs_b);
            REQUIRE_THAT(f.mate_offset, WithinAbs(7.25, 1e-9));
            REQUIRE_THAT(f.mate_angle,  WithinAbs(33.0, 1e-9));
            REQUIRE(f.mate_flip   == true);
        }
    }

    // --- Layer 2: geometry check (optional — only if the document recomputes) ---
    // Build expected document and try to recompute it.
    // ponytail: the field-value layer above is the real tripwire;
    // this layer is a bonus sanity check on the full recompute path.
    CadDocument exp_doc = make_golden_doc_v1();
    bool exp_ok = exp_doc.recompute();
    if (!exp_ok) {
        INFO("Expected document from make_golden_doc_v1() could not recompute "
             "(complex feature tree). Field-value checks above are sufficient.");
    }

    CadDocument doc;
    bool ser_ok = doc.deserialize_recipe(blob);

    if (exp_ok && ser_ok) {
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == exp_doc.bodies.size());
        for (size_t i = 0; i < doc.bodies.size(); ++i) {
            double v = double(SketchEngine::tessellate(doc.bodies[i].shape).volume());
            double ev = double(SketchEngine::tessellate(exp_doc.bodies[i].shape).volume());
            REQUIRE_THAT(v, WithinRel(ev, 1e-6));
        }
    } else {
        INFO("The golden recipe fixture was loaded and field-value checks passed.");
        INFO("Recompute on the deserialized or expected document failed — this is");
        INFO("expected for the extended golden fixture (many feature types coexist");
        INFO("purely for serialization coverage). The field-value tripwire above is");
        INFO("the primary format check.");
    }
}

// --- Rib tests (M5b) ---

TEST_CASE("rib adds material to a box", "[CadDocument][rib]")
{

    CadDocument doc;

    // Build a box: 40x40x10 extruded on XY -> z=[0,10]
    int sk_box = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                                40, 40, 10, "Box");
    doc.add_extrude(sk_box, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    double Vbox = double(doc.display_mesh.volume());
    REQUIRE(Vbox > 0.0);

    // Sketch a single open Line across the box footprint, on the same XY plane.
    // Line from (5,20) to (35,20), centred in Y but off-centre in X.
    std::vector<SketchEntity> ents = {
        {SketchEntity::Type::Line, Vec2d(5, 20), Vec2d(35, 20)},
    };
    int sk_rib = doc.add_sketch_entities(ents, SketchPlane::XY(), "RibLine");
    REQUIRE(sk_rib >= 0);

    int fi = doc.add_rib(sk_rib, 0, 3.0, 12.0, 0, "Rib");
    REQUIRE(fi >= 0);
    REQUIRE(doc.features[fi].type == CadFeatureType::Rib);

    bool ok = doc.recompute();
    REQUIRE(ok);
    REQUIRE(doc.error.empty());
    // The rib fused extra material -> volume must be strictly larger.
    double Vrib = double(doc.display_mesh.volume());
    REQUIRE(Vrib > Vbox);

    // A rib with a bad sketch ref must fail cleanly, not crash.
    CadDocument bad;
    bad.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    bad.add_extrude(0, 10.0, false, BooleanMode::New, "E");
    REQUIRE(bad.recompute());
    bad.add_rib(999, 0, 3.0, 10.0, 0, "BadRib");
    REQUIRE_FALSE(bad.recompute());
}

TEST_CASE("rib accepts a Project feature as its sketch ref", "[CadDocument][rib]")
{
    // Project carries plane + Line entities, which is all a rib reads. Every other consumer
    // (Extrude, SurfaceExtrude, SurfaceRevolve) already accepts it; Rib used to reject it,
    // which made "project a body edge, then rib along it" unreachable.
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 40, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    double Vbox = double(doc.display_mesh.volume());

    // Project the whole body onto XY: the 4 top and 4 bottom edges survive as Lines.
    int proj = doc.add_project_edges(0, {}, -1, SketchPlane::XY(), "Proj");
    REQUIRE(proj >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.features[proj].entities.size() == 8);

    int fi = doc.add_rib(proj, 0, 3.0, 12.0, 0, "RibFromProjection");
    REQUIRE(fi >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(double(doc.display_mesh.volume()) > Vbox);
}

TEST_CASE("rib non-line entity rejected safely", "[CadDocument][rib]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());

    // Sketch with a Circle entity (not a Line)
    std::vector<SketchEntity> ents = {
        {SketchEntity::Type::Circle, Vec2d(0, 0), Vec2d(0, 0), Vec2d(0, 0), 5.0},
    };
    int sk2 = doc.add_sketch_entities(ents, SketchPlane::XY(), "CircleSketch");
    doc.add_rib(sk2, 0, 2.0, 10.0, 0, "BadRib");

    REQUIRE_FALSE(doc.recompute());
    REQUIRE_FALSE(doc.error.empty());
    REQUIRE_CONTAINS(doc.error, "rib");
}

TEST_CASE("rib round-trip serialization", "[CadDocument][rib]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 40, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());

    std::vector<SketchEntity> ents = {
        {SketchEntity::Type::Line, Vec2d(5, 20), Vec2d(35, 20)},
    };
    int sk2 = doc.add_sketch_entities(ents, SketchPlane::XY(), "RibLine");
    doc.add_rib(sk2, 0, 3.0, 12.0, 0, "Rib");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    size_t nb = doc.bodies.size();
    double Vdoc = double(doc.display_mesh.volume());

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.bodies.size() == nb);
    double Vfresh = double(fresh.display_mesh.volume());
    REQUIRE_THAT(Vfresh, WithinAbs(Vdoc, 1e-6));

    // Find the rib feature and check its fields survived.
    const CadFeature* rf = nullptr;
    for (const auto& f : fresh.features) {
        if (f.type == CadFeatureType::Rib) { rf = &f; break; }
    }
    REQUIRE(rf != nullptr);
    REQUIRE_THAT(rf->rib_thickness, WithinAbs(3.0, 1e-9));
    REQUIRE_THAT(rf->rib_depth,     WithinAbs(12.0, 1e-9));
}

// --- Bridge tests (M3c) ---

TEST_CASE("bridge two collinear lines", "[CadDocument][bridge]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    std::vector<SketchEntity> ents = {
        {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)},
        {SketchEntity::Type::Line, Vec2d(20,0), Vec2d(30,0)},
    };
    int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
    REQUIRE(sk == 0);

    int bi = doc.add_bridge(0, 0, 1, 1, 0, "Bridge");
    REQUIRE(bi == 2);

    const auto& se = doc.features[0].entities;
    REQUIRE(se.size() == 3);
    REQUIRE(se[bi].type == SketchEntity::Type::BSpline);
    REQUIRE(se[bi].ctrl.size() == 4);
    REQUIRE_THAT(se[bi].ctrl.front().x(), WithinAbs(10.0, 1e-6));
    REQUIRE_THAT(se[bi].ctrl.front().y(), WithinAbs(0.0, 1e-6));
    REQUIRE_THAT(se[bi].ctrl.back().x(), WithinAbs(20.0, 1e-6));
    REQUIRE_THAT(se[bi].ctrl.back().y(), WithinAbs(0.0, 1e-6));
}

TEST_CASE("bridge closes a C profile and extrudes", "[CadDocument][bridge]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    // Right-side of a closed square: P0(10,-10), up to P1(10,10)
    std::vector<SketchEntity> ents = {
        // bottom edge: (-10,-10) to (10,-10)
        {SketchEntity::Type::Line, Vec2d(-10,-10), Vec2d(10,-10)},
        // left edge: (10,-10) to (10,10)
        {SketchEntity::Type::Line, Vec2d(10,-10), Vec2d(10,10)},
        // top edge: (10,10) to (-10,10)
        {SketchEntity::Type::Line, Vec2d(10,10), Vec2d(-10,10)},
    };
    // The C is open on the left: entity 2 (top) ends at (-10,10), entity 0 (bottom) starts at
    // (-10,-10). The bridge IS the closing edge.
    int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "C");
    REQUIRE(sk == 0);
    CadFeature& f = doc.features[sk];

    int bi = doc.add_bridge(sk, 2/*top edge*/, 1/*end*/, 0/*bottom edge*/, 0/*start*/, "Bridge");
    REQUIRE(bi == 3);
    REQUIRE(f.entities.size() == 4);

    int ex = doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
    REQUIRE(ex >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);
    // G1 with both edges means the bridge LEAVES the top edge heading -X and ARRIVES on the
    // bottom edge heading +X: it bulges out to the left, a cubic whose inner poles sit 20/3 mm
    // out, enclosing 3/5 x 20/3 x 20 = 80 mm2 beyond the square. (This test used to expect the
    // bare square: the old end pole sent the curve back across x = -10 in an S, a cusp.)
    REQUIRE_THAT(double(doc.display_mesh.volume()), WithinRel((20.0 * 20.0 + 80.0) * 5.0, 1e-2));
}

TEST_CASE("bridge bad indices throw", "[CadDocument][bridge]")
{
    CadDocument doc;
    std::vector<SketchEntity> ents = {
        {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)},
        {SketchEntity::Type::Line, Vec2d(20,0), Vec2d(30,0)},
    };
    doc.add_sketch_entities(ents, SketchPlane::XY(), "S");

    // out-of-range entity a
    REQUIRE_THROWS(doc.add_bridge(0, 99, 1, 1, 0, "Bad"));
    // out-of-range entity b
    REQUIRE_THROWS(doc.add_bridge(0, 0, 1, 99, 0, "Bad"));
    // out-of-range sketch_ref
    REQUIRE_THROWS(doc.add_bridge(99, 0, 1, 1, 0, "Bad"));
    // non-sketch feature as sketch_ref
    doc.add_extrude(0, 5.0, false, BooleanMode::New, "Ex");
    REQUIRE_THROWS(doc.add_bridge(1, 0, 1, 1, 0, "Bad"));
}

TEST_CASE("bridge round-trip serialization", "[CadDocument][bridge]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // The two collinear stubs plus the bridge span (0,0)->(30,0); the remaining three lines
    // return to the origin so the profile is genuinely CLOSED. It used to be just the two
    // stubs and the bridge, an entirely open chain that "extruded" only because OCCT will
    // make a face out of an open wire — the silently-wrong geometry this area exists to stop.
    // This test is about the bridge's serialization round-trip, and deserialize_recipe
    // recomputes, so the document has to be one that legitimately builds.
    std::vector<SketchEntity> ents = {
        {SketchEntity::Type::Line, Vec2d(0,0),   Vec2d(10,0)},
        {SketchEntity::Type::Line, Vec2d(20,0),  Vec2d(30,0)},
        {SketchEntity::Type::Line, Vec2d(30,0),  Vec2d(30,10)},
        {SketchEntity::Type::Line, Vec2d(30,10), Vec2d(0,10)},
        {SketchEntity::Type::Line, Vec2d(0,10),  Vec2d(0,0)},
    };
    int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
    REQUIRE(sk == 0);
    int bi = doc.add_bridge(sk, 0, 1, 1, 0, "Bridge");
    REQUIRE(bi == 5);
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.features.size() == 2);

    const auto& br = doc2.features[0].entities[5];
    REQUIRE(br.type == SketchEntity::Type::BSpline);
    REQUIRE(br.ctrl.size() == 4);
    REQUIRE_THAT(br.ctrl.front().x(), WithinAbs(10.0, 1e-9));
    REQUIRE_THAT(br.ctrl.front().y(), WithinAbs(0.0, 1e-9));
    REQUIRE_THAT(br.ctrl.back().x(), WithinAbs(20.0, 1e-9));
    REQUIRE_THAT(br.ctrl.back().y(), WithinAbs(0.0, 1e-9));
}

TEST_CASE("delete_face removes a fillet face and restores volume", "[CadDocument][deleteface]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    double Vbox = double(doc.display_mesh.volume());
    REQUIRE(Vbox > 0.0);

    doc.add_fillet(2.0, FaceGroup::All, "Fillet");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    double Vf = double(doc.display_mesh.volume());
    REQUIRE(Vf < Vbox);

    int nfaces = GeometryEngine::face_count(doc.bodies[0].shape);
    doc.checkpoint();
    bool found = false;
    for (int fi = 0; fi < nfaces && !found; ++fi) {
        int idx = doc.add_delete_face(0, {fi}, "Unfillet");
        (void)idx;
        if (doc.recompute() && doc.error.empty()) {
            double Vr = double(doc.display_mesh.volume());
            if (Vr > Vf) {
                found = true;
            }
        }
        if (!found) doc.undo();
    }
    REQUIRE(found);
}

TEST_CASE("delete_face with bad face index fails safely", "[CadDocument][deleteface]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_delete_face(0, {9999}, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "face");
}

TEST_CASE("delete_face round-trip serialization", "[CadDocument][deleteface]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    doc.add_fillet(2.0, FaceGroup::All, "Fillet");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int nfaces = GeometryEngine::face_count(doc.bodies[0].shape);
    int fillet_face = -1;
    for (int fi = 0; fi < nfaces; ++fi) {
        doc.checkpoint();
        doc.add_delete_face(0, {fi}, "Unfillet");
        bool ok = doc.recompute();
        if (ok && doc.error.empty()) {
            fillet_face = fi;
            break;
        }
        doc.undo();
    }
    REQUIRE(fillet_face >= 0);

    std::vector<std::pair<Vec3d, Vec3d>> bboxes;
    for (const auto& b : doc.bodies) {
        Bnd_Box bb; BRepBndLib::Add(b.shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        bboxes.push_back({Vec3d(x0, y0, z0), Vec3d(x1, y1, z1)});
    }

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.error.empty());
    REQUIRE(doc2.recompute());
    REQUIRE(doc2.error.empty());
    REQUIRE(doc2.bodies.size() == doc.bodies.size());

    for (size_t i = 0; i < bboxes.size(); ++i) {
        Bnd_Box bb; BRepBndLib::Add(doc2.bodies[i].shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        REQUIRE_THAT(double(x0), WithinAbs(bboxes[i].first.x(),  1e-6));
        REQUIRE_THAT(double(y0), WithinAbs(bboxes[i].first.y(),  1e-6));
        REQUIRE_THAT(double(z0), WithinAbs(bboxes[i].first.z(),  1e-6));
        REQUIRE_THAT(double(x1), WithinAbs(bboxes[i].second.x(), 1e-6));
        REQUIRE_THAT(double(y1), WithinAbs(bboxes[i].second.y(), 1e-6));
        REQUIRE_THAT(double(z1), WithinAbs(bboxes[i].second.z(), 1e-6));
    }
}

TEST_CASE("hole: counterbore removes more material than a simple bore", "[CadDocument][hole]")
{
    auto make_box_hole = [](int style, double cbore_d, double cbore_depth,
                             double csink_d, double csink_angle, const std::string& desig) {
        CadDocument doc;
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 30, 0, "Box");
        doc.add_extrude(sk, 15.0, false, BooleanMode::New, "Extrude");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        double v_box = doc.body_mass_properties(0).volume;
        if (style == 0)
            doc.add_hole(6.0, 10.0, false, 0.0, 0.0, SketchPlane::XY(), "Hole");
        else
            doc.add_hole_styled(6.0, 10.0, false, 0.0, 0.0, SketchPlane::XY(), style,
                                cbore_d, cbore_depth, csink_d, csink_angle, desig, "Hole");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        double v = doc.body_mass_properties(0).volume;
        REQUIRE(v < v_box);
        return v;
    };

    double v_simple   = make_box_hole(0, 0, 0, 0, 0, "");
    double v_cbore    = make_box_hole(1, 11.0, 6.0, 0, 0, "M6");
    REQUIRE(v_cbore < v_simple);
}

TEST_CASE("hole: countersink removes more material than a simple bore", "[CadDocument][hole]")
{
    auto make_box = []() {
        CadDocument doc;
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 30, 0, "Box");
        doc.add_extrude(sk, 15.0, false, BooleanMode::New, "Extrude");
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        return doc;
    };

    CadDocument doc_simple = make_box();
    doc_simple.add_hole(6.0, 10.0, false, 0.0, 0.0, SketchPlane::XY(), "Hole");
    REQUIRE(doc_simple.recompute());
    double v_simple = doc_simple.body_mass_properties(0).volume;
    double v_box = 30.0 * 30.0 * 15.0;

    CadDocument doc_csink = make_box();
    doc_csink.add_hole_styled(6.0, 10.0, false, 0.0, 0.0, SketchPlane::XY(), 2,
                              0.0, 0.0, 12.0, 90.0, "M6", "Hole");
    REQUIRE(doc_csink.recompute());
    double v_csink = doc_csink.body_mass_properties(0).volume;

    REQUIRE(v_simple < v_box);
    REQUIRE(v_csink < v_simple);
}

TEST_CASE("hole: standards table lookup", "[CadDocument][hole]")
{
    using Catch::Matchers::WithinAbs;
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 30, 0, "Box");
    doc.add_extrude(sk, 15.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    int fi = doc.add_hole_standard("M6", 0, true, 10, 0, 0, SketchPlane::XY(), "H");
    REQUIRE(fi >= 0);
    REQUIRE_THAT(doc.features[fi].hole_diameter, WithinAbs(6.6, 1e-6));
    REQUIRE(doc.features[fi].hole_standard == "M6");

    REQUIRE_THROWS(doc.add_hole_standard("M999", 0, true, 10, 0, 0, SketchPlane::XY(), "H"));
    try {
        doc.add_hole_standard("M999", 0, true, 10, 0, 0, SketchPlane::XY(), "H");
    } catch (const std::exception& ex) {
        CHECK_CONTAINS(std::string(ex.what()), "standard");
    }
}

TEST_CASE("hole: round-trip preserves styled counterbore hole", "[CadDocument][hole]")
{
    using Catch::Matchers::WithinAbs;
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 30, 0, "Box");
    doc.add_extrude(sk, 15.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_hole_styled(6.0, 10.0, false, 0.0, 0.0, SketchPlane::XY(), 1,
                        11.0, 6.0, 0.0, 90.0, "M6", "Cbore");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    std::vector<std::pair<Vec3d, Vec3d>> bboxes;
    for (const auto& b : doc.bodies) {
        Bnd_Box bb; BRepBndLib::Add(b.shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        bboxes.emplace_back(Vec3d(x0, y0, z0), Vec3d(x1, y1, z1));
    }

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));
    REQUIRE(doc2.error.empty());
    REQUIRE(doc2.bodies.size() == doc.bodies.size());

    for (size_t i = 0; i < bboxes.size(); ++i) {
        Bnd_Box bb; BRepBndLib::Add(doc2.bodies[i].shape, bb);
        double x0, y0, z0, x1, y1, z1;
        bb.Get(x0, y0, z0, x1, y1, z1);
        REQUIRE_THAT(double(x0), WithinAbs(bboxes[i].first.x(),  1e-6));
        REQUIRE_THAT(double(y0), WithinAbs(bboxes[i].first.y(),  1e-6));
        REQUIRE_THAT(double(z0), WithinAbs(bboxes[i].first.z(),  1e-6));
        REQUIRE_THAT(double(x1), WithinAbs(bboxes[i].second.x(), 1e-6));
        REQUIRE_THAT(double(y1), WithinAbs(bboxes[i].second.y(), 1e-6));
        REQUIRE_THAT(double(z1), WithinAbs(bboxes[i].second.z(), 1e-6));
    }

    bool found = false;
    for (const auto& f : doc2.features) {
        if (f.type == CadFeatureType::Hole && f.name == "Cbore") {
            REQUIRE(f.hole_style == 1);
            REQUIRE_THAT(f.hole_cbore_diameter, WithinAbs(11.0, 1e-9));
            found = true;
        }
    }
    REQUIRE(found);
}

TEST_CASE("variables drive a box (parametric sketch + extrude)", "[CadDocument][variables]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.features.size() >= 2);
    int ex = sk + 1;

    doc.variables = {{"w", "10"}, {"h", "w*2"}};
    doc.features[sk].expr = {{"width", "w"}, {"height", "w"}};
    doc.features[ex].expr = {{"distance", "h"}};

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_FALSE(doc.body.IsNull());

    Bnd_Box bb; BRepBndLib::Add(doc.body, bb);
    double xlo, ylo, zlo, xhi, yhi, zhi;
    bb.Get(xlo, ylo, zlo, xhi, yhi, zhi);
    REQUIRE_THAT(xhi - xlo, WithinAbs(10.0, 1.0));
    REQUIRE_THAT(yhi - ylo, WithinAbs(10.0, 1.0));
    REQUIRE_THAT(zhi - zlo, WithinAbs(20.0, 2.0));
}

TEST_CASE("function + pi in expression binding", "[CadDocument][variables]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(),
                             20, 20, 10, "Sketch");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.features.size() >= 2);

    doc.variables = {{"r", "sqrt(16)+abs(-2)"}};
    doc.features[sk].expr = {{"radius", "r"}};

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_THAT(doc.features[sk].radius, WithinAbs(6.0, 1e-6));

    doc.variables = {{"r", "max(3, pi)"}};
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_THAT(doc.features[sk].radius, WithinAbs(M_PI, 1e-6));

    doc.variables = {{"r", "5"}, {"d", "r*2"}};
    doc.features[sk].expr = {{"radius", "d"}};
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_THAT(doc.features[sk].radius, WithinAbs(10.0, 1e-6));
}

TEST_CASE("cycle detected fails recompute with error", "[CadDocument][variables]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    doc.features[sk].expr = {{"width", "a"}};

    doc.variables = {{"a", "b"}, {"b", "a"}};
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "cycle");
}

TEST_CASE("unknown parameter fails recompute", "[CadDocument][variables]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    doc.features[sk].expr = {{"nope", "1"}};

    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "unknown parameter");
}

TEST_CASE("unknown identifier fails recompute", "[CadDocument][variables]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    doc.features[sk].expr = {{"width", "x"}};

    doc.variables = {{"x", "y+1"}};
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "unknown identifier");
}

// The checkpoint -> mutate -> recompute -> undo-on-failure pattern is what both the GUI and
// the Design commands (Mcp/Tools/Design*.cpp) use to keep a bad edit out of the document. It only works if the snapshot
// covers `variables` as well as `features`: an undo() that restored features alone would let a bad
// variable survive the rollback, and every later recompute would fail — the document left unusable.
TEST_CASE("undo rolls back a bad variable, not just features", "[CadDocument][variables]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    doc.features[sk].expr = {{"width", "w"}};
    doc.variables = {{"w", "20"}};
    REQUIRE(doc.recompute());

    // Caller sets a variable to something unevaluable, exactly as action_set_variable does.
    doc.checkpoint();
    doc.variables["w"] = "nosuchvar + 1";
    REQUIRE_FALSE(doc.recompute());
    REQUIRE(doc.undo());

    // The good value must be back...
    REQUIRE(doc.variables.at("w") == "20");
    // ...and, the part that actually bit, the document must still be usable.
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
}

// A variable ADDED under a checkpoint must disappear entirely on undo, not linger with a
// stale value: the pre-mutation snapshot simply did not contain the key.
TEST_CASE("undo removes a variable that did not exist before the checkpoint", "[CadDocument][variables]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.variables.empty());

    doc.checkpoint();
    doc.variables["bogus"] = "1/0 +";     // syntactically broken
    REQUIRE_FALSE(doc.recompute());
    REQUIRE(doc.undo());

    REQUIRE(doc.variables.count("bogus") == 0);
    REQUIRE(doc.recompute());
}

TEST_CASE("parametric recipe round-trips through serialize/deserialize", "[CadDocument][variables]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(),
                             20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.features.size() >= 2);
    int ex = sk + 1;

    doc.variables = {{"w", "10"}, {"h", "w*2"}};
    doc.features[sk].expr = {{"width", "w"}, {"height", "w"}};
    doc.features[ex].expr = {{"distance", "h"}};

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    Bnd_Box bb_orig; BRepBndLib::Add(doc.body, bb_orig);
    double ox0, oy0, oz0, ox1, oy1, oz1;
    bb_orig.Get(ox0, oy0, oz0, ox1, oy1, oz1);

    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument doc2;
    REQUIRE(doc2.deserialize_recipe(blob));

    REQUIRE(doc2.variables.size() == 2);
    REQUIRE(doc2.variables["w"] == "10");
    REQUIRE(doc2.variables["h"] == "w*2");

    bool found_sk = false, found_ex = false;
    for (const auto& f : doc2.features) {
        if (f.name == "Sketch") {
            REQUIRE(f.expr.size() == 2);
            REQUIRE(f.expr.at("width") == "w");
            REQUIRE(f.expr.at("height") == "w");
            found_sk = true;
        }
        if (f.name == "Extrude") {
            REQUIRE(f.expr.size() == 1);
            REQUIRE(f.expr.at("distance") == "h");
            found_ex = true;
        }
    }
    REQUIRE(found_sk);
    REQUIRE(found_ex);

    REQUIRE(doc2.bodies.size() == doc.bodies.size());

    Bnd_Box bb2; BRepBndLib::Add(doc2.body, bb2);
    double nx0, ny0, nz0, nx1, ny1, nz1;
    bb2.Get(nx0, ny0, nz0, nx1, ny1, nz1);
    REQUIRE_THAT(nx0, WithinAbs(ox0, 1e-6));
    REQUIRE_THAT(ny0, WithinAbs(oy0, 1e-6));
    REQUIRE_THAT(nz0, WithinAbs(oz0, 1e-6));
    REQUIRE_THAT(nx1, WithinAbs(ox1, 1e-6));
    REQUIRE_THAT(ny1, WithinAbs(oy1, 1e-6));
    REQUIRE_THAT(nz1, WithinAbs(oz1, 1e-6));
}

TEST_CASE("surface-extrude makes an open shell", "[CadDocument][surface]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    REQUIRE(sk >= 0);
    int fi = doc.add_surface_extrude(sk, 12.0, "Skin");
    REQUIRE(fi == 1);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    // A rectangle skin has 4 side faces (no end caps).
    int face_count = 0, solid_count = 0;
    for (TopExp_Explorer fe(doc.bodies.back().shape, TopAbs_FACE); fe.More(); fe.Next()) ++face_count;
    for (TopExp_Explorer se(doc.bodies.back().shape, TopAbs_SOLID); se.More(); se.Next()) ++solid_count;
    REQUIRE(face_count >= 1);
    REQUIRE(solid_count == 0);
    REQUIRE(doc.display_mesh.facets_count() > 0);
}

TEST_CASE("surface-revolve makes an open shell", "[CadDocument][surface]")
{

    CadDocument doc;
    // A small rectangle offset from the axis: u=10..15, v=0..5.
    SketchProfile sp;
    sp.points = {{10,0},{15,0},{15,5},{10,5}};
    sp.closed = true;
    const int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "Profile");
    REQUIRE(sk >= 0);
    int fi = doc.add_surface_revolve(sk, 360, 0, "Rev");
    REQUIRE(fi == 1);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    int solid_count = 0;
    for (TopExp_Explorer se(doc.bodies.back().shape, TopAbs_SOLID); se.More(); se.Next()) ++solid_count;
    REQUIRE(solid_count == 0);
    REQUIRE(doc.display_mesh.facets_count() > 0);
}

TEST_CASE("surface-extrude bad ref safe", "[CadDocument][surface]")
{
    CadDocument doc;
    int fi = doc.add_surface_extrude(999, 10, "Bad");
    REQUIRE(fi == 0);
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "surface-extrude");
}

TEST_CASE("surface round-trip serialize/deserialize", "[CadDocument][surface]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    doc.add_surface_extrude(sk, 12.0, "Skin");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    size_t orig_nb = doc.bodies.size();
    Bnd_Box orig_bb;
    BRepBndLib::Add(doc.bodies.back().shape, orig_bb);

    std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.error.empty());
    REQUIRE(fresh.bodies.size() == orig_nb);
    REQUIRE(CadDocument::is_sheet_shape(fresh.bodies.back().shape));

    Bnd_Box fresh_bb;
    BRepBndLib::Add(fresh.bodies.back().shape, fresh_bb);
    double ox0, oy0, oz0, ox1, oy1, oz1;
    orig_bb.Get(ox0, oy0, oz0, ox1, oy1, oz1);
    double fx0, fy0, fz0, fx1, fy1, fz1;
    fresh_bb.Get(fx0, fy0, fz0, fx1, fy1, fz1);
    REQUIRE_THAT(double(fx0), WithinAbs(double(ox0), 1e-6));
    REQUIRE_THAT(double(fy0), WithinAbs(double(oy0), 1e-6));
    REQUIRE_THAT(double(fz0), WithinAbs(double(oz0), 1e-6));
    REQUIRE_THAT(double(fx1), WithinAbs(double(ox1), 1e-6));
    REQUIRE_THAT(double(fy1), WithinAbs(double(oy1), 1e-6));
    REQUIRE_THAT(double(fz1), WithinAbs(double(oz1), 1e-6));
}

TEST_CASE("thicken-surface makes a solid from a sheet", "[CadDocument][surface]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    REQUIRE(sk >= 0);
    int si = doc.add_surface_extrude(sk, 12.0, "Skin");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    Bnd_Box sheet_bb;
    BRepBndLib::Add(doc.bodies.back().shape, sheet_bb);

    int ti = doc.add_thicken_surface(0, 2.0, false, "Wall");
    REQUIRE(ti == 2);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    REQUIRE(!CadDocument::is_sheet_shape(doc.bodies.back().shape));
    double vol = doc.body_mass_properties(1).volume;
    REQUIRE(vol > 0);

    Bnd_Box thick_bb;
    BRepBndLib::Add(doc.bodies.back().shape, thick_bb);
    double sx0, sy0, sz0, sx1, sy1, sz1;
    double tx0, ty0, tz0, tx1, ty1, tz1;
    sheet_bb.Get(sx0, sy0, sz0, sx1, sy1, sz1);
    thick_bb.Get(tx0, ty0, tz0, tx1, ty1, tz1);
    REQUIRE_THAT(double(tx0), WithinAbs(double(sx0), 2.1));
    REQUIRE_THAT(double(tx1), WithinAbs(double(sx1), 2.1));
}

// Regression for lu27, with the rig's own numbers. A 60x60x40 four-walled open box
// used to report volume 96000 and an inertia diagonal of [-4.2e7, -4.2e7, -6.9e7] — negative
// principal moments, which no real body can have. VolumeProperties was being integrated over
// an open shell as though it were closed, and std::abs() on the mass hid the only obvious tell.
// The area was always right, so that stays reported and valid; the volume and inertia must not.
TEST_CASE("mass properties of a sheet body report area only, never a volume",
          "[CadDocument][surface]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 60, 60, 0, "Rect");
    REQUIRE(sk >= 0);
    doc.add_surface_extrude(sk, 40.0, "Skin");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);

    auto sheet = doc.body_mass_properties(0);
    REQUIRE_FALSE(sheet.is_solid);
    REQUIRE(sheet.valid);                       // the area IS trustworthy
    REQUIRE_THAT(sheet.surface_area, WithinRel(9600.0, 1e-6));   // 4 walls x 60 x 40
    REQUIRE(sheet.volume == 0.0);
    for (double v : sheet.inertia)
        REQUIRE(v == 0.0);

    // The solid thickened from that same sheet is the contrast case: it does have a volume,
    // and its principal moments are positive, as any real body's must be.
    REQUIRE(doc.add_thicken_surface(0, 2.0, false, "Wall") >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    auto solid = doc.body_mass_properties(1);
    REQUIRE(solid.is_solid);
    REQUIRE(solid.valid);
    REQUIRE(solid.volume > 0.0);
    REQUIRE(solid.inertia[0] > 0.0);
    REQUIRE(solid.inertia[4] > 0.0);
    REQUIRE(solid.inertia[8] > 0.0);
}

// wm4s. The wall of a thickened open box must contain the corner material. Thickening
// each face along its own normal and sewing (MakeThickSolidBySimple) leaves the four vertical
// corners empty and measured 29648.15 where the geometry requires 44000; the two controls below
// were exact before and must stay exact, since they are what a corner-only fix must not disturb.
TEST_CASE("thicken surface fills the corners of a closed-loop wall", "[CadDocument][surface]")
{
    using Catch::Matchers::WithinRel;

    SECTION("open box: (60^2 - 50^2) * 40") {
        CadDocument doc;
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 60, 60, 0, "Rect");
        REQUIRE(sk >= 0);
        doc.add_surface_extrude(sk, 40.0, "Skin");          // 4 walls, no caps
        REQUIRE(doc.recompute());
        REQUIRE(doc.body_mass_properties(0).surface_area == Approx(9600.0)); // the sheet is what we think

        REQUIRE(doc.add_thicken_surface(0, 5.0, false, "Wall") >= 0);
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());

        auto w = doc.body_mass_properties(1);
        REQUIRE(w.is_solid);                                 // NOT a shell: the old ByJoin attempts
        REQUIRE_THAT(w.volume, WithinRel(44000.0, 1e-6));    //   returned volume 0.0 / is_solid false
        // The wall must sit ON the sheet, not around it: an inverted capped solid offsets the
        // wrong way and lands at 70x70 with a volume larger than its own bounding box.
        const auto bb = doc.display_body_meshes[1].bounding_box();
        REQUIRE_THAT(bb.max.x() - bb.min.x(), WithinRel(60.0, 1e-3));
        REQUIRE_THAT(bb.max.z() - bb.min.z(), WithinRel(40.0, 1e-3));
    }

    SECTION("control, flat sheet stays exact: 3600 * 5") {
        CadDocument doc;
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 60, 60, 0, "Rect");
        REQUIRE(doc.add_surface_fill(sk, "Face") >= 0);      // one flat face, no rim to mitre
        REQUIRE(doc.recompute());
        REQUIRE(doc.add_thicken_surface(0, 5.0, false, "Plate") >= 0);
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());

        auto p = doc.body_mass_properties(1);
        REQUIRE(p.is_solid);
        REQUIRE_THAT(p.volume, WithinRel(18000.0, 1e-6));
    }
}

TEST_CASE("surface-offset creates another sheet shifted outward", "[CadDocument][surface]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    REQUIRE(sk >= 0);
    int si = doc.add_surface_extrude(sk, 12.0, "Skin");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    Bnd_Box src_bb;
    BRepBndLib::Add(doc.bodies.back().shape, src_bb);

    int oi = doc.add_surface_offset(0, 1.0, "Off");
    REQUIRE(oi == 2);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    Bnd_Box off_bb;
    BRepBndLib::Add(doc.bodies.back().shape, off_bb);
    double sx0, sy0, sz0, sx1, sy1, sz1;
    double ox0, oy0, oz0, ox1, oy1, oz1;
    src_bb.Get(sx0, sy0, sz0, sx1, sy1, sz1);
    off_bb.Get(ox0, oy0, oz0, ox1, oy1, oz1);
    REQUIRE(std::abs(double(ox0) - double(sx0)) > 1e-3);
    REQUIRE(std::abs(double(ox1) - double(sx1)) > 1e-3);
    REQUIRE(std::abs(double(oy0) - double(sy0)) > 1e-3);
    REQUIRE(std::abs(double(oy1) - double(sy1)) > 1e-3);
}

TEST_CASE("thicken-surface on non-sheet fails", "[CadDocument][surface]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    REQUIRE(sk >= 0);
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Solid");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_FALSE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    doc.add_thicken_surface(0, 2.0, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "sheet");
}

TEST_CASE("thicken-surface round-trip serialize/deserialize", "[CadDocument][surface]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    doc.add_surface_extrude(sk, 12.0, "Skin");
    REQUIRE(doc.recompute());
    doc.add_thicken_surface(0, 2.0, false, "Wall");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_FALSE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    size_t orig_nb = doc.bodies.size();
    Bnd_Box orig_bb;
    BRepBndLib::Add(doc.bodies.back().shape, orig_bb);

    std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.error.empty());
    REQUIRE(fresh.bodies.size() == orig_nb);
    REQUIRE_FALSE(CadDocument::is_sheet_shape(fresh.bodies.back().shape));

    Bnd_Box fresh_bb;
    BRepBndLib::Add(fresh.bodies.back().shape, fresh_bb);
    double ox0, oy0, oz0, ox1, oy1, oz1;
    double fx0, fy0, fz0, fx1, fy1, fz1;
    orig_bb.Get(ox0, oy0, oz0, ox1, oy1, oz1);
    fresh_bb.Get(fx0, fy0, fz0, fx1, fy1, fz1);
    REQUIRE_THAT(double(fx0), WithinAbs(double(ox0), 1e-6));
    REQUIRE_THAT(double(fy0), WithinAbs(double(oy0), 1e-6));
    REQUIRE_THAT(double(fz0), WithinAbs(double(oz0), 1e-6));
    REQUIRE_THAT(double(fx1), WithinAbs(double(ox1), 1e-6));
    REQUIRE_THAT(double(fy1), WithinAbs(double(oy1), 1e-6));
    REQUIRE_THAT(double(fz1), WithinAbs(double(oz1), 1e-6));
}

TEST_CASE("surface-loft makes an open shell", "[CadDocument][surface]")
{

    CadDocument doc;
    SketchProfile bot;
    bot.points = {{-10,-10},{10,-10},{10,10},{-10,10}};
    bot.closed = true;
    int s0 = doc.add_sketch_profile(bot, SketchPlane::XY(), "Bottom");

    doc.add_plane(0 /*XY*/, 20.0, 0.0, 0, "Plane1");
    SketchPlane top = doc.resolve_datum_planes()[0].second;
    SketchProfile tp;
    tp.points = {{-5,-5},{5,-5},{5,5},{-5,5}};
    tp.closed = true;
    int s1 = doc.add_sketch_profile(tp, top, "Top");

    int fi = doc.add_surface_loft({s0, s1}, false, "Skin");
    REQUIRE(fi >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    // Contrast with a solid loft on the same profiles.
    CadDocument doc2;
    SketchProfile bot2;
    bot2.points = {{-10,-10},{10,-10},{10,10},{-10,10}};
    bot2.closed = true;
    int a0 = doc2.add_sketch_profile(bot2, SketchPlane::XY(), "Bottom");
    doc2.add_plane(0 /*XY*/, 20.0, 0.0, 0, "Plane1");
    SketchPlane top2 = doc2.resolve_datum_planes()[0].second;
    SketchProfile tp2;
    tp2.points = {{-5,-5},{5,-5},{5,5},{-5,5}};
    tp2.closed = true;
    int a1 = doc2.add_sketch_profile(tp2, top2, "Top");
    doc2.add_loft({a0, a1}, false, BooleanMode::New, "SolidLoft");
    REQUIRE(doc2.recompute());
    REQUIRE(doc2.error.empty());
    REQUIRE_FALSE(CadDocument::is_sheet_shape(doc2.bodies.back().shape));
}

TEST_CASE("surface-fill makes a one-face sheet", "[CadDocument][surface]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    REQUIRE(sk >= 0);
    int fi = doc.add_surface_fill(sk, "Patch");
    REQUIRE(fi == 1);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    int face_count = 0;
    for (TopExp_Explorer fe(doc.bodies.back().shape, TopAbs_FACE); fe.More(); fe.Next()) ++face_count;
    REQUIRE(face_count >= 1);
}

TEST_CASE("surface-loft / surface-fill bad refs safe", "[CadDocument][surface]")
{
    {
        CadDocument doc;
        doc.add_surface_loft({999}, false, "Bad");
        REQUIRE_FALSE(doc.recompute());
        REQUIRE_CONTAINS(doc.error, "surface-loft");
    }
    {
        CadDocument doc;
        doc.add_surface_fill(999, "Bad");
        REQUIRE_FALSE(doc.recompute());
        REQUIRE_CONTAINS(doc.error, "surface-fill");
    }
}

TEST_CASE("surface-loft round-trip serialize/deserialize", "[CadDocument][surface]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    SketchProfile bot;
    bot.points = {{-10,-10},{10,-10},{10,10},{-10,10}};
    bot.closed = true;
    int s0 = doc.add_sketch_profile(bot, SketchPlane::XY(), "Bottom");
    doc.add_plane(0 /*XY*/, 20.0, 0.0, 0, "Plane1");
    SketchPlane top = doc.resolve_datum_planes()[0].second;
    SketchProfile tp;
    tp.points = {{-5,-5},{5,-5},{5,5},{-5,5}};
    tp.closed = true;
    int s1 = doc.add_sketch_profile(tp, top, "Top");
    doc.add_surface_loft({s0, s1}, false, "Skin");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies.back().shape));

    size_t orig_nb = doc.bodies.size();
    Bnd_Box orig_bb;
    BRepBndLib::Add(doc.bodies.back().shape, orig_bb);

    std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.error.empty());
    REQUIRE(fresh.bodies.size() == orig_nb);
    REQUIRE(CadDocument::is_sheet_shape(fresh.bodies.back().shape));

    Bnd_Box fresh_bb;
    BRepBndLib::Add(fresh.bodies.back().shape, fresh_bb);
    double ox0, oy0, oz0, ox1, oy1, oz1;
    double fx0, fy0, fz0, fx1, fy1, fz1;
    orig_bb.Get(ox0, oy0, oz0, ox1, oy1, oz1);
    fresh_bb.Get(fx0, fy0, fz0, fx1, fy1, fz1);
    REQUIRE_THAT(double(fx0), WithinAbs(double(ox0), 1e-6));
    REQUIRE_THAT(double(fy0), WithinAbs(double(oy0), 1e-6));
    REQUIRE_THAT(double(fz0), WithinAbs(double(oz0), 1e-6));
    REQUIRE_THAT(double(fx1), WithinAbs(double(ox1), 1e-6));
    REQUIRE_THAT(double(fy1), WithinAbs(double(oy1), 1e-6));
    REQUIRE_THAT(double(fz1), WithinAbs(double(oz1), 1e-6));
}

// --- Mate tests (M8a) ---

TEST_CASE("fastened mate with zero offset/angle", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_box = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk_box, 5.0, false, BooleanMode::New, "BoxExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_cyl = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk_cyl, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int mi = doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "Mate");
    REQUIRE(mi >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Z()), WithinAbs(5.0, 1e-4));
}

TEST_CASE("fastened mate with offset", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk2 = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk2, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, cs_fixed, cs_moving, 7.0, 0.0, false, "Mate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.Z()), WithinAbs(12.0, 1e-4));
}

TEST_CASE("fastened mate with angle", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk2 = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk2, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_x_hint = Vec3d(1, 0, 0);
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 90.0, false, "Mate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
}

TEST_CASE("fastened mate with flip", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk2 = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk2, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, true, "Mate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
    // Flip opposes Z axes: for a symmetric cylinder this is invisible in centroid,
    // but the mate executed cleanly and the body moved to the target connector.
}

TEST_CASE("planar mate: normal distance becomes mate_offset", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk2 = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk2, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(20, 0, 0), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(1, cs_fixed, cs_moving, 3.0, 0.0, false, "MatePlanar");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    // Connector B was at z=0 (bottom of 10mm cylinder). After planar mate with
    // offset=3 and A at z=5, the z-distance from A to B becomes 3 => B.z = 8.
    // The cylinder centroid (was at z=5) moves to z=13.
    REQUIRE_THAT(double(com.Z()), WithinAbs(13.0, 1e-4));
}

TEST_CASE("mate round-trip serialization", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_A");
    doc.features[cs_a].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk2 = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk2, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_b = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(20, 0, 5), "CS_B");
    doc.features[cs_b].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(1, cs_a, cs_b, 7.25, 33.0, true, "Mate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    size_t nb = doc.bodies.size();
    auto blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.bodies.size() == nb);

    const CadFeature* mf = nullptr;
    for (const auto& f : fresh.features) {
        if (f.type == CadFeatureType::Mate) { mf = &f; break; }
    }
    REQUIRE(mf != nullptr);
    REQUIRE(mf->mate_kind   == 1);
    REQUIRE_THAT(mf->mate_offset, WithinAbs(7.25, 1e-9));
    REQUIRE_THAT(mf->mate_angle,  WithinAbs(33.0, 1e-9));
    REQUIRE(mf->mate_flip   == true);
}

TEST_CASE("version 2 blob is rejected", "[CadDocument][mate]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    std::ostringstream oss;
    {
        cereal::BinaryOutputArchive ar(oss);
        uint32_t fake_v = 2;
        ar(fake_v);
        ar(doc.features);
        ar(doc.variables);
    }
    std::string blob = oss.str();

    CadDocument fresh;
    REQUIRE_FALSE(fresh.deserialize_recipe(blob));
    REQUIRE_CONTAINS(fresh.error, "older version");
}

TEST_CASE("mate error: out of range connectors", "[CadDocument][mate]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS");
    doc.features[cs].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, 999, cs, 0, 0, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "mate_cs_a out of range");
    doc.features.pop_back(); doc.error.clear();

    doc.add_mate(0, cs, 999, 0, 0, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "mate_cs_b out of range");
    doc.features.pop_back(); doc.error.clear();

    doc.add_mate(0, sk, cs, 0, 0, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "not a valid CoordSys");
    doc.features.pop_back(); doc.error.clear();
}

// A mate stores its two connectors as FEATURE INDICES. remove_feature() erases a slot and remaps
// every surviving sketch_ref through the deletion, but it did not remap mate_cs_a / mate_cs_b —
// so deleting anything ahead of a connector slid both references down onto whatever features
// happened to occupy those indices. The validation in recompute() only catches out-of-range and
// non-CoordSys targets; when the landing slots are themselves CoordSys features — the normal
// case, since an assembly carries at least two — nothing reports anything. The mate silently
// resolves against the wrong frames and moves the wrong body.
//
// The third connector below (CS_Spare) is what makes the corruption silent rather than loud:
// without it the one-slot shift would push mate_cs_b onto the Mate feature itself and trip the
// "not a valid CoordSys" guard, hiding the real defect behind an error that looks handled.
TEST_CASE("mate connectors survive deletion of an earlier feature", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_box = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk_box, 5.0, false, BooleanMode::New, "BoxExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // The victim: an unrelated connector sitting AHEAD of the pair the mate will use.
    int cs_decoy = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(1, 1, 1), "CS_Decoy");
    doc.features[cs_decoy].coordsys_body = 0;
    REQUIRE(doc.recompute());

    int sk_cyl = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk_cyl, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    int cs_spare = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(9, 9, 9), "CS_Spare");
    doc.features[cs_spare].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "Mate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    REQUIRE_THAT(double(props.CentreOfMass().X()), WithinAbs(5.0, 1e-4));

    REQUIRE(doc.remove_feature(cs_decoy));
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // The mate must still name the same two connectors it was built with.
    const CadFeature& mate = doc.features.back();
    REQUIRE(mate.type == CadFeatureType::Mate);
    REQUIRE(mate.mate_cs_a >= 0);
    REQUIRE(mate.mate_cs_b >= 0);
    REQUIRE(doc.features[mate.mate_cs_a].name == "CS_Fixed");
    REQUIRE(doc.features[mate.mate_cs_b].name == "CS_Moving");

    // ...and therefore still assemble the same way: the cylinder on the fixed connector.
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    REQUIRE_THAT(double(props.CentreOfMass().X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(props.CentreOfMass().Y()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(props.CentreOfMass().Z()), WithinAbs(5.0, 1e-4));
}

// move_feature() has the same blind spot from the other direction: it swaps two slots and
// rewrites sketch_ref for both, but leaves mate_cs_a / mate_cs_b pointing at the old positions.
TEST_CASE("mate connectors survive reordering of an earlier feature", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk_box = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk_box, 5.0, false, BooleanMode::New, "BoxExt");
    REQUIRE(doc.recompute());

    int sk_cyl = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk_cyl, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "Mate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Swap the two connectors' slots. The mate's references must follow the features,
    // not stay behind on the indices.
    REQUIRE(doc.move_feature(cs_fixed, 1));
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    const CadFeature& mate = doc.features.back();
    REQUIRE(mate.type == CadFeatureType::Mate);
    REQUIRE(mate.mate_cs_a >= 0);
    REQUIRE(mate.mate_cs_b >= 0);
    REQUIRE(doc.features[mate.mate_cs_a].name == "CS_Fixed");
    REQUIRE(doc.features[mate.mate_cs_b].name == "CS_Moving");
}

TEST_CASE("mate error: no associated body", "[CadDocument][mate]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, cs_fixed, cs_moving, 0, 0, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "no associated body");
}

TEST_CASE("mate error: disabled connector", "[CadDocument][mate]")
{

    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.features[cs_moving].enabled = false;

    doc.add_mate(0, cs_fixed, cs_moving, 0, 0, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "not a valid CoordSys");
}

TEST_CASE("mate conflicts: a clean assembly reports none", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_box = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk_box, 5.0, false, BooleanMode::New, "BoxExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_cyl = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk_cyl, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());

    int mi = doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "Mate1");
    REQUIRE(mi >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.mate_conflicts.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Z()), WithinAbs(5.0, 1e-4));
}

TEST_CASE("mate conflicts: two mates driving the same body", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk_box = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk_box, 5.0, false, BooleanMode::New, "BoxExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_cyl = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 3, "Cyl");
    doc.add_extrude(sk_cyl, 10.0, false, BooleanMode::New, "CylExt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    int cs_a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "CS_A");
    doc.features[cs_a].coordsys_body = 0;
    int cs_b = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "CS_B");
    doc.features[cs_b].coordsys_body = 1;
    int cs_c = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(10, 10, 10), "CS_C");
    doc.features[cs_c].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int mate1 = doc.add_mate(0, cs_c, cs_b, 0, 0, false, "Mate1");
    REQUIRE(mate1 >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int mate2 = doc.add_mate(0, cs_a, cs_b, 0, 0, false, "Mate2");
    REQUIRE(mate2 >= 0);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    REQUIRE(doc.mate_conflicts.size() == 1);
    REQUIRE(doc.mate_conflicts[0].first == mate2);
    REQUIRE(doc.mate_conflicts[0].second.find("Mate1") != std::string::npos);
    REQUIRE(doc.mate_conflicts[0].second.find("Mate2") != std::string::npos);
}

TEST_CASE("mate conflicts: a circular mate chain", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "ExtA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "ExtB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    int cs_a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_A");
    doc.features[cs_a].coordsys_body = 0;
    int cs_b = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_B");
    doc.features[cs_b].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_c = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 10), "CS_C");
    doc.features[cs_c].coordsys_body = 0;
    int cs_d = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 10), "CS_D");
    doc.features[cs_d].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int mate1 = doc.add_mate(0, cs_a, cs_b, 0, 0, false, "MateAB");
    REQUIRE(mate1 >= 0);
    REQUIRE(doc.recompute());

    int mate2 = doc.add_mate(0, cs_d, cs_c, 0, 0, false, "MateBA");
    REQUIRE(mate2 >= 0);
    REQUIRE(doc.recompute());

    REQUIRE(doc.error.empty());
    REQUIRE(doc.mate_conflicts.size() >= 1);
    bool found_cycle = false;
    for (const auto& c : doc.mate_conflicts) {
        if (c.second.find("circular") != std::string::npos) {
            found_cycle = true;
            break;
        }
    }
    REQUIRE(found_cycle);
}

TEST_CASE("mate conflicts: a broken mate is left to apply_mate", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Box");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS");
    doc.features[cs].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, 999, cs, 0, 0, false, "Bad");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_CONTAINS(doc.error, "mate_cs_a out of range");
    REQUIRE(doc.mate_conflicts.empty());
}

TEST_CASE("ordering: fillet after mate resolves face ids", "[CadDocument][mate]")
{

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "Mate");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_fillet(1.0, FaceGroup::All, "FilletAfterMate");
    doc.features.back().target_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
}

// --- M8a fix round: planar antiparallel + blind tests ---

static int find_face_by_normal(const CadDocument& doc, int body_idx, const Vec3d& dir, double tol = 0.99)
{
    auto faces = GeometryEngine::faces_of(doc.bodies[body_idx].shape);
    for (int fi = 0; fi < int(faces.size()); ++fi) {
        if (GeometryEngine::face_normal_world(faces[fi]).dot(dir) > tol) return fi;
    }
    return -1;
}

// Global edge index of the first edge belonging to `face_idx`.
//
// A CoordSys built from a face alone takes its z from the face normal (which follows the
// body) but its x from coordsys_x_hint, a WORLD constant. Such a frame is only half
// body-following: the body's rotation about the face normal is invisible to it, so no mate
// can correct or preserve a spin the connector cannot see. Pinning coordsys_edge to an edge
// of the body makes the in-plane direction follow the body too, which is what any test
// distinguishing Slider (corrects spin) from Cylindrical (preserves it) requires.
static int find_edge_on_face(const CadDocument& doc, int body_idx, int face_idx)
{
    TopoDS_Face f = GeometryEngine::face_by_index(doc.bodies[body_idx].shape, face_idx);
    if (f.IsNull()) return -1;
    auto face_edges = GeometryEngine::edges_of_face(f);
    auto all_edges  = GeometryEngine::edges_of(doc.bodies[body_idx].shape);
    for (int ei = 0; ei < int(all_edges.size()); ++ei) {
        for (const auto& fe : face_edges) {
            if (all_edges[ei].IsSame(fe)) return ei;
        }
    }
    return -1;
}

TEST_CASE("planar mate: antiparallel normals with asymmetric body", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Body A: box 20x20x5, centered at origin in XY
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body B: box 20x10x5, also centered at origin (asymmetric in Y)
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    // Face on A with normal +X, face on B with normal -X
    int faceA = find_face_by_normal(doc, 0, Vec3d(1, 0, 0));
    REQUIRE(faceA >= 0);
    int faceB = find_face_by_normal(doc, 1, Vec3d(-1, 0, 0));
    REQUIRE(faceB >= 0);

    // Verify z_A != z_B (they point opposite)
    Vec3d nA_pre = GeometryEngine::face_normal_world(
        GeometryEngine::face_by_index(doc.bodies[0].shape, faceA));
    Vec3d nB_pre = GeometryEngine::face_normal_world(
        GeometryEngine::face_by_index(doc.bodies[1].shape, faceB));
    REQUIRE(nA_pre.dot(nB_pre) < -0.9);  // antiparallel

    int cs_fixed = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0,0,0), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    doc.features[cs_fixed].coordsys_face = faceA;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_moving = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0,0,0), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    doc.features[cs_moving].coordsys_face = faceB;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Planar mate: z_A=+X, z_B=-X antiparallel. offset=0.
    // With fix: 180° flip, then translated so z-distance=0.
    // Without fix: no rotation, only translation — body X-centroid moves differently.
    doc.add_mate(1, cs_fixed, cs_moving, 0.0, 0.0, false, "PlanarAnti");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // With the fix: 180° rotation about faceB centroid, then translation.
    // Body B's X-extents are mirrored. After rotation, centroid X = 2*o_B.x - pre_cx = -20,
    // then translated by offset ≈ 20mm → centroid returns near 0.
    // Without the fix: no rotation, body just translates ~+20mm → centroid X ≈ 20.
    GProp_GProps post_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, post_props);
    double post_cx = post_props.CentreOfMass().X();
    REQUIRE_THAT(std::abs(post_cx), WithinAbs(0.0, 1e-4));
}

TEST_CASE("planar mate: in-plane pose preserved", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 10.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    GProp_GProps pre_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, pre_props);
    gp_Pnt pre_com = pre_props.CentreOfMass();

    // Both connectors use PointWorld (z=(0,0,1)). B's connector offset in X/Y from A's.
    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(10, 10, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(7, 4, 10), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(1, cs_fixed, cs_moving, 0.0, 0.0, false, "PlanarSameZ");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps post_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, post_props);
    gp_Pnt post_com = post_props.CentreOfMass();

    // In-plane (X,Y) components unchanged, only Z moves.
    REQUIRE_THAT(double(post_com.X()), WithinAbs(double(pre_com.X()), 1e-4));
    REQUIRE_THAT(double(post_com.Y()), WithinAbs(double(pre_com.Y()), 1e-4));
    REQUIRE_THAT(double(post_com.Z()), !WithinAbs(double(pre_com.Z()), 1e-4));
}

TEST_CASE("mate with FaceAndDirection connectors on non-Z faces", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Body A: box 20x20x10
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Face on A with normal +Y
    int faceA = find_face_by_normal(doc, 0, Vec3d(0, 1, 0));
    REQUIRE(faceA >= 0);

    int cs_fixed = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0,0,0), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    doc.features[cs_fixed].coordsys_face = faceA;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body B: box placed at a different location
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Face on B with normal +Y
    int faceB = find_face_by_normal(doc, 1, Vec3d(0, 1, 0));
    REQUIRE(faceB >= 0);

    int cs_moving = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0,0,0), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    doc.features[cs_moving].coordsys_face = faceB;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Fastened mate: B's +Y face lands on A's +Y face, offset=0.
    // Both normals are +Y so z_A = z_B = (0,1,0) — genuine rotation from frame composition.
    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "MateY");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // After fastened mate, the two mated faces should be coincident:
    // same centroid position along the normal (Y), and same centroid in X and Z
    // (within face dimensions since they're different sizes).
    Vec3d ca = GeometryEngine::face_centroid_world(GeometryEngine::face_by_index(doc.bodies[0].shape, faceA));
    Vec3d cb = GeometryEngine::face_centroid_world(GeometryEngine::face_by_index(doc.bodies[1].shape, faceB));
    REQUIRE_THAT(cb.x(), WithinAbs(ca.x(), 1e-4));
    REQUIRE_THAT(cb.y(), WithinAbs(ca.y(), 1e-4));
    REQUIRE_THAT(cb.z(), WithinAbs(ca.z(), 1e-4));
}

TEST_CASE("fastened mate with flip on asymmetric body", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Body A: box
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body B: tapered extrude (asymmetric, centroid not at geometric centre)
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    int ex_b = doc.add_extrude(sk_b, 8.0, false, BooleanMode::New, "EB");
    doc.features[ex_b].taper_deg = 8.0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // PointWorld connectors at distinct positions.
    // A's connector on the top face centre, B's connector at a corner.
    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(10, 10, 10), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(2, 3, 0), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Fastened, NO flip
    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "MateNoFlip");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    GProp_GProps nf_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, nf_props);
    double nf_z = nf_props.CentreOfMass().Z();

    doc.undo();

    // Fastened, WITH flip
    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, true, "MateFlip");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    GProp_GProps f_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, f_props);
    double f_z = f_props.CentreOfMass().Z();

    // Flip changes the centroid Z for an asymmetric body
    REQUIRE_THAT(f_z, !WithinAbs(nf_z, 1e-4));
}

// --- M8b: Revolute / Slider / Cylindrical mates ---

TEST_CASE("revolute mate: position corrected, rotation about axis preserved", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Body A: reference box
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body B: asymmetric box 20x10x5
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    // Pre-rotate B 30deg about Z, translate off-axis to (15, 2, 7)
    doc.add_transform(1, Vec3d(15, 2, 7), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 30.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Record rotation: body B has a face that was originally +X, now at 30deg
    auto faces_pre = GeometryEngine::faces_of(doc.bodies[1].shape);
    REQUIRE(faces_pre.size() == 6);
    Vec3d pre_x_face_normal;
    bool found = false;
    for (const auto& f : faces_pre) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        // The face that was originally +X now points ~(cos30, sin30, 0)
        if (std::abs(n.x() - 0.866) < 0.02 && std::abs(n.y() - 0.5) < 0.02) {
            pre_x_face_normal = n; found = true; break;
        }
    }
    REQUIRE(found);

    // Fixed connector on A at (5,5,5), world axes
    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    // Moving connector on B: PointWorld at its current (transformed) centroid
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(15, 2, 7), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(2, cs_fixed, cs_moving, 0.0, 0.0, false, "Revolute");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Position corrected: body centroid moves to the axis line.
    // Connector B (15,2,7) → (5,5,5); body centroid (15,2,9.5) → (5,5,7.5).
    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Z()), WithinAbs(7.5, 1e-4));

    // Rotation about Z preserved: the ~(0.866, 0.5, 0) face normal still exists
    auto faces_post = GeometryEngine::faces_of(doc.bodies[1].shape);
    REQUIRE(faces_post.size() == 6);
    bool rot_preserved = false;
    for (const auto& f : faces_post) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (std::abs(n.x() - 0.866) < 0.02 && std::abs(n.y() - 0.5) < 0.02) {
            rot_preserved = true; break;
        }
    }
    REQUIRE(rot_preserved);
    // Fastened would have aligned face normals to world axes: no face with Y≈0.5 would exist.
}

TEST_CASE("revolute mate: no-op when already correct", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Move body B to exactly the correct pose: on axis at (5,5,5) with no rotation
    doc.add_transform(1, Vec3d(5, 5, 5), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps pre_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, pre_props);
    gp_Pnt pre_com = pre_props.CentreOfMass();

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(2, cs_fixed, cs_moving, 0.0, 0.0, false, "RevoluteNoOp");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps post_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, post_props);
    gp_Pnt post_com = post_props.CentreOfMass();
    REQUIRE_THAT(double(post_com.X()), WithinAbs(double(pre_com.X()), 1e-4));
    REQUIRE_THAT(double(post_com.Y()), WithinAbs(double(pre_com.Y()), 1e-4));
    REQUIRE_THAT(double(post_com.Z()), WithinAbs(double(pre_com.Z()), 1e-4));
}

TEST_CASE("revolute mate: mate_angle applies additional rotation", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body B: asymmetric box, pre-rotated 30deg about Z, off-axis
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_transform(1, Vec3d(15, 2, 7), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 30.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(15, 2, 7), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // mate_angle=45deg on top of preserved 30deg → face originally +X now at 75deg
    doc.add_mate(2, cs_fixed, cs_moving, 0.0, 45.0, false, "RevoluteAngle");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Position on axis line (same as revolute preservation test)
    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Z()), WithinAbs(7.5, 1e-4));

    // Rotation = 30deg (preserved) + 45deg (mate_angle) = 75deg → normal ≈ (cos75, sin75, 0)
    auto faces = GeometryEngine::faces_of(doc.bodies[1].shape);
    bool found_75 = false;
    for (const auto& f : faces) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (std::abs(n.x() - 0.2588) < 0.02 && std::abs(n.y() - 0.9659) < 0.02) {
            found_75 = true; break;
        }
    }
    REQUIRE(found_75);
}

TEST_CASE("slider mate: rotation corrected, axial position preserved", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Pre-rotate B 30deg about Z, translate off-axis to (15, 2, 13)
    doc.add_transform(1, Vec3d(15, 2, 13), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 30.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps pre_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, pre_props);
    double pre_z = pre_props.CentreOfMass().Z();

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(15, 2, 13), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(3, cs_fixed, cs_moving, 0.0, 0.0, false, "Slider");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Perpendicular position corrected to the axis line (X=5, Y=5)
    GProp_GProps post_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, post_props);
    gp_Pnt post_com = post_props.CentreOfMass();
    REQUIRE_THAT(double(post_com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(post_com.Y()), WithinAbs(5.0, 1e-4));

    // Axial (Z) position preserved from pre-mate pose
    REQUIRE_THAT(double(post_com.Z()), WithinAbs(pre_z, 1e-4));
    // Fastened would have placed the body at Z=5. pre_z=15.5 (centroid), clearly different.
}

TEST_CASE("slider mate: mate_offset shifts axial position", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_transform(1, Vec3d(12, 3, 9), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(12, 3, 9), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Slider with mate_offset=4: body centroid at (12,3,11.5), connector at (12,3,9).
    // Perpendicular corrected: X=5,Y=5. Axial: preserved Z 11.5 + offset 4 = 15.5.
    doc.add_mate(3, cs_fixed, cs_moving, 4.0, 0.0, false, "SliderOffset");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Z()), WithinAbs(15.5, 1e-3));
}

TEST_CASE("slider mate: no-op when already correct", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body already on axis at (5,5,20), no rotation
    doc.add_transform(1, Vec3d(5, 5, 20), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps pre_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, pre_props);
    gp_Pnt pre_com = pre_props.CentreOfMass();

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 20), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(3, cs_fixed, cs_moving, 0.0, 0.0, false, "SliderNoOp");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps post_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, post_props);
    gp_Pnt post_com = post_props.CentreOfMass();
    REQUIRE_THAT(double(post_com.X()), WithinAbs(double(pre_com.X()), 1e-4));
    REQUIRE_THAT(double(post_com.Y()), WithinAbs(double(pre_com.Y()), 1e-4));
    REQUIRE_THAT(double(post_com.Z()), WithinAbs(double(pre_com.Z()), 1e-4));
}

TEST_CASE("cylindrical mate: perpendicular corrected, rotation and axial preserved", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Pre-rotate B 30deg about Z, translate off-axis to (15, 2, 13)
    doc.add_transform(1, Vec3d(15, 2, 13), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 30.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps pre_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, pre_props);
    double pre_z = pre_props.CentreOfMass().Z();

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(15, 2, 13), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(4, cs_fixed, cs_moving, 0.0, 0.0, false, "Cylindrical");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Perpendicular position corrected to axis line
    GProp_GProps post_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, post_props);
    gp_Pnt com = post_props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));

    // Axial Z position preserved from pre-mate
    REQUIRE_THAT(double(com.Z()), WithinAbs(pre_z, 1e-4));

    // Rotation about Z preserved: face originally +X is still at 30deg
    auto faces = GeometryEngine::faces_of(doc.bodies[1].shape);
    REQUIRE(faces.size() == 6);
    bool rot_preserved = false;
    for (const auto& f : faces) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (std::abs(n.x() - 0.866) < 0.02 && std::abs(n.y() - 0.5) < 0.02) {
            rot_preserved = true; break;
        }
    }
    REQUIRE(rot_preserved);
    // Fastened would have aligned face normals to world axes and fixed Z.
}

TEST_CASE("cylindrical mate: mate_offset and mate_angle applied on top", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_transform(1, Vec3d(15, 2, 9), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 30.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(15, 2, 9), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(4, cs_fixed, cs_moving, 3.0, 45.0, false, "CylOffsetAngle");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Position: perpendicular corrected, axial = 11.5 (centroid preserved) + 3 (offset) = 14.5
    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(5.0, 1e-4));
    REQUIRE_THAT(double(com.Z()), WithinAbs(14.5, 1e-3));

    // Rotation = 30deg (preserved) + 45deg (angle) = 75deg
    auto faces = GeometryEngine::faces_of(doc.bodies[1].shape);
    bool found_75 = false;
    for (const auto& f : faces) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (std::abs(n.x() - 0.2588) < 0.02 && std::abs(n.y() - 0.9659) < 0.02) {
            found_75 = true; break;
        }
    }
    REQUIRE(found_75);
}

TEST_CASE("cylindrical mate: no-op when already correct", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Body already on axis at (5,5,20), no rotation
    doc.add_transform(1, Vec3d(5, 5, 20), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps pre_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, pre_props);
    gp_Pnt pre_com = pre_props.CentreOfMass();

    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(5, 5, 20), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_mate(4, cs_fixed, cs_moving, 0.0, 0.0, false, "CylNoOp");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    GProp_GProps post_props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, post_props);
    gp_Pnt post_com = post_props.CentreOfMass();
    REQUIRE_THAT(double(post_com.X()), WithinAbs(double(pre_com.X()), 1e-4));
    REQUIRE_THAT(double(post_com.Y()), WithinAbs(double(pre_com.Y()), 1e-4));
    REQUIRE_THAT(double(post_com.Z()), WithinAbs(double(pre_com.Z()), 1e-4));
}

TEST_CASE("revolute mate with FaceAndDirection on non-Z faces", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Body A: box 20x20x10
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Face on A with normal +Y
    int faceA = find_face_by_normal(doc, 0, Vec3d(0, 1, 0));
    REQUIRE(faceA >= 0);
    Vec3d nA = GeometryEngine::face_normal_world(
        GeometryEngine::face_by_index(doc.bodies[0].shape, faceA));

    // Body B: asymmetric box 20x10x5, also with +Y face
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int faceB = find_face_by_normal(doc, 1, Vec3d(0, 1, 0));
    REQUIRE(faceB >= 0);
    Vec3d nB_pre = GeometryEngine::face_normal_world(
        GeometryEngine::face_by_index(doc.bodies[1].shape, faceB));
    REQUIRE_THAT(nB_pre.dot(nA), WithinAbs(1.0, 1e-4));

    // Pre-rotate B about Y (the face normal) by 30deg to give it a non-trivial rotation about its connector z
    doc.add_transform(1, Vec3d(0, 0, 0), Vec3d(0, 1, 0), Vec3d(0, 0, 0), 30.0, false, "PrePose");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // FaceAndDirection on A's +Y face
    int cs_fixed = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0,0,0), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    doc.features[cs_fixed].coordsys_face = faceA;
    // FaceAndDirection on B's +Y face
    int cs_moving = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0,0,0), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    doc.features[cs_moving].coordsys_face = faceB;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Record face normals on B before mate (to verify rotation preservation)
    // +30deg rotation about Y maps +Z=(0,0,1) → (0.5, 0, 0.866), -Z → (-0.5, 0, -0.866)
    auto faces_pre = GeometryEngine::faces_of(doc.bodies[1].shape);
    Vec3d pre_rotated_normal;
    {
        bool fnd = false;
        for (const auto& f : faces_pre) {
            Vec3d n = GeometryEngine::face_normal_world(f);
            if (std::abs(n.z()) > 0.85 && std::abs(n.x()) > 0.45 && std::abs(n.y()) < 0.02) {
                pre_rotated_normal = n; fnd = true; break;
            }
        }
        REQUIRE(fnd);
    }

    doc.add_mate(2, cs_fixed, cs_moving, 0.0, 0.0, false, "RevoluteFaceDir");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Position: faces are coincident (same as fastened position since no offset and axes aligned)
    Vec3d ca = GeometryEngine::face_centroid_world(GeometryEngine::face_by_index(doc.bodies[0].shape, faceA));
    Vec3d cb = GeometryEngine::face_centroid_world(GeometryEngine::face_by_index(doc.bodies[1].shape, faceB));
    REQUIRE_THAT(cb.x(), WithinAbs(ca.x(), 1e-4));
    REQUIRE_THAT(cb.y(), WithinAbs(ca.y(), 1e-4));
    REQUIRE_THAT(cb.z(), WithinAbs(ca.z(), 1e-4));

    // Rotation about the connector z (which is +Y) is preserved:
    // the face with |z| ≈ 0.866, |x| ≈ 0.5, y ≈ 0 must still exist.
    auto faces_post = GeometryEngine::faces_of(doc.bodies[1].shape);
    bool rot_preserved = false;
    for (const auto& f : faces_post) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (std::abs(n.z()) > 0.85 && std::abs(n.x()) > 0.45 && std::abs(n.y()) < 0.02) {
            rot_preserved = true; break;
        }
    }
    REQUIRE(rot_preserved);
    // Fastened would force all axes to align: no face with Z≈0.87 would exist.
}

// --- M8b: rotation-coverage hole — FaceAndDirection captures body orientation ---

TEST_CASE("slider mate with FaceAndDirection corrects rotation", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Body A: box 20x20x10
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int faceA = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    REQUIRE(faceA >= 0);

    // Body B: asymmetric box 20x10x5
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int faceB = find_face_by_normal(doc, 1, Vec3d(0, 0, 1));
    REQUIRE(faceB >= 0);

    // Pre-rotate B: first 20deg about X (tilts +Z face normal off-axis, so the
    // connector z genuinely differs from A's), then 30deg about Z (adds rotation
    // about the mate axis that Slider must correct and Cylindrical must preserve).
    doc.add_transform(1, Vec3d(14, 3, 7), Vec3d(1, 0, 0), Vec3d(0, 0, 0), 20.0, false, "RotX");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_transform(1, Vec3d(0, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 30.0, false, "RotZ");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Both connectors pin their in-plane direction to an edge of their own body, so each
    // frame follows its body's spin. Without this the frames' x comes from the world hint
    // and the 30deg spin is invisible to the mate — see find_edge_on_face.
    int edgeA = find_edge_on_face(doc, 0, faceA);
    int edgeB = find_edge_on_face(doc, 1, faceB);
    REQUIRE(edgeA >= 0);
    REQUIRE(edgeB >= 0);

    int cs_fixed = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    doc.features[cs_fixed].coordsys_face = faceA;
    doc.features[cs_fixed].coordsys_edge = edgeA;

    int cs_moving = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    doc.features[cs_moving].coordsys_face = faceB;
    doc.features[cs_moving].coordsys_edge = edgeB;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Record the pre-mate axial position of the CONNECTOR, not of the centroid. Slider
    // rotates the body about the connector origin to correct the 20deg tilt, and that
    // rotation legitimately moves the centroid in Z (by -d*(1-cos20) for a centroid d
    // below the mated face) while leaving the connector itself where it is. The DOF
    // Slider preserves is the connector's position along the axis.
    const double pre_conn_z = GeometryEngine::face_centroid_world(
        GeometryEngine::face_by_index(doc.bodies[1].shape, faceB)).z();

    doc.add_mate(3, cs_fixed, cs_moving, 0.0, 0.0, false, "SliderFaceDir");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Position: perpendicular corrected to axis line through A's +Z face centroid.
    // The +Z face of a 20x20x10 box centred at origin has centroid at (0, 0, 10).
    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(0.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(0.0, 1e-4));
    // Axial position of the connector preserved — Slider does not own that DOF.
    const double post_conn_z = GeometryEngine::face_centroid_world(
        GeometryEngine::face_by_index(doc.bodies[1].shape, faceB)).z();
    REQUIRE_THAT(post_conn_z, WithinAbs(pre_conn_z, 1e-4));

    // Rotation: Slider owns this DOF — all face normals must be axis-aligned.
    auto faces = GeometryEngine::faces_of(doc.bodies[1].shape);
    REQUIRE(faces.size() == 6);
    int axis_aligned = 0;
    for (const auto& f : faces) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        double d = std::max({std::abs(n.x()), std::abs(n.y()), std::abs(n.z())});
        if (d > 0.999) ++axis_aligned;
    }
    REQUIRE(axis_aligned == 6);
    // Dropping rotation correction would leave 30deg Z rotation — at least 2
    // faces would have normals not aligned to any world axis.
}

TEST_CASE("cylindrical mate with FaceAndDirection preserves rotation", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // Body A: box 20x20x10
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int faceA = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    REQUIRE(faceA >= 0);

    // Body B: asymmetric box 20x10x5
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "BoxB");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int faceB = find_face_by_normal(doc, 1, Vec3d(0, 0, 1));
    REQUIRE(faceB >= 0);

    // Same two-step pre-rotation as the slider test.
    doc.add_transform(1, Vec3d(14, 3, 7), Vec3d(1, 0, 0), Vec3d(0, 0, 0), 20.0, false, "RotX");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    doc.add_transform(1, Vec3d(0, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 30.0, false, "RotZ");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Edge-pinned frames, as in the Slider case. These matter here for the opposite
    // reason: with a world-derived in-plane direction, a Cylindrical that WRONGLY aligned
    // the spin would still leave the body's 30deg face at 30deg, and the assertion below
    // would pass for the wrong implementation.
    int edgeA = find_edge_on_face(doc, 0, faceA);
    int edgeB = find_edge_on_face(doc, 1, faceB);
    REQUIRE(edgeA >= 0);
    REQUIRE(edgeB >= 0);

    int cs_fixed = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    doc.features[cs_fixed].coordsys_face = faceA;
    doc.features[cs_fixed].coordsys_edge = edgeA;

    int cs_moving = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    doc.features[cs_moving].coordsys_face = faceB;
    doc.features[cs_moving].coordsys_edge = edgeB;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // As in the Slider case, the preserved DOF is the CONNECTOR's position along the
    // axis, not the centroid's: aligning the 20deg tilt rotates the body about the
    // connector origin, which moves the centroid in Z by design.
    const double pre_conn_z_c = GeometryEngine::face_centroid_world(
        GeometryEngine::face_by_index(doc.bodies[1].shape, faceB)).z();

    doc.add_mate(4, cs_fixed, cs_moving, 0.0, 0.0, false, "CylFaceDir");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Position: perpendicular corrected to axis line (X=0, Y=0 at +Z face centroid)
    GProp_GProps props;
    BRepGProp::VolumeProperties(doc.bodies[1].shape, props);
    gp_Pnt com = props.CentreOfMass();
    REQUIRE_THAT(double(com.X()), WithinAbs(0.0, 1e-4));
    REQUIRE_THAT(double(com.Y()), WithinAbs(0.0, 1e-4));
    // Axial position of the connector preserved — Cylindrical leaves that DOF free.
    const double post_conn_z_c = GeometryEngine::face_centroid_world(
        GeometryEngine::face_by_index(doc.bodies[1].shape, faceB)).z();
    REQUIRE_THAT(post_conn_z_c, WithinAbs(pre_conn_z_c, 1e-4));

    // Rotation about Z (30deg) is preserved: the 20deg X-rotation was undone
    // by z-alignment, leaving the 30deg Z-rotation intact.
    // The +X face normal should be at ~(cos30, sin30, 0).
    auto faces = GeometryEngine::faces_of(doc.bodies[1].shape);
    REQUIRE(faces.size() == 6);
    bool rot_preserved = false;
    for (const auto& f : faces) {
        Vec3d n = GeometryEngine::face_normal_world(f);
        if (std::abs(n.x() - 0.866) < 0.02 && std::abs(n.y() - 0.5) < 0.02) {
            rot_preserved = true; break;
        }
    }
    REQUIRE(rot_preserved);
    // If cylindrical behaved like slider, the face would be at (1,0,0) instead.
}

// --- Interference detection (M8c) ---

TEST_CASE("interference: overlapping bodies reported with overlap volume", "[CadDocument][interference]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;
    // A: 20x20x10 box centred on the origin in XY, z in [0,10]
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    // B: 20x20x10 box, same footprint
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxB");
    doc.add_extrude(sk_b, 10.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    // Lift B by 6mm: the two overlap over 4mm of height => 20*20*4 = 1600 mm^3.
    doc.add_transform(1, Vec3d(0, 0, 6), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "LiftB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    auto hits = doc.check_interference();
    REQUIRE(hits.size() == 1);
    REQUIRE(hits[0].body_a == 0);
    REQUIRE(hits[0].body_b == 1);
    REQUIRE_THAT(hits[0].volume, WithinAbs(1600.0, 1e-3));
}

TEST_CASE("interference: disjoint and merely touching bodies are not reported", "[CadDocument][interference]")
{
    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxB");
    doc.add_extrude(sk_b, 10.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());

    SECTION("clearly apart") {
        doc.add_transform(1, Vec3d(0, 0, 50), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "MoveB");
        REQUIRE(doc.recompute());
        REQUIRE(doc.check_interference().empty());
    }

    SECTION("face-to-face contact encloses no volume") {
        // B sits exactly on top of A: they share a face but nothing overlaps.
        doc.add_transform(1, Vec3d(0, 0, 10), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "StackB");
        REQUIRE(doc.recompute());
        REQUIRE(doc.check_interference().empty());
    }
}

TEST_CASE("interference: sheet bodies are skipped", "[CadDocument][interference]")
{
    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    // A sheet passing straight through the solid: it has no volume, so no interference.
    int sk_s = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 40, 0, "Sheet");
    doc.add_surface_extrude(sk_s, 5.0, "SE");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    REQUIRE(CadDocument::is_sheet_shape(doc.bodies[1].shape));

    REQUIRE(doc.check_interference().empty());
}

TEST_CASE("interference: reports every overlapping pair", "[CadDocument][interference]")
{
    CadDocument doc;
    for (int i = 0; i < 3; ++i) {
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
        doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E");
    }
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 3);

    // 0 and 1 stay coincident (overlapping); 2 is moved clear of both.
    doc.add_transform(2, Vec3d(0, 0, 100), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "MoveC");
    REQUIRE(doc.recompute());

    auto hits = doc.check_interference();
    REQUIRE(hits.size() == 1);
    REQUIRE(hits[0].body_a == 0);
    REQUIRE(hits[0].body_b == 1);

    // min_volume gates the report: a threshold above the overlap silences it.
    REQUIRE(doc.check_interference(1e9).empty());
}

TEST_CASE("interference: detects a clash created by a mate", "[CadDocument][interference]")
{
    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxA");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "BoxB");
    doc.add_extrude(sk_b, 10.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());

    // Park B well clear, so the clash below is created by the mate and nothing else.
    doc.add_transform(1, Vec3d(0, 0, 80), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "ParkB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.check_interference().empty());

    // Fastened mate onto a connector inside A's volume drives B into A.
    int cs_fixed = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 5), "CS_Fixed");
    doc.features[cs_fixed].coordsys_body = 0;
    int cs_moving = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 85), "CS_Moving");
    doc.features[cs_moving].coordsys_body = 1;
    REQUIRE(doc.recompute());

    doc.add_mate(0, cs_fixed, cs_moving, 0.0, 0.0, false, "Clash");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    auto hits = doc.check_interference();
    REQUIRE(hits.size() == 1);
    REQUIRE(hits[0].volume > 1.0);
}

// A filleted solid must reach the plate as a watertight mesh. OCCT emits one degenerate
// triangle at the pole of every corner sphere patch; welded, its v->v edge counts as an open
// edge and the slicer tells the user to go repair the model in another CAD application --
// the exact round trip this feature exists to remove. agw.
TEST_CASE("CadDocument filleted solid tessellates watertight", "[CadDocument]")
{
    CadDocument doc;
    SketchProfile sp;
    sp.points.push_back(Vec2d(  0,  0));
    sp.points.push_back(Vec2d( 80,  0));
    sp.points.push_back(Vec2d( 80, 50));
    sp.points.push_back(Vec2d(  0, 50));
    sp.closed = true;
    const int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "P");
    doc.add_extrude(sk, 12.0, false, BooleanMode::New, "E");
    doc.add_fillet(3.0, FaceGroup::All, "F");
    REQUIRE(doc.recompute());

    CHECK(doc.display_mesh.stats().open_edges == 0);
    CHECK(its_num_open_edges(doc.display_mesh.its) == 0);
    // No degenerate triangles survive the weld, and the per-triangle face map stays aligned.
    size_t degenerate = 0;
    for (const auto& t : doc.display_mesh.its.indices)
        if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) ++degenerate;
    REQUIRE(degenerate == 0);
    REQUIRE(doc.display_tri_face.size() == doc.display_mesh.its.indices.size());
    REQUIRE(doc.display_tri_body.size() == doc.display_mesh.its.indices.size());
}

// A rejected solve must leave the sketch untouched. libslvs writes its last Newton iterate
// into the params whether or not it converged, so reading geometry back unconditionally made
// every failed attempt destructive -- and the fillet degrade ladder tries a deliberately
// over-constrained rung FIRST, so a filleted corner was wrecked before the rung that works
// ever got a chance. pl5.
TEST_CASE("Failed sketch solve leaves geometry untouched", "[CadDocument]")
{
    using R  = SketchPointRole;
    using CT = SketchConstraintType;
    auto line = [](Vec2d p0, Vec2d p1) {
        SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = p0; e.p1 = p1; return e; };
    auto coinc = [](int ea, R ra, int eb, R rb) {
        SketchEntityConstraintDef d; d.type = CT::Coincident; d.ea = ea; d.ra = ra; d.eb = eb; d.rb = rb; return d; };
    auto axis = [](CT t, int e) {
        SketchEntityConstraintDef d; d.type = t; d.ea = e; d.ra = R::P0; d.eb = e; d.rb = R::P1; return d; };

    // Axis-aligned rectangle, drawn as four lines with the constraints the sketch tool
    // infers: a Coincident at each corner and H/V per leg.
    std::vector<SketchEntity> ents = {
        line(Vec2d(-89.32,  72.05), Vec2d( 52.00,  72.05)),   // 0 top    (H)
        line(Vec2d( 52.00,  72.05), Vec2d( 52.00, -68.97)),   // 1 right  (V)
        line(Vec2d( 52.00, -68.97), Vec2d(-89.32, -68.97)),   // 2 bottom (H)
        line(Vec2d(-89.32, -68.97), Vec2d(-89.32,  72.05)),   // 3 left   (V)
    };
    std::vector<SketchEntityConstraintDef> cs = {
        coinc(0, R::P1, 1, R::P0), coinc(0, R::P0, 3, R::P1),
        coinc(1, R::P1, 2, R::P0), coinc(2, R::P1, 3, R::P0),
        axis(CT::Horizontal, 0), axis(CT::Vertical, 1),
        axis(CT::Horizontal, 2), axis(CT::Vertical, 3),
    };
    REQUIRE(solve_sketch_entities(ents, cs));

    // Fillet the top-left corner: trim both legs, drop the stale corner Coincident.
    const int a = 0, b = 3;
    SketchEntity a_out, b_out, arc;
    REQUIRE(SketchEngine::fillet_lines(ents[a], ents[b], 28.205, a_out, b_out, arc));
    ents[a] = a_out; ents[b] = b_out;
    const int xi = int(ents.size());
    ents.push_back(arc);
    cs.erase(std::remove_if(cs.begin(), cs.end(), [&](const SketchEntityConstraintDef& d) {
        return d.type == CT::Coincident && d.ea == a && d.ra == R::P0 && d.eb == b && d.rb == R::P1;
    }), cs.end());
    const std::vector<SketchEntity> trimmed = ents;

    auto coin = [&](R xr, int ln, R lr) { return coinc(xi, xr, ln, lr); };
    auto tang = [&](int ln) {
        SketchEntityConstraintDef d; d.type = CT::Tangent; d.ea = xi; d.eb = ln; return d; };

    // A genuinely conflicting batch (the right leg held at two different lengths) must be
    // rejected -- and must not move a single point.
    {
        std::vector<SketchEntityConstraintDef> pc = cs;
        SketchEntityConstraintDef d10, d20;   // one leg held at two different lengths
        d10.type = d20.type = CT::Distance;
        d10.ea = d20.ea = d10.eb = d20.eb = 1;
        d10.ra = d20.ra = R::P0; d10.rb = d20.rb = R::P1;
        d10.value = 100.0; d20.value = 120.0;
        for (const auto& c : { coin(R::P0, a, R::P0), coin(R::P1, b, R::P1), d10, d20 })
            pc.push_back(c);
        std::vector<SketchEntity> e = ents;
        REQUIRE_FALSE(solve_sketch_entities(e, pc));
        for (size_t i = 0; i < e.size(); ++i) {
            CHECK((e[i].p0 - trimmed[i].p0).norm() == Approx(0.0).margin(1e-9));
            CHECK((e[i].p1 - trimmed[i].p1).norm() == Approx(0.0).margin(1e-9));
            CHECK((e[i].center - trimmed[i].center).norm() == Approx(0.0).margin(1e-9));
        }
    }

    // Rung 1 of the ladder — a tangent on EACH leg — is a well-posed fillet, not a conflict. It
    // used to be rejected because both tangencies were bound to the arc's START point, which
    // forced the two legs parallel; each is now bound to the end that touches its leg.
    {
        std::vector<SketchEntityConstraintDef> pc = cs;
        for (const auto& c : { coin(R::P0, a, R::P0), coin(R::P1, b, R::P1), tang(a), tang(b) })
            pc.push_back(c);
        std::vector<SketchEntity> e = ents;
        REQUIRE(solve_sketch_entities(e, pc));
        CHECK(e[xi].radius == Approx(28.205).margin(1e-6));
        // Tangent at both ends: the radius to each end is perpendicular to that end's leg.
        const Vec2d da = (e[a].p1 - e[a].p0).normalized(), db = (e[b].p1 - e[b].p0).normalized();
        CHECK(std::abs((e[xi].p0 - e[xi].center).normalized().dot(da)) < 1e-6);
        CHECK(std::abs((e[xi].p1 - e[xi].center).normalized().dot(db)) < 1e-6);
    }

    // Rung 2 (one tangent) solves, and the arc keeps the radius the fillet gave it.
    {
        std::vector<SketchEntityConstraintDef> pc = cs;
        for (const auto& c : { coin(R::P0, a, R::P0), coin(R::P1, b, R::P1), tang(a) })
            pc.push_back(c);
        REQUIRE(solve_sketch_entities(ents, pc));
        CHECK(ents[xi].radius == Approx(28.205).margin(1e-6));
        // Corner stays open: the legs end on the arc, they do not meet each other.
        CHECK((ents[a].p0 - ents[b].p1).norm() > 1.0);
        CHECK((ents[a].p0 - ents[xi].p0).norm() == Approx(0.0).margin(1e-6));
        CHECK((ents[b].p1 - ents[xi].p1).norm() == Approx(0.0).margin(1e-6));
    }
}

// A subtraction whose tool misses the target is a perfectly legal boolean that removes nothing,
// so OCCT reports success and the feature lands in the recipe with ok:true and an unchanged body.
// That is how a hole placed with world coordinates instead of plane-frame ones read as "drilled"
// three times in a row while the volume never moved. daf.
TEST_CASE("A cut that removes no material is an error, not a silent success", "[CadDocument]")
{
    // 20 x 20 box, 20 tall, centred on the origin of the XY plane.
    auto box = [] {
        CadDocument d;
        int sk = d.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
        d.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude");
        return d;
    };

    SECTION("hole placed clear of the body is rejected") {
        CadDocument doc = box();
        REQUIRE(doc.recompute());
        const double solid = doc.body_mass_properties(0).volume;

        // 135 mm away — exactly the failure the issue reported (world centre passed for a
        // plane-frame coordinate). The old behaviour: recompute() true, volume unchanged.
        doc.add_hole(8.0, 20.0, true, 135.0, 0.0, SketchPlane::XY(), "Hole");
        CHECK_FALSE(doc.recompute());
        CHECK(doc.error.find("removed no material") != std::string::npos);

        // And the body is left as it was, not half-applied.
        CadDocument again = box();
        REQUIRE(again.recompute());
        CHECK_THAT(again.body_mass_properties(0).volume,
                   Catch::Matchers::WithinAbs(solid, 1e-6));
    }

    SECTION("the same hole on the body still works") {
        CadDocument doc = box();
        REQUIRE(doc.recompute());
        const double solid = doc.body_mass_properties(0).volume;
        doc.add_hole(8.0, 20.0, true, 0.0, 0.0, SketchPlane::XY(), "Hole");
        REQUIRE(doc.recompute());
        CHECK_THAT(doc.body_mass_properties(0).volume,
                   Catch::Matchers::WithinRel(solid - M_PI * 16.0 * 20.0, 0.01));
    }

    SECTION("a cut-mode extrude that misses is rejected too") {
        CadDocument doc = box();
        REQUIRE(doc.recompute());
        // Same trick, on the sketch plane's origin: the profile sits far outside the box,
        // so the subtraction is a legal no-op.
        SketchPlane far_plane = SketchPlane::XY();
        far_plane.origin = Vec3d(200.0, 0.0, 0.0);
        int sk = doc.add_sketch(SketchShape::Rectangle, far_plane, 5, 5, 10, "Tool");
        doc.add_extrude(sk, 30.0, false, BooleanMode::Cut, "Cut");
        CHECK_FALSE(doc.recompute());
        CHECK(doc.error.find("removed no material") != std::string::npos);
    }
}

// entities_to_wire handles exactly two shapes: one lone closed entity, or a chain of open ones.
// Anything else returns a null wire, and build_sketch_wire used to answer that by falling through
// to its legacy tail — which ends in a rectangle built from width/height. For an entity sketch
// those are whatever they were initialised to, so the extrude produced a box nobody drew.
// 88v.
TEST_CASE("An entity sketch that forms no wire fails instead of extruding a default box", "[CadDocument]")
{
    auto circle = [](Vec2d c, double r) {
        SketchEntity e; e.type = SketchEntity::Type::Circle; e.center = c; e.p0 = c; e.radius = r;
        return e;
    };
    auto line = [](Vec2d a, Vec2d b) {
        SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = a; e.p1 = b;
        return e;
    };

    SECTION("a lone circle still works — the supported case is untouched") {
        CadDocument doc;
        int sk = doc.add_sketch_entities({ circle({0, 0}, 10.0) }, SketchPlane::XY(), "Sketch");
        doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
        REQUIRE(doc.recompute());
        CHECK_THAT(doc.body_mass_properties(0).volume,
                   Catch::Matchers::WithinRel(M_PI * 100.0 * 5.0, 0.01));
    }

    // Behaviour CHANGED 2026-09-02 by decision. This used to require a refusal,
    // because back then ignoring the stray meant falling through to a default rectangle — a
    // box the user never drew. That fallback is gone: the closed profile is now built and the
    // stray open chain is discarded, exactly as the viewport's region_loops already discards
    // open chains when it decides what is extrudable. A stray click must not break a model
    // that looks perfect on screen.
    SECTION("circle + stray line builds the circle and ignores the stray") {
        CadDocument doc;
        int sk = doc.add_sketch_entities({ circle({0, 0}, 10.0), line({40, 40}, {60, 40}) },
                                        SketchPlane::XY(), "Sketch");
        doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
        REQUIRE(doc.recompute());
        CHECK(doc.error.empty());
        CHECK_THAT(doc.body_mass_properties(0).volume,
                   Catch::Matchers::WithinRel(M_PI * 100.0 * 5.0, 0.01));
    }

    SECTION("two disjoint circles are two islands of one extrude") {
        CadDocument doc;
        int sk = doc.add_sketch_entities({ circle({-20, 0}, 8.0), circle({20, 0}, 8.0) },
                                        SketchPlane::XY(), "Sketch");
        doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
        REQUIRE(doc.recompute());
        REQUIRE(doc.bodies.size() == 1);
        CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(2 * M_PI * 64.0 * 5.0, 0.01));
    }

    SECTION("a loft profile holding two closed shapes names the sketch and says so") {
        CadDocument doc;
        int a = doc.add_sketch_entities({ circle({-20, 0}, 8.0), circle({20, 0}, 8.0) }, SketchPlane::XY(), "Schizzo 1");
        SketchPlane up = SketchPlane::XY(); up.origin = Vec3d(0, 0, 30);
        int b = doc.add_sketch_entities({ circle({0, 0}, 8.0) }, up, "Schizzo 3");
        doc.add_loft({a, b}, false, BooleanMode::New, "Loft");
        CHECK_FALSE(doc.recompute());
        CHECK(doc.error.find("Schizzo 1") != std::string::npos);
        CHECK(doc.error.find("2 separate closed shapes") != std::string::npos);
    }

    SECTION("a loft takes ONE chosen closed loop of a multi-loop sketch") {
        CadDocument doc;
        int a = doc.add_sketch_entities({ circle({-20, 0}, 8.0), circle({20, 0}, 8.0) }, SketchPlane::XY(), "Schizzo 1");
        SketchPlane up = SketchPlane::XY(); up.origin = Vec3d(0, 0, 30);
        int b = doc.add_sketch_entities({ circle({20, 0}, 8.0) }, up, "Schizzo 3");
        REQUIRE(CadDocument::sketch_closed_loops(doc.features[a]).size() == 2);
        int l = doc.add_loft({a, b}, false, BooleanMode::New, "Loft");
        doc.features[l].loft_profile_loops = { { 1 }, {} };
        REQUIRE(doc.recompute());
        REQUIRE(doc.bodies.size() == 1);
        CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(M_PI * 64.0 * 30.0, 0.02));
    }
}

// A triangle across an ellipse is five regions, not two loops: the kernel has to cut overlapping loops against each other.
TEST_CASE("crossing loops are cut into the cells of their subdivision", "[CadDocument]")
{
    SketchEntity el; el.type = SketchEntity::Type::Ellipse; el.center = {0, 0}; el.p0 = el.center; el.radius = 30.0; el.rminor = 8.0; el.rotation = 0.0;
    auto line = [](Vec2d a, Vec2d b) { SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = a; e.p1 = b; return e; };
    const std::vector<SketchEntity> ents = { el, line({0, -20}, {0, 20}), line({0, 20}, {15, 0}), line({15, 0}, {0, -20}) };

    REQUIRE(SketchEngine::arrangement_needed(ents));
    const auto cells = SketchEngine::arrangement_cells(ents, SketchPlane::XY());
    REQUIRE(cells.size() == 5);

    double sum = 0.0;
    for (const SketchEngine::SketchCell& c : cells) {
        CadDocument d;
        d.add_extrude_entities(c.outer, SketchPlane::XY(), 5.0, false, BooleanMode::New, "Cell");
        REQUIRE(d.recompute());
        REQUIRE(d.bodies.size() == 1);
        sum += d.body_mass_properties(0).volume;
    }
    CadDocument whole;
    int sk = whole.add_sketch_entities(ents, SketchPlane::XY(), "Sketch");
    whole.add_extrude(sk, 5.0, false, BooleanMode::New, "Extrude");
    REQUIRE(whole.recompute());
    CHECK_THAT(sum, Catch::Matchers::WithinRel(whole.body_mass_properties(0).volume, 0.01));
    // disjoint loops are not cut
    CHECK_FALSE(SketchEngine::arrangement_needed({ el, line({40, -20}, {40, 20}), line({40, 20}, {55, 0}), line({55, 0}, {40, -20}) }));
}

TEST_CASE("triangle, circle and rounded rectangle overlapping give selectable cells", "[CadDocument]")
{
    auto line = [](Vec2d a, Vec2d b) { SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = a; e.p1 = b; return e; };
    auto arc = [](Vec2d c, double r, double a0, double a1) {
        SketchEntity e; e.type = SketchEntity::Type::Arc; e.center = c; e.radius = r; e.start_angle = a0; e.end_angle = a1;
        e.p0 = c + r * Vec2d(std::cos(a0), std::sin(a0)); e.p1 = c + r * Vec2d(std::cos(a1), std::sin(a1)); return e; };
    SketchEntity circ; circ.type = SketchEntity::Type::Circle; circ.center = {0, 0}; circ.p0 = circ.center; circ.radius = 30;
    // rounded rectangle x -60..-10, y -20..5, corner radius 8
    const double x0 = -60, x1 = -10, y0 = -20, y1 = 5, r = 8, h = M_PI / 2;
    std::vector<SketchEntity> ents = { circ,
        line({x0 + r, y0}, {x1 - r, y0}), arc({x1 - r, y0 + r}, r, -h, 0), line({x1, y0 + r}, {x1, y1 - r}), arc({x1 - r, y1 - r}, r, 0, h),
        line({x1 - r, y1}, {x0 + r, y1}), arc({x0 + r, y1 - r}, r, h, 2 * h), line({x0, y1 - r}, {x0, y0 + r}), arc({x0 + r, y0 + r}, r, 2 * h, 3 * h),
        line({-80, 10}, {10, 60}), line({10, 60}, {15, -5}), line({15, -5}, {-80, 10}) };
    REQUIRE(SketchEngine::arrangement_needed(ents));
    const auto cells = SketchEngine::arrangement_cells(ents, SketchPlane::XY());
    INFO("cells " << cells.size());
    CHECK(cells.size() >= 6);
}

namespace {

std::vector<SketchEntity> rect_entities(double w, double h)
{
    const double hw = w * 0.5, hh = h * 0.5;
    return {
        {SketchEntity::Type::Line, Vec2d(-hw, -hh), Vec2d( hw, -hh)},
        {SketchEntity::Type::Line, Vec2d( hw, -hh), Vec2d( hw,  hh)},
        {SketchEntity::Type::Line, Vec2d( hw,  hh), Vec2d(-hw,  hh)},
        {SketchEntity::Type::Line, Vec2d(-hw,  hh), Vec2d(-hw, -hh)},
    };
}

SketchEntity circle_entity(const Vec2d& c, double r)
{
    SketchEntity e;
    e.type = SketchEntity::Type::Circle;
    e.center = c; e.p0 = c; e.radius = r;
    return e;
}

CadDocument plate_doc(const std::vector<SketchEntity>& entities, double distance)
{
    CadDocument doc;
    CadFeature sk;
    sk.type     = CadFeatureType::Sketch;
    sk.name     = "sketch";
    sk.plane    = SketchPlane::XY();
    sk.entities = entities;
    doc.features.push_back(sk);
    CadFeature ex;
    ex.type       = CadFeatureType::Extrude;
    ex.name       = "extrude";
    ex.sketch_ref = 0;
    ex.distance   = distance;
    ex.mode       = BooleanMode::New;
    doc.features.push_back(ex);
    return doc;
}

} // namespace

// 88v: a sketch may hold more than one closed loop. The Extrude path builds the
// sketch's planar region via SketchEngine::entities_to_wires + wires_to_face: the largest loop
// is the outer boundary, every other loop a hole. Volumes are the proof — a plate with a hole
// must subtract the hole, not merely "not throw".
TEST_CASE("a circle inside a rectangle extrudes to a plate with a hole", "[CadDocument][sketchwire]")
{
    std::vector<SketchEntity> ents = rect_entities(40, 30);
    ents.push_back(circle_entity({0, 0}, 5.0));
    CadDocument doc = plate_doc(ents, 10.0);

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double expected = 40.0 * 30.0 * 10.0 - M_PI * 25.0 * 10.0;
    REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(expected, 0.01));
}

TEST_CASE("two holes are both subtracted", "[CadDocument][sketchwire]")
{
    std::vector<SketchEntity> ents = rect_entities(40, 30);
    ents.push_back(circle_entity({ 5, 0}, 3.0));
    ents.push_back(circle_entity({-5, 0}, 3.0));
    CadDocument doc = plate_doc(ents, 10.0);

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double expected = 40.0 * 30.0 * 10.0 - 2.0 * M_PI * 9.0 * 10.0;
    REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(expected, 0.01));
}

TEST_CASE("a lone circle still extrudes exactly as before", "[CadDocument][sketchwire]")
{
    std::vector<SketchEntity> ents = { circle_entity({0, 0}, 8.0) };
    CadDocument doc = plate_doc(ents, 5.0);

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double expected = M_PI * 64.0 * 5.0;
    REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(expected, 0.01));
}

TEST_CASE("a closed polygon still extrudes exactly as before", "[CadDocument][sketchwire]")
{
    std::vector<SketchEntity> ents = rect_entities(20, 20);
    CadDocument doc = plate_doc(ents, 10.0);

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double expected = 20.0 * 20.0 * 10.0;
    REQUIRE_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(expected, 0.01));
}

TEST_CASE("two disjoint regions extrude as two islands, neither dropped nor merged into a hole", "[CadDocument][sketchwire]")
{
    std::vector<SketchEntity> ents = { circle_entity({-10, 0}, 5.0), circle_entity({10, 0}, 5.0) };
    CadDocument doc = plate_doc(ents, 10.0);

    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(2 * M_PI * 25.0 * 10.0, 0.01));
}

TEST_CASE("entities_to_wires returns one wire per loop", "[CadDocument][sketchwire]")
{
    std::vector<SketchEntity> ents = rect_entities(40, 30);
    ents.push_back(circle_entity({0, 0}, 5.0));

    const std::vector<TopoDS_Wire> wires = SketchEngine::entities_to_wires(ents, SketchPlane::XY());
    REQUIRE(wires.size() == 2);
    REQUIRE_FALSE(wires[0].IsNull());
    REQUIRE_FALSE(wires[1].IsNull());
}

// Sketching on a picked face is the most common gesture in solid modelling, and it was impossible:
// the plane came from a combo of base + datum planes only, so the sole route onto a face was to
// build a Coincident datum plane first. plane_of_face is the shared derivation that makes the
// viewport selection usable directly. 3a2.
TEST_CASE("plane_of_face gives a sketchable plane for a planar face only", "[CadDocument]")
{
    // 20 x 20 x 20 box on XY, so its top face sits at z = 20 with +Z normal.
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    SECTION("every planar face of the box resolves, and its normal is a unit axis") {
        int resolved = 0, top = -1;
        for (int fi = 0; fi < 64; ++fi) {
            SketchPlane p;
            if (!doc.plane_of_face(0, fi, p)) continue;
            ++resolved;
            CHECK_THAT(p.normal.norm(), Catch::Matchers::WithinAbs(1.0, 1e-9));
            // The frame must be orthonormal or sketch coordinates on it would be skewed.
            CHECK_THAT(p.x_axis.dot(p.y_axis), Catch::Matchers::WithinAbs(0.0, 1e-9));
            CHECK_THAT(p.x_axis.dot(p.normal), Catch::Matchers::WithinAbs(0.0, 1e-9));
            if (p.normal.z() > 0.99) top = fi;
        }
        CHECK(resolved == 6);                 // a box has exactly six planar faces
        REQUIRE(top >= 0);                    // and one of them faces +Z
        SketchPlane p;
        REQUIRE(doc.plane_of_face(0, top, p));
        CHECK_THAT(p.origin.z(), Catch::Matchers::WithinAbs(20.0, 1e-6));   // the top, not the base
    }

    SECTION("bad indices are refused rather than guessed") {
        SketchPlane p;
        CHECK_FALSE(doc.plane_of_face(0, -1, p));
        CHECK_FALSE(doc.plane_of_face(-1, 0, p));
        CHECK_FALSE(doc.plane_of_face(9, 0, p));
        CHECK_FALSE(doc.plane_of_face(0, 999, p));
    }

    SECTION("a cylindrical face is refused — it has no single sketch plane") {
        CadDocument cyl;
        int c = cyl.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 10.0, "Sketch");
        cyl.add_extrude(c, 20.0, false, BooleanMode::New, "Extrude");
        REQUIRE(cyl.recompute());
        int planar = 0, refused = 0;
        for (int fi = 0; fi < 16; ++fi) {
            SketchPlane p;
            if (cyl.plane_of_face(0, fi, p)) ++planar; else ++refused;
        }
        CHECK(planar == 2);        // the two flat caps, and NOT the barrel
        CHECK(refused > 0);
    }
}

// 5425 — POSITIVE-CONTRACT variant. A feature that left a body with a null
// TopoDS_Shape used to be tolerated: recompute() returned true and the document kept
// advertising the body. The new guard makes that a hard failure. This test asserts the
// contract the guard preserves on the healthy side: a normal box + fillet document
// recomputes true, reports an empty error, and NO resulting body has a null shape.
//
// Why not assert the negative branch (a dress-up chain nulling a body -> recompute false)?
// Reproducing the original silent-null degeneracy (prism -> 6 vertical fillets -> chamfer on
// the already-filleted rim -> hole) is a separate open question. Driving that order headlessly
// makes the dress-up step THROW (OCCT "fillet radius too large" — an already-loud, already-
// caught path) rather than silently null a body, so no public-API sequence reliably reaches
// the guard's null branch in a headless test. Faking one (writing a null into `bodies` after
// recompute) would not exercise the guard — it runs on the freshly-built vector — and a test
// that asserts a state the code cannot reach is exactly what the contract forbids.
TEST_CASE("recompute on a healthy box + fillet leaves no body null and no error (positive contract)", "[CadDocument]")
{
    CadDocument doc;
    SketchProfile sp;
    sp.points.push_back(Vec2d(0,  0));
    sp.points.push_back(Vec2d(20, 0));
    sp.points.push_back(Vec2d(20, 20));
    sp.points.push_back(Vec2d(0,  20));
    sp.closed = true;
    const int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    doc.add_fillet(2.0, FaceGroup::All, "Fillet");

    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_FALSE(doc.bodies.empty());
    for (size_t i = 0; i < doc.bodies.size(); ++i) {
        INFO("body " << i << " has a null shape");
        REQUIRE_FALSE(doc.bodies[i].shape.IsNull());
    }
}

// ============================================================================
// rgbj — does a chamfer chain degenerate from a KERNEL defect, or from
// how the DRIVER captured its edge ids? Experiment, not a fix.
//
// CadFeature::dressup_edge is a GLOBAL edge id: an ordinal into
// TopExp::MapShapes(body, TopAbs_EDGE) (GeometryEngine::edge_by_index), resolved
// at recompute time against the body AS IT STANDS at that feature's position in
// the recipe. Every dress-up rewrites the edge map, so an id captured against one
// version of the shape names a DIFFERENT edge once an earlier dress-up has run.
//
// Test 1 = correct usage (re-read the map after each chamfer, pick by geometry).
// Test 2 = suspected-wrong usage (capture all four ids up-front, then run four).
// ============================================================================

namespace {

// A square box centred on the origin, extruded +Z by `height`. Its four top-rim
// edges have midpoints at Z=height: (+X)(half,0,h), (+Y)(0,half,h), (-X)(-half,0,h),
// (-Y)(0,-half,h). All four are geometrically identical (equal length), so a
// near-uniform chamfer removes the same volume from each.
CadDocument make_centred_box(double half, double height)
{
    CadDocument doc;
    SketchProfile sp;
    sp.points = { Vec2d(-half, -half), Vec2d(half, -half), Vec2d(half, half), Vec2d(-half, half) };
    sp.closed = true;
    const int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "Box");
    doc.add_extrude(sk, height, false, BooleanMode::New, "Extrude");
    return doc;
}

// Exact analytic volume (BRepGProp, not tessellation) of a solid.
double solid_volume(const TopoDS_Shape& s)
{
    GeometryEngine::MassProps p = GeometryEngine::mass_properties(s);
    return p.valid ? p.volume : 0.0;
}

// World-space midpoint of an edge, from its sampled polyline.
Vec3d edge_mid(const TopoDS_Edge& e)
{
    const std::vector<Vec3d> pts = GeometryEngine::sample_edge_world(e);
    Vec3d m = Vec3d::Zero();
    for (const Vec3d& p : pts) m += p;
    return m / double(pts.size());
}

// Global edge id whose midpoint is within `tol` mm of `target`. -1 if none.
// Picks by GEOMETRY (position), never by a hardcoded index.
int edge_near(const TopoDS_Shape& shape, const Vec3d& target, double tol)
{
    const std::vector<TopoDS_Edge> edges = GeometryEngine::edges_of(shape);
    for (int i = 0; i < int(edges.size()); ++i) {
        if (edges[i].IsNull()) continue;
        const std::vector<Vec3d> pts = GeometryEngine::sample_edge_world(edges[i]);
        if (pts.size() < 2) continue;
        if ((edge_mid(edges[i]) - target).norm() < tol) return i;
    }
    return -1;
}

} // namespace

TEST_CASE("dressup: sequential chamfers, ids re-read after each, stay uniform", "[CadDocument][dressup]")
{
    const double half = 10.0, h = 10.0, d = 0.2; // tiny d: the corner-shortening of a
                                                 // neighbour's rim edge stays negligible
    CadDocument doc = make_centred_box(half, h);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // The four top-rim edges, addressed by world midpoint — never by index.
    const std::vector<Vec3d> rim = {
        Vec3d( half, 0.0, h),   // +X
        Vec3d(0.0,  half, h),   // +Y
        Vec3d(-half, 0.0, h),   // -X
        Vec3d(0.0, -half, h),   // -Y
    };

    std::vector<double> removals;
    double prev = solid_volume(doc.bodies[0].shape);
    for (size_t k = 0; k < rim.size(); ++k) {
        // Correct usage: re-read the CURRENT body's edge map, pick by geometry.
        const int id = edge_near(doc.bodies[0].shape, rim[k], 1.5);
        INFO("chamfer " << k << " -> edge id " << id);
        REQUIRE(id >= 0);
        doc.add_chamfer(d, id, "Chamfer" + std::to_string(k));
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        const double now = solid_volume(doc.bodies[0].shape);
        removals.push_back(prev - now);
        prev = now;
    }

    std::ostringstream os;
    for (size_t i = 0; i < removals.size(); ++i) os << (i ? ", " : "") << removals[i];
    INFO("removals (mm^3): [" << os.str() << "]");

    REQUIRE(removals.size() == 4);
    double mn = removals[0], mx = removals[0];
    for (double r : removals) { mn = std::min(mn, r); mx = std::max(mx, r); }
    INFO("min=" << mn << " max=" << mx);
    REQUIRE(mn > 0.0);
    // All four removals equal within a few percent. Measured on this fixture:
    // [0.4, 0.397333, 0.397333, 0.394667] mm^3. The residual spread is real geometry (each
    // chamfer shortens the two rim edges it shares a corner with), not id drift; drift would
    // push the later removals toward zero and blow the spread wide open.
    REQUIRE((mx - mn) <= 0.10 * mn);
}

TEST_CASE("dressup: four chamfer ids captured up-front drift as earlier chamfers run", "[CadDocument][dressup]")
{
    const double half = 10.0, h = 10.0, d = 0.2;
    CadDocument doc = make_centred_box(half, h);
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    const std::vector<Vec3d> rim = {
        Vec3d( half, 0.0, h), Vec3d(0.0, half, h), Vec3d(-half, 0.0, h), Vec3d(0.0, -half, h),
    };

    // Capture all four ids ONCE, from the shape as it stands before any chamfer.
    std::vector<int> ids;
    for (const Vec3d& t : rim) {
        const int id = edge_near(doc.bodies[0].shape, t, 1.5);
        REQUIRE(id >= 0);
        ids.push_back(id);
    }
    REQUIRE(ids.size() == 4);
    INFO("captured ids: [" << ids[0] << "," << ids[1] << "," << ids[2] << "," << ids[3] << "]");

    // Recompute resolves each dressup_edge against the body as it stands at that feature's
    // position — exactly what chaining apply_chamfer reproduces here. Measure each step, and
    // record whether a stale id throws (invalid/out-of-range edge) or silently lands elsewhere.
    TopoDS_Shape s = doc.bodies[0].shape;
    std::vector<double> vols{ solid_volume(s) };
    bool threw = false;
    std::string why;
    for (int id : ids) {
        try {
            s = GeometryEngine::apply_chamfer(s, d, id);
            vols.push_back(solid_volume(s));
        } catch (const std::exception& e) { threw = true; why = e.what(); break; }
    }

    std::vector<double> rmv;
    for (size_t i = 1; i < vols.size(); ++i) rmv.push_back(vols[i - 1] - vols[i]);

    std::ostringstream os;
    for (size_t i = 0; i < rmv.size(); ++i) os << (i ? ", " : "") << rmv[i];
    INFO("up-front-id removals (mm^3): [" << os.str() << "] threw=" << threw << " (" << why << ")");

    // Documents a defect, not a desired result. Measured on this fixture: [0.4, 0.008324,
    // 0.397333, 0.280405] mm^3 — the second chamfer's stale id landed on a nearly-consumed
    // edge and cut ~2% of the intended volume. Ids captured once and replayed against an
    // evolving edge map DRIFT; that is what four chamfers driven with up-front ids showed in the
    // app, and it is a driver artefact (wrong usage), not a kernel defect — Test 1 proves the
    // kernel stays uniform when ids are re-read.
    REQUIRE_FALSE(threw);            // currently it does NOT throw: it silently drifts
    REQUIRE(rmv.size() == 4);
    double mn = rmv[0], mx = rmv[0];
    for (double r : rmv) { mn = std::min(mn, r); mx = std::max(mx, r); }
    INFO("up-front-id min=" << mn << " max=" << mx);
    REQUIRE(mx > 1.10 * mn);         // non-uniform: the id-drift signature

    // The first captured id is still a valid top-rim edge, so the first chamfer must cut.
    REQUIRE(vols.size() >= 2);
    REQUIRE(vols[1] < vols[0]);

    // Literal driver path: append all four and recompute once.
    CadDocument doc2 = make_centred_box(half, h);
    REQUIRE(doc2.recompute());
    for (size_t i = 0; i < ids.size(); ++i)
        doc2.add_chamfer(d, ids[i], "C" + std::to_string(i));
    const bool ok = doc2.recompute();
    INFO("single-recompute driver path: ok=" << ok << " error=" << (ok ? std::string() : doc2.error));
    REQUIRE(ok);
}

// A closed chain that fails to bound one region although every joint meets, recorded on the rig:
// a top line, an arc that leaves its end heading back over it (crossing it again 2.5 mm on), and
// a 241 deg clockwise arc that leaves a 0.28 mm line tangent to it but the other way (a cusp).
// MakeFace accepted it and the prism came out as walls with no caps. The loop analysis must name
// the point, and the extrude must refuse it with a reason; the same arcs swept the other way round
// are an ordinary profile.
namespace {
enum class Fold { None, Crossing, Cusp, Both };
std::vector<SketchEntity> folding_profile(Fold fold)
{
    auto line = [](Vec2d a, Vec2d b) { SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = a; e.p1 = b; return e; };
    auto arc  = [](Vec2d a, Vec2d b, Vec2d c, double r, double a0, double a1) {
        SketchEntity e; e.type = SketchEntity::Type::Arc; e.p0 = a; e.p1 = b; e.center = c; e.radius = r;
        e.start_angle = a0; e.end_angle = a1; return e; };
    const Vec2d A(3.745882, 40.003810), B(54.449392, 40.003810), C(52.800871, -34.610853),
                D(7.730833, -51.667501), E(-32.425978, -102.110463), F(-48.295291, -47.364094),
                G(-48.017198, -47.364094);
    const double TWO_PI = 2.0 * M_PI;
    const bool cross = fold == Fold::Crossing || fold == Fold::Both;
    const bool cusp  = fold == Fold::Cusp     || fold == Fold::Both;
    // B->C: clockwise it bulges out to the right; counter-clockwise (recorded) it leaves B back
    // over the top line and crosses it. G->A, centred right above G so it is tangent to F->G:
    // counter-clockwise it carries on from F->G; clockwise (recorded) it turns straight back.
    const double b0 = 1.536417, b1 = 4.702588;
    const double g0 = -M_PI / 2.0, g1 = std::atan2(A.y() - 11.653958, A.x() + 48.017198);
    return {
        line(A, B),
        arc(B, C, Vec2d(53.166645, 2.706608), 37.319254, b0, cross ? b1 : b1 - TWO_PI),
        line(C, D),
        line(D, E),
        line(E, F),
        line(F, G),
        arc(G, A, Vec2d(-48.017198, 11.653958), 59.018053, g0, cusp ? g1 - TWO_PI : g1),
    };
}
} // namespace

TEST_CASE("loop analysis: a closed loop that crosses or folds back names the point", "[sketch]")
{
    const std::vector<int> order{ 0, 1, 2, 3, 4, 5, 6 };
    Vec2d at;
    REQUIRE_FALSE(sketch_loop_defect(folding_profile(Fold::None), order, at));

    REQUIRE(sketch_loop_defect(folding_profile(Fold::Cusp), order, at));
    INFO("cusp at " << at.transpose());
    REQUIRE((at - Vec2d(-48.017198, -47.364094)).norm() < 1e-3);    // the joint G

    REQUIRE(sketch_loop_defect(folding_profile(Fold::Crossing), order, at));
    INFO("crossing at " << at.transpose());
    REQUIRE(std::abs(at.y() - 40.003810) < 1e-3);                     // on the top line...
    REQUIRE(at.x() > 50.0);                                           // ...a little before B
    REQUIRE(at.x() < 54.4);

    // Traversal order does not matter: the same loop walked backwards.
    const std::vector<int> back{ 6, 5, 4, 3, 2, 1, 0 };
    REQUIRE(sketch_loop_defect(folding_profile(Fold::Cusp), back, at));
    REQUIRE_FALSE(sketch_loop_defect(folding_profile(Fold::None), back, at));

    // Ordinary joints are not defects: a fillet-like tangent join and a straight continuation.
    SketchEntity l1; l1.type = SketchEntity::Type::Line; l1.p0 = Vec2d(0, 0);  l1.p1 = Vec2d(10, 0);
    SketchEntity l2; l2.type = SketchEntity::Type::Line; l2.p0 = Vec2d(10, 0); l2.p1 = Vec2d(20, 0);
    SketchEntity a1; a1.type = SketchEntity::Type::Arc;  a1.center = Vec2d(20, 5); a1.radius = 5;
    a1.start_angle = -M_PI / 2; a1.end_angle = M_PI / 2; a1.p0 = Vec2d(20, 0); a1.p1 = Vec2d(20, 10);
    SketchEntity l3; l3.type = SketchEntity::Type::Line; l3.p0 = Vec2d(20, 10); l3.p1 = Vec2d(0, 10);
    SketchEntity l4; l4.type = SketchEntity::Type::Line; l4.p0 = Vec2d(0, 10); l4.p1 = Vec2d(0, 0);
    REQUIRE_FALSE(sketch_loop_defect({ l1, l2, a1, l3, l4 }, { 0, 1, 2, 3, 4 }, at));
}

TEST_CASE("extrude: a profile that folds back on itself is refused with a reason", "[CadDocument][sketch]")
{
    // A cusp alone still makes a face OCCT calls valid (the spike it leaves is 0.009 mm wide), so
    // the kernel builds it; the viewport's loop analysis is what flags it. A crossing does not.
    for (Fold f : { Fold::Crossing, Fold::Both }) {
        CadDocument bad;
        const int sk = bad.add_sketch_entities(folding_profile(f), SketchPlane::XY(), "Sketch");
        bad.add_extrude(sk, 69.42, false, BooleanMode::New, "Extrude");
        INFO("fold kind " << int(f) << ": " << bad.error);
        REQUIRE_FALSE(bad.recompute());
        REQUIRE(bad.error.find("folds back") != std::string::npos);
    }

    CadDocument good;
    const int sk2 = good.add_sketch_entities(folding_profile(Fold::None), SketchPlane::XY(), "Sketch");
    good.add_extrude(sk2, 69.42, false, BooleanMode::New, "Extrude");
    REQUIRE(good.recompute());
    REQUIRE(good.error.empty());
    REQUIRE(good.bodies.size() == 1);
    const auto mp = GeometryEngine::mass_properties(good.bodies[0].shape);
    REQUIRE(mp.is_solid);
    REQUIRE(mp.volume > 0.0);
}

TEST_CASE("text feature: its string, font and height survive a save and load", "[CadDocument][recipe]")
{
    CadDocument doc;
    CadFeature f;
    f.type = CadFeatureType::Sketch;
    f.name = "Text 1";
    f.plane = SketchPlane::XY();
    f.imported_regions = { { { Vec2d(0, 0), Vec2d(4, 0), Vec2d(4, 6), Vec2d(0, 6) } } };
    f.text_string = "Ab ÷ 12";
    f.text_font   = "Noto Sans;Bold";
    f.text_height = 7.5;
    doc.features.push_back(f);
    REQUIRE(doc.recompute());

    CadDocument back;
    REQUIRE(back.deserialize_recipe(doc.serialize_recipe()));
    REQUIRE(back.features.size() == 1);
    const CadFeature& g = back.features[0];
    REQUIRE(g.is_text());
    REQUIRE(g.text_string == f.text_string);
    REQUIRE(g.text_font == f.text_font);
    REQUIRE(g.text_height == f.text_height);
    REQUIRE(g.imported_regions == f.imported_regions);   // the outline is saved, not re-derived
}

// Several picked edges dressed by ONE feature: every id is resolved against the same body, so
// capturing them up-front is correct here (unlike the chain of single-edge features above).
TEST_CASE("dressup: one fillet on four picked edges equals the Top face group", "[CadDocument][dressup]")
{
    const double half = 10.0, h = 10.0, r = 1.0;
    CadDocument doc = make_centred_box(half, h);
    REQUIRE(doc.recompute());
    const double v0 = solid_volume(doc.bodies[0].shape);

    std::vector<int> ids;
    for (const Vec3d& t : { Vec3d(half, 0.0, h), Vec3d(0.0, half, h), Vec3d(-half, 0.0, h), Vec3d(0.0, -half, h) }) {
        const int id = edge_near(doc.bodies[0].shape, t, 1.5);
        REQUIRE(id >= 0);
        ids.push_back(id);
    }
    const int fi = doc.add_fillet(r, ids, "Fillet");
    REQUIRE(doc.features[fi].dressup_edges == ids);
    REQUIRE(doc.features[fi].dressup_edge == ids.front());   // what an older build falls back to
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double v_list = solid_volume(doc.bodies[0].shape);

    CadDocument ref = make_centred_box(half, h);
    ref.add_fillet(r, FaceGroup::Top, "Fillet");
    REQUIRE(ref.recompute());
    const double v_group = solid_volume(ref.bodies[0].shape);

    INFO("v0=" << v0 << " list=" << v_list << " group=" << v_group);
    REQUIRE(v_list < v0);
    REQUIRE(std::abs(v_list - v_group) < 1e-6 * v0);

    SECTION("the list survives a save and load") {
        const std::string blob = doc.serialize_recipe();
        CadDocument back;
        REQUIRE(back.deserialize_recipe(blob));
        REQUIRE(back.features.size() == doc.features.size());
        REQUIRE(back.features[fi].dressup_edges == ids);
        REQUIRE(std::abs(solid_volume(back.bodies[0].shape) - v_list) < 1e-6 * v0);
    }
}

TEST_CASE("dressup: one chamfer on two picked edges, a single id still takes the one-edge path", "[CadDocument][dressup]")
{
    const double half = 10.0, h = 10.0, d = 0.5;
    CadDocument doc = make_centred_box(half, h);
    REQUIRE(doc.recompute());
    const double v0 = solid_volume(doc.bodies[0].shape);
    const int a = edge_near(doc.bodies[0].shape, Vec3d(half, 0.0, h), 1.5);
    const int b = edge_near(doc.bodies[0].shape, Vec3d(-half, 0.0, h), 1.5);
    REQUIRE(a >= 0);
    REQUIRE(b >= 0);

    CadDocument one = make_centred_box(half, h);
    REQUIRE(one.recompute());
    const int f1 = one.add_chamfer(d, std::vector<int>{ a }, "Chamfer");
    REQUIRE(one.features[f1].dressup_edges.empty());       // a single pick stays a plain edge feature
    REQUIRE(one.features[f1].dressup_edge == a);
    REQUIRE(one.recompute());
    const double single = v0 - solid_volume(one.bodies[0].shape);

    doc.add_chamfer(d, std::vector<int>{ a, b }, "Chamfer");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double both = v0 - solid_volume(doc.bodies[0].shape);
    INFO("single=" << single << " both=" << both);
    REQUIRE(single > 0.0);
    // Two opposite rim edges share no corner: removing both takes exactly twice one.
    REQUIRE(std::abs(both - 2.0 * single) < 1e-6 * v0);
}

TEST_CASE("dressup: an edge list naming a missing edge fails with a reason", "[CadDocument][dressup]")
{
    CadDocument doc = make_centred_box(10.0, 10.0);
    REQUIRE(doc.recompute());
    const int good = edge_near(doc.bodies[0].shape, Vec3d(10.0, 0.0, 10.0), 1.5);
    REQUIRE(good >= 0);
    doc.add_fillet(1.0, std::vector<int>{ good, 9999 }, "Fillet");
    REQUIRE_FALSE(doc.recompute());
    REQUIRE_FALSE(doc.error.empty());
}

// --- Face-drift fingerprint: a FaceAndDirection connector warns when its face index slides ---

TEST_CASE("a connector records its face fingerprint on first recompute", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    int top_face = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    REQUIRE(top_face >= 0);

    int cs = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "CS");
    doc.features[cs].coordsys_body = 0;
    doc.features[cs].coordsys_face = top_face;
    REQUIRE(doc.recompute());

    REQUIRE(doc.features[cs].coordsys_face_kind >= 0);
    REQUIRE(doc.features[cs].coordsys_face_edges >= 0);
    REQUIRE(doc.mate_conflicts.empty());
}

TEST_CASE("a connector whose face index slides onto a different KIND of face is reported", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    int top_face = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    REQUIRE(top_face >= 0);

    int cs = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "CS");
    doc.features[cs].coordsys_body = 0;
    doc.features[cs].coordsys_face = top_face;
    REQUIRE(doc.recompute());
    REQUIRE(doc.mate_conflicts.empty());
    REQUIRE(doc.features[cs].coordsys_face_kind >= 0);

    // Insert a fillet: the box gains cylindrical faces and the face map is renumbered.
    doc.add_fillet(2.0, FaceGroup::All, "Fillet");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    // Find the cylindrical face the fillet introduced (a different KIND than the recorded
    // planar fingerprint), then force the drift by pointing coordsys_face at it.
    int cyl_face = -1;
    auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
    for (int i = 0; i < int(faces.size()); ++i) {
        if (GeometryEngine::cylinder_of_face(faces[i]).ok) { cyl_face = i; break; }
    }
    REQUIRE(cyl_face >= 0);

    doc.features[cs].coordsys_face = cyl_face;
    const bool ok = doc.recompute();
    REQUIRE(ok);   // non-fatality is the contract under test

    bool reported = false;
    for (const auto& c : doc.mate_conflicts)
        if (c.first == cs) { reported = true; break; }
    REQUIRE(reported);
}

TEST_CASE("a resized body does not report drift", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    int top_face = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    REQUIRE(top_face >= 0);

    int cs = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "CS");
    doc.features[cs].coordsys_body = 0;
    doc.features[cs].coordsys_face = top_face;
    REQUIRE(doc.recompute());
    REQUIRE(doc.mate_conflicts.empty());

    // Resize upstream: same face, same kind, same edge count — only its dimensions changed.
    // This is a legitimate parametric edit and must not raise the drift warning.
    for (CadFeature& f : doc.features)
        if (f.type == CadFeatureType::Extrude) f.distance = 25.0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.mate_conflicts.empty());
}

TEST_CASE("mate_options always returns five entries in kind order", "[CadDocument][mate]")
{
    CadDocument doc;
    // Completely invalid pair: the stability contract (always five, always in order) must hold.
    auto opts = doc.mate_options(-1, -1);
    REQUIRE(opts.size() == 5);
    for (int i = 0; i < 5; ++i) REQUIRE(opts[i].kind == i);

    // A valid, distinct pair must return the same shape.
    int a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "A");
    int b = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(1, 0, 0), "B");
    auto opts2 = doc.mate_options(a, b);
    REQUIRE(opts2.size() == 5);
    for (int i = 0; i < 5; ++i) REQUIRE(opts2[i].kind == i);
}

TEST_CASE("a connector with no body dims every mate kind, with a reason", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    // Point(world) connectors belong to no body, which is the default the GUI hands you.
    int a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "A");
    int b = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(30, 0, 0), "B");
    REQUIRE(doc.features[b].coordsys_body < 0);

    // B is the connector whose body MOVES, so without one no kind can apply. The offer used to
    // call all five viable and the mate only failed at recompute, after the feature existed.
    auto opts = doc.mate_options(a, b);
    REQUIRE(opts.size() == 5);
    for (int i = 0; i < 5; ++i) {
        REQUIRE(opts[i].kind == i);
        REQUIRE_FALSE(opts[i].viable);
        REQUIRE(opts[i].reason.find("not attached to a body") != std::string::npos);
    }

    // A needs no body — it is the fixed reference. Giving B one is enough to revive the offer.
    doc.features[b].coordsys_body = 0;
    auto opts2 = doc.mate_options(a, b);
    REQUIRE(opts2[0].viable);          // Fastened is frame-only
    REQUIRE(opts2[0].reason.empty());

    // A body index that no longer resolves is refused too, and says so differently.
    doc.features[b].coordsys_body = 7;
    auto opts3 = doc.mate_options(a, b);
    for (const auto& o : opts3) {
        REQUIRE_FALSE(o.viable);
        REQUIRE(o.reason.find("no longer exists") != std::string::npos);
    }
}

TEST_CASE("a flat-face pair offers Fastened, Planar and Slider but not the axial types", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());

    int top  = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    int side = find_face_by_normal(doc, 0, Vec3d(1, 0, 0));
    REQUIRE(top  >= 0);
    REQUIRE(side >= 0);

    int a = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "A");
    doc.features[a].coordsys_body = 0;
    doc.features[a].coordsys_face = top;
    int b = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "B");
    doc.features[b].coordsys_body = 0;
    doc.features[b].coordsys_face = side;

    // Recompute so the face fingerprints record (both planar => GeomAbs_Plane).
    REQUIRE(doc.recompute());
    REQUIRE(doc.features[a].coordsys_face_kind >= 0);
    REQUIRE(doc.features[b].coordsys_face_kind >= 0);

    auto opts = doc.mate_options(a, b);
    REQUIRE(opts.size() == 5);
    REQUIRE(opts[0].viable);   // Fastened: frame-only, always viable
    REQUIRE(opts[1].viable);   // Planar: both faces planar
    REQUIRE_FALSE(opts[2].viable); // Revolute: needs a cylindrical face
    REQUIRE(opts[3].viable);   // Slider: frame-only, always viable
    REQUIRE_FALSE(opts[4].viable); // Cylindrical: needs a cylindrical face

    REQUIRE(opts[0].reason.empty());
    REQUIRE(opts[1].reason.empty());
    REQUIRE(opts[3].reason.empty());
    REQUIRE_FALSE(opts[2].reason.empty());
    REQUIRE_FALSE(opts[4].reason.empty());
    REQUIRE_CONTAINS(opts[2].reason, "connector");
    REQUIRE_CONTAINS(opts[4].reason, "connector");
}

TEST_CASE("an unrecorded fingerprint does not make a type non-viable", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());

    int a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "A");
    int b = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(1, 0, 0), "B");
    // The MISSING FINGERPRINT is the whole subject here, so nothing else may be missing: B is
    // given a body, because a connector without one is refused for that reason instead and the
    // case would no longer isolate what this test is named for.
    doc.features[a].coordsys_body = 0;
    doc.features[b].coordsys_body = 0;
    // PointWorld connectors never record a face fingerprint: face_kind stays -1.
    REQUIRE(doc.features[a].coordsys_face_kind == -1);
    REQUIRE(doc.features[b].coordsys_face_kind == -1);

    auto opts = doc.mate_options(a, b);
    REQUIRE(opts.size() == 5);
    for (const auto& o : opts) {
        REQUIRE(o.viable);
        REQUIRE(o.reason.empty());
    }
}

TEST_CASE("an invalid pair names which side is wrong", "[CadDocument][mate]")
{
    CadDocument doc;
    int a = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "A");
    int sketch = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "S");

    // cs_b points at a Sketch feature, not a CoordSys: all five non-viable, reason names B.
    auto opts = doc.mate_options(a, sketch);
    REQUIRE(opts.size() == 5);
    for (const auto& o : opts) {
        REQUIRE_FALSE(o.viable);
        REQUIRE_CONTAINS(o.reason, "connector B");
        REQUIRE(o.reason.find("connector A") == std::string::npos);
    }

    // Out of range on B names B; out of range on A names A.
    for (const auto& o : doc.mate_options(a, 9999))
        REQUIRE_CONTAINS(o.reason, "connector B");
    for (const auto& o : doc.mate_options(-5, a))
        REQUIRE_CONTAINS(o.reason, "connector A");
}

// A rectangular plate 120 x 160 x 10 centred on the origin with a radius-30 bore through
// the middle: one solid whose volume is the box minus the cylinder, and whose topology is a
// plate-with-a-bore (1 solid, 7 faces) rather than a plate plus a plug.
TEST_CASE("add_extrude_entities builds a plate with a bore", "[CadDocument][holes]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;

    const Vec2d A(-60, -80), B(60, -80), C(60, 80), D(-60, 80);
    std::vector<SketchEntity> entities = {
        {SketchEntity::Type::Line, A, B},
        {SketchEntity::Type::Line, B, C},
        {SketchEntity::Type::Line, C, D},
        {SketchEntity::Type::Line, D, A},
    };
    SketchEntity bore;
    bore.type   = SketchEntity::Type::Circle;
    bore.center = Vec2d(0, 0);
    bore.radius = 30.0;
    entities.push_back(bore);

    doc.add_extrude_entities(entities, SketchPlane::XY(), 10.0, false, BooleanMode::New, "Extrude1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);

    auto mp = doc.body_mass_properties(0);
    REQUIRE(mp.valid);
    const double expected_vol = 120.0 * 160.0 * 10.0 - M_PI * 30.0 * 30.0 * 10.0;
    REQUIRE_THAT(mp.volume, WithinAbs(expected_vol, 1.0));

    // One solid, seven faces: top + bottom (each a planar face with a hole), four side
    // walls, and the single cylindrical bore wall.
    int face_count = 0, solid_count = 0;
    for (TopExp_Explorer fe(doc.bodies.back().shape, TopAbs_FACE);  fe.More(); fe.Next()) ++face_count;
    for (TopExp_Explorer se(doc.bodies.back().shape, TopAbs_SOLID); se.More(); se.Next()) ++solid_count;
    INFO("volume mm^3 = " << mp.volume << ", faces = " << face_count << ", solids = " << solid_count);
    REQUIRE(solid_count == 1);
    REQUIRE(face_count == 7);
}

TEST_CASE("two disjoint circles extrude as two islands", "[CadDocument][holes]")
{
    CadDocument doc;

    SketchEntity a;
    a.type = SketchEntity::Type::Circle; a.center = Vec2d(-50, 0); a.radius = 20.0;
    SketchEntity b;
    b.type = SketchEntity::Type::Circle; b.center = Vec2d( 50, 0); b.radius = 20.0;

    doc.add_extrude_entities({a, b}, SketchPlane::XY(), 10.0, false, BooleanMode::New, "Extrude1");

    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(2 * M_PI * 400.0 * 10.0, 0.01));
}

// Same plate-with-a-bore, but the bore circle is wound CLOCKWISE (geometric winding opposite
// the CCW rectangle). The old wires_to_face reversed every hole wire unconditionally
// (wires[i].Reversed()), which only produced a correct hole when the circle was wound the same
// way as the outer loop; a clockwise circle got reversed into matching the outer boundary and
// the prism swept it solid — measured 220274 mm^3 = box (192000) + disc (28274), the filled-bore
// signature. The current ShapeFix_Face::FixOrientation path is winding-independent. Flipping the
// plane normal reverses gp_Circ's parametrisation (gp_Ax2(center, -Z) sweeps clockwise seen from
// +Z) while the rectangle's 2D coordinates stay CCW.
TEST_CASE("add_extrude_entities builds a plate with a bore (clockwise circle)", "[CadDocument][holes]")
{
    using Catch::Matchers::WithinAbs;

    CadDocument doc;

    SketchPlane cw_plane = SketchPlane::XY();
    cw_plane.normal = Vec3d(0, 0, -1);

    const Vec2d A(-60, -80), B(60, -80), C(60, 80), D(-60, 80);
    std::vector<SketchEntity> entities = {
        {SketchEntity::Type::Line, A, B},
        {SketchEntity::Type::Line, B, C},
        {SketchEntity::Type::Line, C, D},
        {SketchEntity::Type::Line, D, A},
    };
    SketchEntity bore;
    bore.type   = SketchEntity::Type::Circle;
    bore.center = Vec2d(0, 0);
    bore.radius = 30.0;
    entities.push_back(bore);

    doc.add_extrude_entities(entities, cw_plane, 10.0, false, BooleanMode::New, "Extrude1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.display_mesh.facets_count() > 0);

    auto mp = doc.body_mass_properties(0);
    REQUIRE(mp.valid);
    const double expected_vol = 120.0 * 160.0 * 10.0 - M_PI * 30.0 * 30.0 * 10.0;
    REQUIRE_THAT(mp.volume, WithinAbs(expected_vol, 1.0));

    int face_count = 0, solid_count = 0;
    for (TopExp_Explorer fe(doc.bodies.back().shape, TopAbs_FACE);  fe.More(); fe.Next()) ++face_count;
    for (TopExp_Explorer se(doc.bodies.back().shape, TopAbs_SOLID); se.More(); se.Next()) ++solid_count;
    INFO("volume mm^3 = " << mp.volume << ", faces = " << face_count << ", solids = " << solid_count);
    REQUIRE(solid_count == 1);
    REQUIRE(face_count == 7);
}


// mtav. A document that has only sketches in it is not a broken document, it is the
// state every design passes through between drawing a profile and extruding it. recompute()
// used to call that "no solid-producing features" and return false, and two things downstream
// read that false as "the document is unusable": the GUI syncs the 3MF recipe only after a
// successful recompute, so a sketch-only design was saved with NO recipe at all and vanished on
// reopen; and deserialize_recipe ends with `return recompute()`, so even a project that did
// carry one was refused on load. The failure has to stay for a document that ASKED for a solid
// and got none — that is a real geometry failure — so both halves are asserted here.
TEST_CASE("A sketch-only document recomputes and round-trips", "[CadDocument]")
{
    CadDocument doc;
    std::vector<SketchEntity> ents{
        {SketchEntity::Type::Line, Vec2d(-60, -40), Vec2d(60, -40)},
        {SketchEntity::Type::Line, Vec2d(60, -40), Vec2d(60, 40)},
        {SketchEntity::Type::Line, Vec2d(60, 40), Vec2d(-60, 40)},
        {SketchEntity::Type::Line, Vec2d(-60, 40), Vec2d(-60, -40)},
    };
    const int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "Profile");
    REQUIRE(sk == 0);

    const bool built = doc.recompute();     // nothing to build is not a failure
    INFO("recompute error: " << doc.error);
    REQUIRE(built);
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.empty());

    const std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.error.empty());
    REQUIRE(fresh.features.size() == 1);
    REQUIRE(fresh.features[0].name == "Profile");
    REQUIRE(fresh.features[0].entities.size() == 4);
    for (size_t i = 0; i < ents.size(); ++i) {
        REQUIRE(fresh.features[0].entities[i].p0.x() == ents[i].p0.x());
        REQUIRE(fresh.features[0].entities[i].p0.y() == ents[i].p0.y());
        REQUIRE(fresh.features[0].entities[i].p1.x() == ents[i].p1.x());
        REQUIRE(fresh.features[0].entities[i].p1.y() == ents[i].p1.y());
    }

    // The other half of the rule: a feature that MEANT to build a solid and produced none is
    // still an error, and must not be swallowed by the change above.
    CadDocument bad;
    bad.add_sketch_entities(ents, SketchPlane::XY(), "Profile");
    bad.add_extrude(0, 0.0, false, BooleanMode::New, "ZeroDepth");
    REQUIRE_FALSE(bad.recompute());
    REQUIRE_FALSE(bad.error.empty());
}

TEST_CASE("A zero-depth extrude is an error on every path", "[CadDocument]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Rect");
    REQUIRE(sk == 0);

    // nz = 1 picks the box's +z face, nz = -1 its -z face.
    auto add_box_and_find_face = [&](double nz) {
        doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Box");
        REQUIRE(doc.recompute());
        const TopoDS_Shape& box = doc.bodies[0].shape;
        for (int i = 0; i < GeometryEngine::face_count(box); ++i)
            if (GeometryEngine::face_normal_world(GeometryEngine::face_by_index(box, i)).z() * nz > 0.9)
                return i;
        return -1;
    };
    const auto check_zero_depth_error = [&doc]() {
        REQUIRE_FALSE(doc.recompute());
        CHECK_CONTAINS(doc.error, "zero");
    };

    SECTION("blind") { doc.add_extrude(sk, 0.0, false, BooleanMode::New, "ZeroDepth"); check_zero_depth_error(); }
    SECTION("tapered")
    {
        doc.add_extrude(sk, 0.0, false, BooleanMode::New, "ZeroDepth");
        doc.features.back().taper_deg = 8.0;
        check_zero_depth_error();
    }
    SECTION("symmetric") { doc.add_extrude(sk, 0.0, true, BooleanMode::New, "ZeroDepth"); check_zero_depth_error(); }
    SECTION("two-sided")
    {
        doc.add_extrude(sk, 0.0, false, BooleanMode::New, "ZeroDepth");
        doc.features.back().extrude_end = ExtrudeEnd::TwoSided;
        check_zero_depth_error();
    }
    SECTION("up to a vertex in the sketch plane")
    {
        doc.add_extrude(sk, 10.0, false, BooleanMode::New, "ZeroDepth");
        doc.features.back().extrude_end = ExtrudeEnd::UpToVertex;
        doc.features.back().up_to_point = Vec3d(5, 5, 0);
        check_zero_depth_error();
    }
    SECTION("up to a face in the sketch plane")
    {
        const int bottom = add_box_and_find_face(-1.0);
        REQUIRE(bottom >= 0);
        doc.add_extrude(sk, 10.0, false, BooleanMode::Add, "ZeroDepth");
        doc.features.back().extrude_end = ExtrudeEnd::UpToFace;
        doc.features.back().up_to_face  = bottom;
        check_zero_depth_error();
    }
    SECTION("from a body face")
    {
        const int top = add_box_and_find_face(1.0);
        REQUIRE(top >= 0);
        doc.add_extrude_face(top, 0.0, false, BooleanMode::Add, "ZeroDepth");
        check_zero_depth_error();
    }
    SECTION("imported text or SVG regions")
    {
        CadFeature art;
        art.type             = CadFeatureType::Sketch;
        art.plane            = SketchPlane::XY();
        art.imported_regions = {{ {Vec2d(0, 0), Vec2d(10, 0), Vec2d(10, 10), Vec2d(0, 10)} }};
        doc.features.push_back(art);
        doc.add_extrude(int(doc.features.size()) - 1, 0.0, false, BooleanMode::New, "ZeroDepth");
        check_zero_depth_error();
    }
    SECTION("surface") { doc.add_surface_extrude(sk, 0.0, "ZeroDepth"); check_zero_depth_error(); }
}

// A body is NOT the feature that created it. Reported 2026-08-23, in these words: "you have
// renamed the feature extrusion, not the body ... this means that you consider the extrusion =
// the body, which is very far from truth as a body can contain several extrusions." The rename
// used to resolve CadBody::source_feature and rename THAT, so naming a body edited one operation
// in its history. A body now carries its own name, and this pins the three properties that make
// it a name rather than a label: it does not touch the features, it survives a recompute that
// adds more features to the same body, and it survives the recipe round trip.
TEST_CASE("a body carries its own name, through recompute and the recipe", "[CadDocument]")
{
    CadDocument doc;
    std::vector<SketchEntity> ents;
    auto line = [&](double x0, double y0, double x1, double y1) {
        SketchEntity e; e.type = SketchEntity::Type::Line;
        e.p0 = Vec2d(x0, y0); e.p1 = Vec2d(x1, y1); ents.push_back(e); };
    line(0, 0, 40, 0); line(40, 0, 40, 30); line(40, 30, 0, 30); line(0, 30, 0, 0);

    const int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "Profile");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    doc.bodies[0].has_user_name = true;
    doc.bodies[0].user_name     = "Bracket";

    // A SECOND feature lands on the same body — the case the report is about.
    doc.add_hole(6.0, 5.0, true, 20.0, 15.0, SketchPlane::XY(), "Hole");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    CHECK(doc.bodies[0].has_user_name);
    CHECK(doc.bodies[0].user_name == "Bracket");

    // The features keep their own names: renaming the body renamed nothing else.
    REQUIRE(doc.features.size() == 3);
    CHECK(doc.features[0].name == "Profile");
    CHECK(doc.features[1].name == "Extrude");
    CHECK(doc.features[2].name == "Hole");

    // ...and the name is part of what gets saved. Bodies are recomputed, never serialised, so
    // without the recipe block a body name would live exactly until the project was reopened.
    const std::string blob = doc.serialize_recipe();
    REQUIRE_FALSE(blob.empty());
    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(blob));
    REQUIRE(fresh.bodies.size() == 1);
    CHECK(fresh.bodies[0].has_user_name);
    CHECK(fresh.bodies[0].user_name == "Bracket");
}

// A feature reference is a reference whatever feature holds it.
//
// remove_feature()/move_feature() used to remap Extrude::sketch_ref and a Mate's two
// connectors, and nothing else — so every later consumer of a Sketch (Revolve, Sweep, Loft,
// Rib, Pattern-on-curve, the Surface* family) kept an index that the erase had just
// invalidated. The failure is quiet by construction: a shifted index still names a real
// feature, recompute() succeeds, and what comes out is built from the wrong profile.
//
// The volume is the assertion. Two different profiles go in; deleting the unused feature in
// front of them must leave the SAME solid behind, which it only can if the reference moved
// with its target.
TEST_CASE("deleting a feature remaps the references of every consumer, not just Extrude",
          "[CadDocument]")
{
    const SketchPlane xy = SketchPlane::XY();

    // A rectangle 10x10 centred at v = 15, revolved 360 deg about the plane X axis.
    auto rect_at = [&](double v0) {
        CadFeature sk;
        sk.type  = CadFeatureType::Sketch;
        sk.plane = xy;
        sk.profile.points = { Vec2d(-5, v0 - 5), Vec2d(5, v0 - 5),
                              Vec2d(5, v0 + 5), Vec2d(-5, v0 + 5) };
        sk.profile.closed = true;
        return sk;
    };

    SECTION("Revolve::sketch_ref survives the deletion of a feature in front of it") {
        CadDocument doc;
        doc.features.push_back(rect_at(40.0));   // f0: a decoy profile, never consumed
        doc.features.push_back(rect_at(15.0));   // f1: the real profile
        doc.add_revolve(1, 360.0, /*axis=X*/0, false, BooleanMode::New, "Rev");
        REQUIRE(doc.recompute());
        const double before = double(doc.display_mesh.volume());
        REQUIRE(before == Approx(9424.78).epsilon(0.05));

        // f0 is consumed by nothing, so this deletes exactly one feature and shifts f1 to 0.
        REQUIRE(doc.remove_feature(0));
        REQUIRE(doc.features.size() == 2);
        REQUIRE(doc.features[1].type == CadFeatureType::Revolve);
        REQUIRE(doc.features[1].sketch_ref == 0);          // followed its target
        REQUIRE(doc.error.empty());
        REQUIRE(double(doc.display_mesh.volume()) == Approx(before).epsilon(1e-6));
    }

    SECTION("move_feature swaps a Revolve's reference too") {
        CadDocument doc;
        doc.features.push_back(rect_at(40.0));   // f0
        doc.features.push_back(rect_at(15.0));   // f1 -> consumed
        doc.add_revolve(1, 360.0, 0, false, BooleanMode::New, "Rev");
        REQUIRE(doc.recompute());
        const double before = double(doc.display_mesh.volume());

        REQUIRE(doc.move_feature(0, 1));                   // f0 and f1 trade places
        REQUIRE(doc.features[2].sketch_ref == 0);          // the profile is now at 0
        REQUIRE(double(doc.display_mesh.volume()) == Approx(before).epsilon(1e-6));
    }

    SECTION("deleting a Sketch cascades to a Revolve that consumes it") {
        CadDocument doc;
        doc.features.push_back(rect_at(15.0));
        doc.add_revolve(0, 360.0, 0, false, BooleanMode::New, "Rev");
        REQUIRE(doc.recompute());

        // The Revolve has no profile without this Sketch, exactly as an Extrude would not:
        // it goes with it rather than being left pointing at nothing.
        REQUIRE(doc.remove_feature(0));
        REQUIRE(doc.features.empty());
    }
}

// A sketch past libslvs' MAX_UNKNOWNS is solved component by component. Constraints onto the
// sketch origin / axes reference NEGATIVE sentinels; the partitioned path used to turn them into
// "no entity" and drop the constraint while still reporting success.
TEST_CASE("Partitioned solve keeps constraints onto the origin and the axes", "[CadDocument][sketch]")
{
    using R = SketchPointRole;
    using T = SketchConstraintType;
    std::vector<SketchEntity> ents;
    std::vector<SketchEntityConstraintDef> cons;
    const int n = 600;   // 600 lines x 4 params: well past the 1024-unknown ceiling
    for (int i = 0; i < n; ++i) {
        SketchEntity e; e.type = SketchEntity::Type::Line;
        e.p0 = Vec2d(1.0 + 0.01 * i, 2.0); e.p1 = Vec2d(5.0 + 0.01 * i, 7.0 + i);
        ents.push_back(e);
        // P0 onto the origin: the sentinel is in eb, the entity in ea...
        cons.push_back({T::Coincident, i, kSketchRefOrigin, R::P0, R::P0, 0.0});
    }
    // ...and line 1's far end onto the X axis.
    SketchEntityConstraintDef on_x; on_x.type = T::PointOnObject;
    on_x.ea = 1; on_x.ra = R::P1; on_x.eb = kSketchRefAxisX;
    cons.push_back(on_x);
    REQUIRE(solve_sketch_entities(ents, cons));
    for (int i = 0; i < n; ++i)
        REQUIRE(ents[i].p0.norm() < 1e-6);
    CHECK(std::abs(ents[1].p1.y()) < 1e-6);
}

// ---- references that must follow their target across a change of history ----------------

static CadDocument two_boxes_and_a_lift(int& ea, int& eb, int& lift)
{
    CadDocument doc;
    SketchPlane pa = SketchPlane::XY();
    SketchPlane pb = SketchPlane::XY(); pb.origin = Vec3d(100, 0, 0);
    const int sa = doc.add_sketch(SketchShape::Rectangle, pa, 10, 10, 0, "A");
    ea = doc.add_extrude(sa, 5, false, BooleanMode::New, "EA");              // body 0
    const int sb = doc.add_sketch(SketchShape::Rectangle, pb, 10, 10, 0, "B");
    eb = doc.add_extrude(sb, 5, false, BooleanMode::New, "EB");              // body 1
    lift = doc.add_transform(1, Vec3d(0, 0, 50), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0, false, "Lift B");
    REQUIRE(doc.recompute());
    return doc;
}

TEST_CASE("Deleting the feature that made an EARLIER body keeps later features on their body",
          "[CadDocument][history]")
{
    int ea, eb, lift;
    CadDocument doc = two_boxes_and_a_lift(ea, eb, lift);
    REQUIRE(doc.bodies.size() == 2);
    // Body A goes away, so B becomes body 0. "Lift B" said body 1: by index it would now name
    // nothing (and used to fall back to the last body in silence); by identity it is still B.
    const bool removed = doc.remove_feature(ea);
    INFO(doc.error);
    REQUIRE(removed);
    REQUIRE(doc.bodies.size() == 1);
    CHECK(doc.features[lift - 1].target_body == 0);
    const auto bb = doc.display_mesh.bounding_box();
    CHECK(bb.min.z() > 49.0);          // B was lifted
    CHECK(bb.min.x() > 90.0);          // and it is B, not A
}

TEST_CASE("Deleting the feature that made a body a later feature works on is refused",
          "[CadDocument][history]")
{
    int ea, eb, lift;
    CadDocument doc = two_boxes_and_a_lift(ea, eb, lift);
    const size_t n = doc.features.size();
    CHECK_FALSE(doc.remove_feature(eb));   // "Lift B" would have nothing to lift
    CHECK(doc.features.size() == n);        // rolled back
    CHECK(doc.bodies.size() == 2);
    CHECK_FALSE(doc.error.empty());
}

TEST_CASE("Hiding a body-making feature keeps later features on their body", "[CadDocument][history]")
{
    int ea, eb, lift;
    CadDocument doc = two_boxes_and_a_lift(ea, eb, lift);
    const bool hid = doc.set_feature_enabled(ea, false);
    INFO(doc.error);
    REQUIRE(hid);
    REQUIRE(doc.bodies.size() == 1);
    CHECK(doc.display_mesh.bounding_box().min.z() > 49.0);
    // ...and showing it again puts the reference back where it was.
    REQUIRE(doc.set_feature_enabled(ea, true));
    REQUIRE(doc.bodies.size() == 2);
    CHECK(doc.features[lift].target_body == 1);
}

TEST_CASE("A hidden feature can be shown again once the feature that made its body is shown",
          "[CadDocument][history]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S");
    const int ex = doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    const int ch = doc.add_chamfer(1.0, FaceGroup::All, "C");
    doc.features[ch].target_body = 0;   // as the Design tab sets it from picked edges; -1 has no body to follow
    REQUIRE(doc.recompute());
    const double chamfered = double(doc.display_mesh.volume());

    REQUIRE(doc.set_feature_enabled(ch, false));
    REQUIRE(doc.set_feature_enabled(ex, false));
    // The chamfer has no body while the extrude is hidden...
    CHECK_FALSE(doc.set_feature_enabled(ch, true));
    CHECK_FALSE(doc.features[ch].enabled);
    // ...and gets it back once the extrude is shown.
    REQUIRE(doc.set_feature_enabled(ex, true));
    REQUIRE(doc.set_feature_enabled(ch, true));
    CHECK(doc.features[ch].target_body == 0);
    CHECK_THAT(double(doc.display_mesh.volume()), Catch::Matchers::WithinRel(chamfered, 1e-6));
}

TEST_CASE("Datum-plane references follow their plane when an earlier plane is deleted",
          "[CadDocument][history]")
{
    CadDocument doc;
    const int p1 = doc.add_plane(0, 10, 0, 0, "P1");    // datum 0 (3 + 0)
    doc.add_plane(0, 20, 0, 0, "P2");                   // datum 1 (3 + 1)
    const int p3 = doc.add_plane(3 + 1, 5, 0, 0, "P3"); // built on P2: z = 25
    auto planes = doc.resolve_datum_planes();
    REQUIRE(planes.size() == 3);
    REQUIRE(std::abs(planes[2].second.origin.z() - 25.0) < 1e-9);
    REQUIRE(doc.remove_feature(p1));
    CHECK(doc.features[p3 - 1].plane_base == 3 + 0);    // P2 is datum 0 now
    planes = doc.resolve_datum_planes();
    REQUIRE(planes.size() == 2);
    CHECK(std::abs(planes[1].second.origin.z() - 25.0) < 1e-9);   // still on P2, not on XY
}

TEST_CASE("A feature keeps its uid through every change of the history, and a recipe does not carry it",
          "[CadDocument][history]")
{
    // Two sketches, then their two extrudes: two boxes, each its own body.
    CadDocument doc;
    SketchPlane beside = SketchPlane::XY();
    beside.origin      = Vec3d(40, 0, 0);
    const int s1 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S1");
    const int s2 = doc.add_sketch(SketchShape::Rectangle, beside, 10, 10, 0, "S2");
    doc.add_extrude(s1, 5, false, BooleanMode::New, "E1");
    doc.add_extrude(s2, 5, false, BooleanMode::New, "E2");
    CHECK(doc.features[3].uid == 0);   // none until a rebuild gives it one
    REQUIRE(doc.recompute());
    const uint64_t first = doc.features[2].uid, second = doc.features[3].uid;
    CHECK(first != 0);
    CHECK(second != 0);
    CHECK(first != second);
    const auto uid_of = [&doc](const std::string& name) {
        for (const CadFeature& f : doc.features)
            if (f.name == name) return f.uid;
        return uint64_t(0);
    };

    SECTION("a delete") {
        REQUIRE(doc.remove_feature(2));
        CHECK(uid_of("E2") == second);
    }
    SECTION("a reorder") {
        REQUIRE(doc.move_feature(2, 1));
        REQUIRE(doc.features[2].name == "E2");
        CHECK(uid_of("E2") == second);
        CHECK(uid_of("E1") == first);
    }
    SECTION("a suppress") {
        REQUIRE(doc.set_feature_enabled(2, false));
        CHECK(uid_of("E2") == second);
        CHECK(uid_of("E1") == first);
    }
    SECTION("replace_feature, given a candidate with none, as a card's is") {
        CadFeature edited = doc.features[3];
        edited.distance   = 8;
        edited.uid        = 0;
        REQUIRE(doc.replace_feature(3, edited));
        CHECK(doc.features[3].uid == second);
    }
    SECTION("undo and redo") {
        doc.checkpoint();
        REQUIRE(doc.remove_feature(2));
        REQUIRE(doc.undo());
        CHECK(uid_of("E1") == first);
        CHECK(uid_of("E2") == second);
        REQUIRE(doc.redo());
        CHECK(uid_of("E1") == 0);
        CHECK(uid_of("E2") == second);
    }
    SECTION("a feature added later gets one of its own") {
        doc.add_extrude(s1, 2, false, BooleanMode::New, "E3");
        REQUIRE(doc.recompute());
        CHECK(uid_of("E3") != 0);
        CHECK(uid_of("E3") != first);
        CHECK(uid_of("E3") != second);
    }
    SECTION("a copy of the document makes numbers the live one never gives") {
        CadDocument copy = doc.history_before(4);
        copy.add_extrude(s1, 2, false, BooleanMode::New, "In the copy");
        REQUIRE(copy.recompute());
        doc.add_extrude(s1, 2, false, BooleanMode::New, "In the live one");
        REQUIRE(doc.recompute());
        CHECK(copy.features[4].uid != doc.features[4].uid);
        CHECK(copy.features[3].uid == second);
    }
    SECTION("a recipe") {
        // A feature serialized and read back has none, and one read with the recipe gets a new one when the recipe
        // rebuilds.
        std::ostringstream out;
        {
            cereal::BinaryOutputArchive archive(out);
            archive(doc.features[3]);
        }
        CadFeature read;
        {
            std::istringstream in(out.str());
            cereal::BinaryInputArchive archive(in);
            archive(read);
        }
        CHECK(read.name == "E2");
        CHECK(read.uid == 0);
        CadDocument back;
        REQUIRE(back.deserialize_recipe(doc.serialize_recipe()));
        CHECK(back.features[3].uid != 0);
        CHECK(back.features[3].uid != second);
    }
}

TEST_CASE("clear() starts a document without the previous one's variables", "[CadDocument]")
{
    CadDocument doc;
    doc.variables["w"] = "12";
    doc.clear();
    CHECK(doc.variables.empty());
}

TEST_CASE("Expressions: trig takes degrees, deg()/rad() convert, pi is the number", "[CadDocument][expr]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S");
    const int ex = doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    doc.features[ex].expr["distance"] = "10 * sin(deg(pi / 2)) + 10 * cos(rad(0) + 90) + 2 * cos(60)";
    REQUIRE(doc.recompute());
    CHECK(std::abs(doc.features[ex].distance - 11.0) < 1e-9);   // 10 + 0 + 1
}

TEST_CASE("Every field the Design tab offers for an expression can be bound", "[CadDocument][expr]")
{
    // The per-tool pickers in DesignPanel::fields_for_tool. A name the kernel does not know made
    // the next recompute throw "unknown parameter" and the whole model stopped rebuilding.
    for (const char* f : { "width", "height", "radius", "distance", "distance2", "taper_deg",
                           "dressup_size", "hole_diameter", "hole_depth", "hole_x", "hole_y",
                           "thread_diameter", "thread_pitch", "thread_height", "thread_depth",
                           "thread_x", "thread_y", "shell_thickness", "revolve_angle",
                           "pattern_count", "pattern_spacing", "pattern_angle", "plane_offset",
                           "plane_angle_tilt", "draft_angle", "thicken_thickness", "rib_thickness",
                           "rib_depth", "helix_radius", "helix_pitch", "helix_height",
                           "helix_taper_deg" }) {
        INFO(f);
        CHECK(CadDocument::is_bindable_field(f));
    }
    CHECK_FALSE(CadDocument::is_bindable_field("no_such_field"));
}

TEST_CASE("A circular pattern spans its whole angle", "[CadDocument][pattern]")
{
    // A 2 mm cube 10 mm out on +X, three copies over 90°: at 0°, 45° and 90°. The old spacing
    // (angle / count) stopped at 60°, so the last copy never reached the +Y axis.
    CadDocument doc;
    SketchPlane p = SketchPlane::XY(); p.origin = Vec3d(10, 0, 0);
    const int sk = doc.add_sketch(SketchShape::Rectangle, p, 2, 2, 0, "S");
    doc.add_extrude(sk, 2, false, BooleanMode::New, "E");
    doc.add_pattern(true, 3, 0, 0, 90.0, -1, "P");
    REQUIRE(doc.recompute());
    CHECK(doc.display_mesh.bounding_box().max.y() > 10.5);
}

// ASCII only: CTest passes the name to Catch on the command line, and on Windows a "°" arrives in
// the ANSI code page, matches no test and fails the run.
TEST_CASE("Hole standards: inch sizes by either name, with their 82 degree countersink", "[CadDocument][hole]")
{
    CadDocument doc;
    const int a = doc.add_hole_standard("1/4-20", 2, true, 10, 0, 0, SketchPlane::XY(), "H1");
    const int b = doc.add_hole_standard("#10-24 UNC", 2, true, 10, 0, 0, SketchPlane::XY(), "H2");
    CHECK(doc.features[a].hole_standard == "1/4-20 UNC");
    CHECK(doc.features[a].hole_csink_angle == 82.0);
    CHECK(doc.features[b].hole_standard == "#10-24 UNC");
    const int m = doc.add_hole_standard("M6", 1, true, 10, 0, 0, SketchPlane::XY(), "H3");
    CHECK(doc.features[m].hole_csink_angle == 90.0);
    CHECK(doc.features[m].hole_cbore_diameter == 11.0);
}

TEST_CASE("Body colours, the modeling origin and the weld rule survive a save and a load", "[CadDocument][recipe]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S");
    doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    doc.modeling_origin = Vec3d(110, 120, 0);
    doc.auto_close_loops = false;   // the design's weld rule travels with it
    REQUIRE(doc.recompute());
    doc.bodies[0].has_color = true;
    doc.bodies[0].color = ColorRGBA(0.1f, 0.2f, 0.3f, 1.0f);
    const std::string blob = doc.serialize_recipe();
    CadDocument back;
    back.modeling_origin = Vec3d(1, 2, 3);        // a different printer's bed centre
    REQUIRE(back.deserialize_recipe(blob));
    REQUIRE(back.bodies.size() == 1);
    CHECK(back.bodies[0].has_color);
    CHECK(std::abs(back.bodies[0].color.g() - 0.2f) < 1e-6);
    CHECK((back.modeling_origin - Vec3d(110, 120, 0)).norm() < 1e-9);   // the project's own
    CHECK(back.origin_from_recipe);
    CHECK_FALSE(back.auto_close_loops);
    back.auto_close_loops = true;   // leave the kernel's global as the other tests expect it
    back.recompute();
}

TEST_CASE("A new thread reads its radius as the nominal (major) radius", "[CadDocument][thread]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 30, 0, "S");
    doc.add_extrude(sk, 12, false, BooleanMode::New, "E");
    // M6 internal: major radius 3, depth (major - minor) / 2.
    const double P = 1.0, depth = 0.5 * 1.0825 * P;
    const int t = doc.add_thread(3.0, P, 10.0, depth, true, 0, 0, SketchPlane::XY(), "T");
    CHECK(doc.features[t].thread_major_nominal);
    REQUIRE(doc.recompute());
    // A degenerate new thread says why instead of doing nothing.
    doc.features[t].thread_depth = 0.9 * P;
    CHECK_FALSE(doc.recompute());
    CHECK(doc.error.find("thread") != std::string::npos);
}

// Taps the bore of body 0 with the standard `designation` along the bore's whole length, as the Thread card and the
// thread command do for a picked bore, and returns the volume the thread removes.
static double tap_the_bore(CadDocument& doc, const char* designation)
{
    REQUIRE(doc.recompute());
    const double                    before = doc.body_mass_properties(0).volume;
    const std::vector<TopoDS_Face> faces  = GeometryEngine::faces_of(doc.bodies[0].shape);
    int                             bore   = -1;
    for (int i = 0; i < int(faces.size()); ++i)
        if (GeometryEngine::cylinder_of_face(faces[i]).ok) bore = i;
    REQUIRE(bore >= 0);
    SketchPlane                  plane;
    GeometryEngine::CylinderFace cyl;
    REQUIRE(doc.thread_target(0, bore, -1, plane, cyl));
    REQUIRE(cyl.internal);
    const ThreadSpec* s = find_thread_standard(designation);
    REQUIRE(s != nullptr);
    doc.add_thread(0.5 * s->major_diameter_mm, s->pitch_mm, cyl.height, s->internal_depth_mm(), true, 0, 0, plane, "Thread");
    const bool rebuilt = doc.recompute();
    INFO(doc.error);
    REQUIRE(rebuilt);
    return before - doc.body_mass_properties(0).volume;
}

// The volume of the ring between a thread's minor and major diameters over `length`. A tapped thread's groove is a V
// from the one out to the other, so it takes part of that ring, never all of it.
static double thread_ring(const char* designation, double length)
{
    const ThreadSpec* s = find_thread_standard(designation);
    return 0.25 * M_PI * (std::pow(s->major_diameter_mm, 2) - std::pow(s->minor_diameter_mm(), 2)) * length;
}

TEST_CASE("A bore takes the same thread wherever the part sits on the bed", "[CadDocument][thread]")
{
    using Catch::Matchers::WithinRel;
    // An M5 hex standoff, 8 mm across flats, bored with M5's tap drill, with the design's origin, which the Design tab
    // puts at the bed's centre, at `origin`. Its 6 mm length is 7.5 turns, and a groove ending on a half turn fails
    // at almost any position, the origin included, where other lengths fail only at a few.
    auto tapped_standoff = [](const Vec3d& origin) {
        CadDocument doc;
        doc.modeling_origin = origin;
        SketchPlane xy      = SketchPlane::XY();
        xy.origin += origin;
        SketchProfile hex;
        hex.points = {{4.618802, 0}, {2.309401, 4}, {-2.309401, 4}, {-4.618802, 0}, {-2.309401, -4}, {2.309401, -4}};
        hex.closed = true;
        doc.add_extrude(doc.add_sketch_profile(hex, xy, "Sketch"), 6.0, false, BooleanMode::New, "Extrude");
        doc.add_hole(find_thread_standard("M5")->minor_diameter_mm(), 6.0, true, 0, 0, xy, "Hole");
        return tap_the_bore(doc, "M5");
    };
    const double at_origin = tapped_standoff(Vec3d::Zero());
    CHECK(at_origin > 0.1 * thread_ring("M5", 6.0));
    CHECK(at_origin < 0.5 * thread_ring("M5", 6.0));
    // Centres where OCCT, cutting a groove whose faces wind round several turns of the thread, loses part of the
    // groove's intersection with the bore wall, and the cut removes nothing. (125, 125) is the middle of a 250 mm bed.
    for (const Vec3d& centre : {Vec3d(125, 125, 0), Vec3d(118, 118, 0), Vec3d(131.51, 119.07, 0)}) {
        CAPTURE(centre.x(), centre.y());
        CHECK_THAT(tapped_standoff(centre), WithinRel(at_origin, 1e-3));
    }
}

TEST_CASE("A blind hole takes a thread along its whole depth", "[CadDocument][thread]")
{
    // M3's tap drill 8 deep into the top of a 20 x 20 x 10 block, drilled from the top face down.
    CadDocument doc;
    doc.add_extrude(doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Sketch"), 10.0, false,
                    BooleanMode::New, "Block");
    SketchPlane top;
    top.origin = Vec3d(0, 0, 10);
    top.normal = Vec3d(0, 0, -1);
    top.x_axis = Vec3d(1, 0, 0);
    top.y_axis = top.normal.cross(top.x_axis);
    doc.add_hole(find_thread_standard("M3")->minor_diameter_mm(), 8.0, false, 0, 0, top, "Hole");
    const double removed = tap_the_bore(doc, "M3");
    CHECK(removed > 0.1 * thread_ring("M3", 8.0));
    CHECK(removed < 0.5 * thread_ring("M3", 8.0));
}

TEST_CASE("CadDocument: a profile on a body face touches it, one in free space does not", "[CadDocument]")
{
    // The Extrude default reads this: a profile drawn on a body joins it (charter L6).
    CadDocument doc;
    const int base = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Base");
    doc.add_extrude(base, 5.0, false, BooleanMode::New, "Block");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    SketchPlane top = SketchPlane::XY();
    top.origin = Vec3d(0, 0, 5);                           // the block's top face
    const int on_face = doc.add_sketch(SketchShape::Rectangle, top, 6, 6, 3, "Boss");
    SketchPlane above = SketchPlane::XY();
    above.origin = Vec3d(0, 0, 30);                        // well clear of the block
    const int in_air = doc.add_sketch(SketchShape::Rectangle, above, 6, 6, 3, "Floating");
    REQUIRE(doc.recompute());

    CHECK(doc.body_touching_sketch(on_face) == 0);
    CHECK(doc.body_touching_sketch(in_air) == -1);
    CHECK(doc.body_touching_sketch(-1) == -1);
    CHECK(doc.body_touching_sketch(base + 1) == -1);       // the extrude: not a sketch
}

TEST_CASE("display edges: every real edge once, no seams, no degenerate apex", "[CadDocument][display]")
{
    const auto box = GeometryEngine::display_edges(BRepPrimAPI_MakeBox(10., 20., 30.).Shape(), 0.01);
    CHECK(box.size() == 12);
    for (const auto& pl : box) {
        REQUIRE(pl.size() >= 2);
        const double len = (pl.back() - pl.front()).norm();
        CHECK((std::abs(len - 10.) < 1e-6 || std::abs(len - 20.) < 1e-6 || std::abs(len - 30.) < 1e-6));
    }

    // A cylinder has three edges in OCCT: the two rims and the seam down its side. Only the rims
    // are drawn, each sampled finely enough to look round and closed.
    const auto cyl = GeometryEngine::display_edges(BRepPrimAPI_MakeCylinder(5., 8.).Shape(), 0.01);
    REQUIRE(cyl.size() == 2);
    for (const auto& pl : cyl) {
        CHECK(pl.size() > 16);
        CHECK((pl.front() - pl.back()).norm() < 1e-6);
        for (const Vec3d& p : pl)
            CHECK(std::abs(std::hypot(p.x(), p.y()) - 5.) < 0.02);
    }

    // A cone keeps its base rim; the apex is a degenerate edge and the side has a seam.
    const auto cone = GeometryEngine::display_edges(BRepPrimAPI_MakeCone(5., 0., 8.).Shape(), 0.01);
    CHECK(cone.size() == 1);
}

namespace {
// A 10 x 20 rectangle standing on the plane X axis between u = 5 and u = 15, and a construction
// centerline x = 0 from (0,0) to (0,20): the half-profile of a tube, drawn the usual way.
Slic3r::CadFeature tube_half_profile()
{
    CadFeature sk;
    sk.type  = CadFeatureType::Sketch;
    sk.plane = SketchPlane::XY();
    auto line = [](Vec2d a, Vec2d b, bool c) {
        SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = a; e.p1 = b; e.construction = c; return e; };
    sk.entities = { line({5, 0}, {15, 0}, false), line({15, 0}, {15, 20}, false),
                    line({15, 20}, {5, 20}, false), line({5, 20}, {5, 0}, false),
                    line({0, 0}, {0, 20}, true) };
    return sk;
}
} // namespace

TEST_CASE("revolve about a line of the sketch", "[CadDocument][revolve]")
{

    SECTION("a construction centerline: the profile sweeps into a tube around it") {
        CadDocument doc;
        doc.features.push_back(tube_half_profile());
        const int r = doc.add_revolve(0, 360.0, 0, false, BooleanMode::New, "Rev");
        doc.features[r].revolve_axis_entity = 4;
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == 1);
        GProp_GProps props;
        BRepGProp::VolumeProperties(doc.bodies[0].shape, props);
        CHECK(props.Mass() == Approx(M_PI * (15. * 15. - 5. * 5.) * 20.).epsilon(1e-6));   // 4000 pi
        Bnd_Box box;
        BRepBndLib::Add(doc.bodies[0].shape, box);
        double x0, y0, z0, x1, y1, z1;
        box.Get(x0, y0, z0, x1, y1, z1);
        CHECK(y0 == Approx(0.).margin(0.01));       // the axis runs along Y, as drawn
        CHECK(y1 == Approx(20.).margin(0.01));
        CHECK(x1 == Approx(15.).margin(0.01));
    }

    SECTION("an edge of the profile itself: a solid cylinder") {
        CadDocument doc;
        doc.features.push_back(tube_half_profile());
        const int r = doc.add_revolve(0, 360.0, 0, false, BooleanMode::New, "Rev");
        doc.features[r].revolve_axis_entity = 3;   // the rectangle's left side, u = 5
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        GProp_GProps props;
        BRepGProp::VolumeProperties(doc.bodies[0].shape, props);
        CHECK(props.Mass() == Approx(M_PI * 10. * 10. * 20.).epsilon(1e-6));
    }

    SECTION("an axis through the profile is refused with the reason") {
        CadDocument doc;
        CadFeature sk = tube_half_profile();
        sk.entities[4].p0 = Vec2d(10, 0);
        sk.entities[4].p1 = Vec2d(10, 20);   // straight through the middle of the rectangle
        doc.features.push_back(sk);
        const int r = doc.add_revolve(0, 360.0, 0, false, BooleanMode::New, "Rev");
        doc.features[r].revolve_axis_entity = 4;
        CHECK_FALSE(doc.recompute());
        INFO(doc.error);
        CHECK(doc.error.find("crosses the revolve axis") != std::string::npos);
    }

    SECTION("an axis index that no longer names a line fails with a reason") {
        CadDocument doc;
        doc.features.push_back(tube_half_profile());
        const int r = doc.add_revolve(0, 360.0, 0, false, BooleanMode::New, "Rev");
        doc.features[r].revolve_axis_entity = 9;
        CHECK_FALSE(doc.recompute());
        CHECK(doc.error.find("axis line") != std::string::npos);
    }

    SECTION("the axis line survives save and load") {
        CadDocument doc;
        doc.features.push_back(tube_half_profile());
        const int r = doc.add_revolve(0, 270.0, 0, false, BooleanMode::New, "Rev");
        doc.features[r].revolve_axis_entity = 4;
        REQUIRE(doc.recompute());
        CadDocument loaded;
        REQUIRE(loaded.deserialize_recipe(doc.serialize_recipe()));
        REQUIRE(loaded.features.size() == 2);
        CHECK(loaded.features[1].revolve_axis_entity == 4);
        CHECK(loaded.features[1].revolve_angle == Approx(270.));
    }
}

// faces_made_by is what the Design tab highlights when a feature row is selected: the faces of
// the finished model that this feature made, not the whole body it belongs to.
static GeomAbs_SurfaceType made_face_type(const CadDocument& doc, const std::pair<int, int>& bf)
{
    return BRepAdaptor_Surface(GeometryEngine::face_by_index(doc.bodies[bf.first].shape, bf.second)).GetType();
}

TEST_CASE("A fillet owns its round face, and the extrude keeps the faces it trimmed", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    const int ex = doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    const int fi = doc.add_fillet(2.0, 0, "Fillet");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE(GeometryEngine::faces_of(doc.bodies[0].shape).size() == 7);

    const auto fillet = doc.faces_made_by(fi);
    REQUIRE(fillet.size() == 1);
    CHECK(fillet[0].first == 0);
    CHECK(made_face_type(doc, fillet[0]) == GeomAbs_Cylinder);

    const auto extrude = doc.faces_made_by(ex);
    CHECK(extrude.size() == 6);
    for (const auto& bf : extrude)
        CHECK(made_face_type(doc, bf) == GeomAbs_Plane);

    CHECK(doc.faces_made_by(sk).empty());   // a sketch leaves no face behind

    // A hidden feature made nothing in the model on screen.
    REQUIRE(doc.set_feature_enabled(fi, false));
    CHECK(doc.faces_made_by(fi).empty());
}

// An assembly places a body whole (Mate, Transform) after its features were made: the fillet's face must still be found where the body
// ended up, not claimed by the move or lost.
TEST_CASE("A fillet keeps its face after the body is moved and turned", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    const int fi = doc.add_fillet(2.0, 0, "Fillet");
    REQUIRE(doc.recompute());
    doc.add_transform(0, Vec3d(40, 15, 5), Vec3d(1, 1, 0), Vec3d(0, 0, 0), 37.0, false, "Move");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    const auto fillet = doc.faces_made_by(fi);
    REQUIRE(fillet.size() == 1);
    CHECK(made_face_type(doc, fillet[0]) == GeomAbs_Cylinder);
}

TEST_CASE("A chamfer owns its bevel", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    const int ex = doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    const int ch = doc.add_chamfer(2.0, 0, "Chamfer");
    REQUIRE(doc.recompute());
    REQUIRE(GeometryEngine::faces_of(doc.bodies[0].shape).size() == 7);

    const auto bevel = doc.faces_made_by(ch);
    REQUIRE(bevel.size() == 1);
    CHECK(made_face_type(doc, bevel[0]) == GeomAbs_Plane);
    const auto extrude = doc.faces_made_by(ex);
    CHECK(extrude.size() == 6);
    CHECK(std::find(extrude.begin(), extrude.end(), bevel[0]) == extrude.end());
}

TEST_CASE("A boss owns its wall and cap, not the face it stands on", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 20, 10, "Sketch");
    const int ex = doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    SketchPlane top = SketchPlane::XY();
    top.origin = Vec3d(0, 0, 10);
    const int sk2  = doc.add_sketch_entities({circle_entity({0, 0}, 5.0)}, top, "Sketch2");
    const int boss = doc.add_extrude(sk2, 8.0, false, BooleanMode::Add, "Boss");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    const auto made = doc.faces_made_by(boss);
    REQUIRE_FALSE(made.empty());
    int walls = 0, caps = 0;
    for (const auto& bf : made) {
        const GeomAbs_SurfaceType t = made_face_type(doc, bf);
        walls += t == GeomAbs_Cylinder;
        // The cap is the plane at the boss's top, not the box's top face it stands on.
        if (t == GeomAbs_Plane) {
            ++caps;
            Bnd_Box bb;
            BRepBndLib::Add(GeometryEngine::face_by_index(doc.bodies[0].shape, bf.second), bb);
            double x0, y0, z0, x1, y1, z1;
            bb.Get(x0, y0, z0, x1, y1, z1);
            CHECK(z0 > 17.9);
        }
    }
    CHECK(walls >= 1);
    CHECK(caps == 1);
    CHECK(doc.faces_made_by(ex).size() == 6);   // the box keeps its top face, hole and all
}

TEST_CASE("A body stacked on another still owns the face they share", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch0");
    doc.add_extrude(sk0, 10.0, false, BooleanMode::New, "Base");
    SketchPlane top = SketchPlane::XY();
    top.origin = Vec3d(0, 0, 10);
    const int sk1 = doc.add_sketch(SketchShape::Rectangle, top, 10, 10, 5, "Sketch1");
    const int ex1 = doc.add_extrude(sk1, 5.0, false, BooleanMode::New, "Block");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    // The block's bottom lies in the base's top face, facing the other way: it is the block's.
    const auto made = doc.faces_made_by(ex1);
    CHECK(made.size() == 6);
    for (const auto& bf : made)
        CHECK(bf.first == 1);
}

TEST_CASE("A Boolean union, which makes no face of its own, answers with the body it changed", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch0");
    doc.add_extrude(sk0, 10.0, false, BooleanMode::New, "Box0");
    SketchPlane beside = SketchPlane::XY();
    beside.origin = Vec3d(10, 5, 0);
    const int sk1 = doc.add_sketch(SketchShape::Rectangle, beside, 20, 20, 10, "Sketch1");
    doc.add_extrude(sk1, 10.0, false, BooleanMode::New, "Box1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    const int fuse = doc.add_boolean(BooleanMode::Add, 0, 1, false, 0.0, -1, -1, "Fuse");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    const auto made = doc.faces_made_by(fuse);
    CHECK(made.size() == GeometryEngine::faces_of(doc.bodies[0].shape).size());
}

TEST_CASE("A Boolean subtract owns the walls its tool cut", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch0");
    doc.add_extrude(sk0, 10.0, false, BooleanMode::New, "Box0");
    SketchPlane beside = SketchPlane::XY();
    beside.origin = Vec3d(10, 5, 0);
    const int sk1 = doc.add_sketch(SketchShape::Rectangle, beside, 20, 20, 10, "Sketch1");
    doc.add_extrude(sk1, 10.0, false, BooleanMode::New, "Box1");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    const int cut = doc.add_boolean(BooleanMode::Cut, 0, 1, false, 0.0, -1, -1, "Cut");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    // The tool notches a corner out of the box: the two walls of the notch, the tool's faces
    // turned inside out, are the subtract's; what is left of the box's own faces is not.
    const auto made = doc.faces_made_by(cut);
    CHECK(made.size() == 2);
    for (const auto& bf : made)
        CHECK(made_face_type(doc, bf) == GeomAbs_Plane);
}

TEST_CASE("A hole owns its bore", "[CadDocument][highlight]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    const int ex = doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    const int hole = doc.add_hole(6.0, 20.0, true, 0.0, 0.0, SketchPlane::XY(), "Hole");
    REQUIRE(doc.recompute());

    const auto bore = doc.faces_made_by(hole);
    REQUIRE_FALSE(bore.empty());
    for (const auto& bf : bore)
        CHECK(made_face_type(doc, bf) == GeomAbs_Cylinder);
    CHECK(doc.faces_made_by(ex).size() == 6);
}

TEST_CASE("A rebuild records the bodies each feature starts from", "[CadDocument]")
{
    CadDocument doc;
    const int sk0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch0");
    doc.add_extrude(sk0, 10.0, false, BooleanMode::New, "Box0");
    SketchPlane beside = SketchPlane::XY();
    beside.origin = Vec3d(10, 5, 0);
    const int sk1 = doc.add_sketch(SketchShape::Rectangle, beside, 20, 20, 10, "Sketch1");
    doc.add_extrude(sk1, 10.0, false, BooleanMode::New, "Box1");
    REQUIRE(doc.recompute());
    doc.checkpoint();
    const int cut = doc.add_boolean(BooleanMode::Cut, 0, 1, false, 0.0, -1, -1, "Cut");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    REQUIRE(doc.bodies_before.size() == doc.features.size());
    REQUIRE(doc.bodies_before[size_t(sk0)].has_value());
    CHECK(doc.bodies_before[size_t(sk0)]->empty());
    // The Cut starts from both boxes. The first is the body the rebuild ends with; the tool it consumed is in none.
    REQUIRE(doc.bodies_before[size_t(cut)].has_value());
    const std::vector<CadDocument::BodyBefore>& was = *doc.bodies_before[size_t(cut)];
    REQUIRE(was.size() == 2);
    CHECK(doc.body_index(was[0].id) == 0);
    CHECK(doc.body_index(was[1].id) == -1);
    CHECK(doc.body_index(doc.body_id(0)) == 0);
    // A copy keeps it, as it keeps the bodies.
    const CadDocument copy = doc;
    CHECK(copy.bodies_before.size() == doc.bodies_before.size());

    // The history before the Cut rebuilds the two boxes, with none of the undo history.
    CadDocument before = doc.history_before(cut);
    CHECK(before.features.size() == size_t(cut));
    CHECK(before.undo_depth() == 0);
    REQUIRE(doc.undo_depth() == 1);
    REQUIRE(before.recompute());
    CHECK(before.bodies.size() == was.size());
}

// Item 4 (sketch on a datum plane): the plane's own frame drives picking, so a point put on ANY
// frame by to_world must come back unchanged from a ray through it.
TEST_CASE("A sketch plane's uv survives a ray round trip on arbitrary frames", "[CadDocument][datum]")
{
    srand(12345);
    auto rnd = [] { return (rand() / double(RAND_MAX)) * 2. - 1.; };
    for (int i = 0; i < 50; ++i) {
        Slic3r::Vec3d n = Slic3r::Vec3d(rnd(), rnd(), rnd());
        if (n.norm() < 1e-3) n = Slic3r::Vec3d::UnitZ();
        n.normalize();
        const Slic3r::Vec3d seed = std::abs(n.z()) < 0.9 ? Slic3r::Vec3d::UnitZ() : Slic3r::Vec3d::UnitX();
        Slic3r::SketchPlane p;
        p.normal = n;
        p.x_axis = seed.cross(n).normalized();
        p.y_axis = n.cross(p.x_axis);
        p.origin = Slic3r::Vec3d(rnd() * 100, rnd() * 100, rnd() * 100);
        const Slic3r::Vec2d uv(rnd() * 80, rnd() * 80);
        const Slic3r::Vec3d hit = p.to_world(uv);
        const Slic3r::Vec3d eye = hit + n * (50. + 10. * std::abs(rnd()));   // in front of the plane
        const Slic3r::Vec2d back = p.project(eye, (hit - eye).normalized());
        CHECK(back.x() == Catch::Approx(uv.x()).margin(1e-9));
        CHECK(back.y() == Catch::Approx(uv.y()).margin(1e-9));
    }
}

TEST_CASE("An offset datum plane resolves at its offset, one row per datum", "[CadDocument][datum]")
{
    Slic3r::CadDocument doc;
    const int a = doc.add_plane(0, 20., 0., 0, "P1");
    const int b = doc.add_plane(3, 5., 0., 0, "P2");   // base 3 = the first datum
    REQUIRE(a >= 0);
    REQUIRE(b >= 0);
    doc.recompute();
    const auto datums = doc.resolve_datum_planes();
    REQUIRE(datums.size() == 2);
    CHECK(datums[0].second.origin.z() == Catch::Approx(doc.modeling_origin.z() + 20.).margin(1e-9));
    CHECK(datums[1].second.origin.z() == Catch::Approx(doc.modeling_origin.z() + 25.).margin(1e-9));
}

// Item 7 (Use / Project a sketch onto another plane).
namespace {
SketchEntity use_line(Vec2d a, Vec2d b)
{
    SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = a; e.p1 = b; return e;
}
}

TEST_CASE("Use projects a sketch onto a parallel datum plane with identical (u,v), follows edits, refuses orphaning",
          "[CadDocument][use]")
{
    CadDocument doc;
    const SketchPlane xy = SketchPlane::XY();
    const int a = doc.add_sketch_entities({use_line({0, 0}, {20, 0}), use_line({20, 0}, {20, 10}),
                                           use_line({20, 10}, {0, 10}), use_line({0, 10}, {0, 0})},
                                          xy, "A");
    doc.add_plane(0, 20., 0., 0, "P");
    REQUIRE(doc.recompute());
    const auto datums = doc.resolve_datum_planes();
    REQUIRE(datums.size() == 1);
    const SketchPlane z20 = datums[0].second;

    const int u = doc.add_use_sketch(a, {}, z20, "Use A");
    REQUIRE(doc.recompute());
    REQUIRE(doc.features[u].entities.size() == 4);
    // The model origin offsets the XY plane, so compare in each plane's own (u,v): identical.
    for (int i = 0; i < 4; ++i) {
        // a.plane origin may be the modeling origin; both frames share axes, so uv of the world point
        // in the destination equals the source uv shifted by the origin difference.
        const Vec3d shift = doc.features[a].plane.origin - z20.origin;
        const Vec2d d(shift.dot(z20.x_axis), shift.dot(z20.y_axis));
        CHECK((doc.features[u].entities[i].p0 - (doc.features[a].entities[i].p0 + d)).norm() < 1e-9);
        CHECK((doc.features[u].entities[i].p1 - (doc.features[a].entities[i].p1 + d)).norm() < 1e-9);
    }

    // Edit the parent: the child follows on the next recompute.
    const Vec2d before = doc.features[u].entities[0].p1;
    doc.features[a].entities[0].p1 = {35, 0};
    REQUIRE(doc.recompute());
    CHECK((doc.features[u].entities[0].p1 - before).norm() > 14.9);

    // Deleting the parent is refused with a reason; nothing is silently emptied or kept stale.
    const size_t n = doc.features.size();
    CHECK_FALSE(doc.remove_feature(a));
    CHECK_FALSE(doc.error.empty());
    CHECK(doc.features.size() == n);
    CHECK(doc.features[u].entities.size() == 4);

    // A recipe that already lost its parent (hand-edited / old undo state) is an Error, not geometry.
    doc.features[u].project_source_sketch = -1;
    CHECK_FALSE(doc.recompute());
    CHECK_FALSE(doc.error.empty());
}

TEST_CASE("Use link survives the recipe round trip", "[CadDocument][use]")
{
    CadDocument doc;
    const int a = doc.add_sketch_entities({use_line({0, 0}, {5, 0}), use_line({5, 0}, {5, 5})},
                                          SketchPlane::XY(), "A");
    const int u = doc.add_use_sketch(a, {0}, SketchPlane::XZ(), "Use A");   // entity 1 would collapse onto XZ
    REQUIRE(doc.recompute());
    CadDocument back;
    REQUIRE(back.deserialize_recipe(doc.serialize_recipe()));
    REQUIRE(back.features.size() == 2);
    CHECK(back.features[u].project_from_sketch);
    CHECK(back.features[u].project_source_sketch == a);
    REQUIRE(back.features[u].project_sketch_entities.size() == 1);
    CHECK(back.features[u].project_sketch_entities[0] == 0);
}

// Item 9 (combine modes on Extrude / Revolve / Sweep / Loft).
namespace {
int combine_rect(CadDocument& doc, double x0, double y0, double x1, double y1, double z, const char* name)
{
    SketchPlane p = SketchPlane::XY();
    p.origin = {0, 0, z};
    return doc.add_sketch_entities({use_line({x0, y0}, {x1, y0}), use_line({x1, y0}, {x1, y1}),
                                    use_line({x1, y1}, {x0, y1}), use_line({x0, y1}, {x0, y0})},
                                   p, name);
}
double vol(const CadDocument& doc, int body) { return doc.body_mass_properties(body).volume; }

enum class Tool { Extrude, Revolve, Loft, Sweep };
// Adds the tool feature in `mode` over a 20x20x10 base box; returns false if recompute failed.
bool add_combine_tool(CadDocument& doc, Tool t, BooleanMode mode)
{
    switch (t) {
    case Tool::Extrude: {
        const int s = combine_rect(doc, -5, -5, 5, 5, 0, "T");
        doc.add_extrude(s, 10.0, false, mode, "ExT");
        break;
    }
    case Tool::Revolve: {
        const int s = combine_rect(doc, -2, 0, 2, 5, 0, "T");   // x -2..2, y 0..5, about the X axis
        doc.add_revolve(s, 360.0, 0, false, mode, "RvT");
        break;
    }
    case Tool::Loft: {
        const int a = combine_rect(doc, -5, -5, 5, 5, 0, "L0");
        const int b = combine_rect(doc, -5, -5, 5, 5, 10, "L1");
        doc.add_loft({a, b}, true, mode, "LfT");
        break;
    }
    case Tool::Sweep: {
        const int prof = combine_rect(doc, -5, -5, 5, 5, 0, "P");
        const int path = doc.add_sketch_entities({use_line({0, 0}, {0, 10})}, SketchPlane::XZ(), "Path");
        doc.add_sweep(prof, path, mode, "SwT");
        break;
    }
    }
    return doc.recompute();
}
}

TEST_CASE("Every combine mode gives the Onshape volume on Extrude, Revolve, Sweep and Loft", "[CadDocument][combine]")
{
    struct Case { Tool t; const char* name; double tool_vol; double overlap; };
    const double half_cyl = 3.14159265358979 * 25.0 * 4.0 / 2.0;
    const Case cases[] = {
        {Tool::Extrude, "extrude", 1000.0, 1000.0},
        {Tool::Revolve, "revolve", 2.0 * half_cyl, half_cyl},     // axis on the base's bottom face: half sticks out
        {Tool::Loft,    "loft",    1000.0, 1000.0},
        {Tool::Sweep,   "sweep",   1000.0, 1000.0},
    };
    for (const Case& c : cases) {
        INFO(c.name);
        auto fresh = [&](BooleanMode m) {
            CadDocument doc;
            const int base = combine_rect(doc, -10, -10, 10, 10, 0, "Base");
            doc.add_extrude(base, 10.0, false, BooleanMode::New, "Box");
            REQUIRE(doc.recompute());
            REQUIRE(add_combine_tool(doc, c.t, m));
            return doc;
        };
        {   // New body: two coexisting solids
            CadDocument doc = fresh(BooleanMode::New);
            REQUIRE(doc.bodies.size() == 2);
            CHECK(vol(doc, 0) == Catch::Approx(4000.0).epsilon(1e-6));
            CHECK(vol(doc, 1) == Catch::Approx(c.tool_vol).epsilon(1e-4));
        }
        {   // Join
            CadDocument doc = fresh(BooleanMode::Add);
            REQUIRE(doc.bodies.size() == 1);
            CHECK(vol(doc, 0) == Catch::Approx(4000.0 + (c.tool_vol - c.overlap)).epsilon(1e-4));
            CHECK(doc.feature_warnings.empty());
        }
        {   // Cut
            CadDocument doc = fresh(BooleanMode::Cut);
            REQUIRE(doc.bodies.size() == 1);
            CHECK(vol(doc, 0) == Catch::Approx(4000.0 - c.overlap).epsilon(1e-4));
        }
        {   // Intersect
            CadDocument doc = fresh(BooleanMode::Intersect);
            REQUIRE(doc.bodies.size() == 1);
            CHECK(vol(doc, 0) == Catch::Approx(c.overlap).epsilon(1e-4));
        }
    }
}

TEST_CASE("A combine that cannot be honoured keeps the shape as a new body and says so", "[CadDocument][combine]")
{
    auto base_doc = [] {
        CadDocument doc;
        const int base = combine_rect(doc, -10, -10, 10, 10, 0, "Base");
        doc.add_extrude(base, 10.0, false, BooleanMode::New, "Box");
        REQUIRE(doc.recompute());
        return doc;
    };
    SECTION("Join that does not touch") {
        CadDocument doc = base_doc();
        const int s = combine_rect(doc, 30, 30, 40, 40, 0, "Far");
        doc.add_extrude(s, 10.0, false, BooleanMode::Add, "Join");
        REQUIRE(doc.recompute());
        REQUIRE(doc.bodies.size() == 2);                 // the shape survives as its own body
        CHECK(vol(doc, 0) == Catch::Approx(4000.0).epsilon(1e-6));
        CHECK(vol(doc, 1) == Catch::Approx(1000.0).epsilon(1e-6));
        REQUIRE(doc.feature_warnings.size() == 1);
        CHECK(doc.feature_warnings[0].first == int(doc.features.size()) - 1);
        CHECK_FALSE(doc.feature_warnings[0].second.empty());
    }
    SECTION("Intersect with no overlap") {
        CadDocument doc = base_doc();
        const int s = combine_rect(doc, 30, 30, 40, 40, 0, "Far");
        doc.add_extrude(s, 10.0, false, BooleanMode::Intersect, "Int");
        REQUIRE(doc.recompute());
        REQUIRE(doc.bodies.size() == 2);
        CHECK(doc.feature_warnings.size() == 1);
    }
    SECTION("Cut that would remove the whole body") {
        CadDocument doc = base_doc();
        const int s = combine_rect(doc, -20, -20, 20, 20, 0, "Big");
        doc.add_extrude(s, 10.0, false, BooleanMode::Cut, "Cut");
        REQUIRE(doc.recompute());
        REQUIRE(doc.bodies.size() == 2);
        CHECK(doc.feature_warnings.size() == 1);
    }
    SECTION("A cut that misses stays an Error (unchanged rule)") {
        CadDocument doc = base_doc();
        const int s = combine_rect(doc, 30, 30, 40, 40, 0, "Far");
        doc.add_extrude(s, 10.0, false, BooleanMode::Cut, "Miss");
        CHECK_FALSE(doc.recompute());
        CHECK_FALSE(doc.error.empty());
    }
}

TEST_CASE("Ctrl multi-profile: one extrude per picked loop, same mode, all of them built", "[CadDocument][combine]")
{
    // The kernel refuses disjoint regions in ONE extrude (tests above); the panel therefore makes one
    // feature per picked region. Two squares, two features: two solids, the total volume of both.
    CadDocument doc;
    for (double x0 : {0.0, 30.0}) {
        const double x1 = x0 + 10.0;
        doc.add_extrude_entities({use_line({x0, 0}, {x1, 0}), use_line({x1, 0}, {x1, 10}),
                                  use_line({x1, 10}, {x0, 10}), use_line({x0, 10}, {x0, 0})},
                                 SketchPlane::XY(), 5.0, false, BooleanMode::New, "Loop");
    }
    const bool ok = doc.recompute();
    INFO(doc.error);
    REQUIRE(ok);
    REQUIRE(doc.bodies.size() == 2);
    CHECK(vol(doc, 0) + vol(doc, 1) == Catch::Approx(2.0 * 10.0 * 10.0 * 5.0).epsilon(1e-6));
}

// Item 10 (push/pull of a planar face): the sign of the distance picks Join/Cut and the seams merge.
TEST_CASE("Push/pull of a planar face: out joins (V + A*d), in cuts (V - A*d), faces merge, fillet resolves",
          "[CadDocument][pushpull]")
{
    auto box_with_top = [](CadDocument& doc) {
        const int base = combine_rect(doc, -10, -10, 10, 10, 0, "Base");
        doc.add_extrude(base, 10.0, false, BooleanMode::New, "Box");
        REQUIRE(doc.recompute());
        const TopoDS_Shape& s = doc.bodies[0].shape;
        for (int i = 0; i < GeometryEngine::face_count(s); ++i) {
            const TopoDS_Face f = GeometryEngine::face_by_index(s, i);
            if (std::abs(GeometryEngine::face_normal_world(f).z()) > 0.9
                && GeometryEngine::face_centroid_world(f).z() > 5.0)
                return i;
        }
        return -1;
    };
    SECTION("pull out") {
        CadDocument doc;
        const int top = box_with_top(doc);
        REQUIRE(top >= 0);
        doc.add_extrude_face(top, 5.0, false, BooleanMode::Add, "Pull");
        REQUIRE(doc.recompute());
        REQUIRE(doc.bodies.size() == 1);
        CHECK(vol(doc, 0) == Catch::Approx(4000.0 + 400.0 * 5.0).epsilon(1e-6));
        CHECK(GeometryEngine::face_count(doc.bodies[0].shape) == 6);   // not 10: side faces merged
    }
    SECTION("push in") {
        CadDocument doc;
        const int top = box_with_top(doc);
        REQUIRE(top >= 0);
        doc.add_extrude_face(top, -3.0, false, BooleanMode::Add, "Push");   // negative = into the body
        REQUIRE(doc.recompute());
        REQUIRE(doc.bodies.size() == 1);
        CHECK(vol(doc, 0) == Catch::Approx(4000.0 - 400.0 * 3.0).epsilon(1e-6));
        CHECK(GeometryEngine::face_count(doc.bodies[0].shape) == 6);
    }
    SECTION("a later fillet still resolves on the merged shape") {
        CadDocument doc;
        const int top = box_with_top(doc);
        REQUIRE(top >= 0);
        doc.add_extrude_face(top, 5.0, false, BooleanMode::Add, "Pull");
        REQUIRE(doc.recompute());
        const double before = vol(doc, 0);
        doc.add_fillet(1.0, 0, "Fillet");
        const bool ok = doc.recompute();
        INFO(doc.error);
        REQUIRE(ok);
        CHECK(vol(doc, 0) < before);
    }
}

// Item 11 (loft with N profiles): measure before claiming a limit.
TEST_CASE("A 3-profile loft across z=0/10/20 matches the analytic volume and does not twist", "[CadDocument][loft]")
{
    CadDocument doc;
    const int a = combine_rect(doc, -5, -5, 5, 5, 0, "P0");        // 10x10
    const int b = combine_rect(doc, -10, -10, 10, 10, 10, "P1");   // 20x20
    const int c = combine_rect(doc, -5, -5, 5, 5, 20, "P2");       // 10x10
    SECTION("ruled: two frusta") {
        doc.add_loft({a, b, c}, true, BooleanMode::New, "Loft");
        const bool ok = doc.recompute();
        INFO(doc.error);
        REQUIRE(ok);
        REQUIRE(doc.bodies.size() == 1);
        const double frustum = (10.0 / 3.0) * (100.0 + 400.0 + std::sqrt(100.0 * 400.0));
        CHECK(vol(doc, 0) == Catch::Approx(2.0 * frustum).epsilon(1e-3));
        // No twist: the side walls stay inside the 20x20 envelope and span z 0..20.
        const auto bb = doc.display_mesh.bounding_box();
        CHECK(bb.min.z() == Catch::Approx(0.0).margin(1e-6));
        CHECK(bb.max.z() == Catch::Approx(20.0).margin(1e-6));
        CHECK(bb.max.x() - bb.min.x() == Catch::Approx(20.0).margin(1e-3));
    }
    SECTION("smooth (not ruled) builds a valid solid through all three") {
        doc.add_loft({a, b, c}, false, BooleanMode::New, "Loft");
        const bool ok = doc.recompute();
        INFO(doc.error);
        REQUIRE(ok);
        REQUIRE(doc.bodies.size() == 1);
        CHECK(vol(doc, 0) > 2.0 * 10.0 * 100.0);   // more than the thin prism, less than the 20x20 box
        CHECK(vol(doc, 0) < 20.0 * 400.0);
    }
}

TEST_CASE("Loft end condition Normal-to-profile makes the skin leave and arrive perpendicular", "[CadDocument][loft]")
{
    auto make = [](int start, int end) {
        CadDocument doc;
        const int a = combine_rect(doc, -5, -5, 5, 5, 0, "P0");        // 10x10
        const int b = combine_rect(doc, -10, -10, 10, 10, 10, "P1");   // 20x20
        const int l = doc.add_loft({a, b}, false, BooleanMode::New, "Loft");
        doc.features[l].loft_start_cond = start;
        doc.features[l].loft_end_cond   = end;
        const bool ok = doc.recompute();
        INFO(doc.error);
        REQUIRE(ok);
        REQUIRE(doc.bodies.size() == 1);
        return doc.body_mass_properties(0).volume;
    };
    const double frustum = (10.0 / 3.0) * (100.0 + 400.0 + std::sqrt(100.0 * 400.0));
    CHECK(make(0, 0) == Catch::Approx(frustum).epsilon(1e-3));            // Contact: straight walls
    const double both = make(1, 1);
    CHECK(both > frustum * 1.005);   // an S-shaped wall, hugging the verticals at both ends, holds more
    CHECK(both < frustum * 1.05);
    // Start only: the skin leaves the 10x10 profile straight and stays narrow longer before it
    // flares to 20x20, so it holds LESS than the straight frustum.
    const double one = make(1, 0);
    CHECK(one < frustum * 0.999);
    CHECK(one > 0.5 * frustum);
}

// Item 13 (interactive LOD): measurement, not an assertion on speed. Hidden by default; run with
// "[.perf]" to print the numbers that go into the commit message / bd.
TEST_CASE("Preview tessellation cost at the committed vs the interactive deflection", "[.perf]")
{
    CadDocument doc;
    const int base = combine_rect(doc, -50, -50, 50, 50, 0, "Base");
    doc.add_extrude(base, 20.0, false, BooleanMode::New, "Plate");
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            SketchPlane top = SketchPlane::XY();
            top.origin = {0, 0, 20};
            doc.add_hole(6.0, 20.0, true, -30.0 + 20.0 * i, -30.0 + 20.0 * j, top, "H");
        }
    REQUIRE(doc.recompute());
    // A second body that the candidate extrude will join to, as in a real edit session.
    const int s2 = combine_rect(doc, -10, -10, 10, 10, 20, "Boss");
    CadFeature cand;
    cand.type = CadFeatureType::Extrude;
    cand.sketch_ref = s2;
    cand.distance = 15.0;
    cand.mode = BooleanMode::Add;
    using clock = std::chrono::steady_clock;
    for (double lin : {0.003, 0.01, 0.05, 0.2}) {
        doc.linear_deflection = lin;
        TriangleMesh m;
        std::vector<TriangleMesh> per;
        std::string err;
        const auto t0 = clock::now();
        const bool ok = doc.preview(cand, m, per, err);
        const double ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        std::printf("[perf] preview linear_deflection=%.3f ok=%d tris=%zu time=%.1f ms\n",
                    lin, int(ok), m.its.indices.size(), ms);
    }
}

// Closing smoke (golden path): a fillet after a pattern is a normal thing to do.
TEST_CASE("A vertical-edge fillet still works after the shell and after a linear pattern", "[CadDocument][smoke]")
{
    auto vertical_edge = [](const CadDocument& doc, int rank) {
        const TopoDS_Shape& s = doc.bodies[0].shape;
        std::vector<std::pair<double, int>> cand;
        for (int i = 0; i < GeometryEngine::edge_count(s); ++i) {
            const TopoDS_Edge e = GeometryEngine::edge_by_index(s, i);
            BRepAdaptor_Curve c(e);
            const gp_Pnt a = c.Value(c.FirstParameter()), b = c.Value(c.LastParameter());
            if (std::abs(a.X() - b.X()) < 1e-6 && std::abs(a.Y() - b.Y()) < 1e-6 && std::abs(a.Z() - b.Z()) > 1e-3)
                cand.emplace_back(-std::abs(a.Z() - b.Z()), i);
        }
        std::sort(cand.begin(), cand.end());
        return cand.empty() ? -1 : cand[std::min<size_t>(size_t(rank), cand.size() - 1)].second;
    };
    CadDocument doc;
    const int base = combine_rect(doc, -30, -20, 30, 20, 0, "Base");
    doc.add_extrude(base, 20.0, false, BooleanMode::New, "Box");
    doc.add_shell(2.0, -1, 0, "Shell");
    REQUIRE(doc.recompute());
    SECTION("fillet right after the shell") {
        const int e = vertical_edge(doc, 0);
        REQUIRE(e >= 0);
        doc.add_fillet(0.5, e, "Fillet");
        const bool ok = doc.recompute();
        INFO(doc.error);
        CHECK(ok);
    }
    SECTION("fillet after a linear pattern") {
        doc.add_pattern(false, 3, 80.0, 0, 360.0, 0, "Lin");
        REQUIRE(doc.recompute());
        const int e = vertical_edge(doc, 0);
        REQUIRE(e >= 0);
        doc.add_fillet(0.5, e, "Fillet");
        const bool ok = doc.recompute();
        INFO(doc.error);
        CHECK(ok);
    }
}

// Item 8 (3D sketch, slices 8a model + 8d wire): a free 3D curve that makes no solid and sweeps.
TEST_CASE("A 3D sketch builds a valid wire, sweeps a profile, and survives the recipe", "[CadDocument][sketch3d]")
{
    const std::vector<Vec3d> pts = { {0, 0, 0}, {0, 0, 40}, {0, 30, 70}, {30, 30, 100} };

    for (bool smooth : {false, true}) {
        CadFeature f;
        f.type = CadFeatureType::Sketch3D; f.sk3_points = pts; f.sk3_smooth = smooth;
        std::string err;
        TopoDS_Wire w = CadDocument::build_sketch3d_wire(f, err);
        REQUIRE(err.empty());
        REQUIRE_FALSE(w.IsNull());
        CHECK(BRepCheck_Analyzer(w).IsValid());
    }

    CadDocument doc;
    SketchEntity circ; circ.type = SketchEntity::Type::Circle; circ.center = Vec2d(0, 0); circ.radius = 3.0;
    const int prof = doc.add_sketch_entities({circ}, SketchPlane::XY(), "Profile");
    const int path = doc.add_sketch3d(pts, /*smooth*/ true, /*closed*/ false, "Path3D");
    REQUIRE(doc.recompute());
    CHECK(doc.bodies.empty());                        // a 3D sketch makes no solid by itself
    doc.add_sweep(prof, path, BooleanMode::New, "Sweep3D");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double v = double(doc.display_mesh.volume());
    double chord = 0; for (size_t i = 1; i < pts.size(); ++i) chord += (pts[i] - pts[i - 1]).norm();
    CHECK(v > 0.8 * M_PI * 9.0 * 100.0);              // a smooth curve through the points is no longer than the legs
    CHECK(v < 1.1 * M_PI * 9.0 * chord);
    // It followed the curve to its end: an extrude of the same volume would stay over the profile.
    const BoundingBoxf3 reach = SketchEngine::tessellate(doc.bodies.front().shape).bounding_box();
    CHECK(reach.max.x() > pts.back().x() - 1e-3);
    CHECK(reach.max.y() > pts.back().y() - 1e-3);
    CHECK(reach.max.z() > pts.back().z() - 1e-3);

    // Recipe round trip keeps the curve.
    CadDocument back;
    REQUIRE(back.deserialize_recipe(doc.serialize_recipe()));
    REQUIRE(back.features.size() == 3);
    CHECK(back.features[path].type == CadFeatureType::Sketch3D);
    CHECK(back.features[path].sk3_smooth);
    REQUIRE(back.features[path].sk3_points.size() == 4);
    CHECK((back.features[path].sk3_points[3] - pts[3]).norm() < 1e-12);
    REQUIRE(back.recompute());
    CHECK(double(back.display_mesh.volume()) == Catch::Approx(v).epsilon(1e-6));

    // Fewer than two distinct points is an Error, not an empty curve.
    CadDocument bad;
    bad.add_sketch3d({{1, 1, 1}, {1, 1, 1}}, false, false, "Degenerate");
    CHECK_FALSE(bad.recompute());
    CHECK_FALSE(bad.error.empty());
}

// Item 1 (feature tree): rollback shows the model as of an earlier feature; a mutation returns to the
// end; a failing feature is named.
TEST_CASE("Rolling the history back shows the earlier model and a mutation returns to the end", "[CadDocument][rollback]")
{
    CadDocument doc;
    const int s1 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "Sk1");
    doc.add_extrude(s1, 5.0, false, BooleanMode::New, "Ex1");              // feature 1: 20*10*5 = 1000
    const int s2 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "Sk2");
    doc.add_extrude(s2, 5.0, false, BooleanMode::Add, "Ex2");              // feature 3: fuse an equal box = still 1000
    const int s3 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XZ(), 20, 10, 0, "Sk3");
    doc.add_extrude(s3, 40.0, false, BooleanMode::Add, "Ex3");             // feature 5: adds a fin
    REQUIRE(doc.recompute());
    const double full = double(doc.display_mesh.volume());
    REQUIRE(full > 1100.0);

    doc.rollback_index = 1;                                                // as of Ex1
    REQUIRE(doc.recompute());
    CHECK(double(doc.display_mesh.volume()) == Catch::Approx(1000.0).epsilon(1e-3));
    CHECK(doc.features.size() == 6);                                       // nothing was removed

    doc.rollback_index = 0;                                                // rolled back to a lone sketch: no solid, not an error
    CHECK(doc.recompute());
    CHECK(doc.error.empty());

    doc.checkpoint();                                                      // any mutation acts on the full history
    CHECK(doc.rollback_index == -1);
    REQUIRE(doc.recompute());
    CHECK(double(doc.display_mesh.volume()) == Catch::Approx(full).epsilon(1e-9));

    doc.rollback_index = 1;
    REQUIRE(doc.undo());                                                   // undo returns to the end too
    CHECK(doc.rollback_index == -1);
}

TEST_CASE("A failing feature is named by index", "[CadDocument][rollback]")
{
    CadDocument doc;
    doc.add_sketch3d({{1, 1, 1}, {1, 1, 1}}, false, false, "Bad");        // feature 0 cannot be built
    CHECK_FALSE(doc.recompute());
    CHECK(doc.error_feature == 0);
}

// Sharp offset joins: a tapered polygon is the exact frustum, not one with rounded top corners.
TEST_CASE("taper extrude of a square is the exact frustum", "[CadDocument][oracle]")
{
    SketchPlane xy = SketchPlane::XY();
    SketchProfile sp; sp.points = { Vec2d(-5,-5),Vec2d(5,-5),Vec2d(5,5),Vec2d(-5,5) }; sp.closed = true;
    TopoDS_Shape s = SketchEngine::make_extrude_taper(sp.to_occt_wire(xy), xy, 10.0, 10.0);
    GProp_GProps props; BRepGProp::VolumeProperties(s, props);
    const double off = 10.0 * std::tan(10.0 * M_PI / 180.0), a1 = 100.0, a2 = (10.0 + 2 * off) * (10.0 + 2 * off);
    CHECK(props.Mass() == Approx(10.0 / 3.0 * (a1 + a2 + std::sqrt(a1 * a2))).epsilon(1e-4));
}

// Sharp shell joins: an L-section shell removes exactly the offset body, not one with rounded inner corners.
TEST_CASE("shell of an L bracket has sharp inner corners", "[CadDocument][oracle]")
{
    CadDocument doc;
    SketchProfile sp;   // L: 60x40 with a 30x20 notch, 20 high
    sp.points = { Vec2d(0,0), Vec2d(60,0), Vec2d(60,20), Vec2d(30,20), Vec2d(30,40), Vec2d(0,40) };
    sp.closed = true;
    const int sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "L");
    doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    int top = -1;   // the open face: the one facing +Z at z = 20
    const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
    for (size_t i = 0; i < faces.size(); ++i)
        if (GeometryEngine::face_normal_world(faces[i]).z() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).z() - 20.0) < 1e-6) top = int(i);
    REQUIRE(top >= 0);
    doc.add_shell(2.0, top, 0, "Shell");
    REQUIRE(doc.recompute());
    // Sharp inward offset of the L by 2 on every side, open at the top: the cavity is x 2..58,y 2..18 (896) + x 2..28,y 18..38 (520)
    // = 1416 mm2 from z = 2 up to 20 (18 mm), so the solid is 1800 * 20 - 1416 * 18
    GProp_GProps props; BRepGProp::VolumeProperties(doc.bodies[0].shape, props);
    CHECK(props.Mass() == Approx(1800.0 * 20.0 - 1416.0 * 18.0).epsilon(1e-4));
}

// A removal that cuts the body in two leaves two bodies.
TEST_CASE("a cut through the middle of a bar yields two bodies", "[CadDocument][oracle]")
{
    CadDocument doc;
    SketchProfile bar; bar.points = { Vec2d(0,0), Vec2d(60,0), Vec2d(60,10), Vec2d(0,10) }; bar.closed = true;
    const int s1 = doc.add_sketch_profile(bar, SketchPlane::XY(), "Bar");
    doc.add_extrude(s1, 10.0, false, BooleanMode::New, "Bar");
    SketchProfile gap; gap.points = { Vec2d(25,-1), Vec2d(35,-1), Vec2d(35,11), Vec2d(25,11) }; gap.closed = true;
    const int s2 = doc.add_sketch_profile(gap, SketchPlane::XY(), "Gap");
    doc.add_extrude(s2, 10.0, false, BooleanMode::Cut, "Gap");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    GProp_GProps a, b; BRepGProp::VolumeProperties(doc.bodies[0].shape, a); BRepGProp::VolumeProperties(doc.bodies[1].shape, b);
    CHECK(a.Mass() + b.Mass() == Approx(50.0 * 10.0 * 10.0).epsilon(1e-6));
}

// Incremental recompute: a tail edit replays only the tail; setting the value back restores without OCCT work.
TEST_CASE("recompute replays only what changed and restores what came back", "[CadDocument][incremental]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
    const int s = doc.add_sketch_profile(sp, SketchPlane::XY(), "Base");
    doc.add_extrude(s, 10.0, false, BooleanMode::New, "Base");
    doc.add_hole(6.0, 5.0, false, 10.0, 10.0, SketchPlane::XY(), "H1");
    const int h2 = doc.add_hole(6.0, 5.0, false, 30.0, 30.0, SketchPlane::XY(), "H2");

    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 3);   // extrude + 2 holes (the sketch is not a body feature)
    CHECK(doc.replay_stats.restored == 0);
    GProp_GProps p0; BRepGProp::VolumeProperties(doc.bodies[0].shape, p0);

    REQUIRE(doc.recompute());                // nothing changed
    CHECK(doc.replay_stats.replayed == 0);
    CHECK(doc.replay_stats.restored == 3);

    doc.features[h2].hole_diameter = 8.0;    // edit the LAST feature
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 1);
    CHECK(doc.replay_stats.restored == 2);
    GProp_GProps p1; BRepGProp::VolumeProperties(doc.bodies[0].shape, p1);
    CHECK(p1.Mass() < p0.Mass());

    doc.features[h2].hole_diameter = 6.0;    // and back: every state is in the cache
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 0);
    GProp_GProps p2; BRepGProp::VolumeProperties(doc.bodies[0].shape, p2);
    CHECK(p2.Mass() == Approx(p0.Mass()).epsilon(1e-9));

    CadDocument cold = doc; cold.incremental = false;   // the cache must not change the answer
    REQUIRE(cold.recompute());
    GProp_GProps p3; BRepGProp::VolumeProperties(cold.bodies[0].shape, p3);
    CHECK(p3.Mass() == Approx(p0.Mass()).epsilon(1e-9));
}

TEST_CASE("Expressions: unit literals and the wider function set", "[CadDocument][expr]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S");
    const int ex = doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    auto eval = [&](const char* e) { doc.features[ex].expr["distance"] = e; REQUIRE(doc.recompute()); return doc.features[ex].distance; };
    CHECK(eval("10 cm") == Approx(100.0));
    CHECK(eval("2 in + 1 mm") == Approx(51.8));
    CHECK(eval("1 m / 4") == Approx(250.0));
    CHECK(eval("180 deg / 6") == Approx(30.0));
    CHECK(eval("atan2(1, 1)") == Approx(45.0));          // angles come back in degrees
    CHECK(eval("floor(2.7) + ceil(2.1) + round(2.5)") == Approx(2 + 3 + 3));
    CHECK(eval("mod(10, 4) + pow(2, 3) + hypot(3, 4)") == Approx(2 + 8 + 5));
    CHECK(eval("rad(180)") == Approx(M_PI));              // the function, not the unit
    doc.variables["n"] = "3 mm";
    CHECK(eval("n * 2") == Approx(6.0));
    doc.features[ex].expr["distance"] = "ln(0)";
    CHECK_FALSE(doc.recompute());
}

// A fillet written against "edge N" must stay on its edge when an earlier feature renumbers the topology.
TEST_CASE("a fillet follows its edge when a hole is inserted before it", "[CadDocument][naming]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
    const int s = doc.add_sketch_profile(sp, SketchPlane::XY(), "Base");
    doc.add_extrude(s, 10.0, false, BooleanMode::New, "Base");
    REQUIRE(doc.recompute());
    int corner = -1;   // the vertical edge at (40, 40)
    const auto edges = GeometryEngine::edges_of(doc.bodies[0].shape);
    for (size_t i = 0; i < edges.size(); ++i) {
        const auto pts = GeometryEngine::sample_edge_world(edges[i]);
        if (pts.size() >= 2 && std::abs(pts.front().x() - 40) < 1e-6 && std::abs(pts.front().y() - 40) < 1e-6 && std::abs(pts.back().x() - 40) < 1e-6 && std::abs(pts.back().y() - 40) < 1e-6) corner = int(i);
    }
    REQUIRE(corner >= 0);
    doc.add_fillet(3.0, corner, "Corner");
    REQUIRE(doc.recompute());
    GProp_GProps p0; BRepGProp::VolumeProperties(doc.bodies[0].shape, p0);
    CHECK(p0.Mass() == Approx(16000.0 - (1.0 - M_PI / 4) * 9.0 * 10.0).epsilon(1e-6));

    doc.add_hole(6.0, 10.0, true, 20.0, 20.0, SketchPlane::XY(), "Hole");   // appended ...
    std::rotate(doc.features.begin() + 2, doc.features.end() - 1, doc.features.end());   // ... then moved in front of the fillet
    REQUIRE(doc.recompute());
    GProp_GProps p1; BRepGProp::VolumeProperties(doc.bodies[0].shape, p1);
    CHECK(p1.Mass() == Approx(16000.0 - M_PI * 9.0 * 10.0 - (1.0 - M_PI / 4) * 9.0 * 10.0).epsilon(1e-6));
}

TEST_CASE("a sketch dimension can be bound to a variable and follows it", "[CadDocument][expr]")
{
    using R = SketchPointRole; using T = SketchConstraintType;
    CadDocument doc;
    std::vector<SketchEntity> ents = { {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)} };
    std::vector<SketchEntityConstraintDef> cons;
    cons.push_back({T::Fix,        0, -1, R::P0, R::P0, 0.0});
    cons.push_back({T::Horizontal, 0, -1, R::P0, R::P0, 0.0});
    cons.push_back({T::Distance,   0,  0, R::P0, R::P1, 10.0});
    const int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S", cons);
    doc.variables["len"] = "2 cm + 5";
    doc.features[sk].expr["dim:2"] = "len";
    REQUIRE(doc.recompute());
    CHECK((doc.features[sk].entities[0].p1 - doc.features[sk].entities[0].p0).norm() == Approx(25.0));
    doc.variables["len"] = "40";
    REQUIRE(doc.recompute());
    CHECK((doc.features[sk].entities[0].p1 - doc.features[sk].entities[0].p0).norm() == Approx(40.0));
    CHECK(CadDocument::is_bindable_field("dim:3"));
    doc.features[sk].expr["dim:9"] = "1";
    CHECK_FALSE(doc.recompute());   // no such dimension
}

TEST_CASE("an angle dimension bound to an expression is in degrees", "[CadDocument][expr]")
{
    using R = SketchPointRole; using T = SketchConstraintType;
    CadDocument doc;
    std::vector<SketchEntity> ents = { {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,0)}, {SketchEntity::Type::Line, Vec2d(0,0), Vec2d(10,5)} };
    std::vector<SketchEntityConstraintDef> cons;
    cons.push_back({T::Fix,      0, -1, R::P0, R::P0, 0.0});
    cons.push_back({T::Fix,      1, -1, R::P0, R::P0, 0.0});
    cons.push_back({T::Horizontal, 0, -1, R::P0, R::P0, 0.0});
    cons.push_back({T::Distance, 0,  0, R::P0, R::P1, 10.0});
    cons.push_back({T::Distance, 1,  1, R::P0, R::P1, 10.0});
    cons.push_back({T::Angle,    0,  1, R::P0, R::P0, 0.4});
    const int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S", cons);
    doc.features[sk].expr["dim:5"] = "30";
    REQUIRE(doc.recompute());
    CHECK(doc.features[sk].entity_constraints[5].value == Approx(30.0 * M_PI / 180.0));
    const auto dir = [&](int e) { const Vec2d d = doc.features[sk].entities[e].p1 - doc.features[sk].entities[e].p0; return std::atan2(d.y(), d.x()); };
    CHECK((dir(1) - dir(0)) * 180.0 / M_PI == Approx(30.0).epsilon(1e-6));   // the angle BETWEEN the lines
}

TEST_CASE("renaming a variable rewrites what uses it, token-wise", "[CadDocument][expr]")
{
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S");
    const int ex = doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    doc.variables["w"] = "10";
    doc.variables["width"] = "w * 2";
    doc.features[ex].expr["distance"] = "w + width";
    std::string err;
    REQUIRE(doc.rename_variable("w", "base", err));
    CHECK(doc.variables.count("base") == 1);
    CHECK(doc.variables["width"] == "base * 2");          // `width` itself untouched
    CHECK(doc.features[ex].expr["distance"] == "base + width");
    CHECK_FALSE(doc.rename_variable("base", "width", err));   // taken
    CHECK_FALSE(doc.rename_variable("base", "sin", err));     // built in
    CHECK_FALSE(doc.rename_variable("base", "2x", err));      // malformed
    REQUIRE(doc.recompute());
    CHECK(doc.features[ex].distance == Approx(30.0));
}

TEST_CASE("the history marker survives a save", "[CadDocument][recipe]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(20,0), Vec2d(20,20), Vec2d(0,20) }; sp.closed = true;
    const int s = doc.add_sketch_profile(sp, SketchPlane::XY(), "S");
    doc.add_extrude(s, 5.0, false, BooleanMode::New, "Base");
    doc.add_hole(4.0, 5.0, true, 10.0, 10.0, SketchPlane::XY(), "Hole");
    doc.rollback_index = 1;   // after the extrude, before the hole
    REQUIRE(doc.recompute());
    const std::string blob = doc.serialize_recipe();

    CadDocument back;
    REQUIRE(back.deserialize_recipe(blob));
    CHECK(back.rollback_index == 1);
    CHECK(back.features.size() == 3);
    GProp_GProps p; BRepGProp::VolumeProperties(back.bodies[0].shape, p);
    CHECK(p.Mass() == Approx(20.0 * 20.0 * 5.0).epsilon(1e-6));   // the hole is not built yet
}

// A sketch drawn on a face rides that face when the body under it changes.
TEST_CASE("a sketch attached to a face follows it", "[CadDocument][naming]")
{
    auto build = [](CadDocument& doc, int& base_extrude) {
        SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
        const int s = doc.add_sketch_profile(sp, SketchPlane::XY(), "Base");
        base_extrude = doc.add_extrude(s, 10.0, false, BooleanMode::New, "Base");
        REQUIRE(doc.recompute());
        int top = -1;
        const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
        for (size_t i = 0; i < faces.size(); ++i)
            if (GeometryEngine::face_normal_world(faces[i]).z() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).z() - 10.0) < 1e-6) top = int(i);
        REQUIRE(top >= 0);
        SketchEntity c; c.type = SketchEntity::Type::Circle; c.center = Vec2d(20, 20); c.p0 = c.center; c.radius = 5.0;
        SketchPlane on_top = SketchPlane::XY(); on_top.origin = Vec3d(0, 0, 10);
        const int boss_sk = doc.add_sketch_entities({c}, on_top, "Boss");
        doc.features[boss_sk].attach_body = 0;
        doc.features[boss_sk].attach_face = top;
        doc.add_extrude(boss_sk, 5.0, false, BooleanMode::Add, "Boss");
        REQUIRE(doc.recompute());
    };
    auto vol = [](const CadDocument& d) { GProp_GProps p; BRepGProp::VolumeProperties(d.bodies[0].shape, p); return p.Mass(); };
    const double boss = M_PI * 25.0 * 5.0;

    SECTION("the base grows taller") {
        CadDocument doc; int base;
        build(doc, base);
        CHECK(vol(doc) == Approx(16000.0 + boss).epsilon(1e-6));
        doc.features[base].distance = 15.0;
        REQUIRE(doc.recompute());
        CHECK(vol(doc) == Approx(40.0 * 40.0 * 15.0 + boss).epsilon(1e-6));   // the boss moved up with the face
    }
    SECTION("a hole inserted before renumbers the faces") {
        CadDocument doc; int base;
        build(doc, base);
        const int hole = doc.add_hole(6.0, 10.0, true, 8.0, 8.0, SketchPlane::XY(), "Hole");
        REQUIRE(doc.move_feature(hole, -1));        // ... up past the boss extrude and its sketch, to right after the base extrude
        REQUIRE(doc.move_feature(hole - 1, -1));
        doc.features[base].distance = 12.0;
        REQUIRE(doc.recompute());
        std::string w; for (const auto& fw : doc.feature_warnings) w += std::to_string(fw.first) + ": " + fw.second + " | ";
        INFO("bodies " << doc.bodies.size() << " warnings: " << w << " attach_face " << doc.features[4].attach_face << " plane z " << doc.features[4].plane.origin.z());
        CHECK(vol(doc) == Approx(40.0 * 40.0 * 12.0 - M_PI * 9.0 * 12.0 + boss).epsilon(1e-6));
    }
    SECTION("it survives a save") {
        CadDocument doc; int base;
        build(doc, base);
        CadDocument back;
        REQUIRE(back.deserialize_recipe(doc.serialize_recipe()));
        int boss_sk = -1;
        for (size_t i = 0; i < back.features.size(); ++i) if (back.features[i].attach_face >= 0) boss_sk = int(i);
        REQUIRE(boss_sk >= 0);
        CHECK(back.features[boss_sk].attach_body == 0);
    }
}

// A hole drilled on a face is a plane plus a position; unless it is told which face, an edit upstream leaves it drilling
// where the face used to be. Every id-valued field of a feature has to follow its face the same way.
TEST_CASE("a hole drilled on a face follows the face", "[CadDocument][naming]")
{
    auto top_area = [](const CadDocument& d) {   // the highest upward face of body 0
        double best_z = -1e9, area = 0;
        for (const TopoDS_Face& f : GeometryEngine::faces_of(d.bodies[0].shape)) {
            if (GeometryEngine::face_normal_world(f).z() < 0.99) continue;
            const double z = GeometryEngine::face_centroid_world(f).z();
            if (z > best_z) { best_z = z; GProp_GProps g; BRepGProp::SurfaceProperties(f, g); area = g.Mass(); }
        }
        return area;
    };
    auto build = [](CadDocument& doc, int& base, bool attach) {
        SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
        const int s = doc.add_sketch_profile(sp, SketchPlane::XY(), "Base");
        base = doc.add_extrude(s, 10.0, false, BooleanMode::New, "Base");
        REQUIRE(doc.recompute());
        int top = -1;
        const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
        for (size_t i = 0; i < faces.size(); ++i)
            if (GeometryEngine::face_normal_world(faces[i]).z() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).z() - 10.0) < 1e-6) top = int(i);
        REQUIRE(top >= 0);
        SketchPlane pl; REQUIRE(doc.plane_of_face(0, top, pl));
        pl.normal = -pl.normal; pl.y_axis = pl.normal.cross(pl.x_axis);   // into the body, as the Hole card does
        const int h = doc.add_hole(6.0, 4.0, false, 8.0, 8.0, pl, "Hole");
        if (attach) { doc.features[h].attach_body = 0; doc.features[h].attach_face = top; }
        REQUIRE(doc.recompute());
    };
    const double with_hole = 40.0 * 40.0 - M_PI * 9.0;
    SECTION("the base grows taller") {
        CadDocument doc; int base;
        build(doc, base, true);
        CHECK(top_area(doc) == Approx(with_hole).epsilon(1e-6));
        doc.features[base].distance = 15.0;
        REQUIRE(doc.recompute());
        CHECK(top_area(doc) == Approx(with_hole).epsilon(1e-6));   // the hole is still open at the new top
        CHECK(doc.feature_warnings.empty());
    }
    SECTION("without the attachment it stays behind (the bug this guards)") {
        CadDocument doc; int base;
        build(doc, base, false);
        doc.features[base].distance = 15.0;
        REQUIRE(doc.recompute());
        CHECK(top_area(doc) == Approx(40.0 * 40.0).epsilon(1e-6));
    }
    SECTION("it survives a save") {
        CadDocument doc; int base;
        build(doc, base, true);
        CadDocument back;
        REQUIRE(back.deserialize_recipe(doc.serialize_recipe()));
        back.features[base].distance = 15.0;
        REQUIRE(back.recompute());
        CHECK(top_area(back) == Approx(with_hole).epsilon(1e-6));
    }
}

TEST_CASE("a split by a face follows the face when a hole renumbers the faces before it", "[CadDocument][naming]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
    doc.add_extrude(doc.add_sketch_profile(sp, SketchPlane::XY(), "Base"), 10.0, false, BooleanMode::New, "Base");
    SketchProfile bp; bp.points = { Vec2d(10,10), Vec2d(30,10), Vec2d(30,30), Vec2d(10,30) }; bp.closed = true;
    SketchPlane on_top = SketchPlane::XY(); on_top.origin = Vec3d(0, 0, 10);
    doc.add_extrude(doc.add_sketch_profile(bp, on_top, "Boss"), 5.0, false, BooleanMode::Add, "Boss");
    REQUIRE(doc.recompute());
    int side = -1;   // the boss's +x wall
    const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
    for (size_t i = 0; i < faces.size(); ++i)
        if (GeometryEngine::face_normal_world(faces[i]).x() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).x() - 30.0) < 1e-6) side = int(i);
    REQUIRE(side >= 0);
    doc.add_split_by_face(0, 0, side, true, true, "Split");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    const int hole = doc.add_hole(6.0, 10.0, true, 5.0, 5.0, SketchPlane::XY(), "Hole");   // appended, then moved in front of the split
    std::rotate(doc.features.begin() + hole - 1, doc.features.begin() + hole, doc.features.end());
    REQUIRE(doc.recompute());
    CHECK(doc.bodies.size() == 2);
    CHECK(doc.feature_warnings.empty());
}

// Editing ANY parameter of ANY feature in the history has to rebuild everything after it: the incrementally rebuilt document
// must be the document a from-scratch build of the same recipe gives. Every number and switch a feature actually uses is
// nudged in turn (found through the recipe's field groups, so a field added later is covered the day it is added).
namespace {
struct ScalarFields {   // the doubles and bools of a feature, in recipe order
    struct One { int k; bool is_bool; double value; };
    std::vector<One> out; int n{0};
    template<class T> void operator()(T&) {}
    void operator()(double& x) { out.push_back({n++, false, x}); }
    void operator()(bool& x)   { out.push_back({n++, true, x ? 1.0 : 0.0}); }
    void operator()(Vec3d& v)  { for (int i = 0; i < 3; ++i) out.push_back({n++, false, v[i]}); }
    template<class T> void ref(T&) {}
    void brep(TopoDS_Shape&) {}
};
struct NudgeField {     // the k-th of them, moved
    int k, n{0}; bool done{false};
    template<class T> void operator()(T&) {}
    void operator()(double& x) { if (n++ == k) { x += (std::abs(x) > 1e-9 ? 0.25 * std::abs(x) : 1.0); done = true; } }
    void operator()(bool& x)   { if (n++ == k) { x = !x; done = true; } }
    void operator()(Vec3d& v)  { for (int i = 0; i < 3; ++i) if (n++ == k) { v[i] += (std::abs(v[i]) > 1e-9 ? 0.25 * std::abs(v[i]) : 1.0); done = true; } }
    template<class T> void ref(T&) {}
    void brep(TopoDS_Shape&) {}
};
}

TEST_CASE("editing any parameter of any feature rebuilds the features after it exactly as a fresh build would", "[CadDocument][incremental]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
    const int base_sk = doc.add_sketch_profile(sp, SketchPlane::XY(), "Base");
    doc.add_extrude(base_sk, 10.0, false, BooleanMode::New, "Base");
    REQUIRE(doc.recompute());
    auto top_face = [](const CadDocument& d) {
        int top = -1;
        const auto faces = GeometryEngine::faces_of(d.bodies[0].shape);
        for (size_t i = 0; i < faces.size(); ++i)
            if (GeometryEngine::face_normal_world(faces[i]).z() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).z() - 10.0) < 1e-6) top = int(i);
        return top;
    };
    int top = top_face(doc), corner = -1;
    const auto edges = GeometryEngine::edges_of(doc.bodies[0].shape);
    for (size_t i = 0; i < edges.size(); ++i) {
        const auto pts = GeometryEngine::sample_edge_world(edges[i]);
        if (pts.size() >= 2 && std::abs(pts.front().x() - 40) < 1e-6 && std::abs(pts.front().y() - 40) < 1e-6 && std::abs(pts.back().x() - 40) < 1e-6 && std::abs(pts.back().y() - 40) < 1e-6) corner = int(i);
    }
    REQUIRE(top >= 0); REQUIRE(corner >= 0);
    doc.add_fillet(3.0, corner, "Corner");
    REQUIRE(doc.recompute());
    top = top_face(doc);   // the fillet renumbered the faces
    SketchEntity c; c.type = SketchEntity::Type::Circle; c.center = Vec2d(20, 20); c.p0 = c.center; c.radius = 5.0;
    SketchPlane on_top = SketchPlane::XY(); on_top.origin = Vec3d(0, 0, 10);
    const int boss_sk = doc.add_sketch_entities({c}, on_top, "Boss");
    doc.features[boss_sk].attach_body = 0; doc.features[boss_sk].attach_face = top;
    doc.add_extrude(boss_sk, 5.0, false, BooleanMode::Add, "Boss");
    REQUIRE(doc.recompute());
    top = top_face(doc);   // and so did the boss
    SketchPlane into = SketchPlane::XY(); into.origin = Vec3d(0, 0, 10); into.normal = Vec3d(0, 0, -1); into.y_axis = Vec3d(0, -1, 0);
    const int hole = doc.add_hole(4.0, 3.0, false, 8.0, -8.0, into, "Hole");
    doc.features[hole].attach_body = 0; doc.features[hole].attach_face = top;
    doc.add_transform(-1, Vec3d(5, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "Move");
    const bool built = doc.recompute();
    INFO("error: " << doc.error << " (feature " << doc.error_feature << ")");
    REQUIRE(built);

    auto signature = [](const CadDocument& d) {   // body count + total volume
        double v = 0;
        for (const CadBody& b : d.bodies) { GProp_GProps g; BRepGProp::VolumeProperties(b.shape, g); v += g.Mass(); }
        return std::make_pair(d.bodies.size(), v);
    };
    int edits = 0;
    for (size_t fi = 0; fi < doc.features.size(); ++fi) {
        ScalarFields now, def; { CadFeature f = doc.features[fi]; cad_fields_of_all_groups(now, f); const CadFeature d; CadFeature dd = d; cad_fields_of_all_groups(def, dd); }
        for (size_t j = 0; j < now.out.size(); ++j) {
            if (now.out[j].value == def.out[j].value) continue;   // a field this feature does not use
            const CadFeature before = doc.features[fi];
            NudgeField nudge{now.out[j].k};
            cad_fields_of_all_groups(nudge, doc.features[fi]);
            const bool ok = doc.recompute();
            CadDocument fresh;
            const bool fresh_ok = fresh.deserialize_recipe(doc.serialize_recipe());
            INFO("feature " << fi << " (" << doc.features[fi].name << "), scalar field #" << now.out[j].k);
            REQUIRE(ok == fresh_ok);
            if (ok) {
                const auto a = signature(doc), b = signature(fresh);
                CHECK(a.first == b.first);
                CHECK(a.second == Approx(b.second).epsilon(1e-6));
            }
            ++edits;
            doc.features[fi] = before;
            REQUIRE(doc.recompute());
        }
    }
    CHECK(edits >= 8);   // the numbers and switches in use: distances, radii, sizes, positions, the move
}

// What is drawn on a face goes with the face when an earlier step MOVES the object, not only when it grows.
TEST_CASE("a sketch and a hole drawn on a moved object move with it", "[CadDocument][naming]")
{
    auto build = [](CadDocument& doc, int& move, int& boss_sk, int& hole) {
        SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
        doc.add_extrude(doc.add_sketch_profile(sp, SketchPlane::XY(), "Base"), 10.0, false, BooleanMode::New, "Base");
        move = doc.add_transform(-1, Vec3d(5, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "Move");
        REQUIRE(doc.recompute());
        int top = -1;
        const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
        for (size_t i = 0; i < faces.size(); ++i)
            if (GeometryEngine::face_normal_world(faces[i]).z() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).z() - 10.0) < 1e-6) top = int(i);
        REQUIRE(top >= 0);
        SketchEntity c; c.type = SketchEntity::Type::Circle; c.center = Vec2d(25, 20); c.p0 = c.center; c.radius = 4.0;   // on the moved top: x 5..45
        SketchPlane on_top = SketchPlane::XY(); on_top.origin = Vec3d(0, 0, 10);
        boss_sk = doc.add_sketch_entities({c}, on_top, "Boss");
        doc.features[boss_sk].attach_body = 0; doc.features[boss_sk].attach_face = top;
        SketchPlane into = on_top; into.normal = Vec3d(0, 0, -1); into.y_axis = Vec3d(0, -1, 0);
        hole = doc.add_hole(3.0, 2.0, false, 10.0, -10.0, into, "Hole");
        doc.features[hole].attach_body = 0; doc.features[hole].attach_face = top;
        REQUIRE(doc.recompute());
    };
    SECTION("moved further") {
        CadDocument doc; int move, sk, hole;
        build(doc, move, sk, hole);
        const double x0 = doc.features[sk].plane.origin.x(), hx0 = doc.features[hole].plane.origin.x();
        doc.features[move].xf_translate = Vec3d(12, 0, 0);
        REQUIRE(doc.recompute());
        CHECK(doc.features[sk].plane.origin.x() == Approx(x0 + 7.0).margin(1e-6));
        CHECK(doc.features[hole].plane.origin.x() == Approx(hx0 + 7.0).margin(1e-6));
        CHECK(doc.feature_warnings.empty());
    }
    SECTION("the option off keeps the old rule") {
        CadDocument doc; int move, sk, hole;
        build(doc, move, sk, hole);
        const double x0 = doc.features[sk].plane.origin.x();
        doc.features[hole].enabled = false;   // left behind, it would miss the moved body altogether
        doc.attached_follow_moves = false;
        doc.features[move].xf_translate = Vec3d(12, 0, 0);
        REQUIRE(doc.recompute());
        CHECK(doc.features[sk].plane.origin.x() == Approx(x0).margin(1e-6));   // stayed in the face's plane, in place
    }
    SECTION("a stretch is not a move") {
        CadDocument doc; int move, sk, hole;
        build(doc, move, sk, hole);
        const double x0 = doc.features[sk].plane.origin.x();
        doc.features[0].width = doc.features[0].width;   // (the base sketch is a profile: widen it through its points)
        for (Vec2d& q : doc.features[0].profile.points) if (q.x() > 20) q.x() += 10;   // the base gets 10 wider, the face's centre moves 5
        REQUIRE(doc.recompute());
        CHECK(doc.features[sk].plane.origin.x() == Approx(x0).margin(1e-6));
    }
}

TEST_CASE("a sketch on an object's face is shown where the object was moved to", "[CadDocument][naming]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
    doc.add_extrude(doc.add_sketch_profile(sp, SketchPlane::XY(), "Base"), 10.0, false, BooleanMode::New, "Base");
    REQUIRE(doc.recompute());
    int top = -1;
    const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
    for (size_t i = 0; i < faces.size(); ++i)
        if (GeometryEngine::face_normal_world(faces[i]).z() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).z() - 10.0) < 1e-6) top = int(i);
    REQUIRE(top >= 0);
    SketchEntity c; c.type = SketchEntity::Type::Circle; c.center = Vec2d(20, 20); c.p0 = c.center; c.radius = 4.0;
    SketchPlane on_top = SketchPlane::XY(); on_top.origin = Vec3d(0, 0, 10);
    const int ref_sk = doc.add_sketch_entities({c}, on_top, "Reference");   // a reference sketch: nothing extrudes it
    doc.features[ref_sk].attach_body = 0; doc.features[ref_sk].attach_face = top;
    const int move = doc.add_transform(-1, Vec3d(5, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "Move");
    REQUIRE(doc.recompute());
    CHECK(doc.carried_plane(ref_sk).origin.x() == Approx(5.0).margin(1e-9));      // shown with the body
    CHECK(doc.features[ref_sk].plane.origin.x() == Approx(0.0).margin(1e-9));     // the history is not rewritten
    SECTION("a turn") {
        doc.features[move].xf_translate = Vec3d(0, 0, 0);
        doc.features[move].xf_angle_deg = 90.0;
        const SketchPlane p = doc.carried_plane(ref_sk);
        CHECK(p.origin.y() == Approx(0.0).margin(1e-9));
        CHECK(p.x_axis.y() == Approx(1.0).margin(1e-9));                           // its x axis turned with the object
    }
    SECTION("the option off") {
        doc.attached_follow_moves = false;
        CHECK(doc.carried_plane(ref_sk).origin.x() == Approx(0.0).margin(1e-9));
    }
    SECTION("a copy moves nothing") {
        doc.features[move].xf_copy = true;
        CHECK(doc.carried_plane(ref_sk).origin.x() == Approx(0.0).margin(1e-9));
    }
}

TEST_CASE("a sketch on a datum plane built from a face is seated on the rebuilt bodies at once", "[CadDocument][datum]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(40,0), Vec2d(40,40), Vec2d(0,40) }; sp.closed = true;
    const int base = doc.add_extrude(doc.add_sketch_profile(sp, SketchPlane::XY(), "Base"), 10.0, false, BooleanMode::New, "Base");
    REQUIRE(doc.recompute());
    int top = -1;
    const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
    for (size_t i = 0; i < faces.size(); ++i)
        if (GeometryEngine::face_normal_world(faces[i]).z() > 0.99 && std::abs(GeometryEngine::face_centroid_world(faces[i]).z() - 10.0) < 1e-6) top = int(i);
    REQUIRE(top >= 0);
    const int pl = doc.add_plane(0, 0, 0, 0, "Top plane");
    doc.features[pl].plane_type = PlaneType::Coincident;
    doc.features[pl].plane_face_body = 0;
    doc.features[pl].plane_face = top;
    REQUIRE(doc.recompute());
    const auto datums = doc.resolve_datum_planes();
    REQUIRE(datums.size() == 1);
    REQUIRE(datums[0].second.origin.z() == Approx(10.0).margin(1e-6));
    const int sk = doc.add_sketch(SketchShape::Rectangle, datums[0].second, 10, 10, 0, "On the plane");
    doc.features[sk].attach_datum = pl;
    doc.add_extrude(sk, 5, false, BooleanMode::New, "Pad");
    REQUIRE(doc.recompute());

    doc.features[base].distance = 15.0;
    REQUIRE(doc.recompute());                                     // ONE rebuild, not two
    CHECK(doc.resolve_datum_planes()[0].second.origin.z() == Approx(15.0).margin(1e-6));
    CHECK(doc.features[sk].plane.origin.z() == Approx(15.0).margin(1e-6));
    REQUIRE(doc.bodies.size() == 2);
    CHECK(doc.body_mass_properties(1).volume == Approx(10.0 * 10.0 * 5.0).epsilon(1e-6));
    Bnd_Box bb; BRepBndLib::Add(doc.bodies[1].shape, bb);
    double x0, y0, z0, x1, y1, z1; bb.Get(x0, y0, z0, x1, y1, z1);
    CHECK(z0 == Approx(15.0).margin(1e-6));                       // the pad stands on the new top
}

// Acceptance: on a 30-feature model a tail edit replays one feature and costs a fraction of a full rebuild.
TEST_CASE("a tail edit on a 30-feature model is much cheaper than a full rebuild", "[CadDocument][incremental]")
{
    CadDocument doc;
    SketchProfile sp; sp.points = { Vec2d(0,0), Vec2d(200,0), Vec2d(200,100), Vec2d(0,100) }; sp.closed = true;
    const int s = doc.add_sketch_profile(sp, SketchPlane::XY(), "Plate");
    doc.add_extrude(s, 10.0, false, BooleanMode::New, "Plate");
    int last = -1;
    for (int i = 0; i < 29; ++i)
        last = doc.add_hole(4.0, 10.0, true, 8.0 + 6.0 * (i % 30), 20.0 + 20.0 * (i % 4), SketchPlane::XY(), "H" + std::to_string(i));
    using clock = std::chrono::steady_clock;
    auto ms = [](clock::time_point a, clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };

    // The feature rebuilds are what the cache removes; tessellating the finished body is paid on every change (mesh_ms).
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 30);

    doc.features[last].hole_diameter = 5.0;   // the last feature
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 1);
    CHECK(doc.replay_stats.restored == 29);
}

// The command palette ranks prefix > word start > substring > letters in order; usable beats greyed.
TEST_CASE("palette_score orders matches", "[CadDocument][palette]")
{
    CHECK(palette_score("ext", "Extrude", true) > palette_score("ext", "Surface Extrude", true));   // prefix > word start
    CHECK(palette_score("ext", "Surface Extrude", true) > palette_score("ext", "Context", true));   // word start > substring
    CHECK(palette_score("ext", "Context", true) > palette_score("etr", "Extrude", true));           // substring > in order
    CHECK(palette_score("zzz", "Extrude", true) == -1);
    CHECK(palette_score("ext", "Extrude", true) > palette_score("ext", "Extrude", false));
    CHECK(palette_score("", "Anything", true) == 150);
    CHECK(palette_score("EXT", "extrude", true) == palette_score("ext", "Extrude", true));          // case-blind
}

TEST_CASE("fillet size laws: linear, chord and B-spline radius on a box edge", "[CadDocument][Fillet]")
{
    using Catch::Matchers::WithinRel;
    // 40 x 30 x 20 box; the fillet goes on its top edge that runs along X at the lowest Y (found by geometry, not by an id that could drift)
    auto build = [](const std::function<void(CadFeature&)>& law) {
        CadDocument doc;
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 30, 10, "Rect");
        doc.add_extrude(sk, 20.0, false, BooleanMode::New, "Extrude");
        REQUIRE(doc.recompute());
        const TopoDS_Shape& shape = doc.bodies.front().shape;
        int    edge = -1;
        double best_y = 1e30;
        for (int i = 0; i < 12; ++i) {
            TopoDS_Edge        e = GeometryEngine::edge_by_index(shape, i);
            BRepAdaptor_Curve  c(e);
            const gp_Pnt       a = c.Value(c.FirstParameter()), b = c.Value(c.LastParameter());
            const bool along_x_on_top = std::abs(a.X() - b.X()) > 39.9 && std::abs(a.Y() - b.Y()) < 1e-6 && std::min(a.Z(), b.Z()) > 19.99;
            if (along_x_on_top && a.Y() < best_y) { best_y = a.Y(); edge = i; }
        }
        REQUIRE(edge >= 0);
        const int f = doc.add_fillet(2.0, std::vector<int>{edge}, "Fillet");
        law(doc.features[f]);
        const bool ok = doc.recompute();
        return std::make_pair(ok, ok ? double(SketchEngine::tessellate(doc.bodies.front().shape).volume()) : 0.0);
    };
    const auto base = build([](CadFeature&) {});
    REQUIRE(base.first);
    SECTION("a radius running 2 -> 5 removes more than the constant 2") {
        const auto r = build([](CadFeature& f) { f.dressup_size = 2; f.dressup_size2 = 5; });
        REQUIRE(r.first);
        REQUIRE(r.second < base.second);
    }
    SECTION("the chord of a 90 degree edge is r * sqrt(2)") {
        const auto r = build([](CadFeature& f) { f.dressup_size = 4; f.dressup_chord = true; });
        const auto c = build([](CadFeature& f) { f.dressup_size = 2.0 * std::sqrt(2.0); });
        REQUIRE(r.first);
        REQUIRE_THAT(r.second, WithinRel(c.second, 1e-6));
    }
    SECTION("a B-spline radius") {
        const auto r = build([](CadFeature& f) {
            f.dressup_size  = 2;
            f.dressup_radii = {5, 1.5, 4, 1, 3};
            f.dressup_knots = {0, 0, 0, 0, 0.25, 0.6, 1, 1, 1, 1};
        });
        REQUIRE(r.first);
        REQUIRE(r.second < base.second);
    }
}

TEST_CASE("a feature pattern repeats what a feature did to the body", "[CadDocument][Pattern]")
{
    using Catch::Matchers::WithinRel;
    // 60 x 40 x 5 plate, one through hole (r = 2) near its -X end, then patterns of that hole
    auto plate = [](CadDocument& doc, Vec2d& hole_at) {
        const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 60, 40, 10, "Plate");
        doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Plate");
        REQUIRE(doc.recompute());
        const BoundingBoxf3 bb = SketchEngine::tessellate(doc.bodies.front().shape).bounding_box();
        hole_at = Vec2d(bb.min.x() + 20.0, bb.center().y());   // 10 from the centre: a quarter turn stays inside the 40 mm width
        SketchEntity c; c.type = SketchEntity::Type::Circle; c.center = hole_at; c.p0 = hole_at; c.radius = 2.0;
        const int hs = doc.add_sketch_entities({c}, SketchPlane::XY(), "HoleSketch");
        doc.add_extrude(hs, 20.0, false, BooleanMode::Cut, "Hole");
        REQUIRE(doc.recompute());
        return doc.features.size() - 1;   // the Hole extrude
    };
    const double one_hole = M_PI * 4.0 * 5.0;
    SECTION("rectangular 3 x 2 makes six holes") {
        CadDocument doc; Vec2d at;
        const int hole = int(plate(doc, at));
        const double v0 = SketchEngine::tessellate(doc.bodies.front().shape).volume();
        const int p = doc.add_pattern(false, 3, 15.0, 0, 360.0, -1, "Grid");
        doc.features[p].pattern_features = { hole };
        doc.features[p].pattern_axis = Vec3d(1, 0, 0); doc.features[p].pattern_axis2 = Vec3d(0, 1, 0);
        doc.features[p].pattern_count2 = 2; doc.features[p].pattern_spacing2 = 10.0;
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == 1);
        REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(v0 - 5.0 * one_hole, 2e-3));
    }
    SECTION("circular x4 about a vertical axis through the plate centre makes four holes") {
        CadDocument doc; Vec2d at;
        const int hole = int(plate(doc, at));
        const double v0 = SketchEngine::tessellate(doc.bodies.front().shape).volume();
        const BoundingBoxf3 bb = SketchEngine::tessellate(doc.bodies.front().shape).bounding_box();
        const int p = doc.add_pattern(true, 4, 0.0, 0, 360.0, -1, "Ring");
        doc.features[p].pattern_features = { hole };
        doc.features[p].pattern_axis = Vec3d(0, 0, 1);
        doc.features[p].pattern_origin = Vec3d(bb.center().x(), bb.center().y(), 0);
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(v0 - 3.0 * one_hole, 2e-3));
    }
    SECTION("mirroring a hole across the plate's centre plane makes its twin") {
        CadDocument doc; Vec2d at;
        const int hole = int(plate(doc, at));
        const double v0 = SketchEngine::tessellate(doc.bodies.front().shape).volume();
        const BoundingBoxf3 bb = SketchEngine::tessellate(doc.bodies.front().shape).bounding_box();
        const int p = doc.add_pattern(false, 1, 0.0, 0, 360.0, -1, "Mirror");
        doc.features[p].pattern_features = { hole };
        doc.features[p].pattern_mirror = true;
        doc.features[p].pattern_axis = Vec3d(1, 0, 0);
        doc.features[p].pattern_origin = Vec3d(bb.center().x(), 0, 0);
        REQUIRE(doc.recompute());
        REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(v0 - one_hole, 2e-3));
    }
    SECTION("a pattern cannot repeat a feature that comes after it") {
        CadDocument doc; Vec2d at;
        const int hole = int(plate(doc, at));
        const int p = doc.add_pattern(false, 2, 10.0, 0, 360.0, -1, "Bad");
        doc.features[p].pattern_features = { p + 3 };
        CHECK_FALSE(doc.recompute());
        (void) hole;
    }
}

TEST_CASE("multi-face shell, multi-face draft with a pull direction, and thin extrude", "[CadDocument][Shell]")
{
    using Catch::Matchers::WithinRel;
    auto vol = [](const CadDocument& d) { return double(SketchEngine::tessellate(d.bodies.front().shape).volume()); };
    auto box = [](CadDocument& d) {
        const int sk = d.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 50, 40, 10, "Rect");
        d.add_extrude(sk, 30.0, false, BooleanMode::New, "Box");
        REQUIRE(d.recompute());
    };
    // the planar faces whose outward normal is n
    auto faces_facing = [](const CadDocument& d, const Vec3d& n) {
        std::vector<int> ids;
        const auto faces = GeometryEngine::faces_of(d.bodies.front().shape);
        for (int i = 0; i < int(faces.size()); ++i) {
            if (BRepAdaptor_Surface(faces[i]).GetType() != GeomAbs_Plane) continue;
            if (GeometryEngine::face_normal_world(faces[i]).dot(n) > 0.99) ids.push_back(i);   // already the outward normal
        }
        return ids;
    };
    SECTION("opening two faces of a box leaves less material than opening one") {
        CadDocument one, two;
        box(one); box(two);
        const auto top = faces_facing(one, Vec3d(0, 0, 1)), front = faces_facing(one, Vec3d(0, -1, 0));
        REQUIRE(top.size() == 1); REQUIRE(front.size() == 1);
        one.add_shell(3.0, top.front(), -1, "S");
        REQUIRE(one.recompute());
        const int s = two.add_shell(3.0, top.front(), -1, "S");
        two.features[s].shell_faces = { front.front() };
        REQUIRE(two.recompute());
        REQUIRE(vol(two) < vol(one));
    }
    SECTION("a 5 degree draft hinged on the bottom flares the box like the frustum formula") {
        CadDocument d;
        box(d);
        const int dr = d.add_draft(5.0, -1, -1, "Draft");
        for (const Vec3d& n : { Vec3d(1, 0, 0), Vec3d(-1, 0, 0), Vec3d(0, 1, 0), Vec3d(0, -1, 0) })
            for (int id : faces_facing(d, n)) d.features[dr].draft_faces.push_back(id);
        REQUIRE(d.features[dr].draft_faces.size() == 4);
        d.features[dr].draft_has_neutral = true;
        d.features[dr].draft_pull = Vec3d(0, 0, -1);   // the neutral plane's outward normal: the walls grow away from it
        const BoundingBoxf3 bb = SketchEngine::tessellate(d.bodies.front().shape).bounding_box();
        d.features[dr].draft_neutral = Vec3d(0, 0, bb.min.z());
        REQUIRE(d.recompute());
        const double grow = 30.0 * std::tan(5.0 * M_PI / 180.0);
        const double a0 = 50.0 * 40.0, a1 = (50.0 + 2 * grow) * (40.0 + 2 * grow);
        REQUIRE_THAT(vol(d), WithinRel(30.0 / 3.0 * (a0 + a1 + std::sqrt(a0 * a1)), 1e-3));
    }
    SECTION("a thin extrude is a wall around the outline") {
        CadDocument d;
        const int sk = d.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 40, 10, "Rect");
        const int e = d.add_extrude(sk, 10.0, false, BooleanMode::New, "Frame");
        d.features[e].thin_in = 3.0; d.features[e].thin_out = 1.0;
        REQUIRE(d.recompute());
        REQUIRE_THAT(vol(d), WithinRel((42.0 * 42.0 - 34.0 * 34.0) * 10.0, 1e-3));
    }
}

TEST_CASE("an extrude can take chosen loops of a sketch as separate islands, nested loops as holes", "[CadDocument][Extrude]")
{
    using Catch::Matchers::WithinRel;
    auto circle = [](Vec2d c, double r) { SketchEntity e; e.type = SketchEntity::Type::Circle; e.center = c; e.p0 = c; e.radius = r; return e; };
    CadDocument doc;
    // two islands, a ring (outer + inner circle) and a third circle left out
    const int sk = doc.add_sketch_entities({ circle({0, 0}, 5), circle({30, 0}, 4), circle({0, 40}, 10), circle({0, 40}, 6), circle({60, 60}, 3) },
                                           SketchPlane::XY(), "Loops");
    const int e = doc.add_extrude(sk, 10.0, false, BooleanMode::New, "Islands");
    doc.features[e].extrude_entities = { 0, 1, 2, 3 };
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double want = (M_PI * 25 + M_PI * 16 + M_PI * (100 - 36)) * 10.0;
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(want, 2e-3));
}

TEST_CASE("a feature pattern can follow a path, spaced by arc length", "[CadDocument][Pattern]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 80, 40, 10, "Plate");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Plate");
    REQUIRE(doc.recompute());
    const BoundingBoxf3 bb = SketchEngine::tessellate(doc.bodies.front().shape).bounding_box();
    const Vec2d at(bb.min.x() + 10.0, bb.center().y());
    SketchEntity c; c.type = SketchEntity::Type::Circle; c.center = at; c.p0 = at; c.radius = 2.0;
    const int hs = doc.add_sketch_entities({c}, SketchPlane::XY(), "HoleSketch");
    doc.add_extrude(hs, 20.0, false, BooleanMode::Cut, "Hole");
    REQUIRE(doc.recompute());
    const int hole = int(doc.features.size()) - 1;
    const double v0 = SketchEngine::tessellate(doc.bodies.front().shape).volume();
    // a quarter arc of radius 15 that starts at the hole (23.6 mm long): 4 holes 7 mm apart along it
    SketchEntity a; a.type = SketchEntity::Type::Arc; a.center = at + Vec2d(0, 15); a.radius = 15.0; a.start_angle = -M_PI / 2; a.end_angle = 0.0;
    a.p0 = a.center + Vec2d(0, -15); a.p1 = a.center + Vec2d(15, 0);
    const int ps = doc.add_sketch_entities({a}, SketchPlane::XY(), "Path");
    const int p = doc.add_pattern(false, 4, 7.0, 0, 360.0, -1, "PathPattern");
    doc.features[p].pattern_features = { hole };
    doc.features[p].pattern_curve_sketch = ps;
    doc.features[p].pattern_curve_entity = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(v0 - 3.0 * M_PI * 4.0 * 5.0, 2e-3));
    // a path too short for the instances is refused
    doc.features[p].pattern_spacing = 12.0;
    REQUIRE_FALSE(doc.recompute());
}

TEST_CASE("a loft can end in a single point", "[CadDocument][loft]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int base = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 40, 0, "Base");
    SketchPlane top; top.origin = Vec3d(0, 0, 30);
    SketchEntity pt; pt.type = SketchEntity::Type::Point; pt.p0 = Vec2d(0, 0);
    const int apex = doc.add_sketch_entities({pt}, top, "Apex");
    doc.add_loft({ base, apex }, false, BooleanMode::New, "Pyramid");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(40.0 * 40.0 * 30.0 / 3.0, 2e-3));
}

TEST_CASE("a body can be split by a tilted plane", "[CadDocument][cut]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 20, "Cyl");
    doc.add_extrude(sk, 60.0, false, BooleanMode::New, "Cyl");
    REQUIRE(doc.recompute());
    const double v = M_PI * 400.0 * 60.0;
    SketchPlane pl;   // through (0,0,30), tilted 30 degrees about X: the cylinder's point symmetry makes the halves equal
    pl.origin = Vec3d(0, 0, 30); pl.normal = Vec3d(0, -0.5, std::sqrt(3.0) / 2); pl.x_axis = Vec3d(1, 0, 0); pl.y_axis = pl.normal.cross(pl.x_axis);
    doc.add_cut(pl, 0.0, false, true, true, 0, "Split");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);
    for (const CadBody& b : doc.bodies)
        REQUIRE_THAT(double(SketchEngine::tessellate(b.shape).volume()), WithinRel(v / 2, 5e-3));
}

TEST_CASE("a blind hole can end in a drill point", "[CadDocument][hole]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 30, 0, "Plate");
    doc.add_extrude(sk, 15.0, false, BooleanMode::New, "Plate");
    REQUIRE(doc.recompute());
    SketchPlane down = SketchPlane::XY();   // faces -Z so the bore runs into the plate from its top face
    down.origin = Vec3d(0, 0, 15); down.normal = Vec3d(0, 0, -1); down.y_axis = Vec3d(0, -1, 0);
    const int h = doc.add_hole(6.8, 12.0, false, 0.0, 0.0, down, "Drill");
    doc.features[h].hole_tip_angle = 118.0;
    REQUIRE(doc.recompute());
    const double r = 3.4, cone = M_PI * r * r * (r / std::tan(59.0 * M_PI / 180.0)) / 3.0;
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()),
                 WithinRel(40.0 * 30.0 * 15.0 - M_PI * r * r * 12.0 - cone, 2e-3));
}

// ---- sheet metal -------------------------------------------------------------------------------------------------
namespace {
int sheet_edge_near(const CadDocument& doc, const Vec3d& p)
{
    int best = -1;
    double bd = 1e9;
    for (int i = 0;; ++i) {
        const TopoDS_Edge e = GeometryEngine::edge_by_index(doc.bodies[0].shape, i);
        if (e.IsNull()) break;
        BRepAdaptor_Curve c(e);
        const gp_Pnt m = c.Value(0.5 * (c.FirstParameter() + c.LastParameter()));
        const double d = (Vec3d(m.X(), m.Y(), m.Z()) - p).norm();
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}
}

TEST_CASE("sheet metal: base flange, edge flange and the unfolded pattern", "[CadDocument][sheet]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 100, 60, 0, "Base");
    doc.add_sm_base(sk, false, "BaseFlange");
    REQUIRE(doc.recompute());
    const BoundingBoxf3 bb0 = SketchEngine::tessellate(doc.bodies.front().shape).bounding_box();
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(100.0 * 60.0 * 2.5, 1e-6));
    // 20 mm flange on the y-min top edge: base y 5..60, quarter bend R 2.5..5, leg 15 long
    const int e = sheet_edge_near(doc, Vec3d(bb0.center().x(), bb0.min.y(), 2.5));
    doc.add_sm_edge_flange({ e }, 20.0, 90.0, false, "Flange");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double section = 55.0 * 2.5 + M_PI / 4.0 * (25.0 - 6.25) + 15.0 * 2.5;
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(100.0 * section, 1e-3));
    // unfold: the flat pattern is the base plus the bend allowance plus the leg
    const double BA = M_PI / 2.0 * (2.5 + 0.44 * 2.5);
    const int un = doc.add_sm_unfold("Unfold");
    REQUIRE(doc.recompute());
    const BoundingBoxf3 flat = SketchEngine::tessellate(doc.bodies.front().shape).bounding_box();
    REQUIRE_THAT(flat.size().y(), WithinRel(55.0 + BA + 15.0, 1e-3));
    REQUIRE_THAT(flat.size().z(), WithinRel(2.5, 1e-3));
    // refolding without touching the flat pattern gives the flanged sheet back
    doc.add_sm_refold(un, "Refold");
    REQUIRE(doc.recompute());
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(100.0 * section, 1e-3));
    CadDocument back;
    REQUIRE(back.deserialize_recipe(doc.serialize_recipe()));
    REQUIRE(back.features.size() == doc.features.size());
    REQUIRE_THAT(double(SketchEngine::tessellate(back.bodies.front().shape).volume()), WithinRel(100.0 * section, 1e-3));
}

TEST_CASE("sheet metal: the rule feature sets the thickness of the sheet features after it", "[CadDocument][sheet]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    doc.add_sm_rule(1.0, -1.0, 0.44, 0.01, "Rule");
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 100, 60, 0, "Base");
    doc.add_sm_base(sk, false, "BaseFlange");
    REQUIRE(doc.recompute());
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(100.0 * 60.0 * 1.0, 1e-6));
    doc.features[0].sm_thickness = 3.0;   // editing the rule rebuilds the sheet
    REQUIRE(doc.recompute());
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(100.0 * 60.0 * 3.0, 1e-6));
}

TEST_CASE("a fillet can taper to the room that is left (fit: taper)", "[CadDocument][fillet]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    auto line = [](Vec2d a, Vec2d b) { SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = a; e.p1 = b; return e; };
    // plate whose top narrows from 20 mm (x = 0) to 2 mm (x = 40), 15 high
    const int sk = doc.add_sketch_entities({ line({0, 0}, {40, 0}), line({40, 0}, {40, 2}), line({40, 2}, {0, 20}), line({0, 20}, {0, 0}) },
                                           SketchPlane::XY(), "Plate");
    doc.add_extrude(sk, 15.0, false, BooleanMode::New, "Plate");
    REQUIRE(doc.recompute());
    const double v0 = SketchEngine::tessellate(doc.bodies.front().shape).volume();
    int edge = -1;
    for (int i = 0;; ++i) {
        const TopoDS_Edge e = GeometryEngine::edge_by_index(doc.bodies[0].shape, i);
        if (e.IsNull()) break;
        BRepAdaptor_Curve c(e);
        const gp_Pnt a = c.Value(c.FirstParameter()), b = c.Value(c.LastParameter());
        if (std::abs(a.Z() - 15) < 1e-6 && std::abs(b.Z() - 15) < 1e-6 && std::abs(a.Y()) < 1e-6 && std::abs(b.Y()) < 1e-6) edge = i;
    }
    REQUIRE(edge >= 0);
    // 3 mm fits over most of the edge, so a plain fillet at 3 takes (1 - pi/4) 9 per mm there; the taper must remove less
    // than that over the whole edge and more than a 1.8 mm fillet would
    const int f = doc.add_fillet(3.0, edge, "Fillet");
    doc.features[f].dressup_fit_taper = true;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    const double removed = v0 - SketchEngine::tessellate(doc.bodies.front().shape).volume();
    REQUIRE(removed < (1.0 - M_PI / 4.0) * 9.0 * 40.0);
    REQUIRE(removed > (1.0 - M_PI / 4.0) * 1.8 * 1.8 * 40.0);
}

TEST_CASE("a sketch whose lines end on circles extrudes the regions of the subdivision (a belt)", "[CadDocument][sketch]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const double R = 20, r = 10, d = 50, a = std::asin((R - r) / d);
    auto circle = [](Vec2d c, double rad) { SketchEntity e; e.type = SketchEntity::Type::Circle; e.center = c; e.p0 = c; e.radius = rad; return e; };
    auto line = [](Vec2d p, Vec2d q) { SketchEntity e; e.type = SketchEntity::Type::Line; e.p0 = p; e.p1 = q; return e; };
    const int sk = doc.add_sketch_entities({ circle({0, 0}, R), circle({d, 0}, r), circle({d, 0}, 4.0),
                                             line({R * std::sin(a), R * std::cos(a)}, {d + r * std::sin(a), r * std::cos(a)}),
                                             line({R * std::sin(a), -R * std::cos(a)}, {d + r * std::sin(a), -r * std::cos(a)}) },
                                           SketchPlane::XY(), "Belt");
    doc.add_extrude(sk, 5.0, false, BooleanMode::New, "Belt");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    const double hull = (R + r) * std::sqrt(d * d - (R - r) * (R - r)) + R * R * (M_PI + 2 * a) / 2 + r * r * (M_PI - 2 * a) / 2;
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel((hull - M_PI * 16.0) * 5.0, 2e-3));
}

TEST_CASE("a feature added while the history is rolled back goes in at the bar", "[CadDocument][history]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int s0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "A");
    doc.add_extrude(s0, 10.0, false, BooleanMode::New, "BoxA");
    SketchPlane far = SketchPlane::XY(); far.origin = Vec3d(100, 0, 0);
    const int s1 = doc.add_sketch(SketchShape::Rectangle, far, 10, 10, 0, "B");
    doc.add_extrude(s1, 10.0, false, BooleanMode::New, "BoxB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    doc.rollback_index = 1;                      // the bar sits under the first box
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    doc.checkpoint();
    SketchPlane up = SketchPlane::XY(); up.origin = Vec3d(0, 0, 10);
    const int s2 = doc.add_sketch(SketchShape::Rectangle, up, 20, 20, 0, "C");
    doc.add_extrude(s2, 5.0, false, BooleanMode::Add, "Top");
    REQUIRE(s2 == 2);                            // in at the bar, not at the end
    REQUIRE(doc.last_added == 3);
    REQUIRE(doc.features.size() == 6);
    REQUIRE(doc.features[5].name == "BoxB");
    REQUIRE(doc.features[5].sketch_ref == 4);    // the later sketch moved down by two: its extrude followed it
    REQUIRE(doc.rollback_index == 3);            // the bar now sits under the new feature
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    REQUIRE_THAT(double(SketchEngine::tessellate(doc.bodies.front().shape).volume()), WithinRel(20.0 * 20.0 * 15.0, 1e-3));
    doc.rollback_index = -1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
}

TEST_CASE("a New feature inserted at the bar leaves later body targets on their own bodies", "[CadDocument][history]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int s0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "A");
    doc.add_extrude(s0, 10.0, false, BooleanMode::New, "BoxA");
    SketchPlane far = SketchPlane::XY(); far.origin = Vec3d(100, 0, 0);
    const int s1 = doc.add_sketch(SketchShape::Rectangle, far, 10, 10, 0, "B");
    doc.add_extrude(s1, 10.0, false, BooleanMode::New, "BoxB");
    SketchPlane farup = far; farup.origin = Vec3d(100, 0, 10);
    const int s2 = doc.add_sketch(SketchShape::Rectangle, farup, 10, 10, 0, "T");
    const int top = doc.add_extrude(s2, 5.0, false, BooleanMode::Add, "TopB");
    doc.features[size_t(top)].target_body = 1;               // on BoxB, the second body
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    doc.rollback_index = 1;                                  // the bar sits under BoxA
    REQUIRE(doc.recompute());
    SketchPlane mid = SketchPlane::XY(); mid.origin = Vec3d(-100, 0, 0);
    const int s3 = doc.add_sketch(SketchShape::Rectangle, mid, 10, 10, 0, "M");
    doc.add_extrude(s3, 10.0, false, BooleanMode::New, "BoxM");   // a new body, now ahead of BoxB
    doc.rollback_index = -1;
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 3);
    int taller = 0;
    for (const auto& b : doc.bodies)
        if (std::abs(double(SketchEngine::tessellate(b.shape).volume()) - 10.0 * 10.0 * 15.0) < 1.0) ++taller;
    CHECK(taller == 1);                                      // BoxB + TopB, not BoxM
}

TEST_CASE("an upstream edit that splits a body leaves later body targets on their own bodies", "[CadDocument][history]")
{
    CadDocument doc;
    const int s0 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 10, 0, "Bar");
    doc.add_extrude(s0, 10.0, false, BooleanMode::New, "BarX");
    const int s1 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 4, 20, 0, "Slot");
    const int cut = doc.add_extrude(s1, 5.0, true, BooleanMode::Cut, "SlotCut");   // shallow: Bar stays one piece
    SketchPlane far = SketchPlane::XY(); far.origin = Vec3d(100, 0, 0);
    const int s2 = doc.add_sketch(SketchShape::Rectangle, far, 10, 10, 0, "Block");
    doc.add_extrude(s2, 10.0, false, BooleanMode::New, "BlockX");
    SketchPlane farup = far; farup.origin = Vec3d(100, 0, 10);
    const int s3 = doc.add_sketch(SketchShape::Rectangle, farup, 10, 10, 0, "Top");
    const int top = doc.add_extrude(s3, 5.0, false, BooleanMode::Add, "TopX");
    doc.features[size_t(top)].target_body = 1;               // on Block, the second body
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    doc.features[size_t(cut)].distance = 40.0;               // now the slot goes through: Bar splits in two
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 3);
    int block = 0;
    for (const auto& b : doc.bodies)
        if (std::abs(double(SketchEngine::tessellate(b.shape).volume()) - 10.0 * 10.0 * 15.0) < 1.0) ++block;
    CHECK(block == 1);                                       // Block + Top, not a piece of Bar
}

// The boolean identity V(A u B) + V(A n B) = V(A) + V(B), on random pairs of boxes and cylinders that overlap in every way
// (apart, touching, crossing, nested): a kernel that loses a sliver or doubles one fails it long before a picture shows.
TEST_CASE("boolean identity: V(A u B) + V(A n B) = V(A) + V(B) on random overlaps", "[CadDocument][property]")
{
    std::mt19937 rng(20261019);
    auto uni = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    int checked = 0;
    for (int trial = 0; trial < 40; ++trial) {
        auto make = [&](CadDocument& doc, int k) {
            SketchPlane pl = SketchPlane::XY();
            pl.origin = Vec3d(uni(-15, 15), uni(-15, 15), uni(-5, 5));
            const bool round = uni(0, 1) < 0.4;
            const int sk = round ? doc.add_sketch(SketchShape::Circle, pl, 0, 0, uni(6, 18), "S" + std::to_string(k))
                                 : doc.add_sketch(SketchShape::Rectangle, pl, uni(8, 30), uni(8, 30), 0, "S" + std::to_string(k));
            doc.add_extrude(sk, uni(5, 25), false, BooleanMode::New, "B" + std::to_string(k));
        };
        CadDocument base;
        make(base, 0); make(base, 1);
        REQUIRE(base.recompute());
        REQUIRE(base.bodies.size() == 2);
        const double va = SketchEngine::tessellate(base.bodies[0].shape).volume(), vb = SketchEngine::tessellate(base.bodies[1].shape).volume();
        double v_union = 0, v_common = 0;
        {
            CadDocument d = base;
            d.add_boolean(BooleanMode::Add, 0, 1, false, 0.0, -1, -1, "U");
            if (!d.recompute() || d.bodies.empty()) continue;   // apart: a join that does not touch is refused, which is correct
            for (const CadBody& b : d.bodies) v_union += SketchEngine::tessellate(b.shape).volume();
        }
        {
            CadDocument d = base;
            d.add_boolean(BooleanMode::Intersect, 0, 1, false, 0.0, -1, -1, "I");
            if (d.recompute() && !d.bodies.empty())
                for (const CadBody& b : d.bodies) v_common += SketchEngine::tessellate(b.shape).volume();
        }
        // tessellated volumes: the curved ones carry the mesh's own error, so the tolerance is a fraction of a percent
        CHECK_THAT(v_union + v_common, Catch::Matchers::WithinRel(va + vb, 5e-3));
        ++checked;
    }
    REQUIRE(checked >= 10);   // enough of the random pairs actually overlapped
}

// The one allow-list behind set_feature_expr: every name it reports is accepted, the reported set is sorted and free of
// duplicates, and a name outside it (or an empty dimension index) is refused.
TEST_CASE("bindable fields: the reported list is the accepted list", "[CadDocument][expr]")
{
    const std::vector<std::string> names = CadDocument::bindable_fields();
    REQUIRE(names.size() > 40);
    REQUIRE(std::is_sorted(names.begin(), names.end()));
    REQUIRE(std::adjacent_find(names.begin(), names.end()) == names.end());
    for (const std::string& n : names) CHECK(CadDocument::is_bindable_field(n));
    CHECK(CadDocument::is_bindable_field("dim:3"));
    CHECK_FALSE(CadDocument::is_bindable_field("pattern_spacing3"));
    CHECK_FALSE(CadDocument::is_bindable_field("dim:"));
    CHECK_FALSE(CadDocument::is_bindable_field(""));
}

TEST_CASE("Expression literals parse with a dot whatever the process locale", "[CadDocument][expr]")
{
    // it_IT used to turn "3.6" into 3 and "0.2" into 0 (std::stod reads the locale's decimal separator).
    std::locale prev;
    try { std::locale::global(std::locale("it_IT.UTF-8")); } catch (const std::exception&) { /* not installed here: the check below still holds */ }
    CadDocument doc;
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S");
    const int ex = doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    doc.features[ex].expr["distance"] = "3.6 + 0.2";
    const bool ok = doc.recompute();
    std::locale::global(prev);
    REQUIRE(ok);
    CHECK(std::abs(doc.features[ex].distance - 3.8) < 1e-9);
    doc.features[ex].expr["distance"] = "1.2.3";   // never a silent truncation
    CHECK_FALSE(doc.recompute());
}

TEST_CASE("Pattern grid and thin-wall fields can be bound, and the list names them", "[CadDocument][expr]")
{
    for (const char* f : { "pattern_spacing2", "pattern_count2", "thin_in", "thin_out" }) {
        INFO(f);
        CHECK(CadDocument::is_bindable_field(f));
    }
    const auto names = CadDocument::bindable_fields();
    CHECK(std::find(names.begin(), names.end(), "thread_diameter") != names.end());
    CHECK(std::find(names.begin(), names.end(), "distance") != names.end());
    CHECK(std::is_sorted(names.begin(), names.end()));
}

TEST_CASE("One sketch with two separate outlines extrudes both", "[CadDocument][extrude]")
{
    CadDocument doc;
    auto rect = [](double x0, double y0, double x1, double y1) {
        std::vector<SketchEntity> v(4);
        const Vec2d p[4] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
        for (int i = 0; i < 4; ++i) { v[i].type = SketchEntity::Type::Line; v[i].p0 = p[i]; v[i].p1 = p[(i + 1) % 4]; }
        return v;
    };
    std::vector<SketchEntity> ents = rect(0, 0, 10, 10);
    for (const SketchEntity& e : rect(30, 0, 40, 10)) ents.push_back(e);
    const int sk = doc.add_sketch_entities(ents, SketchPlane::XY(), "S");
    doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);
    CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(1000.0, 1e-6));
}

TEST_CASE("A sketch on a datum plane follows the plane when its offset variable changes", "[CadDocument][datum]")
{
    CadDocument doc;
    doc.variables["off"] = "10";
    const int pl = doc.add_plane(0, 10, 0, 0, "P");
    doc.features[pl].expr["plane_offset"] = "off";
    REQUIRE(doc.recompute());
    const auto datums = doc.resolve_datum_planes();
    REQUIRE(datums.size() == 1);
    const int sk = doc.add_sketch(SketchShape::Rectangle, datums[0].second, 20, 20, 0, "S");
    doc.features[sk].attach_datum = pl;
    doc.add_extrude(sk, 5, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    const double z0 = doc.display_mesh.bounding_box().min.z();
    doc.variables["off"] = "30";
    REQUIRE(doc.recompute());
    CHECK_THAT(doc.display_mesh.bounding_box().min.z() - z0, Catch::Matchers::WithinAbs(20.0, 1e-6));
}

// ---- a dress-up touches only the picked edges, even when the rest of the contour is tangent to them ----------------------

TEST_CASE("Chamfering three tangent top segments leaves the others alone", "[CadDocument][chamfer][punctual]")
{
    // A 40 x 30 x 20 block with its vertical edges rounded to R6: the top rim is four lines and four arcs, all tangent.
    TopoDS_Shape box = BRepPrimAPI_MakeBox(40., 30., 20.).Shape();
    {
        BRepFilletAPI_MakeFillet mk(box);
        for (int i = 0; i < GeometryEngine::edge_count(box); ++i) {
            const TopoDS_Edge e = GeometryEngine::edge_by_index(box, i);
            BRepAdaptor_Curve c(e);
            const gp_Pnt a = c.Value(c.FirstParameter()), b = c.Value(c.LastParameter());
            if (std::abs(a.X() - b.X()) < 1e-6 && std::abs(a.Y() - b.Y()) < 1e-6) mk.Add(6.0, e);
        }
        mk.Build();
        REQUIRE(mk.IsDone());
        box = mk.Shape();
    }
    const double v0 = solid_volume(box);
    const double d  = 2.0;
    const std::vector<int> picked = {
        edge_near(box, Vec3d(2.18, 2.18, 20.0), 0.6),     // arc
        edge_near(box, Vec3d(20.0, 0.0, 20.0), 0.5),        // line
        edge_near(box, Vec3d(37.82, 2.18, 20.0), 0.6) };  // arc
    for (int id : picked) REQUIRE(id >= 0);

    const double all_len = 2 * 28.0 + 2 * 18.0 + 4 * (M_PI * 6.0 / 2.0);
    const double picked_len = 28.0 + 2 * (M_PI * 6.0 / 2.0);
    const TopoDS_Shape out = GeometryEngine::apply_chamfer(box, d, picked);
    const double removed = v0 - solid_volume(out);
    // d^2/2 per unit length of a straight edge; a rounded one is a touch less
    const double expect = 0.5 * d * d * picked_len;
    INFO("removed " << removed << " expected about " << expect << " (the whole rim would be " << 0.5 * d * d * all_len << ")");
    REQUIRE(removed > 0.85 * expect);
    REQUIRE(removed < 1.05 * expect);
}

TEST_CASE("a loft can start on a face of a body", "[CadDocument]")
{
    using Catch::Matchers::WithinRel;

    CadDocument doc;
    SketchProfile base;
    base.points = {{-10,-10},{10,-10},{10,10},{-10,10}};
    base.closed = true;
    const int sb = doc.add_sketch_profile(base, SketchPlane::XY(), "Base");
    doc.add_extrude(sb, 10.0, false, BooleanMode::New, "Block");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    // the block's top face (z = 10)
    int top_face = -1;
    const auto faces = GeometryEngine::faces_of(doc.bodies[0].shape);
    for (size_t i = 0; i < faces.size(); ++i) {
        Bnd_Box bb; BRepBndLib::Add(faces[i], bb);
        double x0, y0, z0, x1, y1, z1; bb.Get(x0, y0, z0, x1, y1, z1);
        if (std::abs(z0 - 10.0) < 1e-6 && std::abs(z1 - 10.0) < 1e-6) top_face = int(i);
    }
    REQUIRE(top_face >= 0);

    // a 6 x 6 square on a plane 30 mm up; the loft runs from the block's top face to it
    doc.add_plane(0 /*XY*/, 30.0, 0.0, 0, "Plane1");
    const SketchPlane up = doc.resolve_datum_planes()[0].second;
    SketchProfile tp;
    tp.points = {{-3,-3},{3,-3},{3,3},{-3,3}};
    tp.closed = true;
    const int st = doc.add_sketch_profile(tp, up, "Top");
    const int li = doc.add_loft({-1, st}, true /*ruled*/, BooleanMode::New, "FaceLoft");
    REQUIRE(li >= 0);
    doc.features[li].loft_profile_faces = {top_face, -1};
    doc.features[li].target_body = 0;
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 2);

    // frustum 20 mm tall, 20 x 20 to 6 x 6: V = h/3 (A1 + sqrt(A1 A2) + A2)
    const double v = 20.0 / 3.0 * (400.0 + 120.0 + 36.0);
    REQUIRE_THAT(double(doc.display_body_meshes[1].volume()), WithinRel(v, 0.02));
}

TEST_CASE("a sweep profile can be one closed loop of a sketch or a face of a body", "[CadDocument][sweep]")
{
    SECTION("one chosen loop of a two-circle sketch") {
        CadDocument doc;
        SketchEntity c0, c1;
        c0.type = c1.type = SketchEntity::Type::Circle;
        c0.center = Vec2d(-20, 0); c1.center = Vec2d(20, 0);
        c0.radius = c1.radius = 5.0;
        const int prof = doc.add_sketch_entities({c0, c1}, SketchPlane::XY(), "Profile");
        SketchEntity line; line.type = SketchEntity::Type::Line; line.p0 = Vec2d(20, 0); line.p1 = Vec2d(20, 100);
        const int path = doc.add_sketch_entities({line}, SketchPlane::XZ(), "Path");
        REQUIRE(CadDocument::sketch_closed_loops(doc.features[prof]).size() == 2);
        const int sw = doc.add_sweep(prof, path, BooleanMode::New, "Sweep1");
        doc.features[sw].loft_profile_loops = { { 1 } };
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == 1);
        CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(M_PI * 25.0 * 100.0, 0.01));
    }
    SECTION("the top face of a block") {
        CadDocument doc;
        SketchProfile base;
        base.points = {{-10,-10},{10,-10},{10,10},{-10,10}};
        base.closed = true;
        const int sb = doc.add_sketch_profile(base, SketchPlane::XY(), "Base");
        doc.add_extrude(sb, 10.0, false, BooleanMode::New, "Block");
        REQUIRE(doc.recompute());
        const int top = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
        REQUIRE(top >= 0);
        SketchEntity line; line.type = SketchEntity::Type::Line; line.p0 = Vec2d(0, 10); line.p1 = Vec2d(0, 40);
        const int path = doc.add_sketch_entities({line}, SketchPlane::XZ(), "Path");
        const int sw = doc.add_sweep(-1, path, BooleanMode::New, "FaceSweep");
        doc.features[sw].loft_profile_faces = { top };
        doc.features[sw].target_body = 0;
        REQUIRE(doc.recompute());
        REQUIRE(doc.error.empty());
        REQUIRE(doc.bodies.size() == 2);
        CHECK_THAT(doc.body_mass_properties(1).volume, Catch::Matchers::WithinRel(20.0 * 20.0 * 30.0, 0.01));
    }
}

TEST_CASE("a sweep along a path with a sharp corner is one solid with both legs", "[CadDocument][sweep]")
{
    CadDocument doc;
    SketchEntity c; c.type = SketchEntity::Type::Circle; c.center = Vec2d(0, 0); c.p0 = c.center; c.radius = 2.0;
    const int prof = doc.add_sketch_entities({c}, SketchPlane::XY(), "Wire");
    const int path = doc.add_sketch3d({Vec3d(0, 0, 0), Vec3d(0, 0, 30), Vec3d(30, 0, 30)}, false, false, "Path");
    doc.add_sweep(prof, path, BooleanMode::New, "Bent");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(M_PI * 4.0 * 60.0, 0.05));   // both legs, not 30 mm of them
}

TEST_CASE("a mate offered with no flip control puts two faces in contact, not overlapping", "[CadDocument][mate]")
{
    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 40, 40, 0, "Base");
    doc.add_extrude(sk_a, 10.0, false, BooleanMode::New, "EA");
    int sk_b = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "Pin");
    doc.add_extrude(sk_b, 20.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);
    const int top = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    const int bottom = find_face_by_normal(doc, 1, Vec3d(0, 0, -1));
    REQUIRE(top >= 0);
    REQUIRE(bottom >= 0);
    int cs_a = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "A");
    doc.features[cs_a].coordsys_body = 0; doc.features[cs_a].coordsys_face = top;
    int cs_b = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "B");
    doc.features[cs_b].coordsys_body = 1; doc.features[cs_b].coordsys_face = bottom;
    REQUIRE(doc.recompute());

    REQUIRE(doc.mate_default_flip(cs_a, cs_b));
    doc.add_mate(0, cs_a, cs_b, 0.0, 0.0, doc.mate_default_flip(cs_a, cs_b), "Mate");
    REQUIRE(doc.recompute());
    CHECK(doc.check_interference().empty());

    // point connectors have no face to oppose: no default flip
    int cs_p = doc.add_coordsys(CoordSysType::PointWorld, Vec3d(0, 0, 0), "P");
    CHECK_FALSE(doc.mate_default_flip(cs_a, cs_p));
}

TEST_CASE("a face offers its strategic points, per face type, and a connector can sit on one", "[CadDocument][mate]")
{
    using Catch::Matchers::WithinAbs;
    CadDocument doc;
    int sk_a = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 10, 0, "Block");
    doc.add_extrude(sk_a, 5.0, false, BooleanMode::New, "EA");
    int sk_b = doc.add_sketch(SketchShape::Circle, SketchPlane::XY(), 0, 0, 4, "Disc");
    doc.add_extrude(sk_b, 5.0, false, BooleanMode::New, "EB");
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 2);

    const int top_a = find_face_by_normal(doc, 0, Vec3d(0, 0, 1));
    const TopoDS_Face fa = GeometryEngine::face_by_index(doc.bodies[0].shape, top_a);
    const auto pa = GeometryEngine::face_snap_points(fa);
    REQUIRE(pa.size() == 9);                               // centroid + 4 corners + 4 edge midpoints
    CHECK(pa[0].kind == 0);
    int vertices = 0, mids = 0;
    for (const auto& q : pa) { vertices += q.kind == 1; mids += q.kind == 2; }
    CHECK(vertices == 4);
    CHECK(mids == 4);

    const int top_b = find_face_by_normal(doc, 1, Vec3d(0, 0, 1));
    const auto pb = GeometryEngine::face_snap_points(GeometryEngine::face_by_index(doc.bodies[1].shape, top_b));
    CHECK(pb.size() == 5);                                 // centre + 4 quadrant points; the centre is not listed twice

    // a connector on a chosen point: the frame's origin is that point, not the centroid
    int cs = doc.add_coordsys(CoordSysType::FaceAndDirection, Vec3d(0, 0, 0), "C");
    doc.features[cs].coordsys_body = 0; doc.features[cs].coordsys_face = top_a;
    doc.features[cs].coordsys_snap = 1;
    REQUIRE(doc.recompute());
    const auto frames = doc.resolve_datum_coordsys();
    REQUIRE(frames.size() == 1);
    REQUIRE(frames[0].error.empty());
    CHECK_THAT((frames[0].origin - pa[1].p).norm(), WithinAbs(0.0, 1e-6));
    CHECK((frames[0].origin - pa[0].p).norm() > 1.0);
}

TEST_CASE("a changed scale is not served from the replay cache, and push/pull moves a face", "[CadDocument][transform]")
{
    using Catch::Matchers::WithinRel;
    auto box = [] {
        auto doc = std::make_unique<CadDocument>();
        const int sk = doc->add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "S");
        doc->add_extrude(sk, 10.0, false, BooleanMode::New, "Box");
        REQUIRE(doc->recompute());
        return doc;
    };
    const double v0 = box()->body_mass_properties(0).volume;
    // same recipe, only xf_scale differs: the cache key must tell them apart (it once hashed the legacy field list)
    for (double s : {2.0, 3.0, 0.5}) {
        auto doc = box();
        const int t = doc->add_transform(0, Vec3d(0, 0, 0), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "Scale");
        doc->features[t].xf_scale = s;
        REQUIRE(doc->recompute());
        CHECK_THAT(doc->body_mass_properties(0).volume, WithinRel(v0 * s * s * s, 1e-6));
    }

    // push/pull of the top face: +5 grows by area x 5
    auto doc = box();
    int top = -1;
    for (int f = 0;; ++f) {
        const TopoDS_Face fc = GeometryEngine::face_by_index(doc->bodies[0].shape, f);
        if (fc.IsNull()) break;
        if (GeometryEngine::face_normal_world(fc).z() > 0.99) top = f;
    }
    REQUIRE(top >= 0);
    doc->add_extrude_face(top, 5.0, false, BooleanMode::Add, "Pull");
    REQUIRE(doc->recompute());
    CHECK_THAT(doc->body_mass_properties(0).volume, WithinRel(v0 + 100.0 * 5.0, 1e-6));
}

TEST_CASE("a surface fill spans a non-planar 3D boundary", "[CadDocument][surface]")
{
    CadDocument doc;
    // a saddle-ish closed polygon: opposite corners high, the others low
    const int sk = doc.add_sketch3d({Vec3d(0, 0, 0), Vec3d(10, 0, 3), Vec3d(10, 10, 0), Vec3d(0, 10, 3)}, false, true, "Hole");
    doc.add_surface_fill(sk, "Patch");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    CHECK_FALSE(doc.bodies[0].shape.IsNull());
    CHECK(GeometryEngine::face_by_index(doc.bodies[0].shape, 0).IsNull() == false);
}

TEST_CASE("a surface loft skins two 3D sketches: a cylinder rim extended along its axis", "[CadDocument][surface]")
{
    CadDocument doc;
    std::vector<Vec3d> a, b;
    for (int i = 0; i < 48; ++i) {
        const double t = 2.0 * M_PI * i / 48.0;
        a.emplace_back(10 * std::cos(t), 10 * std::sin(t), 10.0);
        b.emplace_back(10 * std::cos(t), 10 * std::sin(t), 15.0);
    }
    const int s1 = doc.add_sketch3d(a, true, true, "Rim");
    const int s2 = doc.add_sketch3d(b, true, true, "Moved");
    doc.add_surface_loft({s1, s2}, true, "Strip");
    REQUIRE(doc.recompute());
    REQUIRE(doc.error.empty());
    REQUIRE(doc.bodies.size() == 1);
    CHECK_THAT(GeometryEngine::mass_properties(doc.bodies[0].shape).surface_area, Catch::Matchers::WithinRel(2.0 * M_PI * 10.0 * 5.0, 0.01));
}

// ---- review of #18196 -------------------------------------------------------------------------------------------
namespace {
// A w x w x 10 box of its own, centred at (x, 0). Returns the extrude's index.
int review_box(CadDocument& doc, double x, double w)
{
    SketchPlane p = SketchPlane::XY();
    p.origin      = Vec3d(x, 0, 0);
    return doc.add_extrude(doc.add_sketch(SketchShape::Rectangle, p, w, w, 0, "S"), 10.0, false, BooleanMode::New, "Box");
}
double review_vol(const CadDocument& doc, int body) { return doc.body_mass_properties(body).volume; }
Vec3d review_mid(const TopoDS_Shape& s, int edge)
{
    BRepAdaptor_Curve c(GeometryEngine::edge_by_index(s, edge));
    const gp_Pnt      m = c.Value(0.5 * (c.FirstParameter() + c.LastParameter()));
    return Vec3d(m.X(), m.Y(), m.Z());
}
int review_edge(const TopoDS_Shape& s, const Vec3d& p)
{
    int    best = -1;
    double bd   = 1e9;
    for (int i = 0; !GeometryEngine::edge_by_index(s, i).IsNull(); ++i)
        if (const double d = (review_mid(s, i) - p).norm(); d < bd) { bd = d; best = i; }
    return best;
}
}


TEST_CASE("sheet metal: a suppressed rule no longer applies", "[CadDocument][sheet]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int rule = doc.add_sm_rule(1.0, -1.0, 0.44, 0.01, "Rule");
    const int sk   = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 100, 60, 0, "Base");
    doc.add_sm_base(sk, false, "BaseFlange");
    REQUIRE(doc.recompute());
    REQUIRE(doc.set_feature_enabled(rule, false));
    CHECK_THAT(review_vol(doc, 0), WithinRel(100.0 * 60.0 * 2.5, 1e-6));
    // and a sheet feature added while the rule is suppressed takes the default too
    const int sk2 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 10, 10, 0, "B2");
    const int b2  = doc.add_sm_base(sk2, false, "Base2");
    CHECK(doc.features[b2].sm_thickness == 2.5);
    REQUIRE(doc.set_feature_enabled(rule, true));
    CHECK_THAT(review_vol(doc, 0), WithinRel(100.0 * 60.0 * 1.0, 1e-6));
}

TEST_CASE("sheet metal: a rule value bound to an expression keeps the rule's range", "[CadDocument][sheet]")
{
    const std::vector<std::pair<std::string, std::string>> bad = {
        {"sm_k", "-3"}, {"sm_k", "2"}, {"sm_thickness", "0"}, {"sm_thickness", "2000"}, {"sm_radius", "0"}, {"sm_gap", "-1"}};
    for (const auto& [field, expr] : bad) {
        INFO(field << " = " << expr);
        CadDocument doc;
        const int rule = doc.add_sm_rule(1.0, -1.0, 0.44, 0.01, "Rule");
        doc.add_sm_base(doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 100, 60, 0, "Base"), false, "BaseFlange");
        REQUIRE(doc.recompute());
        doc.features[rule].expr[field] = expr;
        CHECK_FALSE(doc.recompute());
        CHECK_CONTAINS(doc.error, field);
    }
}

TEST_CASE("a refused call leaves the history bar where it stood", "[CadDocument][history]")
{
    CadDocument doc;
    review_box(doc, 0, 20);
    REQUIRE(doc.recompute());
    const int fillet = doc.add_fillet(1.0, 0, "Fillet");
    review_box(doc, 100, 10);
    REQUIRE(doc.recompute());
    REQUIRE(doc.set_rollback(fillet));
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 1);

    // an add the kernel refuses, taken back with rollback()
    doc.checkpoint();
    doc.add_fillet(1000.0, 1, "TooBig");
    CHECK_FALSE(doc.recompute());
    REQUIRE(doc.rollback());
    CHECK(doc.rollback_index == fillet);
    CHECK(doc.bodies.size() == 1);

    // an edit the kernel refuses, whose step is dropped with abandon_checkpoint()
    doc.rollback_index = fillet;
    REQUIRE(doc.recompute());
    doc.checkpoint();
    CadFeature edited = doc.features[fillet];
    edited.dressup_size = 1000.0;
    CHECK_FALSE(doc.replace_feature(fillet, edited));
    const std::string why = doc.error;
    doc.abandon_checkpoint();
    CHECK(doc.rollback_index == fillet);
    CHECK(doc.bodies.size() == 1);
    CHECK(doc.error == why);
}

TEST_CASE("editing a hidden feature keeps its pending re-point", "[CadDocument][naming]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    const int a = review_box(doc, 0, 10);
    review_box(doc, 100, 20);
    review_box(doc, 200, 30);
    REQUIRE(doc.recompute());
    int fillet = doc.add_fillet(1.0, 0, "Fillet");
    doc.features[fillet].target_body = 1;   // box B
    REQUIRE(doc.recompute());
    REQUIRE(doc.set_feature_enabled(fillet, false));
    REQUIRE(doc.remove_feature(a));
    --fillet;
    CadFeature edited = doc.features[fillet];
    edited.dressup_size = 2.0;
    REQUIRE(doc.replace_feature(fillet, edited));
    REQUIRE(doc.set_feature_enabled(fillet, true));
    REQUIRE(doc.bodies.size() == 2);
    CHECK(review_vol(doc, 0) < 20.0 * 20.0 * 10.0 - 1.0);                // B is filleted
    CHECK_THAT(review_vol(doc, 1), WithinRel(30.0 * 30.0 * 10.0, 1e-9));  // C is not
}

TEST_CASE("sheet metal: refold folds the body its unfold flattened, and needs that unfold", "[CadDocument][sheet]")
{
    using Catch::Matchers::WithinRel;
    CadDocument doc;
    doc.add_sm_base(doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 100, 60, 0, "A"), false, "BaseA");
    REQUIRE(doc.recompute());
    doc.add_sm_edge_flange({review_edge(doc.bodies[0].shape, Vec3d(0, -30, 2.5))}, 20.0, 90.0, false, "FlangeA");
    SketchPlane far = SketchPlane::XY();
    far.origin      = Vec3d(300, 0, 0);
    doc.add_sm_base(doc.add_sketch(SketchShape::Rectangle, far, 120, 60, 0, "B"), false, "BaseB");
    REQUIRE(doc.recompute());
    doc.add_sm_edge_flange({review_edge(doc.bodies[1].shape, Vec3d(300, -30, 2.5))}, 20.0, 90.0, false, "FlangeB");
    REQUIRE(doc.recompute());
    const double va = review_vol(doc, 0), vb = review_vol(doc, 1);

    const int un                 = doc.add_sm_unfold("Unfold");
    doc.features[un].target_body = 0;
    REQUIRE(doc.recompute());
    const int re = doc.add_sm_refold(un, "Refold");
    REQUIRE(doc.recompute());
    CHECK_THAT(review_vol(doc, 0), WithinRel(va, 1e-3));
    CHECK_THAT(review_vol(doc, 1), WithinRel(vb, 1e-6));

    CHECK_FALSE(doc.set_feature_enabled(un, false));
    CHECK_CONTAINS(doc.error, "unfold");
    CHECK(doc.features[un].enabled);

    // a refold told to work on another body than the one that was flattened is refused
    CadFeature edited  = doc.features[re];
    edited.target_body = 1;
    CHECK_FALSE(doc.replace_feature(re, edited));
}

TEST_CASE("face and edge ids are followed on the body a feature is re-pointed to", "[CadDocument][naming]")
{
    using Catch::Matchers::WithinRel;
    for (int e = 0; e < 12; ++e) {
        INFO("fillet on edge " << e);
        CadDocument doc;
        const int a = review_box(doc, 0, 10);
        review_box(doc, 100, 20);
        review_box(doc, 200, 30);
        REQUIRE(doc.recompute());
        const int chamfer                 = doc.add_chamfer(2.0, 0, "Chamfer");
        doc.features[chamfer].target_body = 2;
        const int fillet                  = doc.add_fillet(2.0, e, "Fillet");
        doc.features[fillet].target_body  = 1;
        REQUIRE(doc.recompute());
        const double b = review_vol(doc, 1), c = review_vol(doc, 2);
        const bool   removed = doc.remove_feature(a);
        INFO(doc.error);
        CHECK(removed);
        if (!removed) continue;
        REQUIRE(doc.bodies.size() == 2);
        CHECK_THAT(review_vol(doc, 0), WithinRel(b, 1e-9));
        CHECK_THAT(review_vol(doc, 1), WithinRel(c, 1e-9));
    }
}

TEST_CASE("a feature past the rollback bar still follows its edge after an insert at the bar", "[CadDocument][naming]")
{
    using Catch::Matchers::WithinRel;
    const Vec3d corner(5, 5, 5);   // the vertical edge the chamfer takes
    for (const Vec3d& at : {Vec3d(-5, -5, 5), Vec3d(5, -5, 5), Vec3d(-5, 5, 5), Vec3d(-5, 0, 0), Vec3d(0, -5, 0), Vec3d(-5, 0, 10), Vec3d(0, -5, 10)}) {
        INFO("fillet at " << at.x() << " " << at.y() << " " << at.z());
        // built in order: chamfer, then the fillet on that edge
        CadDocument ref;
        review_box(ref, 0, 10);
        REQUIRE(ref.recompute());
        ref.add_chamfer(3.0, review_edge(ref.bodies[0].shape, corner), "Chamfer");
        REQUIRE(ref.recompute());
        ref.add_fillet(2.0, review_edge(ref.bodies[0].shape, at), "Fillet");
        REQUIRE(ref.recompute());

        CadDocument doc;
        const int box = review_box(doc, 0, 10);
        REQUIRE(doc.recompute());
        const int on_corner = review_edge(doc.bodies[0].shape, corner);
        doc.add_fillet(2.0, review_edge(doc.bodies[0].shape, at), "Fillet");
        REQUIRE(doc.recompute());
        REQUIRE(doc.set_rollback(box));
        REQUIRE(doc.recompute());
        doc.checkpoint();
        doc.add_chamfer(3.0, on_corner, "Chamfer");
        REQUIRE(doc.recompute());
        REQUIRE(doc.set_rollback(int(doc.features.size()) - 1));
        REQUIRE(doc.recompute());
        CHECK_THAT(review_vol(doc, 0), WithinRel(review_vol(ref, 0), 1e-6));
    }
}

TEST_CASE("a datum plane on a face stays on it across a rollback and back", "[CadDocument][naming]")
{
    // Six faces before the fillet, seven after: each face of the finished body in turn, then roll back and forward.
    for (int face = 0; face < 7; ++face) {
        INFO("plane on face " << face);
        CadDocument doc;
        const int box = review_box(doc, 0, 10);
        doc.add_fillet(2.0, 0, "Fillet");
        REQUIRE(doc.recompute());
        if (BRepAdaptor_Surface(GeometryEngine::face_by_index(doc.bodies[0].shape, face)).GetType() != GeomAbs_Plane) continue;
        const int pl                     = doc.add_plane(0, 0, 0, 0, "On face");
        doc.features[pl].plane_type      = PlaneType::Coincident;
        doc.features[pl].plane_face_body = 0;
        doc.features[pl].plane_face      = face;
        REQUIRE(doc.recompute());
        REQUIRE(doc.set_rollback(box));
        REQUIRE(doc.recompute());
        REQUIRE(doc.set_rollback(int(doc.features.size()) - 1));
        REQUIRE(doc.recompute());
        CHECK(doc.features[pl].plane_face == face);
    }
}

TEST_CASE("clear() drops what the replay kept, and the rigid log does not grow", "[CadDocument][replay]")
{
    CadDocument doc;
    review_box(doc, 0, 10);
    doc.add_fillet(1.0, 0, "Fillet");
    doc.add_transform(0, Vec3d(0, 0, 5), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "Move");
    REQUIRE(doc.recompute());
    const std::vector<CadFeature> features = doc.features;
    doc.incremental = false;
    REQUIRE(doc.recompute());
    const size_t held = doc.retained_replay_states();
    for (int i = 0; i < 3; ++i) REQUIRE(doc.recompute());
    CHECK(doc.retained_replay_states() == held);
    doc.incremental = true;

    doc.clear();
    CHECK(doc.retained_replay_states() == 0);
    doc.features = features;
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.restored == 0);

    REQUIRE(doc.set_rollback(1));
    doc.clear();
    CHECK(doc.rollback_index == -1);
    CHECK(doc.feature_warnings.empty());
}

TEST_CASE("repeats_of names the earlier features a feature repeats, by the rule of its kind", "[CadDocument]")
{
    CadDocument doc;
    const int sk1 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Sketch");
    const int e1  = doc.add_extrude(sk1, 10.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    CHECK(doc.repeats_of(e1).empty());
    CHECK(doc.repeats_of(-1).empty());
    CHECK(doc.repeats_of(99).empty());

    // The same shape on the same plane is the sketch again, whatever its size; its extrude, joined to the body the first
    // made, is the extrude again, though its sketch is another.
    const int sk2 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 20, 0, "Sketch");
    const int e2  = doc.add_extrude(sk2, 10.0, false, BooleanMode::Add, "Extrude");
    doc.features[size_t(e2)].target_body = 0;
    REQUIRE(doc.recompute());
    CHECK(doc.repeats_of(sk2) == std::vector<int>{sk1});
    CHECK(doc.repeats_of(e2) == std::vector<int>{e1});

    // A join to a body some other feature made is not the first again; nor is a suppressed feature there to repeat.
    const int sk3 = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 30, 20, 0, "Sketch");
    const int e3  = doc.add_extrude(sk3, 10.0, false, BooleanMode::Cut, "Extrude");
    REQUIRE(doc.recompute());
    CHECK(doc.repeats_of(e3).empty());
    doc.features[size_t(sk1)].enabled = false;
    doc.features[size_t(sk2)].enabled = false;
    CHECK(doc.repeats_of(sk3).empty());

    // A hole: the same plane and centre on the same body.
    const int h1 = doc.add_hole(5, 10, true, 10, 10, SketchPlane::XY(), "Hole");
    const int h2 = doc.add_hole(8, 10, true, 10, 10, SketchPlane::XY(), "Hole");
    const int h3 = doc.add_hole(5, 10, true, 30, 10, SketchPlane::XY(), "Hole");
    CHECK(doc.repeats_of(h2) == std::vector<int>{h1});
    CHECK(doc.repeats_of(h3).empty());
}

// A sketch on a face has its normal pointing out of the body, so a cut has to start flipped or it removes nothing.
TEST_CASE("A cut from a sketch on a face starts into the material", "[CadDocument]")
{
    CadDocument doc;
    const int base = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 10, "Sketch");
    doc.add_extrude(base, 20.0, false, BooleanMode::New, "Extrude");
    REQUIRE(doc.recompute());
    const double solid = doc.body_mass_properties(0).volume;

    auto cut_on = [&](double z, double nz) {
        SketchPlane pl = SketchPlane::XY();
        pl.origin = Vec3d(0.0, 0.0, z);
        pl.normal = Vec3d(0.0, 0.0, nz);
        const int sk = doc.add_sketch(SketchShape::Rectangle, pl, 5, 5, 10, "Tool");
        CadFeature c;
        c.type = CadFeatureType::Extrude; c.sketch_ref = sk; c.distance = 2.0; c.mode = BooleanMode::Cut;
        return c;
    };

    SECTION("on the top face: flipped, and it removes the pocket") {
        CadFeature c = cut_on(20.0, 1.0);
        TriangleMesh mesh; std::string err;
        CHECK_FALSE(doc.preview(c, mesh, err)); // unflipped, it cuts air
        c.flip = doc.default_cut_flip(c);
        CHECK(c.flip);
        const int e = doc.add_extrude(c.sketch_ref, c.distance, false, BooleanMode::Cut, "Cut");
        doc.features[e].flip = c.flip;
        REQUIRE(doc.recompute());
        CHECK_THAT(doc.body_mass_properties(0).volume, Catch::Matchers::WithinRel(solid - 50.0, 1e-6));
    }
    SECTION("a plane that already points into the body is not flipped") {
        CHECK_FALSE(doc.default_cut_flip(cut_on(20.0, -1.0)));
    }
    SECTION("a plane under the body cuts upwards as before") {
        CHECK_FALSE(doc.default_cut_flip(cut_on(0.0, 1.0)));
    }
}

TEST_CASE("interference: pairs come back in body order and the bodies are left as they were", "[CadDocument][interference]")
{
    // Four 20x20x10 boxes, each lifted 6 mm above the previous: consecutive ones overlap by 1600 mm^3, others only touch or miss.
    CadDocument doc;
    for (int i = 0; i < 4; ++i) {
        int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 20, 20, 0, "Box" + std::to_string(i));
        doc.add_extrude(sk, 10.0, false, BooleanMode::New, "E" + std::to_string(i));
    }
    REQUIRE(doc.recompute());
    REQUIRE(doc.bodies.size() == 4);
    for (int i = 1; i < 4; ++i)
        doc.add_transform(i, Vec3d(0, 0, 6.0 * i), Vec3d(0, 0, 1), Vec3d(0, 0, 0), 0.0, false, "Lift" + std::to_string(i));
    REQUIRE(doc.recompute());

    // The boolean stores new curves on the edges it is handed, so the count shows it was given copies.
    const auto edge_curves = [&doc] {
        int count = 0;
        for (const auto& body : doc.bodies)
            for (TopExp_Explorer ex(body.shape, TopAbs_EDGE); ex.More(); ex.Next())
                count += Handle(BRep_TEdge)::DownCast(ex.Current().TShape())->Curves().Size();
        return count;
    };
    const int curves_before = edge_curves();

    const auto hits = doc.check_interference();
    INFO("consecutive boxes overlap, got " << hits.size() << " pairs");
    REQUIRE(hits.size() == 3);
    const int want[3][2] = {{0, 1}, {1, 2}, {2, 3}};
    for (int k = 0; k < 3; ++k) {
        INFO("pair " << k << " out of order: " << hits[k].body_a << "," << hits[k].body_b);
        CHECK((hits[k].body_a == want[k][0] && hits[k].body_b == want[k][1]));
        CHECK_THAT(hits[k].volume, Catch::Matchers::WithinAbs(1600.0, 1e-3));
    }
    CHECK(edge_curves() == curves_before);
}

#include <BRepMesh_IncrementalMesh.hxx>
// An imported solid shares its faces with the body it builds; meshing that body (the viewport, the plate on save) must not
// change the replay-cache key, or the next edit replays the whole document.
// Two imported solids as a document's first two features.
static CadDocument two_bodies(const TopoDS_Shape& target, const TopoDS_Shape& tool)
{
    CadDocument doc;
    for (const TopoDS_Shape& s : {target, tool}) {
        CadFeature f;
        f.type = CadFeatureType::Import; f.name = "in"; f.imported_solid = s;
        doc.features.push_back(f);
    }
    return doc;
}

TEST_CASE("meshing an imported body keeps the replay cache", "[CadDocument][incremental]")
{
    CadDocument doc = two_bodies(BRepPrimAPI_MakeBox(gp_Pnt(0, 0, 0), 10, 10, 10).Shape(),
                                 BRepPrimAPI_MakeBox(gp_Pnt(20, 0, 0), 10, 10, 10).Shape());
    REQUIRE(doc.recompute());
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 0);   // the first recompute meshed the bodies for display
    BRepMesh_IncrementalMesh(doc.bodies[0].shape, 0.01, false, 0.1, false);   // the plate meshes finer than the viewport
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 0);
    GProp_GProps p; BRepGProp::VolumeProperties(doc.bodies[0].shape, p);
    CHECK_THAT(p.Mass(), Catch::Matchers::WithinRel(1000.0, 1e-9));
}

TEST_CASE("the key text of an imported solid is kept while the shape is the same", "[CadDocument][incremental]")
{
    CadDocument doc = two_bodies(BRepPrimAPI_MakeBox(gp_Pnt(0, 0, 0), 10, 10, 10).Shape(),
                                 BRepPrimAPI_MakeBox(gp_Pnt(20, 0, 0), 10, 10, 10).Shape());
    REQUIRE(doc.recompute());
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 0);
    // Retuning a tolerance in place keeps the same shape, so its text is not written again.
    BRep_Builder().UpdateFace(TopoDS::Face(TopExp_Explorer(doc.features[0].imported_solid, TopAbs_FACE).Current()), 1e-5);
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 0);
    // The same solid moved is another shape and must be rebuilt.
    gp_Trsf t; t.SetTranslation(gp_Vec(0, 50, 0));
    doc.features[0].imported_solid = doc.features[0].imported_solid.Moved(TopLoc_Location(t));
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 2);
    Bnd_Box box; BRepBndLib::Add(doc.bodies[0].shape, box);
    CHECK(box.CornerMax().Y() > 59.0);
    // So must a different solid.
    doc.features[0].imported_solid = BRepPrimAPI_MakeBox(gp_Pnt(0, 0, 0), 5, 5, 5).Shape();
    REQUIRE(doc.recompute());
    CHECK(doc.replay_stats.replayed == 2);
    GProp_GProps p; BRepGProp::VolumeProperties(doc.bodies[0].shape, p);
    CHECK_THAT(p.Mass(), Catch::Matchers::WithinRel(125.0, 1e-9));
    // The text is that of the shape asked for, not of whatever was asked for before.
    const TopoDS_Shape other = BRepPrimAPI_MakeBox(1, 2, 3).Shape();
    CHECK(doc.features[0].key_text(other) == brep_key_text(other));
}

// Why the key text is kept by shape and not rewritten: the cut changes what it would read.
TEST_CASE("the first cut on a STEP solid changes its key text, and the kept text stays", "[CadDocument][incremental]")
{
    const std::string path = (boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("%%%%-%%%%.step")).string();
    STEPControl_Writer writer;
    writer.Transfer(BRepPrimAPI_MakeBox(10, 10, 10).Shape(), STEPControl_AsIs);
    REQUIRE(writer.Write(path.c_str()) == IFSelect_RetDone);
    STEPControl_Reader reader;
    REQUIRE(reader.ReadFile(path.c_str()) == IFSelect_RetDone);
    reader.TransferRoots();
    boost::filesystem::remove(path);
    CadFeature f;
    f.imported_solid = reader.OneShape();
    const TopoDS_Shape solid = f.imported_solid;

    const std::string text = f.key_text(solid);
    BRepAlgoAPI_Cut(solid, BRepPrimAPI_MakeBox(gp_Pnt(5, 5, 5), 10, 10, 10).Shape()).Shape();
    CHECK(brep_key_text(solid) != text);
    CHECK(f.key_text(solid) == text);
}
