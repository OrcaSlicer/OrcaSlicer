#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include <Eigen/Geometry>
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include <BRepAdaptor_Surface.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <cmath>
#include <math.h>
#include <string>
#include <vector>
#include <utility>
#include <cstdlib>

namespace Slic3r {

int CadDocument::add_plane(int base, double offset, double angle_tilt, int axis,
                           const std::string& name)
{
    CadFeature f;
    f.type             = CadFeatureType::Plane;
    f.name             = name;
    f.plane_base       = base;
    f.plane_offset     = offset;
    f.plane_angle_tilt = angle_tilt;
    f.plane_axis       = axis;
    return append_feature(f);
}

int CadDocument::add_axis(AxisType axis_type_, const std::string& name)
{
    CadFeature f;
    f.type      = CadFeatureType::Axis;
    f.name      = name;
    f.axis_type = axis_type_;
    return append_feature(f);
}

int CadDocument::add_coordsys(CoordSysType type, const Vec3d& point, const std::string& name)
{
    CadFeature f;
    f.type           = CadFeatureType::CoordSys;
    f.name           = name;
    f.coordsys_type  = type;
    f.coordsys_point = point;
    return append_feature(f);
}

// Derive a SketchPlane: shift `base` along its normal by `offset`, then tilt
// `angle_deg` about the base's X (axis 0) or Y (axis 1) axis (Rodrigues rotation).
static SketchPlane offset_angle_plane(const SketchPlane& base, double offset,
                                      double angle_deg, int axis)
{
    SketchPlane p;
    p.origin = base.origin + base.normal * offset;
    Vec3d n = base.normal, x = base.x_axis, y = base.y_axis;
    if (std::abs(angle_deg) > 1e-9) {
        const double a = angle_deg * M_PI / 180.0;
        const Vec3d  k = (axis == 1) ? base.y_axis : base.x_axis; // unit rotation axis
        auto rot = [&](const Vec3d& v) -> Vec3d {   // -> Vec3d forces eval (no dangling Eigen expr)
            return v * std::cos(a) + k.cross(v) * std::sin(a)
                   + k * (k.dot(v)) * (1.0 - std::cos(a));
        };
        n = rot(n);
        if (axis == 1) x = rot(x);   // tilt about Y rotates X + normal, Y fixed
        else           y = rot(y);   // tilt about X rotates Y + normal, X fixed
    }
    p.normal = n.normalized();
    p.x_axis = x.normalized();
    p.y_axis = y.normalized();
    return p;
}

// Build a full orthonormal frame from a normal + origin.
static SketchPlane frame_from(const Vec3d& origin, const Vec3d& normal)
{
    Vec3d n = normal.normalized();
    Vec3d ref = (std::abs(n.z()) < 0.9) ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
    Vec3d x = ref.cross(n);
    if (x.squaredNorm() < 1e-12) x = Vec3d(1, 0, 0);
    x.normalize();
    Vec3d y = n.cross(x).normalized();
    SketchPlane p;
    p.origin = origin;
    p.normal = n;
    p.x_axis = x;
    p.y_axis = y;
    return p;
}

bool CadDocument::plane_of_face(int body_idx, int face_idx, SketchPlane& out) const
{
    if (face_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size())) return false;
    const TopoDS_Face f = GeometryEngine::face_by_index(bodies[body_idx].shape, face_idx);
    if (f.IsNull()) return false;
    // Planar only. face_normal_world evaluates the normal at the mid parameter, which on a cylinder
    // or a fillet is a tangent plane at one arbitrary point — usable for a datum offset, wrong as a
    // sketch plane. Refuse rather than sketch somewhere the user did not point at.
    BRepAdaptor_Surface surf(f);
    if (surf.GetType() != GeomAbs_Plane) return false;
    out = frame_from(GeometryEngine::face_centroid_world(f), GeometryEngine::face_normal_world(f));
    return true;
}

bool CadDocument::inward_plane_of_face(int body_idx, int face_idx, SketchPlane& out) const
{
    if (face_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size())) return false;
    const TopoDS_Face face = GeometryEngine::face_by_index(bodies[body_idx].shape, face_idx);
    if (face.IsNull()) return false;
    SketchPlane p;
    p.origin = GeometryEngine::face_centroid_world(face);
    p.normal = (-GeometryEngine::face_normal_world(face)).normalized();   // inward
    Vec3d x(0, 0, 0); double best = 0;
    for (const TopoDS_Edge& e : GeometryEngine::edges_of_face(face)) {
        const std::vector<Vec3d> pts = GeometryEngine::sample_edge_world(e);
        if (pts.size() < 2) continue;
        Vec3d d = pts.back() - pts.front();
        d = d - p.normal * d.dot(p.normal);        // project the edge direction into the plane
        const double len = d.norm();
        if (len > best) { best = len; x = d / len; }
    }
    if (best < 1e-9) {   // curved/edgeless face: an arbitrary in-plane basis; a hole is round anyway
        const Vec3d ref = std::abs(p.normal.z()) < 0.9 ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
        x = ref.cross(p.normal).normalized();
    }
    p.x_axis = x.normalized();
    p.y_axis = p.normal.cross(p.x_axis).normalized();
    out = p;
    return true;
}

bool CadDocument::thread_target(int body_idx, int face, int edge, SketchPlane& plane, GeometryEngine::CylinderFace& cyl,
                                bool* from_face) const
{
    cyl = GeometryEngine::CylinderFace();
    if (body_idx >= 0 && body_idx < int(bodies.size())) {
        const TopoDS_Shape& shape = bodies[body_idx].shape;
        if (face >= 0) cyl = GeometryEngine::cylinder_of_face(GeometryEngine::face_by_index(shape, face));
        if (from_face != nullptr) *from_face = cyl.ok;
        if (!cyl.ok && edge >= 0) cyl = GeometryEngine::circle_of_edge(GeometryEngine::edge_by_index(shape, edge));
    } else if (from_face != nullptr) {
        *from_face = false;
    }
    if (!cyl.ok) return false;
    plane = frame_from(cyl.base, cyl.axis);
    return true;
}

std::string CadDocument::datum_plane_refusal(const CadFeature& f) const
{
    auto face_of = [&](int body, int face) {
        return face < 0 || body < 0 || body >= int(bodies.size()) ? TopoDS_Face()
                                                                   : GeometryEngine::face_by_index(bodies[body].shape, face);
    };
    // As resolve_datum_planes() reads an edge: one it can sample end to end.
    auto edge_on = [&](int body, int edge) {
        if (edge < 0 || body < 0 || body >= int(bodies.size())) return false;
        const TopoDS_Edge e = GeometryEngine::edge_by_index(bodies[body].shape, edge);
        return !e.IsNull() && GeometryEngine::sample_edge_world(e).size() >= 2;
    };
    const bool faceA_on = !face_of(f.plane_face_body, f.plane_face).IsNull();
    const char* gone    = L("A picked face or edge is no longer on the model — pick it again");
    switch (f.plane_type) {
    case PlaneType::Offset:
    case PlaneType::Coincident:
        // Face A is optional here; without it the plane is built from the base plane.
        if (f.plane_face >= 0 && !faceA_on) return gone;
        break;
    case PlaneType::Angle:
        if (f.plane_edge < 0) return L("An angled plane needs an edge to tilt about — pick Edge A");
        if (!edge_on(f.plane_edge_body, f.plane_edge) || (f.plane_face >= 0 && !faceA_on)) return gone;
        break;
    case PlaneType::Midplane:
        if (f.plane_face < 0 || f.plane_face2 < 0) return L("A midplane needs two faces — pick Face A and Face B");
        // Well-defined but useless: the midplane of a face with itself is that same face.
        if (f.plane_face == f.plane_face2 && f.plane_face_body == f.plane_face2_body)
            return L("Face A and Face B are the same face — a midplane needs two different faces");
        if (!faceA_on || face_of(f.plane_face2_body, f.plane_face2).IsNull()) return gone;
        break;
    case PlaneType::Tangent:
        if (f.plane_face < 0) return L("A tangent plane needs a cylindrical face — pick Face A");
        if (!faceA_on) return gone;
        if (!GeometryEngine::cylinder_of_face(face_of(f.plane_face_body, f.plane_face)).ok)
            return L("A tangent plane needs a cylindrical face — pick Face A");
        break;
    case PlaneType::TwoEdges:
        if (f.plane_edge < 0 || f.plane_edge2 < 0) return L("This plane needs two edges — pick Edge A and Edge B");
        if (!edge_on(f.plane_edge_body, f.plane_edge) || !edge_on(f.plane_edge2_body, f.plane_edge2)) return gone;
        break;
    }
    return {};
}

SketchPlane CadDocument::carried_plane(int fi) const
{
    if (fi < 0 || fi >= int(features.size())) return SketchPlane();
    const CadFeature& f = features[fi];
    SketchPlane p = f.plane;
    if (!attached_follow_moves || f.attach_body < 0) return p;
    for (int j = fi + 1; j < int(features.size()); ++j) {
        if (rollback_index >= 0 && j > rollback_index) break;
        const CadFeature& t = features[j];
        if (!t.enabled || t.type != CadFeatureType::Transform || t.xf_copy) continue;
        const int tb = t.target_body == -1 ? int(bodies.size()) - 1 : t.target_body;
        if (tb != f.attach_body) continue;
        // the same motion apply_transform gives the body: rotate about the pivot first, then translate
        Eigen::Matrix3d R = Eigen::Matrix3d::Identity();
        if (std::abs(t.xf_angle_deg) > 1e-12 && t.xf_axis.norm() > 1e-9)
            R = Eigen::AngleAxisd(t.xf_angle_deg * M_PI / 180.0, t.xf_axis.normalized()).toRotationMatrix();
        p.origin = R * (p.origin - t.xf_pivot) + t.xf_pivot + t.xf_translate;
        p.normal = R * p.normal; p.x_axis = R * p.x_axis; p.y_axis = R * p.y_axis;
    }
    return p;
}

std::vector<std::pair<std::string, SketchPlane>> CadDocument::resolve_datum_planes() const
{
    std::vector<std::pair<std::string, SketchPlane>> out;
    for (const CadFeature& f : features) {
        if (f.type != CadFeatureType::Plane || !f.enabled) continue;

        // Resolve base reference plane. The default XY/XZ/YZ planes pass through the modeling
        // origin (bed centre); datum bases (>=3) are already in world coords from earlier passes.
        SketchPlane base;
        bool base_missing = false;
        if      (f.plane_base == 1) { base = SketchPlane::XZ(); base.origin += modeling_origin; }
        else if (f.plane_base == 2) { base = SketchPlane::YZ(); base.origin += modeling_origin; }
        else if (f.plane_base >= 3) {
            const int di = f.plane_base - 3;
            if (di < int(out.size())) base = out[di].second;
            else {
                // The datum it was built on is gone or hidden. Fall back to XY through the
                // modeling origin like the other defaults, and SAY so in the plane's name —
                // this list is what the GUI shows — instead of quietly becoming world XY.
                base = SketchPlane::XY(); base.origin += modeling_origin;
                base_missing = true;
            }
        }
        else                        { base = SketchPlane::XY(); base.origin += modeling_origin; }

        // --- Resolve refs from bodies ---
        auto resolve_face = [&](int body_idx, int face_idx) -> TopoDS_Face {
            if (face_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size()))
                return TopoDS_Face();
            return GeometryEngine::face_by_index(bodies[body_idx].shape, face_idx);
        };
        auto resolve_edge = [&](int body_idx, int edge_idx,
                                 Vec3d& p0, Vec3d& dir) -> bool {
            if (edge_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size()))
                return false;
            TopoDS_Edge e = GeometryEngine::edge_by_index(bodies[body_idx].shape, edge_idx);
            if (e.IsNull()) return false;
            auto pts = GeometryEngine::sample_edge_world(e);
            if (pts.size() < 2) return false;
            p0 = pts.front();
            dir = (pts.back() - pts.front()).normalized();
            return true;
        };

        // Face A
        TopoDS_Face faceA = resolve_face(f.plane_face_body, f.plane_face);
        SketchPlane faceA_plane;
        bool has_faceA = false;
        if (!faceA.IsNull()) {
            faceA_plane = frame_from(
                GeometryEngine::face_centroid_world(faceA),
                GeometryEngine::face_normal_world(faceA));
            has_faceA = true;
        }

        // Face B
        TopoDS_Face faceB = resolve_face(f.plane_face2_body, f.plane_face2);
        SketchPlane faceB_plane;
        bool has_faceB = false;
        if (!faceB.IsNull()) {
            faceB_plane = frame_from(
                GeometryEngine::face_centroid_world(faceB),
                GeometryEngine::face_normal_world(faceB));
            has_faceB = true;
        }

        // Edge A
        Vec3d eA_p0, eA_dir;
        bool has_edgeA = resolve_edge(f.plane_edge_body, f.plane_edge, eA_p0, eA_dir);

        // Edge B
        Vec3d eB_p0, eB_dir;
        bool has_edgeB = resolve_edge(f.plane_edge2_body, f.plane_edge2, eB_p0, eB_dir);

        // --- Dispatch on plane_type ---
        auto fallback_offset = [&]() {
            return offset_angle_plane(base, f.plane_offset, f.plane_angle_tilt, f.plane_axis);
        };

        SketchPlane result;
        switch (f.plane_type) {

        case PlaneType::Offset: {
            // From a picked face: pure offset along its normal. From a base/datum plane:
            // offset + the legacy tilt-about-axis (keeps the old Offset/Tilt controls live).
            if (has_faceA)
                result = frame_from(faceA_plane.origin + faceA_plane.normal * f.plane_offset,
                                    faceA_plane.normal);
            else
                result = offset_angle_plane(base, f.plane_offset, f.plane_angle_tilt, f.plane_axis);
            break;
        }

        case PlaneType::Coincident: {
            result = has_faceA ? faceA_plane : base;
            break;
        }

        case PlaneType::Angle: {
            if (!has_edgeA) { result = fallback_offset(); break; }
            const SketchPlane& ref = has_faceA ? faceA_plane : base;
            Vec3d n0 = ref.normal - eA_dir * ref.normal.dot(eA_dir);
            if (n0.squaredNorm() < 1e-12) {
                Vec3d perp = (std::abs(eA_dir.z()) < 0.9) ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
                n0 = perp - eA_dir * perp.dot(eA_dir);
            }
            n0.normalize();
            const double a = f.plane_angle_tilt * M_PI / 180.0;
            Vec3d n_rot = n0 * std::cos(a) + eA_dir.cross(n0) * std::sin(a)
                          + eA_dir * (eA_dir.dot(n0)) * (1.0 - std::cos(a));
            result = frame_from(eA_p0, n_rot);
            break;
        }

        case PlaneType::Midplane: {
            if (!has_faceA || !has_faceB) { result = fallback_offset(); break; }
            Vec3d origin = 0.5 * (faceA_plane.origin + faceB_plane.origin);
            Vec3d nB = (faceA_plane.normal.dot(faceB_plane.normal) >= 0)
                           ? faceB_plane.normal : -faceB_plane.normal;
            Vec3d normal = (faceA_plane.normal + nB).normalized();
            result = frame_from(origin, normal);
            break;
        }

        case PlaneType::Tangent: {
            if (!has_faceA) { result = fallback_offset(); break; }
            GeometryEngine::CylinderFace cyl = GeometryEngine::cylinder_of_face(faceA);
            if (!cyl.ok) { result = fallback_offset(); break; }
            Vec3d refdir = (std::abs(cyl.axis.z()) < 0.9) ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
            refdir = refdir - cyl.axis * refdir.dot(cyl.axis);
            refdir.normalize();
            const double theta = f.plane_angle_tilt * M_PI / 180.0;
            Vec3d r = refdir * std::cos(theta) + cyl.axis.cross(refdir) * std::sin(theta);
            Vec3d touch = cyl.base + r * cyl.radius;
            result = frame_from(touch, r);
            break;
        }

        case PlaneType::TwoEdges: {
            if (!has_edgeA) { result = fallback_offset(); break; }
            if (!has_edgeB) { result = fallback_offset(); break; }
            Vec3d cross = eA_dir.cross(eB_dir);
            if (cross.squaredNorm() > 1e-12) {
                result = frame_from(eA_p0, cross.normalized());
            } else {
                Vec3d v = eA_dir.cross(eB_p0 - eA_p0);
                if (v.squaredNorm() > 1e-12) {
                    result = frame_from(eA_p0, v.normalized());
                } else {
                    result = fallback_offset();
                }
            }
            break;
        }

        }

        // TRN Datum plane entry in the reference plane list. %1% is the plane name.
        out.emplace_back(base_missing ? format(_u8L("%1% (base plane missing)"), f.name) : f.name, result);
    }
    return out;
}

// Resolved datum axes in feature order. Origin + unit direction computed from
// construction params; axis_err is non-empty when construction fails (no crash).
std::vector<CadDocument::DatumAxis> CadDocument::resolve_datum_axes() const
{
    std::vector<DatumAxis> out;
    // For PlaneIntersection we need the already-resolved datum planes.
    std::vector<std::pair<std::string, SketchPlane>> datum_planes = resolve_datum_planes();

    auto resolve_face = [&](int body_idx, int face_idx) -> TopoDS_Face {
        if (face_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size()))
            return TopoDS_Face();
        return GeometryEngine::face_by_index(bodies[body_idx].shape, face_idx);
    };
    auto resolve_edge = [&](int body_idx, int edge_idx,
                             Vec3d& p0, Vec3d& dir) -> bool {
        if (edge_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size()))
            return false;
        TopoDS_Edge e = GeometryEngine::edge_by_index(bodies[body_idx].shape, edge_idx);
        if (e.IsNull()) return false;
        auto pts = GeometryEngine::sample_edge_world(e);
        if (pts.size() < 2) return false;
        p0 = pts.front();
        dir = (pts.back() - pts.front()).normalized();
        return true;
    };

    for (const CadFeature& f : features) {
        if (f.type != CadFeatureType::Axis || !f.enabled) continue;

        DatumAxis da;
        da.name = f.name;
        switch (f.axis_type) {
        case AxisType::TwoPoints: {
            Vec3d dir = f.axis_p2 - f.axis_p1;
            if (dir.squaredNorm() < 1e-18) { da.error = _u8L("two points are coincident"); break; }
            da.origin    = f.axis_p1;
            da.direction = dir.normalized();
            break;
        }
        case AxisType::FaceNormal: {
            TopoDS_Face fc = resolve_face(f.axis_body, f.axis_face);
            if (fc.IsNull()) { da.error = _u8L("face not found"); break; }
            da.origin    = GeometryEngine::face_centroid_world(fc);
            da.direction = GeometryEngine::face_normal_world(fc);
            break;
        }
        case AxisType::CylinderCenterline: {
            TopoDS_Face fc = resolve_face(f.axis_body, f.axis_face);
            if (fc.IsNull()) { da.error = _u8L("face not found"); break; }
            GeometryEngine::CylinderFace cyl = GeometryEngine::cylinder_of_face(fc);
            if (!cyl.ok) { da.error = _u8L("face is not a cylinder"); break; }
            da.origin    = cyl.base;
            da.direction = cyl.axis;
            break;
        }
        case AxisType::AlongEdge: {
            Vec3d p0, dir;
            if (!resolve_edge(f.axis_body, f.axis_edge, p0, dir)) {
                da.error = _u8L("edge not found"); break;
            }
            da.origin    = p0;
            da.direction = dir;
            break;
        }
        case AxisType::PlaneIntersection: {
            // Same reference encoding as CadFeature::plane_base, because the GUI fills these
            // two fields from populate_plane_choices() — whose rows are XY/XZ/YZ followed by
            // the datum planes — and stores the row verbatim. Indexing datum_planes[ref]
            // directly, as this did, is off by three: picking XY resolved to datum plane 0 and
            // picking the first datum ran off the end with "plane ref not found", so the
            // PlaneIntersection axis type could not work at all. Two base planes are also a
            // perfectly ordinary way to define an axis (XY x XZ = the X axis), so they must
            // resolve rather than be rejected as out of scope.
            auto base_plane = [&](int ref, Vec3d& origin, Vec3d& normal) -> bool {
                SketchPlane p;
                if      (ref == 0) { p = SketchPlane::XY(); p.origin += modeling_origin; }
                else if (ref == 1) { p = SketchPlane::XZ(); p.origin += modeling_origin; }
                else if (ref == 2) { p = SketchPlane::YZ(); p.origin += modeling_origin; }
                else if (ref >= 3 && ref - 3 < int(datum_planes.size()))
                    p = datum_planes[ref - 3].second;      // datums are already world-space
                else
                    return false;
                origin = p.origin;
                normal = p.normal;
                return true;
            };
            bool ok0 = base_plane(f.axis_plane_a, da.origin, da.direction); // direction reused as normal0
            Vec3d origin1, normal1;
            bool ok1 = base_plane(f.axis_plane_b, origin1, normal1);
            if (!ok0 || !ok1) { da.error = _u8L("plane ref not found"); break; }
            // Direction = cross product of the two plane normals.
            Vec3d dir = da.direction.cross(normal1); // da.direction was normal0
            if (dir.squaredNorm() < 1e-18) {
                da.error = _u8L("planes are parallel (no intersection)"); break;
            }
            dir.normalize();
            // Find a point on the intersection line: closest points between two planes.
            // Project origin of plane A onto the intersection line.
            Vec3d n0 = da.direction;   // normal of plane A (stored temporarily)
            Vec3d n1 = normal1;
            Vec3d p0 = da.origin;
            Vec3d p1 = origin1;
            // Solve for point on line of intersection using vector formula.
            double d0 = n0.dot(p0);
            double d1 = n1.dot(p1);
            double n0n1 = n0.dot(n1);
            double det = 1.0 - n0n1 * n0n1;
            if (std::abs(det) < 1e-18) { da.error = _u8L("planes are parallel (no intersection)"); break; }
            double t0 = (d0 - d1 * n0n1) / det;
            double t1 = (d1 - d0 * n0n1) / det;
            da.origin    = n0 * t0 + n1 * t1;
            da.direction = dir;
            break;
        }
        }
        out.push_back(da);
    }
    return out;
}

CadDocument::DatumCoordSys CadDocument::datum_frame(const std::vector<CadBody>& bodies, const CadFeature& f)
{
    CadDocument::DatumCoordSys ds;
    ds.name = f.name;

    auto resolve_face = [&](int body_idx, int face_idx) -> TopoDS_Face {
        if (face_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size()))
            return TopoDS_Face();
        return GeometryEngine::face_by_index(bodies[body_idx].shape, face_idx);
    };
    auto resolve_edge = [&](int body_idx, int edge_idx,
                             Vec3d& p0, Vec3d& dir) -> bool {
        if (edge_idx < 0 || body_idx < 0 || body_idx >= int(bodies.size()))
            return false;
        TopoDS_Edge e = GeometryEngine::edge_by_index(bodies[body_idx].shape, edge_idx);
        if (e.IsNull()) return false;
        auto pts = GeometryEngine::sample_edge_world(e);
        if (pts.size() < 2) return false;
        p0  = pts.front();
        dir = (pts.back() - pts.front()).normalized();
        return true;
    };

    switch (f.coordsys_type) {
    case CoordSysType::PointWorld: {
        ds.origin = f.coordsys_point;
        ds.x      = Vec3d(1, 0, 0);
        ds.y      = Vec3d(0, 1, 0);
        break;
    }
    case CoordSysType::FaceAndDirection: {
        TopoDS_Face fc = resolve_face(f.coordsys_body, f.coordsys_face);
        Vec3d p0, edge_dir;
        bool have_edge = resolve_edge(f.coordsys_body, f.coordsys_edge, p0, edge_dir);
        if (fc.IsNull()) { ds.error = _u8L("face not found"); break; }
        ds.origin = GeometryEngine::face_centroid_world(fc);
        if (f.coordsys_snap > 0) {   // a chosen strategic point of the face; 0 and -1 are the centroid
            const auto pts = GeometryEngine::face_snap_points(fc);
            if (f.coordsys_snap < int(pts.size())) ds.origin = pts[f.coordsys_snap].p;
        }
        Vec3d Z = GeometryEngine::face_normal_world(fc);
        // Tentative X: an explicit edge reference wins. Failing that, derive X from the
        // face's OWN first usable edge, so the frame rotates with the body. Reading it from
        // coordsys_x_hint — a world constant — meant a face-only connector could not encode
        // spin about its own normal: Z followed the body, X did not, so Fastened and Slider
        // claimed to fix an orientation the frame could not see. The hint survives only as a
        // last resort, for faces that offer no usable direction (a full circular edge has
        // coincident endpoints, and a cylinder's seam projects to nothing in-plane).
        Vec3d X_tent = Vec3d::Zero();
        if (have_edge) {
            X_tent = edge_dir;
        } else {
            for (const TopoDS_Edge& fe : GeometryEngine::edges_of_face(fc)) {
                auto pts = GeometryEngine::sample_edge_world(fe);
                if (pts.size() < 2) continue;
                Vec3d d = pts.back() - pts.front();
                if (d.squaredNorm() < 1e-18) continue;      // closed edge: endpoints coincide
                Vec3d in_plane = d - Z * Z.dot(d);          // drop any out-of-plane component
                if (in_plane.squaredNorm() < 1e-18) continue;
                X_tent = in_plane;
                break;
            }
            if (X_tent.squaredNorm() < 1e-18) X_tent = f.coordsys_x_hint;
        }
        if (X_tent.squaredNorm() < 1e-18) { ds.error = _u8L("zero-length direction"); break; }
        X_tent.normalize();
        // Gram-Schmidt: ensure orthonormal, right-handed frame.
        // Y = Z x X_tent,  X = Y x Z  (this makes X perpendicular to Z, not X_tent)
        Vec3d Y = Z.cross(X_tent);
        if (Y.squaredNorm() < 1e-12) {
            // Edge/hint is parallel to Z -> X is degenerate; fall back to world X/Y orthonormalised.
            Vec3d ref = (std::abs(Z.z()) < 0.9) ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
            Y = Z.cross(ref);
            if (Y.squaredNorm() < 1e-12) Y = Z.cross(Vec3d(0, 1, 0));
        }
        Y.normalize();
        ds.x = Y.cross(Z).normalized();
        ds.y = Y;
        break;
    }
    }
    return ds;
}

std::vector<CadDocument::DatumCoordSys> CadDocument::resolve_datum_coordsys() const
{
    std::vector<DatumCoordSys> out;
    for (const CadFeature& f : features) {
        if (f.type != CadFeatureType::CoordSys || !f.enabled) continue;
        out.push_back(datum_frame(bodies, f));
    }
    return out;
}

} // namespace Slic3r
