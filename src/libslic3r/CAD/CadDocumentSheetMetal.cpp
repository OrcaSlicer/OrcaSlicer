#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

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

} // namespace Slic3r
