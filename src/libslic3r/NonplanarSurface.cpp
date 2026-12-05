#include "NonplanarSurface.hpp"
#include "ClipperUtils.hpp"
#include "Exception.hpp"
#include "ExPolygon.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <boost/log/trivial.hpp>

namespace Slic3r {

void
NonplanarSurface::calculate_stats()
{
    //calculate min and max values
    this->stats.min.x = 10000000;
    this->stats.min.y = 10000000;
    this->stats.min.z = 10000000;
    this->stats.max.x = -10000000;
    this->stats.max.y = -10000000;
    this->stats.max.z = -10000000;
    for(auto& facet : this->mesh) {
        this->stats.min.x = std::min(this->stats.min.x, facet.second.stats.min.x);
        this->stats.min.y = std::min(this->stats.min.y, facet.second.stats.min.y);
        this->stats.min.z = std::min(this->stats.min.z, facet.second.stats.min.z);
        this->stats.max.x = std::max(this->stats.max.x, facet.second.stats.max.x);
        this->stats.max.y = std::max(this->stats.max.y, facet.second.stats.max.y);
        this->stats.max.z = std::max(this->stats.max.z, facet.second.stats.max.z);
    }
}

NonplanarSurfaces NonplanarSurface::group_surfaces(std::map<int, NonplanarFacet> facets)
{
    NonplanarSurfaces surfaces;
    std::vector<int> pending;
    while (!facets.empty()) {
        auto &surface = surfaces.emplace_back();
        pending.push_back(facets.begin()->first);
        while (!pending.empty()) {
            const int id = pending.back();
            pending.pop_back();
            auto node = facets.extract(id);
            if (node.empty())
                continue;
            for (int neighbor : node.mapped().neighbor)
                pending.push_back(neighbor);
            surface.mesh.insert(std::move(node));
        }
        surface.calculate_stats();
    }

    // Retain the source patch's component order for overlapping projections.
    std::reverse(surfaces.begin(), surfaces.end());
    return surfaces;
}

bool
NonplanarSurface::check_max_printing_height(float height) const
{
    if ((this->stats.max.z - this->stats.min.z) > height ) {
        BOOST_LOG_TRIVIAL(trace) << "Surface removed: printheight too heigh (" << (this->stats.max.z - this->stats.min.z) << " mm)";
        return true;
    } else {
        return false;
    }
}

bool
NonplanarSurface::check_surface_area() const
{
    //calculate surface area of nonplanar surface.
    double area = 0.;
    for (const auto &facet : this->mesh)
        area += facet.second.projected_area();
    if (area < 20.0f) {
        BOOST_LOG_TRIVIAL(trace) << "Surface removed: area too small (" << area << " mm²)";
        return true;
    } else {
        return false;
    }
}

/* this will return scaled ExPolygons */
ExPolygons
NonplanarSurface::horizontal_projection() const
{
    Polygons pp;
    pp.reserve(this->mesh.size());
    for(auto& facet : this->mesh) {
        Polygon p;
        p.points.resize(3);
        p.points[0] = Point(scale_(facet.second.vertex[0].x), scale_(facet.second.vertex[0].y));
        p.points[1] = Point(scale_(facet.second.vertex[1].x), scale_(facet.second.vertex[1].y));
        p.points[2] = Point(scale_(facet.second.vertex[2].x), scale_(facet.second.vertex[2].y));
        p.make_counter_clockwise();  // do this after scaling, as winding order might change while doing that
        pp.push_back(p);
    }

    // the offset factor was tuned using groovemount.stl
    return union_ex(offset(pp, scale_(0.01)));
}

std::string nonplanar_location(double z, size_t layer_id)
{
    char buf[80];
    std::snprintf(buf, sizeof(buf), " at height %.2f mm (layer %zu)", z, layer_id + 1);
    return buf;
}

double nonplanar_suggested_angle(double angle)
{
    return angle > 10. + EPSILON ? 10. : std::max(1., std::floor(angle) - 2.);
}

void throw_nonplanar_too_steep(double z, size_t layer_id, double angle, size_t object_id, const std::string &detail)
{
    BOOST_LOG_TRIVIAL(error) << "Nonplanar surface too steep" << nonplanar_location(z, layer_id) << ": " << detail;
    char buf[400];
    std::snprintf(buf, sizeof(buf), "Nonplanar slicing failed%s: a nonplanar line would have to climb more than 12° there "
        "(a sharp edge or step in the surface). Lower \"Maximum nonplanar angle\" to %g° or less and slice again.",
        nonplanar_location(z, layer_id).c_str(), nonplanar_suggested_angle(angle));
    throw Slic3r::SlicingError(buf, object_id);
}

void throw_nonplanar_internal(const std::string &where, const std::string &detail, size_t object_id)
{
    BOOST_LOG_TRIVIAL(error) << "Nonplanar internal check failed" << where << ": " << detail;
    throw Slic3r::SlicingError("Nonplanar slicing stopped" + where + ". Turn off non-planar top surfaces for this object to slice it. Include the 3MF file if you report the issue.", object_id);
}

}
