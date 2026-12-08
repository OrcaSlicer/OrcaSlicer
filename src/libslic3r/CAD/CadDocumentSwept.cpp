#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <string>
#include <vector>

namespace Slic3r {

int CadDocument::add_extrude(int sketch_ref, double distance, bool symmetric,
                             BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type       = CadFeatureType::Extrude;
    f.name       = name;
    f.sketch_ref = sketch_ref;
    f.distance   = distance;
    f.symmetric  = symmetric;
    f.mode       = mode;
    return append_feature(f);
}

int CadDocument::add_extrude_entities(const std::vector<SketchEntity>& entities,
                                      const SketchPlane& plane, double distance,
                                      bool symmetric, BooleanMode mode, const std::string& name)
{
    // Self-contained extrude of a single loop: the entity subset lives on the feature
    // itself (sketch_ref = -1), so build_sketch_wire(f) uses f.entities directly. The
    // source sketch stays a separate feature, so its other loops remain selectable.
    CadFeature f;
    f.type       = CadFeatureType::Extrude;
    f.name       = name;
    f.sketch_ref = -1;
    f.entities   = entities;
    f.plane      = plane;
    f.distance   = distance;
    f.symmetric  = symmetric;
    f.mode       = mode;
    return append_feature(f);
}

int CadDocument::add_extrude_face(int src_face, double distance, bool symmetric,
                                  BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type             = CadFeatureType::Extrude;
    f.name             = name;
    f.sketch_ref       = -1;
    f.extrude_src_face = src_face;
    f.distance         = distance;
    f.symmetric        = symmetric;
    f.mode             = mode;
    return append_feature(f);
}

int CadDocument::add_revolve(int sketch_ref, double angle, int axis, bool flip,
                             BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type          = CadFeatureType::Revolve;
    f.name          = name;
    f.sketch_ref    = sketch_ref;
    f.revolve_angle = angle;
    f.revolve_axis  = axis;
    f.flip          = flip;
    f.mode          = mode;
    return append_feature(f);
}

int CadDocument::add_revolve_entities(const std::vector<SketchEntity>& entities,
                                      const SketchPlane& plane, double angle, int axis,
                                      bool flip, BooleanMode mode, const std::string& name)
{
    CadFeature f;
    f.type          = CadFeatureType::Revolve;
    f.name          = name;
    f.sketch_ref    = -1;
    f.entities      = entities;
    f.plane         = plane;
    f.revolve_angle = angle;
    f.revolve_axis  = axis;
    f.flip          = flip;
    f.mode          = mode;
    return append_feature(f);
}

int CadDocument::add_sweep(int profile_sketch_ref, int path_sketch_ref, BooleanMode mode,
                           const std::string& name)
{
    CadFeature f;
    f.type           = CadFeatureType::Sweep;
    f.name           = name;
    f.sketch_ref     = profile_sketch_ref;
    f.sweep_path_ref = path_sketch_ref;
    f.mode           = mode;
    return append_feature(f);
}

int CadDocument::add_loft(const std::vector<int>& profile_refs, bool ruled, BooleanMode mode,
                          const std::string& name)
{
    CadFeature f;
    f.type              = CadFeatureType::Loft;
    f.name              = name;
    f.loft_profile_refs = profile_refs;
    f.loft_ruled        = ruled;
    f.mode              = mode;
    return append_feature(f);
}

} // namespace Slic3r
