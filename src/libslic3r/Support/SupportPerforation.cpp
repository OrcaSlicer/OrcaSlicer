#include "SupportPerforation.hpp"

#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../Point.hpp"
#include "../Polygon.hpp"
#include "../libslic3r.h"

#include <stdexcept>

namespace Slic3r {

namespace {

Polygon stub_rectangle(double x_min, double y_min, double x_max, double y_max)
{
    return Polygon(Points{
        Point::new_scale(x_min, y_min),
        Point::new_scale(x_max, y_min),
        Point::new_scale(x_max, y_max),
        Point::new_scale(x_min, y_max) });
}

// Zero or negative extents would make the grid loops below never advance.
// Checked in every build type, because asserts are compiled out of Release.
void validate(const PerforationParams &params)
{
    if (params.stub_length <= 0.)
        throw std::invalid_argument("perforation stub length must be positive");
    if (params.gap_length < 0.)
        throw std::invalid_argument("perforation gap length must not be negative");
    if (params.neck_width <= 0.)
        throw std::invalid_argument("perforation neck width must be positive");
    if (params.row_pitch < params.neck_width)
        throw std::invalid_argument("perforation row pitch must not be smaller than the neck width");
}

} // namespace

Polygons perforate_contact(const Polygons &contact, const PerforationParams &params)
{
    validate(params);

    if (contact.empty())
        return {};

    const BoundingBox bbox = get_extents(contact);
    const double x_min = unscale<double>(bbox.min.x());
    const double x_max = unscale<double>(bbox.max.x());
    const double y_min = unscale<double>(bbox.min.y());
    const double y_max = unscale<double>(bbox.max.y());

    const double column_pitch = params.stub_length + params.gap_length;
    const double half_neck    = params.neck_width / 2.;

    Polygons stubs;
    for (double y = y_min + params.row_pitch / 2.; y < y_max; y += params.row_pitch)
        for (double x = x_min; x < x_max; x += column_pitch)
            stubs.push_back(stub_rectangle(x, y - half_neck, x + params.stub_length, y + half_neck));

    return intersection(contact, stubs);
}

} // namespace Slic3r
