#include "libslic3r/CAD/SketchEngine.hpp"
#include <BRepBuilderAPI_TransitionMode.hxx>
#include <string>
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/I18N.hpp"

#include <Standard_Handle.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <GeomAbs_JoinType.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <Standard_TypeDef.hxx>
#include <TopAbs_Orientation.hxx>
#include <Poly_Triangle.hxx>
#include <TopAbs_State.hxx>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <GeomAbs_CurveType.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <TopoDS_Vertex.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GC_MakeArcOfEllipse.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <NCollection_Array1.hxx>
#include <gp_Circ.hxx>
#include <gp_Elips.hxx>
#include <gp_Ax2.hxx>
#include <gp_Pln.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepOffsetAPI_MakeOffset.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepOffsetAPI_MakePipe.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepTools.hxx>
#include <NCollection_List.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Tool.hxx>
#include <Poly_Triangulation.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <ShapeFix_Face.hxx>
#include <GeomAbs_Shape.hxx>
#include <Standard_Failure.hxx>
#include <Precision.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Wire.hxx>
#include <GeomAPI_IntCS.hxx>
#include <map>
#include <atomic>
#include <math.h>
#include <tuple>
#include <stdexcept>
#include <vector>
#include <utility>

class Geom_TrimmedCurve;

namespace Slic3r {

// Single source of truth for the weld tolerance the viewport and the kernel share. Defaults ON
// so headless/kernel-only callers keep welding. It is the DOCUMENT's setting
// (CadDocument::auto_close_loops, saved with the recipe), pushed in by CadDocument::recompute:
// the same project must rebuild into the same solid on every machine. Atomic because the GUI
// rebuilds on a worker thread while the viewport reads it.
static std::atomic<bool> s_auto_close{true};

double sketch_join_tol() { return s_auto_close.load() ? kSketchJoinTol : 0.0; }
void   set_sketch_auto_close(bool on) { s_auto_close.store(on); }

// ---- SketchPlane ----

SketchPlane SketchPlane::from_face(const TopoDS_Face& face)
{
    SketchPlane sp;
    // Use the first triangulation vertex + face normal
    TopLoc_Location loc;
    Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
    if (!tri.IsNull() && tri->NbNodes() > 0) {
        gp_Pnt p = tri->Node(1).Transformed(loc.Transformation());
        sp.origin = Vec3d(p.X(), p.Y(), p.Z());
    }
    // Compute normal from BRep face
    BRepAdaptor_Surface surf(face);
    if (surf.GetType() != GeomAbs_Plane) {
        // Fallback: try to use the first uv point
        double u1 = surf.FirstUParameter(), v1 = surf.FirstVParameter();
        gp_Pnt pt; gp_Vec du, dv;
        surf.D1(u1, v1, pt, du, dv);
        gp_Dir n = gp_Dir(du.Crossed(dv));
        sp.normal = Vec3d(n.X(), n.Y(), n.Z());
        sp.x_axis = Vec3d(du.X(), du.Y(), du.Z()).normalized();
        sp.y_axis = sp.normal.cross(sp.x_axis).normalized();
        return sp;
    }
    // Plane face — use the plane directly
    gp_Pln pln = surf.Plane();
    sp.origin = Vec3d(pln.Location().X(), pln.Location().Y(), pln.Location().Z());
    gp_Dir n = pln.Axis().Direction();
    sp.normal = Vec3d(n.X(), n.Y(), n.Z());
    gp_Dir xd = pln.XAxis().Direction();
    sp.x_axis = Vec3d(xd.X(), xd.Y(), xd.Z());
    sp.y_axis = sp.normal.cross(sp.x_axis).normalized();
    return sp;
}

Vec2d SketchPlane::project(const Vec3d& ray_origin, const Vec3d& ray_dir) const
{
    double denom = ray_dir.dot(normal);
    if (std::abs(denom) < 1e-12)
        return {0, 0}; // ray parallel to plane
    double t = (origin - ray_origin).dot(normal) / denom;
    if (t < 0)
        return {0, 0}; // behind camera
    Vec3d hit = ray_origin + t * ray_dir;
    Vec3d local = hit - origin;
    return {local.dot(x_axis), local.dot(y_axis)};
}

Vec3d SketchPlane::to_world(const Vec2d& pt) const
{
    return origin + x_axis * pt.x() + y_axis * pt.y();
}

// ---- SketchProfile ----

TopoDS_Wire SketchProfile::to_occt_wire(const SketchPlane& plane) const
{
    if (points.size() < 2)
        throw std::runtime_error(_u8L("Profile has fewer than 2 points"));

    BRepBuilderAPI_MakeWire builder;
    for (size_t i = 0; i < points.size(); ++i) {
        Vec3d a3 = plane.to_world(points[i]);
        Vec3d b3 = plane.to_world(points[(i + 1) % points.size()]);
        gp_Pnt pa(a3.x(), a3.y(), a3.z());
        gp_Pnt pb(b3.x(), b3.y(), b3.z());
        builder.Add(BRepBuilderAPI_MakeEdge(pa, pb).Edge());
    }
    builder.Build();
    if (!builder.IsDone())
        throw std::runtime_error(_u8L("Failed to build wire from profile"));
    return builder.Wire();
}

// ---- SketchEngine ----

TopoDS_Shape SketchEngine::make_prism(const TopoDS_Shape& base, const gp_Vec& vec)
{
    if (vec.Magnitude() < 1e-9) throw std::runtime_error(_u8L("extrude depth is zero"));
    BRepPrimAPI_MakePrism prism(base, vec);
    if (!prism.IsDone()) throw std::runtime_error(_u8L("extrude failed"));
    return prism.Shape();
}

static TopoDS_Shape extrude_face_internal(const TopoDS_Face& face, const gp_Dir& dir, double length, bool symmetric)
{
    if (symmetric) {
        gp_Vec halfVec = gp_Vec(dir) * (length / 2.0);
        BRepAlgoAPI_Fuse fuse(SketchEngine::make_prism(face, halfVec), SketchEngine::make_prism(face, -halfVec));
        if (!fuse.IsDone()) throw std::runtime_error(_u8L("Fuse failed"));
        return fuse.Shape();
    }
    return SketchEngine::make_prism(face, gp_Vec(dir) * length);
}

TopoDS_Shape SketchEngine::make_extrude(const TopoDS_Wire& wire, const SketchPlane& plane,
                                        double length, bool symmetric, double taper_deg)
{
    BRepBuilderAPI_MakeFace fm(wire);
    if (!fm.IsDone()) throw std::runtime_error(_u8L("Failed to make face from wire"));
    return make_extrude(fm.Face(), plane, length, symmetric, taper_deg);
}

TopoDS_Shape SketchEngine::make_extrude(const TopoDS_Face& face, const SketchPlane& plane,
                                        double length, bool symmetric, double /*taper_deg*/)
{
    gp_Dir dir(plane.normal.x(), plane.normal.y(), plane.normal.z());
    return extrude_face_internal(face, dir, length, symmetric);
}

TopoDS_Shape SketchEngine::make_extrude_two_sided(const TopoDS_Wire& wire, const SketchPlane& plane,
                                                  double up, double down)
{
    BRepBuilderAPI_MakeFace fm(wire);
    if (!fm.IsDone()) throw std::runtime_error(_u8L("Failed to make face from wire"));
    return make_extrude_two_sided(fm.Face(), plane, up, down);
}

TopoDS_Shape SketchEngine::make_extrude_two_sided(const TopoDS_Face& face, const SketchPlane& plane,
                                                  double up, double down)
{
    gp_Dir dir(plane.normal.x(), plane.normal.y(), plane.normal.z());
    const double u = std::abs(up), d = std::abs(down);
    if (d < 1e-9) return make_prism(face, gp_Vec(dir) *  u);
    if (u < 1e-9) return make_prism(face, gp_Vec(dir) * -d);
    BRepAlgoAPI_Fuse fuse(make_prism(face, gp_Vec(dir) * u), make_prism(face, gp_Vec(dir) * -d));
    if (!fuse.IsDone()) throw std::runtime_error(_u8L("two-sided extrude fuse failed"));
    return fuse.Shape();
}

TopoDS_Shape SketchEngine::make_extrude_taper(const TopoDS_Wire& wire, const SketchPlane& plane,
                                              double length, double taper_deg)
{
    gp_Dir dir(plane.normal.x(), plane.normal.y(), plane.normal.z());
    auto straight = [&]() -> TopoDS_Shape {
        BRepBuilderAPI_MakeFace fm(wire);
        if (!fm.IsDone()) throw std::runtime_error(_u8L("Failed to make face from wire"));
        return make_prism(fm.Face(), gp_Vec(dir) * length);
    };
    if (std::abs(taper_deg) >= 89.0 || std::abs(length) < 1e-9) return straight();
    const double off = length * std::tan(taper_deg * M_PI / 180.0);
    if (std::abs(off) < 1e-7) return straight();
    try {
        // 1) offset the planar base wire in its own plane by `off`
        // Sharp (intersection) joins: arc joins round the convex corners of an outward offset, so the top of a tapered
        // polygon came out short of the exact frustum. Arc joins remain the fallback.
        TopoDS_Shape offShape;
        for (GeomAbs_JoinType join : {GeomAbs_Intersection, GeomAbs_Arc}) {
            BRepOffsetAPI_MakeOffset mko(wire, join);
            mko.Perform(off);
            if (mko.IsDone() && !mko.Shape().IsNull()) { offShape = mko.Shape(); break; }
        }
        if (offShape.IsNull()) return straight();
        TopoDS_Wire topFlat;
        if (offShape.ShapeType() == TopAbs_WIRE) topFlat = TopoDS::Wire(offShape);
        else { for (TopExp_Explorer ex(offShape, TopAbs_WIRE); ex.More(); ex.Next()) { topFlat = TopoDS::Wire(ex.Current()); break; } }
        if (topFlat.IsNull()) return straight();
        // 2) lift it along the normal by `length`
        gp_Trsf tr; tr.SetTranslation(gp_Vec(dir) * length);
        BRepBuilderAPI_Transform xf(topFlat, tr, true);
        TopoDS_Wire topWire = TopoDS::Wire(xf.Shape());
        // 3) loft base -> top into a solid
        BRepOffsetAPI_ThruSections loft(true /*solid*/, false /*ruled*/);
        loft.AddWire(wire);
        loft.AddWire(topWire);
        loft.Build();
        if (!loft.IsDone()) return straight();
        TopoDS_Shape s = loft.Shape();
        if (s.IsNull()) return straight();
        return s;
    } catch (const Standard_Failure&) {
        return straight();
    }
}

TopoDS_Shape SketchEngine::make_extrude_face(const TopoDS_Face& face, const SketchPlane& plane,
                                             double length, bool symmetric, double /*taper_deg*/)
{
    gp_Dir dir(plane.normal.x(), plane.normal.y(), plane.normal.z());
    return extrude_face_internal(face, dir, length, symmetric);
}

TopoDS_Shape SketchEngine::make_extrude_regions(
    const std::vector<std::vector<std::vector<Vec2d>>>& regions,
    const SketchPlane& plane, double length, bool symmetric)
{
    // The loop below skips regions that fail, so a zero depth is rejected before it.
    if (std::abs(length) < 1e-9) throw std::runtime_error(_u8L("extrude depth is zero"));

    // Drop consecutive coincident points and the closing duplicate. FreeType /
    // SVG flattening routinely emits repeated points which would build a
    // degenerate OCCT edge and make the wire builder throw — sanitising keeps a
    // single bad glyph from killing the whole extrude.
    auto clean = [](const std::vector<Vec2d>& pts) {
        // The sketch's own joint tolerance: points closer than this are one point everywhere
        // else in the sketcher, so they must not become a sub-micron edge here either.
        const double eps2 = kSketchJoinTol * kSketchJoinTol;
        std::vector<Vec2d> out;
        out.reserve(pts.size());
        for (const Vec2d& p : pts)
            if (out.empty() || (p - out.back()).squaredNorm() > eps2)
                out.push_back(p);
        while (out.size() >= 2 && (out.front() - out.back()).squaredNorm() <= eps2)
            out.pop_back();
        return out;
    };

    // Build a closed planar wire from a contour. Never throws — returns a null
    // wire on any failure so the caller can skip just that contour. Winding is
    // NOT normalised here: ShapeFix_Face::FixOrientation() below classifies outer
    // vs hole by geometry and fixes orientations, which is robust to the
    // inconsistent winding Emboss/NSVG glyph contours arrive with (manual
    // winding guesses extrude holed glyphs (P, e, o, 8) inverted or solid).
    auto contour_wire = [&](const std::vector<Vec2d>& raw) -> TopoDS_Wire {
        std::vector<Vec2d> pts = clean(raw);
        if (pts.size() < 3) return TopoDS_Wire{};
        SketchProfile prof;
        prof.points = std::move(pts);
        prof.closed = true;
        try { return prof.to_occt_wire(plane); }
        catch (...) { return TopoDS_Wire{}; }
    };

    gp_Dir dir(plane.normal.x(), plane.normal.y(), plane.normal.z());
    // Faces are built ON the sketch plane, as wires_to_face does: a surface inferred from the
    // outer wire need not share the sketch normal, and then the extrude direction and the hole
    // classification disagree with it.
    const gp_Pln pln(gp_Pnt(plane.origin.x(), plane.origin.y(), plane.origin.z()), dir);

    // Accumulate each region's solid into a compound rather than boolean-fusing:
    // glyphs are independent profiles, so a compound avoids every boolean-failure
    // mode (and is faster). Holes are still handled per region by MakeFace.
    BRep_Builder bb;
    TopoDS_Compound comp;
    bb.MakeCompound(comp);
    int count = 0;
    TopoDS_Shape last;

    for (const auto& region : regions) {
        if (region.empty()) continue;
        try {
            TopoDS_Wire outer = contour_wire(region[0]);
            if (outer.IsNull()) continue;

            // Add the outer loop + every hole loop as-is, then let ShapeFix_Face
            // classify outer vs holes by area/containment and set correct wire
            // orientations. This is winding-independent, so holed glyphs extrude
            // with a solid body and empty counters regardless of source winding.
            // Probe on the inferred surface first: naming a plane makes MakeFace accept a wire
            // that bounds nothing, and this check is what skips such a contour.
            if (!BRepBuilderAPI_MakeFace(outer).IsDone()) continue;
            BRepBuilderAPI_MakeFace fm(pln, outer);
            if (!fm.IsDone()) continue;
            for (size_t h = 1; h < region.size(); ++h) {
                TopoDS_Wire hole = contour_wire(region[h]);
                if (hole.IsNull()) continue;
                fm.Add(hole);
            }
            if (!fm.IsDone()) continue;

            ShapeFix_Face sff(fm.Face());
            sff.FixOrientation();
            const TopoDS_Face face = sff.Face();

            TopoDS_Shape solid = extrude_face_internal(face, dir, length, symmetric);
            bb.Add(comp, solid);
            last = solid;
            ++count;
        } catch (...) {
            continue;   // skip one bad glyph rather than fail the whole insert
        }
    }

    if (count == 0) throw std::runtime_error(_u8L("imported regions produced no extrudable geometry"));
    return count == 1 ? last : TopoDS_Shape(comp);   // avoid a compound-of-one
}

TopoDS_Shape SketchEngine::make_revolve(const TopoDS_Wire& wire, const gp_Ax1& axis_in, double angle_deg)
{
    BRepBuilderAPI_MakeFace faceMaker(wire);
    if (!faceMaker.IsDone())
        throw std::runtime_error(_u8L("Failed to make face from wire"));
    TopoDS_Face face = faceMaker.Face();

    // A profile on both sides of the axis sweeps through itself; MakeRevol then fails with no
    // reason, or builds an invalid solid. Sample every edge and name the cause instead.
    {
        const gp_Pnt o = axis_in.Location();
        const gp_Dir d = axis_in.Direction();
        bool pos = false, neg = false;
        gp_Vec side_ref;
        for (TopExp_Explorer ex(wire, TopAbs_EDGE); ex.More(); ex.Next()) {
            BRepAdaptor_Curve c(TopoDS::Edge(ex.Current()));
            for (int i = 0; i <= 16; ++i) {
                const gp_Pnt p = c.Value(c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / 16.0);
                const gp_Vec off = gp_Vec(o, p) - gp_Vec(d) * gp_Vec(o, p).Dot(gp_Vec(d));   // from the axis
                if (off.Magnitude() < 1e-6)
                    continue;
                if (side_ref.Magnitude() == 0.0) { side_ref = off; pos = true; continue; }
                (off.Dot(side_ref) > 0.0 ? pos : neg) = true;
            }
        }
        if (pos && neg)
            throw std::runtime_error(_u8L("the profile crosses the revolve axis — it must lie on one side of it"));
    }
    gp_Ax1 axis = axis_in;
    double angle_rad = angle_deg * M_PI / 180.0;
    // A negative angle is expressed as a positive sweep about the reversed axis,
    // since BRepPrimAPI_MakeRevol expects an angle in (0, 2*pi].
    if (angle_rad < 0) { axis.Reverse(); angle_rad = -angle_rad; }
    BRepPrimAPI_MakeRevol rev(face, axis, angle_rad);
    if (!rev.IsDone())
        throw std::runtime_error(_u8L("Failed to revolve"));
    if (!BRepCheck_Analyzer(rev.Shape()).IsValid())
        throw std::runtime_error(_u8L("the profile crosses the revolve axis — it must lie on one side of it"));
    return rev.Shape();
}

TopoDS_Shape SketchEngine::make_sweep(const TopoDS_Wire& profile, const TopoDS_Wire& path)
{
    BRepBuilderAPI_MakeFace faceMaker(profile);
    if (!faceMaker.IsDone())
        throw std::runtime_error(_u8L("Failed to make face from sweep profile"));
    TopoDS_Face face = faceMaker.Face();

    BRepOffsetAPI_MakePipe pipe(path, face);
    pipe.Build();
    if (!pipe.IsDone())
        throw std::runtime_error(_u8L("Failed to sweep profile along path"));
    // A path of several edges (a polyline with sharp corners) is swept with a right-corner transition, so each corner is filled
    // and the result is ONE solid carrying both legs; MakePipe leaves a solid whose volume counts only the first leg.
    int n_edges = 0;
    for (TopExp_Explorer ex(path, TopAbs_EDGE); ex.More(); ex.Next()) ++n_edges;
    if (n_edges > 1) {
        BRepOffsetAPI_MakePipeShell shell(path);
        shell.SetMode(false);   // corrected Frenet
        shell.SetTransitionMode(BRepBuilderAPI_RightCorner);
        shell.Add(profile, false, false);
        shell.Build();
        if (shell.IsDone() && shell.MakeSolid()) return shell.Shape();
    }
    return pipe.Shape();
}

TopoDS_Shape SketchEngine::make_sweep(const TopoDS_Wire& profile, const TopoDS_Wire& path, const gp_Dir& binormal)
{
    if (!BRepBuilderAPI_MakeFace(profile).IsDone())   // a closed planar profile, as above
        throw std::runtime_error(_u8L("Failed to make face from sweep profile"));
    BRepOffsetAPI_MakePipeShell pipe(path);
    pipe.SetMode(binormal);
    pipe.Add(profile);
    pipe.Build();
    if (!pipe.IsDone() || !pipe.MakeSolid())
        throw std::runtime_error(_u8L("Failed to sweep profile along path"));
    return pipe.Shape();
}

// A copy of `w` moved along its own plane normal by `strength` * (distance to `toward`'s centre),
// on the side that faces `toward`. Null if the wire has no plane.
static TopoDS_Wire normal_section(const TopoDS_Wire& w, const TopoDS_Wire& toward, double strength)
{
    auto face_of = [](const TopoDS_Wire& x) { return BRepBuilderAPI_MakeFace(x).Face(); };
    const TopoDS_Face fa = face_of(w), fb = face_of(toward);
    BRepAdaptor_Surface sa(fa);
    if (sa.GetType() != GeomAbs_Plane) return TopoDS_Wire();
    GProp_GProps pa, pb;
    BRepGProp::SurfaceProperties(fa, pa);
    BRepGProp::SurfaceProperties(fb, pb);
    const gp_Pnt ca = pa.CentreOfMass(), cb = pb.CentreOfMass();
    gp_Vec n(sa.Plane().Axis().Direction());
    const gp_Vec gap(ca, cb);
    if (gap.Magnitude() < 1e-9) return TopoDS_Wire();
    if (n.Dot(gap) < 0) n.Reverse();
    gp_Trsf tr;
    tr.SetTranslation(n * (strength * std::abs(n.Dot(gap))));
    BRepBuilderAPI_Transform xf(w, tr, true);
    return TopoDS::Wire(xf.Shape());
}

// ThruSections raises an OCCT exception (not a std::exception) when it cannot skin the sections, and the caller then only knows
// "a geometry operation failed". Say what a loft can be wrong about instead.
static void build_loft_checked(BRepOffsetAPI_ThruSections& loft)
{
    const std::string why = _u8L("loft failed: the profiles cannot be skinned together. A profile may cross itself, "
                                 "or two of them differ too much - try Ruled sections, or reorder the profiles");
    try {
        loft.Build();
    } catch (const Standard_Failure&) {
        throw std::runtime_error(why);
    }
    if (!loft.IsDone()) throw std::runtime_error(why);
}

TopoDS_Shape SketchEngine::make_loft(const std::vector<TopoDS_Wire>& profiles, bool ruled,
                                     int start_cond, int end_cond, double strength)
{
    if (profiles.size() < 2)
        throw std::runtime_error(_u8L("loft needs at least 2 profiles"));
    BRepOffsetAPI_ThruSections loft(true /*solid*/, ruled);
    for (size_t i = 0; i < profiles.size(); ++i) {
        const TopoDS_Wire& w = profiles[i];
        if (w.IsNull()) throw std::runtime_error("loft: null profile wire");
        loft.AddWire(w);
        // Normal-to-profile end condition: one auxiliary section right after the first profile / right
        // before the last, so the smooth skin leaves (arrives) perpendicular to that profile.
        if (!ruled && i == 0 && start_cond == 1) {
            const TopoDS_Wire aux = normal_section(w, profiles[1], strength);
            if (!aux.IsNull()) loft.AddWire(aux);
        }
        if (!ruled && i + 2 == profiles.size() && end_cond == 1) {
            const TopoDS_Wire aux = normal_section(profiles.back(), w, strength);
            if (!aux.IsNull()) loft.AddWire(aux);
        }
    }
    build_loft_checked(loft);
    TopoDS_Shape s = loft.Shape();
    if (s.IsNull()) throw std::runtime_error(_u8L("loft produced no solid"));
    return s;
}

TopoDS_Shape SketchEngine::make_loft_to_point(const std::vector<TopoDS_Wire>& profiles, bool ruled,
                                              const gp_Pnt* apex_first, const gp_Pnt* apex_last)
{
    if (profiles.empty() || (profiles.size() < 2 && !(apex_first && apex_last) && !(profiles.size() == 1 && (apex_first || apex_last))))
        throw std::runtime_error(_u8L("loft needs a section besides the point"));
    BRepOffsetAPI_ThruSections loft(true /*solid*/, ruled);
    if (apex_first) loft.AddVertex(BRepBuilderAPI_MakeVertex(*apex_first));
    for (const TopoDS_Wire& w : profiles) {
        if (w.IsNull()) throw std::runtime_error("loft: null profile wire");
        loft.AddWire(w);
    }
    if (apex_last) loft.AddVertex(BRepBuilderAPI_MakeVertex(*apex_last));
    build_loft_checked(loft);
    if (loft.Shape().IsNull()) throw std::runtime_error(_u8L("loft to a point failed"));
    return loft.Shape();
}

// ponytail: sibling of make_loft that builds an open shell (sheet) instead of a solid.
TopoDS_Shape SketchEngine::make_loft_surface(const std::vector<TopoDS_Wire>& profiles, bool ruled)
{
    if (profiles.size() < 2)
        throw std::runtime_error(_u8L("loft needs at least 2 profiles"));
    BRepOffsetAPI_ThruSections loft(false /*shell, no end caps*/, ruled);
    for (const TopoDS_Wire& w : profiles) {
        if (w.IsNull()) throw std::runtime_error("loft: null profile wire");
        loft.AddWire(w);
    }
    build_loft_checked(loft);
    TopoDS_Shape s = loft.Shape();
    if (s.IsNull()) throw std::runtime_error(_u8L("loft produced no shape"));
    return s;
}

TopoDS_Shape SketchEngine::make_pocket(const TopoDS_Wire& wire, const SketchPlane& plane,
                                        const TopoDS_Shape& target, double depth)
{
    BRepBuilderAPI_MakeFace fm(wire);
    if (!fm.IsDone()) throw std::runtime_error(_u8L("Pocket face failed"));
    TopoDS_Shape tool = extrude_face_internal(fm.Face(),
        gp_Dir(plane.normal.x(), plane.normal.y(), plane.normal.z()), depth + 1.0, false);
    BRepAlgoAPI_Cut cut(target, tool);
    if (!cut.IsDone()) throw std::runtime_error(_u8L("Pocket cut failed"));
    return cut.Shape();
}

TriangleMesh SketchEngine::tessellate(const TopoDS_Shape& shape,
                                      double linear_deflection,
                                      double angular_deflection)
{
    std::vector<int> dummy;
    return tessellate(shape, dummy, linear_deflection, angular_deflection);
}

TriangleMesh SketchEngine::tessellate(const TopoDS_Shape& shape,
                                      std::vector<int>& tri_face,
                                      double linear_deflection,
                                      double angular_deflection)
{
    tri_face.clear();
    BRepMesh_IncrementalMesh mesh(shape, linear_deflection, false, angular_deflection, true);

    int nbNodes = 0, nbTriangles = 0;
    for (TopExp_Explorer exp(shape, TopAbs_FACE); exp.More(); exp.Next()) {
        TopLoc_Location loc;
        Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(TopoDS::Face(exp.Current()), loc);
        if (!tri.IsNull()) {
            nbNodes += tri->NbNodes();
            nbTriangles += tri->NbTriangles();
        }
    }

    if (nbTriangles == 0 || nbNodes == 0)
        return TriangleMesh{};

    indexed_triangle_set raw;
    raw.vertices.reserve(nbNodes);
    raw.indices.reserve(nbTriangles);
    tri_face.reserve(nbTriangles);

    int faceIdx = -1;
    int nodeOff = 0;
    for (TopExp_Explorer exp(shape, TopAbs_FACE); exp.More(); exp.Next()) {
        ++faceIdx;

        TopLoc_Location loc;
        Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(TopoDS::Face(exp.Current()), loc);
        if (tri.IsNull()) continue;

        gp_Trsf trsf = loc.Transformation();
        for (int i = 1; i <= tri->NbNodes(); ++i) {
            gp_Pnt p = tri->Node(i);
            p.Transform(trsf);
            raw.vertices.emplace_back(Vec3f(p.X(), p.Y(), p.Z()));
        }

        TopAbs_Orientation orient = exp.Current().Orientation();
        int ids[3];
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            Poly_Triangle t = tri->Triangle(i);
            t.Get(ids[0], ids[1], ids[2]);
            if (orient == TopAbs_REVERSED)
                std::swap(ids[1], ids[2]);

            raw.indices.emplace_back(nodeOff + ids[0] - 1,
                                     nodeOff + ids[1] - 1,
                                     nodeOff + ids[2] - 1);
            tri_face.push_back(faceIdx);
        }
        nodeOff += tri->NbNodes();
    }

    std::map<std::tuple<float, float, float>, int> vmap;
    indexed_triangle_set its;
    its.indices.reserve(raw.indices.size());
    its.vertices.reserve(raw.vertices.size() / 2);

    std::vector<int> kept_face;
    kept_face.reserve(tri_face.size());

    for (size_t ti = 0; ti < raw.indices.size(); ++ti) {
        const auto& tri = raw.indices[ti];
        stl_triangle_vertex_indices new_tri;
        for (int j = 0; j < 3; ++j) {
            const stl_vertex& v = raw.vertices[tri[j]];
            auto key = std::make_tuple(v.x(), v.y(), v.z());
            auto it = vmap.find(key);
            if (it == vmap.end()) {
                int new_id = static_cast<int>(its.vertices.size());
                vmap[key] = new_id;
                its.vertices.push_back(v);
                new_tri[j] = new_id;
            } else {
                new_tri[j] = it->second;
            }
        }
        // Drop triangles that welding collapsed to a repeated vertex. OCCT emits one at the
        // pole of every degenerate surface parameterization — a sphere patch at a filleted
        // corner has exactly one — and its v->v edge can never pair with a neighbour, so the
        // mesh reports an open edge per corner and the slicer declares the model non-manifold
        // and tells the user to repair it elsewhere. The triangle has zero area: removing it
        // changes no geometry, only the mesh's bookkeeping.
        if (new_tri[0] == new_tri[1] || new_tri[1] == new_tri[2] || new_tri[0] == new_tri[2])
            continue;
        its.indices.push_back(new_tri);
        kept_face.push_back(tri_face[ti]);
    }
    tri_face.swap(kept_face);   // tri_face stays index-aligned with its.indices

    return TriangleMesh(std::move(its));
}

std::vector<TopoDS_Wire> SketchEngine::entities_to_wires(const std::vector<SketchEntity>& entities,
                                                         const SketchPlane& plane,
                                                         bool closed_only,
                                                         std::vector<std::vector<int>>* loop_entities)
{
    if (loop_entities != nullptr) loop_entities->clear();
    // Effective weld tolerance: kSketchJoinTol when auto-close is on, 0.0 when off.
    // Read ONCE so the union-find, the node weld and the vertex tolerance below all
    // agree. With 0.0 the comparisons use <= so exactly coincident endpoints still join.
    const double tol = sketch_join_tol();

    struct Item { const SketchEntity* e; size_t idx; };
    std::vector<Item> valid;
    valid.reserve(entities.size());
    for (size_t i = 0; i < entities.size(); ++i) {
        const SketchEntity& e = entities[i];
        if (e.construction) continue;
        if (e.type == SketchEntity::Type::Point) continue;
        valid.push_back({&e, i});
    }
    if (valid.empty()) return {};

    // Build an OCCT ellipse (gp_Elips) in the sketch plane from an Ellipse(Arc)
    // entity. Major-axis direction = plane-rotated (cos phi, sin phi). Enforces
    // a >= b (OCCT requirement); the GUI builder already guarantees this.
    auto make_elips = [&](const SketchEntity& c) -> gp_Elips {
        Vec3d  c3 = plane.to_world(c.center);
        gp_Pnt center(c3.x(), c3.y(), c3.z());
        // The frame's normal is x_axis x y_axis, not plane.normal: OCCT takes the ellipse's Y
        // as N x X, and the parametric angles were measured in the sketch's own (x, y). The two
        // agree on XY and YZ; the XZ base plane stores normal = +Y while x x y = -Y, so there
        // every elliptical arc came out mirrored against what the sketch showed.
        const Vec3d nz = plane.x_axis.cross(plane.y_axis);
        gp_Dir n(nz.x(), nz.y(), nz.z());
        Vec2d  maj2(std::cos(c.rotation), std::sin(c.rotation));
        Vec3d  x3 = plane.to_world(c.center + maj2) - c3;
        gp_Dir xdir(x3.x(), x3.y(), x3.z());
        double a = c.radius, b = c.rminor;
        if (a < b) std::swap(a, b);
        return gp_Elips(gp_Ax2(center, n, xdir), a, b);
    };

    // Clamped uniform B-spline (degree min(3, n-1)) through the control poles. The
    // knot construction is mirrored in DesignSketchTool's GUI sampler so the on-screen
    // curve matches the extruded geometry exactly.
    auto make_bspline = [&](const SketchEntity& c) -> Handle(Geom_BSplineCurve) {
        const int n = int(c.ctrl.size());
        const int p = n >= 4 ? 3 : (n >= 2 ? n - 1 : 0);
        if (p < 1) return Handle(Geom_BSplineCurve)();
        NCollection_Array1<gp_Pnt> poles(1, n);
        for (int i = 0; i < n; ++i) {
            Vec3d w = plane.to_world(c.ctrl[i]);
            poles.SetValue(i + 1, gp_Pnt(w.x(), w.y(), w.z()));
        }
        const int interior = n - p - 1;        // count of single interior knots
        const int nknots   = interior + 2;
        NCollection_Array1<double> knots(1, nknots);
        NCollection_Array1<int>    mults(1, nknots);
        knots.SetValue(1, 0.0);                mults.SetValue(1, p + 1);
        for (int i = 1; i <= interior; ++i) { knots.SetValue(i + 1, double(i)); mults.SetValue(i + 1, 1); }
        knots.SetValue(nknots, double(interior + 1)); mults.SetValue(nknots, p + 1);
        return new Geom_BSplineCurve(poles, knots, mults, p);
    };

    auto is_chain = [](const SketchEntity& e) {
        return e.type == SketchEntity::Type::Line || e.type == SketchEntity::Type::Arc ||
               e.type == SketchEntity::Type::EllipseArc || e.type == SketchEntity::Type::BSpline;
    };

    // Endpoints of a chain entity in SKETCH coordinates (before to_world). False on a
    // degenerate (fewer than two control points) BSpline, which can never close a loop.
    auto endpoints = [&](const SketchEntity& e, Vec2d& a, Vec2d& b) -> bool {
        if (e.type == SketchEntity::Type::BSpline) {
            if (e.ctrl.size() < 2) return false;
            a = e.ctrl.front(); b = e.ctrl.back();
            return true;
        }
        a = e.p0; b = e.p1;
        return true;
    };

    // Sketch weld tolerance. Nothing legitimate in a mm-scale sketch is 1 um apart, so two
    // endpoints within this distance count as one joint. The union-find grouping and the wire
    // build below MUST use the SAME number, or a joint can be united into a loop and then
    // rejected by the wire builder (which silently drops the edge — see the wire build).
    // `<=` (not `<`) so exactly coincident endpoints still join when tol == 0 (auto-close off).
    auto same = [&](const Vec2d& p, const Vec2d& q) { return (p - q).norm() <= tol; };

    // Union-find over the valid index list: chain entities sharing an endpoint belong to one loop.
    std::vector<int> parent(valid.size());
    for (size_t i = 0; i < valid.size(); ++i) parent[i] = int(i);
    auto find = [&](int x) {
        while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
        return x;
    };
    auto unite = [&](int x, int y) {
        int rx = find(x), ry = find(y);
        if (rx != ry) parent[rx] = ry;
    };

    std::vector<size_t> chain_idx;
    chain_idx.reserve(valid.size());
    for (size_t i = 0; i < valid.size(); ++i)
        if (is_chain(*valid[i].e)) chain_idx.push_back(i);

    for (size_t a = 0; a < chain_idx.size(); ++a) {
        const size_t i = chain_idx[a];
        Vec2d i0, i1;
        if (!endpoints(*valid[i].e, i0, i1)) continue;
        for (size_t b = a + 1; b < chain_idx.size(); ++b) {
            const size_t j = chain_idx[b];
            Vec2d j0, j1;
            if (!endpoints(*valid[j].e, j0, j1)) continue;
            if (same(i0, j0) || same(i0, j1) || same(i1, j0) || same(i1, j1))
                unite(int(i), int(j));
        }
    }

    // Group chain entities by connected-component root.
    std::map<int, std::vector<size_t>> comps;
    for (size_t i = 0; i < valid.size(); ++i) {
        if (!is_chain(*valid[i].e)) continue;
        comps[find(int(i))].push_back(i);
    }

    // Loop descriptors: each Circle/Ellipse is its own loop; each chain component is a loop.
    struct Loop { size_t min_idx{0}; bool closed_single{false}; size_t member{0}; std::vector<size_t> members; };
    std::vector<Loop> loops;
    for (size_t i = 0; i < valid.size(); ++i) {
        const SketchEntity& e = *valid[i].e;
        if (e.type == SketchEntity::Type::Circle || e.type == SketchEntity::Type::Ellipse) {
            Loop l; l.min_idx = valid[i].idx; l.closed_single = true; l.member = i;
            loops.push_back(l);
        }
    }
    for (const auto& kv : comps) {
        Loop l; l.closed_single = false; l.members = kv.second;
        size_t mn = std::numeric_limits<size_t>::max();
        for (size_t m : kv.second) mn = std::min(mn, valid[m].idx);
        l.min_idx = mn;
        loops.push_back(l);
    }
    // Deterministic order: by the index of each loop's first entity.
    std::sort(loops.begin(), loops.end(), [](const Loop& x, const Loop& y) { return x.min_idx < y.min_idx; });

    // Build each loop. All-or-nothing: one failed loop poisons the whole result.
    std::vector<TopoDS_Wire> out;
    out.reserve(loops.size());
    for (const Loop& loop : loops) {
        BRepBuilderAPI_MakeWire wm;
        if (loop.closed_single) {
            const SketchEntity& c = *valid[loop.member].e;
            TopoDS_Edge e;
            if (c.type == SketchEntity::Type::Ellipse) {
                if (c.radius <= 1e-9 || c.rminor <= 1e-9) return {};
                e = BRepBuilderAPI_MakeEdge(make_elips(c)).Edge();
            } else {
                // Same guard as the ellipse above: a zero radius would reach OCCT and throw from
                // .Edge() instead of reporting a sketch that cannot be built.
                if (c.radius <= 1e-9) return {};
                Vec3d  c3 = plane.to_world(c.center);
                gp_Pnt center(c3.x(), c3.y(), c3.z());
                gp_Dir n(plane.normal.x(), plane.normal.y(), plane.normal.z());
                gp_Circ circ(gp_Ax2(center, n), c.radius);
                e = BRepBuilderAPI_MakeEdge(circ).Edge();
            }
            wm.Add(e);
        } else {
            // loop.members is in ENTITY-CREATION order, not loop-traversal order. A partial
            // wire rejects an out-of-order edge even for a perfectly closed sketch, so first
            // weld every endpoint into a shared node, then traverse the chain in order. Each
            // endpoint snaps to an existing node when within `tol`, and every edge
            // touching a node shares ONE TopoDS_Vertex: the wire builder then sees vertex
            // identity, not geometric proximity, so a joint open by a few um (larger than
            // OCCT's default 1e-7 vertex tolerance) still connects.
            struct Member { size_t v; int a; int b; };  // v = index into `valid`, a/b = node ids
            std::vector<Vec2d> node_pt;                 // welded sketch point per node
            std::vector<int>   node_deg;                // endpoint count per node
            auto node_id = [&](const Vec2d& p) -> int {
                for (size_t i = 0; i < node_pt.size(); ++i)
                    if ((node_pt[i] - p).norm() <= tol) return int(i);
                node_pt.push_back(p);
                node_deg.push_back(0);
                return int(node_pt.size()) - 1;
            };
            std::vector<Member> ms;
            ms.reserve(loop.members.size());
            for (size_t m : loop.members) {
                Vec2d p0, p1;
                if (!endpoints(*valid[m].e, p0, p1)) return {};
                int a = node_id(p0), b = node_id(p1);
                node_deg[a]++; node_deg[b]++;
                ms.push_back({m, a, b});
            }

            // Traverse: begin at a degree-1 node for an open chain, else at any member, then
            // repeatedly take the unused member sharing the current open node.
            std::vector<size_t> order;
            order.reserve(ms.size());
            std::vector<char> used(ms.size(), 0);
            size_t start = 0;
            for (size_t i = 0; i < ms.size(); ++i)
                if (node_deg[ms[i].a] == 1 || node_deg[ms[i].b] == 1) { start = i; break; }
            const int start_node = (node_deg[ms[start].a] == 1) ? ms[start].a
                                 : (node_deg[ms[start].b] == 1) ? ms[start].b
                                 : ms[start].a;
            int open = start_node;
            for (;;) {
                size_t next = ms.size();
                for (size_t k = 0; k < ms.size(); ++k) {
                    if (used[k]) continue;
                    if (ms[k].a == open || ms[k].b == open) { next = k; break; }
                }
                if (next == ms.size()) break;
                order.push_back(next);
                used[next] = 1;
                open = (ms[next].a == open) ? ms[next].b : ms[next].a;
            }
            if (order.size() != ms.size()) return {};

            // The walk ends on the node it could not leave; that node equals the starting
            // node exactly when the chain is a closed cycle. When closed_only is set, an open
            // chain is DISCARDED (skipped), never an error: the viewport discards open chains
            // when it decides a region is extrudable (region_loops exists to find EXTRUDABLE
            // regions), so the kernel must discard them too, or the two disagree about what
            // belongs to the profile and a stray click breaks a feature that looks perfect on
            // screen. Reuses the welded node ids — no second tolerance.
            // A component is OPEN exactly when some welded node has only one edge on it —
            // that free endpoint is where the chain stops. Do NOT define it as "the walk
            // returned to its starting node": a legitimately closed loop that also carries an
            // extra edge between two of its nodes (a bridge added across a C profile, so the
            // gap is spanned twice) has no free endpoint but its Eulerian walk still ends
            // somewhere else, and that definition discarded it. Degree-1 is the property that
            // actually distinguishes a stray segment from a closed profile.
            if (closed_only) {
                bool has_free_end = false;
                for (const Member& mm : ms)
                    if (node_deg[mm.a] == 1 || node_deg[mm.b] == 1) { has_free_end = true; break; }
                if (has_free_end) continue;
            }

            // One TopoDS_Vertex per node at the welded world point. Tolerance widened to
            // `tol` because MakeEdge(curve, va, vb) projects each vertex onto the
            // curve within the vertex tolerance (BRepLib_MakeEdge::Init), and a welded node
            // can be up to the weld gap off another entity's curve. OCCT must never be handed
            // a zero vertex tolerance, so clamp at Precision::Confusion() when tol == 0.
            std::vector<TopoDS_Vertex> verts(node_pt.size());
            BRep_Builder B;
            for (size_t i = 0; i < node_pt.size(); ++i) {
                Vec3d w = plane.to_world(node_pt[i]);
                verts[i] = BRepBuilderAPI_MakeVertex(gp_Pnt(w.x(), w.y(), w.z())).Vertex();
                B.UpdateVertex(verts[i], std::max(tol, Precision::Confusion()));
            }

            for (size_t o : order) {
                const Member& mm = ms[o];
                const SketchEntity* e = valid[mm.v].e;
                const TopoDS_Vertex& va = verts[mm.a];
                const TopoDS_Vertex& vb = verts[mm.b];
                if (e->type == SketchEntity::Type::Line) {
                    wm.Add(BRepBuilderAPI_MakeEdge(va, vb).Edge());
                } else if (e->type == SketchEntity::Type::EllipseArc) {
                    if (e->radius <= 1e-9 || e->rminor <= 1e-9) return {};
                    GC_MakeArcOfEllipse arc_maker(make_elips(*e), e->start_angle, e->end_angle, true);
                    if (!arc_maker.IsDone()) return {};
                    wm.Add(BRepBuilderAPI_MakeEdge(arc_maker.Value(), va, vb).Edge());
                } else if (e->type == SketchEntity::Type::Arc) {
                    Vec3d  p0 = plane.to_world(e->p0);
                    Vec3d  p1 = plane.to_world(e->p1);
                    double mid_angle = (e->start_angle + e->end_angle) * 0.5;
                    Vec2d  mid_2d(e->center.x() + e->radius * std::cos(mid_angle),
                                  e->center.y() + e->radius * std::sin(mid_angle));
                    Vec3d  mid_3d = plane.to_world(mid_2d);
                    gp_Pnt pa(p0.x(), p0.y(), p0.z());
                    gp_Pnt pm(mid_3d.x(), mid_3d.y(), mid_3d.z());
                    gp_Pnt pb(p1.x(), p1.y(), p1.z());
                    GC_MakeArcOfCircle arc_maker(pa, pm, pb);
                    if (!arc_maker.IsDone()) return {};
                    Handle(Geom_TrimmedCurve) curve = arc_maker.Value();
                    wm.Add(BRepBuilderAPI_MakeEdge(curve, va, vb).Edge());
                } else if (e->type == SketchEntity::Type::BSpline) {
                    Handle(Geom_BSplineCurve) crv = make_bspline(*e);
                    if (crv.IsNull()) return {};
                    wm.Add(BRepBuilderAPI_MakeEdge(crv, va, vb).Edge());
                }
            }
        }
        wm.Build();
        // IsDone() reflects only the LAST Add: BRepLib_MakeWire::Add sets BRepLib_DisconnectedWire
        // + NotDone() and returns on a disconnected edge (dropping it), but every successful Add
        // finishes with BRepLib_WireDone + Done(), overwriting that failure (BRepLib_MakeWire.cxx).
        // So dropped edges go unnoticed — count the edges actually in the wire instead.
        if (!wm.IsDone()) return {};
        const TopoDS_Wire wire = wm.Wire();
        size_t edge_count = 0;
        for (TopExp_Explorer ex(wire, TopAbs_EDGE); ex.More(); ex.Next()) ++edge_count;
        if (edge_count != (loop.closed_single ? 1 : loop.members.size())) return {};
        out.push_back(wire);
        if (loop_entities != nullptr) {
            std::vector<int> ids;
            if (loop.closed_single) ids.push_back(int(valid[loop.member].idx));
            else for (size_t m : loop.members) ids.push_back(int(valid[m].idx));
            std::sort(ids.begin(), ids.end());
            loop_entities->push_back(std::move(ids));
        }
    }
    return out;
}

TopoDS_Wire SketchEngine::entities_to_wire(const std::vector<SketchEntity>& entities,
                                           const SketchPlane& plane,
                                           bool closed_only)
{
    const std::vector<TopoDS_Wire> w = entities_to_wires(entities, plane, closed_only);
    return w.size() == 1 ? w[0] : TopoDS_Wire{};
}

std::vector<Vec2d> sketch_open_ends(const std::vector<SketchEntity>& entities,
                                    const SketchPlane& /*plane*/)
{
    const double tol = sketch_join_tol();

    auto is_chain = [](const SketchEntity& e) {
        return e.type == SketchEntity::Type::Line || e.type == SketchEntity::Type::Arc ||
               e.type == SketchEntity::Type::EllipseArc || e.type == SketchEntity::Type::BSpline;
    };
    auto endpoints = [](const SketchEntity& e, Vec2d& a, Vec2d& b) -> bool {
        if (e.type == SketchEntity::Type::BSpline) {
            if (e.ctrl.size() < 2) return false;
            a = e.ctrl.front(); b = e.ctrl.back();
            return true;
        }
        a = e.p0; b = e.p1;
        return true;
    };

    // Weld every chain endpoint into a shared node under the SAME tolerance the wire
    // build uses, then report the degree-1 nodes: they are where a chain fails to close.
    // Circle/Ellipse are always closed and contribute no endpoint.
    std::vector<Vec2d> node_pt;
    std::vector<int>   node_deg;
    auto node_id = [&](const Vec2d& p) -> int {
        for (size_t i = 0; i < node_pt.size(); ++i)
            if ((node_pt[i] - p).norm() <= tol) return int(i);
        node_pt.push_back(p);
        node_deg.push_back(0);
        return int(node_pt.size()) - 1;
    };

    for (const SketchEntity& e : entities) {
        if (e.construction) continue;
        if (!is_chain(e)) continue;
        Vec2d a, b;
        if (!endpoints(e, a, b)) continue;
        int ia = node_id(a), ib = node_id(b);
        node_deg[ia]++;
        node_deg[ib]++;
    }

    std::vector<Vec2d> out;
    for (size_t i = 0; i < node_pt.size(); ++i)
        if (node_deg[i] == 1) out.push_back(node_pt[i]);
    return out;
}

// A closed wire can still fail to bound a region: a loop that crosses itself, or one that
// doubles back along itself (a cusp, e.g. an arc leaving a line tangent to it but in the
// opposite direction). MakeFace reports success on both and the prism built from the face is
// an invalid solid with no caps. Refuse it here, with the reason, instead of shipping that.
static TopoDS_Face checked_profile_face(const TopoDS_Face& f)
{
    BRepCheck_Analyzer an(f);
    if (!an.IsValid())
        throw std::runtime_error(_u8L("the profile crosses or folds back on itself, so it does not bound one region"));
    return f;
}

TopoDS_Face SketchEngine::wires_to_face(const std::vector<TopoDS_Wire>& wires,
                                        const SketchPlane& plane)
{
    if (wires.empty()) throw std::runtime_error(_u8L("sketch has no closed loop"));

    // The ASSEMBLED face below is built on the SKETCH's own plane rather than on a surface OCCT
    // infers from the outer wire. The inferred plane has no reason to share the sketch's normal,
    // and when they disagree the hole classification produces no hole: a plate sketched on a
    // plane whose normal points -Z came out as the full box PLUS a disc (measured 220274 mm3
    // where 163726 was due — 192000 box + 28274 disc). `plane` was a parameter this function
    // never used. Only the assembly is named: the single-wire and per-wire-area builds keep the
    // inferred surface, because naming a plane also makes MakeFace accept a wire that does not
    // bound a face, and that failure is the check an open stray line is caught by.
    const gp_Pln pln(gp_Pnt(plane.origin.x(), plane.origin.y(), plane.origin.z()),
                     gp_Dir(plane.normal.x(), plane.normal.y(), plane.normal.z()));

    if (wires.size() == 1) {
        BRepBuilderAPI_MakeFace fm(wires[0]);
        if (!fm.IsDone()) throw std::runtime_error(_u8L("sketch loop does not bound a face"));
        return checked_profile_face(fm.Face());
    }

    // Two or more loops: build a face per wire and let the largest area be the outer
    // boundary; every other loop is a candidate hole inside it.
    std::vector<TopoDS_Face> faces;
    faces.reserve(wires.size());
    std::vector<double> areas;
    areas.reserve(wires.size());
    for (const TopoDS_Wire& w : wires) {
        BRepBuilderAPI_MakeFace fm(w);
        if (!fm.IsDone()) throw std::runtime_error(_u8L("sketch loop does not bound a face"));
        faces.push_back(fm.Face());
        GProp_GProps props;
        BRepGProp::SurfaceProperties(faces.back(), props);
        areas.push_back(props.Mass());
    }

    size_t outer = 0;
    for (size_t i = 1; i < areas.size(); ++i)
        if (areas[i] > areas[outer]) outer = i;

    // Note: NOT MakeFace(faces[outer], wires[outer]) — that constructor copies the outer face
    // (including its existing boundary wire) and then adds the wire again, doubling the outer
    // boundary. The wire-only constructor starts clean and the reversed holes follow.
    BRepBuilderAPI_MakeFace fm(pln, wires[outer]);
    for (size_t i = 0; i < wires.size(); ++i) {
        if (i == outer) continue;
        // Containment is checked, not assumed: a vertex of the inner wire must lie strictly
        // inside the outer face. A loop outside the largest one is a second island, not a hole.
        gp_Pnt p;
        bool got = false;
        for (TopExp_Explorer ex(wires[i], TopAbs_VERTEX); ex.More(); ex.Next()) {
            p = BRep_Tool::Pnt(TopoDS::Vertex(ex.Current()));
            got = true;
            break;
        }
        if (!got) throw std::runtime_error(_u8L("sketch loop does not bound a face"));
        BRepClass_FaceClassifier fc(faces[outer], p, 1e-7);
        if (fc.State() != TopAbs_IN)
            throw std::runtime_error(_u8L("sketch has two disjoint regions; put each in its own sketch"));
        // Add the hole loop AS-IS and let ShapeFix_Face sort the orientations out below.
        // Reversing it here only works when the sketch happened to wind both loops the same
        // way: a circle drawn clockwise inside a counter-clockwise rectangle comes out matching
        // the outer boundary, OCCT sweeps it as a second contour, and the prism is the plate
        // with the bore FILLED and the disc's volume counted twice: a bbox of 67.17 x 219.67 x 10
        // (the whole plate) with a volume of 152088 mm3 against the solid box's 147520 — a body
        // larger than its own bounding box, which is the signature of it.
        fm.Add(wires[i]);
    }
    if (!fm.IsDone()) throw std::runtime_error(_u8L("sketch loop does not bound a face"));
    // Winding-independent classification of outer vs holes — the same idiom make_extrude_regions
    // uses for imported glyphs, so a holed sketch extrudes as holed text does.
    ShapeFix_Face sff(fm.Face());
    sff.FixOrientation();
    return checked_profile_face(sff.Face());
}

std::vector<TopoDS_Face> SketchEngine::wires_to_faces(const std::vector<TopoDS_Wire>& wires, const SketchPlane& plane)
{
    if (wires.empty()) throw std::runtime_error(_u8L("sketch has no closed loop"));
    const gp_Pln pln(gp_Pnt(plane.origin.x(), plane.origin.y(), plane.origin.z()), gp_Dir(plane.normal.x(), plane.normal.y(), plane.normal.z()));
    const size_t n = wires.size();
    std::vector<TopoDS_Face> plain(n);
    std::vector<gp_Pnt> probe(n);
    for (size_t i = 0; i < n; ++i) {
        BRepBuilderAPI_MakeFace fm(pln, wires[i]);
        if (!fm.IsDone()) throw std::runtime_error(_u8L("sketch loop does not bound a face"));
        plain[i] = fm.Face();
        TopExp_Explorer ex(wires[i], TopAbs_VERTEX);
        if (!ex.More()) throw std::runtime_error(_u8L("sketch loop does not bound a face"));
        probe[i] = BRep_Tool::Pnt(TopoDS::Vertex(ex.Current()));
    }
    // parent[i] = the smallest loop that contains loop i (-1 = none); depth follows from the chain
    std::vector<double> area(n);
    for (size_t i = 0; i < n; ++i) { GProp_GProps pr; BRepGProp::SurfaceProperties(plain[i], pr); area[i] = std::abs(pr.Mass()); }
    std::vector<int> parent(n, -1);
    for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j < n; ++j) {
            if (i == j || area[j] <= area[i]) continue;
            BRepClass_FaceClassifier fc(plain[j], probe[i], 1e-7);
            if (fc.State() == TopAbs_IN && (parent[i] < 0 || area[j] < area[size_t(parent[i])])) parent[i] = int(j);
        }
    auto depth = [&](size_t i) { int d = 0; for (int p = parent[i]; p >= 0; p = parent[size_t(p)]) ++d; return d; };
    std::vector<TopoDS_Face> out;
    for (size_t i = 0; i < n; ++i) {
        if (depth(i) % 2 != 0) continue;   // a hole: it rides along with the region around it
        BRepBuilderAPI_MakeFace fm(pln, wires[i]);
        for (size_t k = 0; k < n; ++k)
            if (parent[k] == int(i)) fm.Add(wires[k]);
        if (!fm.IsDone()) throw std::runtime_error(_u8L("sketch loop does not bound a face"));
        ShapeFix_Face sff(fm.Face());
        sff.FixOrientation();
        out.push_back(checked_profile_face(sff.Face()));
    }
    return out;
}

// ---- planar subdivision of a sketch ----------------------------------------------------------------------------------------
namespace {
bool arr_kind_ok(const SketchEntity& e)
{
    return e.type == SketchEntity::Type::Line || e.type == SketchEntity::Type::Arc || e.type == SketchEntity::Type::Circle
        || e.type == SketchEntity::Type::Ellipse;
}
// a polyline close enough to the curve to find where two curves cross
std::vector<Vec2d> arr_poly(const SketchEntity& e)
{
    std::vector<Vec2d> p;
    if (e.type == SketchEntity::Type::Line) return { e.p0, e.p1 };
    if (e.type == SketchEntity::Type::Arc) {
        double sweep = e.end_angle - e.start_angle;
        while (sweep < 0) sweep += 2 * M_PI;
        const int n = std::max(8, int(std::ceil(sweep / (2 * M_PI) * 96)));
        for (int i = 0; i <= n; ++i) {
            const double a = e.start_angle + sweep * i / n;
            p.push_back(e.center + Vec2d(std::cos(a), std::sin(a)) * e.radius);
        }
        return p;
    }
    const int n = 96;   // Circle / Ellipse, closed (the last point repeats the first)
    const double a = e.radius, b = e.type == SketchEntity::Type::Ellipse ? e.rminor : e.radius;
    const double cp = e.type == SketchEntity::Type::Ellipse ? std::cos(e.rotation) : 1.0, sp = e.type == SketchEntity::Type::Ellipse ? std::sin(e.rotation) : 0.0;
    for (int i = 0; i <= n; ++i) {
        const double t = 2 * M_PI * i / n;
        const Vec2d q(a * std::cos(t), b * std::sin(t));
        p.push_back(e.center + Vec2d(cp * q.x() - sp * q.y(), sp * q.x() + cp * q.y()));
    }
    return p;
}
// do the curves of a and b cross, at a point that is not an end of either (an end-to-end joint is an ordinary chain)?
bool arr_cross(const SketchEntity& a, const SketchEntity& b, double tol)
{
    const std::vector<Vec2d> pa = arr_poly(a), pb = arr_poly(b);
    Vec2d alo = pa[0], ahi = pa[0], blo = pb[0], bhi = pb[0];
    for (const Vec2d& q : pa) { alo = alo.cwiseMin(q); ahi = ahi.cwiseMax(q); }
    for (const Vec2d& q : pb) { blo = blo.cwiseMin(q); bhi = bhi.cwiseMax(q); }
    if ((alo.array() > bhi.array() + tol).any() || (blo.array() > ahi.array() + tol).any()) return false;
    const auto is_end = [&](const SketchEntity& e, const Vec2d& x) {
        return e.type != SketchEntity::Type::Circle && e.type != SketchEntity::Type::Ellipse
            && ((x - e.p0).norm() <= tol || (x - e.p1).norm() <= tol);
    };
    for (size_t i = 0; i + 1 < pa.size(); ++i)
        for (size_t j = 0; j + 1 < pb.size(); ++j) {
            const Vec2d r = pa[i + 1] - pa[i], s = pb[j + 1] - pb[j];
            const double den = r.x() * s.y() - r.y() * s.x();
            if (std::abs(den) < 1e-12) continue;
            const Vec2d qp = pb[j] - pa[i];
            const double t = (qp.x() * s.y() - qp.y() * s.x()) / den, u = (qp.x() * r.y() - qp.y() * r.x()) / den;
            if (t < -1e-9 || t > 1 + 1e-9 || u < -1e-9 || u > 1 + 1e-9) continue;
            const Vec2d x = pa[i] + r * t;
            if (!is_end(a, x) && !is_end(b, x)) return true;
        }
    return false;
}
// distance from p to the curve of `e`, +inf when p is beyond an arc's sweep
double arr_dist(const SketchEntity& e, const Vec2d& p)
{
    if (e.type == SketchEntity::Type::Line) {
        const Vec2d d = e.p1 - e.p0;
        const double L2 = d.squaredNorm();
        const double t = L2 > 1e-18 ? std::clamp((p - e.p0).dot(d) / L2, 0.0, 1.0) : 0.0;
        return (e.p0 + d * t - p).norm();
    }
    if (e.type == SketchEntity::Type::Ellipse) return std::numeric_limits<double>::infinity();   // crossings are found by arr_cross
    const double r = (p - e.center).norm();
    if (e.type == SketchEntity::Type::Arc) {
        double a = std::atan2(p.y() - e.center.y(), p.x() - e.center.x());
        double a0 = e.start_angle, sweep = e.end_angle - e.start_angle;
        while (sweep < 0) sweep += 2 * M_PI;
        double rel = a - a0;
        while (rel < 0) rel += 2 * M_PI;
        while (rel >= 2 * M_PI) rel -= 2 * M_PI;
        if (rel > sweep + 1e-9) return std::numeric_limits<double>::infinity();
    }
    return std::abs(r - e.radius);
}
}

bool SketchEngine::arrangement_needed(const std::vector<SketchEntity>& entities)
{
    std::vector<const SketchEntity*> v;
    for (const SketchEntity& e : entities) {
        if (e.construction || e.type == SketchEntity::Type::Point) continue;
        if (!arr_kind_ok(e)) return false;
        v.push_back(&e);
    }
    const double tol = std::max(sketch_join_tol(), 1e-6);   // as loose as the sketch welds its own joints
    // Curves of DIFFERENT shapes that cross make cells. A shape (a chain joined end to end, or one circle / ellipse) that crosses ITSELF is
    // a folded outline, not two regions: it stays a defect for the caller to refuse.
    std::vector<size_t> grp(v.size());
    for (size_t i = 0; i < v.size(); ++i) grp[i] = i;
    const auto root = [&](size_t x) { while (grp[x] != x) x = grp[x]; return x; };
    const auto is_closed_kind = [](const SketchEntity& e) { return e.type == SketchEntity::Type::Circle || e.type == SketchEntity::Type::Ellipse; };
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t j = i + 1; j < v.size(); ++j) {
            if (is_closed_kind(*v[i]) || is_closed_kind(*v[j])) continue;
            for (const Vec2d& a : { v[i]->p0, v[i]->p1 })
                for (const Vec2d& b : { v[j]->p0, v[j]->p1 })
                    if ((a - b).norm() <= tol) grp[root(i)] = root(j);
        }
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t j = i + 1; j < v.size(); ++j)
            if (root(i) != root(j) && arr_cross(*v[i], *v[j], tol)) return true;
    for (const SketchEntity* a : v) {
        if (a->type == SketchEntity::Type::Circle || a->type == SketchEntity::Type::Ellipse) continue;
        for (const Vec2d& p : { a->p0, a->p1 })
            for (const SketchEntity* b : v) {
                if (b == a) continue;
                // p must touch b away from b's own ends (an end-to-end joint is an ordinary chain)
                if (arr_dist(*b, p) > tol) continue;
                if (b->type != SketchEntity::Type::Circle && ((p - b->p0).norm() <= tol || (p - b->p1).norm() <= tol)) continue;
                return true;
            }
    }
    return false;
}

std::vector<TopoDS_Face> SketchEngine::arrangement_faces(const std::vector<SketchEntity>& entities, const SketchPlane& plane)
{
    const gp_Pln pln(gp_Pnt(plane.origin.x(), plane.origin.y(), plane.origin.z()), gp_Dir(plane.normal.x(), plane.normal.y(), plane.normal.z()));
    auto P3 = [&](const Vec2d& p) { const Vec3d w = plane.to_world(p); return gp_Pnt(w.x(), w.y(), w.z()); };
    NCollection_List<TopoDS_Shape> tools;
    Vec2d lo(1e300, 1e300), hi(-1e300, -1e300);
    auto grow = [&](const Vec2d& p) { lo = lo.cwiseMin(p); hi = hi.cwiseMax(p); };
    for (const SketchEntity& e : entities) {
        if (e.construction || e.type == SketchEntity::Type::Point) continue;
        if (e.type == SketchEntity::Type::Line) {
            if ((e.p1 - e.p0).norm() < 1e-9) continue;
            tools.Append(BRepBuilderAPI_MakeEdge(P3(e.p0), P3(e.p1)).Edge());
            grow(e.p0); grow(e.p1);
        } else if (e.type == SketchEntity::Type::Circle) {
            if (e.radius <= 1e-9) continue;
            const Vec3d n = plane.x_axis.cross(plane.y_axis);
            tools.Append(BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(P3(e.center), gp_Dir(n.x(), n.y(), n.z())), e.radius)).Edge());
            grow(e.center - Vec2d(e.radius, e.radius)); grow(e.center + Vec2d(e.radius, e.radius));
        } else if (e.type == SketchEntity::Type::Ellipse) {
            if (e.radius <= 1e-9 || e.rminor <= 1e-9) continue;
            const Vec3d nz = plane.x_axis.cross(plane.y_axis);
            const Vec3d x3 = plane.to_world(e.center + Vec2d(std::cos(e.rotation), std::sin(e.rotation))) - plane.to_world(e.center);
            double a = e.radius, b = e.rminor;
            if (a < b) std::swap(a, b);
            tools.Append(BRepBuilderAPI_MakeEdge(gp_Elips(gp_Ax2(P3(e.center), gp_Dir(nz.x(), nz.y(), nz.z()), gp_Dir(x3.x(), x3.y(), x3.z())), a, b)).Edge());
            const double m = std::max(a, b);
            grow(e.center - Vec2d(m, m)); grow(e.center + Vec2d(m, m));
        } else if (e.type == SketchEntity::Type::Arc) {
            const double mid = 0.5 * (e.start_angle + e.end_angle);
            GC_MakeArcOfCircle mk(P3(e.p0), P3(e.center + Vec2d(std::cos(mid), std::sin(mid)) * e.radius), P3(e.p1));
            if (!mk.IsDone()) throw std::runtime_error(_u8L("sketch arc could not be built"));
            tools.Append(BRepBuilderAPI_MakeEdge(mk.Value()).Edge());
            grow(e.center - Vec2d(e.radius, e.radius)); grow(e.center + Vec2d(e.radius, e.radius));
        }
    }
    if (tools.IsEmpty()) throw std::runtime_error(_u8L("sketch has no closed loop"));
    const double pad = std::max(10.0, 0.25 * (hi - lo).maxCoeff());
    const Vec2d c[4] = { lo - Vec2d(pad, pad), Vec2d(hi.x() + pad, lo.y() - pad), hi + Vec2d(pad, pad), Vec2d(lo.x() - pad, hi.y() + pad) };
    BRepBuilderAPI_MakePolygon poly;
    for (const Vec2d& p : c) poly.Add(P3(p));
    poly.Close();
    BRepBuilderAPI_MakeFace bigf(pln, poly.Wire());
    if (!bigf.IsDone()) throw std::runtime_error(_u8L("sketch regions could not be found"));

    BRepAlgoAPI_Splitter sp;
    NCollection_List<TopoDS_Shape> args;
    args.Append(bigf.Face());
    sp.SetArguments(args);
    sp.SetTools(tools);
    sp.SetFuzzyValue(std::max(sketch_join_tol(), 1e-6));
    sp.Build();
    if (!sp.IsDone()) throw std::runtime_error(_u8L("sketch regions could not be found"));

    // keep the bounded pieces: the unbounded one still has a corner of the big rectangle
    std::vector<TopoDS_Face> faces;
    for (TopExp_Explorer ex(sp.Shape(), TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        bool outer = false;
        for (TopExp_Explorer vx(f, TopAbs_VERTEX); vx.More() && !outer; vx.Next())
            for (const Vec2d& p : c)
                if (BRep_Tool::Pnt(TopoDS::Vertex(vx.Current())).Distance(P3(p)) < 1e-5) { outer = true; break; }
        if (!outer) faces.push_back(f);
    }
    // a region that fills a hole of another region is that hole (even depth = region, odd = hole)
    const size_t n = faces.size();
    std::vector<std::vector<TopoDS_Shape>> outer_edges(n), inner_edges(n);
    std::vector<double> area(n);
    for (size_t i = 0; i < n; ++i) {
        const TopoDS_Wire ow = BRepTools::OuterWire(faces[i]);
        for (TopExp_Explorer ex(ow, TopAbs_EDGE); ex.More(); ex.Next()) outer_edges[i].push_back(ex.Current());
        for (TopExp_Explorer wx(faces[i], TopAbs_WIRE); wx.More(); wx.Next())
            if (!wx.Current().IsSame(ow))
                for (TopExp_Explorer ex(wx.Current(), TopAbs_EDGE); ex.More(); ex.Next()) inner_edges[i].push_back(ex.Current());
        GProp_GProps pr;
        BRepGProp::SurfaceProperties(faces[i], pr);
        area[i] = std::abs(pr.Mass());
    }
    std::vector<int> parent(n, -1);
    for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j < n; ++j) {
            if (i == j || outer_edges[i].empty()) continue;
            bool all = true;
            for (const TopoDS_Shape& e : outer_edges[i]) {
                bool found = false;
                for (const TopoDS_Shape& g : inner_edges[j]) if (g.IsSame(e)) { found = true; break; }
                if (!found) { all = false; break; }
            }
            if (all && (parent[i] < 0 || area[j] < area[size_t(parent[i])])) parent[i] = int(j);
        }
    auto depth = [&](size_t i) { int d = 0; for (int p = parent[i]; p >= 0; p = parent[size_t(p)]) ++d; return d; };
    std::vector<TopoDS_Face> out;
    for (size_t i = 0; i < n; ++i) {
        if (depth(i) % 2 != 0) continue;
        ShapeFix_Face sff(faces[i]);
        sff.Perform();   // the pieces carry the weld tolerance of the joints they were cut at: let OCCT tidy their wires
        sff.FixOrientation();
        out.push_back(sff.Face());
    }
    if (out.empty()) throw std::runtime_error(_u8L("sketch has no closed loop"));
    return out;
}

namespace {
// The edges of a wire as exact sketch entities (a closed circle / ellipse edge stays a Circle / Ellipse).
void arr_wire_entities(const TopoDS_Shape& wire, const SketchPlane& plane, std::vector<SketchEntity>& out)
{
    const auto loc = [&](const gp_Pnt& p) {
        const Vec3d d = Vec3d(p.X(), p.Y(), p.Z()) - plane.origin;
        return Vec2d(d.dot(plane.x_axis), d.dot(plane.y_axis));
    };
    const auto norm_angle = [](double a) { while (a < 0) a += 2 * M_PI; while (a >= 2 * M_PI) a -= 2 * M_PI; return a; };
    for (TopExp_Explorer ex(wire, TopAbs_EDGE); ex.More(); ex.Next()) {
        BRepAdaptor_Curve c(TopoDS::Edge(ex.Current()));
        const double f = c.FirstParameter(), l = c.LastParameter();
        const Vec2d a = loc(c.Value(f)), b = loc(c.Value(l)), m = loc(c.Value(0.5 * (f + l)));
        const bool closed = (a - b).norm() < 1e-7;
        SketchEntity s;
        // counter-clockwise sweep from the first to the last end, or from the last to the first when the edge runs the other way
        const auto sweep_of = [&](double a0, double a1, double am, bool& swap) {
            const double sw = norm_angle(a1 - a0), dm = norm_angle(am - a0);
            swap = !(dm < sw);
            return swap ? norm_angle(a0 - a1) : sw;
        };
        switch (c.GetType()) {
        case GeomAbs_Line:
            s.type = SketchEntity::Type::Line; s.p0 = a; s.p1 = b;
            break;
        case GeomAbs_Circle: {
            const gp_Circ ci = c.Circle();
            s.center = loc(ci.Location()); s.radius = ci.Radius();
            if (closed) { s.type = SketchEntity::Type::Circle; s.p0 = s.center; break; }
            const auto ang = [&](const Vec2d& q) { return std::atan2(q.y() - s.center.y(), q.x() - s.center.x()); };
            bool swap = false;
            const double sw = sweep_of(ang(a), ang(b), ang(m), swap);
            s.type = SketchEntity::Type::Arc;
            s.p0 = swap ? b : a; s.p1 = swap ? a : b;
            s.start_angle = ang(s.p0); s.end_angle = s.start_angle + sw;
            break;
        }
        case GeomAbs_Ellipse: {
            const gp_Elips el = c.Ellipse();
            s.center = loc(el.Location()); s.radius = el.MajorRadius(); s.rminor = el.MinorRadius();
            const gp_Dir xd = el.XAxis().Direction();
            const Vec3d x3(xd.X(), xd.Y(), xd.Z());
            s.rotation = std::atan2(x3.dot(plane.y_axis), x3.dot(plane.x_axis));
            if (closed) { s.type = SketchEntity::Type::Ellipse; s.p0 = s.center; break; }
            const Vec2d mj(std::cos(s.rotation), std::sin(s.rotation)), mn(-mj.y(), mj.x());
            const auto par = [&](const Vec2d& q) { const Vec2d r = q - s.center; return std::atan2(r.dot(mn) / s.rminor, r.dot(mj) / s.radius); };
            bool swap = false;
            const double sw = sweep_of(par(a), par(b), par(m), swap);
            s.type = SketchEntity::Type::EllipseArc;
            s.p0 = swap ? b : a; s.p1 = swap ? a : b;
            s.start_angle = par(s.p0); s.end_angle = s.start_angle + sw;
            break;
        }
        default:
            throw std::runtime_error(_u8L("sketch regions could not be found"));
        }
        out.push_back(s);
    }
}
} // namespace

std::vector<SketchEngine::SketchCell> SketchEngine::arrangement_cells(const std::vector<SketchEntity>& entities, const SketchPlane& plane)
{
    std::vector<SketchCell> out;
    for (const TopoDS_Face& f : arrangement_faces(entities, plane)) {
        SketchCell c;
        const TopoDS_Wire ow = BRepTools::OuterWire(f);
        arr_wire_entities(ow, plane, c.outer);
        for (TopExp_Explorer wx(f, TopAbs_WIRE); wx.More(); wx.Next())
            if (!wx.Current().IsSame(ow)) {
                std::vector<SketchEntity> h;
                arr_wire_entities(wx.Current(), plane, h);
                c.holes.push_back(std::move(h));
            }
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<SketchEntity> SketchEngine::mirror_entities(
    const std::vector<SketchEntity>& src, const Vec2d& a, const Vec2d& b)
{
    Vec2d dir = b - a;
    if (dir.norm() < 1e-12)
        return src;

    dir.normalize();

    auto reflect = [&](const Vec2d& p) -> Vec2d {
        Vec2d v = p - a;
        return a + (2.0 * v.dot(dir)) * dir - v;
    };

    std::vector<SketchEntity> out;
    out.reserve(src.size());

    for (const auto& e : src) {
        SketchEntity m = e;
        switch (e.type) {
        case SketchEntity::Type::Line:
            m.p0 = reflect(e.p0);
            m.p1 = reflect(e.p1);
            break;
        case SketchEntity::Type::Point:
            m.p0 = reflect(e.p0);
            break;
        case SketchEntity::Type::Circle:
            m.center = reflect(e.center);
            m.p0 = m.center;
            break;
        case SketchEntity::Type::Arc: {
            m.p0     = reflect(e.p0);
            m.p1     = reflect(e.p1);
            m.center = reflect(e.center);

            const Vec2d& c = m.center;
            m.start_angle = std::atan2(m.p0.y() - c.y(), m.p0.x() - c.x());
            double raw_end = std::atan2(m.p1.y() - c.y(), m.p1.x() - c.x());

            double s = e.end_angle - e.start_angle;

            double sweep = raw_end - m.start_angle;
            while (sweep <= -2.0 * M_PI) sweep += 2.0 * M_PI;
            while (sweep >=  2.0 * M_PI) sweep -= 2.0 * M_PI;

            if (s != 0.0 && sweep * s > 0.0) {
                if (sweep > 0.0)
                    sweep -= 2.0 * M_PI;
                else
                    sweep += 2.0 * M_PI;
            }

            m.end_angle = m.start_angle + sweep;
            m.radius    = e.radius;
            break;
        }
        case SketchEntity::Type::Ellipse:
        case SketchEntity::Type::EllipseArc: {
            m.center = reflect(e.center);
            // Reflect the major-axis direction; a/b unchanged.
            const Vec2d majdir(std::cos(e.rotation), std::sin(e.rotation));
            const Vec2d rdir = reflect(e.center + majdir) - m.center;
            m.rotation = std::atan2(rdir.y(), rdir.x());
            if (e.type == SketchEntity::Type::Ellipse) {
                m.p0 = m.center;
            } else {
                m.p0 = reflect(e.p0);
                m.p1 = reflect(e.p1);
                // Reflection reverses orientation. Like the Arc branch above, this pass keeps
                // each angle with ITS point (start with p0) and lets the sweep run clockwise;
                // the reversal pass below then swaps points and angles together, giving a CCW
                // arc whose start is p0. Pairing them crosswise here would be undone by that
                // same swap and produce the complementary arc.
                auto param = [&](const Vec2d& P) {
                    const Vec2d d  = P - m.center;
                    const double cu = std::cos(m.rotation), su = std::sin(m.rotation);
                    const double u =  d.x() * cu + d.y() * su;
                    const double v = -d.x() * su + d.y() * cu;
                    return std::atan2(v / std::max(e.rminor, 1e-9), u / std::max(e.radius, 1e-9));
                };
                m.start_angle = param(m.p0);
                m.end_angle   = param(m.p1);
                while (m.end_angle >= m.start_angle) m.end_angle -= 2.0 * M_PI;
            }
            break;
        }
        case SketchEntity::Type::BSpline:
            for (auto& cp : m.ctrl) cp = reflect(cp);
            m.p0 = reflect(e.p0);
            m.p1 = reflect(e.p1);
            break;
        }
        out.push_back(m);
    }

    // A REFLECTION REVERSES ORIENTATION, so the reflected half is handed back reversed — in
    // order, and each entity flipped — or it does not CONTINUE the chain it was made from.
    //
    // Draw half a stadium left-to-right along the bottom, round the cap, right-to-left along the
    // top, ending at (0, R). Reflecting each entity in place gives a half whose top run STARTS at
    // (-L, R) and ENDS at (0, R): it meets the original head-to-head, not head-to-tail. Every
    // consumer that walks the loop then has to cope, and two already had to be taught — the loop
    // area cancelled its own arc correction against the negated sweep, and offset put the
    // reflected half on the wrong side because it read each entity's STORED direction. Reversed
    // here, the two halves are one walkable chain and a mirrored CCW loop stays CCW.
    std::reverse(out.begin(), out.end());
    for (SketchEntity& m : out) {
        switch (m.type) {
        case SketchEntity::Type::Line:
            std::swap(m.p0, m.p1);
            break;
        case SketchEntity::Type::Arc:
        case SketchEntity::Type::EllipseArc:
            std::swap(m.p0, m.p1);
            std::swap(m.start_angle, m.end_angle);   // what "walked the other way" means
            break;
        case SketchEntity::Type::BSpline:
            std::swap(m.p0, m.p1);
            std::reverse(m.ctrl.begin(), m.ctrl.end());
            break;
        default:
            break;   // circle, ellipse, point: no direction to reverse
        }
    }

    return out;
}

// ---- offset: chain-aware, with corner repair -------------------------------
//
// Offsetting each entity on its own is geometrically correct per entity and USELESS as a
// sketch operation: a closed rectangle offset that way comes back as four parallel segments
// that no longer touch, so the result is four open wires and nothing can be extruded from it
// (measured — tests/libslic3r/test_sketchprofile.cpp). A profile is a chain, and the property
// that has to survive the operation is the chain, not the individual coordinates.
//
// So the offset runs in three steps: split the input into chains of entities joined by shared
// endpoints; offset every entity in a chain; then repair each seam by trimming/extending the
// two neighbours to the intersection of their offset supports (a miter join). Closed chains
// get their last-to-first seam repaired too, which is what makes the result closed again.
namespace {

// Two ends are the same point when the WIRE BUILDER would weld them: a loop the viewport and
// the kernel treat as closed must offset as one closed chain, not as separate open pieces with
// unrepaired seams. The floor keeps exact coincidence meaningful with auto-close switched off.
bool off_same(const Vec2d& a, const Vec2d& b)
{
    const double tol = std::max(sketch_join_tol(), 1e-6);
    return (a - b).squaredNorm() <= tol * tol;
}

// Does this entity type take part in chaining (i.e. does it have two ends)?
bool off_is_open_curve(const SketchEntity& e)
{
    return e.type == SketchEntity::Type::Line || e.type == SketchEntity::Type::Arc;
}

// Infinite-support intersections. Each returns the candidate closest to `seed`, which is where
// the seam is expected to land, so the branch choice never depends on entity orientation.
bool off_pick(const std::vector<Vec2d>& cands, const Vec2d& seed, Vec2d& out)
{
    if (cands.empty()) return false;
    double best = std::numeric_limits<double>::max();
    for (const Vec2d& c : cands) {
        const double d = (c - seed).squaredNorm();
        if (d < best) { best = d; out = c; }
    }
    return true;
}

bool off_line_line(const Vec2d& a0, const Vec2d& a1, const Vec2d& b0, const Vec2d& b1,
                   const Vec2d& seed, Vec2d& out)
{
    const Vec2d da = a1 - a0, db = b1 - b0;
    const double den = da.x() * db.y() - da.y() * db.x();
    if (std::abs(den) < 1e-12) return false;                 // parallel: no miter exists
    const Vec2d w = b0 - a0;
    const double t = (w.x() * db.y() - w.y() * db.x()) / den;
    out = a0 + t * da;
    (void)seed;
    return true;
}

std::vector<Vec2d> off_line_circle(const Vec2d& p0, const Vec2d& p1, const Vec2d& c, double r)
{
    std::vector<Vec2d> out;
    Vec2d d = p1 - p0;
    const double dd = d.squaredNorm();
    if (dd < 1e-18 || r <= 0.0) return out;
    const Vec2d f = p0 - c;
    const double b = 2.0 * f.dot(d), cc = f.squaredNorm() - r * r;
    const double disc = b * b - 4.0 * dd * cc;
    if (disc < 0.0) return out;
    const double sq = std::sqrt(disc);
    out.push_back(p0 + ((-b - sq) / (2.0 * dd)) * d);
    out.push_back(p0 + ((-b + sq) / (2.0 * dd)) * d);
    return out;
}

std::vector<Vec2d> off_circle_circle(const Vec2d& c0, double r0, const Vec2d& c1, double r1)
{
    std::vector<Vec2d> out;
    const Vec2d d = c1 - c0;
    const double L = d.norm();
    if (L < 1e-12 || L > r0 + r1 || L < std::abs(r0 - r1)) return out;
    const double a = (r0 * r0 - r1 * r1 + L * L) / (2.0 * L);
    const double h2 = r0 * r0 - a * a;
    const double h = h2 > 0.0 ? std::sqrt(h2) : 0.0;
    const Vec2d u = d / L, n(-u.y(), u.x());
    out.push_back(c0 + a * u + h * n);
    out.push_back(c0 + a * u - h * n);
    return out;
}

// Move one end of an entity to `q`, keeping the entity's kind consistent (an arc re-derives
// the parametric angle from its centre, and its sweep direction is preserved).
void off_set_end(SketchEntity& e, bool at_end, const Vec2d& q)
{
    if (e.type == SketchEntity::Type::Line) {
        (at_end ? e.p1 : e.p0) = q;
        return;
    }
    if (e.type != SketchEntity::Type::Arc) return;
    const bool ccw = e.end_angle >= e.start_angle;
    const double ang = std::atan2(q.y() - e.center.y(), q.x() - e.center.x());
    if (at_end) {
        e.p1 = q;
        double a = ang;
        if (ccw) { while (a < e.start_angle) a += 2.0 * M_PI; while (a - e.start_angle > 2.0 * M_PI) a -= 2.0 * M_PI; }
        else     { while (a > e.start_angle) a -= 2.0 * M_PI; while (e.start_angle - a > 2.0 * M_PI) a += 2.0 * M_PI; }
        e.end_angle = a;
    } else {
        e.p0 = q;
        double a = ang;
        if (ccw) { while (a > e.end_angle) a -= 2.0 * M_PI; while (e.end_angle - a > 2.0 * M_PI) a += 2.0 * M_PI; }
        else     { while (a < e.end_angle) a += 2.0 * M_PI; while (a - e.end_angle > 2.0 * M_PI) a -= 2.0 * M_PI; }
        e.start_angle = a;
    }
}

// Offset ONE entity, unrepaired. Returns false for the kinds v1 does not offset.
bool off_one(const SketchEntity& e, double d, SketchEntity& out)
{
    switch (e.type) {
    case SketchEntity::Type::Line: {
        Vec2d t = e.p1 - e.p0;
        if (t.norm() < 1e-12) return false;
        t.normalize();
        const Vec2d n(-t.y(), t.x());
        out = e;
        out.p0 = e.p0 + d * n;
        out.p1 = e.p1 + d * n;
        return true;
    }
    case SketchEntity::Type::Circle: {
        // A circle runs CCW (it is what a 360° CCW arc chain closes into), so the rule below
        // applies to it too: +d is the left side, the inside, and the radius SHRINKS. Were it to
        // grow, a full circle and the same outline drawn as arcs would offset opposite ways.
        const double r = e.radius - d;
        if (r <= 1e-9) return false;
        out = e; out.radius = r; out.p0 = out.center;
        return true;
    }
    case SketchEntity::Type::Arc: {
        // Same convention as the Line above: +d moves the curve to the LEFT of its direction
        // of travel. For a CCW arc the left side is the inside, so the radius SHRINKS; for a
        // CW arc it grows. Reading the sign off the sweep is what keeps a stadium outline
        // (lines + caps) offsetting as one body instead of the lines going one way and the
        // caps the other — which is what a plain `radius + d` did.
        const double sgn = (e.end_angle >= e.start_angle) ? -1.0 : 1.0;
        const double r = e.radius + sgn * d;
        if (r <= 1e-9) return false;
        out = e;
        out.radius = r;
        out.p0 = e.center + r * Vec2d(std::cos(e.start_angle), std::sin(e.start_angle));
        out.p1 = e.center + r * Vec2d(std::cos(e.end_angle),   std::sin(e.end_angle));
        return true;
    }
    default:
        // Point has nothing to offset; a true parallel of an ellipse is not an ellipse and of a
        // spline is not a same-degree spline, so both stay out of v1 rather than lie about it.
        return false;
    }
}

// Repair the seam between `a`'s end and `b`'s start: both are trimmed/extended to the
// intersection of their infinite supports nearest the gap. Returns false when no such point
// exists (parallel lines, non-intersecting circles), in which case the seam stays open.
bool off_join(SketchEntity& a, SketchEntity& b)
{
    const Vec2d seed = 0.5 * (a.p1 + b.p0);
    Vec2d q;
    const bool aL = a.type == SketchEntity::Type::Line;
    const bool bL = b.type == SketchEntity::Type::Line;
    if (aL && bL) {
        if (!off_line_line(a.p0, a.p1, b.p0, b.p1, seed, q)) return false;
    } else if (aL) {
        if (!off_pick(off_line_circle(a.p0, a.p1, b.center, b.radius), seed, q)) return false;
    } else if (bL) {
        if (!off_pick(off_line_circle(b.p0, b.p1, a.center, a.radius), seed, q)) return false;
    } else {
        if (!off_pick(off_circle_circle(a.center, a.radius, b.center, b.radius), seed, q)) return false;
    }
    off_set_end(a, true,  q);
    off_set_end(b, false, q);
    return true;
}

// Normalise an entity that was offset while traversed REVERSED to head-to-tail traversal order:
// swap its stored ends so p0 is the traversal start and p1 the traversal end. An arc must swap
// its stored sweep too, because "traversed the other way" reverses the stored sweep direction.
void off_reverse(SketchEntity& e)
{
    std::swap(e.p0, e.p1);
    if (e.type == SketchEntity::Type::Arc)
        std::swap(e.start_angle, e.end_angle);
}

} // namespace

std::vector<SketchEntity> SketchEngine::offset_entities(
    const std::vector<SketchEntity>& src, double d)
{
    std::vector<SketchEntity> out;

    // Closed and unchainable kinds first: they carry no seams, so they pass straight through.
    std::vector<int> open_idx;
    for (int i = 0; i < int(src.size()); ++i) {
        if (off_is_open_curve(src[i])) { open_idx.push_back(i); continue; }
        SketchEntity o;
        if (off_one(src[i], d, o)) out.push_back(o);
    }

    std::vector<bool> used(open_idx.size(), false);

    // Stored endpoints of the k-th open entity.
    auto ends = [&](int k, Vec2d& p0, Vec2d& p1) { p0 = src[open_idx[k]].p0; p1 = src[open_idx[k]].p1; };

    // An endpoint shared by no OTHER unused open curve is a FREE end: the loose end of an open
    // chain rather than a seam. (`used` matters — entities already pulled into a chain must not
    // count, otherwise the far end of the chain we just walked would look shared.)
    auto is_free = [&](int k, const Vec2d& pt) {
        for (size_t j = 0; j < open_idx.size(); ++j) {
            if (int(j) == k || used[j]) continue;
            Vec2d q0, q1; ends(int(j), q0, q1);
            if (off_same(pt, q0) || off_same(pt, q1)) return false;
        }
        return true;
    };

    struct Chain {
        std::vector<std::pair<int, bool>> items;   // (entity index, reversed)
        Vec2d start, end;                          // traversal start/end points
    };

    // Walk one chain from the unused seed `s`, traversing AWAY from its free end. `reversed`
    // means the traversal enters at the entity's p1 and leaves at its p0, i.e. the entity is
    // travelled opposite to its STORED direction. An entity whose p1 is free (but p0 is not)
    // is the head of an open chain and must start reversed; an isolated entity or a closed
    // loop starts forward.
    auto walk = [&](int s) -> Chain {
        Chain c;
        Vec2d s0, s1; ends(s, s0, s1);
        const bool rev = !is_free(s, s0) && is_free(s, s1);
        c.items.emplace_back(s, rev);
        used[s] = true;
        c.start = rev ? s1 : s0;
        c.end   = rev ? s0 : s1;
        for (;;) {
            int  nxt  = -1;
            bool nrev = false;
            for (size_t j = 0; j < open_idx.size(); ++j) {
                if (used[j]) continue;
                Vec2d q0, q1; ends(int(j), q0, q1);
                if (off_same(c.end, q0)) { nxt = int(j); nrev = false; break; }
                if (off_same(c.end, q1)) { nxt = int(j); nrev = true;  break; }
            }
            if (nxt < 0) break;
            c.items.emplace_back(nxt, nrev);
            used[nxt] = true;
            Vec2d q0, q1; ends(nxt, q0, q1);
            c.end = nrev ? q0 : q1;
        }
        return c;
    };

    // Offset one chain as traversed: every entity is offset with an EFFECTIVE distance that
    // already accounts for how it was walked, then reversed entities have their stored ends
    // swapped so the emitted chain is head-to-tail in traversal order (which is what keeps the
    // seam repair below — and any later offset/mirror — well-oriented). A chain whose final
    // traversal end coincides with its first traversal start is CLOSED.
    auto emit = [&](const Chain& c) {
        const bool closed = c.items.size() > 1 && off_same(c.end, c.start);
        std::vector<SketchEntity> off;
        off.reserve(c.items.size());
        for (const auto& it : c.items) {
            // A reversed entity offsets with -d rather than +d:
            //  * a line walked backwards has its left-hand side on the other side, so -d;
            //  * an arc walked backwards has its sweep sign effectively flipped, which is exactly
            //    the `sgn` term off_one reads, so -d again.
            const double ed = it.second ? -d : d;
            SketchEntity o;
            if (!off_one(src[open_idx[it.first]], ed, o)) continue;
            if (it.second) off_reverse(o);
            off.push_back(o);
        }
        if (off.empty()) return;
        for (size_t i = 0; i + 1 < off.size(); ++i) off_join(off[i], off[i + 1]);
        if (closed && off.size() > 1) off_join(off.back(), off.front());
        for (auto& o : off) out.push_back(o);
    };

    // Pass 1: open chains, seeded at a free end so they are never entered mid-way (which would
    // split one open chain in two and lose a seam).
    for (size_t s = 0; s < open_idx.size(); ++s) {
        if (used[s]) continue;
        Vec2d s0, s1; ends(int(s), s0, s1);
        if (!is_free(int(s), s0) && !is_free(int(s), s1)) continue;
        emit(walk(int(s)));
    }
    // Pass 2: what is left has no free end and is a CLOSED loop; start anywhere, forward.
    for (size_t s = 0; s < open_idx.size(); ++s) {
        if (used[s]) continue;
        emit(walk(int(s)));
    }

    return out;
}

std::vector<SketchEntity> SketchEngine::array_entities(
    const std::vector<SketchEntity>& src, int count,
    const Vec2d& step, double angle_step, const Vec2d& pivot)
{
    std::vector<SketchEntity> out;
    if (count < 2) return out;

    for (int i = 1; i < count; ++i) {
        const double ang = i * angle_step;
        const double ca = std::cos(ang), sa = std::sin(ang);
        const Vec2d  tr  = double(i) * step;
        // Rigid map: rotate about pivot by `ang`, then translate by `tr`.
        auto xf = [&](const Vec2d& p) -> Vec2d {
            const Vec2d d = p - pivot;
            return Vec2d(pivot.x() + ca * d.x() - sa * d.y(),
                         pivot.y() + sa * d.x() + ca * d.y()) + tr;
        };

        for (const auto& e : src) {
            SketchEntity m = e;   // carry construction flag, radii, etc.
            switch (e.type) {
            case SketchEntity::Type::Line:
                m.p0 = xf(e.p0); m.p1 = xf(e.p1);
                break;
            case SketchEntity::Type::Point:
                m.p0 = xf(e.p0);
                break;
            case SketchEntity::Type::Circle:
                m.center = xf(e.center); m.p0 = m.center;   // radius unchanged
                break;
            case SketchEntity::Type::Arc: {
                m.center      = xf(e.center);
                m.start_angle = e.start_angle + ang;
                m.end_angle   = e.end_angle   + ang;        // rigid: sweep preserved
                m.p0 = m.center + e.radius * Vec2d(std::cos(m.start_angle), std::sin(m.start_angle));
                m.p1 = m.center + e.radius * Vec2d(std::cos(m.end_angle),   std::sin(m.end_angle));
                break;
            }
            case SketchEntity::Type::Ellipse:
            case SketchEntity::Type::EllipseArc:
                m.center   = xf(e.center);
                m.rotation = e.rotation + ang;              // major axis rotates with the body
                if (e.type == SketchEntity::Type::Ellipse) {
                    m.p0 = m.center;
                } else {
                    m.p0 = xf(e.p0); m.p1 = xf(e.p1);
                    // Parametric angles are in the (rotated) body frame -> unchanged.
                }
                break;
            case SketchEntity::Type::BSpline:
                for (auto& cp : m.ctrl) cp = xf(cp);
                m.p0 = xf(e.p0); m.p1 = xf(e.p1);
                break;
            }
            out.push_back(m);
        }
    }
    return out;
}

std::vector<SketchEntity> SketchEngine::transform_entities(
    const std::vector<SketchEntity>& src,
    const Vec2d& move, double angle, double scale, const Vec2d& pivot)
{
    std::vector<SketchEntity> out;
    out.reserve(src.size());
    const double ca = std::cos(angle), sa = std::sin(angle);
    const double rs = std::abs(scale);   // radii are unsigned magnitudes
    // A negative scale is |scale| plus a half turn about the pivot: points get that from xf()
    // below, and angle-valued fields (arc ends, ellipse axis) need the same extra pi.
    const double turn = angle + (scale < 0.0 ? M_PI : 0.0);
    // Affine map: translate pivot to origin, scale, rotate, then translate by `move`.
    auto xf = [&](const Vec2d& p) -> Vec2d {
        const Vec2d d = scale * (p - pivot);
        return Vec2d(pivot.x() + ca * d.x() - sa * d.y(),
                     pivot.y() + sa * d.x() + ca * d.y()) + move;
    };

    for (const auto& e : src) {
        SketchEntity m = e;   // carry construction flag, etc.
        switch (e.type) {
        case SketchEntity::Type::Line:
            m.p0 = xf(e.p0); m.p1 = xf(e.p1);
            break;
        case SketchEntity::Type::Point:
            m.p0 = xf(e.p0);
            break;
        case SketchEntity::Type::Circle:
            m.center = xf(e.center); m.radius = e.radius * rs; m.p0 = m.center;
            break;
        case SketchEntity::Type::Arc: {
            m.center      = xf(e.center);
            m.radius      = e.radius * rs;
            m.start_angle = e.start_angle + turn;
            m.end_angle   = e.end_angle   + turn;    // rigid sweep, shifted by rotation
            m.p0 = m.center + m.radius * Vec2d(std::cos(m.start_angle), std::sin(m.start_angle));
            m.p1 = m.center + m.radius * Vec2d(std::cos(m.end_angle),   std::sin(m.end_angle));
            break;
        }
        case SketchEntity::Type::Ellipse:
        case SketchEntity::Type::EllipseArc:
            m.center   = xf(e.center);
            m.radius   = e.radius * rs;
            m.rminor   = e.rminor * rs;
            m.rotation = e.rotation + turn;           // major axis rotates with the body
            if (e.type == SketchEntity::Type::Ellipse) {
                m.p0 = m.center;
            } else {
                m.p0 = xf(e.p0); m.p1 = xf(e.p1);
                // Parametric angles live in the (rotated) body frame -> unchanged.
            }
            break;
        case SketchEntity::Type::BSpline:
            for (auto& cp : m.ctrl) cp = xf(cp);
            m.p0 = xf(e.p0); m.p1 = xf(e.p1);
            break;
        }
        out.push_back(m);
    }
    return out;
}

bool SketchEngine::fillet_lines(const SketchEntity& a, const SketchEntity& b, double r,
                                SketchEntity& a_out, SketchEntity& b_out, SketchEntity& arc_out)
{
    if (a.type != SketchEntity::Type::Line || b.type != SketchEntity::Type::Line || r <= 1e-9)
        return false;

    Vec2d da = a.p1 - a.p0;
    Vec2d db = b.p1 - b.p0;
    double denom = da.x() * db.y() - da.y() * db.x();
    if (std::abs(denom) < 1e-12)
        return false;

    Vec2d diff = b.p0 - a.p0;
    double s = (diff.x() * db.y() - diff.y() * db.x()) / denom;
    Vec2d C = a.p0 + s * da;

    Vec2d ua;
    int   a_near_idx;
    {
        double d0 = (a.p0 - C).norm();
        double d1 = (a.p1 - C).norm();
        if (d0 <= d1) {
            a_near_idx = 0;
            ua = a.p1 - C;
        } else {
            a_near_idx = 1;
            ua = a.p0 - C;
        }
    }
    if (ua.norm() < 1e-12) return false;
    ua.normalize();

    Vec2d ub;
    int   b_near_idx;
    {
        double d0 = (b.p0 - C).norm();
        double d1 = (b.p1 - C).norm();
        if (d0 <= d1) {
            b_near_idx = 0;
            ub = b.p1 - C;
        } else {
            b_near_idx = 1;
            ub = b.p0 - C;
        }
    }
    if (ub.norm() < 1e-12) return false;
    ub.normalize();

    double cosT = ua.dot(ub);
    cosT = std::max(-1.0, std::min(1.0, cosT));
    double theta = std::acos(cosT);
    if (theta < 1e-6 || theta > M_PI - 1e-6)
        return false;

    double t = r / std::tan(theta / 2.0);
    {
        Vec2d a_far = (a_near_idx == 0) ? a.p1 : a.p0;
        Vec2d b_far = (b_near_idx == 0) ? b.p1 : b.p0;
        if (t > (a_far - C).norm() || t > (b_far - C).norm())
            return false;
    }

    Vec2d Ta = C + t * ua;
    Vec2d Tb = C + t * ub;

    Vec2d bis = ua + ub;
    if (bis.norm() < 1e-12) return false;
    bis.normalize();

    double dCO = r / std::sin(theta / 2.0);
    Vec2d O = C + dCO * bis;

    a_out = a;
    b_out = b;
    if (a_near_idx == 0)
        a_out.p0 = Ta;
    else
        a_out.p1 = Ta;

    if (b_near_idx == 0)
        b_out.p0 = Tb;
    else
        b_out.p1 = Tb;

    arc_out = SketchEntity{};
    arc_out.type        = SketchEntity::Type::Arc;
    arc_out.center      = O;
    arc_out.radius      = r;
    arc_out.p0          = Ta;
    arc_out.p1          = Tb;
    arc_out.start_angle = std::atan2(Ta.y() - O.y(), Ta.x() - O.x());

    double sb = std::atan2(Tb.y() - O.y(), Tb.x() - O.x());
    double sweep = sb - arc_out.start_angle;
    while (sweep <= -M_PI) sweep += 2.0 * M_PI;
    while (sweep >   M_PI) sweep -= 2.0 * M_PI;
    arc_out.end_angle = arc_out.start_angle + sweep;

    return true;
}

bool SketchEngine::chamfer_lines(const SketchEntity& a, const SketchEntity& b, double d,
                                 SketchEntity& a_out, SketchEntity& b_out, SketchEntity& seg_out)
{
    if (a.type != SketchEntity::Type::Line || b.type != SketchEntity::Type::Line || d <= 1e-9)
        return false;

    Vec2d da = a.p1 - a.p0;
    Vec2d db = b.p1 - b.p0;
    double denom = da.x() * db.y() - da.y() * db.x();
    if (std::abs(denom) < 1e-12)
        return false;   // parallel: no corner to chamfer

    // Shared corner = line/line intersection.
    Vec2d diff = b.p0 - a.p0;
    double s = (diff.x() * db.y() - diff.y() * db.x()) / denom;
    Vec2d C = a.p0 + s * da;

    // For each line, unit vector pointing from the corner toward its far endpoint
    // (the endpoint that is kept); the near endpoint is the one trimmed back.
    auto pick = [&](const SketchEntity& ln, int& near_idx, Vec2d& u) -> bool {
        double d0 = (ln.p0 - C).norm();
        double d1 = (ln.p1 - C).norm();
        if (d0 <= d1) { near_idx = 0; u = ln.p1 - C; }
        else          { near_idx = 1; u = ln.p0 - C; }
        if (u.norm() < 1e-12) return false;
        u.normalize();
        return true;
    };
    int a_near_idx, b_near_idx;
    Vec2d ua, ub;
    if (!pick(a, a_near_idx, ua)) return false;
    if (!pick(b, b_near_idx, ub)) return false;

    // Reject collinear (no real corner) and ensure the setback fits both lines.
    double cosT = std::max(-1.0, std::min(1.0, ua.dot(ub)));
    if (cosT > 1.0 - 1e-9 || cosT < -1.0 + 1e-9)
        return false;
    {
        Vec2d a_far = (a_near_idx == 0) ? a.p1 : a.p0;
        Vec2d b_far = (b_near_idx == 0) ? b.p1 : b.p0;
        if (d > (a_far - C).norm() || d > (b_far - C).norm())
            return false;
    }

    Vec2d Ta = C + d * ua;
    Vec2d Tb = C + d * ub;

    a_out = a;
    b_out = b;
    if (a_near_idx == 0) a_out.p0 = Ta; else a_out.p1 = Ta;
    if (b_near_idx == 0) b_out.p0 = Tb; else b_out.p1 = Tb;

    seg_out = SketchEntity{};
    seg_out.type = SketchEntity::Type::Line;
    seg_out.p0   = Ta;
    seg_out.p1   = Tb;
    return true;
}

static std::vector<double> line_entity_hits(const Vec2d& a0, const Vec2d& adir,
                                            const SketchEntity& other)
{
    std::vector<double> hits;
    double La2 = adir.dot(adir);
    if (La2 < 1e-18) return hits;

    switch (other.type) {
    case SketchEntity::Type::Line: {
        Vec2d bdir = other.p1 - other.p0;
        double bxa = bdir.x() * adir.y() - bdir.y() * adir.x();
        if (std::abs(bxa) < 1e-12) return hits;

        Vec2d w  = a0 - other.p0;
        double u = (w.x() * adir.y() - w.y() * adir.x()) / bxa;
        if (u < -1e-9 || u > 1.0 + 1e-9) return hits;

        double axb = adir.x() * bdir.y() - adir.y() * bdir.x();
        Vec2d  w2  = other.p0 - a0;
        double t   = (w2.x() * bdir.y() - w2.y() * bdir.x()) / axb;
        hits.push_back(t);
        break;
    }
    case SketchEntity::Type::Circle:
    case SketchEntity::Type::Arc: {
        double R = other.radius;
        Vec2d f = a0 - other.center;
        double A  = La2;
        double B  = 2.0 * adir.dot(f);
        double Cc = f.dot(f) - R * R;
        double disc = B * B - 4.0 * A * Cc;
        if (disc < -1e-12) return hits;
        if (disc < 0.0) disc = 0.0;
        double sq = std::sqrt(disc);
        double t1 = (-B - sq) / (2.0 * A);
        double t2 = (-B + sq) / (2.0 * A);

        auto angle_in_sweep = [&](const Vec2d& P) -> bool {
            double phi   = std::atan2(P.y() - other.center.y(), P.x() - other.center.x());
            double sweep = other.end_angle - other.start_angle;
            double delta = phi - other.start_angle;
            if (sweep >= 0.0) {
                while (delta < -1e-9) delta += 2.0 * M_PI;
                while (delta > 2.0 * M_PI) delta -= 2.0 * M_PI;
                return delta <= sweep + 1e-9;
            } else {
                while (delta > 1e-9) delta -= 2.0 * M_PI;
                while (delta < -2.0 * M_PI) delta += 2.0 * M_PI;
                return delta >= sweep - 1e-9;
            }
        };

        auto check = [&](double t) {
            Vec2d P = a0 + t * adir;
            if (other.type == SketchEntity::Type::Circle || angle_in_sweep(P))
                hits.push_back(t);
        };

        check(t1);
        if (disc > 1e-12)
            check(t2);
        break;
    }
    default:
        break;
    }

    return hits;
}

// Angles (atan2, radians) where `other` crosses the circle of radius R about C.
// For Arc/Circle cutters the crossing point must lie within the cutter's own
// sweep (a full circle always qualifies). Powers arc/circle-subject trim/extend,
// where the subject is parametrized by angle rather than by a line ray param.
static std::vector<double> circle_cross_angles(const Vec2d& C, double R,
                                               const SketchEntity& other)
{
    std::vector<double> out;
    if (R < 1e-12) return out;

    auto on_other = [&](const Vec2d& P) -> bool {
        switch (other.type) {
        case SketchEntity::Type::Line: {
            Vec2d d = other.p1 - other.p0;
            double L2 = d.dot(d);
            if (L2 < 1e-18) return false;
            double u = (P - other.p0).dot(d) / L2;
            return u > -1e-9 && u < 1.0 + 1e-9;
        }
        case SketchEntity::Type::Circle:
            return true;
        case SketchEntity::Type::Arc: {
            double phi   = std::atan2(P.y() - other.center.y(), P.x() - other.center.x());
            double sweep = other.end_angle - other.start_angle;
            double delta = phi - other.start_angle;
            if (sweep >= 0.0) {
                while (delta < -1e-9) delta += 2.0 * M_PI;
                while (delta > 2.0 * M_PI) delta -= 2.0 * M_PI;
                return delta <= sweep + 1e-9;
            } else {
                while (delta > 1e-9) delta -= 2.0 * M_PI;
                while (delta < -2.0 * M_PI) delta += 2.0 * M_PI;
                return delta >= sweep - 1e-9;
            }
        }
        default:
            return false;
        }
    };
    auto add = [&](const Vec2d& P) {
        out.push_back(std::atan2(P.y() - C.y(), P.x() - C.x()));
    };

    switch (other.type) {
    case SketchEntity::Type::Line: {
        Vec2d a0 = other.p0, adir = other.p1 - other.p0;
        double A = adir.dot(adir);
        if (A < 1e-18) break;
        Vec2d f = a0 - C;
        double B  = 2.0 * adir.dot(f);
        double Cc = f.dot(f) - R * R;
        double disc = B * B - 4.0 * A * Cc;
        if (disc < 0.0) break;
        double sq = std::sqrt(disc);
        Vec2d P1 = a0 + ((-B - sq) / (2.0 * A)) * adir;
        if (on_other(P1)) add(P1);
        if (disc > 1e-12) {
            Vec2d P2 = a0 + ((-B + sq) / (2.0 * A)) * adir;
            if (on_other(P2)) add(P2);
        }
        break;
    }
    case SketchEntity::Type::Circle:
    case SketchEntity::Type::Arc: {
        Vec2d  C2 = other.center;
        double R2 = other.radius;
        Vec2d  d  = C2 - C;
        double dd = d.norm();
        if (dd < 1e-12) break;                          // concentric
        if (dd > R + R2 + 1e-9) break;                  // too far apart
        if (dd < std::abs(R - R2) - 1e-9) break;        // one circle inside the other
        double a  = (R * R - R2 * R2 + dd * dd) / (2.0 * dd);
        double h2 = R * R - a * a;
        if (h2 < 0.0) h2 = 0.0;
        double h   = std::sqrt(h2);
        Vec2d  mid = C + (a / dd) * d;
        Vec2d  perp(-d.y() / dd, d.x() / dd);
        Vec2d  P1 = mid + h * perp;
        if (on_other(P1)) add(P1);
        if (h > 1e-12) {
            Vec2d P2 = mid - h * perp;
            if (on_other(P2)) add(P2);
        }
        break;
    }
    default:
        break;
    }
    return out;
}

// Wrap x into [0, 2pi).
static double wrap_2pi(double x)
{
    while (x < 0.0)         x += 2.0 * M_PI;
    while (x >= 2.0 * M_PI) x -= 2.0 * M_PI;
    return x;
}

// An arc's endpoints are stored twice: as angles and as p0/p1. Everything downstream reads
// p0/p1 (the wire builder welds on them, the solver seeds from them, snapping uses them), so
// any edit of the angles must write them back or the arc's ends silently stay where they were.
static void sync_arc_ends(SketchEntity& e)
{
    e.p0 = e.center + e.radius * Vec2d(std::cos(e.start_angle), std::sin(e.start_angle));
    e.p1 = e.center + e.radius * Vec2d(std::cos(e.end_angle),   std::sin(e.end_angle));
}

bool SketchEngine::trim_entity(SketchEntity& e, const std::vector<SketchEntity>& others,
                               const Vec2d& pick)
{
    // Arc subject: parametrize by sweep fraction u in [0,1]; cut on the picked side.
    if (e.type == SketchEntity::Type::Arc) {
        double sweep = e.end_angle - e.start_angle;
        if (std::abs(sweep) < 1e-12) return false;
        double phi_pick = std::atan2(pick.y() - e.center.y(), pick.x() - e.center.x());
        double u_pick = (phi_pick - e.start_angle) / sweep;
        // Bring the pick onto the arc's [0,1] domain.
        while (u_pick < -1e-9) u_pick += (2.0 * M_PI) / std::abs(sweep);
        u_pick = std::max(0.0, std::min(1.0, u_pick));

        std::vector<double> cuts;
        for (const auto& other : others) {
            for (double phi : circle_cross_angles(e.center, e.radius, other)) {
                double u = (phi - e.start_angle) / sweep;
                while (u < -1e-9) u += (2.0 * M_PI) / std::abs(sweep);
                if (u > 1e-9 && u < 1.0 - 1e-9) cuts.push_back(u);
            }
        }
        if (cuts.empty()) return false;

        if (u_pick <= 0.5) {
            double uc = std::numeric_limits<double>::max();
            for (double u : cuts) if (u > u_pick + 1e-9 && u < uc) uc = u;
            if (uc == std::numeric_limits<double>::max()) return false;
            e.start_angle = e.start_angle + uc * sweep;   // drop [0, uc)
        } else {
            double uc = -std::numeric_limits<double>::max();
            for (double u : cuts) if (u < u_pick - 1e-9 && u > uc) uc = u;
            if (uc == -std::numeric_limits<double>::max()) return false;
            e.end_angle = e.start_angle + uc * sweep;      // drop (uc, 1]
        }
        sync_arc_ends(e);
        return true;
    }

    // Circle subject: trimming opens it into an Arc that excludes the picked gap.
    if (e.type == SketchEntity::Type::Circle) {
        std::vector<double> ang;
        for (const auto& other : others)
            for (double phi : circle_cross_angles(e.center, e.radius, other))
                ang.push_back(wrap_2pi(phi));
        std::sort(ang.begin(), ang.end());
        ang.erase(std::unique(ang.begin(), ang.end(),
                              [](double a, double b){ return std::abs(a - b) < 1e-7; }),
                  ang.end());
        if (ang.size() < 2) return false;

        double pk = wrap_2pi(std::atan2(pick.y() - e.center.y(), pick.x() - e.center.x()));
        const int n = int(ang.size());
        int idx = -1;
        for (int i = 0; i < n; ++i) {
            double lo = ang[i];
            double hi = (i + 1 < n) ? ang[i + 1] : ang[0] + 2.0 * M_PI;
            double p  = (pk < lo - 1e-12) ? pk + 2.0 * M_PI : pk;
            if (p >= lo - 1e-12 && p < hi + 1e-12) { idx = i; break; }
        }
        if (idx < 0) return false;
        double lo = ang[idx];
        double hi = (idx + 1 < n) ? ang[idx + 1] : ang[0] + 2.0 * M_PI;
        // Keep the complement of the (lo,hi) gap: sweep ccw from hi back round to lo.
        e.type        = SketchEntity::Type::Arc;
        e.start_angle = hi;
        e.end_angle   = lo + 2.0 * M_PI;
        sync_arc_ends(e);   // p0 was the circle's centre (circle convention); now the arc's start
        return true;
    }

    if (e.type != SketchEntity::Type::Line) return false;

    Vec2d adir = e.p1 - e.p0;
    double La2 = adir.dot(adir);
    if (La2 < 1e-18) return false;

    double t_pick = (pick - e.p0).dot(adir) / La2;
    t_pick = std::max(0.0, std::min(1.0, t_pick));

    std::vector<double> cuts;
    for (const auto& other : others) {
        auto h = line_entity_hits(e.p0, adir, other);
        for (double t : h) {
            if (t > 1e-9 && t < 1.0 - 1e-9)
                cuts.push_back(t);
        }
    }
    if (cuts.empty()) return false;

    if (t_pick <= 0.5) {
        double tc = std::numeric_limits<double>::max();
        for (double t : cuts) {
            if (t > t_pick + 1e-9 && t < tc)
                tc = t;
        }
        if (tc == std::numeric_limits<double>::max()) return false;
        e.p0 = e.p0 + tc * adir;
    } else {
        double tc = -std::numeric_limits<double>::max();
        for (double t : cuts) {
            if (t < t_pick - 1e-9 && t > tc)
                tc = t;
        }
        if (tc == -std::numeric_limits<double>::max()) return false;
        e.p1 = e.p0 + tc * adir;
    }

    return true;
}

bool SketchEngine::trim_split(const SketchEntity& e, const std::vector<SketchEntity>& others, const Vec2d& pick,
                              std::vector<TrimPiece>& out)
{
    out.clear();
    using Ty = SketchEntity::Type;
    struct Cut { double u; int by; };
    std::vector<Cut> cuts;
    constexpr double END = 1e-9;

    if (e.type == Ty::Line) {
        const Vec2d adir = e.p1 - e.p0;
        const double La2 = adir.dot(adir);
        if (La2 < 1e-18) return false;
        const double tp = std::max(0.0, std::min(1.0, (pick - e.p0).dot(adir) / La2));
        for (size_t i = 0; i < others.size(); ++i)
            for (double t : line_entity_hits(e.p0, adir, others[i]))
                if (t > END && t < 1.0 - END) cuts.push_back({ t, int(i) });
        if (cuts.empty()) return true;                     // nothing crosses it: the whole line is the piece under the pick
        double lo = 0.0, hi = 1.0; int blo = -1, bhi = -1;
        for (const Cut& c : cuts) {
            if (c.u <= tp + END && c.u > lo) { lo = c.u; blo = c.by; }
            if (c.u > tp + END && c.u < hi)  { hi = c.u; bhi = c.by; }
        }
        if (lo > END) {
            TrimPiece p; p.ent = e; p.ent.p1 = e.p0 + lo * adir; p.has_p0 = true; p.cutter_p1 = blo;
            out.push_back(std::move(p));
        }
        if (hi < 1.0 - END) {
            TrimPiece p; p.ent = e; p.ent.p0 = e.p0 + hi * adir; p.has_p1 = true; p.cutter_p0 = bhi;
            out.push_back(std::move(p));
        }
        return true;
    }

    if (e.type == Ty::Arc) {
        const double sweep = e.end_angle - e.start_angle;
        if (std::abs(sweep) < 1e-12) return false;
        const double phi_pick = std::atan2(pick.y() - e.center.y(), pick.x() - e.center.x());
        double up = (phi_pick - e.start_angle) / sweep;
        while (up < -1e-9) up += (2.0 * M_PI) / std::abs(sweep);
        up = std::max(0.0, std::min(1.0, up));
        for (size_t i = 0; i < others.size(); ++i)
            for (double phi : circle_cross_angles(e.center, e.radius, others[i])) {
                double u = (phi - e.start_angle) / sweep;
                while (u < -1e-9) u += (2.0 * M_PI) / std::abs(sweep);
                if (u > END && u < 1.0 - END) cuts.push_back({ u, int(i) });
            }
        if (cuts.empty()) return true;
        double lo = 0.0, hi = 1.0; int blo = -1, bhi = -1;
        for (const Cut& c : cuts) {
            if (c.u <= up + END && c.u > lo) { lo = c.u; blo = c.by; }
            if (c.u > up + END && c.u < hi)  { hi = c.u; bhi = c.by; }
        }
        if (lo > END) {
            TrimPiece p; p.ent = e; p.ent.end_angle = e.start_angle + lo * sweep; sync_arc_ends(p.ent);
            p.has_p0 = true; p.cutter_p1 = blo;
            out.push_back(std::move(p));
        }
        if (hi < 1.0 - END) {
            TrimPiece p; p.ent = e; p.ent.start_angle = e.start_angle + hi * sweep; sync_arc_ends(p.ent);
            p.has_p1 = true; p.cutter_p0 = bhi;
            out.push_back(std::move(p));
        }
        return true;
    }

    if (e.type == Ty::Circle) {
        struct A { double phi; int by; };
        std::vector<A> ang;
        for (size_t i = 0; i < others.size(); ++i)
            for (double phi : circle_cross_angles(e.center, e.radius, others[i])) ang.push_back({ wrap_2pi(phi), int(i) });
        std::sort(ang.begin(), ang.end(), [](const A& a, const A& b) { return a.phi < b.phi; });
        ang.erase(std::unique(ang.begin(), ang.end(), [](const A& a, const A& b) { return std::abs(a.phi - b.phi) < 1e-7; }), ang.end());
        if (ang.size() < 2) return true;                   // a circle needs two crossings to leave an arc; fewer and it all goes
        const double pk = wrap_2pi(std::atan2(pick.y() - e.center.y(), pick.x() - e.center.x()));
        const int n = int(ang.size());
        int idx = -1;
        for (int i = 0; i < n; ++i) {
            const double lo = ang[i].phi, hi = (i + 1 < n) ? ang[i + 1].phi : ang[0].phi + 2.0 * M_PI;
            const double p  = (pk < lo - 1e-12) ? pk + 2.0 * M_PI : pk;
            if (p >= lo - 1e-12 && p < hi + 1e-12) { idx = i; break; }
        }
        if (idx < 0) return false;
        const A lo = ang[idx];
        const A hi = ang[(idx + 1) % n];
        TrimPiece p; p.ent = e;
        p.ent.type = Ty::Arc;                              // the kept arc runs from the gap's far end round to its near end
        p.ent.start_angle = hi.phi; p.ent.end_angle = lo.phi + 2.0 * M_PI;
        if (p.ent.end_angle <= p.ent.start_angle) p.ent.end_angle += 2.0 * M_PI;
        sync_arc_ends(p.ent);
        p.cutter_p0 = hi.by; p.cutter_p1 = lo.by;
        out.push_back(std::move(p));
        return true;
    }
    return false;
}

bool SketchEngine::split_at(const SketchEntity& e, const Vec2d& pick, std::vector<TrimPiece>& out)
{
    out.clear();
    using Ty = SketchEntity::Type;
    constexpr double END = 1e-6;
    TrimPiece a, b;
    a.ent = b.ent = e;
    a.has_p0 = true; b.has_p1 = true;
    if (e.type == Ty::Line) {
        const Vec2d adir = e.p1 - e.p0;
        const double La2 = adir.dot(adir);
        if (La2 < 1e-18) return false;
        const double t = (pick - e.p0).dot(adir) / La2;
        if (t <= END || t >= 1.0 - END) return false;
        a.ent.p1 = b.ent.p0 = e.p0 + t * adir;
    } else if (e.type == Ty::Arc) {
        const double sweep = e.end_angle - e.start_angle;
        if (std::abs(sweep) < 1e-12) return false;
        double u = (std::atan2(pick.y() - e.center.y(), pick.x() - e.center.x()) - e.start_angle) / sweep;
        while (u < -1e-9) u += (2.0 * M_PI) / std::abs(sweep);
        if (u <= END || u >= 1.0 - END) return false;
        a.ent.end_angle = b.ent.start_angle = e.start_angle + u * sweep;
        sync_arc_ends(a.ent); sync_arc_ends(b.ent);
    } else
        return false;
    out.push_back(std::move(a));
    out.push_back(std::move(b));
    return true;
}

bool SketchEngine::extend_entity(SketchEntity& e, const std::vector<SketchEntity>& others,
                                 const Vec2d& pick)
{
    // Arc subject: grow the sweep toward the picked end up to the nearest crossing,
    // capped at a full turn so the arc never self-overlaps. (A Circle is already
    // closed — nothing to extend.)
    if (e.type == SketchEntity::Type::Arc) {
        double sweep = e.end_angle - e.start_angle;
        double mag   = std::abs(sweep);
        if (mag < 1e-12) return false;
        double sgn   = (sweep >= 0.0) ? 1.0 : -1.0;
        double room  = 2.0 * M_PI - mag;                 // max extra sweep before a full turn
        if (room <= 1e-9) return false;

        double phi_pick = std::atan2(pick.y() - e.center.y(), pick.x() - e.center.x());
        double up = wrap_2pi(sgn * (phi_pick - e.start_angle)) / mag;  // pick fraction on arc
        const bool extend_end = (up > 0.5);

        double best = std::numeric_limits<double>::max();
        for (const auto& other : others) {
            for (double phi : circle_cross_angles(e.center, e.radius, other)) {
                double adv = extend_end ? wrap_2pi(sgn * (phi - e.end_angle))
                                        : wrap_2pi(sgn * (e.start_angle - phi));
                if (adv > 1e-9 && adv <= room + 1e-9 && adv < best) best = adv;
            }
        }
        if (best == std::numeric_limits<double>::max()) return false;
        if (extend_end) e.end_angle   += sgn * best;
        else            e.start_angle -= sgn * best;
        sync_arc_ends(e);
        return true;
    }

    if (e.type != SketchEntity::Type::Line) return false;

    Vec2d adir = e.p1 - e.p0;
    double La2 = adir.dot(adir);
    if (La2 < 1e-18) return false;

    double t_pick = (pick - e.p0).dot(adir) / La2;

    std::vector<double> hits;
    for (const auto& other : others) {
        auto h = line_entity_hits(e.p0, adir, other);
        hits.insert(hits.end(), h.begin(), h.end());
    }
    if (hits.empty()) return false;

    if (t_pick > 0.5) {
        double tc = std::numeric_limits<double>::max();
        for (double t : hits) {
            if (t > 1.0 + 1e-9 && t < tc)
                tc = t;
        }
        if (tc == std::numeric_limits<double>::max()) return false;
        e.p1 = e.p0 + tc * adir;
    } else {
        double tc = -std::numeric_limits<double>::max();
        for (double t : hits) {
            if (t < -1e-9 && t > tc)
                tc = t;
        }
        if (tc == -std::numeric_limits<double>::max()) return false;
        e.p0 = e.p0 + tc * adir;
    }

    return true;
}

// Bridge: cubic Bézier with G1 continuity at both ends.
// Poles = {Pa, Pa + Ta*d/3, Pb + Tb*d/3, Pb}, where d = |Pb - Pa| and Ta/Tb are the OUTWARD
// tangents at the two ends (the direction you would leave each entity in). The curve leaves
// Pa along Ta and arrives at Pb along -Tb, i.e. continuing INTO b.
SketchEntity SketchEngine::make_bridge(const SketchEntity& a, int a_end,
                                       const SketchEntity& b, int b_end)
{
    auto endpoint = [](const SketchEntity& e, int end) -> Vec2d {
        return end == 0 ? e.p0 : e.p1;
    };

    auto tangent = [](const SketchEntity& e, int end, const Vec2d& fallback_dir) -> Vec2d {
        switch (e.type) {
        case SketchEntity::Type::Line: {
            Vec2d dir = end == 1 ? e.p1 - e.p0 : e.p0 - e.p1;
            double len = dir.norm();
            if (len < 1e-12) return fallback_dir;
            return dir / len;
        }
        case SketchEntity::Type::Arc: {
            double theta = end == 1 ? e.end_angle : e.start_angle;
            // Tangent to the circle at angle theta, CCW: (-sin θ, cos θ).
            // At end=1 (end_angle), the outward direction is along the sweep direction.
            // At end=0 (start_angle), outward is opposite the sweep direction.
            double sweep = e.end_angle - e.start_angle;
            int sign = end == 1 ? (sweep >= 0 ? 1 : -1) : (sweep >= 0 ? -1 : 1);
            Vec2d t(-std::sin(theta), std::cos(theta));
            return t * double(sign);
        }
        default:
            // ponytail: straight-ish bridge for unsupported entity types.
            return fallback_dir;
        }
    };

    const Vec2d Pa = endpoint(a, a_end);
    const Vec2d Pb = endpoint(b, b_end);
    const double d = (Pb - Pa).norm();

    // Fallback tangent direction: point toward the other endpoint.
    Vec2d fallback = d < 1e-9 ? Vec2d(1, 0) : (Pb - Pa) / d;
    Vec2d Ta = tangent(a, a_end, fallback);
    Vec2d Tb = tangent(b, b_end, fallback * -1.0);

    const double k = std::max(d, 1e-9) / 3.0;

    SketchEntity e;
    e.type         = SketchEntity::Type::BSpline;
    e.construction = false;
    // Pb + Tb*k, not minus: with Tb outward, minus put the last inner pole on b's side, so the
    // curve overshot Pb (and against a line arrived with a cusp instead of continuing into it).
    e.ctrl = { Pa, Pa + Ta * k, Pb + Tb * k, Pb };
    e.p0 = e.ctrl.front();
    e.p1 = e.ctrl.back();
    return e;
}

// ---- entity-constraint planning (Fase 4.2) ----
// Pure kernel port of DesignPanel::apply_entity_constraint's decision logic, so the GUI
// and the live-sketch tool share ONE legality/role/value decision instead of each carrying
// its own copy. The Coincident phantom-p1 defect was fixed in one branch and stayed alive
// in the next one down precisely because the logic lived in a wx method that could not be
// unit-tested. No wx, no translation: the caller maps ConstraintReject to a string.

int sketch_entity_ends(const SketchEntity& e, std::pair<SketchPointRole, Vec2d> out[2])
{
    using ET = SketchEntity::Type;
    using R  = SketchPointRole;
    switch (e.type) {
    case ET::Line: case ET::Arc: case ET::BSpline: case ET::EllipseArc:
        out[0] = {R::P0, e.p0}; out[1] = {R::P1, e.p1}; return 2;
    case ET::Point:
        out[0] = {R::P0, e.p0}; return 1;
    case ET::Circle: case ET::Ellipse:
        out[0] = {R::Center, e.center}; return 1;
    }
    return 0;
}

namespace {

// An arc's signed angular offset of `ang` from its start, within its sweep: true when the angle
// lies on the arc (with `tol` radians of slack at either end).
bool angle_on_arc(const SketchEntity& e, double ang, double tol)
{
    const double TWO_PI = 2.0 * M_PI;
    const double sweep  = e.end_angle - e.start_angle;
    double d = (sweep >= 0.0) ? ang - e.start_angle : e.start_angle - ang;
    d = std::fmod(d, TWO_PI);
    if (d < 0.0) d += TWO_PI;
    if (d > TWO_PI - tol) d -= TWO_PI;     // just before the start counts as the start
    return d >= -tol && d <= std::abs(sweep) + tol;
}

// Every point where two lines/arcs meet (tangent contact included). Exact, no sampling.
void entity_intersections(const SketchEntity& A, const SketchEntity& B, std::vector<Vec2d>& out)
{
    using T = SketchEntity::Type;
    const double eps = 1e-9;
    auto on_seg = [](const SketchEntity& L, const Vec2d& p) {
        const Vec2d d = L.p1 - L.p0;
        const double l2 = d.squaredNorm();
        if (l2 < 1e-24) return false;
        const double t = (p - L.p0).dot(d) / l2;
        return t >= -1e-9 && t <= 1.0 + 1e-9;
    };
    if (A.type == T::Line && B.type == T::Line) {
        const Vec2d r = A.p1 - A.p0, q = B.p1 - B.p0, w = B.p0 - A.p0;
        const double den = r.x() * q.y() - r.y() * q.x();
        if (std::abs(den) < eps * r.norm() * q.norm()) {
            // Parallel. Collinear overlap is a crossing wherever it is: report the overlap's
            // nearest end, which the caller then tests against the shared joints.
            if (std::abs(r.x() * w.y() - r.y() * w.x()) > 1e-9 * std::max(1.0, r.norm())) return;
            for (const Vec2d& p : { B.p0, B.p1 }) if (on_seg(A, p)) out.push_back(p);
            for (const Vec2d& p : { A.p0, A.p1 }) if (on_seg(B, p)) out.push_back(p);
            return;
        }
        const double t = (w.x() * q.y() - w.y() * q.x()) / den;
        const double u = (w.x() * r.y() - w.y() * r.x()) / den;
        if (t >= -1e-9 && t <= 1.0 + 1e-9 && u >= -1e-9 && u <= 1.0 + 1e-9) out.push_back(A.p0 + t * r);
        return;
    }
    if (A.type == T::Arc && B.type == T::Line) { entity_intersections(B, A, out); return; }
    if (A.type == T::Line && B.type == T::Arc) {
        const Vec2d d = A.p1 - A.p0, f = A.p0 - B.center;
        const double a = d.squaredNorm(), b = 2.0 * f.dot(d), c = f.squaredNorm() - B.radius * B.radius;
        if (a < 1e-24) return;
        double disc = b * b - 4.0 * a * c;
        if (disc < -1e-9 * a * B.radius * B.radius) return;
        disc = std::sqrt(std::max(0.0, disc));
        for (double t : { (-b - disc) / (2.0 * a), (-b + disc) / (2.0 * a) }) {
            if (t < -1e-9 || t > 1.0 + 1e-9) continue;
            const Vec2d p = A.p0 + t * d;
            if (angle_on_arc(B, std::atan2(p.y() - B.center.y(), p.x() - B.center.x()), 1e-9))
                out.push_back(p);
        }
        return;
    }
    if (A.type == T::Arc && B.type == T::Arc) {
        const Vec2d dc = B.center - A.center;
        const double dd = dc.norm();
        if (dd < 1e-12) {
            // Concentric: they overlap only on the same circle, and then everywhere they share.
            if (std::abs(A.radius - B.radius) > 1e-9) return;
            for (const Vec2d& p : { B.p0, B.p1 })
                if (angle_on_arc(A, std::atan2(p.y() - A.center.y(), p.x() - A.center.x()), 1e-9)) out.push_back(p);
            for (const Vec2d& p : { A.p0, A.p1 })
                if (angle_on_arc(B, std::atan2(p.y() - B.center.y(), p.x() - B.center.x()), 1e-9)) out.push_back(p);
            return;
        }
        if (dd > A.radius + B.radius + 1e-9 || dd < std::abs(A.radius - B.radius) - 1e-9) return;
        const double x = (dd * dd + A.radius * A.radius - B.radius * B.radius) / (2.0 * dd);
        const double h = std::sqrt(std::max(0.0, A.radius * A.radius - x * x));
        const Vec2d  u = dc / dd, m = A.center + x * u, n(-u.y(), u.x());
        for (const Vec2d& p : { Vec2d(m + h * n), Vec2d(m - h * n) }) {
            if (angle_on_arc(A, std::atan2(p.y() - A.center.y(), p.x() - A.center.x()), 1e-9) &&
                angle_on_arc(B, std::atan2(p.y() - B.center.y(), p.x() - B.center.x()), 1e-9))
                out.push_back(p);
            if (h < 1e-12) break;
        }
    }
}

} // namespace

bool sketch_loop_defect(const std::vector<SketchEntity>& ents, const std::vector<int>& order, Vec2d& at)
{
    using T = SketchEntity::Type;
    const size_t n = order.size();
    if (n < 2) return false;
    for (int ei : order)
        if (ei < 0 || ei >= int(ents.size()) || (ents[ei].type != T::Line && ents[ei].type != T::Arc))
            return false;
    const double tol = std::max(1e-6, sketch_join_tol());

    // Traversal direction of each entity: the end it shares with the NEXT one is where it
    // finishes. start[k]/end[k] are the traversal's ends.
    std::vector<Vec2d> start(n), end(n);
    std::vector<bool>  rev(n, false);
    for (size_t k = 0; k < n; ++k) {
        const SketchEntity& e = ents[order[k]];
        const SketchEntity& nx = ents[order[(k + 1) % n]];
        const double to_next_p1 = std::min((e.p1 - nx.p0).norm(), (e.p1 - nx.p1).norm());
        const double to_next_p0 = std::min((e.p0 - nx.p0).norm(), (e.p0 - nx.p1).norm());
        rev[k]   = to_next_p0 < to_next_p1;
        start[k] = rev[k] ? e.p1 : e.p0;
        end[k]   = rev[k] ? e.p0 : e.p1;
    }
    auto tangent = [&](size_t k, bool at_end) {
        const SketchEntity& e = ents[order[k]];
        Vec2d t;
        if (e.type == T::Line) {
            t = e.p1 - e.p0;
        } else {
            const double a = at_end ? (rev[k] ? e.start_angle : e.end_angle)
                                    : (rev[k] ? e.end_angle   : e.start_angle);
            const double s = (e.end_angle >= e.start_angle) ? 1.0 : -1.0;
            t = s * Vec2d(-std::sin(a), std::cos(a));
        }
        if (rev[k]) t = -t;
        const double l = t.norm();
        return l > 1e-15 ? Vec2d(t / l) : Vec2d(0, 0);
    };

    // Cusps: the curve arriving at a joint and the one leaving it point opposite ways.
    for (size_t k = 0; k < n; ++k) {
        const size_t j = (k + 1) % n;
        if (tangent(k, true).dot(tangent(j, false)) < -0.9999) { at = end[k]; return true; }
    }

    // Crossings: any contact between two entities away from the joints they share.
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j) {
            std::vector<Vec2d> hits;
            entity_intersections(ents[order[i]], ents[order[j]], hits);
            const bool next = (j == i + 1), prev = (i == 0 && j == n - 1);
            for (const Vec2d& p : hits) {
                bool joint = false;
                if (next && (p - end[i]).norm() < tol) joint = true;
                if (prev && (p - start[i]).norm() < tol) joint = true;
                if (!joint) { at = p; return true; }
            }
        }
    return false;
}

bool sketch_closest_ends(const SketchEntity& A, const SketchEntity& B,
                         SketchPointRole& ra, SketchPointRole& rb, Vec2d& pa, Vec2d& pb)
{
    std::pair<SketchPointRole, Vec2d> aps[2], bps[2];
    const int na = sketch_entity_ends(A, aps), nb = sketch_entity_ends(B, bps);
    if (na == 0 || nb == 0) return false;
    double best = 1e30;
    ra = aps[0].first; rb = bps[0].first; pa = aps[0].second; pb = bps[0].second;
    for (int i = 0; i < na; ++i)
        for (int j = 0; j < nb; ++j) {
            const double d = (aps[i].second - bps[j].second).squaredNorm();
            if (d < best) {
                best = d;
                ra = aps[i].first; rb = bps[j].first;
                pa = aps[i].second; pb = bps[j].second;
            }
        }
    return true;
}

ConstraintPlan plan_entity_constraint(const std::vector<SketchEntity>& ents,
                                      int e0, int e1, int e2, SketchConstraintType type)
{
    using R  = SketchPointRole;
    using T  = SketchConstraintType;
    const int n = int(ents.size());

    ConstraintPlan plan;

    auto is_round = [](const SketchEntity& e) {
        return e.type == SketchEntity::Type::Circle || e.type == SketchEntity::Type::Arc; };

    // One Equal button, two meanings: lines get equal length, curves equal radius.
    if (type == T::EqualLength && e0 >= 0 && e1 >= 0 && e0 < n && e1 < n &&
        is_round(ents[e0]) && is_round(ents[e1]))
        type = T::EqualRadius;

    const bool needs_two = (type == T::Parallel || type == T::Perpendicular ||
                            type == T::EqualLength || type == T::Coincident ||
                            type == T::Concentric || type == T::Tangent ||
                            type == T::Angle || type == T::Midpoint ||
                            type == T::Symmetric || type == T::EqualRadius ||
                            type == T::Collinear ||
                            type == T::SymmetricAboutY || type == T::SymmetricAboutX ||
                            type == T::DistanceX || type == T::DistanceY);
    if (e0 < 0 || e0 >= n || (needs_two && (e1 < 0 || e1 >= n))) {
        plan.kind   = ConstraintPlan::Kind::Reject;
        plan.reason = needs_two ? ConstraintReject::NeedTwoEntities : ConstraintReject::NeedOneEntity;
        return plan;
    }

    plan.kind = ConstraintPlan::Kind::Apply;
    SketchEntityConstraintDef def;
    def.type  = type;
    def.value = 0.0;
    switch (type) {
    case T::Horizontal:
    case T::Vertical:
        // One line: level/plumb its own two endpoints. Not pedantry -- with a Point or
        // Circle picked, P1 is a role the solver silently drops while STORING the
        // constraint, so the sketch claims to be constrained when it is not.
        if (ents[e0].type != SketchEntity::Type::Line) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedALine;
            return plan;
        }
        def.ea = e0; def.ra = R::P0;
        def.eb = e0; def.rb = R::P1;
        break;
    case T::Parallel:
    case T::Perpendicular:
    case T::EqualLength:
        // Two whole line segments (roles unused). Guard ADDED here (the GUI does not check
        // this yet): a non-line pick produced a def the solver drops, the same silent no-op
        // as Horizontal on a Point above.
        if (ents[e0].type != SketchEntity::Type::Line ||
            ents[e1].type != SketchEntity::Type::Line) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTwoLines;
            return plan;
        }
        def.ea = e0; def.eb = e1;
        break;
    case T::Coincident: {
        // Join the closest point pair, NOT {p0,p1} on both -- two Points would otherwise
        // resolve to their phantom (0,0) p1s and the constraint would do nothing at all.
        R ra, rb; Vec2d pa, pb;
        if (!sketch_closest_ends(ents[e0], ents[e1], ra, rb, pa, pb)) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedJoinablePoints;
            return plan;
        }
        def.ea = e0; def.ra = ra; def.eb = e1; def.rb = rb;
        break;
    }
    case T::DistanceX:
    case T::DistanceY: {
        R ra, rb; Vec2d pa, pb;
        if (!sketch_closest_ends(ents[e0], ents[e1], ra, rb, pa, pb)) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedMeasurablePoints;
            return plan;
        }
        // The constraint is SIGNED (fixes (pB - pA).dot(axis)). Order the refs so the shown
        // value is the positive one -- accepting a dimension must be a no-op, not a flip.
        int a = e0, b = e1;
        double delta = (type == T::DistanceX) ? (pb.x() - pa.x()) : (pb.y() - pa.y());
        if (delta < 0.0) { std::swap(a, b); std::swap(ra, rb); delta = -delta; }
        plan.kind    = ConstraintPlan::Kind::AskValue;
        def.ea  = a; def.ra = ra;
        def.eb  = b; def.rb = rb;
        plan.prefill = delta;
        break;
    }
    case T::Concentric:
        if (!is_round(ents[e0]) || !is_round(ents[e1])) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTwoRounds;
            return plan;
        }
        def.ea = e0; def.ra = R::Center; def.eb = e1; def.rb = R::Center;
        break;
    case T::Tangent: {
        // line+round or round+round; the kernel detects the entity types.
        const bool ok = (is_round(ents[e0]) && ents[e1].type == SketchEntity::Type::Line) ||
                        (is_round(ents[e1]) && ents[e0].type == SketchEntity::Type::Line) ||
                        (is_round(ents[e0]) && is_round(ents[e1]));
        if (!ok) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTangentPair;
            return plan;
        }
        def.ea = e0; def.eb = e1;
        break;
    }
    case T::Angle: {
        // Angle between two line segments. "Line segments" is a check, not an assumption:
        // p1-p0 on a Circle is (0,0)-centre, so without it two circles would pre-fill with the
        // angle between their centre POSITION vectors.
        if (ents[e0].type != SketchEntity::Type::Line ||
            ents[e1].type != SketchEntity::Type::Line) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTwoLines;
            return plan;
        }
        const int a = e0, b = e1;
        const Vec2d da = ents[a].p1 - ents[a].p0;
        const Vec2d db = ents[b].p1 - ents[b].p0;
        double cur = 90.0;
        const double na = da.norm(), nb = db.norm();
        if (na > 1e-9 && nb > 1e-9) {
            const double c = std::max(-1.0, std::min(1.0, da.dot(db) / (na * nb)));
            cur = std::acos(c) * 180.0 / M_PI;
        }
        plan.kind    = ConstraintPlan::Kind::AskValue;
        def.ea  = a; def.eb = b;
        plan.prefill = cur;   // degrees; the caller converts to radians on commit
        break;
    }
    case T::Midpoint: {
        // One pick is a Point, the other a Line: the point is the line's midpoint.
        const SketchEntity& A = ents[e0];
        const SketchEntity& B = ents[e1];
        int pt = -1, ln = -1;
        if (A.type == SketchEntity::Type::Point && B.type == SketchEntity::Type::Line) { pt = e0; ln = e1; }
        else if (B.type == SketchEntity::Type::Point && A.type == SketchEntity::Type::Line) { pt = e1; ln = e0; }
        else {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedPointAndLine;
            return plan;
        }
        def.ea = pt; def.ra = R::P0; def.eb = ln;
        break;
    }
    case T::Symmetric: {
        // Two entities made symmetric about a third (axis) line: slot0=A, slot1=B, e2=axis.
        // Two Points -> one pair; two Lines -> two endpoint pairs (P0/P0 and P1/P1), exactly
        // the defs DesignPanel builds today.
        const int axis = e2;
        if (axis < 0 || axis >= n || ents[axis].type != SketchEntity::Type::Line) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedAxisLine;
            return plan;
        }
        using ET = SketchEntity::Type;
        const ET ta = ents[e0].type, tb = ents[e1].type;
        if (!((ta == ET::Point && tb == ET::Point) || (ta == ET::Line && tb == ET::Line))) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTwoPointsOrLines;
            return plan;
        }
        auto mk = [&](R ra, R rb) {
            SketchEntityConstraintDef d;
            d.type = T::Symmetric;
            d.ea = e0; d.ra = ra; d.eb = e1; d.rb = rb; d.ec = axis;
            plan.defs.push_back(d);
        };
        if (ta == ET::Point) { mk(R::P0, R::P0); }
        else                 { mk(R::P0, R::P0); mk(R::P1, R::P1); }
        return plan;
    }
    case T::SymmetricAboutY:
    case T::SymmetricAboutX: {
        // Two entities made symmetric about the sketch's vertical/horizontal axis, which is
        // implicit (no picked axis line): e2 is ignored and the axis is a negative sentinel
        // in ec.
        using ET = SketchEntity::Type;
        const ET ta = ents[e0].type, tb = ents[e1].type;
        if (!((ta == ET::Point && tb == ET::Point) || (ta == ET::Line && tb == ET::Line))) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTwoPointsOrLines;
            return plan;
        }
        const int axis = (type == T::SymmetricAboutY) ? kSketchRefAxisY : kSketchRefAxisX;
        auto mk = [&](R ra, R rb) {
            SketchEntityConstraintDef d;
            d.type = type;
            d.ea = e0; d.ra = ra; d.eb = e1; d.rb = rb; d.ec = axis;
            plan.defs.push_back(d);
        };
        if (ta == ET::Point) { mk(R::P0, R::P0); }
        else                 { mk(R::P0, R::P0); mk(R::P1, R::P1); }
        return plan;
    }
    case T::EqualRadius:
        if (!is_round(ents[e0]) || !is_round(ents[e1])) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTwoRounds;
            return plan;
        }
        def.ea = e0; def.eb = e1;
        break;
    case T::Collinear:
        if (ents[e0].type != SketchEntity::Type::Line || ents[e1].type != SketchEntity::Type::Line) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedTwoLines;
            return plan;
        }
        def.ea = e0; def.eb = e1;
        break;
    case T::Fix: {
        // Anchor the picked entity's reference point to its current coordinate. A single
        // point -- not both endpoints -- so it composes with an existing H/V/length
        // constraint instead of duplicating it.
        using ET = SketchEntity::Type;
        const ET et = ents[e0].type;
        def.ea = e0;
        def.ra = (et == ET::Circle || et == ET::Ellipse ||
                  et == ET::Arc    || et == ET::EllipseArc) ? R::Center : R::P0;
        break;
    }
    case T::Radius:
    case T::Diameter: {
        if (!is_round(ents[e0])) {
            plan.kind = ConstraintPlan::Kind::Reject;
            plan.reason = ConstraintReject::NeedRound;
            return plan;
        }
        plan.kind    = ConstraintPlan::Kind::AskValue;
        def.ea  = e0; def.ra = R::Center;
        plan.prefill = (type == T::Diameter) ? 2.0 * ents[e0].radius : ents[e0].radius;
        break;
    }
    default:
        // Distance / LockX / LockY / PointOnLine / PointOnObject (and any future type) have
        // no entity-constraint binding; the GUI's own switch falls to "Unsupported".
        plan.kind   = ConstraintPlan::Kind::Reject;
        plan.reason = ConstraintReject::Unsupported;
        return plan;
    }
    plan.defs.push_back(def);
    return plan;
}

void write_plan_value(std::vector<SketchEntityConstraintDef>& defs, double v)
{
    for (auto& d : defs)
        d.value = (d.type == SketchConstraintType::Angle) ? v * M_PI / 180.0 : v;
}

} // namespace Slic3r
