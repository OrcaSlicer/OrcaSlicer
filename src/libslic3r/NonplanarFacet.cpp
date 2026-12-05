#include "NonplanarFacet.hpp"

#include <algorithm>
#include <cmath>

namespace Slic3r {

void
NonplanarFacet::calculate_stats() {
    //calculate min and max values
    this->stats.min.x = this->vertex[0].x;
    this->stats.min.y = this->vertex[0].y;
    this->stats.min.z = this->vertex[0].z;
    this->stats.max.x = this->vertex[0].x;
    this->stats.max.y = this->vertex[0].y;
    this->stats.max.z = this->vertex[0].z;
    for(int j = 1; j < 3; j++) {
        this->stats.min.x = std::min(this->stats.min.x, this->vertex[j].x);
        this->stats.min.y = std::min(this->stats.min.y, this->vertex[j].y);
        this->stats.min.z = std::min(this->stats.min.z, this->vertex[j].z);
        this->stats.max.x = std::max(this->stats.max.x, this->vertex[j].x);
        this->stats.max.y = std::max(this->stats.max.y, this->vertex[j].y);
        this->stats.max.z = std::max(this->stats.max.z, this->vertex[j].z);
    }
}

double NonplanarFacet::projected_area() const
{
    const double ax = double(vertex[1].x) - vertex[0].x;
    const double ay = double(vertex[1].y) - vertex[0].y;
    const double bx = double(vertex[2].x) - vertex[0].x;
    const double by = double(vertex[2].y) - vertex[0].y;
    return 0.5 * std::abs(ax * by - ay * bx);
}

} // namespace Slic3r
