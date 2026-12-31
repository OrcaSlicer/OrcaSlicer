#include "libslic3r/CAD/WallPattern.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include <Standard_Handle.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <Bnd_Box.hxx>
#include <ElCLib.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GeomAbs_CurveType.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_Ellipse.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <GProp_GProps.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TopAbs_State.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Wire.hxx>
#include <gp.hxx>
#include <gp_Ax2.hxx>
#include <gp_Dir.hxx>
#include <gp_Elips.hxx>
#include <gp_Lin.hxx>
#include <gp_Pnt.hxx>
#include <gp_Pln.hxx>
#include <gp_Vec.hxx>

namespace Slic3r {
namespace WallPattern {
namespace {

constexpr double kPi = 3.14159265358979323846;

double clampd(double v, double lo, double hi)
{
    return std::min(std::max(v, lo), hi);
}

double smoothstep(double t)
{
    t = clampd(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

bool same(double a, double b)
{
    return std::fabs(a - b) <= 1e-6;
}

// A number as the warnings print it, and a list of them on one line.
std::string fmt_num(double v)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.0f", v);
    return buf;
}

std::string join(const std::vector<std::string> &items)
{
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0)
            out += ", ";
        out += items[i];
    }
    return out;
}

double volume_of(const TopoDS_Shape &shape)
{
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props);
    return props.Mass();
}

double area_of(const TopoDS_Shape &shape)
{
    GProp_GProps props;
    BRepGProp::SurfaceProperties(shape, props);
    return props.Mass();
}

int solid_count(const TopoDS_Shape &shape)
{
    int n = 0;
    for (TopExp_Explorer ex(shape, TopAbs_SOLID); ex.More(); ex.Next())
        ++n;
    return n;
}

TopoDS_Shape unify(const TopoDS_Shape &shape)
{
    ShapeUpgrade_UnifySameDomain merger(shape, true, true, true);
    merger.Build();
    return merger.Shape();
}

// The wall frame point: origin + along*x + inward*y + Z*z.
gp_Pnt wall_point(const Wall &wall, double x, double y, double z)
{
    return gp_Pnt(wall.origin.X() + wall.along.X() * x + wall.inward.X() * y,
                  wall.origin.Y() + wall.along.Y() * x + wall.inward.Y() * y,
                  wall.origin.Z() + wall.along.Z() * x + wall.inward.Z() * y + z);
}

TopoDS_Shape slab_of(const Wall &wall)
{
    return BRepPrimAPI_MakeBox(gp_Ax2(wall.origin, gp_Dir(0, 0, 1), wall.along), wall.L, wall.W, wall.H).Shape();
}

// The x envelope of the sine: 1 everywhere, faded to 0 over a taper at each corner post. It is C1, so the
// derivative taken at a breakpoint is the same from either side.
struct Envelope {
    double L{0};
    double post_start{0};
    double post_end{0};
    double taper{1};
    bool   start{false};
    bool   end{false};

    double value(double x) const
    {
        double v = 1.0;
        if (start) {
            if (x <= post_start)
                v = 0.0;
            else if (x < post_start + taper)
                v = smoothstep((x - post_start) / taper);
        }
        if (end) {
            if (x >= L - post_end)
                v = 0.0;
            else if (x > L - post_end - taper)
                v = std::min(v, smoothstep((L - post_end - x) / taper));
        }
        return v;
    }

    double deriv(double x) const
    {
        double v = 0.0;
        if (start && x > post_start && x < post_start + taper) {
            const double t = (x - post_start) / taper;
            v = 6.0 * t * (1.0 - t) / taper;
        }
        if (end && x > L - post_end - taper && x < L - post_end) {
            const double t = (L - post_end - x) / taper;
            v -= 6.0 * t * (1.0 - t) / taper; // falling towards the end
        }
        return v;
    }
};

struct ZSegment {
    double z0{0}, z1{0};
    double c0{0}, c1{0}, c2{0}, c3{0};
};

std::vector<ZSegment> z_segments(double H, double base_h, double top_h, double ramp)
{
    std::vector<ZSegment> segs;
    auto push = [&segs](double z0, double z1, double c0, double c1, double c2, double c3) {
        if (z1 - z0 >= 1e-9)
            segs.push_back(ZSegment{z0, z1, c0, c1, c2, c3});
    };
    if (base_h > 0) {
        push(0.0, base_h, 0.0, 0.0, 0.0, 0.0);
        push(base_h, base_h + ramp, 0.0, 0.0, 1.0, 1.0);
    }
    const double start = base_h > 0 ? base_h + ramp : 0.0;
    const double end = top_h > 0 ? H - top_h - ramp : H;
    if (end > start)
        push(start, end, 1.0, 1.0, 1.0, 1.0);
    if (top_h > 0) {
        push(H - top_h - ramp, H - top_h, 1.0, 1.0, 0.0, 0.0);
        push(H - top_h, H, 0.0, 0.0, 0.0, 0.0);
    }
    return segs;
}

std::vector<double> x_breakpoints(double L, const Params &params)
{
    const double post_start = params.post + params.block_start;
    const double post_end = params.post + params.block_end;
    std::vector<double> xs{0.0, L};
    if (params.corner_start) {
        xs.push_back(post_start);
        xs.push_back(post_start + params.taper);
    }
    if (params.corner_end) {
        xs.push_back(L - post_end - params.taper);
        xs.push_back(L - post_end);
    }
    std::sort(xs.begin(), xs.end());
    xs.erase(std::unique(xs.begin(), xs.end(), [](double a, double b) { return std::fabs(a - b) < 1e-9; }), xs.end());
    return xs;
}

// The wave solid: the surface y = X(x)*g(z) over [0, L] x [0, H], extruded by W along inward.
TopoDS_Shape wave_solid(const Wall &wall, const Params &params, const Values &v)
{
    const double post_start = params.post + params.block_start;
    const double post_end = params.post + params.block_end;
    const Envelope env{wall.L, post_start, post_end, params.taper > 0 ? params.taper : 1e-9, params.corner_start,
                       params.corner_end};
    const double amp = v.amplitude;
    const double k = 2.0 * kPi / v.wavelength;
    const double x_lo = params.corner_start ? post_start : 0.0;
    const double x_hi = params.corner_end ? wall.L - post_end : wall.L;
    const double x_mid = (x_lo + x_hi) / 2.0;

    auto X = [&](double x) { return amp * env.value(x) * std::sin(k * (x - x_mid)); };
    auto dX = [&](double x) {
        const double s = std::sin(k * (x - x_mid));
        const double c = std::cos(k * (x - x_mid));
        return amp * (env.deriv(x) * s + env.value(x) * k * c);
    };

    // Each direction: its knots, and its Bezier control points as (abscissa, value) pairs sharing the joints.
    std::vector<double> knots_x, px, cx;
    const std::vector<double> brk = x_breakpoints(wall.L, params);
    const double step = v.wavelength / 8.0;
    for (size_t i = 0; i + 1 < brk.size(); ++i) {
        const double len = brk[i + 1] - brk[i];
        const int    m   = std::max(1, static_cast<int>(std::ceil(len / step)));
        const double h   = len / m;
        for (int s = 0; s < m; ++s) {
            const double x0 = brk[i] + s * h;
            const double x1 = x0 + h;
            if (px.empty()) {
                knots_x.push_back(x0);
                px.push_back(x0);
                cx.push_back(X(x0));
            }
            knots_x.push_back(x1);
            px.insert(px.end(), {x0 + h / 3.0, x1 - h / 3.0, x1});
            cx.insert(cx.end(), {X(x0) + dX(x0) * h / 3.0, X(x1) - dX(x1) * h / 3.0, X(x1)});
        }
    }

    std::vector<double> knots_z, pz, cg;
    for (const ZSegment &seg : z_segments(wall.H, params.base_h, params.top_h, params.ramp)) {
        const double h = seg.z1 - seg.z0;
        if (pz.empty()) {
            knots_z.push_back(seg.z0);
            pz.push_back(seg.z0);
            cg.push_back(seg.c0);
        }
        knots_z.push_back(seg.z1);
        pz.insert(pz.end(), {seg.z0 + h / 3.0, seg.z1 - h / 3.0, seg.z1});
        cg.insert(cg.end(), {seg.c1, seg.c2, seg.c3});
    }

    TColgp_Array2OfPnt poles(1, int(px.size()), 1, int(pz.size()));
    for (size_t i = 0; i < px.size(); ++i)
        for (size_t j = 0; j < pz.size(); ++j)
            poles(int(i) + 1, int(j) + 1) = wall_point(wall, px[i], cx[i] * cg[j], pz[j]);

    auto knot_array = [](const std::vector<double> &values) {
        const int nb = int(values.size());
        TColStd_Array1OfReal    knots(1, nb);
        TColStd_Array1OfInteger mults(1, nb);
        for (int i = 1; i <= nb; ++i) {
            knots(i) = values[size_t(i - 1)];
            mults(i) = (i == 1 || i == nb) ? 4 : 3;
        }
        return std::make_pair(knots, mults);
    };
    const auto ku = knot_array(knots_x);
    const auto kv = knot_array(knots_z);

    const Handle(Geom_BSplineSurface) surface =
        new Geom_BSplineSurface(poles, ku.first, kv.first, ku.second, kv.second, 3, 3);
    const TopoDS_Face face  = BRepBuilderAPI_MakeFace(surface, 1e-7).Face();
    TopoDS_Shape      solid = BRepPrimAPI_MakePrism(face, gp_Vec(wall.inward) * wall.W).Shape();
    if (volume_of(solid) < 0)
        solid.Reverse();
    return solid;
}

// A 2D frame on the picked face: origin on the face, u along the wall, v into the wall from that face.
struct FaceFrame {
    gp_Pnt origin;
    gp_Dir u;
    gp_Dir v;

    gp_Pnt map(double x, double y) const
    {
        return gp_Pnt(origin.X() + u.X() * x + v.X() * y, origin.Y() + u.Y() * x + v.Y() * y,
                      origin.Z() + u.Z() * x + v.Z() * y);
    }
};

TopoDS_Edge void_arc(const FaceFrame &frame, const gp_Pnt &right, const gp_Pnt &apex, const gp_Pnt &left,
                     const Values &v)
{
    if (std::fabs(v.rx - v.ry) < 1e-9) {
        GC_MakeArcOfCircle arc(right, apex, left);
        if (!arc.IsDone())
            throw std::invalid_argument("the void arc could not be built");
        return BRepBuilderAPI_MakeEdge(arc.Value()).Edge();
    }
    const gp_Pnt centre = frame.map(0, v.depth - v.ry);
    const double major = std::max(v.rx, v.ry);
    const double minor = std::min(v.rx, v.ry);
    // The major axis is whichever of the two wall directions carries the larger radius.
    const gp_Dir major_dir = v.rx >= v.ry ? frame.u : frame.v;
    const gp_Elips ellipse(gp_Ax2(centre, gp_Dir(0, 0, 1), major_dir), major, minor);
    const double ur = ElCLib::Parameter(ellipse, right);
    const double ul = ElCLib::Parameter(ellipse, left);
    const double ua = ElCLib::Parameter(ellipse, apex);
    // Trimmed counter-clockwise from whichever end has the crown of the void on the way to the other.
    auto ahead = [](double from, double to) { return std::fmod(to - from + 4.0 * kPi, 2.0 * kPi); };
    const bool from_right = ahead(ur, ua) < ahead(ur, ul);
    const Handle(Geom_TrimmedCurve) trimmed =
        new Geom_TrimmedCurve(new Geom_Ellipse(ellipse), from_right ? ur : ul, from_right ? ul : ur);
    return BRepBuilderAPI_MakeEdge(trimmed).Edge();
}

TopoDS_Shape omega_void(const Wall &wall, double xc, int side, const Values &v, const Params &params)
{
    // Flush with the wall's bottom and top where there is no band: what the wall stands on or carries is not cut.
    const double z0 = params.base_h;
    const double z1 = wall.H - params.top_h;
    if (z1 <= z0)
        throw std::invalid_argument("the straight bands cover the whole height");

    FaceFrame frame;
    frame.u = wall.along;
    frame.v = side == 0 ? wall.inward : gp_Dir(wall.inward).Reversed();
    frame.origin = wall_point(wall, xc, side == 0 ? 0.0 : wall.W, z0);

    const double half = v.mouth / 2.0;
    const double cy = v.depth - v.ry;
    const double Pu = half / v.rx;
    const double Pv = -cy / v.ry;
    const double d = std::hypot(Pu, Pv);
    if (d <= 1.0)
        throw std::invalid_argument("the void mouth is inside the ellipse");
    const double theta = std::atan2(Pv, Pu) + std::acos(1.0 / d);
    const gp_Pnt tr(frame.map(v.rx * std::cos(theta), cy + v.ry * std::sin(theta)));
    const gp_Pnt tl(frame.map(-v.rx * std::cos(theta), cy + v.ry * std::sin(theta)));
    const gp_Pnt apex(frame.map(0, v.depth));

    BRepBuilderAPI_MakeWire wire;
    wire.Add(BRepBuilderAPI_MakeEdge(frame.map(-half, -0.6), frame.map(half, -0.6)).Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(frame.map(half, -0.6), frame.map(half, 0)).Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(frame.map(half, 0), tr).Edge());
    wire.Add(void_arc(frame, tr, apex, tl, v));
    wire.Add(BRepBuilderAPI_MakeEdge(tl, frame.map(-half, 0)).Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(frame.map(-half, 0), frame.map(-half, -0.6)).Edge());
    if (!wire.IsDone())
        throw std::invalid_argument("the void outline could not be closed");

    const TopoDS_Face face = BRepBuilderAPI_MakeFace(wire.Wire()).Face();
    return BRepPrimAPI_MakePrism(face, gp_Vec(0, 0, 1) * (z1 - z0)).Shape();
}

// A mouse ear on every outer corner of the part's footprint on the bed, so that a wall turning at its end is held
// down along with the wall it turns into.
TopoDS_Shape mouse_ears(const TopoDS_Shape &shape, const TopoDS_Shape &body, const Params &params)
{
    if ((!params.corner_start && !params.corner_end) || params.ear_r <= 0 || params.ear_h <= 0)
        return shape;

    Bnd_Box box;
    BRepBndLib::AddOptimal(body, box, false, false);
    if (box.IsVoid())
        return shape;
    const double zmin = box.CornerMin().Z();

    // The outer corners are the convex vertices of the outer wires of the faces lying on the bed.
    std::vector<gp_Pnt> corners;
    for (TopExp_Explorer ex(body, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face face = TopoDS::Face(ex.Current());
        if (BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane)
            continue;
        Bnd_Box fbox;
        BRepBndLib::AddOptimal(face, fbox, false, false);
        if (std::fabs(fbox.CornerMin().Z() - zmin) > 1e-6 || std::fabs(fbox.CornerMax().Z() - zmin) > 1e-6)
            continue;

        std::vector<gp_Pnt> pts;
        std::vector<bool>   lines;
        BRepTools_WireExplorer explorer(BRepTools::OuterWire(face), face);
        for (; explorer.More(); explorer.Next()) {
            pts.push_back(BRep_Tool::Pnt(TopoDS::Vertex(explorer.CurrentVertex())));
            lines.push_back(BRepAdaptor_Curve(explorer.Current()).GetType() == GeomAbs_Line);
        }
        const size_t n = pts.size();
        if (n < 3)
            continue;

        // Signed area of the polygon, so that "convex" means the same turn as the whole outline.
        double area = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const gp_Pnt &a = pts[i];
            const gp_Pnt &b = pts[(i + 1) % n];
            area += a.X() * b.Y() - b.X() * a.Y();
        }
        area *= 0.5;
        if (std::fabs(area) < 1e-9)
            continue;
        const double sign = area > 0.0 ? 1.0 : -1.0;

        for (size_t i = 0; i < n; ++i) {
            if (!lines[i] || !lines[(i + n - 1) % n])
                continue;
            const gp_Vec a(pts[(i + n - 1) % n], pts[i]);
            const gp_Vec b(pts[i], pts[(i + 1) % n]);
            const gp_Vec a2(a.X(), a.Y(), 0.0);
            const gp_Vec b2(b.X(), b.Y(), 0.0);
            const double cross = a2.Crossed(b2).Z();
            if (cross * sign <= 0.0 || std::fabs(cross) <= 0.5 * a2.Magnitude() * b2.Magnitude())
                continue;
            const bool used = std::any_of(corners.begin(), corners.end(),
                                          [&](const gp_Pnt &c) { return c.Distance(pts[i]) <= 1e-6; });
            if (!used)
                corners.push_back(pts[i]);
        }
    }
    if (corners.empty())
        return shape;

    TopoDS_Shape result = shape;
    for (const gp_Pnt &corner : corners) {
        const TopoDS_Shape ear = BRepPrimAPI_MakeCylinder(
            gp_Ax2(gp_Pnt(corner.X(), corner.Y(), zmin), gp_Dir(0, 0, 1)), params.ear_r, params.ear_h).Shape();
        result = BRepAlgoAPI_Fuse(result, ear).Shape();
    }
    return unify(result);
}

} // namespace

Values resolve(const Params &params, double L, double W, double H)
{
    if (L <= 0 || W <= 0 || H <= 0)
        throw std::invalid_argument("L, W and H must all be positive");
    if (params.base_h < 0 || params.top_h < 0)
        throw std::invalid_argument("base_h and top_h must not be negative");
    if (params.amplitude < 0 || params.wavelength < 0 || params.rx < 0 || params.ry < 0 || params.mouth < 0
        || params.depth < 0 || params.pitch < 0 || params.ramp < 0 || params.post < 0 || params.taper < 0
        || params.ear_r < 0 || params.ear_h < 0)
        throw std::invalid_argument("pattern dimensions must not be negative");

    const bool omega = params.style != Style::Sine;
    if (!omega && (params.base_h > 0 || params.top_h > 0) && params.ramp < 0.5)
        throw std::invalid_argument("the band ramp must be at least 0.5 mm");
    if (!omega && params.wavelength > 0 && params.wavelength < 2)
        throw std::invalid_argument("the wavelength must be at least 2 mm");
    if (omega && params.pitch > 0 && params.pitch < 1)
        throw std::invalid_argument("the void pitch must be at least 1 mm");
    const double preset_depth = params.style == Style::L3 ? W - 3.0 : W - 1.2;
    const double preset_pitch = params.style == Style::L3 ? 6.12 : 5.65;

    Values v;
    if (!omega) {
        const double wave_h = H - params.base_h - params.top_h;
        if (wave_h <= 0)
            throw std::invalid_argument("the straight bands leave no room for the wave");
        if (wave_h < params.ramp * ((params.base_h > 0 ? 1 : 0) + (params.top_h > 0 ? 1 : 0)))
            throw std::invalid_argument("the ramp does not fit between the straight bands");
        const double post_start = params.post + params.block_start;
        const double post_end = params.post + params.block_end;
        const double x_lo = params.corner_start ? post_start : 0.0;
        const double x_hi = params.corner_end ? L - post_end : L;
        if (x_hi - x_lo <= (params.corner_start ? params.taper : 0.0) + (params.corner_end ? params.taper : 0.0))
            throw std::invalid_argument("the wall is too short for the corner tapers");
        v.amplitude = params.amplitude > 0
                              ? params.amplitude
                              : clampd(0.022 * wave_h * std::sqrt(L / 100.0), 0.5, 4.5);
        v.wavelength = params.wavelength > 0
                              ? params.wavelength
                              : std::max(10.0, std::ceil(std::sqrt(4.0 * kPi * kPi * v.amplitude * 1.5)));
    } else {
        v.rx = params.rx > 0 ? params.rx : 2.5;
        v.ry = params.ry > 0 ? params.ry : 2.5;
        v.mouth = params.mouth > 0 ? params.mouth : 0.6;
        v.depth = params.depth > 0 ? params.depth : preset_depth;
        v.pitch = params.pitch > 0 ? params.pitch : preset_pitch;
        if (v.depth <= 2.0 * v.ry)
            throw std::invalid_argument("the void is not deep enough for its ellipse");
        if (W - v.depth < 0.4)
            throw std::invalid_argument("the wall would be left thinner than 0.4 mm");
        if (v.mouth <= 0 || v.mouth >= 2.0 * v.rx)
            throw std::invalid_argument("the mouth must be between 0 and the void width");
        if (v.pitch <= 0)
            throw std::invalid_argument("the void pitch must be positive");
        if (2.0 * v.depth > W && v.pitch - 2.0 * v.rx < 0.4)
            throw std::invalid_argument("the voids would cut the wall apart");
        if (H - params.base_h - params.top_h < 1.0)
            throw std::invalid_argument("the straight bands leave no room for the voids");

        const double post_start = params.post + params.block_start;
        const double post_end = params.post + params.block_end;
        const double margin_start = params.corner_start ? std::max(v.rx + 3.0, post_start + v.rx) : v.rx + 3.0;
        const double margin_end = params.corner_end ? std::max(v.rx + 3.0, post_end + v.rx) : v.rx + 3.0;
        const double span = L - margin_start - margin_end;
        if (span < 0)
            throw std::invalid_argument("the wall is too short for the corner margins");
        const int n = static_cast<int>(std::floor(span / v.pitch + 1e-9)) + 1;
        const double first = margin_start + (span - (n - 1) * v.pitch) / 2.0;
        v.centres.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
            v.centres.push_back(first + i * v.pitch);
    }

    if (omega) {
        std::vector<std::string> items;
        if (std::fabs(L - 200.0) > 2.0)
            items.push_back("L " + fmt_num(L) + " (tested 200)");
        if (std::fabs(H - 60.0) > 2.0)
            items.push_back("H " + fmt_num(H) + " (tested 60)");
        if (std::fabs(W - 10.0) > 1.0)
            items.push_back("W " + fmt_num(W) + " (tested 10)");
        if (params.base_h > 0 || params.top_h > 0)
            items.push_back("flat bands");
        if (!items.empty())
            v.warnings.push_back("omega untested at " + join(items));
        if (v.mouth < 0.4)
            v.warnings.push_back("a mouth below 0.4 mm may close");
        if (!same(v.rx, 2.5) || !same(v.ry, 2.5) || !same(v.mouth, 0.6) || !same(v.depth, preset_depth)
            || !same(v.pitch, preset_pitch))
            v.warnings.push_back("these void dimensions are not tested");
    } else {
        std::vector<std::string> items;
        if (L < 100.0 || L > 200.0)
            items.push_back("L " + fmt_num(L) + " (tested 100-200)");
        if (H < 30.0 || H > 140.0)
            items.push_back("H " + fmt_num(H) + " (tested 30-140)");
        if (std::fabs(W - 10.0) > 1.0)
            items.push_back("W " + fmt_num(W) + " (tested 10)");
        if (params.base_h > 6.0 || params.top_h > 6.0)
            items.push_back("bands above 6 mm");
        if (!items.empty())
            v.warnings.push_back("sine untested at " + join(items));
        if (params.base_h > 0 || params.top_h > 0)
            v.warnings.push_back("flat bands cost about 0.2 mm lift");
        if (L > 150.0 && H > 100.0)
            v.warnings.push_back("at L 200, H 140 the best sine tested still lifted 0.4 mm");
        if (v.amplitude < 0.5 || v.amplitude > 4.5)
            v.warnings.push_back("amplitude is outside the measured 0.5-4.5 mm");
        if (v.wavelength * v.wavelength / (4.0 * kPi * kPi * v.amplitude) < 1.0)
            v.warnings.push_back("crest radius is below 1 mm");
    }
    if (params.corner_start || params.corner_end)
        v.warnings.push_back("corners: the tested ring (straight posts, no ears) lifted 0.4 mm, limit 0.2");
    return v;
}

Wall measure(const TopoDS_Shape &body, const TopoDS_Face &face)
{
    BRepAdaptor_Surface adaptor(face);
    if (adaptor.GetType() != GeomAbs_Plane)
        throw std::invalid_argument("the picked face is not planar");
    const gp_Pln plane = adaptor.Plane();
    gp_Dir n = plane.Axis().Direction();
    if (!plane.Position().Direct())
        n.Reverse();
    if (face.Orientation() == TopAbs_REVERSED)
        n.Reverse();
    if (std::fabs(n.Z()) >= 1e-6)
        throw std::invalid_argument("the picked face is not vertical");

    const gp_Dir inward(-n.X(), -n.Y(), 0.0);
    Wall wall;
    wall.inward = inward;
    wall.along = inward ^ gp_Dir(0, 0, 1);

    double smin = 1e30, smax = -1e30, zmin = 1e30, zmax = -1e30, d = 0.0;
    bool any = false;
    for (TopExp_Explorer ex(face, TopAbs_VERTEX); ex.More(); ex.Next()) {
        const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(ex.Current()));
        const double s  = gp_Vec(p.XYZ()).Dot(gp_Vec(wall.along));
        const double di = gp_Vec(p.XYZ()).Dot(gp_Vec(inward));
        smin = std::min(smin, s);
        smax = std::max(smax, s);
        zmin = std::min(zmin, p.Z());
        zmax = std::max(zmax, p.Z());
        d = di;
        any = true;
    }
    if (!any)
        throw std::invalid_argument("the picked face has no vertices");
    wall.L = smax - smin;
    wall.H = zmax - zmin;
    if (wall.L <= 0 || wall.H <= 0)
        throw std::invalid_argument("the picked face has no extent");
    wall.origin = gp_Pnt(wall.along.X() * smin + inward.X() * d, wall.along.Y() * smin + inward.Y() * d,
                         wall.along.Z() * smin + inward.Z() * d + zmin);

    const double full = wall.L * wall.H;
    // A face notched by the thin mouse ears of an earlier pattern still is the wall's face.
    if (std::fabs(area_of(face) - full) > std::max(1e-3 * full, 8.0))
        throw std::invalid_argument("the picked face is not a plain rectangle");

    IntCurvesFace_ShapeIntersector intersector;
    intersector.Load(body, 1e-7);
    intersector.Perform(gp_Lin(wall_point(wall, wall.L / 2.0, 0, wall.H / 2.0), wall.inward), -1e-3, 1e7);
    bool found = false;
    for (int i = 1; i <= intersector.NbPnt(); ++i) {
        const double par = intersector.WParameter(i);
        if (par > 1e-6 && (!found || par < wall.W)) {
            wall.W = par;
            found = true;
        }
    }
    if (!found)
        throw std::invalid_argument("the wall has no thickness behind the picked face");
    if (wall.L < wall.W)
        throw std::invalid_argument("pick a long face of the wall");

    BRepAlgoAPI_Common common(body, slab_of(wall));
    common.Build();
    const double volume = wall.L * wall.W * wall.H;
    if (std::fabs(volume_of(common.Shape()) - volume) > 1e-3 * volume)
        throw std::invalid_argument("the wall is not a solid full slab");

    // A corner: the body goes on past the end of the wall, or turns there instead of ending flat.
    const double mz = wall.H / 2.0;
    BRepClass3d_SolidClassifier classifier(body);
    auto inside = [&](double x, double y) {
        classifier.Perform(wall_point(wall, x, y, mz), 1e-7);
        return classifier.State() == TopAbs_IN;
    };
    wall.corner_start = inside(-0.5, wall.W / 2.0) || inside(0.5, wall.W + 0.5) || inside(0.5, -0.5);
    wall.corner_end =
        inside(wall.L + 0.5, wall.W / 2.0) || inside(wall.L - 0.5, wall.W + 0.5) || inside(wall.L - 0.5, -0.5);
    if (!wall.corner_start && !wall.corner_end)
        return wall;

    // The picked face may be the inner one, which stops at the inner corner: run the wall out to where the body
    // goes on, so that both long faces give the wall between the two outer corners.
    {
        IntCurvesFace_ShapeIntersector reach;
        reach.Load(body, 1e-7);
        auto past = [&](double x0, double dir) {
            reach.Perform(gp_Lin(wall_point(wall, x0, wall.W / 2.0, mz), gp_Dir(gp_Vec(wall.along) * dir)), -1e-3, 1e7);
            double ext = 0.0;
            for (int i = 1; i <= reach.NbPnt(); ++i) {
                const double par = reach.WParameter(i);
                if (par > 1e-6 && (ext <= 0.0 || par < ext))
                    ext = par;
            }
            if (ext <= 0.0)
                return 0.0;
            ext += 1e-3;
            return ext <= 3.0 * wall.W ? ext : 0.0; // further out, the wall simply carries on
        };
        const double ext_start =
            wall.corner_start && inside(-0.5, wall.W / 2.0) ? past(-1e-3, -1.0) : 0.0;
        const double ext_end =
            wall.corner_end && inside(wall.L + 0.5, wall.W / 2.0) ? past(wall.L + 1e-3, 1.0) : 0.0;
        if (ext_start > 0.0 || ext_end > 0.0) {
            Wall longer = wall;
            longer.origin.Translate(gp_Vec(wall.along) * (-ext_start));
            longer.L = wall.L + ext_start + ext_end;
            BRepAlgoAPI_Common slab(body, slab_of(longer));
            slab.Build();
            const double volume = longer.L * longer.W * longer.H;
            if (std::fabs(volume_of(slab.Shape()) - volume) > 1e-3 * volume)
                return wall; // not a full slab once lengthened: keep the face as it is
            wall = longer;
        }
    }

    // The crossing wall of a corner, on each of the two sides of the wall at that end.
    struct Side {
        bool   material{false};
        double block{0};
    };
    auto side_of = [&](bool start, double y) {
        Side side;
        side.material = inside(start ? 0.5 : wall.L - 0.5, y);
        if (!side.material)
            return side;
        IntCurvesFace_ShapeIntersector cross;
        cross.Load(body, 1e-7);
        cross.Perform(gp_Lin(wall_point(wall, start ? -1.0 : wall.L + 1.0, y, mz),
                             gp_Dir(gp_Vec(wall.along) * (start ? 1.0 : -1.0))),
                      -1e-3, 1e7);
        for (int i = 1; i <= cross.NbPnt(); ++i) {
            const double par = cross.WParameter(i);
            if (par <= 1.0 + 1e-6)
                continue; // the body is entered here
            const double block = par - 1.0;
            if (side.block <= 0.0 || block < side.block)
                side.block = block;
        }
        return side;
    };
    const Side s_back = side_of(true, wall.W + 0.5);
    const Side s_front = side_of(true, -0.5);
    const Side e_back = side_of(false, wall.W + 0.5);
    const Side e_front = side_of(false, -0.5);
    wall.block_start = std::max(s_back.block, s_front.block);
    wall.block_end = std::max(e_back.block, e_front.block);
    const bool any_front = s_front.material || e_front.material;
    const bool any_back = s_back.material || e_back.material;

    // Only the outer face has the part's material on one and the same side at both corners: take its frame.
    bool flip = false;
    if (any_front && !any_back)
        flip = true;
    else if (!(any_back && !any_front))
        flip = !(wall.inward.X() > 1e-9 || (std::fabs(wall.inward.X()) <= 1e-9 && wall.inward.Y() > 0));
    if (flip) {
        Wall flipped;
        flipped.origin = wall_point(wall, wall.L, wall.W, 0.0);
        flipped.inward = gp_Dir(wall.inward).Reversed();
        flipped.along = gp_Dir(wall.along).Reversed();
        flipped.L = wall.L;
        flipped.W = wall.W;
        flipped.H = wall.H;
        flipped.corner_start = wall.corner_end;
        flipped.corner_end = wall.corner_start;
        flipped.block_start = wall.block_end;
        flipped.block_end = wall.block_start;
        wall = flipped;
    }
    return wall;
}

Params with_corners(const Params &params, const Wall &wall)
{
    Params p = params;
    p.corner_start = p.corner_start || wall.corner_start;
    p.corner_end = p.corner_end || wall.corner_end;
    p.block_start = wall.block_start;
    p.block_end = wall.block_end;
    return p;
}

std::vector<std::pair<TopoDS_Face, Wall>> long_walls(const TopoDS_Shape &body)
{
    std::vector<std::pair<TopoDS_Face, Wall>> walls;
    for (TopExp_Explorer ex(body, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face face = TopoDS::Face(ex.Current());
        // Cheap rejects before measure(), which cuts solids.
        if (BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane || area_of(face) < 70.0 * 10.0)
            continue;
        try {
            const Wall w = measure(body, face);
            if (w.L < 70.0 || w.W > 14.0 || w.L < 6.0 * w.W || w.H < 10.0)
                continue;
            // At 6.2 mm and below no omega preset fits, and the sine takes only a wall that is its whole body.
            if (w.W <= 6.2 && volume_of(body) - w.L * w.W * w.H > 1e-3 * w.L * w.W * w.H)
                continue;
            const gp_Pnt centre = wall_point(w, w.L / 2.0, w.W / 2.0, w.H / 2.0);
            const bool   seen   = std::any_of(walls.begin(), walls.end(), [&](const auto &other) {
                const Wall &o = other.second;
                return wall_point(o, o.L / 2.0, o.W / 2.0, o.H / 2.0).Distance(centre) < 1e-3;
            });
            if (!seen)
                walls.emplace_back(face, w);
        } catch (const std::invalid_argument &) {
            // this face is not the long face of a wall
        }
    }
    return walls;
}

TopoDS_Shape apply(const TopoDS_Shape &body, const TopoDS_Face &face, const Params &params, Values *values)
{
    const Wall wall = measure(body, face);
    const Params p = with_corners(params, wall);
    const Values v = resolve(p, wall.L, wall.W, wall.H);
    if (values != nullptr)
        *values = v;

    TopoDS_Shape result;
    if (p.style == Style::Sine) {
        const TopoDS_Shape wave = wave_solid(wall, p, v);
        if (volume_of(body) - wall.L * wall.W * wall.H < 1e-3) {
            result = wave;
        } else {
            BRepAlgoAPI_Cut cut(body, slab_of(wall));
            cut.Build();
            BRepAlgoAPI_Fuse fuse(cut.Shape(), wave);
            fuse.Build();
            result = unify(fuse.Shape());
        }
    } else {
        TopoDS_Compound voids;
        BRep_Builder builder;
        builder.MakeCompound(voids);
        for (size_t i = 0; i < v.centres.size(); ++i) {
            const int side = (static_cast<int>(i) + p.first_side) % 2;
            builder.Add(voids, omega_void(wall, v.centres[i], side, v, p));
        }
        if (v.centres.empty())
            throw std::invalid_argument("the wall is too short for any void");
        BRepAlgoAPI_Cut cut(body, voids);
        cut.Build();
        result = cut.Shape();
    }

    result = mouse_ears(result, body, p);

    if (solid_count(result) != 1)
        throw std::invalid_argument("the result is not one solid");
    BRepCheck_Analyzer analyzer(result);
    if (!analyzer.IsValid())
        throw std::invalid_argument("the result is not a valid shape");
    for (TopExp_Explorer ex(result, TopAbs_SOLID); ex.More(); ex.Next())
        return ex.Current();
    throw std::invalid_argument("the result is not one solid");
}

} // namespace WallPattern
} // namespace Slic3r
