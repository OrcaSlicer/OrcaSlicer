#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <Standard_Handle.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopAbs_State.hxx>
#include <Standard_Failure.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <exception>
#include <BRepAdaptor_Surface.hxx>
#include <BRep_Tool.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Vec.hxx>
#include <gp_Trsf.hxx>
#include <STEPControl_Writer.hxx>
#include <STEPControl_StepModelType.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <cmath>
#include <gp_XY.hxx>
#include <memory>
#include <algorithm>
#include <BRepTools.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepLProp_SLProps.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <string>
#include <vector>
#include <utility>
#include "libslic3r/TriangleMesh.hpp"
#include <cstdlib>

namespace Slic3r {

bool CadDocument::produces_body(CadFeatureType t)
{
    CAD_EVERY_FEATURE_TYPE_BEGIN
    switch (t) {
    case CadFeatureType::Sketch: case CadFeatureType::Helix: case CadFeatureType::Plane:
    case CadFeatureType::Axis:   case CadFeatureType::CoordSys: case CadFeatureType::Project:
    case CadFeatureType::Sketch3D: case CadFeatureType::SmRule:
        return false;
    case CadFeatureType::Extrude: case CadFeatureType::Fillet: case CadFeatureType::Chamfer: case CadFeatureType::Hole:
    case CadFeatureType::Thread: case CadFeatureType::Shell: case CadFeatureType::Revolve: case CadFeatureType::Sweep:
    case CadFeatureType::Pattern: case CadFeatureType::Loft: case CadFeatureType::Draft: case CadFeatureType::Import:
    case CadFeatureType::Boolean: case CadFeatureType::Cut: case CadFeatureType::Mirror: case CadFeatureType::Transform:
    case CadFeatureType::Thicken: case CadFeatureType::DeleteFace: case CadFeatureType::Rib: case CadFeatureType::SurfaceExtrude:
    case CadFeatureType::SurfaceRevolve: case CadFeatureType::ThickenSurface: case CadFeatureType::SurfaceOffset: case CadFeatureType::SurfaceLoft:
    case CadFeatureType::SurfaceFill: case CadFeatureType::Mate: case CadFeatureType::SmBase: case CadFeatureType::SmEdgeFlange:
    case CadFeatureType::SmContourFlange: case CadFeatureType::SmHem: case CadFeatureType::SmUnfold: case CadFeatureType::SmRefold:
    case CadFeatureType::WallPattern:
    default:
        return true;
    }
    CAD_EVERY_FEATURE_TYPE_END
}

void CadDocument::clear()
{
    features.clear();
    body = TopoDS_Shape();
    bodies.clear();                // multibody result — must clear too (else solids linger)
    display_mesh = TriangleMesh{};
    display_body_meshes.clear();
    display_tri_face.clear();
    display_tri_body.clear();
    origin_from_recipe = false;
    auto_close_loops   = true;
    // Variables are document state like the features: left behind, the previous project's
    // variables were written into the next project's recipe.
    variables.clear();
    error.clear();
    mate_conflicts.clear();
    bodies_before.clear();
    ++topo_generation;       // every face/edge id handed out before this is stale now
    // What the replay kept of the old features: built shapes and their triangulations.
    m_replay_cache.reset();
    m_seen_by_feature.clear();
    m_whole_bodies.clear();
    m_pre_states.clear();
    m_rigid_log.clear();
    rollback_index = m_bar = -1;
    error_feature = last_added = -1;
    feature_warnings.clear();
    // A cleared document is a fresh start with no history.
    m_undo.clear();
    m_redo.clear();
    m_redo_at_checkpoint.clear();
}

namespace {

// A face of a replayed body and what the boundary test needs from it. The projector is built on
// first use: few probes pass the box test, and building one on a freeform surface samples the
// whole surface.
struct FaceProbe {
    TopoDS_Face          face;
    Handle(Geom_Surface) surface;
    Bnd_Box              box;
    mutable std::unique_ptr<GeomAPI_ProjectPointOnSurf> proj;
};

// How close a point must be to lie on a face: a face rebuilt on the same surface is within
// 1e-7 mm of it, a new face nowhere near.
constexpr double kOnFaceTol = 1e-4;

std::vector<FaceProbe> face_probes(const std::vector<CadBody>& bodies)
{
    std::vector<FaceProbe> out;
    for (const CadBody& b : bodies)
        for (TopExp_Explorer e(b.shape, TopAbs_FACE); e.More(); e.Next()) {
            FaceProbe p;
            p.face    = TopoDS::Face(e.Current());
            p.surface = BRep_Tool::Surface(p.face);
            if (p.surface.IsNull()) continue;
            BRepBndLib::Add(p.face, p.box);
            p.box.Enlarge(kOnFaceTol);
            out.push_back(std::move(p));
        }
    return out;
}

bool outward_normal(const TopoDS_Face& face, double u, double v, gp_Dir& n)
{
    BRepAdaptor_Surface surf(face);
    BRepLProp_SLProps props(surf, u, v, 1, Precision::Confusion());
    if (!props.IsNormalDefined()) return false;
    n = props.Normal();
    if (face.Orientation() == TopAbs_REVERSED) n.Reverse();
    return true;
}

// A point inside `face` and its outward normal there: the UV centroid of the largest triangle of
// the face's triangulation, which lies inside the trimmed face even where the centre of its UV
// bounds falls in a hole. Without a triangulation, that centre, if it is inside.
bool interior_point(const TopoDS_Face& face, gp_Pnt& p, gp_Dir& n)
{
    TopLoc_Location loc;
    const Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
    double u = 0., v = 0., best = -1.;
    if (!tri.IsNull() && tri->HasUVNodes())
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            int a, b, c;
            tri->Triangle(i).Get(a, b, c);
            const gp_Pnt pa = tri->Node(a);
            const double area = gp_Vec(pa, tri->Node(b)).Crossed(gp_Vec(pa, tri->Node(c))).SquareMagnitude();
            if (area <= best) continue;
            best = area;
            const gp_XY uv = (tri->UVNode(a).XY() + tri->UVNode(b).XY() + tri->UVNode(c).XY()) / 3.;
            u = uv.X();
            v = uv.Y();
        }
    if (best < 0.) {
        double u0, u1, v0, v1;
        BRepTools::UVBounds(face, u0, u1, v0, v1);
        u = 0.5 * (u0 + u1);
        v = 0.5 * (v0 + v1);
        if (BRepClass_FaceClassifier(face, gp_Pnt2d(u, v), Precision::Confusion()).State() != TopAbs_IN)
            return false;
    }
    p = BRepAdaptor_Surface(face).Value(u, v);
    return outward_normal(face, u, v, n);
}

// Does `p` lie on one of `probes`, on a face turned the same way as `n`? The facing tells apart
// coincident faces of different bodies: a block stacked on a base has its bottom in the base's
// top face, turned the other way.
bool on_boundary(const std::vector<FaceProbe>& probes, const gp_Pnt& p, const gp_Dir& n)
{
    for (const FaceProbe& fp : probes) {
        if (fp.box.IsOut(p)) continue;
        try {
            if (!fp.proj) {
                // The setup GeomAPI_ProjectPointOnSurf(p, surface) repeats for every point, done once.
                double u0, u1, v0, v1;
                fp.surface->Bounds(u0, u1, v0, v1);
                fp.proj = std::make_unique<GeomAPI_ProjectPointOnSurf>();
                fp.proj->Init(fp.surface, u0, u1, v0, v1, Precision::Confusion());
            }
            GeomAPI_ProjectPointOnSurf& proj = *fp.proj;
            proj.Perform(p);
            if (proj.NbPoints() == 0 || proj.LowerDistance() > kOnFaceTol) continue;
            double u, v;
            proj.LowerDistanceParameters(u, v);
            if (BRepClass_FaceClassifier(fp.face, gp_Pnt2d(u, v), kOnFaceTol).State() == TopAbs_OUT) continue;
            gp_Dir m;
            if (outward_normal(fp.face, u, v, m) && m.Dot(n) > 0.) return true;
        } catch (const Standard_Failure&) {
            // A surface the projection cannot handle says nothing about the point.
        }
    }
    return false;
}

} // namespace

std::vector<std::pair<int, int>> CadDocument::faces_made_by(int index) const
{
    std::vector<std::pair<int, int>> out;
    if (index < 0 || index >= int(features.size()) || !features[index].enabled
        || !produces_body(features[index].type) || bodies.empty())
        return out;

    // Replay up to the feature, then the feature alone on a copy, so a body it left alone is the
    // same shape on both sides. On a scratch document, as a replay settles references in the
    // features it runs; it reads only the features, the variables and the process-wide weld rule.
    CadDocument tmp;
    tmp.features  = features;
    tmp.variables = variables;
    std::vector<CadBody> before, after;
    try {
        set_sketch_auto_close(auto_close_loops);
        tmp.bind_expressions();
        for (size_t fi = 0; fi < size_t(index); ++fi)
            tmp.replay_feature(fi, before);
        after = before;
        tmp.replay_feature(size_t(index), after);
    } catch (...) {   // OCCT's Standard_Failure as well as std::exception
        return out;
    }

    // The bodies the step made or replaced. A face on any other body was on the boundary before
    // the step too, so only these are probed after it.
    std::vector<int>     changed;
    std::vector<CadBody> changed_bodies;
    for (int j = 0; j < int(after.size()); ++j)
        if (std::none_of(before.begin(), before.end(), [&](const CadBody& w) { return w.shape.IsSame(after[j].shape); })) {
            changed.push_back(j);
            changed_bodies.push_back(after[j]);
        }
    const std::vector<FaceProbe> was = face_probes(before), now = face_probes(changed_bodies);
    // A Mate or Transform after this feature placed the body whole: the faces of the finished model are then not where the feature
    // made them. Replay the rest, collect those moves, and undo them on each probe point.
    std::vector<gp_Trsf> moved(bodies.size());
    bool any_move = false;
    for (size_t fi = size_t(index) + 1; fi < features.size() && !any_move; ++fi)
        any_move = features[fi].enabled && (features[fi].type == CadFeatureType::Mate || features[fi].type == CadFeatureType::Transform);
    if (any_move) {
        try {
            tmp.m_rigid_log.clear();
            std::vector<CadBody> fin = after;
            for (size_t fi = size_t(index) + 1; fi < features.size(); ++fi)
                tmp.replay_feature(fi, fin);
            for (const auto& mv : tmp.m_rigid_log)
                if (mv.first >= 0 && mv.first < int(moved.size())) moved[size_t(mv.first)] = mv.second * moved[size_t(mv.first)];
        } catch (...) {   // the history does not replay to the end: probe the faces where they are
            moved.assign(bodies.size(), gp_Trsf());
        }
    }
    for (int b = 0; b < int(bodies.size()); ++b) {
        const gp_Trsf back = moved[size_t(b)].Inverted();
        int id = 0;
        for (TopExp_Explorer e(bodies[b].shape, TopAbs_FACE); e.More(); e.Next(), ++id) {
            gp_Pnt p;
            gp_Dir n;
            try {
                if (!interior_point(TopoDS::Face(e.Current()), p, n)) continue;
                if (any_move) { p.Transform(back); n.Transform(back); }
                if (on_boundary(now, p, n) && !on_boundary(was, p, n))
                    out.emplace_back(b, id);
            } catch (const Standard_Failure&) {
                // A face that cannot be sampled is left out, not the whole answer.
            }
        }
    }
    if (!out.empty())
        return out;

    // No face of its own: answer with every face of each body the step changed, found again in
    // the finished model by the id a body keeps across the rest of the history.
    for (int j : changed) {
        const int b = find_body(bodies, body_id_of(after, j));
        if (b < 0) continue;
        const int n = GeometryEngine::face_count(bodies[b].shape);
        for (int id = 0; id < n; ++id)
            out.emplace_back(b, id);
    }
    return out;
}

bool CadDocument::export_step(const std::string& path,
                             const std::vector<Transform3d>& body_xforms,
                             std::string& err) const
{
    err.clear();
    if (bodies.empty()) { err = _u8L("nothing to export"); return false; }
    try {
        // Compound every body at its displayed (Move-gizmo) position so the STEP matches
        // what Commit ships. Move transforms are rigid, so gp_Trsf::SetValues is valid.
        BRep_Builder bld;
        TopoDS_Compound comp;
        bld.MakeCompound(comp);
        for (size_t i = 0; i < bodies.size(); ++i) {
            if (bodies[i].shape.IsNull()) continue;
            TopoDS_Shape s = bodies[i].shape;
            if (i < body_xforms.size() && !body_xforms[i].isApprox(Transform3d::Identity())) {
                const Transform3d& m = body_xforms[i];
                gp_Trsf t;
                t.SetValues(m(0,0), m(0,1), m(0,2), m(0,3),
                            m(1,0), m(1,1), m(1,2), m(1,3),
                            m(2,0), m(2,1), m(2,2), m(2,3));
                s = BRepBuilderAPI_Transform(s, t, true).Shape();
            }
            bld.Add(comp, s);
        }
        STEPControl_Writer writer;
        if (writer.Transfer(comp, STEPControl_AsIs) != IFSelect_RetDone) {
            err = _u8L("STEP transfer failed");
            return false;
        }
        if (writer.Write(path.c_str()) != IFSelect_RetDone) {
            err = _u8L("cannot write STEP file");
            return false;
        }
    } catch (const std::exception& e) {
        err = *e.what() ? e.what() : _u8L("OCCT failed to write STEP");
        return false;
    }
    return true;
}

GeometryEngine::MassProps CadDocument::body_mass_properties(int body_index) const
{
    if (body_index < 0 || body_index >= int(bodies.size())) return {};
    return GeometryEngine::mass_properties(bodies[body_index].shape);
}

std::vector<CadDocument::Interference> CadDocument::check_interference(double min_volume) const
{
    std::vector<Interference> out;
    const int n = int(bodies.size());

    for (int i = 0; i < n; ++i) {
        if (bodies[i].shape.IsNull() || is_sheet_shape(bodies[i].shape)) continue;
        for (int j = i + 1; j < n; ++j) {
            if (bodies[j].shape.IsNull() || is_sheet_shape(bodies[j].shape)) continue;

            double v = 0;
            // A boolean that fails on one pair must not lose the report for the others.
            try {
                BRepAlgoAPI_Common common(bodies[i].shape, bodies[j].shape);
                common.Build();
                if (!common.IsDone()) continue;
                const TopoDS_Shape s = common.Shape();
                if (s.IsNull()) continue;
                GProp_GProps props;
                BRepGProp::VolumeProperties(s, props);
                v = std::abs(props.Mass());
            } catch (const Standard_Failure&) {
                continue;
            }

            // Bodies that merely touch share a face and enclose no volume, so the
            // threshold is what separates contact from interference.
            if (v > min_volume) out.push_back({i, j, v});
        }
    }
    return out;
}

// ponytail: derived from the OCCT shape type; no stored flag, bodies aren't serialized anyway.
bool CadDocument::is_sheet_shape(const TopoDS_Shape& s)
{
    return !TopExp_Explorer(s, TopAbs_SOLID).More();
}

// Imported geometry is moved as one rigid group: footprint centred on the modeling origin (bed centre), underside on z = 0.
void CadDocument::place_on_bed(std::vector<TopoDS_Shape>& shapes) const
{
    Bnd_Box box;
    for (const TopoDS_Shape& s : shapes)
        if (!s.IsNull()) BRepBndLib::Add(s, box);
    if (box.IsVoid()) return;
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    gp_Trsf t;
    t.SetTranslation(gp_Vec(modeling_origin.x() - 0.5 * (x0 + x1), modeling_origin.y() - 0.5 * (y0 + y1), modeling_origin.z() - z0));
    for (TopoDS_Shape& s : shapes)
        if (!s.IsNull()) s = BRepBuilderAPI_Transform(s, t, true).Shape();   // copy=true: the source may be shared
}


std::vector<int> CadDocument::repeats_of(int feature) const
{
    std::vector<int> out;
    if (feature < 0 || feature >= int(features.size())) return out;
    const CadFeature& n = features[size_t(feature)];
    for (int j = 0; j < feature; ++j) {
        const CadFeature& g = features[size_t(j)];
        if (!g.enabled || g.type != n.type) continue;
        bool same = false;
        if (n.type == CadFeatureType::Hole) same = repeats_hole(g, n);
        else if (n.type == CadFeatureType::Sketch) same = repeats_sketch(g, n);
        else if (n.type == CadFeatureType::Extrude) same = repeats_extrude(*this, j, feature);
        if (same) out.push_back(j);
    }
    return out;
}

} // namespace Slic3r
