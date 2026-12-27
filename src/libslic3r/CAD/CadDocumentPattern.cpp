#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <BRepBuilderAPI_Transform.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <NCollection_List.hxx>
#include <BRepAlgoAPI_BooleanOperation.hxx>
#include <cstdint>
#include <TopExp_Explorer.hxx>
#include <gp_Ax2.hxx>
#include <gp_Vec.hxx>
#include <gp_Trsf.hxx>
#include <gp_Ax1.hxx>
#include <cmath>
#include <math.h>
#include <memory>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdlib>
#include "libslic3r/format.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include "libslic3r/CAD/SketchImport.hpp"
#include <initializer_list>

namespace Slic3r {

// ---------------------------------------------------------------------------

// Sample a sketch entity at parameter t in [0,1]. Handles Line, Arc, BSpline (cubic, 4 poles).
// Falls back to a p0->p1 lerp for any other type. // ponytail: covers the entities a guide
// curve is realistically drawn with; extend if needed.
Vec2d sample_entity_2d(const SketchEntity& e, double t)
{
    t = std::max(0.0, std::min(1.0, t));
    switch (e.type) {
    case SketchEntity::Type::Line:
        return e.p0 + (e.p1 - e.p0) * t;
    case SketchEntity::Type::Arc: {
        double theta = e.start_angle + (e.end_angle - e.start_angle) * t;
        return e.center + e.radius * Vec2d(std::cos(theta), std::sin(theta));
    }
    case SketchEntity::Type::BSpline:
        if (e.ctrl.size() == 4) {
            const double u  = 1.0 - t;
            const double b0 = u * u * u;
            const double b1 = 3.0 * u * u * t;
            const double b2 = 3.0 * u * t * t;
            const double b3 = t * t * t;
            return e.ctrl[0] * b0 + e.ctrl[1] * b1 + e.ctrl[2] * b2 + e.ctrl[3] * b3;
        }
        return e.ctrl.empty() ? e.p0 + (e.p1 - e.p0) * t
                              : e.ctrl.front() + (e.ctrl.back() - e.ctrl.front()) * t;
    default:
        return e.p0 + (e.p1 - e.p0) * t;
    }
}

int CadDocument::add_pattern(bool circular, int count, double spacing, int dir,
                             double angle_deg, int target_body, const std::string& name)
{
    CadFeature f;
    f.type             = CadFeatureType::Pattern;
    f.name             = name;
    f.pattern_circular = circular;
    f.pattern_count    = count;
    f.pattern_spacing  = spacing;
    f.pattern_dir      = dir;
    f.pattern_angle    = angle_deg;
    f.pattern_inclusive = true;
    f.target_body      = target_body;
    // The pattern's plane — its linear axes and the circular pattern's pivot — defaults to the
    // XY plane through the MODELING origin (the bed centre), like every other default plane in
    // the tab. Left at SketchPlane::XY() it pivoted about the bed's corner.
    f.plane            = SketchPlane::XY();
    f.plane.origin    += modeling_origin;
    return append_feature(f);
}

int CadDocument::add_pattern_on_curve(int count, int curve_sketch, int curve_entity,
                                       int target, const std::string& name)
{
    CadFeature f;
    f.type                 = CadFeatureType::Pattern;
    f.name                 = name;
    f.pattern_count        = count;
    f.pattern_curve_sketch = curve_sketch;
    f.pattern_curve_entity = curve_entity;
    f.target_body          = target;
    f.pattern_circular     = false;
    return append_feature(f);
}

// Repeat what earlier features did to a body. The features' effect is measured, not re-run: `removed` is the material the
// first..last listed feature took away (state before minus state after), `added` the material they put on. Each instance moves
// both by a rigid transform; one cut and one fuse then apply them all, so overlapping instances merge instead of fighting.
void CadDocument::apply_feature_pattern(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    // During a recompute the state before THIS feature was just recorded (it is the last entry); in a preview the candidate is not
    // recorded yet and the bodies passed in ARE that state - valid only while the recorded states cover every existing feature.
    const int n_rec = int(m_pre_states.size());
    if (!m_in_replay && n_rec != int(features.size()))
        throw std::runtime_error(_u8L("pattern: rebuild the model first"));
    const int me = m_in_replay ? n_rec - 1 : n_rec;   // this feature's own index
    int a = f.pattern_features.front(), b = a;
    for (int r : f.pattern_features) { a = std::min(a, r); b = std::max(b, r); }
    if (a < 0 || b >= me)
        throw std::runtime_error(_u8L("pattern: it can only repeat features that come before it"));
    auto state_before = [&](int i) -> const std::vector<CadBody>& { return i < n_rec ? m_pre_states[size_t(i)] : bodies; };
    const std::vector<CadBody>& before = state_before(a);
    const std::vector<CadBody>& after  = state_before(b + 1);
    const int t = pick_body(features[a].target_body, int(before.size()));
    if (t < 0 || t >= int(after.size()) || t >= int(bodies.size()) || before.size() != after.size())
        throw std::runtime_error(_u8L("pattern: the repeated features must change one existing body (not create or remove bodies)"));
    const int n1 = std::max(1, f.pattern_count), n2 = std::max(1, f.pattern_count2);
    const bool circ = f.pattern_circular;
    if (n1 > 500 || n2 > 500 || int64_t(n1) * (circ ? 1 : n2) > 500) throw std::runtime_error(_u8L("pattern: at most 500 instances"));

    auto solid_count = [](const TopoDS_Shape& s) { int n = 0; for (TopExp_Explorer e(s, TopAbs_SOLID); e.More(); e.Next()) ++n; return n; };
    auto diff = [&](const TopoDS_Shape& x, const TopoDS_Shape& y) -> TopoDS_Shape {
        BRepAlgoAPI_Cut c(x, y);
        if (!c.IsDone()) throw std::runtime_error(_u8L("pattern: could not measure what the features changed"));
        return solid_count(c.Shape()) > 0 ? c.Shape() : TopoDS_Shape();
    };
    // What to take away and what to put on, per instance. Repeated cuts use their own TOOL solids, not the measured loss: where a tool
    // overlapped material that was already gone (an earlier pattern's hole), the loss is smaller than the tool, and a rotated or
    // shifted copy would then miss material it should remove. Anything else is measured.
    std::vector<TopoDS_Shape> cut_pieces, add_pieces;
    bool all_cuts = true;
    for (int r : f.pattern_features) {
        const CadFeature& rf = features[r];
        all_cuts = all_cuts && (rf.type == CadFeatureType::Extrude || rf.type == CadFeatureType::Revolve) && rf.mode == BooleanMode::Cut;
    }
    if (all_cuts) {
        for (int r : f.pattern_features) {
            CadFeature tool_f = features[r];
            tool_f.mode = BooleanMode::New;   // the same cutter, built as a solid of its own against the body it met
            std::vector<CadBody> tmp = m_pre_states[r];
            const size_t n0 = tmp.size();
            route_feature(tmp, tool_f);
            if (tmp.size() <= n0 || tmp.back().shape.IsNull()) throw std::runtime_error(_u8L("pattern: could not rebuild the cutter of a repeated feature"));
            cut_pieces.push_back(tmp.back().shape);
        }
    } else {
        const TopoDS_Shape removed = diff(before[t].shape, after[t].shape);
        const TopoDS_Shape added   = diff(after[t].shape, before[t].shape);
        if (!removed.IsNull()) cut_pieces.push_back(removed);
        if (!added.IsNull())   add_pieces.push_back(added);
    }
    if (cut_pieces.empty() && add_pieces.empty()) throw std::runtime_error(_u8L("pattern: the repeated features changed nothing"));

    std::vector<gp_Trsf> trsfs;
    auto unit = [](const Vec3d& v) { if (v.norm() < 1e-9) throw std::runtime_error(_u8L("pattern: the direction is zero")); return Vec3d(v.normalized()); };
    if (f.pattern_mirror) {
        const Vec3d nrm = unit(f.pattern_axis);
        gp_Trsf tr;
        tr.SetMirror(gp_Ax2(gp_Pnt(f.pattern_origin.x(), f.pattern_origin.y(), f.pattern_origin.z()), gp_Dir(nrm.x(), nrm.y(), nrm.z())));
        trsfs.push_back(tr);
    } else if (f.pattern_curve_sketch >= 0) {
        if (f.pattern_curve_sketch >= int(features.size()) || features[f.pattern_curve_sketch].type != CadFeatureType::Sketch)
            throw std::runtime_error(_u8L("pattern: the path is not a sketch"));
        const CadFeature& gs = features[f.pattern_curve_sketch];
        if (f.pattern_curve_entity < 0 || f.pattern_curve_entity >= int(gs.entities.size()))
            throw std::runtime_error(_u8L("pattern: the path curve does not exist"));
        const SketchEntity& gc = gs.entities[size_t(f.pattern_curve_entity)];
        // arc length -> point, by a fine polyline over the curve's own parameter
        constexpr int N = 4000;
        std::vector<Vec3d> pts(N + 1);
        std::vector<double> len(N + 1, 0.0);
        for (int i = 0; i <= N; ++i) {
            pts[size_t(i)] = gs.plane.to_world(sample_entity_2d(gc, double(i) / N));
            if (i > 0) len[size_t(i)] = len[size_t(i - 1)] + (pts[size_t(i)] - pts[size_t(i - 1)]).norm();
        }
        if (n1 > 1 && f.pattern_spacing * (n1 - 1) > len[N] * (1 + 1e-6))
            throw std::runtime_error(_u8L("pattern: the path is shorter than the instances need"));
        for (int k = 1; k < n1; ++k) {
            const double s = std::min(f.pattern_spacing * k, len[N]);
            int i = int(std::lower_bound(len.begin(), len.end(), s) - len.begin());
            i = std::clamp(i, 1, N);
            const double u = (len[size_t(i)] - len[size_t(i - 1)]) > 1e-12 ? (s - len[size_t(i - 1)]) / (len[size_t(i)] - len[size_t(i - 1)]) : 0.0;
            const Vec3d d = pts[size_t(i - 1)] + (pts[size_t(i)] - pts[size_t(i - 1)]) * u - pts[0];
            gp_Trsf tr; tr.SetTranslation(gp_Vec(d.x(), d.y(), d.z()));
            trsfs.push_back(tr);
        }
    } else if (circ) {
        const Vec3d ax = unit(f.pattern_axis);
        const gp_Ax1 axis(gp_Pnt(f.pattern_origin.x(), f.pattern_origin.y(), f.pattern_origin.z()), gp_Dir(ax.x(), ax.y(), ax.z()));
        const bool full = std::abs(std::abs(f.pattern_angle) - 360.0) < 1e-9;
        const double div = (!full && n1 > 1) ? double(n1 - 1) : double(n1);
        for (int k = 1; k < n1; ++k) { gp_Trsf tr; tr.SetRotation(axis, (f.pattern_angle * M_PI / 180.0) / div * k); trsfs.push_back(tr); }
    } else {
        const Vec3d d1 = unit(f.pattern_axis), d2 = n2 > 1 ? unit(f.pattern_axis2) : Vec3d(0, 0, 0);
        for (int j = 0; j < n2; ++j)
            for (int i = 0; i < n1; ++i) {
                if (i == 0 && j == 0) continue;
                const Vec3d d = d1 * (i * f.pattern_spacing) + d2 * (j * f.pattern_spacing2);
                gp_Trsf tr; tr.SetTranslation(gp_Vec(d.x(), d.y(), d.z()));
                trsfs.push_back(tr);
            }
    }

    TopoDS_Shape result = bodies[t].shape;
    auto run = [&](bool cut, const std::vector<TopoDS_Shape>& pieces) {
        if (pieces.empty()) return;
        NCollection_List<TopoDS_Shape> args, tools;
        args.Append(result);
        for (const TopoDS_Shape& piece : pieces)
            for (const gp_Trsf& tr : trsfs) tools.Append(BRepBuilderAPI_Transform(piece, tr, true).Shape());
        std::unique_ptr<BRepAlgoAPI_BooleanOperation> op;
        if (cut) op = std::make_unique<BRepAlgoAPI_Cut>(); else op = std::make_unique<BRepAlgoAPI_Fuse>();
        op->SetArguments(args);
        op->SetTools(tools);
        op->Build();
        if (!op->IsDone() || op->HasErrors()) throw std::runtime_error(_u8L("pattern: combining the instances failed"));
        result = op->Shape();
    };
    run(true, cut_pieces);
    run(false, add_pieces);
    if (result.IsNull() || solid_count(result) == 0) throw std::runtime_error(_u8L("pattern: the instances left no solid"));
    bodies[t].shape = result;
}

void CadDocument::apply_pattern(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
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
        return;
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
}

} // namespace Slic3r
