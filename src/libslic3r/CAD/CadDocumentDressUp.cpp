#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/WallPattern.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include <string>
#include <vector>
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include "libslic3r/CAD/SketchImport.hpp"
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <NCollection_List.hxx>
#include <BRepAlgoAPI_Defeaturing.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepOffsetAPI_DraftAngle.hxx>
#include <gp_Pln.hxx>
#include <TopoDS_Face.hxx>
#include <cmath>
#include <initializer_list>
#include <math.h>
#include <stdexcept>
#include <algorithm>
#include <cstdlib>
#include <GeomAbs_JoinType.hxx>
#include <BRepOffset_Mode.hxx>

namespace Slic3r {

int CadDocument::add_fillet(double radius, FaceGroup faces, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Fillet;
    f.name         = name;
    f.dressup_size = radius;
    f.face_group   = faces;
    return append_feature(f);
}

int CadDocument::add_fillet(double radius, int edge_id, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Fillet;
    f.name         = name;
    f.dressup_size = radius;
    f.dressup_edge = edge_id;
    return append_feature(f);
}

int CadDocument::add_fillet(double radius, const std::vector<int>& edge_ids, const std::string& name)
{
    if (edge_ids.size() == 1) return add_fillet(radius, edge_ids.front(), name);
    CadFeature f;
    f.type          = CadFeatureType::Fillet;
    f.name          = name;
    f.dressup_size  = radius;
    f.dressup_edges = edge_ids;
    f.dressup_edge  = edge_ids.empty() ? -1 : edge_ids.front();
    return append_feature(f);
}

int CadDocument::add_chamfer(double distance, FaceGroup faces, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Chamfer;
    f.name         = name;
    f.dressup_size = distance;
    f.face_group   = faces;
    return append_feature(f);
}

int CadDocument::add_chamfer(double distance, int edge_id, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Chamfer;
    f.name         = name;
    f.dressup_size = distance;
    f.dressup_edge = edge_id;
    return append_feature(f);
}

int CadDocument::add_chamfer(double distance, const std::vector<int>& edge_ids, const std::string& name)
{
    if (edge_ids.size() == 1) return add_chamfer(distance, edge_ids.front(), name);
    CadFeature f;
    f.type          = CadFeatureType::Chamfer;
    f.name          = name;
    f.dressup_size  = distance;
    f.dressup_edges = edge_ids;
    f.dressup_edge  = edge_ids.empty() ? -1 : edge_ids.front();
    return append_feature(f);
}

int CadDocument::add_shell(double thickness, int face, int target_body, const std::string& name)
{
    CadFeature f;
    f.type            = CadFeatureType::Shell;
    f.name            = name;
    f.shell_thickness = thickness;
    f.shell_face      = face;
    f.target_body     = target_body;
    return append_feature(f);
}

int CadDocument::add_rib(int sketch_ref, int entity, double thickness, double depth,
                          int target_body, const std::string& name)
{
    CadFeature f;
    f.type           = CadFeatureType::Rib;
    f.name           = name;
    f.rib_sketch_ref = sketch_ref;
    f.rib_entity     = entity;
    f.rib_thickness  = thickness;
    f.rib_depth      = depth;
    f.target_body    = target_body;
    return append_feature(f);
}

int CadDocument::add_delete_face(int target_body, const std::vector<int>& faces,
                                  const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::DeleteFace;
    f.name         = name;
    f.target_body  = target_body;
    f.delete_faces = faces;
    return append_feature(f);
}

int CadDocument::add_draft(double angle, int face, int target_body, const std::string& name)
{
    CadFeature f;
    f.type        = CadFeatureType::Draft;
    f.name        = name;
    f.draft_angle = angle;
    f.draft_face  = face;
    f.target_body = target_body;
    return append_feature(f);
}

int CadDocument::add_wall_pattern(int face, int style, int target_body, const std::string& name)
{
    CadFeature f;
    f.type        = CadFeatureType::WallPattern;
    f.name        = name;
    f.wp_face     = face;
    f.wp_style    = style;
    f.target_body = target_body;
    return append_feature(f);
}

WallPattern::Params wall_pattern_params(const CadFeature& f)
{
    WallPattern::Params p;
    p.style        = static_cast<WallPattern::Style>(std::clamp(f.wp_style, 0, 2));
    p.first_side   = f.wp_first_side != 0 ? 1 : 0;
    p.corner_start = f.wp_corner_start;
    p.corner_end   = f.wp_corner_end;
    p.base_h       = f.wp_base_h;
    p.top_h        = f.wp_top_h;
    p.amplitude    = f.wp_amplitude;
    p.wavelength   = f.wp_wavelength;
    p.rx           = f.wp_rx;
    p.ry           = f.wp_ry;
    p.mouth        = f.wp_mouth;
    p.depth        = f.wp_depth;
    p.pitch        = f.wp_pitch;
    p.ramp         = f.wp_ramp;
    p.post         = f.wp_post;
    p.taper        = f.wp_taper;
    p.ear_r        = f.wp_ear_r;
    p.ear_h        = f.wp_ear_h;
    return p;
}

WallLook wall_look(const CadFeature& f)
{
    const bool banded = f.wp_base_h > 0 || f.wp_top_h > 0 || f.expr.count("wp_base_h") != 0 || f.expr.count("wp_top_h") != 0;
    return static_cast<WallLook>((f.wp_style == 0 ? 0 : 2) + (banded ? 1 : 0));
}

void set_wall_look(CadFeature& f, WallLook look, bool softer)
{
    const int i = static_cast<int>(look);
    f.wp_style  = i < 2 ? 0 : softer ? 2 : 1;
    if (i % 2 == 0) {
        f.wp_base_h = f.wp_top_h = 0;
        f.expr.erase("wp_base_h");
        f.expr.erase("wp_top_h");
    } else if (wall_look(f) != look && f.wp_base_h <= 0 && f.wp_top_h <= 0) {
        f.wp_base_h = f.wp_top_h = 3;
    }
}

void CadDocument::apply_wall_pattern(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
    if (!have_body) throw std::runtime_error(_u8L("wall pattern needs a body"));
    const TopoDS_Face face = f.wp_face >= 0 ? GeometryEngine::face_by_index(result, f.wp_face) : TopoDS_Face();
    if (face.IsNull()) throw std::runtime_error(_u8L("wall pattern needs a long face of a wall"));
    WallPattern::Values values;
    result = WallPattern::apply(result, face, wall_pattern_params(f), &values);
    for (const std::string& w : values.warnings)
        m_pending_warnings.push_back("wall pattern: " + w);
}

void CadDocument::apply_rib(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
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
}

void CadDocument::apply_fillet(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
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
}

void CadDocument::apply_chamfer(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
    if (!have_body) throw std::runtime_error(_u8L("chamfer needs a body"));
    if (f.dressup_edge >= 0 || !f.dressup_edges.empty())
        result = GeometryEngine::apply_chamfer(result, f.dressup_size, f.dressup_edge_ids());
    else
        result = GeometryEngine::apply_chamfer(result, f.dressup_size, f.face_group);
}

void CadDocument::apply_shell(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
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
}

void CadDocument::apply_draft(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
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
}

void CadDocument::apply_delete_face(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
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
}

} // namespace Slic3r
