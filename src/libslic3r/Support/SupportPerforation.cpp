#include "SupportPerforation.hpp"

#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../Point.hpp"

#include <cassert>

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

} // namespace

Polygons perforate_contact(const Polygons &contact, const PerforationParams &params)
{
    assert(params.stub_length > 0.);
    assert(params.gap_length >= 0.);
    assert(params.neck_width > 0.);
    assert(params.row_pitch >= params.neck_width);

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
