#include "WallThicknessField.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

#include <Eigen/Geometry>
#include <admesh/stl.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "BoundingBox.hpp"
#include "Point.hpp"
#include "SurfaceZoneDistance.hpp"

namespace Slic3r {

double wall_taper_thickness(double distance, int base_wall_loops, int zone_wall_loops, double taper_ratio, double bead_width)
{
    const int change = zone_wall_loops - base_wall_loops;
    if (change == 0 || taper_ratio <= 0.)
        return base_wall_loops * bead_width;
    return bead_width * (zone_wall_loops - change * std::clamp(distance / (std::abs(change) * taper_ratio * bead_width), 0., 1.));
}

std::shared_ptr<const WallThicknessField> WallThicknessField::build(const std::vector<indexed_triangle_set> &parts, const std::vector<WallTaperZone> &zones,
                                                                    const WallThicknessFieldParams &params)
{
    std::shared_ptr<WallThicknessField> field(new WallThicknessField());
    field->m_params = params;
    field->m_zones.resize(zones.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, zones.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            const WallTaperZone &in   = zones[i];
            ZoneField          &zone = field->m_zones[i];
            zone.base_wall_loops = in.base_wall_loops;
            zone.wall_loops      = in.wall_loops;
            zone.taper_ratio     = in.taper_ratio;
            zone.regions         = in.regions;
            if (in.wall_loops == in.base_wall_loops || ! (in.taper_ratio > 0.))
                continue;
            SurfaceZoneDistanceParams distance_params;
            distance_params.fine_edge         = max_edge_fraction * params.bead_width;
            distance_params.coarse_edge       = coarse_edge_fraction * params.bead_width;
            distance_params.edge_growth       = edge_growth;
            distance_params.surface_tolerance = params.surface_tolerance;
            distance_params.inside_limit      = max_shift_fraction * in.taper_ratio * params.bead_width;
            distance_params.outside_limit     = std::abs(in.wall_loops - in.base_wall_loops) * in.taper_ratio * params.bead_width + distance_params.inside_limit;
            zone.distance = SurfaceZoneDistance::build(parts[in.part], in.mesh, distance_params);
        }
    });
    if (std::none_of(field->m_zones.begin(), field->m_zones.end(), [](const ZoneField &zone) { return zone.active(); }))
        return nullptr;
    return field;
}

WallThickness WallThicknessField::at(const Vec3d &p, double shift_fraction, double default_base, int region) const
{
    const double  shift   = std::clamp(shift_fraction, - max_shift_fraction, max_shift_fraction) * m_params.bead_width;
    // Thicker wins: the thickest of the zones that thicken the walls here, else the thinnest of
    // those that thin them, each against its own base.
    WallThickness thicker { - std::numeric_limits<double>::infinity(), 0. };
    WallThickness thinner { std::numeric_limits<double>::infinity(), 0. };
    for (const ZoneField &zone : m_zones) {
        if (! zone.active() || ! zone.applies_to(region, p.z()))
            continue;
        const double base      = zone.base_wall_loops * m_params.bead_width;
        const double thickness = wall_taper_thickness(zone.distance.signed_distance(p) + shift * zone.taper_ratio, zone.base_wall_loops, zone.wall_loops,
                                                     zone.taper_ratio, m_params.bead_width);
        if (thickness > base && thickness > thicker.thickness)
            thicker = { thickness, base };
        else if (thickness < base && thickness < thinner.thickness)
            thinner = { thickness, base };
    }
    if (thicker.thickness > - std::numeric_limits<double>::infinity())
        return thicker;
    if (thinner.thickness < std::numeric_limits<double>::infinity())
        return thinner;
    return { default_base, default_base };
}

std::vector<WallThickness> WallThicknessField::at_contour(const std::vector<Vec2d> &points, const std::vector<Vec2d> &outward_normals, double slice_z,
                                                          double shift_fraction, double default_base, int region) const
{
    const double               offset = contour_offset_fraction * m_params.bead_width;
    std::vector<WallThickness> out;
    out.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++ i) {
        Vec2d point = points[i];
        if (const double length = outward_normals[i].norm(); length > 0.)
            point += (offset / length) * outward_normals[i];
        out.emplace_back(this->at(Vec3d(point.x(), point.y(), slice_z), shift_fraction, default_base, region));
    }
    return out;
}

bool WallThicknessField::may_affect(const BoundingBoxf3 &box, int region, double z) const
{
    if (! box.defined)
        return false;
    const Eigen::AlignedBox3d query(box.min, box.max);
    return std::any_of(m_zones.begin(), m_zones.end(), [&](const ZoneField &zone) {
        return zone.active() && zone.applies_to(region, z) && zone.distance.reach().intersects(query); });
}

std::optional<BoundingBoxf3> WallThicknessField::reach(size_t zone) const
{
    if (! m_zones[zone].active())
        return std::nullopt;
    const Eigen::AlignedBox3d &box = m_zones[zone].distance.reach();
    return BoundingBoxf3(box.min(), box.max());
}

double WallThicknessField::max_thickness() const
{
    double thickness = 0.;
    for (const ZoneField &zone : m_zones)
        if (zone.active())
            thickness = std::max(thickness, std::max(zone.base_wall_loops, zone.wall_loops) * m_params.bead_width);
    return thickness;
}

double WallThicknessField::min_taper_ratio() const
{
    double ratio = std::numeric_limits<double>::infinity();
    for (const ZoneField &zone : m_zones)
        if (zone.active())
            ratio = std::min(ratio, zone.taper_ratio);
    return ratio;
}

} // namespace Slic3r
