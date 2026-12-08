#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include <TopAbs_ShapeEnum.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <NCollection_List.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <ShapeAnalysis_FreeBounds.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRep_Tool.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdlib>

namespace Slic3r {

int CadDocument::add_thicken(int target_body, int face, double thickness, bool flip,
                              const std::string& name)
{
    CadFeature f;
    f.type             = CadFeatureType::Thicken;
    f.name             = name;
    f.target_body      = target_body;
    f.thicken_face     = face;
    f.thicken_thickness = thickness;
    f.thicken_flip     = flip;
    return append_feature(f);
}

int CadDocument::add_thicken_surface(int target_body, double thickness, bool flip,
                                      const std::string& name)
{
    CadFeature f;
    f.type              = CadFeatureType::ThickenSurface;
    f.name              = name;
    f.target_body       = target_body;
    f.thicken_thickness = thickness;
    f.thicken_flip      = flip;
    f.mode              = BooleanMode::New;
    return append_feature(f);
}

int CadDocument::add_surface_offset(int target_body, double offset, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::SurfaceOffset;
    f.name         = name;
    f.target_body  = target_body;
    f.plane_offset = offset;
    f.mode         = BooleanMode::New;
    return append_feature(f);
}

void CadDocument::apply_thicken(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nb = int(bodies.size());
    if (nb == 0) throw std::runtime_error(_u8L("thicken: no target body"));
    const int tgt = pick_body(f.target_body, nb);
    if (tgt < 0 || bodies[tgt].shape.IsNull()) throw std::runtime_error(_u8L("thicken: no target body"));

    TopoDS_Face fc = GeometryEngine::face_by_index(bodies[tgt].shape, f.thicken_face);
    if (fc.IsNull()) throw std::runtime_error(_u8L("thicken: face not found"));
    if (std::abs(f.thicken_thickness) < 1e-9) throw std::runtime_error(_u8L("thicken: thickness is zero"));

    TopoDS_Shell shell;
    BRep_Builder bb;
    bb.MakeShell(shell);
    bb.Add(shell, fc);

    const double off = f.thicken_flip ? -std::abs(f.thicken_thickness)
                                      :  std::abs(f.thicken_thickness);
    BRepOffsetAPI_MakeThickSolid mts;
    mts.MakeThickSolidBySimple(shell, off);
    mts.Build();
    if (!mts.IsDone()) throw std::runtime_error(_u8L("thicken: failed"));
    TopoDS_Shape solid = mts.Shape();
    if (solid.IsNull()) throw std::runtime_error(_u8L("thicken: produced no geometry"));

    // MakeThickSolidBySimple may produce a reversed solid. Ensure positive volume.
    {
        GProp_GProps props;
        BRepGProp::VolumeProperties(solid, props);
        if (props.Mass() < 0.0) solid.Reverse();
    }

    bodies.push_back({solid, f.name.empty() ? _u8L("Thicken") : f.name});
}

void CadDocument::apply_thicken_surface(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nb = int(bodies.size());
    if (nb == 0) throw std::runtime_error(_u8L("thicken-surface: no target body"));
    const int tgt = pick_body(f.target_body, nb);
    if (tgt < 0 || bodies[tgt].shape.IsNull()) throw std::runtime_error(_u8L("thicken-surface: no target body"));
    if (!is_sheet_shape(bodies[tgt].shape)) throw std::runtime_error(_u8L("thicken-surface: target is not a sheet body"));
    if (std::abs(f.thicken_thickness) < 1e-9) throw std::runtime_error(_u8L("thicken-surface: thickness is zero"));

    const double off = f.thicken_flip ? -std::abs(f.thicken_thickness)
                                      :  std::abs(f.thicken_thickness);
    const TopoDS_Shape& sheet = bodies[tgt].shape;

    // MakeThickSolidBySimple offsets each face along its own normal and sews the result; it never
    // extends neighbours to meet, so at every edge where two faces join at an angle the corner
    // material is simply absent. A flat sheet is therefore exact while a 4-walled box is not
    // (measured: 29648 against the 44000 that (60^2-50^2)*40 requires).
    //
    // ByJoin is the call that mitres those corners, and it is what the Shell feature already uses
    // successfully a few hundred lines up — but it CANNOT be handed an open sheet. In OCCT,
    // BRepOffset_MakeOffset::MakeThickSolid builds the solid only inside `if (!myFaces.IsEmpty())`
    // (BRepOffset_MakeOffset.cxx:1115): with no closing faces it stops after the offset shell and
    // returns that. So on an open sheet it reports IsDone() and a non-null shape containing no
    // TopAbs_SOLID at all, and no parameter changes that.
    //
    // So close the sheet first, then use the working call: cap the free rims, sew into a closed
    // shell, make a solid, and hollow it inward passing the caps as the faces to remove. The caps
    // come back off, leaving the wall.
    // A SINGLE face has no edge shared with a neighbour, so there is no corner to mitre and
    // BySimple is already exact on it (flat 60x60 by 5 -> 18000.000). It also has a free
    // boundary, so "does it have free wires" is NOT the question to ask here — capping a lone
    // face with its own rim sews a zero-thickness shell and the offset then measures 6000.
    int n_faces = 0;
    for (TopExp_Explorer fe(sheet, TopAbs_FACE); fe.More(); fe.Next()) ++n_faces;

    NCollection_List<TopoDS_Shape> caps;
    if (n_faces > 1) {
        ShapeAnalysis_FreeBounds fb(sheet);
        for (TopExp_Explorer we(fb.GetClosedWires(), TopAbs_WIRE); we.More(); we.Next()) {
            BRepBuilderAPI_MakeFace mk(TopoDS::Wire(we.Current()));
            if (!mk.IsDone())
                throw std::runtime_error(_u8L("thicken-surface: cannot cap the sheet rim "
                                              "(is it planar?)"));
            caps.Append(mk.Face());
        }
    }

    TopoDS_Shape solid;
    if (caps.IsEmpty()) {
        BRepOffsetAPI_MakeThickSolid mts;
        mts.MakeThickSolidBySimple(sheet, off);
        mts.Build();
        if (!mts.IsDone()) throw std::runtime_error(_u8L("thicken-surface: failed"));
        solid = mts.Shape();
    } else {
        BRepBuilderAPI_Sewing sewer(1.0e-3);
        sewer.Add(sheet);
        for (NCollection_List<TopoDS_Shape>::Iterator it(caps); it.More(); it.Next())
            sewer.Add(it.Value());
        sewer.Perform();

        TopoDS_Shell closed_shell;
        for (TopExp_Explorer se(sewer.SewedShape(), TopAbs_SHELL); se.More(); se.Next()) {
            if (!closed_shell.IsNull())
                throw std::runtime_error(_u8L("thicken-surface: the capped sheet split into "
                                              "more than one shell"));
            closed_shell = TopoDS::Shell(se.Current());
        }
        if (closed_shell.IsNull() || !BRep_Tool::IsClosed(closed_shell))
            throw std::runtime_error(_u8L("thicken-surface: the capped sheet is not closed"));

        // A shell sewn from an extruded sheet carries no guarantee that its faces point outward,
        // and BRepBuilderAPI_MakeSolid does not fix that. Offsetting an inside-out solid sends the
        // wall the wrong way: measured bbox 70x70x40 for an inward offset on a 60x60 box, with a
        // volume larger than its own bounding box because the result then overlaps itself. A
        // negative mass IS the inverted orientation, so use it as the test.
        TopoDS_Solid capped = BRepBuilderAPI_MakeSolid(closed_shell).Solid();
        {
            GProp_GProps vp;
            BRepGProp::VolumeProperties(capped, vp);
            if (vp.Mass() < 0.0) capped.Reverse();
        }

        BRepOffsetAPI_MakeThickSolid mts;
        mts.MakeThickSolidByJoin(capped, caps, -std::abs(off), 1.0e-3);
        mts.Build();
        if (!mts.IsDone()) throw std::runtime_error(_u8L("thicken-surface: failed"));
        solid = mts.Shape();
    }
    if (solid.IsNull()) throw std::runtime_error(_u8L("thicken-surface: produced no geometry"));
    // IsDone() is NOT a success test here: ByJoin on an open sheet reports IsDone() with no solid.
    if (!TopExp_Explorer(solid, TopAbs_SOLID).More())
        throw std::runtime_error(_u8L("thicken-surface: produced a shell, not a solid"));

    {
        GProp_GProps props;
        BRepGProp::VolumeProperties(solid, props);
        if (props.Mass() < 0.0) solid.Reverse();
    }

    bodies.push_back({solid, f.name.empty() ? _u8L("Thicken Surface") : f.name});
}

void CadDocument::apply_surface_offset(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nb = int(bodies.size());
    if (nb == 0) throw std::runtime_error(_u8L("surface-offset: no target body"));
    const int tgt = pick_body(f.target_body, nb);
    if (tgt < 0 || bodies[tgt].shape.IsNull()) throw std::runtime_error(_u8L("surface-offset: no target body"));
    if (!is_sheet_shape(bodies[tgt].shape)) throw std::runtime_error(_u8L("surface-offset: target is not a sheet body"));
    const double d = f.plane_offset;
    if (std::abs(d) < 1e-9) throw std::runtime_error(_u8L("surface-offset: zero offset"));

    BRepOffsetAPI_MakeOffsetShape mos;
    mos.PerformBySimple(bodies[tgt].shape, d);
    if (!mos.IsDone()) throw std::runtime_error(_u8L("surface-offset: failed"));
    TopoDS_Shape off_shape = mos.Shape();
    if (off_shape.IsNull()) throw std::runtime_error(_u8L("surface-offset: produced no geometry"));

    bodies.push_back({off_shape, f.name.empty() ? _u8L("Surface Offset") : f.name});
}

int CadDocument::add_surface_extrude(int sketch_ref, double distance, const std::string& name)
{
    CadFeature f;
    f.type       = CadFeatureType::SurfaceExtrude;
    f.name       = name;
    f.sketch_ref = sketch_ref;
    f.distance   = distance;
    f.mode       = BooleanMode::New;
    return append_feature(f);
}

int CadDocument::add_surface_revolve(int sketch_ref, double angle_deg, int axis, const std::string& name)
{
    CadFeature f;
    f.type          = CadFeatureType::SurfaceRevolve;
    f.name          = name;
    f.sketch_ref    = sketch_ref;
    f.revolve_angle = angle_deg;
    f.revolve_axis  = axis;
    f.mode          = BooleanMode::New;
    return append_feature(f);
}

int CadDocument::add_surface_loft(const std::vector<int>& profile_refs, bool ruled, const std::string& name)
{
    CadFeature f;
    f.type              = CadFeatureType::SurfaceLoft;
    f.name              = name;
    f.loft_profile_refs = profile_refs;
    f.loft_ruled        = ruled;
    f.mode              = BooleanMode::New;
    return append_feature(f);
}

int CadDocument::add_surface_fill(int sketch_ref, const std::string& name)
{
    CadFeature f;
    f.type       = CadFeatureType::SurfaceFill;
    f.name       = name;
    f.sketch_ref = sketch_ref;
    f.mode       = BooleanMode::New;
    return append_feature(f);
}

} // namespace Slic3r
