#pragma once

#include "ExPolygon.hpp"
#include "NonplanarFacet.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace Slic3r {

typedef struct {
  float x;
  float y;
  float z;
} mesh_vertex;

typedef struct {
  mesh_vertex    max;
  mesh_vertex    min;
} mesh_stats;

class NonplanarSurface;

typedef std::vector<NonplanarSurface> NonplanarSurfaces;

class NonplanarSurface
{
    public:
    std::map<int, NonplanarFacet> mesh;
    mesh_stats stats;
    int stable_id = -1;
    static NonplanarSurfaces group_surfaces(std::map<int, NonplanarFacet> facets);
    bool check_max_printing_height(float height) const;
    bool check_surface_area() const;
    ExPolygons horizontal_projection() const;

private:
    void calculate_stats();
};

// User-facing nonplanar errors share one format: what happened, where (height
// and layer as shown by the layer slider), what to do.  The technical detail
// goes to the log.
// " at height 8.40 mm (layer 43)"; layer_id is 0-based.
std::string nonplanar_location(double z, size_t layer_id);
// Angle to suggest after a failure at `angle` (12 -> 10).
double      nonplanar_suggested_angle(double angle);
// A surface step a nonplanar line cannot follow (steeper than 12 degrees).
[[noreturn]] void throw_nonplanar_too_steep(double z, size_t layer_id, double angle, size_t object_id, const std::string &detail);
// An internal consistency check; not caused by a setting.
[[noreturn]] void throw_nonplanar_internal(const std::string &where, const std::string &detail, size_t object_id);
} // namespace Slic3r
