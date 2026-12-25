#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include <TopoDS_Shape.hxx>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>
#include <Eigen/Core>
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include "libslic3r/CAD/SketchImport.hpp"
#include <TopoDS_Edge.hxx>

namespace Slic3r {

static bool is_sheet_feature(CadFeatureType t)
{
    return t == CadFeatureType::SmBase || t == CadFeatureType::SmEdgeFlange || t == CadFeatureType::SmContourFlange
        || t == CadFeatureType::SmHem || t == CadFeatureType::SmUnfold || t == CadFeatureType::SmRefold;
}

SheetMetal::Rule sheet_rule_of(const CadFeature& f)
{
    SheetMetal::Rule r;
    r.t = f.sm_thickness; r.r = f.sm_radius; r.k = f.sm_k; r.gap = f.sm_gap;
    return r;
}

// The ranges design_sheet_rule takes, checked again here because a value bound to an expression arrives unchecked.
static void check_sheet_rule(const CadFeature& f)
{
    const auto within = [&](const char* field, double v, double lo, double hi) {
        if (!(v >= lo && v <= hi))
            throw std::runtime_error(format(_u8L("\"%1%\": %2% must be between %3% and %4%"), f.name, field, lo, hi));
    };
    within("sm_thickness", f.sm_thickness, 0.001, 1000);
    within("sm_k", f.sm_k, 0, 1);
    within("sm_gap", f.sm_gap, 0, 100);
    // Left unbound, a radius of 0 or less means "equal to the thickness"; an expression has to give a real radius.
    if (f.expr.count("sm_radius") || f.sm_radius > 0) within("sm_radius", f.sm_radius, 0.001, 1000);
}

void CadDocument::bind_sheet_rules()
{
    CadFeature rule;   // defaults = the "Steel (mm)" rule
    for (CadFeature& f : features) {
        if (f.type == CadFeatureType::SmRule) {
            if (f.enabled) { check_sheet_rule(f); rule = f; }
            continue;
        }
        if (!is_sheet_feature(f.type)) continue;
        f.sm_thickness = rule.sm_thickness; f.sm_radius = rule.sm_radius; f.sm_k = rule.sm_k; f.sm_gap = rule.sm_gap;
    }
}

static void sheet_defaults(const std::vector<CadFeature>& features, CadFeature& f)
{
    for (size_t i = features.size(); i-- > 0;)
        if (features[i].type == CadFeatureType::SmRule && features[i].enabled) {
            f.sm_thickness = features[i].sm_thickness; f.sm_radius = features[i].sm_radius;
            f.sm_k = features[i].sm_k; f.sm_gap = features[i].sm_gap;
            return;
        }
}

int CadDocument::add_sm_rule(double thickness, double bend_radius, double k_factor, double hem_gap, const std::string& name)
{
    CadFeature f;
    f.type = CadFeatureType::SmRule; f.name = name;
    f.sm_thickness = thickness; f.sm_radius = bend_radius; f.sm_k = k_factor; f.sm_gap = hem_gap;
    return append_feature(f);
}

int CadDocument::add_sm_base(int sketch_ref, bool flip, const std::string& name)
{
    CadFeature f;
    f.type = CadFeatureType::SmBase; f.name = name; f.sketch_ref = sketch_ref; f.flip = flip; f.mode = BooleanMode::New;
    sheet_defaults(features, f);
    return append_feature(f);
}

int CadDocument::add_sm_edge_flange(const std::vector<int>& edges, double height, double angle_deg, bool flip, const std::string& name)
{
    CadFeature f;
    f.type = CadFeatureType::SmEdgeFlange; f.name = name; f.dressup_edges = edges; f.distance = height; f.sm_angle = angle_deg; f.flip = flip;
    sheet_defaults(features, f);
    return append_feature(f);
}

int CadDocument::add_sm_contour_flange(int sketch_ref, double width, bool flip, const std::string& name)
{
    CadFeature f;
    f.type = CadFeatureType::SmContourFlange; f.name = name; f.sketch_ref = sketch_ref; f.distance = width; f.flip = flip; f.mode = BooleanMode::New;
    sheet_defaults(features, f);
    return append_feature(f);
}

int CadDocument::add_sm_hem(int edge, double length, const std::string& name)
{
    CadFeature f;
    f.type = CadFeatureType::SmHem; f.name = name; f.dressup_edges = { edge }; f.distance = length;
    sheet_defaults(features, f);
    return append_feature(f);
}

int CadDocument::add_sm_unfold(const std::string& name)
{
    CadFeature f;
    f.type = CadFeatureType::SmUnfold; f.name = name;
    sheet_defaults(features, f);
    return append_feature(f);
}

int CadDocument::add_sm_refold(int unfold_feature, const std::string& name)
{
    CadFeature f;
    f.type = CadFeatureType::SmRefold; f.name = name; f.sm_ref = unfold_feature;
    sheet_defaults(features, f);
    return append_feature(f);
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

void CadDocument::apply_sm_edge_flange(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
    if (!have_body) throw std::runtime_error(_u8L("a flange needs a sheet body"));
    std::vector<TopoDS_Edge> es;
    for (int id : f.dressup_edge_ids()) {
        TopoDS_Edge e = GeometryEngine::edge_by_index(result, id);
        if (e.IsNull()) throw std::runtime_error(_u8L("flange: invalid edge id"));
        es.push_back(e);
    }
    result = SheetMetal::edge_flanges(result, es, sheet_rule_of(f), f.distance, f.sm_angle, f.flip);
}

void CadDocument::apply_sm_contour_flange(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
    if (f.sketch_ref < 0 || f.sketch_ref >= int(features.size()) || features[f.sketch_ref].type != CadFeatureType::Sketch)
        throw std::runtime_error(_u8L("contour flange needs a sketch"));
    const CadFeature& sk = feature_ref(features, f.sketch_ref);
    result = SheetMetal::contour_flange(sketch_line_chain(sk), sk.plane.normal, f.distance, sheet_rule_of(f), f.flip);
    have_body = true;
}

void CadDocument::apply_sm_hem(TopoDS_Shape& result, bool& have_body, const CadFeature& f) const
{
    if (!have_body) throw std::runtime_error(_u8L("a hem needs a sheet body"));
    const std::vector<int> ids = f.dressup_edge_ids();
    const TopoDS_Edge e = ids.empty() ? TopoDS_Edge() : GeometryEngine::edge_by_index(result, ids[0]);
    if (e.IsNull()) throw std::runtime_error(_u8L("hem: invalid edge id"));
    result = SheetMetal::flat_hem(result, e, sheet_rule_of(f), f.distance);
}

void CadDocument::apply_sm_fold(std::vector<CadBody>& bodies, const CadFeature& f, int t) const
{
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
}

} // namespace Slic3r
