#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include <Eigen/Geometry>
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <BRepAdaptor_Curve.hxx>
#include <GeomAbs_CurveType.hxx>
#include <BRep_Tool.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Circ.hxx>
#include <cmath>
#include <gp_Pnt.hxx>
#include <gp_Dir.hxx>
#include <math.h>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <vector>
#include <utility>
#include <cstdlib>

namespace Slic3r {

static void project_edges_to_entities(const std::vector<TopoDS_Edge>& edges,
                                      const SketchPlane& plane,
                                      bool construction,
                                      std::vector<SketchEntity>& out);

int CadDocument::add_project_edges(int source_body, const std::vector<int>& edge_ids, int face,
                                   const SketchPlane& plane, const std::string& name)
{
    CadFeature f;
    f.type                = CadFeatureType::Project;
    f.name                = name;
    f.project_source_body = source_body;
    f.project_edges       = edge_ids;
    f.project_face        = face;
    f.plane               = plane;
    return append_feature(f);
}

int CadDocument::add_use_sketch(int source_sketch, const std::vector<int>& entities,
                                const SketchPlane& plane, const std::string& name)
{
    CadFeature f;
    f.type                  = CadFeatureType::Project;
    f.name                  = name;
    f.project_from_sketch   = true;
    f.project_source_sketch = source_sketch;
    f.project_sketch_entities = entities;
    f.plane                 = plane;
    return append_feature(f);
}

std::vector<SketchEntity> CadDocument::in_plane_edges(const SketchPlane& plane, double tol) const
{
    std::vector<TopoDS_Edge> flat;
    for (const auto& b : bodies) {
        if (b.shape.IsNull()) continue;
        for (const TopoDS_Edge& e : GeometryEngine::edges_of(b.shape)) {
            bool in = true;
            for (const Vec3d& p : GeometryEngine::sample_edge_world(e))
                if (std::abs((p - plane.origin).dot(plane.normal)) > tol) { in = false; break; }
            if (in) flat.push_back(e);
        }
    }
    std::vector<SketchEntity> out;
    project_edges_to_entities(flat, plane, /*construction=*/true, out);
    return out;
}

std::vector<SketchEntity> CadDocument::project_edges_on(const SketchPlane& plane, int source_body,
                                                        const std::vector<int>& edge_ids, int face,
                                                        std::string& error) const
{
    error.clear();
    const int nb = int(bodies.size());
    const std::string body = "body " + std::to_string(source_body);
    if (source_body < 0 || source_body >= nb) {
        error = body + " does not exist; the model has " + std::to_string(nb) + (nb == 1 ? " body" : " bodies");
        return {};
    }
    const TopoDS_Shape& shape = bodies[source_body].shape;
    if (shape.IsNull()) {
        error = body + " has no shape";
        return {};
    }

    std::vector<TopoDS_Edge> edges;
    if (!edge_ids.empty()) {
        for (int id : edge_ids) {
            TopoDS_Edge e = GeometryEngine::edge_by_index(shape, id);
            if (e.IsNull()) {
                error = "edge " + std::to_string(id) + " of " + body + " does not exist (it has " +
                        std::to_string(GeometryEngine::edge_count(shape)) + " edges)";
                return {};
            }
            edges.push_back(e);
        }
    } else if (face >= 0) {
        TopoDS_Face fc = GeometryEngine::face_by_index(shape, face);
        if (fc.IsNull()) {
            error = "face " + std::to_string(face) + " of " + body + " does not exist (it has " +
                    std::to_string(GeometryEngine::face_count(shape)) + " faces)";
            return {};
        }
        edges = GeometryEngine::edges_of_face(fc);
    } else {
        edges = GeometryEngine::edges_of(shape);
    }

    std::vector<SketchEntity> out;
    project_edges_to_entities(edges, plane, /*construction=*/true, out);
    if (out.empty()) error = "the edges project to a point on the plane: each is perpendicular to it";
    return out;
}

int CadDocument::project_edges_into_sketch(int sketch_feature, int source_body,
                                           const std::vector<int>& edge_ids, int face)
{
    if (sketch_feature < 0 || sketch_feature >= int(features.size())) return -1;
    CadFeature& sk = features[sketch_feature];
    if (sk.type != CadFeatureType::Sketch && sk.type != CadFeatureType::Project) return -1;
    std::string error;
    const std::vector<SketchEntity> ents = project_edges_on(sk.plane, source_body, edge_ids, face, error);
    if (ents.empty()) return -1;
    sk.entities.insert(sk.entities.end(), ents.begin(), ents.end());
    return int(ents.size());
}

int CadDocument::add_bridge(int sketch_ref, int ent_a, int end_a, int ent_b, int end_b,
                             const std::string& name)
{
    (void)name;
    if (sketch_ref < 0 || sketch_ref >= int(features.size())
        || features[sketch_ref].type != CadFeatureType::Sketch)
        throw std::runtime_error("bridge: sketch_ref must refer to a Sketch feature");
    auto& ents = features[sketch_ref].entities;
    if (ent_a < 0 || ent_a >= int(ents.size()) || ent_b < 0 || ent_b >= int(ents.size()))
        throw std::runtime_error("bridge: entity index out of range in sketch");
    SketchEntity br = SketchEngine::make_bridge(ents[ent_a], end_a, ents[ent_b], end_b);
    ents.push_back(br);
    return int(ents.size()) - 1;
}

// Project `edges` of a shape onto `plane`, appending the resulting 2D entities to `out`.
// `construction` marks them as guides rather than built geometry. This is the body of the
// Project feature's conversion loop, factored out so a sketch can borrow the same geometry.
static void project_edges_to_entities(const std::vector<TopoDS_Edge>& edges,
                                      const SketchPlane& plane,
                                      bool construction,
                                      std::vector<SketchEntity>& out)
{
    auto to2d = [&](const gp_Pnt& p) -> Vec2d {
        Vec3d d(p.X() - plane.origin.x(), p.Y() - plane.origin.y(), p.Z() - plane.origin.z());
        return Vec2d(d.dot(plane.x_axis), d.dot(plane.y_axis));
    };

    // A segment whose endpoints coincide after projection carries no geometry: that is what
    // an edge perpendicular to the target plane becomes. Emitting it as a zero-length line
    // would poison the sketch downstream, so drop it here.
    auto push_line = [&](const Vec2d& a, const Vec2d& b) {
        if ((b - a).norm() < 1e-7) return;
        SketchEntity se; se.type = SketchEntity::Type::Line;
        se.p0 = a; se.p1 = b;
        se.construction = construction;
        out.push_back(se);
    };

    for (const TopoDS_Edge& e : edges) {
        BRepAdaptor_Curve ac(e);
        const GeomAbs_CurveType ct = ac.GetType();
        if (ct == GeomAbs_Line) {
            gp_Pnt a = ac.Value(ac.FirstParameter());
            gp_Pnt b = ac.Value(ac.LastParameter());
            push_line(to2d(a), to2d(b));
        } else if (ct == GeomAbs_Circle) {
            gp_Circ c = ac.Circle();
            gp_Dir cn = c.Axis().Direction();
            Vec3d cnv(cn.X(), cn.Y(), cn.Z());
            const double par = std::abs(cnv.dot(plane.normal));
            const bool full = BRep_Tool::IsClosed(e) ||
                std::abs((ac.LastParameter() - ac.FirstParameter()) - 2.0 * M_PI) < 1e-6;
            if (par > 0.999) {
                Vec2d ctr = to2d(c.Location());
                if (full) {
                    SketchEntity se; se.type = SketchEntity::Type::Circle;
                    se.center = ctr; se.radius = c.Radius();
                    se.construction = construction;
                    out.push_back(se);
                } else {
                    gp_Pnt a = ac.Value(ac.FirstParameter());
                    gp_Pnt b = ac.Value(ac.LastParameter());
                    Vec2d a2 = to2d(a), b2 = to2d(b);
                    SketchEntity se; se.type = SketchEntity::Type::Arc;
                    se.center = ctr; se.radius = c.Radius();
                    se.p0 = a2; se.p1 = b2;
                    se.start_angle = std::atan2(a2.y() - ctr.y(), a2.x() - ctr.x());
                    se.end_angle   = std::atan2(b2.y() - ctr.y(), b2.x() - ctr.x());
                    se.construction = construction;
                    out.push_back(se);
                }
                continue;
            }
            std::vector<Vec3d> pts = GeometryEngine::sample_edge_world(e);
            for (size_t i = 1; i < pts.size(); ++i)
                push_line(to2d(gp_Pnt(pts[i-1].x(), pts[i-1].y(), pts[i-1].z())),
                          to2d(gp_Pnt(pts[i].x(),   pts[i].y(),   pts[i].z())));
        } else {
            std::vector<Vec3d> pts = GeometryEngine::sample_edge_world(e);
            for (size_t i = 1; i < pts.size(); ++i)
                push_line(to2d(gp_Pnt(pts[i-1].x(), pts[i-1].y(), pts[i-1].z())),
                          to2d(gp_Pnt(pts[i].x(),   pts[i].y(),   pts[i].z())));
        }
    }
}

// Orthogonal projection of another sketch's entities onto this feature's plane. Lines, points and
// spline poles project exactly onto any plane; circles and arcs only onto a parallel one (they
// would become ellipses), and ellipses are not carried yet. Anything it cannot carry is an Error,
// never a quietly dropped entity.
void CadDocument::apply_project_from_sketch(CadFeature& f, size_t fi) const
{
    f.entities.clear();
    const int src = f.project_source_sketch;
    if (src < 0 || src >= int(fi) || src >= int(features.size()))
        throw std::runtime_error(_u8L("use: the source sketch is missing"));
    const CadFeature& s = features[src];
    if ((s.type != CadFeatureType::Sketch && s.type != CadFeatureType::Project) || !s.enabled)
        throw std::runtime_error(_u8L("use: the source is not an enabled sketch"));
    if (s.entities.empty())
        throw std::runtime_error(_u8L("use: the source sketch has no entities"));

    const SketchPlane& sp = s.plane;
    const SketchPlane& dp = f.plane;
    auto frame_normal = [](const SketchPlane& p) { return p.x_axis.cross(p.y_axis).normalized(); };
    const double facing = frame_normal(sp).dot(frame_normal(dp));
    const bool   parallel = std::abs(facing) > 1.0 - 1e-9;
    auto to_dst = [&](const Vec2d& uv) {
        const Vec3d w = sp.to_world(uv) - dp.origin;
        return Vec2d(w.dot(dp.x_axis), w.dot(dp.y_axis));
    };

    std::vector<int> pick = f.project_sketch_entities;
    if (pick.empty())
        for (int i = 0; i < int(s.entities.size()); ++i) pick.push_back(i);
    for (int idx : pick) {
        if (idx < 0 || idx >= int(s.entities.size()))
            throw std::runtime_error(_u8L("use: a source entity no longer exists"));
        SketchEntity e = s.entities[idx];
        switch (e.type) {
        case SketchEntity::Type::Line:
            e.p0 = to_dst(e.p0); e.p1 = to_dst(e.p1);
            if ((e.p1 - e.p0).norm() < 1e-7) continue;   // perpendicular to the target: no geometry
            break;
        case SketchEntity::Type::Point:
            e.p0 = to_dst(e.p0); break;
        case SketchEntity::Type::BSpline:
            for (Vec2d& c : e.ctrl) c = to_dst(c);
            e.p0 = to_dst(e.p0); e.p1 = to_dst(e.p1);
            break;
        case SketchEntity::Type::Circle:
        case SketchEntity::Type::Arc: {
            if (!parallel)
                throw std::runtime_error(_u8L("use: a circle or arc cannot be projected onto a plane that is not parallel to its sketch"));
            const Vec2d c = to_dst(e.center);
            if (e.type == SketchEntity::Type::Arc) {
                Vec2d a = to_dst(e.p0), b = to_dst(e.p1);
                if (facing < 0) std::swap(a, b);          // a mirrored frame reverses the sweep
                e.p0 = a; e.p1 = b;
                e.start_angle = std::atan2(a.y() - c.y(), a.x() - c.x());
                e.end_angle   = std::atan2(b.y() - c.y(), b.x() - c.x());
            } else {
                e.p0 = c;
            }
            e.center = c;
            break;
        }
        default:
            throw std::runtime_error(_u8L("use: ellipses cannot be projected yet"));
        }
        f.entities.push_back(e);
    }
    if (f.entities.empty()) throw std::runtime_error(_u8L("use: produced no entities"));
}

void CadDocument::apply_project(const std::vector<CadBody>& bodies, CadFeature& f, size_t fi) const
{
    if (f.project_from_sketch) { apply_project_from_sketch(f, fi); return; }
    f.entities.clear();
    const int nb = int(bodies.size());
    if (nb == 0) throw std::runtime_error(_u8L("project: no source body"));
    const int src = pick_body(f.project_source_body, nb);
    if (src < 0 || bodies[src].shape.IsNull()) throw std::runtime_error(_u8L("project: source body is empty"));
    const TopoDS_Shape& shape = bodies[src].shape;

    std::vector<TopoDS_Edge> edges;
    if (!f.project_edges.empty()) {
        for (int id : f.project_edges) {
            TopoDS_Edge e = GeometryEngine::edge_by_index(shape, id);
            if (e.IsNull()) throw std::runtime_error(_u8L("project: edge not found"));
            edges.push_back(e);
        }
    } else if (f.project_face >= 0) {
        TopoDS_Face fc = GeometryEngine::face_by_index(shape, f.project_face);
        if (fc.IsNull()) throw std::runtime_error(_u8L("project: face not found"));
        edges = GeometryEngine::edges_of_face(fc);
    } else {
        // No face and no explicit selection means "all edges" — the state the Project card
        // starts in, and its label says so. Edges perpendicular to the target plane collapse
        // to a point when projected; they are dropped below rather than emitted as
        // zero-length lines.
        edges = GeometryEngine::edges_of(shape);
    }
    if (edges.empty()) throw std::runtime_error(_u8L("project: no edges to project"));

    project_edges_to_entities(edges, f.plane, /*construction=*/false, f.entities);

    if (f.entities.empty()) throw std::runtime_error(_u8L("project: produced no entities"));
}

} // namespace Slic3r
