#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <string>
#include <vector>
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include "libslic3r/CAD/SketchImport.hpp"
#include <TopAbs_ShapeEnum.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepOffsetAPI_MakeOffset.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <gp_Ax1.hxx>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <cstdlib>
#include <GeomAbs_JoinType.hxx>

namespace Slic3r {

int CadDocument::add_extrude(int sketch_ref, double distance, bool symmetric,
                             BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type       = CadFeatureType::Extrude;
    f.name       = name;
    f.sketch_ref = sketch_ref;
    f.distance   = distance;
    f.symmetric  = symmetric;
    f.mode       = mode;
    return append_feature(f);
}

int CadDocument::add_extrude_entities(const std::vector<SketchEntity>& entities,
                                      const SketchPlane& plane, double distance,
                                      bool symmetric, BooleanMode mode, const std::string& name)
{
    // Self-contained extrude of a single loop: the entity subset lives on the feature
    // itself (sketch_ref = -1), so build_sketch_wire(f) uses f.entities directly. The
    // source sketch stays a separate feature, so its other loops remain selectable.
    CadFeature f;
    f.type       = CadFeatureType::Extrude;
    f.name       = name;
    f.sketch_ref = -1;
    f.entities   = entities;
    f.plane      = plane;
    f.distance   = distance;
    f.symmetric  = symmetric;
    f.mode       = mode;
    return append_feature(f);
}

int CadDocument::add_extrude_face(int src_face, double distance, bool symmetric,
                                  BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type             = CadFeatureType::Extrude;
    f.name             = name;
    f.sketch_ref       = -1;
    f.extrude_src_face = src_face;
    f.distance         = distance;
    f.symmetric        = symmetric;
    f.mode             = mode;
    return append_feature(f);
}

int CadDocument::add_revolve(int sketch_ref, double angle, int axis, bool flip,
                             BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type          = CadFeatureType::Revolve;
    f.name          = name;
    f.sketch_ref    = sketch_ref;
    f.revolve_angle = angle;
    f.revolve_axis  = axis;
    f.flip          = flip;
    f.mode          = mode;
    return append_feature(f);
}

int CadDocument::add_revolve_entities(const std::vector<SketchEntity>& entities,
                                      const SketchPlane& plane, double angle, int axis,
                                      bool flip, BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type          = CadFeatureType::Revolve;
    f.name          = name;
    f.sketch_ref    = -1;
    f.entities      = entities;
    f.plane         = plane;
    f.revolve_angle = angle;
    f.revolve_axis  = axis;
    f.flip          = flip;
    f.mode          = mode;
    return append_feature(f);
}

int CadDocument::add_sweep(int profile_sketch_ref, int path_sketch_ref, BooleanMode mode,
                           const std::string& name)
{
    CadFeature f;
    f.type           = CadFeatureType::Sweep;
    f.name           = name;
    f.sketch_ref     = profile_sketch_ref;
    f.sweep_path_ref = path_sketch_ref;
    f.mode           = mode;
    return append_feature(f);
}

int CadDocument::add_loft(const std::vector<int>& profile_refs, bool ruled, BooleanMode mode,
                          const std::string& name)
{
    CadFeature f;
    f.type              = CadFeatureType::Loft;
    f.name              = name;
    f.loft_profile_refs = profile_refs;
    f.loft_ruled        = ruled;
    f.mode              = mode;
    return append_feature(f);
}

// World axis of a Revolve / Surface Revolve whose profile is `sk`: the Line of that sketch named
// by revolve_axis_entity, else the sketch plane's X or Y axis through its origin.
gp_Ax1 revolve_axis_of(const CadFeature& f, const CadFeature& sk)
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

void CadDocument::apply_extrude(TopoDS_Shape& result, bool& have_body, const TopoDS_Shape& context, const CadFeature& f) const
{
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
}

void CadDocument::apply_revolve(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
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
}

void CadDocument::apply_sweep(TopoDS_Shape& result, bool& have_body, const TopoDS_Shape& context, const CadFeature& f) const
{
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
}

void CadDocument::apply_loft(TopoDS_Shape& result, bool& have_body, const TopoDS_Shape& context, const CadFeature& f) const
{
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
}

} // namespace Slic3r
