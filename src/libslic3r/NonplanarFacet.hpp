#pragma once

namespace Slic3r {

typedef struct {
  float x;
  float y;
  float z;
} facet_vertex;

typedef struct {
  facet_vertex    max;
  facet_vertex    min;
} facet_stats;

class NonplanarFacet
{
    public:
    facet_vertex vertex[3];
    facet_vertex normal;
    int neighbor[3];
    facet_stats stats;
    void calculate_stats();
    double projected_area() const;

};

} // namespace Slic3r
