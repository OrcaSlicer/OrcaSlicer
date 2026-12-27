#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include <Eigen/Geometry>
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include <BRepBuilderAPI_Transform.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <gp_Vec.hxx>
#include <gp_Trsf.hxx>
#include <gp_Ax1.hxx>
#include <cmath>
#include <initializer_list>
#include <math.h>
#include <map>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdlib>

namespace Slic3r {

int CadDocument::add_mate(int kind, int cs_a, int cs_b, double offset, double angle_deg, bool flip,
                           const std::string& name)
{
    CadFeature f;
    f.type       = CadFeatureType::Mate;
    f.name       = name;
    f.mate_kind  = kind;
    f.mate_cs_a  = cs_a;
    f.mate_cs_b  = cs_b;
    f.mate_offset = offset;
    f.mate_angle  = angle_deg;
    f.mate_flip   = flip;
    return append_feature(f);
}

bool CadDocument::mate_default_flip(int cs_a, int cs_b) const
{
    auto on_face = [&](int i) {
        return i >= 0 && i < int(features.size()) && features[i].type == CadFeatureType::CoordSys
            && features[i].coordsys_type == CoordSysType::FaceAndDirection && features[i].coordsys_face >= 0;
    };
    return on_face(cs_a) && on_face(cs_b);
}

std::vector<CadDocument::MateOption> CadDocument::mate_options(int cs_a, int cs_b) const
{
    std::vector<MateOption> out(5);
    for (int k = 0; k < 5; ++k) out[k].kind = k;

    auto is_connector = [&](int idx) -> bool {
        return idx >= 0 && idx < int(features.size()) &&
               features[idx].type == CadFeatureType::CoordSys &&
               features[idx].enabled;
    };
    if (!is_connector(cs_a) || !is_connector(cs_b)) {
        const char side = is_connector(cs_a) ? 'B' : 'A';
        const std::string reason = format(_u8L("connector %1% is not a coordinate system"), side);
        for (auto& o : out) { o.viable = false; o.reason = reason; }
        return out;
    }
    if (cs_a == cs_b) {
        for (auto& o : out) { o.viable = false; o.reason = _u8L("a mate needs two different connectors"); }
        return out;
    }

    // B is the connector on the body that MOVES, so B must belong to one; A is the fixed
    // reference and needs no body. Without this every kind was offered on a Point(world)
    // connector and the mate only failed at RECOMPUTE, with "mate_cs_b has no associated body" —
    // one step too late, after the feature already existed in the tree. The same two conditions
    // the apply path throws on are checked here, so the offer and the kernel cannot disagree.
    const int body_b = features[cs_b].coordsys_body;
    if (body_b < 0) {
        for (auto& o : out) {
            o.viable = false;
            o.reason = _u8L("connector B is not attached to a body — a mate moves B's body");
        }
        return out;
    }
    if (body_b >= int(bodies.size()) || bodies[body_b].shape.IsNull()) {
        for (auto& o : out) {
            o.viable = false;
            o.reason = _u8L("connector B's body no longer exists");
        }
        return out;
    }

    const int ka = features[cs_a].coordsys_face_kind;
    const int kb = features[cs_b].coordsys_face_kind;

    // Planar: needs a flat face at both ends.
    const bool plan_bad_a = ka >= 0 && ka != GeomAbs_Plane;
    const bool plan_bad_b = kb >= 0 && kb != GeomAbs_Plane;
    if (plan_bad_a || plan_bad_b) {
        out[1].viable = false;
        if (plan_bad_a && plan_bad_b)
            out[1].reason = _u8L("needs a flat face at both ends — both connectors are on curved faces");
        else
            out[1].reason = format(_u8L("needs a flat face at both ends — connector %1% is on a curved face"),
                                   plan_bad_a ? 'A' : 'B');
    }

    // Revolute and Cylindrical: need a cylindrical face at both ends.
    for (int k : {2, 4}) {
        const bool ax_bad_a = ka >= 0 && ka != GeomAbs_Cylinder;
        const bool ax_bad_b = kb >= 0 && kb != GeomAbs_Cylinder;
        if (!ax_bad_a && !ax_bad_b) continue;
        out[k].viable = false;
        if (ax_bad_a && ax_bad_b)
            out[k].reason = (ka == GeomAbs_Plane && kb == GeomAbs_Plane)
                ? _u8L("needs a cylindrical face at both ends — both connectors are on flat faces")
                : _u8L("needs a cylindrical face at both ends — both connectors are on non-cylindrical faces");
        else
            out[k].reason = format((ax_bad_a ? ka : kb) == GeomAbs_Plane
                                       ? _u8L("needs a cylindrical face at both ends — connector %1% is on a flat face")
                                       : _u8L("needs a cylindrical face at both ends — connector %1% is on a curved face"),
                                   ax_bad_a ? 'A' : 'B');
    }

    return out;
}

void CadDocument::detect_mate_conflicts()
{
    mate_conflicts.clear();

    const int n = int(features.size());
    std::map<int, int> first_driver; // body -> feature index of first mate that drives it
    std::map<int, std::vector<int>> graph; // dst -> list of src (body indices)

    for (int fi = 0; fi < n; ++fi) {
        const CadFeature& f = features[fi];
        if (f.type != CadFeatureType::Mate || !f.enabled) continue;

        if (f.mate_cs_a < 0 || f.mate_cs_a >= n) continue;
        if (f.mate_cs_b < 0 || f.mate_cs_b >= n) continue;
        const CadFeature& fa = features[f.mate_cs_a];
        const CadFeature& fb = features[f.mate_cs_b];
        if (fa.type != CadFeatureType::CoordSys || !fa.enabled) continue;
        if (fb.type != CadFeatureType::CoordSys || !fb.enabled) continue;

        const int src = fa.coordsys_body;
        const int dst = fb.coordsys_body;
        if (dst < 0) continue; // apply_mate already reports this one

        // (a) duplicate target: a second mate driving the same body
        auto it = first_driver.find(dst);
        if (it != first_driver.end()) {
            int first_fi = it->second;
            std::string first_name = features[first_fi].name.empty() ? _u8L("Mate") : features[first_fi].name;
            std::string this_name = f.name.empty() ? _u8L("Mate") : f.name;
            mate_conflicts.push_back({fi,
                format(_u8L("Body %1% is already positioned by \"%2%\" (feature %3%), so \"%4%\" overrides it"),
                       dst + 1, first_name, first_fi + 1, this_name)});
        } else {
            first_driver[dst] = fi;
        }

        // (b) self-mate or cycle detection
        if (src >= 0 && dst >= 0) {
            if (src == dst) {
                mate_conflicts.push_back({fi,
                    format(_u8L("This mate positions Body %1% against itself"), dst + 1)});
            } else {
                graph[dst].push_back(src);
            }
        }
    }

    // DFS cycle detection on the graph built above.
    // ponytail: iterative DFS avoids recursion depth issues on long chains.
    // Colour: 0 = unvisited, 1 = in-progress (grey), 2 = done (black).
    std::map<int, int> colour;
    struct Frame { int node; size_t next; };
    std::vector<Frame> stack;

    for (const auto& [start, _] : graph) {
        if (colour[start] == 2) continue;
        stack.clear();
        stack.push_back({start, 0});
        colour[start] = 1;
        while (!stack.empty()) {
            Frame& top = stack.back();
            auto git = graph.find(top.node);
            if (git == graph.end() || top.next >= git->second.size()) {
                colour[top.node] = 2;
                stack.pop_back();
                continue;
            }
            int child = git->second[top.next++];
            if (colour[child] == 1) {
                // Back edge found — find the mate whose (dst==top.node, src==child).
                for (int fi = 0; fi < n; ++fi) {
                    const CadFeature& f = features[fi];
                    if (f.type != CadFeatureType::Mate || !f.enabled) continue;
                    if (f.mate_cs_a < 0 || f.mate_cs_a >= n) continue;
                    if (f.mate_cs_b < 0 || f.mate_cs_b >= n) continue;
                    const CadFeature& fa2 = features[f.mate_cs_a];
                    const CadFeature& fb2 = features[f.mate_cs_b];
                    if (fa2.type != CadFeatureType::CoordSys || !fa2.enabled) continue;
                    if (fb2.type != CadFeatureType::CoordSys || !fb2.enabled) continue;
                    int sd = fb2.coordsys_body;
                    int ss = fa2.coordsys_body;
                    if (sd == top.node && ss == child) {
                        mate_conflicts.push_back({fi,
                            // Worded for ANY cycle length: "leads back" is true transitively,
                            // where "depends back on" would be a lie for a 3+ body chain.
                            format(_u8L("Mate chain is circular: Body %1% depends on Body %2%, which leads "
                                        "back to Body %1% — the result depends on feature order"),
                                   top.node + 1, child + 1)});
                        break;
                    }
                }
                continue;
            }
            if (colour[child] == 0) {
                colour[child] = 1;
                stack.push_back({child, 0});
            }
        }
    }

    // Deliberately NOT in scope: computing the numeric disagreement between two mates
    // ("Mate3 puts it at X=10, Mate7 at X=15"). That needs speculative per-mate evaluation.
}

void CadDocument::apply_mate(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    const int nc = int(features.size());
    if (f.mate_cs_a < 0 || f.mate_cs_a >= nc)
        throw std::runtime_error("mate: mate_cs_a out of range");
    if (f.mate_cs_b < 0 || f.mate_cs_b >= nc)
        throw std::runtime_error("mate: mate_cs_b out of range");

    const CadFeature& fa = features[f.mate_cs_a];
    const CadFeature& fb = features[f.mate_cs_b];
    if (fa.type != CadFeatureType::CoordSys || !fa.enabled)
        throw std::runtime_error("mate: mate_cs_a is not a valid CoordSys feature");
    if (fb.type != CadFeatureType::CoordSys || !fb.enabled)
        throw std::runtime_error("mate: mate_cs_b is not a valid CoordSys feature");

    CadDocument::DatumCoordSys A = datum_frame(bodies, fa);
    CadDocument::DatumCoordSys B = datum_frame(bodies, fb);
    if (!A.error.empty()) throw std::runtime_error(format(_u8L("mate: %1%"), A.error));
    if (!B.error.empty()) throw std::runtime_error(format(_u8L("mate: %1%"), B.error));

    const int tgt_body = fb.coordsys_body;
    if (tgt_body < 0)
        throw std::runtime_error("mate: mate_cs_b has no associated body");
    if (tgt_body >= int(bodies.size()) || bodies[tgt_body].shape.IsNull())
        throw std::runtime_error("mate: target body out of range or null");

    Vec3d xA(A.x), yA(A.y), oA(A.origin);
    Vec3d zA = xA.cross(yA).normalized();
    Vec3d xB(B.x), yB(B.y), oB(B.origin);
    Vec3d zB = xB.cross(yB).normalized();

    auto make_4x4 = [&](const Vec3d& x, const Vec3d& y, const Vec3d& z, const Vec3d& o) {
        gp_Trsf T;
        T.SetValues(x.x(), y.x(), z.x(), o.x(),
                    x.y(), y.y(), z.y(), o.y(),
                    x.z(), y.z(), z.z(), o.z());
        return T;
    };
    gp_Trsf M_A = make_4x4(xA, yA, zA, oA);
    gp_Trsf M_B = make_4x4(xB, yB, zB, oB);

    gp_Trsf F;
    if (f.mate_flip) {
        // Rx(pi): flip y→-y, z→-z
        F.SetValues(1,  0,  0, 0,
                    0, -1,  0, 0,
                    0,  0, -1, 0);
    }

    if (f.mate_kind < 0 || f.mate_kind > 4)
        throw std::runtime_error("mate: unknown mate type " + std::to_string(f.mate_kind));
    gp_Trsf T;
    if (f.mate_kind == 0) {
        // Fastened: T = M_A * Rz(mate_angle) * Tz(mate_offset) * F * M_B^-1
        gp_Trsf Rz;
        Rz.SetRotation(gp_Ax1(gp_Pnt(0,0,0), gp_Dir(0,0,1)), f.mate_angle * M_PI / 180.0);
        gp_Trsf Tz;
        Tz.SetTranslation(gp_Vec(0, 0, f.mate_offset));
        gp_Trsf M_B_inv = M_B.Inverted();
        T = M_A * Rz * Tz * F * M_B_inv;
    } else {
        Vec3d z_target = f.mate_flip ? -zA : zA;

        // Minimum-rotation helper: compute R that rotates zB onto z_target
        // about an axis through oB. Reused by Planar / Revolute / Cylindrical.
        auto make_z_align = [&](const Vec3d& zsrc, const Vec3d& zdst) -> gp_Trsf {
            double ddot = zsrc.dot(zdst);
            Vec3d rot_axis;
            double rot_angle = 0;
            if (ddot <= -0.9999) {
                Vec3d ref = (std::abs(zsrc.z()) < 0.9) ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
                rot_axis = zsrc.cross(ref).normalized();
                rot_angle = M_PI;
            } else {
                rot_axis = zsrc.cross(zdst);
                if (rot_axis.squaredNorm() > 1e-18) {
                    rot_axis.normalize();
                    rot_angle = std::acos(std::max(-1.0, std::min(1.0, ddot)));
                }
            }
            gp_Trsf R;
            if (rot_angle > 1e-12) {
                R.SetRotation(gp_Ax1(gp_Pnt(oB.x(), oB.y(), oB.z()),
                                     gp_Dir(rot_axis.x(), rot_axis.y(), rot_axis.z())),
                              rot_angle);
            }
            return R;
        };

        if (f.mate_kind == 1 || f.mate_kind == 2 || f.mate_kind == 4) {
            // Planar (1) / Revolute (2) / Cylindrical (4):
            // all share the same minimum-rotation z-alignment.
            gp_Trsf R_align = make_z_align(zB, z_target);

            gp_Trsf Rz_about_target;
            if (std::abs(f.mate_angle) > 1e-12) {
                Rz_about_target.SetRotation(
                    gp_Ax1(gp_Pnt(oB.x(), oB.y(), oB.z()),
                           gp_Dir(z_target.x(), z_target.y(), z_target.z())),
                    f.mate_angle * M_PI / 180.0);
            }
            gp_Trsf R = Rz_about_target * R_align;

            // Translation: depends on which DOFs are constrained
            Vec3d trans;
            if (f.mate_kind == 1) {
                // Planar: normal distance becomes mate_offset
                double d = (oB - oA).dot(zA);
                trans = zA * (f.mate_offset - d);
            } else if (f.mate_kind == 2) {
                // Revolute: full position on the axis line
                trans = (oA + zA * f.mate_offset) - oB;
            } else {
                // Cylindrical (4): fix perpendicular, preserve axial
                double axial = (oB - oA).dot(zA);
                trans = (oA + zA * (axial + f.mate_offset)) - oB;
            }

            T.SetValues(1, 0, 0, trans.x(),
                        0, 1, 0, trans.y(),
                        0, 0, 1, trans.z());
            T = T * R;
        } else {
            // Slider (mate_kind == 3): full orientation alignment,
            // fix perpendicular position, preserve axial translation.
            Vec3d x_target = xA;
            Vec3d y_target = f.mate_flip ? -yA : yA;

            // R = target * B^T  (both bases orthonormal)
            double r11 = x_target.x() * xB.x() + y_target.x() * yB.x() + z_target.x() * zB.x();
            double r12 = x_target.x() * xB.y() + y_target.x() * yB.y() + z_target.x() * zB.y();
            double r13 = x_target.x() * xB.z() + y_target.x() * yB.z() + z_target.x() * zB.z();
            double r21 = x_target.y() * xB.x() + y_target.y() * yB.x() + z_target.y() * zB.x();
            double r22 = x_target.y() * xB.y() + y_target.y() * yB.y() + z_target.y() * zB.y();
            double r23 = x_target.y() * xB.z() + y_target.y() * yB.z() + z_target.y() * zB.z();
            double r31 = x_target.z() * xB.x() + y_target.z() * yB.x() + z_target.z() * zB.x();
            double r32 = x_target.z() * xB.y() + y_target.z() * yB.y() + z_target.z() * zB.y();
            double r33 = x_target.z() * xB.z() + y_target.z() * yB.z() + z_target.z() * zB.z();

            // Build rotation about oB: R_full * p = R * (p - oB) + oB
            double tx = oB.x() - (r11 * oB.x() + r12 * oB.y() + r13 * oB.z());
            double ty = oB.y() - (r21 * oB.x() + r22 * oB.y() + r23 * oB.z());
            double tz = oB.z() - (r31 * oB.x() + r32 * oB.y() + r33 * oB.z());
            gp_Trsf R_full;
            R_full.SetValues(r11, r12, r13, tx,
                             r21, r22, r23, ty,
                             r31, r32, r33, tz);

            double axial = (oB - oA).dot(zA);
            Vec3d trans = (oA + zA * (axial + f.mate_offset)) - oB;

            T.SetValues(1, 0, 0, trans.x(),
                        0, 1, 0, trans.y(),
                        0, 0, 1, trans.z());
            T = T * R_full;
        }
    }

    BRepBuilderAPI_Transform xform(bodies[tgt_body].shape, T, true /*copy*/);
    if (!xform.IsDone()) throw std::runtime_error(_u8L("mate: transform failed"));
    bodies[tgt_body].shape = xform.Shape();
    m_rigid_log.emplace_back(tgt_body, T);
}

} // namespace Slic3r
