#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include "libslic3r/CAD/SketchImport.hpp"
#include <Standard_Handle.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <Standard_Failure.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepOffsetAPI_MakeOffset.hxx>
#include <NCollection_List.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Defeaturing.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepOffsetAPI_MakeFilling.hxx>
#include <BRepOffsetAPI_DraftAngle.hxx>
#include <exception>
#include <gp_Pln.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepLib.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <GeomAbs_Shape.hxx>
#include <GC_MakeSegment2d.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <gp_Circ.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Vec.hxx>
#include <gp_Trsf.hxx>
#include <gp_Ax1.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <cmath>
#include <initializer_list>
#include <math.h>
#include <optional>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdlib>
#include <GeomAbs_JoinType.hxx>
#include <BRepOffset_Mode.hxx>

namespace Slic3r {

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


// A feature's body index: -1 means "the last body", anything else must exist. An index past
// the end is refused rather than taken as the last body, so a feature whose body has gone away
// does not go on to work on a different one.
int pick_body(int ref, int nb)
{
    if (ref == -1) return nb - 1;
    if (ref < 0 || ref >= nb)
        throw std::runtime_error(format(_u8L("a feature works on body %1%, which does not exist at that point in the history"),
                                        ref + 1));
    return ref;
}

// World axis of a Revolve / Surface Revolve whose profile is `sk`: the Line of that sketch named
// by revolve_axis_entity, else the sketch plane's X or Y axis through its origin.
static gp_Ax1 revolve_axis_of(const CadFeature& f, const CadFeature& sk)
{
    if (f.revolve_axis_entity >= 0) {
        if (f.revolve_axis_entity >= int(sk.entities.size())
            || sk.entities[f.revolve_axis_entity].type != SketchEntity::Type::Line)
            throw std::runtime_error(_u8L("revolve: the axis line is no longer in the sketch — pick the axis again"));
        const SketchEntity& e = sk.entities[f.revolve_axis_entity];
        const Vec3d a = sk.plane.to_world(e.p0), b = sk.plane.to_world(e.p1);
        if ((b - a).norm() < 1e-9)
            throw std::runtime_error(_u8L("revolve: the axis line has no length"));
        const Vec3d d = (b - a).normalized();
        return gp_Ax1(gp_Pnt(a.x(), a.y(), a.z()), gp_Dir(d.x(), d.y(), d.z()));
    }
    const Vec3d& adir = (f.revolve_axis == 1) ? sk.plane.y_axis : sk.plane.x_axis;
    return gp_Ax1(gp_Pnt(sk.plane.origin.x(), sk.plane.origin.y(), sk.plane.origin.z()),
                  gp_Dir(adir.x(), adir.y(), adir.z()));
}

// A combine that could not do what its mode asks (Join that does not touch, Cut that eats the whole
// body, Intersect with no overlap, an OCCT failure). Carries the TOOL so route_feature can keep the
// user's shape as a NEW body and say so, instead of throwing their work away.
struct CombineFailed : std::runtime_error {
    TopoDS_Shape tool;
    CombineFailed(const std::string& m, const TopoDS_Shape& t) : std::runtime_error(m), tool(t) {}
};

int solid_count(const TopoDS_Shape& s)
{
    int n = 0;
    if (s.IsNull()) return 0;
    for (TopExp_Explorer ex(s, TopAbs_SOLID); ex.More(); ex.Next()) ++n;
    return n;
}

// Merge faces and edges that lie on the same surface. A pull leaves the old side faces and the new
// walls coplanar and split; without this a later fillet or shell sees a seam that is not there.
static TopoDS_Shape unify_same_domain(const TopoDS_Shape& s)
{
    try {
        ShapeUpgrade_UnifySameDomain u(s, /*edges*/ true, /*faces*/ true, /*concat bsplines*/ true);
        u.Build();
        const TopoDS_Shape out = u.Shape();
        return out.IsNull() ? s : out;
    } catch (...) {
        return s;   // a shape OCCT cannot unify is still a valid shape
    }
}

// The one place Extrude / Revolve / Sweep / Loft combine their tool with the body (Onshape's New /
// Add / Remove / Intersect). Four copies of this used to drift independently.
static void combine_into(BooleanMode mode, TopoDS_Shape& result, bool& have_body, const TopoDS_Shape& tool)
{
    if (!have_body || mode == BooleanMode::New) {
        result = tool;
        have_body = true;
        return;
    }
    if (mode == BooleanMode::Add) {
        BRepAlgoAPI_Fuse fuse(result, tool);
        if (!fuse.IsDone() || fuse.Shape().IsNull())
            throw CombineFailed(_u8L("Join failed"), tool);
        // Disjoint solids fuse into one compound that still has both: that is not a join.
        const int nb = solid_count(result), nt = solid_count(tool), nf = solid_count(fuse.Shape());
        if (nb >= 1 && nt >= 1 && nf >= nb + nt)
            throw CombineFailed(_u8L("the new shape does not touch the body, so it cannot be joined"), tool);
        result = fuse.Shape();
    } else if (mode == BooleanMode::Cut) {
        BRepAlgoAPI_Cut cut(result, tool);
        if (!cut.IsDone() || cut.Shape().IsNull())
            throw CombineFailed(_u8L("Cut failed"), tool);
        if (solid_count(cut.Shape()) == 0)
            throw CombineFailed(_u8L("the cut would remove the whole body"), tool);
        result = cut.Shape();
    } else if (mode == BooleanMode::Intersect) {
        BRepAlgoAPI_Common common(result, tool);
        if (!common.IsDone() || common.Shape().IsNull())
            throw CombineFailed(_u8L("Intersect failed"), tool);
        if (solid_count(common.Shape()) == 0)
            throw CombineFailed(_u8L("the shapes do not overlap, so there is nothing to intersect"), tool);
        result = common.Shape();
    }
}

// The open chain of straight lines of a sketch, as world points from one free end to the other.
static std::vector<Vec3d> sketch_line_chain(const CadFeature& sk)
{
    std::vector<const SketchEntity*> lines;
    for (const SketchEntity& e : sk.entities) {
        if (e.construction) continue;
        if (e.type != SketchEntity::Type::Line) throw std::runtime_error(_u8L("contour flange: the sketch may only hold straight lines"));
        lines.push_back(&e);
    }
    if (lines.empty()) throw std::runtime_error(_u8L("contour flange: the sketch has no lines"));
    auto same = [](const Vec2d& a, const Vec2d& b) { return (a - b).norm() < 1e-6; };
    std::vector<Vec2d> pts{ lines[0]->p0, lines[0]->p1 };
    std::vector<char> used(lines.size(), 0);
    used[0] = 1;
    for (bool grew = true; grew;) {
        grew = false;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (used[i]) continue;
            const Vec2d &a = lines[i]->p0, &b = lines[i]->p1;
            if      (same(a, pts.back()))  pts.push_back(b);
            else if (same(b, pts.back()))  pts.push_back(a);
            else if (same(b, pts.front())) pts.insert(pts.begin(), a);
            else if (same(a, pts.front())) pts.insert(pts.begin(), b);
            else continue;
            used[i] = 1; grew = true;
        }
    }
    for (char u : used) if (!u) throw std::runtime_error(_u8L("contour flange: the lines do not form one chain"));
    if (same(pts.front(), pts.back())) throw std::runtime_error(_u8L("contour flange: the contour must be open"));
    std::vector<Vec3d> out;
    for (const Vec2d& p : pts) out.push_back(sk.plane.to_world(p));
    return out;
}

void CadDocument::apply_feature(TopoDS_Shape& result, bool& have_body,
                                const TopoDS_Shape& context, const CadFeature& f) const
{
    switch (f.type) {
    case CadFeatureType::SmRule:
        return;   // sets the rule; bind_sheet_rules has already copied it into the features that use it
    case CadFeatureType::SmBase: {
        CadFeature e = f;   // a base flange is an extrude of the profile by the rule thickness
        e.type = CadFeatureType::Extrude; e.mode = BooleanMode::New; e.distance = f.sm_thickness;
        apply_feature(result, have_body, context, e);
        return;
    }
    case CadFeatureType::SmEdgeFlange: {
        if (!have_body) throw std::runtime_error(_u8L("a flange needs a sheet body"));
        std::vector<TopoDS_Edge> es;
        for (int id : f.dressup_edge_ids()) {
            TopoDS_Edge e = GeometryEngine::edge_by_index(result, id);
            if (e.IsNull()) throw std::runtime_error(_u8L("flange: invalid edge id"));
            es.push_back(e);
        }
        result = SheetMetal::edge_flanges(result, es, sheet_rule_of(f), f.distance, f.sm_angle, f.flip);
        break;
    }
    case CadFeatureType::SmContourFlange: {
        if (f.sketch_ref < 0 || f.sketch_ref >= int(features.size()) || features[f.sketch_ref].type != CadFeatureType::Sketch)
            throw std::runtime_error(_u8L("contour flange needs a sketch"));
        const CadFeature& sk = feature_ref(features, f.sketch_ref);
        result = SheetMetal::contour_flange(sketch_line_chain(sk), sk.plane.normal, f.distance, sheet_rule_of(f), f.flip);
        have_body = true;
        break;
    }
    case CadFeatureType::SmHem: {
        if (!have_body) throw std::runtime_error(_u8L("a hem needs a sheet body"));
        const std::vector<int> ids = f.dressup_edge_ids();
        const TopoDS_Edge e = ids.empty() ? TopoDS_Edge() : GeometryEngine::edge_by_index(result, ids[0]);
        if (e.IsNull()) throw std::runtime_error(_u8L("hem: invalid edge id"));
        result = SheetMetal::flat_hem(result, e, sheet_rule_of(f), f.distance);
        break;
    }
    case CadFeatureType::SmUnfold:
    case CadFeatureType::SmRefold:
        throw std::runtime_error(_u8L("unfold / refold are not available yet"));
    case CadFeatureType::Sketch:
        return; // sketches carry no solid; consumed by an extrude
    case CadFeatureType::Project:
        return; // edges-to-sketch: consumed downstream, no solid body
    case CadFeatureType::Helix:
        return; // helical curve; consumed by Sweep as a path (like Sketch)
    case CadFeatureType::Sketch3D:
        return; // free 3D curve; consumed by Sweep as a path
    case CadFeatureType::Boolean:
        return; // body-body boolean is handled in route_feature/apply_boolean, never here
    case CadFeatureType::Import:
        // Imported B-rep (STEP): rigid data carried on the feature, not built from
        // parameters — adopt it as the new body (New-path: result starts empty).
        result    = f.imported_solid;
        have_body = !result.IsNull();
        return;
    case CadFeatureType::Extrude: {
        const bool sym = (f.extrude_end == ExtrudeEnd::Symmetric);
        const double signed_d = f.flip ? -f.distance : f.distance;
        TopoDS_Shape tool;
        if (f.extrude_src_face >= 0) {
            // The source face is read from `context` (the owner body), which for a New
            // face-extrude is the source solid while `result` is the empty new body.
            if (context.IsNull()) throw std::runtime_error(_u8L("face-extrude needs a body"));
            TopoDS_Face srcf = GeometryEngine::face_by_index(context, f.extrude_src_face);
            if (srcf.IsNull()) throw std::runtime_error("face-extrude: invalid face id");
            SketchPlane fpl = SketchPlane::from_face(srcf);
            // from_face takes the surface's geometric normal and IGNORES the topological
            // face orientation, so for a REVERSED face (e.g. the top cap of an extruded
            // prism) it points INTO the solid -> a default push would fuse to nothing.
            // Orient it outward so push/pull grows away from the material (Onshape default);
            // the Flip checkbox (signed_d) still lets the user drive it inward for a cut.
            if (srcf.Orientation() == TopAbs_REVERSED) fpl.normal = -fpl.normal;
            tool = SketchEngine::make_extrude_face(srcf, fpl, signed_d, sym);
        } else {
            // Use the referenced sketch when sketch_ref is a valid Sketch index,
            // otherwise fall back to f's own inline sketch params (this makes a
            // single self-contained candidate previewable).
            const CadFeature& sk0 = (f.sketch_ref >= 0 && f.sketch_ref < int(features.size())
                                    && (features[f.sketch_ref].type == CadFeatureType::Sketch
                                        || features[f.sketch_ref].type == CadFeatureType::Project))
                                   ? features[f.sketch_ref] : f;
            // Only some of the sketch's loops: a private copy of the sketch holding just those entities.
            CadFeature sk_subset;
            if (!f.extrude_entities.empty()) {
                sk_subset = sk0;
                sk_subset.entities.clear();
                sk_subset.entity_constraints.clear();
                for (int id : f.extrude_entities) {
                    if (id < 0 || id >= int(sk0.entities.size())) throw std::runtime_error(_u8L("extrude: a chosen sketch entity does not exist"));
                    sk_subset.entities.push_back(sk0.entities[size_t(id)]);
                }
            }
            const CadFeature& sk = f.extrude_entities.empty() ? sk0 : sk_subset;
            // Imported rigid art (Text/SVG) extrudes via the faces-with-holes path
            // (with its placement transform applied); otherwise build the sketch's planar
            // region (outer loop + holes) from entities/profile/shape.
            tool = !sk.imported_regions.empty()
                ? SketchEngine::make_extrude_regions(
                      transform_regions(sk.imported_regions, sk.import_offset,
                                        sk.import_scale_x, sk.import_scale_y),
                      sk.plane,
                      f.extrude_end == ExtrudeEnd::ThroughAll ? 1e5 : signed_d,
                      f.extrude_end == ExtrudeEnd::ThroughAll ? true : (sym || f.extrude_end == ExtrudeEnd::TwoSided))
                : [&]() {
                    auto one_region = [&](TopoDS_Face profile) -> TopoDS_Shape {
                      if (f.thin_in > 0 || f.thin_out > 0) {
                          // A wall around the outline: (outline grown by thin_out) minus (outline shrunk by thin_in), as a face.
                          if (std::abs(f.taper_deg) > 1e-6) throw std::runtime_error(_u8L("a thin extrude cannot be tapered"));
                          const TopoDS_Wire outline = build_sketch_wire(sk, true);
                          auto grown = [&](double d) -> TopoDS_Face {
                              if (std::abs(d) < 1e-9) { BRepBuilderAPI_MakeFace fm(outline); return fm.Face(); }
                              BRepOffsetAPI_MakeOffset mko(outline, GeomAbs_Intersection);
                              mko.Perform(d);
                              if (!mko.IsDone() || mko.Shape().IsNull()) throw std::runtime_error(_u8L("thin extrude: the wall does not fit around this outline"));
                              TopoDS_Wire w;
                              if (mko.Shape().ShapeType() == TopAbs_WIRE) w = TopoDS::Wire(mko.Shape());
                              else for (TopExp_Explorer ex(mko.Shape(), TopAbs_WIRE); ex.More(); ex.Next()) { w = TopoDS::Wire(ex.Current()); break; }
                              if (w.IsNull()) throw std::runtime_error(_u8L("thin extrude: the wall does not fit around this outline"));
                              BRepBuilderAPI_MakeFace fm(w);
                              if (!fm.IsDone()) throw std::runtime_error(_u8L("thin extrude: the wall does not fit around this outline"));
                              return fm.Face();
                          };
                          if (!outline.Closed()) throw std::runtime_error(_u8L("a thin extrude needs a closed outline"));
                          BRepAlgoAPI_Cut ring(grown(f.thin_out), grown(-f.thin_in));
                          if (!ring.IsDone()) throw std::runtime_error(_u8L("thin extrude failed"));
                          TopoDS_Face rf;
                          for (TopExp_Explorer ex(ring.Shape(), TopAbs_FACE); ex.More(); ex.Next()) { rf = TopoDS::Face(ex.Current()); break; }
                          if (rf.IsNull()) throw std::runtime_error(_u8L("thin extrude: the wall is empty (it is thicker than the outline)"));
                          profile = rf;
                      }
                      // A tapered extrude offsets the profile; a holed profile would have to
                      // offset its inner loops the opposite way, which is not implemented yet.
                      auto taper = [&](double L) -> TopoDS_Shape {
                          // Count the loops off the face we ALREADY built, rather than rebuilding
                          // every wire from the entities a second time to ask how many there are.
                          // It is also the more honest test: what matters is whether the profile
                          // being extruded has holes, not what the entity list could produce.
                          int nloops = 0;
                          for (TopExp_Explorer ex(profile, TopAbs_WIRE); ex.More(); ex.Next()) ++nloops;
                          if (nloops > 1)
                              throw std::runtime_error(_u8L("tapered extrude of a sketch with holes is not supported yet"));
                          return SketchEngine::make_extrude_taper(build_sketch_wire(sk, true), sk.plane, L, f.taper_deg);
                      };
                      TopoDS_Shape t;
                      switch (f.extrude_end) {
                          case ExtrudeEnd::Blind:
                              t = (std::abs(f.taper_deg) > 1e-6)
                                  ? taper(signed_d)
                                  : SketchEngine::make_extrude(profile, sk.plane, signed_d, false);
                              break;
                          case ExtrudeEnd::Symmetric:  t = SketchEngine::make_extrude(profile, sk.plane, f.distance, true); break;
                          case ExtrudeEnd::TwoSided:   t = SketchEngine::make_extrude_two_sided(profile, sk.plane, f.distance, f.distance2); break;
                          case ExtrudeEnd::ThroughAll: t = SketchEngine::make_extrude(profile, sk.plane, 1.0e5, true); break;
                          case ExtrudeEnd::UpToFace: {
                              const TopoDS_Face tgt = GeometryEngine::face_by_index(context, f.up_to_face);
                              double L = signed_d;
                              if (!tgt.IsNull()) {
                                  const Vec3d c = GeometryEngine::face_centroid_world(tgt);
                                  L = (c - sk.plane.origin).dot(sk.plane.normal);
                              }
                              t = (std::abs(f.taper_deg) > 1e-6)
                                  ? taper(L)
                                  : SketchEngine::make_extrude(profile, sk.plane, L, false);
                              break;
                          }
                          case ExtrudeEnd::UpToVertex: {
                              const double L = (f.up_to_point - sk.plane.origin).dot(sk.plane.normal);
                              t = SketchEngine::make_extrude(profile, sk.plane, L, false);
                              break;
                          }
                          default: t = SketchEngine::make_extrude(profile, sk.plane, signed_d, false); break;
                      }
                      return t;
                    };
                    if (f.extrude_entities.empty() && SketchEngine::arrangement_needed(sk.entities)) {
                        // curves that meet in T-junctions: every region of the subdivision, joined into one solid
                        TopoDS_Shape acc;
                        for (const TopoDS_Face& region : SketchEngine::arrangement_faces(sk.entities, sk.plane)) {
                            const TopoDS_Shape part = one_region(region);
                            if (acc.IsNull()) { acc = part; continue; }
                            BRepAlgoAPI_Fuse fu(acc, part);
                            if (!fu.IsDone() || fu.Shape().IsNull()) throw std::runtime_error(_u8L("the regions of the sketch could not be joined"));
                            acc = fu.Shape();
                        }
                        return unify_same_domain(acc);
                    }
                    if (f.extrude_entities.empty() && !sk.entities.empty()) {
                        // Several islands in one sketch (two separate outlines): one prism per region, together in one body.
                        // A single region (holes included) stays on the plain path below.
                        const std::vector<TopoDS_Wire> loops = SketchEngine::entities_to_wires(sk.entities, sk.plane, true);
                        if (loops.size() > 1) {
                            const std::vector<TopoDS_Face> regions = SketchEngine::wires_to_faces(loops, sk.plane);
                            if (regions.size() > 1) {
                                TopoDS_Compound all;
                                BRep_Builder bb;
                                bb.MakeCompound(all);
                                for (const TopoDS_Face& region : regions) {
                                    const TopoDS_Shape part = one_region(region);
                                    for (TopExp_Explorer ex(part, TopAbs_SOLID); ex.More(); ex.Next()) bb.Add(all, ex.Current());
                                }
                                return TopoDS_Shape(all);
                            }
                        }
                    }
                    if (f.extrude_entities.empty()) return one_region(build_sketch_face(sk));
                    if (SketchEngine::arrangement_needed(sk.entities)) {   // the chosen curves meet in T-junctions: see above
                        TopoDS_Shape acc;
                        for (const TopoDS_Face& region : SketchEngine::arrangement_faces(sk.entities, sk.plane)) {
                            const TopoDS_Shape part = one_region(region);
                            if (acc.IsNull()) { acc = part; continue; }
                            BRepAlgoAPI_Fuse fu(acc, part);
                            if (!fu.IsDone() || fu.Shape().IsNull()) throw std::runtime_error(_u8L("the regions of the sketch could not be joined"));
                            acc = fu.Shape();
                        }
                        return unify_same_domain(acc);
                    }
                    const std::vector<TopoDS_Wire> loops = SketchEngine::entities_to_wires(sk.entities, sk.plane, true);
                    if (loops.empty()) throw std::runtime_error(open_loop_message(sk));
                    TopoDS_Compound all;
                    BRep_Builder bb;
                    bb.MakeCompound(all);
                    for (const TopoDS_Face& region : SketchEngine::wires_to_faces(loops, sk.plane)) {
                        const TopoDS_Shape part = one_region(region);
                        for (TopExp_Explorer ex(part, TopAbs_SOLID); ex.More(); ex.Next()) bb.Add(all, ex.Current());
                    }
                    return TopoDS_Shape(all);
                  }();
        }
        // New / first-of-a-body => result becomes the tool (route_feature sends New extrudes
        // here with an empty result, so a face-extrude New builds a fresh body from the source
        // face in `context` without touching it). Add/Cut/Intersect boolean into `result`.
        // Push/pull of a picked face: the SIGN of the distance picks the operation, as in Fusion,
        // Shapr3D and Plasticity. Out along the normal joins (V + A*d); in cuts (V - A*d). The tool
        // for a negative distance is already the prism going into the material.
        BooleanMode eff = f.mode;
        if (f.extrude_src_face >= 0 && signed_d < 0 && eff == BooleanMode::Add) eff = BooleanMode::Cut;
        combine_into(eff, result, have_body, tool);
        if (f.extrude_src_face >= 0 && eff != BooleanMode::New && have_body && !result.IsNull())
            result = unify_same_domain(result);
        break;
    }
    case CadFeatureType::Revolve: {
        // Resolve the profile sketch like Extrude: referenced Sketch when valid,
        // else this feature's own inline entities/profile (self-contained candidate).
        const CadFeature& sk = (f.sketch_ref >= 0 && f.sketch_ref < int(features.size())
                                && (features[f.sketch_ref].type == CadFeatureType::Sketch
                                    || features[f.sketch_ref].type == CadFeatureType::Project))
                               ? features[f.sketch_ref] : f;
        TopoDS_Wire wire = build_sketch_wire(sk, true);
        const double ang = f.flip ? -f.revolve_angle : f.revolve_angle;
        TopoDS_Shape tool = SketchEngine::make_revolve(wire, revolve_axis_of(f, sk), ang);
        combine_into(f.mode, result, have_body, tool);
        break;
    }
    case CadFeatureType::SurfaceExtrude: {
        if (f.sketch_ref < 0 || f.sketch_ref >= int(features.size()))
            throw std::runtime_error("surface-extrude: bad sketch ref");
        const CadFeature& sk = feature_ref(features, f.sketch_ref);
        if (sk.type != CadFeatureType::Sketch && sk.type != CadFeatureType::Project)
            throw std::runtime_error("surface-extrude: ref is not a sketch");
        TopoDS_Wire wire = build_sketch_wire(sk);
        if (wire.IsNull()) throw std::runtime_error(_u8L("surface-extrude: empty profile"));
        gp_Dir nrm(sk.plane.normal.x(), sk.plane.normal.y(), sk.plane.normal.z());
        try {
            result = SketchEngine::make_prism(wire, gp_Vec(nrm.XYZ() * f.distance));
        } catch (const std::exception& e) {
            throw std::runtime_error(format(_u8L("surface-extrude: %1%"), *e.what() ? e.what() : _u8L("prism failed")));
        }
        have_body = true;
        break;
    }
    case CadFeatureType::SurfaceRevolve: {
        if (f.sketch_ref < 0 || f.sketch_ref >= int(features.size()))
            throw std::runtime_error("surface-revolve: bad sketch ref");
        const CadFeature& sk = feature_ref(features, f.sketch_ref);
        if (sk.type != CadFeatureType::Sketch && sk.type != CadFeatureType::Project)
            throw std::runtime_error("surface-revolve: ref is not a sketch");
        TopoDS_Wire wire = build_sketch_wire(sk);
        if (wire.IsNull()) throw std::runtime_error(_u8L("surface-revolve: empty profile"));
        gp_Ax1 axis = revolve_axis_of(f, sk);
        // Same angle rules as the solid Revolve (flip reverses it, and a negative sweep is a
        // positive one about the reversed axis — MakeRevol wants (0, 2 pi]).
        double ang = (f.flip ? -f.revolve_angle : f.revolve_angle) * M_PI / 180.0;
        if (ang < 0) { axis.Reverse(); ang = -ang; }
        BRepPrimAPI_MakeRevol rev(wire, axis, ang, false);
        if (!rev.IsDone()) throw std::runtime_error(_u8L("surface-revolve: revolve failed"));
        result = rev.Shape(); have_body = true;
        break;
    }
    case CadFeatureType::SurfaceLoft: {
        std::vector<TopoDS_Wire> profiles;
        for (size_t ri = 0; ri < f.loft_profile_refs.size(); ++ri) {
            const int ref = f.loft_profile_refs[ri];
            if (!loft_profile_is_face(f, ri)
                && (ref < 0 || ref >= int(features.size())
                    || (features[ref].type != CadFeatureType::Sketch
                        && features[ref].type != CadFeatureType::Project
                        && features[ref].type != CadFeatureType::Sketch3D)))
                continue;
            profiles.push_back(loft_profile_wire(f, ri, false, context));
        }
        if (profiles.size() < 2)
            throw std::runtime_error(_u8L("surface-loft needs 2+ valid profile sketches"));
        TopoDS_Shape skin = SketchEngine::make_loft_surface(profiles, f.loft_ruled);
        if (skin.IsNull()) throw std::runtime_error(_u8L("surface-loft: loft failed"));
        result = skin; have_body = true;
        break;
    }
    case CadFeatureType::SurfaceFill: {
        if (f.sketch_ref < 0 || f.sketch_ref >= int(features.size()))
            throw std::runtime_error("surface-fill: bad sketch ref");
        const CadFeature& sk = feature_ref(features, f.sketch_ref);
        if (sk.type != CadFeatureType::Sketch && sk.type != CadFeatureType::Project && sk.type != CadFeatureType::Sketch3D)
            throw std::runtime_error("surface-fill: ref is not a sketch");
        std::string e3;
        // a 3D sketch is a boundary that need not be planar (a patch over a hole in a curved sheet)
        TopoDS_Wire wire = sk.type == CadFeatureType::Sketch3D ? build_sketch3d_wire(sk, e3) : build_sketch_wire(sk);
        if (wire.IsNull() && !e3.empty()) throw std::runtime_error(format(_u8L("surface-fill: %1%"), e3));
        if (wire.IsNull()) throw std::runtime_error(_u8L("surface-fill: empty boundary"));
        BRepOffsetAPI_MakeFilling fill;
        int nedges = 0;
        for (TopExp_Explorer ex(wire, TopAbs_EDGE); ex.More(); ex.Next()) {
            fill.Add(TopoDS::Edge(ex.Current()), GeomAbs_C0);
            ++nedges;
        }
        if (nedges == 0) throw std::runtime_error(_u8L("surface-fill: boundary has no edges"));
        fill.Build();
        if (!fill.IsDone()) throw std::runtime_error(_u8L("surface-fill: fill failed"));
        TopoDS_Shape face = fill.Shape();
        if (face.IsNull()) throw std::runtime_error(_u8L("surface-fill: produced no geometry"));
        result = face; have_body = true;
        break;
    }
    case CadFeatureType::Sweep: {
        const CadFeature& sk = (f.sketch_ref >= 0 && f.sketch_ref < int(features.size())
                                && (features[f.sketch_ref].type == CadFeatureType::Sketch
                                    || features[f.sketch_ref].type == CadFeatureType::Project))
                               ? features[f.sketch_ref] : f;
        if (f.sweep_path_ref < 0 || f.sweep_path_ref >= int(features.size()))
            throw std::runtime_error(_u8L("sweep needs a valid path reference"));
        const CadFeature& path_feat = features[f.sweep_path_ref];
        TopoDS_Wire path;
        if (path_feat.type == CadFeatureType::Helix) {
            std::string helix_err;
            path = make_helix_spine(path_feat, helix_err);
            if (path.IsNull()) throw std::runtime_error(format(_u8L("helix path: %1%"), helix_err));
        } else if (path_feat.type == CadFeatureType::Sketch) {
            path = build_sketch_wire(path_feat);
        } else if (path_feat.type == CadFeatureType::Sketch3D) {
            std::string e3;
            path = build_sketch3d_wire(path_feat, e3);
            if (path.IsNull()) throw std::runtime_error(format(_u8L("3D sketch path: %1%"), e3));
        } else {
            throw std::runtime_error(_u8L("sweep path must be a sketch, 3D sketch or helix"));
        }
        // The profile is the sketch, ONE closed loop of it, or a face of the target body: entry 0 of the loft_profile_loops / _faces
        // (the same fields, the same rule as a loft section; loft_profile_wire reads them through a one-entry view of this feature).
        TopoDS_Wire profile;
        if (loft_profile_is_face(f, 0) || (!f.loft_profile_loops.empty() && !f.loft_profile_loops[0].empty())) {
            CadFeature one = f;
            one.loft_profile_refs = { f.sketch_ref };
            profile = loft_profile_wire(one, 0, true, context);
        } else
            profile = build_sketch_wire(sk, true);
        // Along a helix the profile keeps its angle to the helix axis, as a spring's wire does.
        const Vec3d& axis = path_feat.plane.normal;
        TopoDS_Shape tool = path_feat.type == CadFeatureType::Helix
                                ? SketchEngine::make_sweep(profile, path, gp_Dir(axis.x(), axis.y(), axis.z()))
                                : SketchEngine::make_sweep(profile, path);
        combine_into(f.mode, result, have_body, tool);
        break;
    }
    case CadFeatureType::Loft: {
        // Loft through 2+ closed profile Sketches, in recipe order. Each profile builds
        // a wire via build_sketch_wire (so it keeps its own plane); make_loft skins them.
        std::vector<TopoDS_Wire> profiles;
        std::optional<gp_Pnt> apex_first, apex_last;   // a section that is a lone point (a sketch holding only one point) ends the loft in a tip
        const size_t n_refs = f.loft_profile_refs.size();
        for (size_t ri = 0; ri < n_refs; ++ri) {
            const int ref = f.loft_profile_refs[ri];
            if (loft_profile_is_face(f, ri)) { profiles.push_back(loft_profile_wire(f, ri, true, context)); continue; }
            if (ref < 0 || ref >= int(features.size())
                || (features[ref].type != CadFeatureType::Sketch
                    && features[ref].type != CadFeatureType::Project))
                continue;
            const CadFeature& sk = features[ref];
            if (sk.type == CadFeatureType::Sketch && sk.entities.size() == 1 && sk.entities[0].type == SketchEntity::Type::Point) {
                if (ri != 0 && ri + 1 != n_refs) throw std::runtime_error(_u8L("loft: a point can only be the first or the last section"));
                const Vec3d w = sk.plane.to_world(sk.entities[0].p0);
                (ri == 0 ? apex_first : apex_last) = gp_Pnt(w.x(), w.y(), w.z());
                continue;
            }
            profiles.push_back(loft_profile_wire(f, ri, true, context));
        }
        const bool tip = apex_first || apex_last;
        if (profiles.size() < (tip ? 1u : 2u))
            throw std::runtime_error(_u8L("loft needs 2+ valid profile sketches"));
        TopoDS_Shape tool = tip ? SketchEngine::make_loft_to_point(profiles, f.loft_ruled, apex_first ? &*apex_first : nullptr, apex_last ? &*apex_last : nullptr)
                                : SketchEngine::make_loft(profiles, f.loft_ruled, f.loft_start_cond, f.loft_end_cond);
        combine_into(f.mode, result, have_body, tool);
        break;
    }
    case CadFeatureType::Pattern: {
        // Pattern along a curve: when pattern_curve_sketch >= 0 this mode takes
        // precedence over linear/circular. Copies are placed at equal-parameter points
        // along the referenced sketch entity, translated by (P_i - P_0).
        if (f.pattern_curve_sketch >= 0) {
            if (f.pattern_curve_sketch >= (int)features.size())
                throw std::runtime_error("pattern-on-curve: bad sketch ref");
            const CadFeature& gs = features[f.pattern_curve_sketch];
            if (gs.type != CadFeatureType::Sketch)
                throw std::runtime_error("pattern-on-curve: ref is not a sketch");
            if (f.pattern_curve_entity < 0 || f.pattern_curve_entity >= (int)gs.entities.size())
                throw std::runtime_error("pattern-on-curve: bad entity");
            if (!have_body) throw std::runtime_error(_u8L("pattern needs a body"));
            const SketchEntity& gc = gs.entities[f.pattern_curve_entity];
            const int n = std::max(1, f.pattern_count);
            if (n > 500) throw std::runtime_error(_u8L("pattern: at most 500 instances"));
            const TopoDS_Shape seed = result;
            Vec3d p0 = gs.plane.to_world(sample_entity_2d(gc, 0.0));
            for (int i = 1; i < n; ++i) {
                double t = double(i) / double(n - 1 > 0 ? n - 1 : 1);
                Vec3d pi = gs.plane.to_world(sample_entity_2d(gc, t));
                Vec3d d  = pi - p0;
                gp_Trsf trsf;
                trsf.SetTranslation(gp_Vec(d.x(), d.y(), d.z()));
                TopoDS_Shape copy = BRepBuilderAPI_Transform(seed, trsf, true).Shape();
                BRepAlgoAPI_Fuse fuse(result, copy);
                if (!fuse.IsDone()) throw std::runtime_error(_u8L("pattern fuse failed"));
                result = fuse.Shape();
            }
            break;
        }
        // Replicate the target body. Each copy is a rigid gp_Trsf of the seed, all
        // fused into one body. Linear: i*spacing along plane axis pattern_dir
        // (0=X,1=Y). Circular: i*(angle/count) about the plane normal through the
        // plane origin (so a seed offset from the origin orbits the axis).
        if (!have_body) throw std::runtime_error(_u8L("pattern needs a body"));
        const int n = std::max(1, f.pattern_count);
        if (n > 500) throw std::runtime_error(_u8L("pattern: at most 500 instances"));
        const TopoDS_Shape seed = result;
        for (int i = 1; i < n; ++i) {
            gp_Trsf trsf;
            if (f.pattern_circular) {
                Vec3d  o = f.plane.to_world(Vec2d(0, 0));
                gp_Ax1 ax(gp_Pnt(o.x(), o.y(), o.z()),
                          gp_Dir(f.plane.normal.x(), f.plane.normal.y(), f.plane.normal.z()));
                const bool full = std::abs(std::abs(f.pattern_angle) - 360.0) < 1e-9;
                const double div = (f.pattern_inclusive && !full && n > 1) ? double(n - 1) : double(n);
                const double step = (f.pattern_angle * M_PI / 180.0) / div;
                trsf.SetRotation(ax, step * i);
            } else {
                const Vec3d& d = (f.pattern_dir == 1) ? f.plane.y_axis : f.plane.x_axis;
                trsf.SetTranslation(gp_Vec(d.x() * f.pattern_spacing * i,
                                           d.y() * f.pattern_spacing * i,
                                           d.z() * f.pattern_spacing * i));
            }
            TopoDS_Shape copy = BRepBuilderAPI_Transform(seed, trsf, true).Shape();
            BRepAlgoAPI_Fuse fuse(result, copy);
            if (!fuse.IsDone()) throw std::runtime_error(_u8L("pattern fuse failed"));
            result = fuse.Shape();
        }
        break;
    }
    case CadFeatureType::Rib: {
        if (!have_body) throw std::runtime_error(_u8L("rib needs a body"));
        if (f.rib_sketch_ref < 0 || f.rib_sketch_ref >= (int)features.size())
            throw std::runtime_error("rib: bad sketch ref");
        const CadFeature& sk = feature_ref(features, f.rib_sketch_ref);
        // Project counts as sketch-like here exactly as it does for Extrude, SurfaceExtrude
        // and SurfaceRevolve: it carries plane + Line entities, which is all a rib reads.
        // Ribbing along a projected body edge is otherwise unreachable.
        if (sk.type != CadFeatureType::Sketch && sk.type != CadFeatureType::Project)
            throw std::runtime_error("rib: ref is not a sketch");
        if (f.rib_entity < 0 || f.rib_entity >= (int)sk.entities.size())
            throw std::runtime_error("rib: bad entity");
        const SketchEntity& ln = sk.entities[f.rib_entity];
        if (ln.type != SketchEntity::Type::Line)
            throw std::runtime_error(_u8L("rib: entity must be a line")); // ponytail: line-only for now
        // Thin rectangle centred on the line, in the sketch plane: offset both endpoints by
        // +/-thickness/2 along the in-plane perpendicular of the line direction.
        const SketchPlane& pl = sk.plane;
        Vec2d a = ln.p0, b = ln.p1;
        Vec2d dir = (b - a); double L = dir.norm();
        if (L < 1e-9) throw std::runtime_error(_u8L("rib: degenerate line"));
        dir /= L;
        Vec2d perp(-dir.y(), dir.x());
        double h = f.rib_thickness * 0.5;
        Vec2d q0 = a + perp*h, q1 = b + perp*h, q2 = b - perp*h, q3 = a - perp*h;
        auto w3 = [&](const Vec2d& p){ Vec3d w = pl.to_world(p); return gp_Pnt(w.x(),w.y(),w.z()); };
        BRepBuilderAPI_MakePolygon poly(w3(q0), w3(q1), w3(q2), w3(q3), true);
        if (!poly.IsDone()) throw std::runtime_error(_u8L("rib: profile failed"));
        TopoDS_Shape wall = SketchEngine::make_extrude(poly.Wire(), pl, f.rib_depth, false, 0.0);
        if (wall.IsNull()) throw std::runtime_error(_u8L("rib: extrude failed"));
        BRepAlgoAPI_Fuse fuse(result, wall);
        if (!fuse.IsDone()) throw std::runtime_error(_u8L("rib: fuse failed"));
        result = fuse.Shape();
        break;
    }
    case CadFeatureType::Fillet:
        if (!have_body) throw std::runtime_error(_u8L("fillet needs a body"));
        if (f.dressup_edge >= 0 || !f.dressup_edges.empty())
        {
            GeometryEngine::FilletLaw law;
            law.r2 = f.dressup_size2; law.chord = f.dressup_chord; law.has_start = f.dressup_has_start; law.start = f.dressup_start;
            law.radii = f.dressup_radii; law.knots = f.dressup_knots; law.fit_taper = f.dressup_fit_taper;
            result = GeometryEngine::apply_fillet(result, f.dressup_size, f.dressup_edge_ids(), law);
        }
        else
            result = GeometryEngine::apply_fillet(result, f.dressup_size, f.face_group);
        break;
    case CadFeatureType::Chamfer:
        if (!have_body) throw std::runtime_error(_u8L("chamfer needs a body"));
        if (f.dressup_edge >= 0 || !f.dressup_edges.empty())
            result = GeometryEngine::apply_chamfer(result, f.dressup_size, f.dressup_edge_ids());
        else
            result = GeometryEngine::apply_chamfer(result, f.dressup_size, f.face_group);
        break;
    case CadFeatureType::Hole: {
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
        break;
    }
    case CadFeatureType::Thread: {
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
                break;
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
            break;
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
        break;
    }
    case CadFeatureType::Shell: {
        if (!have_body) throw std::runtime_error(_u8L("shell needs a body"));
        // Hollow the body to a wall thickness; the picked face (if any) is removed so the
        // shell is open there. MakeThickSolidByJoin with a NEGATIVE offset shells inward.
        NCollection_List<TopoDS_Shape> remove;
        if (f.shell_face >= 0) {
            TopoDS_Face fc = GeometryEngine::face_by_index(result, f.shell_face);
            if (!fc.IsNull()) remove.Append(fc);
        }
        for (int id : f.shell_faces) {
            TopoDS_Face fc = GeometryEngine::face_by_index(result, id);
            if (fc.IsNull()) throw std::runtime_error(_u8L("shell: a face to open was not found"));
            if (id != f.shell_face) remove.Append(fc);
        }
        // Sharp (intersection) joins first: with the default arc joins the cavity gets rounded corners where the
        // body is concave, and the shell comes out 0.2-0.4 % light against the exact offset. Arc joins stay as the
        // fallback for bodies the intersection join cannot offset.
        TopoDS_Shape shelled;
        // (Only with an open face: a closed hollow keeps the arc joins it always had.)
        for (GeomAbs_JoinType join : {remove.IsEmpty() ? GeomAbs_Arc : GeomAbs_Intersection, GeomAbs_Arc}) {
            BRepOffsetAPI_MakeThickSolid mts;
            mts.MakeThickSolidByJoin(result, remove, -std::abs(f.shell_thickness), 1.0e-3, BRepOffset_Skin, false, false, join);
            mts.Build();
            if (mts.IsDone() && !mts.Shape().IsNull()) { shelled = mts.Shape(); break; }
        }
        if (shelled.IsNull()) throw std::runtime_error(_u8L("shell failed"));
        result = shelled;
        break;
    }
    case CadFeatureType::Draft: {
        if (!have_body) throw std::runtime_error(_u8L("draft needs a body"));
        if (f.draft_face < 0 && f.draft_faces.empty()) throw std::runtime_error(_u8L("draft needs a picked face"));
        // Neutral plane = horizontal plane through the body's bbox bottom, pull direction +Z.
        // The face pivots about the line where it meets the neutral plane and tilts by the angle.
        // ponytail: neutral plane / pull direction fixed to world up; pick-based neutral plane
        // deferred (same as the datum-plane pick types, dgv).
        Bnd_Box bb; BRepBndLib::Add(result, bb);
        double xmin, ymin, zmin, xmax, ymax, zmax;
        bb.Get(xmin, ymin, zmin, xmax, ymax, zmax);
        gp_Dir pull(0, 0, 1);
        gp_Pln neutral(gp_Pnt(0, 0, zmin), pull);
        if (f.draft_has_neutral) {
            if (f.draft_pull.norm() < 1e-9) throw std::runtime_error(_u8L("draft: the pull direction is zero"));
            const Vec3d pn = f.draft_pull.normalized();
            pull    = gp_Dir(pn.x(), pn.y(), pn.z());
            neutral = gp_Pln(gp_Pnt(f.draft_neutral.x(), f.draft_neutral.y(), f.draft_neutral.z()), pull);
        }
        BRepOffsetAPI_DraftAngle draft(result);
        std::vector<int> ids = f.draft_faces;
        if (f.draft_face >= 0 && std::find(ids.begin(), ids.end(), f.draft_face) == ids.end()) ids.insert(ids.begin(), f.draft_face);
        for (int id : ids) {
            TopoDS_Face fc = GeometryEngine::face_by_index(result, id);
            if (fc.IsNull()) throw std::runtime_error(_u8L("draft: face not found"));
            draft.Add(fc, pull, f.draft_angle * M_PI / 180.0, neutral);
            if (!draft.AddDone())
                throw std::runtime_error(_u8L("draft: face cannot be drafted (is it parallel to the base?)"));
        }
        draft.Build();
        if (!draft.IsDone()) throw std::runtime_error(_u8L("draft failed"));
        result = draft.Shape();
        if (result.IsNull()) throw std::runtime_error(_u8L("draft produced no geometry"));
        break;
    }
    case CadFeatureType::DeleteFace: {
        if (!have_body) throw std::runtime_error(_u8L("delete_face needs a body"));
        if (f.delete_faces.empty()) throw std::runtime_error(_u8L("delete_face needs at least one face"));
        BRepAlgoAPI_Defeaturing df;
        df.SetShape(result);
        for (int fi : f.delete_faces) {
            TopoDS_Face fc = GeometryEngine::face_by_index(result, fi);
            if (fc.IsNull()) throw std::runtime_error(_u8L("delete_face: face not found"));
            df.AddFaceToRemove(fc);
        }
        df.Build();
        if (!df.IsDone()) throw std::runtime_error(_u8L("delete_face failed"));
        result = df.Shape();
        if (result.IsNull()) throw std::runtime_error(_u8L("delete_face produced no geometry"));
        break;
    }
    }
}

// Volume of a shape, 0 for anything that isn't a solid we can measure. Used to catch a
// subtraction that removed nothing (daf).
static double solid_volume(const TopoDS_Shape& s)
{
    if (s.IsNull()) return 0.0;
    GProp_GProps props;
    BRepGProp::VolumeProperties(s, props);
    return std::abs(props.Mass());
}

void CadDocument::route_feature(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    if (f.type == CadFeatureType::Plane)   return;   // datum plane: not part of the body pipeline
    if (f.type == CadFeatureType::Axis)    return;   // datum axis
    if (f.type == CadFeatureType::CoordSys) return; // datum coordinate system
    if (f.type == CadFeatureType::Helix)   return;   // helical curve; consumed by Sweep
    if (f.type == CadFeatureType::Sketch3D) return;  // free 3D curve; consumed by Sweep
    if (f.type == CadFeatureType::Boolean) { apply_boolean(bodies, f); return; }   // body-body op
    if (f.type == CadFeatureType::Cut)     { apply_cut(bodies, f);     return; }   // plane-split body
    if (f.type == CadFeatureType::Mirror)  { apply_mirror(bodies, f);  return; }   // mirror body about plane
    if (f.type == CadFeatureType::Pattern && !f.pattern_features.empty()) { apply_feature_pattern(bodies, f); return; }
    if (f.type == CadFeatureType::Transform) { apply_transform(bodies, f); return; }   // move/rotate body
    if (f.type == CadFeatureType::Mate)     { apply_mate(bodies, f);     return; }   // assembly mate
    if (f.type == CadFeatureType::Thicken) { apply_thicken(bodies, f); return; }   // face -> plate
    if (f.type == CadFeatureType::ThickenSurface) { apply_thicken_surface(bodies, f); return; }
    if (f.type == CadFeatureType::SurfaceOffset) { apply_surface_offset(bodies, f); return; }
    if (f.type == CadFeatureType::Project) return;   // sketch-like: consumed downstream, no body
    if (f.type == CadFeatureType::SmRule)  return;   // rule: no geometry of its own
    // Resolve the target body: explicit target_body when valid, else the last body.
    const int t = pick_body(f.target_body, int(bodies.size()));
    const TopoDS_Shape context = (t >= 0) ? bodies[t].shape : TopoDS_Shape();
    if (f.type == CadFeatureType::SmUnfold || f.type == CadFeatureType::SmRefold) {
        if (t < 0) throw std::runtime_error(_u8L("unfold needs a sheet body"));
        const SheetMetal::Rule rule = sheet_rule_of(f);
        if (f.type == CadFeatureType::SmUnfold) {
            bodies[size_t(t)].shape = SheetMetal::flat_shape(*SheetMetal::unfold(bodies[size_t(t)].shape, rule));
        } else {
            // the folded sheet is rebuilt from the state the Unfold started from, so a cached replay needs no side data
            // (m_pre_states also holds the last recompute, which is what a card's preview works from)
            if (f.sm_ref < 0 || f.sm_ref >= int(m_pre_states.size()) || f.sm_ref >= int(features.size())
                || features[size_t(f.sm_ref)].type != CadFeatureType::SmUnfold)
                throw std::runtime_error(_u8L("refold: the unfold it folds back is not available"));
            const CadFeature& unfold = features[size_t(f.sm_ref)];
            if (!unfold.enabled)
                throw std::runtime_error(_u8L("refold: the unfold it folds back is suppressed"));
            const std::vector<CadBody>& before = m_pre_states[size_t(f.sm_ref)];
            const int flat = pick_body(unfold.target_body, int(before.size()));   // the body the unfold flattened
            const int now  = flat < 0 ? -1 : find_body(bodies, body_id_of(before, flat));
            if (now < 0)
                throw std::runtime_error(_u8L("refold: the body its unfold flattened is gone"));
            if (f.target_body >= 0 && f.target_body != now)
                throw std::runtime_error(_u8L("refold folds back the body its unfold flattened, not another one"));
            const auto un = SheetMetal::unfold(before[size_t(flat)].shape, rule);
            bodies[size_t(now)].shape = SheetMetal::refold(*un, bodies[size_t(now)].shape);
        }
        return;
    }
    // A New extrude (or the very first solid feature) starts a fresh body; everything else
    // mutates the target body in place.
    const bool starts_new = bodies.empty()
        || f.type == CadFeatureType::Import   // an imported solid is always its own base body
        || f.type == CadFeatureType::SurfaceExtrude || f.type == CadFeatureType::SurfaceRevolve
        || f.type == CadFeatureType::ThickenSurface || f.type == CadFeatureType::SurfaceOffset
        || f.type == CadFeatureType::SurfaceLoft || f.type == CadFeatureType::SurfaceFill
        || f.type == CadFeatureType::SmBase || f.type == CadFeatureType::SmContourFlange
        || ((f.type == CadFeatureType::Extrude || f.type == CadFeatureType::Revolve
             || f.type == CadFeatureType::Sweep || f.type == CadFeatureType::Loft)
            && f.mode == BooleanMode::New);

    if (starts_new) {
        TopoDS_Shape result;            // empty -> apply_feature fills it (New path)
        bool have_body = false;
        apply_feature(result, have_body, context, f);
        if (have_body && !result.IsNull())
            bodies.push_back({ result, f.name.empty() ? _u8L("Body") : f.name });
    } else {
        if (t < 0) throw std::runtime_error(_u8L("feature needs a body"));
        TopoDS_Shape result = bodies[t].shape;   // shallow handle; apply_feature mutates it
        bool have_body = true;
        // A subtraction whose tool misses the target is a legal boolean that removes nothing, so
        // OCCT reports IsDone() and the feature lands in the recipe reporting success. A caller —
        // an agent especially — then has no signal at all that the hole it asked for was never
        // drilled: same body, same volume, ok:true. Measure the volume across the op and refuse
        // the no-op. Only for removals: every other feature type may legitimately leave the volume
        // alone (a Transform certainly does). daf.
        const bool removes = f.type == CadFeatureType::Hole
                          || f.type == CadFeatureType::Thread
                          || ((f.type == CadFeatureType::Extrude || f.type == CadFeatureType::Revolve
                               || f.type == CadFeatureType::Sweep  || f.type == CadFeatureType::Loft)
                              && f.mode == BooleanMode::Cut);
        const double before = removes ? solid_volume(result) : 0.0;
        try {
            apply_feature(result, have_body, context, f);
        } catch (const CombineFailed& cf) {
            // The mode could not be honoured. Keep the user's shape as a NEW body, and say why:
            // a failed combine must never silently lose the profile they just built.
            bodies.push_back({ cf.tool, f.name.empty() ? _u8L("Body") : f.name });
            m_pending_warnings.push_back(format(_u8L("%1% — made a new body instead"), cf.what()));
            return;
        }
        if (removes && before > 0.0) {
            const double after = solid_volume(result);
            // Relative tolerance: a cut that shaves a numerically invisible sliver is a miss too,
            // and an absolute epsilon would be wrong across the mm-to-metre range of real parts.
            if (after >= before - 1e-9 * std::max(1.0, before))
                throw std::runtime_error(
                    f.type == CadFeatureType::Hole ?
                        _u8L("hole removed no material — the tool does not intersect the target body"
                             " (coordinates are in the sketch plane's frame, not world)") :
                    f.type == CadFeatureType::Thread ?
                        _u8L("thread removed no material — the tool does not intersect the target body"
                             " (coordinates are in the sketch plane's frame, not world)") :
                        _u8L("cut removed no material — the tool does not intersect the target body"
                             " (coordinates are in the sketch plane's frame, not world)"));
        }
        // A removal that cuts the body in two leaves a compound of two solids. Keep them as separate bodies, as the
        // other CAD packages do ("result: multiple bodies"); the first stays in place, the rest follow it.
        if (removes) {
            std::vector<TopoDS_Shape> solids;
            for (TopExp_Explorer ex(result, TopAbs_SOLID); ex.More(); ex.Next()) solids.push_back(ex.Current());
            if (solids.size() > 1) {
                const std::string base = bodies[t].name;
                bodies[t].shape = solids[0];
                for (size_t k = 1; k < solids.size(); ++k)
                    bodies.push_back({ solids[k], base + " " + std::to_string(k + 1) });
                return;
            }
        }
        bodies[t].shape = result;
    }
}

} // namespace Slic3r
