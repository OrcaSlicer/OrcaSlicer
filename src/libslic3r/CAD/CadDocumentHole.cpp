#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include <Standard_Handle.hxx>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <Eigen/Core>
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include "libslic3r/CAD/SketchImport.hpp"
#include <Standard_Failure.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <exception>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepLib.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <GC_MakeSegment2d.hxx>
#include <TopoDS_Edge.hxx>
#include <gp_Circ.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Vec.hxx>
#include <cmath>
#include <math.h>
#include <algorithm>

namespace Slic3r {

int CadDocument::add_hole(double diameter, double depth, bool through,
                          double x, double y, const SketchPlane& plane,
                          const std::string& name)
{
    CadFeature f;
    f.type          = CadFeatureType::Hole;
    f.name          = name;
    f.plane         = plane;
    f.hole_diameter = diameter;
    f.hole_depth    = depth;
    f.hole_through  = through;
    f.hole_x        = x;
    f.hole_y        = y;
    return append_feature(f);
}

// Hole standards: clearance hole, counterbore for a socket head cap screw, countersink for a
// flat head screw. Metric: ISO 273 medium clearance, DIN 974-1 counterbores for ISO 4762 (depth
// = head height + ~0.4 mm), 90° countersinks sized to the ISO 10642 head. Inch: ASME B18.3 /
// B18.6.3 — the counterbore is the head plus 1/32", the countersink is 82°, the angle an inch
// flat head is made with (a 90° seat under an 82° head bears only on its rim).
// Designations are the ones ThreadStandards uses ("1/4-20 UNC"); the bare form without the
// series ("1/4-20") is still accepted, since recipes and scripts were written with it.
struct HoleStdEntry { const char* desig; double clearance; double cbore_d; double cbore_depth;
                      double csink_d; double csink_angle; };
static const HoleStdEntry kHoleStdTable[] = {
    {"M3",           3.4,  6.5,  3.4,  6.7, 90},
    {"M4",           4.5,  8.0,  4.4,  9.0, 90},
    {"M5",           5.5, 10.0,  5.4, 11.3, 90},
    {"M6",           6.6, 11.0,  6.4, 13.4, 90},
    {"M8",           9.0, 15.0,  8.6, 17.9, 90},
    {"M10",         11.0, 18.0, 10.6, 22.4, 90},
    {"#6-32 UNC",    3.7,  6.4,  3.8,  7.1, 82},
    {"#8-32 UNC",    4.5,  7.9,  4.6,  8.4, 82},
    {"#10-24 UNC",   5.1,  9.5,  5.3,  9.8, 82},
    {"1/4-20 UNC",   6.8, 11.1,  6.9, 12.9, 82},
    {"5/16-18 UNC",  8.4, 13.5,  8.6, 16.1, 82},
    {"3/8-16 UNC",  10.1, 15.9, 10.2, 19.4, 82},
};
static const HoleStdEntry* hole_std_lookup(const std::string& desig)
{
    for (const auto& e : kHoleStdTable) {
        const std::string d(e.desig);
        if (d == desig) return &e;
        const size_t sp = d.find(' ');
        if (sp != std::string::npos && d.compare(0, sp, desig) == 0 && desig.size() == sp) return &e;
    }
    return nullptr;
}

int CadDocument::add_hole_styled(double diameter, double depth, bool through,
                                 double x, double y, const SketchPlane& plane, int style,
                                 double cbore_diameter, double cbore_depth,
                                 double csink_diameter, double csink_angle,
                                 const std::string& standard, const std::string& name)
{
    CadFeature f;
    f.type                = CadFeatureType::Hole;
    f.name                = name;
    f.plane               = plane;
    f.hole_diameter       = diameter;
    f.hole_depth          = depth;
    f.hole_through        = through;
    f.hole_x              = x;
    f.hole_y              = y;
    f.hole_style          = style;
    f.hole_cbore_diameter = cbore_diameter;
    f.hole_cbore_depth    = cbore_depth;
    f.hole_csink_diameter = csink_diameter;
    f.hole_csink_angle    = csink_angle;
    f.hole_standard       = standard;
    return append_feature(f);
}

int CadDocument::add_hole_standard(const std::string& designation, int style, bool through,
                                   double depth, double x, double y,
                                   const SketchPlane& plane, const std::string& name)
{
    const HoleStdEntry* e = hole_std_lookup(designation);
    if (e == nullptr)
        throw std::runtime_error(format(_u8L("unknown hole standard \"%1%\""), designation));
    return add_hole_styled(e->clearance, depth, through, x, y, plane, style,
                           e->cbore_d, e->cbore_depth, e->csink_d, e->csink_angle, e->desig, name);
}

int CadDocument::add_thread(double radius, double pitch, double height, double depth,
                            bool internal, double x, double y, const SketchPlane& plane,
                            const std::string& name)
{
    CadFeature f;
    f.type            = CadFeatureType::Thread;
    f.name            = name;
    f.plane           = plane;
    f.thread_radius   = radius;
    f.thread_pitch    = pitch;
    f.thread_height   = height;
    f.thread_depth    = depth;
    f.thread_internal = internal;
    f.thread_x        = x;
    f.thread_y        = y;
    f.thread_major_nominal = true;   // `radius` is the major (nominal) radius
    return append_feature(f);
}

// ---- helical-thread construction helpers (file-local) ----------------------

// Helix spine on a cylinder (radius/pitch/height) about `axis`, as a wire of edges of at most one
// turn each, all the same length. A thread swept along it has a face per edge, and a face that
// winds round several turns is what OCCT's face/face intersection cannot be trusted with: cutting a
// thread swept along a single many-turn edge from a bore intermittently loses a piece of the
// helical curve where the groove meets the wall, and the cut then reports success having removed
// nothing. Which placements fail depends only on round-off, so a bore that threads at one spot on
// the bed would fail a few millimetres away. Faces of under one turn intersect reliably.
static TopoDS_Wire make_helix_wire(const gp_Ax3& axis, double radius,
                                   double pitch, double height)
{
    Handle(Geom_CylindricalSurface) cyl = new Geom_CylindricalSurface(axis, radius);
    double turns = (pitch > 1e-6) ? (height / pitch) : 1.0;
    // In the surface (u,v) parametrization u is the angle, v the axial height.
    const int n = std::max(1, int(std::ceil(turns - 1e-9)));
    BRepBuilderAPI_MakeWire wire;
    for (int i = 0; i < n; ++i) {
        const double t0 = double(i) / n, t1 = double(i + 1) / n;
        Handle(Geom2d_TrimmedCurve) seg = GC_MakeSegment2d(gp_Pnt2d(2.0 * M_PI * turns * t0, height * t0),
                                                           gp_Pnt2d(2.0 * M_PI * turns * t1, height * t1));
        TopoDS_Edge e = BRepBuilderAPI_MakeEdge(seg, cyl).Edge();
        BRepLib::BuildCurves3d(e);
        wire.Add(e);   // joins it to the previous edge's end, the same point on the cylinder
    }
    return wire.Wire();
}

// Triangular axial thread profile (a planar face) placed at the helix start
// (origin + radius*xdir). Spans +-pitch/2 axially; apex offset radially by depth.
// Both thread kinds sweep the SAME outward-biting V (base on the cylinder wall,
// apex `depth` into the surrounding material). Only the boolean differs:
//  - external: the V is FUSED to the rod  -> a raised helical ridge.
//  - internal: the V is CUT from the wall -> a sunken helical groove. The cut MUST
//    go outward into the wall to be visible; an inward V (the old behaviour) only
//    sweeps already-empty bore space and removes nothing.
// The V between two radii: its base (the axial edge) at `base_r`, its apex at `apex_r`. The
// base is meant to sit INSIDE the material it is fused to or cut from, the apex out in the space
// the thread reaches into. make_thread_profile below is the legacy layout.
static TopoDS_Wire make_thread_v(const gp_Pnt& origin, const gp_Dir& xdir, const gp_Dir& zdir,
                                 double base_r, double apex_r, double pitch)
{
    gp_Vec vx(xdir), vz(zdir);
    const double half = 0.42 * pitch;   // < pitch/2: adjacent turns must not touch (see below)
    gp_Pnt top (origin.XYZ() + (vx * base_r).XYZ() + (vz * ( half)).XYZ());
    gp_Pnt bot (origin.XYZ() + (vx * base_r).XYZ() + (vz * (-half)).XYZ());
    gp_Pnt apex(origin.XYZ() + (vx * apex_r).XYZ());
    BRepBuilderAPI_MakePolygon poly(top, bot, apex, true);
    return poly.Wire();
}

static TopoDS_Wire make_thread_profile(const gp_Pnt& origin, const gp_Dir& xdir,
                                       const gp_Dir& zdir, double radius,
                                       double pitch, double depth, bool internal)
{
    // `internal` is intentionally unused: the V is the same shape either way, always pointing
    // radially outward from `radius`. What differs is what the caller DOES with the swept solid
    // — an external thread fuses it onto the shaft, an internal one cuts it out of the wall after
    // boring at the minor diameter. Keeping the parameter documents that the caller decided, and
    // stops someone "fixing" the profile to point inward for the internal case, which would make
    // the groove sweep already-empty bore space and cut nothing.
    (void)internal;
    gp_Vec vx(xdir), vz(zdir);
    // Root the V CLEARLY inside the wall (a real overlap, not a 0.05 mm tangency) so the boolean
    // has clean intersections — near-coincident faces are what make OCCT's fuse/cut unstable.
    const double over = std::min(std::max(depth, 0.25), radius * 0.4);
    double inner = radius - over;   // base, well inside the wall (solid overlap)
    double crest = radius + depth;  // apex, `depth` into the surrounding material
    // Axial half-height must be < pitch/2 so ADJACENT helix turns don't collide — a full-pitch
    // profile makes the swept solid self-intersect (invalid -> never renders, or crashes the
    // boolean). 0.42*pitch leaves a clean gap between turns; the V still reads as a thread.
    const double half = 0.42 * pitch;
    gp_Pnt top (origin.XYZ() + (vx * inner).XYZ() + (vz * ( half)).XYZ());
    gp_Pnt bot (origin.XYZ() + (vx * inner).XYZ() + (vz * (-half)).XYZ());
    gp_Pnt apex(origin.XYZ() + (vx * crest).XYZ());
    BRepBuilderAPI_MakePolygon poly(top, bot, apex, true);
    return poly.Wire();   // closed triangle, swept by MakePipeShell with a fixed binormal
}

void CadDocument::apply_hole(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
    if (!have_body) throw std::runtime_error(_u8L("hole needs a body"));
    // Circle wire centered at the positioned point on the plane
    Vec3d c = f.plane.to_world(Vec2d(f.hole_x, f.hole_y));
    gp_Pnt o(c.x(), c.y(), c.z());
    gp_Dir n(f.plane.normal.x(), f.plane.normal.y(), f.plane.normal.z());
    gp_Circ circ(gp_Ax2(o, n), f.hole_diameter * 0.5);
    TopoDS_Edge e = BRepBuilderAPI_MakeEdge(circ).Edge();
    BRepBuilderAPI_MakeWire wm(e);
    if (!wm.IsDone()) throw std::runtime_error(_u8L("hole wire failed"));
    // Through = symmetric huge cut (passes fully through any body);
    // Blind = +normal extrude of hole_depth into the body.
    TopoDS_Shape tool = f.hole_through
        ? SketchEngine::make_extrude(wm.Wire(), f.plane, 1.0e5, true, 0.0)
        : SketchEngine::make_extrude(wm.Wire(), f.plane, f.hole_depth, false, 0.0);
    BRepAlgoAPI_Cut cut(result, tool);
    if (!cut.IsDone()) throw std::runtime_error(_u8L("hole cut failed"));
    result = cut.Shape();

    // Drill point: a cone continuing the blind bore past its shoulder (apex h = r / tan(tip / 2) further in)
    if (!f.hole_through && f.hole_tip_angle > 1.0 && f.hole_tip_angle < 179.0) {
        const double r = f.hole_diameter * 0.5;
        const double h = r / std::tan(f.hole_tip_angle * 0.5 * M_PI / 180.0);
        const gp_Pnt base(o.X() + n.X() * f.hole_depth, o.Y() + n.Y() * f.hole_depth, o.Z() + n.Z() * f.hole_depth);
        TopoDS_Shape tip = BRepPrimAPI_MakeCone(gp_Ax2(base, n), r, 0.0, h).Shape();
        BRepAlgoAPI_Cut tc(result, tip);
        if (tc.IsDone() && !tc.Shape().IsNull()) result = tc.Shape();
    }

    // Enlarge the entry for a screw head (style 1 = counterbore, 2 = countersink).
    if (f.hole_style == 1 && f.hole_cbore_diameter > f.hole_diameter
                          && f.hole_cbore_depth > 1e-6) {
        gp_Ax2 cbax(o, n);
        TopoDS_Shape cb = BRepPrimAPI_MakeCylinder(cbax, f.hole_cbore_diameter * 0.5,
                                                   f.hole_cbore_depth).Shape();
        BRepAlgoAPI_Cut cbc(result, cb);
        if (cbc.IsDone() && !cbc.Shape().IsNull()) result = cbc.Shape();
    } else if (f.hole_style == 2 && f.hole_csink_diameter > f.hole_diameter) {
        const double Rmaj = f.hole_csink_diameter * 0.5;
        const double Rmin = f.hole_diameter * 0.5;
        const double half = f.hole_csink_angle * 0.5 * M_PI / 180.0;
        const double h = (Rmaj - Rmin) / std::tan(half);
        if (h > 1e-6) {
            gp_Ax2 csax(o, n);
            TopoDS_Shape cs = BRepPrimAPI_MakeCone(csax, Rmaj, Rmin, h).Shape();
            BRepAlgoAPI_Cut csc(result, cs);
            if (csc.IsDone() && !csc.Shape().IsNull()) result = csc.Shape();
        }
    }
}

void CadDocument::apply_thread(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
    // Reject degenerate parameters that make OCCT's helical sweep / boolean unstable (a tiny
    // pitch, depth >= half-pitch, an enormous turn count, depth eating the whole wall), and
    // SAY which: a thread that quietly did nothing read, for an internal one, as "the tool
    // does not intersect the body", and for an external one as nothing at all.
    {
        const double R = f.thread_radius, P = f.thread_pitch, H = f.thread_height, D = f.thread_depth;
        // ISO external thread depth is ~0.61*P, so allow up to 0.7*P (0.49 wrongly rejected
        // every real thread -> nothing rendered). Still bound it well under a full pitch.
        // R >= 0.5 (not >): M1, the smallest size in the standards table, is exactly 0.5.
        const char* why = R < 0.5                   ? L("thread: the diameter must be at least 1 mm")
                        : P <= 0.1                  ? L("thread: the pitch must be more than 0.1 mm")
                        : (D <= 1e-3 || D >= 0.7 * P) ? L("thread: the depth must be between 0 and 0.7 x the pitch")
                        : D >= 0.45 * R             ? L("thread: the depth is too large for this diameter")
                        : H <= 0.5 * P              ? L("thread: the length must be more than half a pitch")
                        : H / P >= 400.0            ? L("thread: too many turns (length / pitch must stay under 400)")
                                                    : nullptr;
        // Legacy recipes keep their old outcome (the body left as it was) so a project that
        // opened before still opens; every thread made now reports the reason instead.
        if (why != nullptr) {
            if (f.thread_major_nominal) throw std::runtime_error(Slic3r::I18N::translate(why));
            return;
        }
    }
    // Axis at the positioned point on the plane; +normal = thread rise.
    Vec3d c3 = f.plane.to_world(Vec2d(f.thread_x, f.thread_y));
    gp_Pnt  c(c3.x(), c3.y(), c3.z());
    gp_Dir  zdir(f.plane.normal.x(), f.plane.normal.y(), f.plane.normal.z());
    gp_Dir  xdir(f.plane.x_axis.x(), f.plane.x_axis.y(), f.plane.x_axis.z());
    gp_Ax3  ax3(c, zdir, xdir);
    gp_Ax2  ax2(c, zdir, xdir);
    const double R = f.thread_radius, D = f.thread_depth;
    // Root the V CLEARLY inside the material (a real overlap, not a tangency) so the boolean
    // has clean intersections — near-coincident faces are what make OCCT's fuse/cut unstable.
    const double over = std::min(std::max(D, 0.25), R * 0.4);

    // Sweep a V profile along the helix (guarded — never fatal). `helix_r` is the radius the
    // helix runs at: the profile is placed relative to it.
    auto sweep = [&](double helix_r, const TopoDS_Wire& prof, TopoDS_Shape& out) {
        try {
            TopoDS_Wire spine = make_helix_wire(ax3, helix_r, f.thread_pitch, f.thread_height);
            // MakePipeShell with a FIXED BINORMAL = cylinder axis keeps the V-profile's
            // orientation constant along the helix (axial edge always parallel to the axis).
            // The plain MakePipe used a Frenet frame that TWISTED the profile around the helix.
            BRepOffsetAPI_MakePipeShell pipe(spine);
            pipe.SetMode(zdir);
            pipe.Add(prof);
            pipe.Build();
            if (pipe.IsDone() && pipe.MakeSolid()) out = pipe.Shape();
        } catch (const Standard_Failure&) {   // on OCCT >= 8 it derives from std::exception: first
        } catch (const std::exception&) {
        }
        return !out.IsNull();
    };
    auto cut_from = [](TopoDS_Shape& target, const TopoDS_Shape& tool) {
        BRepAlgoAPI_Cut cut(target, tool);
        if (cut.IsDone() && !cut.Shape().IsNull()) target = cut.Shape();
    };

    if (f.thread_major_nominal) {
        if (f.thread_internal) {
            // Tapped hole: bore to the minor radius R - D, then cut the groove out to the
            // major radius R. The bore sits 10 um inside the minor radius so that, threading
            // an existing tap-drill hole, it does not coincide with that hole's wall.
            if (!have_body) throw std::runtime_error(_u8L("internal thread needs a body"));
            const double bore_r = R - D - 0.01;
            cut_from(result, BRepPrimAPI_MakeCylinder(ax2, bore_r, f.thread_height).Shape());
            TopoDS_Shape groove;
            if (sweep(R, make_thread_v(c, xdir, zdir, R - D - over, R, f.thread_pitch), groove))
                cut_from(result, groove);
        } else {
            // External thread: the crests are at R. A groove is cut INTO the rod down to
            // R - D; with no body yet, the rod is made first.
            if (!have_body || result.IsNull()) {
                result    = BRepPrimAPI_MakeCylinder(ax2, R, f.thread_height).Shape();
                have_body = true;
            }
            TopoDS_Shape groove;
            if (sweep(R, make_thread_v(c, xdir, zdir, R + over, R - D, f.thread_pitch), groove))
                cut_from(result, groove);
        }
        return;
    }

    // ---- legacy recipes (thread_major_nominal == false): built exactly as they always were.
    TopoDS_Shape ridge;
    const bool have_ridge = sweep(R, make_thread_profile(c, xdir, zdir, f.thread_radius,
                                                         f.thread_pitch, f.thread_depth,
                                                         f.thread_internal), ridge);
    if (f.thread_internal) {
        if (!have_body) throw std::runtime_error(_u8L("internal thread needs a body"));
        // Tapped bore: cut a clean pocket at radius - depth, then carve the helical groove
        // outward into its wall.
        const double bore_r = std::max(0.5, f.thread_radius - f.thread_depth);
        TopoDS_Shape bore = BRepPrimAPI_MakeCylinder(ax2, bore_r, f.thread_height).Shape();
        try {
            BRepAlgoAPI_Cut cut_bore(result, bore);
            if (cut_bore.IsDone() && !cut_bore.Shape().IsNull())
                result = cut_bore.Shape();
        } catch (const std::exception&) { /* keep existing bore */ }
        if (have_ridge) cut_from(result, ridge);
    } else {
        // External thread: FUSE the helical ridge onto the existing body, or onto a
        // standalone rod when there is none.
        if (have_body && !result.IsNull()) {
            if (have_ridge) {
                BRepAlgoAPI_Fuse fuse(result, ridge);
                if (fuse.IsDone() && !fuse.Shape().IsNull()) result = fuse.Shape();
            }
        } else {
            TopoDS_Shape rod = BRepPrimAPI_MakeCylinder(ax2, f.thread_radius,
                                                        f.thread_height).Shape();
            if (have_ridge) {
                BRepAlgoAPI_Fuse fuse(rod, ridge);
                if (fuse.IsDone()) rod = fuse.Shape();
            }
            result = rod;
            have_body = true;
        }
    }
}


// A hole repeats an earlier one at the same place: the same plane and centre (0.01 mm) on the same body, whatever its size.
bool repeats_hole(const CadFeature& a, const CadFeature& b)
{
    return same_sketch_plane(a.plane, b.plane) && std::abs(a.hole_x - b.hole_x) < 0.01 && std::abs(a.hole_y - b.hole_y) < 0.01 &&
           a.target_body == b.target_body;
}

} // namespace Slic3r
