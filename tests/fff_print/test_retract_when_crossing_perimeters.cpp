#include <catch2/catch_test_macros.hpp>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/RetractWhenCrossingPerimeters.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Print.hpp"

#include "test_helpers.hpp"

#include <cstddef>
#include <memory>
#include <new>

using namespace Slic3r;
using namespace Slic3r::Test;

TEST_CASE("The first travel inside sparse infill is recognized whatever the memory held before", "[RetractWhenCrossingPerimeters][Regression]")
{
    Print print;
    init_and_process_print({ cube(20) }, print, {
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "top_shell_layers",           1 },
        { "bottom_shell_layers",        1 },
        { "sparse_infill_density",      "20%" },
    });
    const PrintObject &object = *print.objects().front();
    REQUIRE(object.layer_count() == 100);
    const Layer &layer = *object.get_layer(50);

    const Point    center = get_extents(layer.lslices).center();
    const Polyline travel(center, center + Point::new_scale(2., 0.));

    // GCode default-initializes this object as a member. Fill the memory with the address of the
    // layer first, so that a member left uninitialized looks like an already cached layer.
    // volatile keeps the compiler from dropping the writes.
    alignas(RetractWhenCrossingPerimeters) std::byte storage[sizeof(RetractWhenCrossingPerimeters)];
    auto *words = reinterpret_cast<const Layer *volatile *>(storage);
    for (size_t i = 0; i < sizeof(storage) / sizeof(const Layer *); ++i)
        words[i] = &layer;
    auto *detector = new (storage) RetractWhenCrossingPerimeters;

    const bool inside = detector->travel_inside_internal_regions(layer, travel);
    std::destroy_at(detector);

    CHECK(inside);
}
