#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SketchConstraints.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <Standard_Failure.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <GeomAPI_Interpolate.hxx>
#include <Standard_Handle.hxx>
#include <Standard_TypeDef.hxx>
#include <TColgp_HArray1OfPnt.hxx>
#include <exception>
#include <BRepLib.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_ConicalSurface.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <GC_MakeSegment2d.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Circ.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt2d.hxx>
#include <cmath>
#include <initializer_list>
#include <math.h>
#include <stdexcept>
#include <algorithm>
#include <BRepTools.hxx>
#include <string>
#include <vector>
#include <cstdlib>
#include <cstddef>
#include <utility>

namespace Slic3r {

// Helix spine from a CadFeature's helix params. Supports cylindrical (taper==0)
// and conical (taper!=0) surfaces; left_handed flips the winding direction.
// Returns null wire if validation fails (error is written to err).
TopoDS_Wire make_helix_spine(const CadFeature& f, std::string& err)
{
    err.clear();
    const double R = f.helix_radius, P = f.helix_pitch, H = f.helix_height;
    const double taper = f.helix_taper_deg * M_PI / 180.0;

    if (R <= 0)   { err = _u8L("helix radius must be > 0"); return TopoDS_Wire(); }
    if (P <= 0)   { err = _u8L("helix pitch must be > 0");  return TopoDS_Wire(); }
    if (H < 0)    { err = _u8L("helix height must be >= 0"); return TopoDS_Wire(); }
    if (H == 0)   { err = _u8L("helix height of 0 (flat spiral) is not supported"); return TopoDS_Wire(); }
    const double turns = H / P;
    if (turns > 10000) { err = _u8L("helix turn count exceeds limit (10000)"); return TopoDS_Wire(); }
    if (std::abs(taper) > 1e-12) {
        const double R_top = R + H * std::tan(taper);
        if (R_top <= 0) {
            err = _u8L("helix taper drives radius negative before reaching height");
            return TopoDS_Wire();
        }
    }

    gp_Dir zdir(f.plane.normal.x(), f.plane.normal.y(), f.plane.normal.z());
    gp_Dir xdir(f.plane.x_axis.x(), f.plane.x_axis.y(), f.plane.x_axis.z());
    Vec3d ori = f.plane.origin;
    gp_Pnt o(ori.x(), ori.y(), ori.z());
    gp_Ax2 ax2(o, zdir, xdir);
    gp_Ax3 ax3(o, zdir, xdir);

    TopoDS_Edge e;
    if (std::abs(taper) > 1e-12) {
        Handle(Geom_ConicalSurface) cone = new Geom_ConicalSurface(ax3, taper, R);
        double u1 = f.helix_left_handed ? -2.0 * M_PI * turns : 2.0 * M_PI * turns;
        gp_Pnt2d p0(0.0, 0.0);
        gp_Pnt2d p1(u1, H);
        Handle(Geom2d_TrimmedCurve) seg = GC_MakeSegment2d(p0, p1);
        e = BRepBuilderAPI_MakeEdge(seg, cone).Edge();
    } else {
        Handle(Geom_CylindricalSurface) cyl = new Geom_CylindricalSurface(ax3, R);
        double u1 = f.helix_left_handed ? -2.0 * M_PI * turns : 2.0 * M_PI * turns;
        gp_Pnt2d p0(0.0, 0.0);
        gp_Pnt2d p1(u1, H);
        Handle(Geom2d_TrimmedCurve) seg = GC_MakeSegment2d(p0, p1);
        e = BRepBuilderAPI_MakeEdge(seg, cyl).Edge();
    }
    BRepLib::BuildCurves3d(e);
    return BRepBuilderAPI_MakeWire(e).Wire();
}

int CadDocument::add_sketch(SketchShape shape, const SketchPlane& plane,
                            double width, double height, double radius,
                            const std::string& name)
{
    CadFeature f;
    f.type   = CadFeatureType::Sketch;
    f.name   = name;
    f.shape  = shape;
    f.plane  = plane;
    f.width  = width;
    f.height = height;
    f.radius = radius;
    return append_feature(f);
}

int CadDocument::add_sketch_profile(const SketchProfile& profile, const SketchPlane& plane,
                                    const std::string& name)
{
    CadFeature f;
    f.type    = CadFeatureType::Sketch;
    f.name    = name;
    f.plane   = plane;
    f.profile = profile;
    return append_feature(f);
}

int CadDocument::add_sketch_entities(const std::vector<SketchEntity>& entities,
                                     const SketchPlane& plane, const std::string& name,
                                     const std::vector<SketchEntityConstraintDef>& constraints)
{
    CadFeature f;
    f.type               = CadFeatureType::Sketch;
    f.name               = name;
    f.plane              = plane;
    f.entities           = entities;
    f.entity_constraints = constraints;   // driving dimensions, solved by solve_sketch_feature
    return append_feature(f);
}

// Solve Onshape-style constraints on a SketchEntity list (Fase 4.3). All entity
// types participate: Line (P0,P1), Arc (P0,P1,Center), Circle (Center), Point (P0).
// Solved coordinates are written back, with arc angles reflowed from the solved
// center+endpoints. Free function (declared in SketchEngine.hpp) so the in-session
// GUI sketch tool can live-solve the same way committed features do.
bool solve_sketch_entities(std::vector<SketchEntity>& entities,
                           const std::vector<SketchEntityConstraintDef>& constraints)
{
    // Delegated to the vendored SolveSpace solver (SketchSolver / libslvs): full
    // constraint set, real DoF + over-constrained detection.
    SketchSolveNoBad no_bad;   // a yes/no answer: do not search for the conflicting constraints
    return sketch_solve(entities, constraints).ok;
}

#if 0  // legacy hand-rolled Gauss-Newton solver — superseded by libslvs, kept for reference
static bool legacy_solve_sketch_entities(std::vector<SketchEntity>& entities,
                           const std::vector<SketchEntityConstraintDef>& constraints)
{
    if (constraints.empty()) return true;

    SketchConstraints sc;
    // table[entity][role] -> solver point id, or -1 if that role is unregistered.
    std::vector<std::array<int, 3>> table(entities.size(), {-1, -1, -1});
    auto reg = [&](int ei, SketchPointRole role, const Vec2d& p) {
        table[ei][int(role)] = sc.add_point(p.x(), p.y());
    };
    for (size_t i = 0; i < entities.size(); ++i) {
        const SketchEntity& e = entities[i];
        switch (e.type) {
        case SketchEntity::Type::Line:
            reg(int(i), SketchPointRole::P0, e.p0);
            reg(int(i), SketchPointRole::P1, e.p1);
            break;
        case SketchEntity::Type::Arc:
            reg(int(i), SketchPointRole::P0, e.p0);
            reg(int(i), SketchPointRole::P1, e.p1);
            reg(int(i), SketchPointRole::Center, e.center);
            break;
        case SketchEntity::Type::Circle:
            reg(int(i), SketchPointRole::Center, e.center);
            break;
        case SketchEntity::Type::Point:
            reg(int(i), SketchPointRole::P0, e.p0);
            break;
        }
    }

    auto pid = [&](int ei, SketchPointRole role) -> int {
        if (ei < 0 || ei >= int(table.size())) return -1;
        return table[ei][int(role)];
    };

    for (const SketchEntityConstraintDef& c : constraints) {
        switch (c.type) {
        // Point-form: refs A and B name individual entity points.
        case SketchConstraintType::Fix: {
            int a = pid(c.ea, c.ra);
            if (a >= 0) sc.fix_point(a);
            break;
        }
        case SketchConstraintType::Coincident: {
            int a = pid(c.ea, c.ra), b = pid(c.eb, c.rb);
            if (a >= 0 && b >= 0) sc.coincident(a, b);
            break;
        }
        case SketchConstraintType::Horizontal: {
            int a = pid(c.ea, c.ra), b = pid(c.eb, c.rb);
            if (a >= 0 && b >= 0) sc.horizontal(a, b);
            break;
        }
        case SketchConstraintType::Vertical: {
            int a = pid(c.ea, c.ra), b = pid(c.eb, c.rb);
            if (a >= 0 && b >= 0) sc.vertical(a, b);
            break;
        }
        case SketchConstraintType::Distance: {
            int a = pid(c.ea, c.ra), b = pid(c.eb, c.rb);
            if (a >= 0 && b >= 0) sc.distance(a, b, c.value);
            break;
        }
        case SketchConstraintType::LockX: {
            int a = pid(c.ea, c.ra);
            if (a >= 0) sc.lock_x(a, c.value);
            break;
        }
        case SketchConstraintType::LockY: {
            int a = pid(c.ea, c.ra);
            if (a >= 0) sc.lock_y(a, c.value);
            break;
        }
        // Segment-form: ea and eb name whole line segments (their P0->P1).
        case SketchConstraintType::Parallel:
        case SketchConstraintType::Perpendicular:
        case SketchConstraintType::EqualLength: {
            int a0 = pid(c.ea, SketchPointRole::P0), a1 = pid(c.ea, SketchPointRole::P1);
            int b0 = pid(c.eb, SketchPointRole::P0), b1 = pid(c.eb, SketchPointRole::P1);
            if (a0 < 0 || a1 < 0 || b0 < 0 || b1 < 0) break;
            if (c.type == SketchConstraintType::Parallel)      sc.parallel(a0, a1, b0, b1);
            else if (c.type == SketchConstraintType::Perpendicular) sc.perpendicular(a0, a1, b0, b1);
            else                                               sc.equal_length(a0, a1, b0, b1);
            break;
        }
        case SketchConstraintType::Concentric: {
            int a = pid(c.ea, SketchPointRole::Center);
            int b = pid(c.eb, SketchPointRole::Center);
            if (a >= 0 && b >= 0) sc.coincident(a, b);
            break;
        }
        case SketchConstraintType::Midpoint: {
            int m = pid(c.ea, c.ra);
            int a = pid(c.eb, SketchPointRole::P0);
            int b = pid(c.eb, SketchPointRole::P1);
            if (m >= 0 && a >= 0 && b >= 0) sc.midpoint(m, a, b);
            break;
        }
        case SketchConstraintType::Symmetric: {
            int a  = pid(c.ea, c.ra);
            int b  = pid(c.eb, c.rb);
            int x0 = pid(c.ec, SketchPointRole::P0);
            int x1 = pid(c.ec, SketchPointRole::P1);
            if (a >= 0 && b >= 0 && x0 >= 0 && x1 >= 0) sc.symmetric(a, b, x0, x1);
            break;
        }
        case SketchConstraintType::Angle: {
            int a0 = pid(c.ea, SketchPointRole::P0), a1 = pid(c.ea, SketchPointRole::P1);
            int b0 = pid(c.eb, SketchPointRole::P0), b1 = pid(c.eb, SketchPointRole::P1);
            if (a0 >= 0 && a1 >= 0 && b0 >= 0 && b1 >= 0) sc.angle(a0, a1, b0, b1, c.value);
            break;
        }
        case SketchConstraintType::Radius:
        case SketchConstraintType::Diameter:
            // dimensions: applied in the post-solve pass below, not via the solver.
            break;
        case SketchConstraintType::PointOnLine: {
            // Point `ea`/`ra` is held at signed perpendicular distance `value` from
            // line `eb` (value 0 -> on the line). Drives e.g. a circle centre onto a
            // construction axis and keeps it there through later edits.
            int p  = pid(c.ea, c.ra);
            int l0 = pid(c.eb, SketchPointRole::P0), l1 = pid(c.eb, SketchPointRole::P1);
            if (p >= 0 && l0 >= 0 && l1 >= 0) sc.point_line_distance(p, l0, l1, c.value);
            break;
        }
        case SketchConstraintType::Tangent: {
            auto in_range = [&](int e){ return e >= 0 && e < (int)entities.size(); };
            if (!in_range(c.ea) || !in_range(c.eb)) break;
            const SketchEntity& ea_e = entities[c.ea];
            const SketchEntity& eb_e = entities[c.eb];
            auto is_round = [](const SketchEntity& e){
                return e.type == SketchEntity::Type::Circle || e.type == SketchEntity::Type::Arc; };
            if (is_round(ea_e) && eb_e.type == SketchEntity::Type::Line) {
                int cen = pid(c.ea, SketchPointRole::Center);
                int l0 = pid(c.eb, SketchPointRole::P0), l1 = pid(c.eb, SketchPointRole::P1);
                if (cen >= 0 && l0 >= 0 && l1 >= 0) sc.point_line_distance(cen, l0, l1, ea_e.radius);
            } else if (is_round(eb_e) && ea_e.type == SketchEntity::Type::Line) {
                int cen = pid(c.eb, SketchPointRole::Center);
                int l0 = pid(c.ea, SketchPointRole::P0), l1 = pid(c.ea, SketchPointRole::P1);
                if (cen >= 0 && l0 >= 0 && l1 >= 0) sc.point_line_distance(cen, l0, l1, eb_e.radius);
            } else if (is_round(ea_e) && is_round(eb_e)) {
                int c0 = pid(c.ea, SketchPointRole::Center), c1 = pid(c.eb, SketchPointRole::Center);
                if (c0 >= 0 && c1 >= 0) sc.distance(c0, c1, ea_e.radius + eb_e.radius);
            }
            break;
        }
        }
    }

    const bool ok = sc.solve();
    // Write solved coordinates back into the participating entities.
    for (size_t i = 0; i < entities.size(); ++i) {
        SketchEntity& e = entities[i];
        int ip0 = table[i][int(SketchPointRole::P0)];
        int ip1 = table[i][int(SketchPointRole::P1)];
        int ic  = table[i][int(SketchPointRole::Center)];
        if (ip0 >= 0) e.p0     = sc.get_point(ip0);
        if (ip1 >= 0) e.p1     = sc.get_point(ip1);
        if (ic  >= 0) e.center = sc.get_point(ic);

        if (e.type == SketchEntity::Type::Arc && ic >= 0) {
            // Reflow arc angles from solved center + endpoints, preserving the
            // original sweep direction (CCW vs CW).
            const double old_sweep = e.end_angle - e.start_angle;     // signed, original
            double ns = std::atan2(e.p0.y() - e.center.y(), e.p0.x() - e.center.x());
            double ne = std::atan2(e.p1.y() - e.center.y(), e.p1.x() - e.center.x());
            double sweep = ne - ns;
            // Normalize `sweep` into (-2pi, 2pi) then match the sign of old_sweep so
            // the arc keeps turning the same way it did before solving.
            const double TWO_PI = 2.0 * M_PI;
            while (sweep <=  -TWO_PI) sweep += TWO_PI;
            while (sweep >=   TWO_PI) sweep -= TWO_PI;
            if (old_sweep >= 0.0 && sweep < 0.0) sweep += TWO_PI;
            if (old_sweep <  0.0 && sweep > 0.0) sweep -= TWO_PI;
            e.start_angle = ns;
            e.end_angle   = ns + sweep;
            e.radius = 0.5 * ((e.p0 - e.center).norm() + (e.p1 - e.center).norm());
        }
        if (e.type == SketchEntity::Type::Circle && ic >= 0) {
            // p0 mirrors the center for circles; keep them consistent.
            e.p0 = e.center;
        }
    }
    // Apply radius/diameter dimensions directly (radius is not a solver variable).
    for (const auto& c : constraints) {
        if (c.type != SketchConstraintType::Radius &&
            c.type != SketchConstraintType::Diameter) continue;
        if (c.ea < 0 || c.ea >= (int)entities.size()) continue;
        SketchEntity& e = entities[c.ea];
        if (e.type != SketchEntity::Type::Circle && e.type != SketchEntity::Type::Arc) continue;
        const double r = (c.type == SketchConstraintType::Diameter) ? 0.5 * c.value : c.value;
        if (r <= 0.0) continue;
        e.radius = r;
        if (e.type == SketchEntity::Type::Arc) {
            // Rescale endpoints to the new radius around the (solved) center, keeping
            // each endpoint's direction so the reflowed start/end angles stay valid.
            auto rescale = [&](Vec2d& p) {
                Vec2d d = p - e.center;
                const double n = d.norm();
                if (n > 1e-12) p = e.center + (r / n) * d;
            };
            rescale(e.p0);
            rescale(e.p1);
        }
    }
    return ok;
}
#endif  // legacy solver

bool CadDocument::solve_sketch_feature(int index)
{
    if (index < 0 || index >= int(features.size())) return false;
    CadFeature& f = features[index];
    if (f.type != CadFeatureType::Sketch) return false;

    // Onshape-style entity sketches solve against entity endpoints (Fase 4.2).
    if (!f.entities.empty())
        return solve_sketch_entities(f.entities, f.entity_constraints);

    if (f.constraints.empty()) return true;

    // Legacy point-profile path. Every index is checked before the solver sees it: an unset
    // (-1) or stale index made get_point/residuals read m_vars[2*-1]. A constraint type this
    // solver cannot express is a failure, not a silent no-op, and the points are written back
    // only when the solve succeeded — the entity path's rule (SketchSolver.cpp) too.
    const int np = int(f.profile.points.size());
    auto ok_idx = [np](std::initializer_list<int> ids) {
        for (int i : ids) if (i < 0 || i >= np) return false;
        return true;
    };
    SketchConstraints sc;
    for (const Vec2d& p : f.profile.points)
        sc.add_point(p.x(), p.y());

    for (const SketchConstraintDef& c : f.constraints) {
        bool valid = true;
        switch (c.type) {
        case SketchConstraintType::Fix:          if ((valid = ok_idx({c.a}))) sc.fix_point(c.a); break;
        case SketchConstraintType::Coincident:   if ((valid = ok_idx({c.a, c.b}))) sc.coincident(c.a, c.b); break;
        case SketchConstraintType::Horizontal:   if ((valid = ok_idx({c.a, c.b}))) sc.horizontal(c.a, c.b); break;
        case SketchConstraintType::Vertical:     if ((valid = ok_idx({c.a, c.b}))) sc.vertical(c.a, c.b); break;
        case SketchConstraintType::Distance:     if ((valid = ok_idx({c.a, c.b}))) sc.distance(c.a, c.b, c.value); break;
        case SketchConstraintType::LockX:        if ((valid = ok_idx({c.a}))) sc.lock_x(c.a, c.value); break;
        case SketchConstraintType::LockY:        if ((valid = ok_idx({c.a}))) sc.lock_y(c.a, c.value); break;
        case SketchConstraintType::EqualLength:  if ((valid = ok_idx({c.a, c.b, c.c, c.d}))) sc.equal_length(c.a, c.b, c.c, c.d); break;
        case SketchConstraintType::Parallel:     if ((valid = ok_idx({c.a, c.b, c.c, c.d}))) sc.parallel(c.a, c.b, c.c, c.d); break;
        case SketchConstraintType::Perpendicular:if ((valid = ok_idx({c.a, c.b, c.c, c.d}))) sc.perpendicular(c.a, c.b, c.c, c.d); break;
        // The legacy solver implements these too, so they are passed on, not dropped.
        case SketchConstraintType::Midpoint:     if ((valid = ok_idx({c.a, c.b, c.c}))) sc.midpoint(c.a, c.b, c.c); break;
        case SketchConstraintType::Symmetric:    if ((valid = ok_idx({c.a, c.b, c.c, c.d}))) sc.symmetric(c.a, c.b, c.c, c.d); break;
        case SketchConstraintType::Angle:        if ((valid = ok_idx({c.a, c.b, c.c, c.d}))) sc.angle(c.a, c.b, c.c, c.d, c.value); break;
        case SketchConstraintType::PointOnLine:  if ((valid = ok_idx({c.a, c.b, c.c}))) sc.point_line_distance(c.a, c.b, c.c, c.value); break;
        default:                                 valid = false; break;   // entity-only types
        }
        if (!valid) return false;
    }

    if (!sc.solve()) return false;
    for (size_t i = 0; i < f.profile.points.size(); ++i)
        f.profile.points[i] = sc.get_point(int(i));
    return true;
}

int CadDocument::add_sketch3d(const std::vector<Vec3d>& points, bool smooth, bool closed, const std::string& name)
{
    CadFeature f;
    f.type       = CadFeatureType::Sketch3D;
    f.name       = name;
    f.sk3_points = points;
    f.sk3_smooth = smooth;
    f.sk3_closed = closed;
    return append_feature(f);
}

TopoDS_Wire CadDocument::build_sketch3d_wire(const CadFeature& f, std::string& err)
{
    err.clear();
    // Drop repeated points: a zero-length leg is not an edge, and OCCT's polygon builder fails on it.
    std::vector<gp_Pnt> pts;
    for (const Vec3d& p : f.sk3_points) {
        const gp_Pnt g(p.x(), p.y(), p.z());
        if (pts.empty() || pts.back().Distance(g) > 1e-6) pts.push_back(g);
    }
    if (f.sk3_closed && pts.size() > 2 && pts.front().Distance(pts.back()) < 1e-6) pts.pop_back();
    if (pts.size() < 2) { err = _u8L("a 3D sketch needs at least two distinct points"); return TopoDS_Wire(); }
    try {
        if (f.sk3_smooth && pts.size() >= 3) {
            Handle(TColgp_HArray1OfPnt) arr = new TColgp_HArray1OfPnt(1, int(pts.size()));
            for (int i = 0; i < int(pts.size()); ++i) arr->SetValue(i + 1, pts[i]);
            GeomAPI_Interpolate interp(arr, f.sk3_closed ? Standard_True : Standard_False, 1e-6);
            interp.Perform();
            if (!interp.IsDone()) { err = _u8L("the 3D sketch spline could not be interpolated"); return TopoDS_Wire(); }
            TopoDS_Edge e = BRepBuilderAPI_MakeEdge(interp.Curve()).Edge();
            return BRepBuilderAPI_MakeWire(e).Wire();
        }
        BRepBuilderAPI_MakePolygon poly;
        for (const gp_Pnt& p : pts) poly.Add(p);
        if (f.sk3_closed && pts.size() >= 3) poly.Close();
        if (!poly.IsDone()) { err = _u8L("the 3D sketch polyline could not be built"); return TopoDS_Wire(); }
        return poly.Wire();
    } catch (const Standard_Failure& ex) {
        err = std::string(_u8L("the 3D sketch could not be built: ")) + (*ex.GetMessageString() ? ex.GetMessageString() : "OCCT failure");
        return TopoDS_Wire();
    }
}

int CadDocument::add_helix(const SketchPlane& plane, double radius, double pitch, double height,
                           bool left_handed, double taper_deg, const std::string& name)
{
    CadFeature f;
    f.type              = CadFeatureType::Helix;
    f.name              = name;
    f.plane             = plane;
    f.helix_radius      = radius;
    f.helix_pitch       = pitch;
    f.helix_height      = height;
    f.helix_left_handed = left_handed;
    f.helix_taper_deg   = taper_deg;
    return append_feature(f);
}

TopoDS_Wire CadDocument::build_helix_wire(const CadFeature& f, std::string& err) const
{
    return make_helix_spine(f, err);
}

// "the sketch is open" is not actionable; WHERE it is open is. Shared by both throws so the
// two ways of reaching an open profile (Revolve via build_sketch_wire, Extrude via
// build_sketch_face) report it identically.
std::string open_loop_message(const CadFeature& sketch, const std::string& head)
{
    std::string msg = head;
    const std::vector<Vec2d> open = Slic3r::sketch_open_ends(sketch.entities, sketch.plane);
    if (!open.empty()) {
        const size_t shown = std::min<size_t>(open.size(), 3);
        for (size_t i = 0; i < shown; ++i)
            msg += "\n  " + format(_u8L("Open at (%.3f, %.3f)"), open[i].x(), open[i].y());
        if (open.size() > shown)
            // TRN Follows a list of open sketch ends. %1% is how many more were not listed.
            msg += "\n  " + format(_u8L("Open ends not shown: %1%"), open.size() - shown);
    }
    return msg;
}

std::vector<std::vector<int>> CadDocument::sketch_closed_loops(const CadFeature& sketch)
{
    std::vector<std::vector<int>> loops;
    SketchEngine::entities_to_wires(sketch.entities, sketch.plane, true, &loops);
    return loops;
}

// A feature index read from a recipe (a 3MF can hold any number): out of range throws, it never indexes.
const CadFeature& feature_ref(const std::vector<CadFeature>& v, int i)
{
    if (i < 0 || i >= int(v.size())) throw std::runtime_error(_u8L("a feature refers to a sketch that does not exist"));
    return v[size_t(i)];
}

TopoDS_Wire CadDocument::loft_profile_wire(const CadFeature& f, size_t ri, bool closed_only, const TopoDS_Shape& context) const
{
    if (loft_profile_is_face(f, ri)) {   // a face of the target body: its outer boundary is the profile
        const TopoDS_Face face = context.IsNull() ? TopoDS_Face() : GeometryEngine::face_by_index(context, f.loft_profile_faces[ri]);
        if (face.IsNull()) throw std::runtime_error(_u8L("loft: the face chosen as a profile is no longer on the body — pick it again"));
        const TopoDS_Wire w = BRepTools::OuterWire(face);
        if (w.IsNull()) throw std::runtime_error(_u8L("loft: the face chosen as a profile has no outer boundary"));
        return w;
    }
    const CadFeature& sk = feature_ref(features, f.loft_profile_refs[ri]);
    if (sk.type == CadFeatureType::Sketch3D) {   // a curve in space (an edge and its offset copy): the skin between two of them extends a sheet
        std::string e3;
        TopoDS_Wire w = build_sketch3d_wire(sk, e3);
        if (w.IsNull()) throw std::runtime_error(format(_u8L("loft: %1%"), e3));
        return w;
    }
    if (ri >= f.loft_profile_loops.size() || f.loft_profile_loops[ri].empty()) return build_sketch_wire(sk, closed_only);
    CadFeature sub = sk;
    sub.entities.clear();
    sub.entity_constraints.clear();
    for (int id : f.loft_profile_loops[ri]) {
        if (id < 0 || id >= int(sk.entities.size()))
            throw std::runtime_error(format(_u8L("loft: the loop chosen in %1% is no longer in the sketch — pick it again"), sk.name));
        sub.entities.push_back(sk.entities[size_t(id)]);
    }
    return build_sketch_wire(sub, closed_only);
}

TopoDS_Wire CadDocument::build_sketch_wire(const CadFeature& sketch, bool closed_only) const
{
    if (!sketch.entities.empty()) {
        TopoDS_Wire w = SketchEngine::entities_to_wire(sketch.entities, sketch.plane, closed_only);
        if (!w.IsNull()) return w;
        // An entity sketch that yields no wire is an ERROR, not a cue to fall through. The
        // legacy tail of this function ends in a default rectangle built from width/height,
        // which for an entity sketch are whatever they happened to be initialised to — so a
        // sketch entities_to_wire cannot handle (a circle coexisting with a line, two circles)
        // would extrude into a box the user never drew, silently. Failing here costs the
        // caller an error message; falling through would cost them wrong geometry that looks
        // deliberate. The legacy profile/shape paths below are still reached by sketches
        // that legitimately carry no entities at all.
        const size_t loops = SketchEngine::entities_to_wires(sketch.entities, sketch.plane, closed_only).size();
        if (loops > 1)
            throw std::runtime_error(format(_u8L("%1% holds %2% separate closed shapes — a profile must be exactly one closed shape "
                                                 "(delete or make construction the others)"), sketch.name, int(loops)));
        throw std::runtime_error(
            open_loop_message(sketch,
                format(_u8L("%1% does not form one closed shape — a closed entity (circle/ellipse) combined with other "
                            "entities is not supported yet"), sketch.name)));
    }
    if (!sketch.profile.points.empty()) {
        SketchProfile prof = sketch.profile;
        prof.closed = true;               // extrude needs a closed wire
        TopoDS_Wire w = prof.to_occt_wire(sketch.plane);
        if (w.IsNull()) throw std::runtime_error(_u8L("sketch profile wire failed"));
        return w;
    }
    if (sketch.shape == SketchShape::Circle) {
        gp_Pnt o(sketch.plane.origin.x(), sketch.plane.origin.y(), sketch.plane.origin.z());
        gp_Dir n(sketch.plane.normal.x(), sketch.plane.normal.y(), sketch.plane.normal.z());
        gp_Circ circ(gp_Ax2(o, n), sketch.radius);
        TopoDS_Edge e = BRepBuilderAPI_MakeEdge(circ).Edge();
        BRepBuilderAPI_MakeWire wm(e);
        if (!wm.IsDone()) throw std::runtime_error(_u8L("circle wire failed"));
        return wm.Wire();
    }
    // Rectangle centered on the plane origin
    SketchProfile prof;
    double hw = sketch.width * 0.5, hh = sketch.height * 0.5;
    prof.points.push_back(Vec2d(-hw, -hh));
    prof.points.push_back(Vec2d( hw, -hh));
    prof.points.push_back(Vec2d( hw,  hh));
    prof.points.push_back(Vec2d(-hw,  hh));
    prof.closed = true;
    return prof.to_occt_wire(sketch.plane);
}

int CadDocument::body_touching_sketch(int sketch_ref) const
{
    if (sketch_ref < 0 || sketch_ref >= int(features.size())
        || features[sketch_ref].type != CadFeatureType::Sketch)
        return -1;
    // A query that only picks a default: any failure answers "touches nothing".
    try {
        const TopoDS_Face face = build_sketch_face(features[sketch_ref]);
        if (face.IsNull()) return -1;
        for (int i = int(bodies.size()) - 1; i >= 0; --i) {   // newest first: the likeliest target
            const TopoDS_Shape& b = bodies[i].shape;
            if (b.IsNull() || is_sheet_shape(b)) continue;
            BRepExtrema_DistShapeShape d(face, b);
            if (d.IsDone() && d.Value() <= 1e-4)
                return i;
        }
    } catch (const Standard_Failure&) {   // before std::exception: on OCCT >= 8 it derives from it
    } catch (const std::exception&) {
    }
    return -1;
}

TopoDS_Face CadDocument::build_sketch_face(const CadFeature& sketch) const
{
    if (!sketch.entities.empty()) {
        const std::vector<TopoDS_Wire> loops = SketchEngine::entities_to_wires(sketch.entities, sketch.plane, true);
        if (loops.empty())
            // Same courtesy as build_sketch_wire: name WHERE the sketch is open. Extrude
            // reaches its failure through here, not through build_sketch_wire, so without
            // this the most common way to hit an open profile is also the least informative.
            throw std::runtime_error(open_loop_message(sketch));
        return SketchEngine::wires_to_face(loops, sketch.plane);
    }
    return BRepBuilderAPI_MakeFace(build_sketch_wire(sketch, true)).Face();
}


bool same_sketch_plane(const SketchPlane& a, const SketchPlane& b)
{
    return (a.origin - b.origin).norm() < 0.01 && (a.normal - b.normal).norm() < 1e-6 && (a.x_axis - b.x_axis).norm() < 1e-6;
}

namespace {

// The middle of the box of some points, each grown by its radius (a circle's).
Vec2d points_middle(const std::vector<std::pair<Vec2d, double>>& pts)
{
    Vec2d lo(1e300, 1e300), hi(-1e300, -1e300);
    for (const auto& [p, r] : pts) {
        lo = lo.cwiseMin(p - Vec2d(r, r));
        hi = hi.cwiseMax(p + Vec2d(r, r));
    }
    return 0.5 * (lo + hi);
}

Vec2d entities_middle(const std::vector<SketchEntity>& ents)
{
    std::vector<std::pair<Vec2d, double>> pts;
    for (const SketchEntity& e : ents) {
        if (e.type == SketchEntity::Type::Circle || e.type == SketchEntity::Type::Arc) pts.emplace_back(e.center, e.radius);
        else { pts.emplace_back(e.p0, 0.0); pts.emplace_back(e.p1, 0.0); }
    }
    return points_middle(pts);
}

} // namespace

// A sketch repeats an earlier one drawn the same way (entities, a profile, or a shape) on the same plane about the same
// centre (0.01 mm), whatever its size: the one drawn again with another value. A sketch of imported regions is not compared.
bool repeats_sketch(const CadFeature& a, const CadFeature& b)
{
    if (!a.imported_regions.empty() || !b.imported_regions.empty() || !same_sketch_plane(a.plane, b.plane)) return false;
    if (!a.entities.empty() || !b.entities.empty()) {
        if (a.entities.size() != b.entities.size() || (entities_middle(a.entities) - entities_middle(b.entities)).norm() >= 0.01) return false;
        for (size_t k = 0; k < a.entities.size(); ++k)
            if (a.entities[k].type != b.entities[k].type) return false;
        return true;
    }
    if (!a.profile.points.empty() || !b.profile.points.empty()) {
        if (a.profile.points.size() != b.profile.points.size() || a.profile.points.empty()) return false;
        std::vector<std::pair<Vec2d, double>> pa, pb;
        for (const Vec2d& p : a.profile.points) pa.emplace_back(p, 0.0);
        for (const Vec2d& p : b.profile.points) pb.emplace_back(p, 0.0);
        return (points_middle(pa) - points_middle(pb)).norm() < 0.01;
    }
    return a.shape == b.shape;   // a shape is centred on its plane's origin, so the plane says where
}

} // namespace Slic3r
