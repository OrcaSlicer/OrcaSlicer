#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include <string>
#include <vector>

namespace Slic3r {

int CadDocument::add_fillet(double radius, FaceGroup faces, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Fillet;
    f.name         = name;
    f.dressup_size = radius;
    f.face_group   = faces;
    return append_feature(f);
}

int CadDocument::add_fillet(double radius, int edge_id, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Fillet;
    f.name         = name;
    f.dressup_size = radius;
    f.dressup_edge = edge_id;
    return append_feature(f);
}

int CadDocument::add_fillet(double radius, const std::vector<int>& edge_ids, const std::string& name)
{
    if (edge_ids.size() == 1) return add_fillet(radius, edge_ids.front(), name);
    CadFeature f;
    f.type          = CadFeatureType::Fillet;
    f.name          = name;
    f.dressup_size  = radius;
    f.dressup_edges = edge_ids;
    f.dressup_edge  = edge_ids.empty() ? -1 : edge_ids.front();
    return append_feature(f);
}

int CadDocument::add_chamfer(double distance, FaceGroup faces, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Chamfer;
    f.name         = name;
    f.dressup_size = distance;
    f.face_group   = faces;
    return append_feature(f);
}

int CadDocument::add_chamfer(double distance, int edge_id, const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::Chamfer;
    f.name         = name;
    f.dressup_size = distance;
    f.dressup_edge = edge_id;
    return append_feature(f);
}

int CadDocument::add_chamfer(double distance, const std::vector<int>& edge_ids, const std::string& name)
{
    if (edge_ids.size() == 1) return add_chamfer(distance, edge_ids.front(), name);
    CadFeature f;
    f.type          = CadFeatureType::Chamfer;
    f.name          = name;
    f.dressup_size  = distance;
    f.dressup_edges = edge_ids;
    f.dressup_edge  = edge_ids.empty() ? -1 : edge_ids.front();
    return append_feature(f);
}

int CadDocument::add_shell(double thickness, int face, int target_body, const std::string& name)
{
    CadFeature f;
    f.type            = CadFeatureType::Shell;
    f.name            = name;
    f.shell_thickness = thickness;
    f.shell_face      = face;
    f.target_body     = target_body;
    return append_feature(f);
}

int CadDocument::add_rib(int sketch_ref, int entity, double thickness, double depth,
                          int target_body, const std::string& name)
{
    CadFeature f;
    f.type           = CadFeatureType::Rib;
    f.name           = name;
    f.rib_sketch_ref = sketch_ref;
    f.rib_entity     = entity;
    f.rib_thickness  = thickness;
    f.rib_depth      = depth;
    f.target_body    = target_body;
    return append_feature(f);
}

int CadDocument::add_delete_face(int target_body, const std::vector<int>& faces,
                                  const std::string& name)
{
    CadFeature f;
    f.type         = CadFeatureType::DeleteFace;
    f.name         = name;
    f.target_body  = target_body;
    f.delete_faces = faces;
    return append_feature(f);
}

int CadDocument::add_draft(double angle, int face, int target_body, const std::string& name)
{
    CadFeature f;
    f.type        = CadFeatureType::Draft;
    f.name        = name;
    f.draft_angle = angle;
    f.draft_face  = face;
    f.target_body = target_body;
    return append_feature(f);
}

} // namespace Slic3r
