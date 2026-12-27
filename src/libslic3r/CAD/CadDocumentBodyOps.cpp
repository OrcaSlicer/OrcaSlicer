#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <NCollection_List.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_BooleanOperation.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Ax2.hxx>
#include <gp_Vec.hxx>
#include <gp_Trsf.hxx>
#include <gp_Ax1.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <cmath>
#include <math.h>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdlib>

namespace Slic3r {

int CadDocument::add_boolean(BooleanMode op, int target_body, int tool_body, bool keep_tool,
                             double tolerance, int target_face, int tool_face,
                             const std::string& name)
{
    CadFeature f;
    f.type             = CadFeatureType::Boolean;
    f.name             = name;
    f.mode             = op;
    f.target_body      = target_body;
    f.bool_tool_body   = tool_body;
    f.bool_keep_tool   = keep_tool;
    f.bool_tolerance   = tolerance;
    f.bool_target_face = target_face;
    f.bool_tool_face   = tool_face;
    return append_feature(f);
}

int CadDocument::add_cut(const SketchPlane& plane, double offset, bool flip,
                         bool keep_upper, bool keep_lower, int target_body,
                         const std::string& name)
{
    CadFeature f;
    f.type           = CadFeatureType::Cut;
    f.name           = name;
    f.plane          = plane;
    f.cut_offset     = offset;
    f.cut_flip       = flip;
    f.cut_keep_upper = keep_upper;
    f.cut_keep_lower = keep_lower;
    f.target_body    = target_body;
    return append_feature(f);
}

int CadDocument::add_split_by_face(int target_body, int face_body, int face,
                                    bool keep_upper, bool keep_lower, const std::string& name)
{
    CadFeature f;
    f.type           = CadFeatureType::Cut;
    f.name           = name;
    f.target_body    = target_body;
    f.cut_face_body  = face_body;
    f.cut_face       = face;
    f.cut_keep_upper = keep_upper;
    f.cut_keep_lower = keep_lower;
    return append_feature(f);
}

int CadDocument::add_mirror(const SketchPlane& plane, int target_body, BooleanMode mode,
                            const std::string& name)
{
    CadFeature f;
    f.type                 = CadFeatureType::Mirror;
    f.name                 = name;
    f.plane                = plane;
    f.target_body          = target_body;
    f.mode                 = mode;
    return append_feature(f);
}

int CadDocument::add_transform(int target_body, const Vec3d& translate, const Vec3d& axis,
                               const Vec3d& pivot, double angle_deg, bool copy,
                               const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Transform;
    f.name         = name;
    f.target_body  = target_body;
    f.xf_translate = translate;
    f.xf_axis      = axis;
    f.xf_pivot     = pivot;
    f.xf_angle_deg = angle_deg;
    f.xf_copy      = copy;
    return append_feature(f);
}

void CadDocument::apply_boolean(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nb   = int(bodies.size());
    const int tgt  = pick_body(f.target_body, nb);
    const int tool = f.bool_tool_body == -1 ? -1 : pick_body(f.bool_tool_body, nb);
    // Same rule as Cut, Mirror and Transform: an operation that cannot run says why, rather
    // than leaving the bodies as they were and reporting success.
    if (tgt < 0)     throw std::runtime_error(_u8L("boolean: no target body"));
    if (tool < 0)    throw std::runtime_error(_u8L("boolean: no tool body — pick a second body"));
    if (tgt == tool) throw std::runtime_error(_u8L("boolean: the target and the tool are the same body"));
    const TopoDS_Shape A = bodies[tgt].shape;          // target survives
    const TopoDS_Shape B = bodies[tool].shape;         // tool, consumed unless kept
    if (A.IsNull() || B.IsNull()) throw std::runtime_error(_u8L("boolean: a body has no geometry"));

    NCollection_List<TopoDS_Shape> args, tools;
    args.Append(A);
    tools.Append(B);
    auto run = [&](BRepAlgoAPI_BooleanOperation& bop) -> TopoDS_Shape {
        bop.SetArguments(args);
        bop.SetTools(tools);
        if (f.bool_tolerance > 0.0) bop.SetFuzzyValue(f.bool_tolerance);   // OCCT fuzzy: merge near-coincident faces
        bop.Build();
        if (!bop.IsDone()) throw std::runtime_error(_u8L("boolean operation failed"));
        return bop.Shape();
    };
    TopoDS_Shape result;
    switch (f.mode) {
    case BooleanMode::Add:       { BRepAlgoAPI_Fuse   op; result = run(op); break; }   // union
    case BooleanMode::Cut:       { BRepAlgoAPI_Cut    op; result = run(op); break; }   // target - tool
    case BooleanMode::Intersect: { BRepAlgoAPI_Common op; result = run(op); break; }   // overlap
    default: throw std::runtime_error("boolean: choose Union, Subtract or Intersect");   // New means nothing between two bodies
    }
    if (result.IsNull()) throw std::runtime_error(_u8L("boolean produced an empty shape"));

    bodies[tgt].shape = result;
    if (!f.bool_keep_tool) bodies.erase(bodies.begin() + tool);   // consume the tool body
}

void CadDocument::apply_cut(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nb  = int(bodies.size());
    if (nb == 0) throw std::runtime_error(_u8L("cut: no target body"));
    const int tgt = pick_body(f.target_body, nb);
    if (tgt < 0 || bodies[tgt].shape.IsNull()) throw std::runtime_error(_u8L("cut: no target body"));

    if (!f.cut_keep_upper && !f.cut_keep_lower)
        throw std::runtime_error(_u8L("cut keeps nothing"));

    SketchPlane cp;
    if (f.cut_face >= 0) {
        const int fb = f.cut_face_body == -1 ? tgt : pick_body(f.cut_face_body, nb);
        if (bodies[fb].shape.IsNull()) throw std::runtime_error(_u8L("cut: face body is empty"));
        TopoDS_Face fc = GeometryEngine::face_by_index(bodies[fb].shape, f.cut_face);
        if (fc.IsNull()) throw std::runtime_error(_u8L("cut: face not found"));
        cp = SketchPlane::from_face(fc);
    } else {
        cp = f.plane;
    }
    cp.origin += cp.normal * f.cut_offset;
    if (f.cut_flip) cp.normal = -cp.normal;

    // Build a large square wire in the cut plane, centered at plane origin.
    const double L = 1.0e5;
    Vec3d x = cp.x_axis * L;
    Vec3d y = cp.y_axis * L;
    Vec3d o = cp.origin;
    auto p = [&](double sx, double sy) {
        Vec3d v = o + x * sx + y * sy;
        return gp_Pnt(v.x(), v.y(), v.z());
    };
    BRepBuilderAPI_MakePolygon poly;
    poly.Add(p( 1,  1));
    poly.Add(p( 1, -1));
    poly.Add(p(-1, -1));
    poly.Add(p(-1,  1));
    poly.Close();
    if (!poly.IsDone()) throw std::runtime_error(_u8L("cut: failed to build cut wire"));
    TopoDS_Wire wire = poly.Wire();

    TopoDS_Shape upper_piece, lower_piece;
    const TopoDS_Shape& target = bodies[tgt].shape;

    if (f.cut_keep_upper) {
        TopoDS_Shape upper_tool = SketchEngine::make_extrude(wire, cp, L, false, 0.0);
        BRepAlgoAPI_Common common(target, upper_tool);
        if (!common.IsDone()) throw std::runtime_error(_u8L("cut operation failed"));
        upper_piece = common.Shape();
    }

    if (f.cut_keep_lower) {
        SketchPlane lp = cp;
        lp.normal = -lp.normal;
        TopoDS_Shape lower_tool = SketchEngine::make_extrude(wire, lp, L, false, 0.0);
        BRepAlgoAPI_Common common(target, lower_tool);
        if (!common.IsDone()) throw std::runtime_error(_u8L("cut operation failed"));
        lower_piece = common.Shape();
    }

    if (f.cut_keep_upper && f.cut_keep_lower) {
        bodies[tgt].shape = upper_piece;
        bodies.insert(bodies.begin() + tgt + 1,
                      CadBody{ lower_piece, bodies[tgt].name + " (2)" });
    } else if (f.cut_keep_upper) {
        bodies[tgt].shape = upper_piece;
    } else {
        bodies[tgt].shape = lower_piece;
    }
}

void CadDocument::apply_mirror(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nb  = int(bodies.size());
    if (nb == 0) throw std::runtime_error(_u8L("mirror: no target body"));
    const int tgt = pick_body(f.target_body, nb);
    if (tgt < 0 || bodies[tgt].shape.IsNull()) throw std::runtime_error(_u8L("mirror: no target body"));

    const TopoDS_Shape& src = bodies[tgt].shape;

    gp_Trsf trsf;
    trsf.SetMirror(gp_Ax2(gp_Pnt(f.plane.origin.x(), f.plane.origin.y(), f.plane.origin.z()),
                          gp_Dir(f.plane.normal.x(), f.plane.normal.y(), f.plane.normal.z())));
    BRepBuilderAPI_Transform xform(src, trsf, true /*copy*/);
    if (!xform.IsDone()) throw std::runtime_error(_u8L("mirror: transform failed"));
    TopoDS_Shape mirrored = xform.Shape();

    // A mirror reverses orientation — verify the result has positive volume.
    {
        GProp_GProps props;
        BRepGProp::VolumeProperties(mirrored, props);
        if (props.Mass() <= 0.0) {
            // Flip orientation to get a valid forward solid.
            mirrored.Reverse();
            BRepGProp::VolumeProperties(mirrored, props);
            if (props.Mass() <= 0.0)
                throw std::runtime_error(_u8L("mirror: result has zero or negative volume"));
        }
    }

    switch (f.mode) {
    case BooleanMode::Add: {
        BRepAlgoAPI_Fuse fuse(src, mirrored);
        if (!fuse.IsDone()) throw std::runtime_error(_u8L("mirror fuse failed"));
        bodies[tgt].shape = fuse.Shape();
        break;
    }
    case BooleanMode::New: {
        if (!f.mirror_keep_original)
            bodies.erase(bodies.begin() + tgt);   // replace: the mirrored copy takes the source slot
        bodies.push_back({mirrored, f.name.empty() ? _u8L("Mirror") : f.name});
        break;
    }
    default:
        throw std::runtime_error("mirror: mode must be New or Add");
    }
}

void CadDocument::apply_transform(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nb  = int(bodies.size());
    if (nb == 0) throw std::runtime_error(_u8L("transform: no target body"));
    const int tgt = pick_body(f.target_body, nb);
    if (tgt < 0 || bodies[tgt].shape.IsNull()) throw std::runtime_error(_u8L("transform: no target body"));

    gp_Trsf rot;
    if (std::abs(f.xf_angle_deg) > 1e-12) {
        if (f.xf_axis.norm() < 1e-9)
            throw std::runtime_error(_u8L("transform: rotation axis is degenerate"));
        rot.SetRotation(gp_Ax1(gp_Pnt(f.xf_pivot.x(), f.xf_pivot.y(), f.xf_pivot.z()),
                               gp_Dir(f.xf_axis.x(), f.xf_axis.y(), f.xf_axis.z())),
                        f.xf_angle_deg * M_PI / 180.0);
    }
    gp_Trsf tr;
    tr.SetTranslation(gp_Vec(f.xf_translate.x(), f.xf_translate.y(), f.xf_translate.z()));
    gp_Trsf sc;
    if (std::abs(f.xf_scale - 1.0) > 1e-12) {
        if (!(f.xf_scale > 1e-6)) throw std::runtime_error(_u8L("transform: scale must be > 0"));
        sc.SetScale(gp_Pnt(f.xf_pivot.x(), f.xf_pivot.y(), f.xf_pivot.z()), f.xf_scale);
    }
    const gp_Trsf trsf = tr * rot * sc;     // scale first, then rotate, then translate

    BRepBuilderAPI_Transform xform(bodies[tgt].shape, trsf, true /*copy*/);
    if (!xform.IsDone()) throw std::runtime_error(_u8L("transform: failed"));
    TopoDS_Shape moved = xform.Shape();

    if (f.xf_copy)
        bodies.push_back({moved, f.name.empty() ? _u8L("Transform") : f.name});
    else {
        bodies[tgt].shape = moved;
        m_rigid_log.emplace_back(tgt, trsf);
    }
}

} // namespace Slic3r
