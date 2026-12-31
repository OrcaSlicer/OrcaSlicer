#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Ax1.hxx>
#include <gp_Trsf.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <gp_Mat.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <GeomAbs_SurfaceType.hxx>

#include "libslic3r/CAD/WallPattern.hpp"

using namespace Slic3r;
namespace WP = Slic3r::WallPattern;

namespace {

bool near_to(double a, double b, double tol) { return std::abs(a - b) <= tol; }

double volume(const TopoDS_Shape &s)
{
    GProp_GProps g;
    BRepGProp::VolumeProperties(s, g);
    return g.Mass();
}

int solids(const TopoDS_Shape &s)
{
    int n = 0;
    for (TopExp_Explorer e(s, TopAbs_SOLID); e.More(); e.Next())
        ++n;
    return n;
}

// Every edge is shared by exactly two faces (degenerated and seam edges aside).
bool watertight(const TopoDS_Shape &s)
{
    TopTools_IndexedDataMapOfShapeListOfShape m;
    TopExp::MapShapesAndAncestors(s, TopAbs_EDGE, TopAbs_FACE, m);
    for (int i = 1; i <= m.Extent(); ++i) {
        const TopoDS_Edge e = TopoDS::Edge(m.FindKey(i));
        if (BRep_Tool::Degenerated(e))
            continue;
        const int uses = m(i).Extent();
        if (uses == 2)
            continue;
        if (uses == 1 && BRep_Tool::IsClosed(e, TopoDS::Face(m(i).First())))
            continue;
        return false;
    }
    return BRepCheck_Analyzer(s).IsValid();
}

struct Box { double x0, y0, z0, x1, y1, z1; };
Box bounds(const TopoDS_Shape &s)
{
    Bnd_Box b;
    BRepBndLib::AddOptimal(s, b, false, false);
    Box r;
    b.Get(r.x0, r.y0, r.z0, r.x1, r.y1, r.z1);
    return r;
}

// The planar face of `s` whose outward normal is `n` and which lies furthest along it.
TopoDS_Face face_towards(const TopoDS_Shape &s, const gp_Dir &n)
{
    TopoDS_Face best;
    double      best_d = -1e99;
    for (TopExp_Explorer e(s, TopAbs_FACE); e.More(); e.Next()) {
        const TopoDS_Face   f = TopoDS::Face(e.Current());
        BRepAdaptor_Surface a(f);
        if (a.GetType() != GeomAbs_Plane)
            continue;
        gp_Dir d = a.Plane().Axis().Direction();
        if (!a.Plane().Position().Direct())
            d.Reverse();
        if (f.Orientation() == TopAbs_REVERSED)
            d.Reverse();
        if (d.Dot(n) < 0.999)
            continue;
        GProp_GProps g;
        BRepGProp::SurfaceProperties(f, g);
        const double at = gp_Vec(gp_Pnt(0, 0, 0), g.CentreOfMass()).Dot(gp_Vec(n));
        if (at > best_d) {
            best_d = at;
            best   = f;
        }
    }
    return best;
}

TopoDS_Shape slab(double L, double W, double H) { return BRepPrimAPI_MakeBox(L, W, H).Shape(); }
TopoDS_Face  front(const TopoDS_Shape &s) { return face_towards(s, gp_Dir(0, -1, 0)); }

WP::Params params(WP::Style style, double base = 3, double top = 3)
{
    WP::Params p;
    p.style  = style;
    p.base_h = base;
    p.top_h  = top;
    return p;
}

bool warns(const WP::Values &v, const std::string &what)
{
    for (const std::string &w : v.warnings)
        if (w.find(what) != std::string::npos)
            return true;
    return false;
}
std::string all(const WP::Values &v)
{
    std::string s = "warnings:";
    for (const std::string &w : v.warnings)
        s += " [" + w + "]";
    return s;
}

} // namespace

TEST_CASE("Wall pattern: sine amplitude and wavelength follow the measured formulas", "[WallPattern]")
{
    const struct { double L, H, a, lambda; } cases[] = {
        {100, 140, 0.022 * 134, 14},            // 2.948 mm
        {200, 60, 0.022 * 54 * std::sqrt(2.0), 10},
        {40, 30, 0.5, 10},                      // clamped below
        {300, 140, 4.5, 17},                    // clamped above
    };
    for (const auto &c : cases) {
        const WP::Values v = WP::resolve(params(WP::Style::Sine), c.L, 10, c.H);
        INFO("L=" << c.L << " H=" << c.H << " got a=" << v.amplitude << " lambda=" << v.wavelength);
        CHECK(near_to(v.amplitude, c.a, 1e-9));
        CHECK(near_to(v.wavelength, c.lambda, 1e-9));
    }
    // Without bands the whole height waves.
    const WP::Values v = WP::resolve(params(WP::Style::Sine, 0, 0), 100, 10, 60);
    INFO("no bands: a=" << v.amplitude);
    CHECK(near_to(v.amplitude, 0.022 * 60, 1e-9));
    WP::Params p = params(WP::Style::Sine);
    p.amplitude  = 1.5;
    p.wavelength = 15;
    const WP::Values o = WP::resolve(p, 100, 10, 60);
    INFO("overrides: a=" << o.amplitude << " lambda=" << o.wavelength);
    CHECK(near_to(o.amplitude, 1.5, 1e-9));
    CHECK(near_to(o.wavelength, 15, 1e-9));
}

TEST_CASE("Wall pattern: omega presets, depth from the thickness, void count centred on L", "[WallPattern]")
{
    const WP::Values l3 = WP::resolve(params(WP::Style::L3), 200, 10, 60);
    INFO("L3 n=" << l3.centres.size() << " depth=" << l3.depth << " pitch=" << l3.pitch);
    CHECK(near_to(l3.rx, 2.5, 1e-9));
    CHECK(near_to(l3.ry, 2.5, 1e-9));
    CHECK(near_to(l3.mouth, 0.6, 1e-9));
    CHECK(near_to(l3.depth, 7.0, 1e-9));
    CHECK(near_to(l3.pitch, 6.12, 1e-9));
    REQUIRE(l3.centres.size() == 31); // floor((200 - 11) / 6.12) + 1
    CHECK(near_to(l3.centres.front() + l3.centres.back(), 200, 1e-9));
    CHECK(near_to(l3.centres[1] - l3.centres[0], 6.12, 1e-9));

    const WP::Values r1 = WP::resolve(params(WP::Style::R1), 200, 10, 60);
    INFO("R1 n=" << r1.centres.size() << " depth=" << r1.depth);
    CHECK(near_to(r1.depth, 8.8, 1e-9));
    CHECK(near_to(r1.pitch, 5.65, 1e-9));
    CHECK(r1.centres.size() == 34);

    const WP::Values w12 = WP::resolve(params(WP::Style::L3), 200, 12, 60);
    CHECK(near_to(w12.depth, 9, 1e-9));
    CHECK(near_to(WP::resolve(params(WP::Style::R1), 200, 8, 60).depth, 6.8, 1e-9));
}

TEST_CASE("Wall pattern: what was not printed and measured is said, in few lines", "[WallPattern]")
{
    const WP::Values omega = WP::resolve(params(WP::Style::L3, 0, 0), 200, 10, 60);
    INFO(all(omega));
    CHECK(omega.warnings.empty()); // the one size the omega was measured at
    const WP::Values sine = WP::resolve(params(WP::Style::Sine, 0, 0), 200, 10, 60);
    INFO(all(sine));
    CHECK(sine.warnings.empty());

    // Every omega size that was not measured is in one line.
    const WP::Values big = WP::resolve(params(WP::Style::L3), 150, 12, 100);
    INFO(all(big));
    REQUIRE(big.warnings.size() == 1);
    CHECK(warns(big, "omega untested"));
    CHECK(warns(big, "L 150 (tested 200)"));
    CHECK(warns(big, "H 100 (tested 60)"));
    CHECK(warns(big, "W 12 (tested 10)"));
    CHECK(warns(big, "flat bands"));
    CHECK(WP::resolve(params(WP::Style::R1, 0, 0), 200, 10, 130).warnings.size() == 1);

    // The sine was measured at L 100-200, H 30-140, W 10.
    CHECK(WP::resolve(params(WP::Style::Sine, 0, 0), 100, 10, 30).warnings.empty());
    const WP::Values s = WP::resolve(params(WP::Style::Sine, 0, 0), 250, 7, 160);
    INFO(all(s));
    CHECK(warns(s, "sine untested"));
    CHECK(warns(s, "L 250 (tested 100-200)"));
    CHECK(warns(s, "H 160 (tested 30-140)"));
    CHECK(warns(s, "W 7 (tested 10)"));
    CHECK(warns(WP::resolve(params(WP::Style::Sine, 3, 3), 200, 10, 60), "bands cost about 0.2 mm"));
    CHECK(warns(WP::resolve(params(WP::Style::Sine, 7, 3), 200, 10, 60), "bands above 6 mm"));
    CHECK(warns(WP::resolve(params(WP::Style::Sine, 0, 0), 200, 10, 120), "still lifted 0.4 mm"));

    WP::Params p = params(WP::Style::L3, 0, 0);
    p.mouth      = 0.3;
    CHECK(warns(WP::resolve(p, 200, 10, 60), "0.4 mm may close"));
    CHECK(warns(WP::resolve(p, 200, 10, 60), "not tested"));
    p           = params(WP::Style::Sine, 0, 0);
    p.amplitude = 6;
    CHECK(warns(WP::resolve(p, 200, 10, 60), "0.5-4.5"));
    p.amplitude  = 2.5;
    p.wavelength = 6;
    CHECK(warns(WP::resolve(p, 200, 10, 60), "crest radius"));
    p              = params(WP::Style::L3, 0, 0);
    p.corner_start = true;
    CHECK(warns(WP::resolve(p, 200, 10, 60), "lifted 0.4 mm, limit 0.2"));
}

TEST_CASE("Wall pattern: inputs that cannot give a one-piece wall are refused", "[WallPattern]")
{
    CHECK_THROWS_AS(WP::resolve(params(WP::Style::L3), 0, 10, 60), std::invalid_argument);
    CHECK_THROWS_AS(WP::resolve(params(WP::Style::L3, -1, 0), 200, 10, 60), std::invalid_argument);
    CHECK_THROWS_AS(WP::resolve(params(WP::Style::L3, 6, 6), 200, 10, 12), std::invalid_argument); // no height left
    CHECK_THROWS_AS(WP::resolve(params(WP::Style::Sine), 200, 10, 10), std::invalid_argument);     // 4 mm < two ramps
    CHECK_THROWS_AS(WP::resolve(params(WP::Style::L3), 10, 10, 60), std::invalid_argument);        // no room for a void
    CHECK_THROWS_AS(WP::resolve(params(WP::Style::L3), 200, 5, 60), std::invalid_argument);        // depth <= 2 ry
    WP::Params p = params(WP::Style::L3);
    p.depth      = 9.8; // cap below 0.4 mm
    CHECK_THROWS_AS(WP::resolve(p, 200, 10, 60), std::invalid_argument);
    p       = params(WP::Style::L3);
    p.pitch = 5.2; // 0.2 mm webs between voids that overlap across the wall
    CHECK_THROWS_AS(WP::resolve(p, 200, 10, 60), std::invalid_argument);
    p       = params(WP::Style::L3);
    p.mouth = 5;
    CHECK_THROWS_AS(WP::resolve(p, 200, 10, 60), std::invalid_argument);
    p           = params(WP::Style::L3);
    p.amplitude = -1;
    CHECK_THROWS_AS(WP::resolve(p, 200, 10, 60), std::invalid_argument);
}

TEST_CASE("Wall pattern: corners keep the pattern away and are symmetric", "[WallPattern]")
{
    WP::Params p   = params(WP::Style::L3);
    p.corner_start = true;
    const WP::Values v = WP::resolve(p, 200, 10, 60);
    INFO("first=" << v.centres.front() << " last=" << v.centres.back() << " n=" << v.centres.size());
    CHECK(v.centres.front() - v.rx >= 10 - 1e-9);
    CHECK(200 - v.centres.back() >= v.rx + 3 - 1e-9);
}

TEST_CASE("Wall pattern: the wall is measured from either long face", "[WallPattern]")
{
    const TopoDS_Shape s = slab(120, 10, 40);
    const WP::Wall     w = WP::measure(s, front(s));
    INFO("L=" << w.L << " W=" << w.W << " H=" << w.H);
    CHECK(near_to(w.L, 120, 1e-6));
    CHECK(near_to(w.W, 10, 1e-6));
    CHECK(near_to(w.H, 40, 1e-6));
    CHECK(w.inward.Dot(gp_Dir(0, 1, 0)) > 0.999);
    CHECK(w.along.Crossed(w.inward).Dot(gp_Dir(0, 0, 1)) > 0.999);
    const WP::Wall b = WP::measure(s, face_towards(s, gp_Dir(0, 1, 0)));
    CHECK(b.inward.Dot(gp_Dir(0, -1, 0)) > 0.999);
    CHECK_THROWS_AS(WP::measure(s, face_towards(s, gp_Dir(1, 0, 0))), std::invalid_argument);  // end face
    CHECK_THROWS_AS(WP::measure(s, face_towards(s, gp_Dir(0, 0, 1))), std::invalid_argument);  // top face
}

TEST_CASE("Wall pattern: sine wall is one watertight solid with the slab's volume", "[WallPattern]")
{
    for (double band : {3.0, 0.0}) {
        const TopoDS_Shape s = slab(120, 10, 40);
        WP::Values         v;
        const TopoDS_Shape r = WP::apply(s, front(s), params(WP::Style::Sine, band, band), &v);
        const Box          b = bounds(r);
        INFO("band=" << band << " solids=" << solids(r) << " vol=" << volume(r) << " y " << b.y0 << ".." << b.y1 << " a=" << v.amplitude);
        CHECK(solids(r) == 1);
        CHECK(watertight(r));
        CHECK(near_to(volume(r), 48000, 48)); // in-phase faces: the y-width stays W
        CHECK(near_to(b.y0, -v.amplitude, 0.05));
        CHECK(near_to(b.y1, 10 + v.amplitude, 0.05));
        CHECK(near_to(b.x0, 0, 1e-3));
        CHECK(near_to(b.x1, 120, 1e-3));
        CHECK(near_to(b.z1, 40, 1e-3));
        // The bands are straight: below base_h nothing leaves the slab.
        if (band > 0) {
            const TopoDS_Shape foot = BRepAlgoAPI_Common(r, BRepPrimAPI_MakeBox(gp_Pnt(-5, -20, 0), 130, 50, band).Shape()).Shape();
            const Box          f    = bounds(foot);
            INFO("base band y " << f.y0 << ".." << f.y1);
            CHECK(near_to(f.y0, 0, 1e-3));
            CHECK(near_to(f.y1, 10, 1e-3));
        }
    }
}

TEST_CASE("Wall pattern: omega voids remove the tested section from the wall", "[WallPattern]")
{
    // Void area inside the wall from the preset geometry: 61 % solid for L3, 50 % for R1.
    const struct { WP::Style style; double area; const char *name; } styles[] = {
        {WP::Style::L3, 23.80, "L3"}, {WP::Style::R1, 28.43, "R1"}};
    for (const auto &c : styles)
        for (double band : {3.0, 0.0}) {
            const TopoDS_Shape s = slab(100, 10, 30);
            WP::Values         v;
            const TopoDS_Shape r       = WP::apply(s, front(s), params(c.style, band, band), &v);
            const double       removed = 30000 - volume(r);
            const double       expect  = v.centres.size() * c.area * (30 - 2 * band);
            const Box          b       = bounds(r);
            INFO(c.name << " band=" << band << " n=" << v.centres.size() << " removed=" << removed << " expected=" << expect);
            CHECK(solids(r) == 1);
            CHECK(watertight(r));
            CHECK(near_to(removed, expect, expect * 0.01));
            CHECK(near_to(b.y0, 0, 1e-3));
            CHECK(near_to(b.y1, 10, 1e-3));
            CHECK(near_to(b.z1, 30, 1e-3));
        }
}

TEST_CASE("Wall pattern: first_side mirrors the voids, the rest of a larger body is kept", "[WallPattern]")
{
    const TopoDS_Shape s = slab(60, 10, 20);
    WP::Params         p = params(WP::Style::L3, 0, 0);
    // A thin strip just inside the picked face at the first void's x: empty when that void opens there.
    auto mouth_open = [&](const TopoDS_Shape &shape, double x) {
        const TopoDS_Shape probe = BRepPrimAPI_MakeBox(gp_Pnt(x - 0.1, 0, 5), 0.2, 0.5, 5).Shape();
        return volume(BRepAlgoAPI_Common(shape, probe).Shape()) < 1e-6;
    };
    WP::Values         v;
    const TopoDS_Shape a = WP::apply(s, front(s), p, &v);
    CHECK(mouth_open(a, v.centres[0]));
    CHECK_FALSE(mouth_open(a, v.centres[1]));
    p.first_side = 1;
    const TopoDS_Shape m = WP::apply(s, front(s), p, &v);
    CHECK_FALSE(mouth_open(m, v.centres[0]));
    CHECK(mouth_open(m, v.centres[1]));

    // A foot plate behind the wall stays.
    const TopoDS_Shape big = BRepAlgoAPI_Fuse(s, BRepPrimAPI_MakeBox(gp_Pnt(0, 10, 0), 60, 20, 2).Shape()).Shape();
    const TopoDS_Shape r   = WP::apply(big, front(big), params(WP::Style::L3, 3, 3), &v);
    INFO("solids=" << solids(r) << " vol=" << volume(r) << " y1=" << bounds(r).y1);
    CHECK(solids(r) == 1);
    CHECK(watertight(r));
    CHECK(near_to(bounds(r).y1, 30, 1e-3));
    CHECK(volume(r) < volume(big) - 100);
}

TEST_CASE("Wall pattern: corner ends get a straight post and mouse ears", "[WallPattern]")
{
    const TopoDS_Shape s = slab(100, 10, 30);
    WP::Params         p = params(WP::Style::Sine, 0, 0);
    p.corner_start       = true;
    p.corner_end         = true;
    const TopoDS_Shape r = WP::apply(s, front(s), p);
    const Box          b = bounds(r);
    INFO("x " << b.x0 << ".." << b.x1 << " y " << b.y0 << ".." << b.y1 << " solids=" << solids(r));
    CHECK(solids(r) == 1);
    CHECK(watertight(r));
    CHECK(near_to(b.x0, -8, 1e-3));
    CHECK(near_to(b.x1, 108, 1e-3));
    CHECK(near_to(b.y0, -8, 1e-3)); // the ears reach further than the wave
    // Inside the post (above the ears) the wall is still the straight slab.
    const TopoDS_Shape post = BRepAlgoAPI_Common(r, BRepPrimAPI_MakeBox(gp_Pnt(0, -20, 1), 10, 50, 28).Shape()).Shape();
    INFO("post y " << bounds(post).y0 << ".." << bounds(post).y1);
    CHECK(near_to(bounds(post).y0, 0, 1e-3));
    CHECK(near_to(bounds(post).y1, 10, 1e-3));
}

TEST_CASE("Wall pattern: a turned and moved wall gives the same result, and follows its size", "[WallPattern]")
{
    gp_Trsf t;
    t.SetRotation(gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)), 0.7);
    gp_Trsf m;
    m.SetTranslation(gp_Vec(30, -20, 5));
    const TopoDS_Shape s    = slab(100, 10, 30);
    const TopoDS_Shape turn = BRepBuilderAPI_Transform(s, m * t, true).Shape();
    gp_Dir             n(0, -1, 0);
    n.Transform(t);
    for (WP::Style style : {WP::Style::Sine, WP::Style::L3}) {
        const double here  = volume(WP::apply(s, front(s), params(style)));
        const double there = volume(WP::apply(turn, face_towards(turn, n), params(style)));
        INFO("style " << int(style) << " straight " << here << " turned " << there);
        CHECK(near_to(here, there, 1.0));
    }
    const TopoDS_Shape longer = slab(160, 10, 30);
    WP::Values         a, b;
    WP::apply(s, front(s), params(WP::Style::L3), &a);
    WP::apply(longer, front(longer), params(WP::Style::L3), &b);
    CHECK(b.centres.size() > a.centres.size());
}

TEST_CASE("Wall pattern: only long thin walls are reported as likely to lift", "[WallPattern]")
{
    CHECK(WP::long_walls(slab(120, 10, 40)).size() == 1);
    CHECK(WP::long_walls(slab(60, 10, 40)).empty());   // short
    CHECK(WP::long_walls(slab(120, 30, 40)).empty());  // thick
    CHECK(WP::long_walls(slab(120, 10, 8)).empty());   // low
    const TopoDS_Shape s = slab(120, 10, 40);
    CHECK(WP::long_walls(WP::apply(s, front(s), params(WP::Style::L3))).empty());   // already patterned
    CHECK(WP::long_walls(WP::apply(s, front(s), params(WP::Style::Sine))).empty());
}

TEST_CASE("Wall pattern: elliptical voids follow their radii", "[WallPattern]")
{
    for (const auto& [rx, ry] : {std::pair<double, double>{2.5, 3.0}, {3.0, 2.5}}) {
        const TopoDS_Shape s = slab(100, 10, 30);
        WP::Params         p = params(WP::Style::L3, 0, 0);
        p.rx    = rx;
        p.ry    = ry;
        p.pitch = 7;
        WP::Values         v;
        const TopoDS_Shape r       = WP::apply(s, front(s), p, &v);
        const double       removed = 30000 - volume(r);
        const double       each    = removed / v.centres.size() / 30;
        INFO("rx=" << rx << " ry=" << ry << " area per void " << each);
        CHECK(solids(r) == 1);
        CHECK(watertight(r));
        CHECK(each > 0.8 * 3.14159 * rx * ry); // the ellipse itself is taken out, not its other half
        CHECK(each < 3.14159 * rx * ry + 10);
    }
}

namespace {
TopoDS_Shape unified(const TopoDS_Shape &s)
{
    ShapeUpgrade_UnifySameDomain u(s);
    u.Build();
    return u.Shape();
}
TopoDS_Shape box_at(double x, double y, double z, double dx, double dy, double dz)
{
    return BRepPrimAPI_MakeBox(gp_Pnt(x, y, z), dx, dy, dz).Shape();
}
// 100 x 70 outside, 10 mm walls, 30 high.
TopoDS_Shape ring() { return unified(BRepAlgoAPI_Cut(box_at(0, 0, 0, 100, 70, 30), box_at(10, 10, 0, 80, 50, 30)).Shape()); }
// A front wall along x and a side wall going back from its far end.
TopoDS_Shape ell() { return unified(BRepAlgoAPI_Fuse(box_at(0, 0, 0, 100, 10, 30), box_at(90, 0, 0, 10, 70, 30)).Shape()); }
// The longest vertical face in the plane x (axis 0) or y (axis 1) == at.
TopoDS_Face face_in(const TopoDS_Shape &s, int axis, double at)
{
    TopoDS_Face best;
    double      len = 0;
    for (TopExp_Explorer e(s, TopAbs_FACE); e.More(); e.Next()) {
        Bnd_Box b;
        BRepBndLib::AddOptimal(e.Current(), b, false, false);
        double c[6];
        b.Get(c[0], c[1], c[2], c[3], c[4], c[5]);
        const int o = 1 - axis;
        if (std::abs(c[axis] - at) < 1e-3 && std::abs(c[axis + 3] - at) < 1e-3 && c[5] - c[2] > 1 && c[o + 3] - c[o] > len) {
            len  = c[o + 3] - c[o];
            best = TopoDS::Face(e.Current());
        }
    }
    return best;
}
double filled(const TopoDS_Shape &s, const TopoDS_Shape &where) { return volume(BRepAlgoAPI_Common(s, where).Shape()); }
} // namespace

TEST_CASE("Wall pattern: corners of the part are found", "[WallPattern]")
{
    const struct { TopoDS_Shape body; int axis; double at; bool start, end; const char *name; } cases[] = {
        {slab(100, 10, 30), 1, 0, false, false, "slab"},
        {ring(), 1, 0, true, true, "ring, outer face"},
        {ring(), 1, 10, true, true, "ring, inner face"},
        {ell(), 1, 0, false, true, "L, outer face"},
        {ell(), 1, 10, false, true, "L, inner face"},
    };
    for (const auto &c : cases) {
        const WP::Wall w = WP::measure(c.body, face_in(c.body, c.axis, c.at));
        // Which end is the start depends on the face's direction: compare as the end nearer x = 0 and x = 100.
        const bool forward = w.along.X() > 0;
        const bool low = forward ? w.corner_start : w.corner_end, high = forward ? w.corner_end : w.corner_start;
        INFO(c.name << " low " << low << " high " << high);
        CHECK(low == c.start);
        CHECK(high == c.end);
    }
}

TEST_CASE("Wall pattern: found corners keep the voids out of the corner blocks", "[WallPattern]")
{
    for (double at : {0.0, 10.0}) {
        const TopoDS_Shape r = ring();
        const TopoDS_Shape p = WP::apply(r, face_in(r, 1, at), params(WP::Style::L3, 0, 0));
        const double left = filled(p, box_at(0, 0, 1, 10, 10, 28)), right = filled(p, box_at(90, 0, 1, 10, 10, 28));
        INFO("face y=" << at << " blocks " << left << " " << right << " solids " << solids(p));
        CHECK(solids(p) == 1);
        CHECK(watertight(p));
        CHECK(near_to(left, 2800, 0.01));
        CHECK(near_to(right, 2800, 0.01));
        CHECK(volume(p) < volume(r) - 500);
    }
    // From the inner face the pattern also stays 10 mm clear of the inner corner.
    const TopoDS_Shape r = ring();
    const TopoDS_Shape p = WP::apply(r, face_in(r, 1, 10), params(WP::Style::L3, 0, 0));
    CHECK(near_to(filled(p, box_at(10, 0, 1, 10, 10, 28)), 2800, 0.01));
}

namespace {
struct Mass { double volume, area; gp_Pnt centre; gp_Mat inertia; };
Mass mass(const TopoDS_Shape &s)
{
    GProp_GProps v, a;
    BRepGProp::VolumeProperties(s, v);
    BRepGProp::SurfaceProperties(s, a);
    return {v.Mass(), a.Mass(), v.CentreOfMass(), v.MatrixOfInertia()};
}
} // namespace

TEST_CASE("Wall pattern: at a corner both faces of a wall give the same solid", "[WallPattern]")
{
    const struct { TopoDS_Shape body; int axis; double outer, inner; const char *name; } walls[] = {
        {ring(), 1, 0, 10, "ring front"},
        {ring(), 1, 70, 60, "ring back"},
        {ring(), 0, 0, 10, "ring side"},
        {ell(), 1, 0, 10, "L front"},
        {ell(), 0, 100, 90, "L side"},
    };
    for (const auto &w : walls)
        for (WP::Style style : {WP::Style::L3, WP::Style::R1, WP::Style::Sine})
            for (int first : {0, 1}) {
                if (first == 1 && style == WP::Style::Sine)
                    continue;
                WP::Params p = params(style, 0, 0);
                p.first_side = first;
                const TopoDS_Shape a = WP::apply(w.body, face_in(w.body, w.axis, w.outer), p);
                const TopoDS_Shape b = WP::apply(w.body, face_in(w.body, w.axis, w.inner), p);
                // Same volume, area, centre of mass and inertia: a boolean between two coincident wave surfaces
                // would take minutes and say no more.
                const Mass ma = mass(a), mb = mass(b);
                INFO(w.name << " style " << int(style) << " first " << first << " volume " << ma.volume << " / " << mb.volume
                            << " area " << ma.area << " / " << mb.area << " centre x " << ma.centre.X() << " / " << mb.centre.X()
                            << " y " << ma.centre.Y() << " / " << mb.centre.Y());
                CHECK(near_to(ma.volume, mb.volume, 0.5));
                CHECK(near_to(ma.area, mb.area, 0.5));
                CHECK(ma.centre.Distance(mb.centre) < 1e-3);
                for (int i = 1; i <= 3; ++i)
                    for (int j = 1; j <= 3; ++j)
                        CHECK(near_to(ma.inertia.Value(i, j), mb.inertia.Value(i, j), 1e-5 * ma.inertia.Value(1, 1)));
            }
}

TEST_CASE("Wall pattern: ten millimetres of straight wall past each inner corner", "[WallPattern]")
{
    const TopoDS_Shape r = ring();
    for (double at : {0.0, 10.0}) {
        const WP::Wall w = WP::measure(r, face_in(r, 1, at));
        INFO("face y=" << at << " L=" << w.L << " blocks " << w.block_start << " " << w.block_end << " inward y " << w.inward.Y());
        CHECK(near_to(w.L, 100, 1e-6));
        CHECK(near_to(w.block_start, 10, 1e-6));
        CHECK(near_to(w.block_end, 10, 1e-6));
        CHECK(w.inward.Y() > 0.999); // the outer face's frame from either pick
        // Full from the outer corner to 10 mm past the inner one, at both ends.
        const TopoDS_Shape p = WP::apply(r, face_in(r, 1, at), params(WP::Style::L3, 0, 0));
        CHECK(near_to(filled(p, box_at(0, 0, 1, 20, 10, 28)), 5600, 0.01));
        CHECK(near_to(filled(p, box_at(80, 0, 1, 20, 10, 28)), 5600, 0.01));
        // The sine is flat there, and its taper starts after the post.
        const TopoDS_Shape q    = WP::apply(r, face_in(r, 1, at), params(WP::Style::Sine, 0, 0));
        const Box          post = bounds(BRepAlgoAPI_Common(q, box_at(10, -5, 1, 10, 20, 28)).Shape());
        const Box          wave = bounds(BRepAlgoAPI_Common(q, box_at(20, -5, 1, 60, 20, 28)).Shape());
        INFO("post y " << post.y0 << ".." << post.y1 << " wave y " << wave.y0 << ".." << wave.y1);
        CHECK(near_to(post.y0, 0, 1e-3));
        CHECK(near_to(post.y1, 10, 1e-3));
        CHECK(wave.y1 - wave.y0 > 10.5);
    }
    // A free slab keeps the picked face's frame, and its blocks are nothing.
    const TopoDS_Shape s = slab(100, 10, 30);
    const WP::Wall     w = WP::measure(s, face_towards(s, gp_Dir(0, 1, 0)));
    CHECK(w.inward.Y() < -0.999);
    CHECK((w.block_start == 0 && w.block_end == 0));
}

TEST_CASE("Wall pattern: a wall too short for its corner posts is refused with the reason", "[WallPattern]")
{
    WP::Params p   = params(WP::Style::L3, 0, 0);
    p.corner_start = p.corner_end = true;
    p.block_start  = p.block_end = 10;
    CHECK_THROWS_AS(WP::resolve(p, 44, 10, 60), std::invalid_argument); // 22.5 mm kept at each end
    CHECK(WP::resolve(p, 46, 10, 60).centres.size() == 1);
    p.style = WP::Style::Sine;
    CHECK_THROWS_AS(WP::resolve(p, 60, 10, 60), std::invalid_argument); // 20 post + 10 taper at each end
    CHECK_NOTHROW(WP::resolve(p, 62, 10, 60));
}

TEST_CASE("Wall pattern: mouse ears at every outer corner of the part, and nowhere else", "[WallPattern]")
{
    for (double at : {0.0, 10.0}) {
        const TopoDS_Shape r = ring();
        const TopoDS_Shape p = WP::apply(r, face_in(r, 1, at), params(WP::Style::L3, 0, 0));
        const Box          b = bounds(p);
        INFO("face y=" << at << " x " << b.x0 << ".." << b.x1 << " y " << b.y0 << ".." << b.y1);
        CHECK(near_to(b.x0, -8, 1e-3));
        CHECK(near_to(b.x1, 108, 1e-3));
        CHECK(near_to(b.y0, -8, 1e-3));
        CHECK(near_to(b.y1, 78, 1e-3));
        CHECK(filled(p, box_at(-9, 12, 0, 8, 46, 0.2)) < 1e-6);  // no ear half way along the side wall
        CHECK(filled(p, box_at(11, 11, 0, 3, 3, 0.2)) < 1e-6);   // nor in the inner corner
        CHECK(filled(p, box_at(-4, -4, 0, 2, 2, 0.2)) > 0.7);    // one outside each outer corner
        CHECK(filled(p, box_at(102, 72, 0, 2, 2, 0.2)) > 0.7);
    }
    const TopoDS_Shape l = ell();
    const TopoDS_Shape p = WP::apply(l, face_in(l, 1, 0), params(WP::Style::Sine, 0, 0));
    const Box          b = bounds(p);
    INFO("L x " << b.x0 << ".." << b.x1 << " y " << b.y0 << ".." << b.y1 << " solids " << solids(p));
    CHECK(solids(p) == 1);
    CHECK(watertight(p));
    CHECK(near_to(b.y1, 78, 1e-3));
    CHECK(near_to(b.x1, 108, 1e-3));
    CHECK(filled(p, box_at(84, 14, 0, 3, 3, 0.2)) < 1e-6); // the inner corner of the L
}

TEST_CASE("Wall pattern: a second wall of a ring takes a pattern after the first", "[WallPattern]")
{
    for (WP::Style style : {WP::Style::L3, WP::Style::Sine}) {
        const TopoDS_Shape r     = ring();
        const TopoDS_Shape first = WP::apply(r, face_in(r, 1, 0), params(style, 0, 0));
        const TopoDS_Shape both  = WP::apply(first, face_in(first, 0, 0), params(style, 0, 0));
        INFO("style " << int(style) << " solids " << solids(both) << " vol " << volume(both));
        CHECK(solids(both) == 1);
        CHECK(watertight(both));
        CHECK(near_to(bounds(both).y1, 78, 1e-3));
    }
}

#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"

// The feature in a document: it measures the wall at every rebuild, its dimensions follow variables, and it survives
// a save.
TEST_CASE("Wall pattern feature: linked to the wall and to variables, saved with the design", "[WallPattern][CadDocument]")
{
    CadDocument doc;
    doc.variables["len"]  = "120";
    doc.variables["band"] = "3";
    const int sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 120, 10, 0, "S");
    doc.features[sk].expr["width"] = "len";
    doc.add_extrude(sk, 40.0, false, BooleanMode::New, "E");
    REQUIRE(doc.recompute());
    const TopoDS_Face face = front(doc.bodies.at(0).shape);
    int ordinal = 0;
    for (TopExp_Explorer e(doc.bodies[0].shape, TopAbs_FACE); e.More() && !e.Current().IsSame(face); e.Next())
        ++ordinal;
    const int wp = doc.add_wall_pattern(ordinal, 1, 0, "Wall pattern");
    doc.features[wp].expr["wp_base_h"] = "band";
    doc.features[wp].expr["wp_top_h"]  = "band";
    REQUIRE(doc.recompute());
    const double first = volume(doc.bodies[0].shape);
    CHECK(solids(doc.bodies[0].shape) == 1);
    CHECK(watertight(doc.bodies[0].shape));
    CHECK(first < 48000 - 1000);

    // Taller bands, shorter voids: less material is taken out.
    doc.variables["band"] = "6";
    REQUIRE(doc.recompute());
    const double banded = volume(doc.bodies[0].shape);
    INFO("first " << first << " banded " << banded);
    CHECK(banded > first + 100);

    // A longer wall under it: more voids, and still the wall's own length.
    doc.variables["len"] = "160";
    REQUIRE(doc.recompute());
    const Box b = bounds(doc.bodies[0].shape);
    INFO("x " << b.x0 << ".." << b.x1);
    CHECK(near_to(b.x1 - b.x0, 160, 1e-3));
    CHECK(160 * 10 * 40 - volume(doc.bodies[0].shape) > 48000 - banded + 100);

    CadDocument fresh;
    REQUIRE(fresh.deserialize_recipe(doc.serialize_recipe()));
    REQUIRE(fresh.recompute());
    CHECK(fresh.features.at(wp).type == CadFeatureType::WallPattern);
    CHECK(fresh.features.at(wp).expr.at("wp_base_h") == "band");
    CHECK(near_to(volume(fresh.bodies.at(0).shape), volume(doc.bodies[0].shape), 1e-3));
}

TEST_CASE("Wall pattern: the two corner tapers mirror each other", "[WallPattern]")
{
    const TopoDS_Shape s = slab(100, 10, 30);
    WP::Params         p = params(WP::Style::Sine, 0, 0);
    p.corner_start       = true;
    p.corner_end         = true;
    p.ear_r              = 0;
    const TopoDS_Shape r = WP::apply(s, front(s), p);
    // The wave is odd about the middle, so turning the wall half a turn about its own centre changes nothing.
    gp_Trsf t;
    t.SetRotation(gp_Ax1(gp_Pnt(50, 5, 0), gp_Dir(0, 0, 1)), 3.14159265358979323846);
    const double common = volume(BRepAlgoAPI_Common(r, BRepBuilderAPI_Transform(r, t, true).Shape()).Shape());
    INFO("wall " << volume(r) << " common with its half turn " << common);
    CHECK(near_to(common, volume(r), 1.0));
}

TEST_CASE("Wall pattern: a band ramp of nothing, and counts that would hang the app, are refused", "[WallPattern]")
{
    WP::Params p = params(WP::Style::Sine);
    p.ramp       = 0;
    CHECK_THROWS_AS(WP::resolve(p, 200, 10, 60), std::invalid_argument);
    CHECK_NOTHROW(WP::resolve(params(WP::Style::L3), 200, 10, 60));
    p            = params(WP::Style::Sine);
    p.wavelength = 0.001;
    CHECK_THROWS_AS(WP::resolve(p, 200, 10, 60), std::invalid_argument);
    p       = params(WP::Style::L3);
    p.depth = 5.5;
    p.pitch = 0.001;
    CHECK_THROWS_AS(WP::resolve(p, 200, 14, 60), std::invalid_argument);
}

TEST_CASE("Wall pattern: voids do not reach what the wall stands on or carries", "[WallPattern]")
{
    const TopoDS_Shape wall = slab(100, 10, 30);
    const TopoDS_Shape foot = BRepPrimAPI_MakeBox(gp_Pnt(0, -5, -5), 100, 20, 5).Shape();
    const TopoDS_Shape lid  = BRepPrimAPI_MakeBox(gp_Pnt(0, -5, 30), 100, 20, 5).Shape();
    const TopoDS_Shape body = BRepAlgoAPI_Fuse(BRepAlgoAPI_Fuse(wall, foot).Shape(), lid).Shape();
    TopoDS_Face        face;
    for (TopExp_Explorer e(body, TopAbs_FACE); e.More(); e.Next()) {
        Bnd_Box b;
        BRepBndLib::AddOptimal(e.Current(), b, false, false);
        double x0, y0, z0, x1, y1, z1;
        b.Get(x0, y0, z0, x1, y1, z1);
        if (std::abs(y0) < 1e-3 && std::abs(y1) < 1e-3 && z1 - z0 > 29)
            face = TopoDS::Face(e.Current());
    }
    REQUIRE_FALSE(face.IsNull());
    const TopoDS_Shape r = WP::apply(body, face, params(WP::Style::L3, 0, 0));
    const double       kept_foot = volume(BRepAlgoAPI_Common(r, foot).Shape());
    const double       kept_lid  = volume(BRepAlgoAPI_Common(r, lid).Shape());
    INFO("foot " << kept_foot << " lid " << kept_lid);
    CHECK(near_to(kept_foot, 10000, 0.01));
    CHECK(near_to(kept_lid, 10000, 0.01));
}

TEST_CASE("Wall pattern: thin walls of a larger part are not suggested, no pattern fits them", "[WallPattern]")
{
    const TopoDS_Shape thin = slab(120, 3, 40);
    CHECK(WP::long_walls(thin).size() == 1); // a wall on its own takes the sine
    const TopoDS_Shape part = BRepAlgoAPI_Fuse(thin, BRepPrimAPI_MakeBox(gp_Pnt(0, 3, 0), 120, 40, 3).Shape()).Shape();
    CHECK(WP::long_walls(part).empty());
}

TEST_CASE("Wall pattern feature: the card's four looks over style and bands", "[WallPattern][CadDocument]")
{
    CadFeature f; // a new feature: the plain omega, the look that was warp-tested
    CHECK(wall_look(f) == WallLook::Omega);
    CHECK((f.wp_base_h == 0 && f.wp_top_h == 0));
    set_wall_look(f, WallLook::Sine, false);
    CHECK(f.wp_style == 0);
    CHECK((f.wp_base_h == 0 && f.wp_top_h == 0));
    CHECK(wall_look(f) == WallLook::Sine);
    set_wall_look(f, WallLook::SineBands, false);
    CHECK((f.wp_base_h == 3 && f.wp_top_h == 3));
    CHECK(wall_look(f) == WallLook::SineBands);
    f.wp_base_h = 5;
    f.wp_top_h  = 0; // one band is still a banded look, and its values are kept
    set_wall_look(f, WallLook::OmegaBands, true);
    CHECK(f.wp_style == 2);
    CHECK((f.wp_base_h == 5 && f.wp_top_h == 0));
    f.expr["wp_base_h"] = "band";
    f.expr["wp_pitch"]  = "p";
    f.wp_base_h         = 0; // a variable that is 0 now: still banded
    CHECK(wall_look(f) == WallLook::OmegaBands);
    set_wall_look(f, WallLook::Omega, false);
    CHECK(f.wp_style == 1);
    CHECK(f.expr.count("wp_base_h") == 0);
    CHECK(f.expr.count("wp_pitch") == 1);
    CHECK(wall_look(f) == WallLook::Omega);
}

TEST_CASE("Wall pattern feature: each look gives the solid it names", "[WallPattern][CadDocument]")
{
    for (int look = 0; look < 4; ++look) {
        CadDocument doc;
        const int   sk = doc.add_sketch(SketchShape::Rectangle, SketchPlane::XY(), 120, 10, 0, "S");
        doc.add_extrude(sk, 40.0, false, BooleanMode::New, "E");
        REQUIRE(doc.recompute());
        int ordinal = 0;
        const TopoDS_Face face = front(doc.bodies.at(0).shape);
        for (TopExp_Explorer e(doc.bodies[0].shape, TopAbs_FACE); e.More() && !e.Current().IsSame(face); e.Next())
            ++ordinal;
        CadFeature f;
        f.type        = CadFeatureType::WallPattern;
        f.wp_face     = ordinal;
        f.target_body = 0;
        set_wall_look(f, static_cast<WallLook>(look), false);
        doc.append_feature(f);
        REQUIRE(doc.recompute());
        const TopoDS_Shape &s = doc.bodies[0].shape;
        // The bottom millimetre: straight and full where there is a band, patterned where there is none.
        const TopoDS_Shape slice = BRepAlgoAPI_Common(s, BRepPrimAPI_MakeBox(gp_Pnt(-70, -30, 0), 140, 60, 1.0).Shape()).Shape();
        const Box          b     = bounds(slice);
        const bool straight_full = near_to(volume(slice), 1200, 0.5) && near_to(b.y1 - b.y0, 10, 1e-3);
        INFO("look " << look << " slice volume " << volume(slice) << " width " << b.y1 - b.y0);
        CHECK(solids(s) == 1);
        CHECK(straight_full == (look % 2 == 1));
    }
}
