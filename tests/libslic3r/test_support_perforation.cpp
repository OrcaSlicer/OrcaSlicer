#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <stdexcept>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Support/SupportPerforation.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

Polygons square_mm(double x_min, double y_min, double size)
{
    return { Polygon(Points{
        Point::new_scale(x_min, y_min),
        Point::new_scale(x_min + size, y_min),
        Point::new_scale(x_min + size, y_min + size),
        Point::new_scale(x_min, y_min + size) }) };
}

BoundingBox stub_extents_mm(const Polygon &stub)
{
    return get_extents(Polygons{ stub });
}

} // namespace

TEST_CASE("Perforated stubs are no longer than the requested stub length and neck", "[SupportPerforation]")
{
    const Polygons contact = square_mm(0., 0., 20.);
    const PerforationParams params{ 2.0, 1.0, 0.4, 3.0 };

    const Polygons stubs = perforate_contact(contact, params);

    REQUIRE(!stubs.empty());
    for (const Polygon &stub : stubs) {
        const BoundingBox extents = stub_extents_mm(stub);
        const double width  = unscale<double>(extents.size().x());
        const double height = unscale<double>(extents.size().y());
        REQUIRE(width <= params.stub_length + 1e-3);
        REQUIRE(height <= params.neck_width + 1e-3);
    }
}

TEST_CASE("Perforated contact on a 20 mm square yields one stub per tear line slot", "[SupportPerforation]")
{
    // Tear lines at Y = 1.5, 4.5, ..., 19.5 (7 lines), slots every 3 mm along X
    // starting at X = 0 (7 slots, each 2 mm long, all inside the square).
    const Polygons contact = square_mm(0., 0., 20.);
    const PerforationParams params{ 2.0, 1.0, 0.4, 3.0 };

    const Polygons stubs = perforate_contact(contact, params);

    REQUIRE(stubs.size() == 49);
}

TEST_CASE("Perforated contact never extends beyond the original contact", "[SupportPerforation]")
{
    const Polygons contact = square_mm(0., 0., 20.);
    const PerforationParams params{ 2.5, 0.6, 0.4, 3.0 };

    const Polygons stubs = perforate_contact(contact, params);

    REQUIRE(diff(stubs, contact).empty());
}

TEST_CASE("Perforated contact is empty when there is no contact", "[SupportPerforation]")
{
    const PerforationParams params{ 2.0, 1.0, 0.4, 3.0 };

    REQUIRE(perforate_contact({}, params).empty());
}

TEST_CASE("Perforation rejects a zero tear line pitch instead of looping forever", "[SupportPerforation]")
{
    const Polygons contact = square_mm(0., 0., 20.);
    const PerforationParams params{ 2.0, 1.0, 0.4, 0.0 };

    REQUIRE_THROWS_AS(perforate_contact(contact, params), std::invalid_argument);
}

TEST_CASE("Perforation rejects a zero stub length instead of looping forever", "[SupportPerforation]")
{
    const Polygons contact = square_mm(0., 0., 20.);
    const PerforationParams params{ 0.0, 0.0, 0.4, 3.0 };

    REQUIRE_THROWS_AS(perforate_contact(contact, params), std::invalid_argument);
}
