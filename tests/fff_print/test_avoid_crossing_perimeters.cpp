#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/AvoidCrossingPerimeters.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

constexpr double layer_height = 0.2;
constexpr int    plate_layers = 10;
constexpr double plate_size   = 40.;
constexpr double hole_width   = 12.;
constexpr double hole_min_y   = 8., hole_max_y = 32.;

// The hole is on the left in every other layer and on the right in the layers between.
double hole_min_x(int layer) { return layer % 2 == 0 ? 6. : 22.; }

// A plate at (x, y) with a hole that changes sides at every layer, and with `roof` a wider roof that needs supports.
TriangleMesh plate_with_changing_hole(double x, double y, bool roof)
{
    TriangleMesh mesh;
    const auto add_box = [&mesh, x, y](double min_x, double min_y, double min_z, double size_x, double size_y, double size_z) {
        TriangleMesh box = make_cube(size_x, size_y, size_z);
        box.translate(float(x + min_x), float(y + min_y), float(min_z));
        mesh.merge(box);
    };
    for (int layer = 0; layer < plate_layers; ++layer) {
        const double z = layer * layer_height, left = hole_min_x(layer), right = left + hole_width;
        add_box(0., 0., z, left, plate_size, layer_height);
        add_box(right, 0., z, plate_size - right, plate_size, layer_height);
        add_box(left, 0., z, hole_width, hole_min_y, layer_height);
        add_box(left, hole_max_y, z, hole_width, plate_size - hole_max_y, layer_height);
    }
    if (roof)
        add_box(-10., 0., plate_layers * layer_height, plate_size + 20., plate_size, 2 * layer_height);
    return mesh;
}

DynamicPrintConfig travel_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", layer_height},
        {"initial_layer_print_height", layer_height},
        {"reduce_crossing_wall", 1},
        {"max_travel_detour_distance", "0"},
        {"z_hop", "0"},
        {"wall_loops", 2},
        {"sparse_infill_density", "15%"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    return config;
}

struct PlannedTravel
{
    Polyline path;
    bool     could_be_wipe_disabled;
    bool     operator==(const PlannedTravel &other) const { return path == other.path && could_be_wipe_disabled == other.could_be_wipe_disabled; }
};

class TravelPlanner : public GCode
{
public:
    explicit TravelPlanner(const Print &print)
    {
        this->apply_print_config(print.config());
        m_writer.set_extruders({0});
        m_writer.set_extruder(0);
    }

    // Plans `travels`, in plate coordinates, over the first copy of the layer's object.
    std::vector<PlannedTravel> plan(const Layer &layer, const Lines &travels, bool outside, std::vector<AvoidCrossingPerimeters::LayerAreasPtr> prepared)
    {
        const Point &shift = layer.object()->instances().front().shift;
        this->set_origin(unscale(shift));
        m_layer = &layer;
        m_avoid_crossing_perimeters.set_prepared_layers(std::move(prepared));
        m_avoid_crossing_perimeters.init_layer(layer);
        m_avoid_crossing_perimeters.use_external_mp(outside);
        std::vector<PlannedTravel> planned;
        for (const Line &travel : travels) {
            this->set_last_pos(travel.a - shift);
            PlannedTravel &result = planned.emplace_back();
            result.path = m_avoid_crossing_perimeters.travel_to(*this, travel.b - shift, &result.could_be_wipe_disabled);
        }
        return planned;
    }
};

// Counts the travels over the hole of their own layer, without those that lead to a new layer.
size_t count_travels_over_hole(const std::string &gcode, const DynamicPrintConfig &config, double plate_x, double plate_y)
{
    size_t      count     = 0;
    double      printed_z = std::numeric_limits<double>::lowest();
    GCodeReader parser;
    parser.apply_config(config);
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.dist_XY(self) < EPSILON)
            return;
        const double z = line.new_Z(self);
        if (line.extruding(self)) {
            printed_z = z;
        } else if (std::abs(z - printed_z) < EPSILON) {
            // Travels may touch the walls of the hole, so leave out its rim.
            constexpr double rim  = 1.;
            const double     left = plate_x + hole_min_x(int(std::lround(z / layer_height)) - 1);
            const Polygon    hole = Polygon::new_scale({{left + rim, plate_y + hole_min_y + rim}, {left + hole_width - rim, plate_y + hole_min_y + rim},
                                                        {left + hole_width - rim, plate_y + hole_max_y - rim}, {left + rim, plate_y + hole_max_y - rim}});
            const Polyline   travel{Point::new_scale(self.x(), self.y()), Point::new_scale(line.new_X(self), line.new_Y(self))};
            if (!intersection_pl(Polylines{travel}, hole).empty())
                ++count;
        }
    });
    return count;
}

} // namespace

TEST_CASE("Travels take the same path with areas prepared ahead of the generator", "[AvoidCrossingPerimeters]")
{
    DynamicPrintConfig config = travel_config();
    config.set_deserialize_strict({
        {"enable_support", 1},
        {"support_type", "normal(auto)"},
        {"support_threshold_angle", 30},
    });
    Print print;
    Model model;
    init_print({plate_with_changing_hole(40., 40., true), plate_with_changing_hole(120., 40., true)}, print, model, config, nullptr, false);
    print.process();

    const PrintObject &object = *print.objects().front();
    REQUIRE_FALSE(object.support_layers().empty());
    std::vector<const Layer *> layers(object.layers().begin(), object.layers().begin() + plate_layers);
    layers.insert(layers.end(), object.support_layers().begin(), object.support_layers().end());

    // Travels inside the first plate, and from it to the second one, above, across and below the holes.
    Lines travels;
    for (const double y : {44., 52., 60., 68., 76.})
        for (const double end_x : {78., 158.})
            travels.emplace_back(Point::new_scale(42., y), Point::new_scale(end_x, y));

    // Includes the other layers, which must not be mixed up with the planned one.
    std::vector<AvoidCrossingPerimeters::LayerAreasPtr> prepared;
    for (const Layer *layer : layers)
        prepared.push_back(AvoidCrossingPerimeters::prepare_layer(*layer, true, true));

    for (const Layer *layer : layers)
        for (const bool outside : {false, true}) {
            const bool support = dynamic_cast<const SupportLayer *>(layer) != nullptr;
            CAPTURE(layer->print_z, support, outside);
            const std::vector<PlannedTravel> expected = TravelPlanner(print).plan(*layer, travels, outside, {});
            CHECK(std::any_of(expected.begin(), expected.end(), [](const PlannedTravel &travel) { return travel.path.size() > 2; }));
            CHECK(TravelPlanner(print).plan(*layer, travels, outside, prepared) == expected);
        }
}

TEST_CASE("Avoid crossing walls leads travels around the holes of their own layer", "[AvoidCrossingPerimeters]")
{
    const std::string print_sequence = GENERATE("by layer", "by object");
    CAPTURE(print_sequence);
    const auto travels_over_hole = [&print_sequence](bool avoid_crossing) {
        DynamicPrintConfig config = travel_config();
        config.set_deserialize_strict({{"print_sequence", print_sequence}, {"reduce_crossing_wall", avoid_crossing}});
        Print print;
        Model model;
        init_print({plate_with_changing_hole(40., 40., false)}, print, model, config, nullptr, false);
        return count_travels_over_hole(gcode(print), config, 40., 40.);
    };
    CHECK(travels_over_hole(false) > 0);
    CHECK(travels_over_hole(true) == 0);
}
