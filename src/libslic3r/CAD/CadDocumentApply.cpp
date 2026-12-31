#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include "libslic3r/CAD/SketchImport.hpp"
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp_Explorer.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <cmath>
#include <initializer_list>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdlib>
#include <utility>

namespace Slic3r {

// A feature's body index: -1 means "the last body", anything else must exist. An index past
// the end is refused rather than taken as the last body, so a feature whose body has gone away
// does not go on to work on a different one.
int pick_body(int ref, int nb)
{
    if (ref == -1) return nb - 1;
    if (ref < 0 || ref >= nb)
        throw std::runtime_error(format(_u8L("a feature works on body %1%, which does not exist at that point in the history"),
                                        ref + 1));
    return ref;
}

int solid_count(const TopoDS_Shape& s)
{
    int n = 0;
    if (s.IsNull()) return 0;
    for (TopExp_Explorer ex(s, TopAbs_SOLID); ex.More(); ex.Next()) ++n;
    return n;
}

void CadDocument::apply_feature(TopoDS_Shape& result, bool& have_body,
                                const TopoDS_Shape& context, const CadFeature& f) const
{
    CAD_EVERY_FEATURE_TYPE_BEGIN
    switch (f.type) {
    case CadFeatureType::SmRule:
        return;   // sets the rule; bind_sheet_rules has already copied it into the features that use it
    case CadFeatureType::SmBase: {
        CadFeature e = f;   // a base flange is an extrude of the profile by the rule thickness
        e.type = CadFeatureType::Extrude; e.mode = BooleanMode::New; e.distance = f.sm_thickness;
        apply_feature(result, have_body, context, e);
        return;
    }
    case CadFeatureType::SmEdgeFlange: apply_sm_edge_flange(result, have_body, f); break;
    case CadFeatureType::SmContourFlange: apply_sm_contour_flange(result, have_body, f); break;
    case CadFeatureType::SmHem: apply_sm_hem(result, have_body, f); break;
    case CadFeatureType::SmUnfold:
    case CadFeatureType::SmRefold:
        throw std::runtime_error(_u8L("unfold / refold are not available yet"));
    case CadFeatureType::Sketch:
        return; // sketches carry no solid; consumed by an extrude
    case CadFeatureType::Project:
        return; // edges-to-sketch: consumed downstream, no solid body
    case CadFeatureType::Helix:
        return; // helical curve; consumed by Sweep as a path (like Sketch)
    case CadFeatureType::Sketch3D:
        return; // free 3D curve; consumed by Sweep as a path
    case CadFeatureType::Boolean:
        return; // body-body boolean is handled in route_feature/apply_boolean, never here
    case CadFeatureType::Import:
        // Imported B-rep (STEP): rigid data carried on the feature, not built from
        // parameters — adopt it as the new body (New-path: result starts empty).
        result    = f.imported_solid;
        have_body = !result.IsNull();
        return;
    case CadFeatureType::Extrude: apply_extrude(result, have_body, context, f); break;
    case CadFeatureType::Revolve: apply_revolve(result, have_body, f); break;
    case CadFeatureType::SurfaceExtrude: apply_surface_extrude(result, have_body, f); break;
    case CadFeatureType::SurfaceRevolve: apply_surface_revolve(result, have_body, f); break;
    case CadFeatureType::SurfaceLoft: apply_surface_loft(result, have_body, context, f); break;
    case CadFeatureType::SurfaceFill: apply_surface_fill(result, have_body, f); break;
    case CadFeatureType::Sweep: apply_sweep(result, have_body, context, f); break;
    case CadFeatureType::Loft: apply_loft(result, have_body, context, f); break;
    case CadFeatureType::Pattern: apply_pattern(result, have_body, f); break;
    case CadFeatureType::Rib: apply_rib(result, have_body, f); break;
    case CadFeatureType::Fillet: apply_fillet(result, have_body, f); break;
    case CadFeatureType::Chamfer: apply_chamfer(result, have_body, f); break;
    case CadFeatureType::Hole: apply_hole(result, have_body, f); break;
    case CadFeatureType::Thread: apply_thread(result, have_body, f); break;
    case CadFeatureType::Shell: apply_shell(result, have_body, f); break;
    case CadFeatureType::Draft: apply_draft(result, have_body, f); break;
    case CadFeatureType::WallPattern: apply_wall_pattern(result, have_body, f); break;
    case CadFeatureType::DeleteFace: apply_delete_face(result, have_body, f); break;
    case CadFeatureType::Plane: case CadFeatureType::Cut: case CadFeatureType::Mirror: case CadFeatureType::Axis:
    case CadFeatureType::CoordSys: case CadFeatureType::Transform: case CadFeatureType::Thicken: case CadFeatureType::ThickenSurface:
    case CadFeatureType::SurfaceOffset: case CadFeatureType::Mate:
        return;   // body-level features: route_feature() builds them, or they have no solid
    }
    CAD_EVERY_FEATURE_TYPE_END
}

// Volume of a shape, 0 for anything that isn't a solid we can measure. Used to catch a
// subtraction that removed nothing (daf).
static double solid_volume(const TopoDS_Shape& s)
{
    if (s.IsNull()) return 0.0;
    GProp_GProps props;
    BRepGProp::VolumeProperties(s, props);
    return std::abs(props.Mass());
}

void CadDocument::route_feature(std::vector<CadBody>& bodies, const CadFeature& f) const
{
    if (f.type == CadFeatureType::Plane)   return;   // datum plane: not part of the body pipeline
    if (f.type == CadFeatureType::Axis)    return;   // datum axis
    if (f.type == CadFeatureType::CoordSys) return; // datum coordinate system
    if (f.type == CadFeatureType::Helix)   return;   // helical curve; consumed by Sweep
    if (f.type == CadFeatureType::Sketch3D) return;  // free 3D curve; consumed by Sweep
    if (f.type == CadFeatureType::Boolean) { apply_boolean(bodies, f); return; }   // body-body op
    if (f.type == CadFeatureType::Cut)     { apply_cut(bodies, f);     return; }   // plane-split body
    if (f.type == CadFeatureType::Mirror)  { apply_mirror(bodies, f);  return; }   // mirror body about plane
    if (f.type == CadFeatureType::Pattern && !f.pattern_features.empty()) { apply_feature_pattern(bodies, f); return; }
    if (f.type == CadFeatureType::Transform) { apply_transform(bodies, f); return; }   // move/rotate body
    if (f.type == CadFeatureType::Mate)     { apply_mate(bodies, f);     return; }   // assembly mate
    if (f.type == CadFeatureType::Thicken) { apply_thicken(bodies, f); return; }   // face -> plate
    if (f.type == CadFeatureType::ThickenSurface) { apply_thicken_surface(bodies, f); return; }
    if (f.type == CadFeatureType::SurfaceOffset) { apply_surface_offset(bodies, f); return; }
    if (f.type == CadFeatureType::Project) return;   // sketch-like: consumed downstream, no body
    if (f.type == CadFeatureType::SmRule)  return;   // rule: no geometry of its own
    // Resolve the target body: explicit target_body when valid, else the last body.
    const int t = pick_body(f.target_body, int(bodies.size()));
    const TopoDS_Shape context = (t >= 0) ? bodies[t].shape : TopoDS_Shape();
    if (f.type == CadFeatureType::SmUnfold || f.type == CadFeatureType::SmRefold) {
        apply_sm_fold(bodies, f, t);
        return;
    }
    // A New extrude (or the very first solid feature) starts a fresh body; everything else
    // mutates the target body in place.
    const bool starts_new = bodies.empty()
        || f.type == CadFeatureType::Import   // an imported solid is always its own base body
        || f.type == CadFeatureType::SurfaceExtrude || f.type == CadFeatureType::SurfaceRevolve
        || f.type == CadFeatureType::ThickenSurface || f.type == CadFeatureType::SurfaceOffset
        || f.type == CadFeatureType::SurfaceLoft || f.type == CadFeatureType::SurfaceFill
        || f.type == CadFeatureType::SmBase || f.type == CadFeatureType::SmContourFlange
        || ((f.type == CadFeatureType::Extrude || f.type == CadFeatureType::Revolve
             || f.type == CadFeatureType::Sweep || f.type == CadFeatureType::Loft)
            && f.mode == BooleanMode::New);

    if (starts_new) {
        TopoDS_Shape result;            // empty -> apply_feature fills it (New path)
        bool have_body = false;
        apply_feature(result, have_body, context, f);
        if (have_body && !result.IsNull())
            bodies.push_back({ result, f.name.empty() ? _u8L("Body") : f.name });
    } else {
        if (t < 0) throw std::runtime_error(_u8L("feature needs a body"));
        TopoDS_Shape result = bodies[t].shape;   // shallow handle; apply_feature mutates it
        bool have_body = true;
        // A subtraction whose tool misses the target is a legal boolean that removes nothing, so
        // OCCT reports IsDone() and the feature lands in the recipe reporting success. A caller —
        // an agent especially — then has no signal at all that the hole it asked for was never
        // drilled: same body, same volume, ok:true. Measure the volume across the op and refuse
        // the no-op. Only for removals: every other feature type may legitimately leave the volume
        // alone (a Transform certainly does). daf.
        const bool removes = f.type == CadFeatureType::Hole
                          || f.type == CadFeatureType::Thread
                          || ((f.type == CadFeatureType::Extrude || f.type == CadFeatureType::Revolve
                               || f.type == CadFeatureType::Sweep  || f.type == CadFeatureType::Loft)
                              && f.mode == BooleanMode::Cut);
        const double before = removes ? solid_volume(result) : 0.0;
        try {
            apply_feature(result, have_body, context, f);
        } catch (const CombineFailed& cf) {
            // The mode could not be honoured. Keep the user's shape as a NEW body, and say why:
            // a failed combine must never silently lose the profile they just built.
            bodies.push_back({ cf.tool, f.name.empty() ? _u8L("Body") : f.name });
            m_pending_warnings.push_back(format(_u8L("%1% — made a new body instead"), cf.what()));
            return;
        }
        if (removes && before > 0.0) {
            const double after = solid_volume(result);
            // Relative tolerance: a cut that shaves a numerically invisible sliver is a miss too,
            // and an absolute epsilon would be wrong across the mm-to-metre range of real parts.
            if (after >= before - 1e-9 * std::max(1.0, before))
                throw std::runtime_error(
                    f.type == CadFeatureType::Hole ?
                        _u8L("hole removed no material — the tool does not intersect the target body"
                             " (coordinates are in the sketch plane's frame, not world)") :
                    f.type == CadFeatureType::Thread ?
                        _u8L("thread removed no material — the tool does not intersect the target body"
                             " (coordinates are in the sketch plane's frame, not world)") :
                        _u8L("cut removed no material — the tool does not intersect the target body"
                             " (coordinates are in the sketch plane's frame, not world)"));
        }
        // A removal that cuts the body in two leaves a compound of two solids. Keep them as separate bodies, as the
        // other CAD packages do ("result: multiple bodies"); the first stays in place, the rest follow it.
        if (removes) {
            std::vector<TopoDS_Shape> solids;
            for (TopExp_Explorer ex(result, TopAbs_SOLID); ex.More(); ex.Next()) solids.push_back(ex.Current());
            if (solids.size() > 1) {
                const std::string base = bodies[t].name;
                bodies[t].shape = solids[0];
                for (size_t k = 1; k < solids.size(); ++k)
                    bodies.push_back({ solids[k], base + " " + std::to_string(k + 1) });
                return;
            }
        }
        bodies[t].shape = result;
    }
}


// An extrude repeats an earlier one when it is of a sketch of the earlier one's, or of one that repeats it (a box made again
// in one call draws a new sketch each time), and does the same: the same operation on the same body, or a join to the body
// the earlier one made.
bool repeats_extrude(const CadDocument& doc, int a, int b)
{
    const CadFeature& f = doc.features[size_t(a)];
    const CadFeature& n = doc.features[size_t(b)];
    const auto sketch_of = [&doc](const CadFeature& e) -> const CadFeature* {
        if (e.sketch_ref < 0 || e.sketch_ref >= int(doc.features.size())) return nullptr;
        const CadFeature& s = doc.features[size_t(e.sketch_ref)];
        return s.type == CadFeatureType::Sketch ? &s : nullptr;
    };
    const CadFeature* fs = sketch_of(f);
    const CadFeature* ns = sketch_of(n);
    if (fs == nullptr || ns == nullptr) return false;
    if (f.sketch_ref != n.sketch_ref && !repeats_sketch(*fs, *ns)) return false;
    if (f.mode == n.mode && f.target_body == n.target_body) return true;
    return f.mode == BooleanMode::New && n.mode == BooleanMode::Add && n.target_body >= 0 && n.target_body < int(doc.bodies.size()) &&
           doc.bodies[size_t(n.target_body)].source_feature == a;
}

} // namespace Slic3r
