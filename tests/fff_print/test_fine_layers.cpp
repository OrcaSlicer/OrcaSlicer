#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "test_helpers.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {
constexpr double layer_height = 0.2;
constexpr double pass_height  = 0.05;
constexpr int    pass_count   = 4;

// Slices one mesh at 0.2 mm with 2 walls, with the given number of fine layers per layer and further settings.
void slice(Print &print, TriangleMesh mesh, int fine_layer_count, std::initializer_list<ConfigBase::SetDeserializeItem> more = {})
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"sparse_infill_density", "15%"},
        {"fine_layer_count", std::to_string(fine_layer_count)},
    });
    config.set_deserialize_strict(more);
    Test::init_and_process_print({std::move(mesh)}, print, config);
}

// The single paths of an extrusion collection, loops and nested collections taken apart.
void collect_paths(const ExtrusionEntityCollection &collection, std::vector<const ExtrusionPath*> &out)
{
    for (const ExtrusionEntity *entity : collection.entities)
        if (const auto *child = dynamic_cast<const ExtrusionEntityCollection*>(entity))
            collect_paths(*child, out);
        else if (const auto *loop = dynamic_cast<const ExtrusionLoop*>(entity))
            for (const ExtrusionPath &path : loop->paths)
                out.emplace_back(&path);
        else if (const auto *multi_path = dynamic_cast<const ExtrusionMultiPath*>(entity))
            for (const ExtrusionPath &path : multi_path->paths)
                out.emplace_back(&path);
        else if (const auto *path = dynamic_cast<const ExtrusionPath*>(entity))
            out.emplace_back(path);
}

struct LayerPaths
{
    // Walls and infill printed at the layer height.
    std::vector<const ExtrusionPath*> at_print_z;
    // Passes, printed under print_z and the top one at it.
    std::vector<const ExtrusionPath*> under;
    std::vector<double>               pass_z_offsets;
};

LayerPaths paths_of(const Layer &layer)
{
    LayerPaths out;
    for (const LayerRegion *region : layer.regions()) {
        collect_paths(region->perimeters, out.at_print_z);
        collect_paths(region->fills, out.at_print_z);
        for (const LayerRegion::FineLayerPass &pass : region->fine_layer_passes) {
            collect_paths(pass.extrusions, out.under);
            out.pass_z_offsets.emplace_back(pass.z_offset);
        }
    }
    return out;
}

size_t count_paths(const std::vector<const ExtrusionPath*> &paths, ExtrusionRole role, double height)
{
    size_t count = 0;
    for (const ExtrusionPath *path : paths)
        if (path->role() == role && std::abs(path->height - height) < 1e-4)
            ++ count;
    return count;
}

// The volume a path extrudes in the G-code, where a sloped path scales its flow from its start to its end ratio, and a
// Z contoured one by its height over that of the path, (height + z) / height.
double extruded_volume(const ExtrusionPath &path)
{
    if (path.z_contoured) {
        double volume = 0.;
        for (size_t idx = 1; idx < path.polyline.points.size(); ++ idx) {
            const Point3 &a = path.polyline.points[idx - 1];
            const Point3 &b = path.polyline.points[idx];
            const double  z = unscale<double>(0.5 * double(a.z() + b.z()));
            volume += path.mm3_per_mm * unscale<double>((b - a).head<2>().cast<double>().norm()) * (path.height + z) / path.height;
        }
        return volume;
    }
    const auto *sloped = dynamic_cast<const ExtrusionPathSloped*>(&path);
    return sloped == nullptr ? path.total_volume() : path.total_volume() * 0.5 * (sloped->slope_begin.e_ratio + sloped->slope_end.e_ratio);
}

double volume_of(const Print &print)
{
    double volume = 0.;
    for (const Layer *layer : print.objects().front()->layers()) {
        const LayerPaths paths = paths_of(*layer);
        for (const ExtrusionPath *path : paths.at_print_z)
            volume += extruded_volume(*path);
        for (const ExtrusionPath *path : paths.under)
            volume += extruded_volume(*path);
    }
    return volume;
}

const Layer &middle_layer(const Print &print)
{
    const auto &layers = print.objects().front()->layers();
    REQUIRE(layers.size() > 4);
    return *layers[layers.size() / 2];
}
} // namespace

TEST_CASE("Every layer gets the set number of fine layers, whatever its height", "[FineLayers]")
{
    // The last one is 0.01 mm high, under what is known to print well: it is still made.
    const auto [height, count] = GENERATE(table<double, int>({{0.2, 2}, {0.16, 3}, {0.12, 4}, {0.3, 7}, {0.2, 20}}));
    CAPTURE(height, count);
    Print print;
    slice(print, Test::cube(20), count, {{"layer_height", std::to_string(height)}});
    const Layer &layer = middle_layer(print);
    const LayerPaths paths = paths_of(layer);
    REQUIRE(paths.pass_z_offsets.size() == size_t(count));
    for (int pass = 0; pass < count; ++ pass)
        CHECK_THAT(paths.pass_z_offsets[pass], WithinAbs(- (count - 1 - pass) * height / count, 1e-6));
    CHECK(count_paths(paths.under, erExternalPerimeter, height / count) >= size_t(count));
}

TEST_CASE("Fine layers follow a layer height that changes over the object", "[FineLayers]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"wall_loops", "2"},
        {"fine_layer_count", "4"},
    });
    DynamicPrintConfig range_config;
    range_config.set_deserialize_strict({{"layer_height", "0.1"}});
    Model model;
    Print print;
    Test::init_print({Test::cube(20)}, print, model, config);
    model.objects.front()->layer_config_ranges[{8., 12.}].assign_config(range_config);
    print.apply(model, config);
    print.process();

    size_t thin_layers = 0;
    const auto &layers = print.objects().front()->layers();
    for (size_t idx = 1; idx < layers.size(); ++ idx) {
        CHECK(paths_of(*layers[idx]).pass_z_offsets.size() == 4);
        thin_layers += layers[idx]->height < 0.11;
    }
    CHECK(thin_layers > 30);
}

TEST_CASE("Only fine layers under 0.02 mm are warned about", "[FineLayers]")
{
    // In a layer of 0.2 mm, 10 fine layers are 0.02 mm high, 11 are thinner.
    const auto [height, count, warned] = GENERATE(table<const char *, const char *, bool>(
        {{"0.2", "0", false}, {"0.2", "10", false}, {"0.2", "11", true}, {"0.08", "4", false}, {"0.08", "5", true}}));
    CAPTURE(height, count);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    // The first layer has no fine layers, so its height does not count.
    config.set_deserialize_strict({{"layer_height", height}, {"initial_layer_print_height", "0.1"}, {"fine_layer_count", count}});
    Model model;
    Print print;
    Test::init_print({Test::cube(20)}, print, model, config);
    std::vector<StringObjectException> warnings;
    print.validate(&warnings);
    CHECK(std::any_of(warnings.begin(), warnings.end(), [](const StringObjectException &w) { return w.opt_key == "fine_layer_count"; }) == warned);
}

TEST_CASE("Layers are not refined without fine layers", "[FineLayers]")
{
    Print print;
    slice(print, Test::cube(20), 0);
    for (const Layer *layer : print.objects().front()->layers()) {
        const LayerPaths paths = paths_of(*layer);
        CHECK(paths.under.empty());
        CHECK(count_paths(paths.at_print_z, erExternalPerimeter, pass_height) == 0);
    }
}

TEST_CASE("An upright wall is refined into fine outer walls in front of the walls of the layer", "[FineLayers]")
{
    Print print;
    slice(print, Test::cube(20), pass_count);
    const LayerPaths paths = paths_of(middle_layer(print));

    // The top pass at print_z, the others under it, each a pass height lower.
    REQUIRE(paths.pass_z_offsets.size() == size_t(pass_count));
    for (int pass = 0; pass < pass_count; ++ pass)
        CHECK_THAT(paths.pass_z_offsets[pass], WithinAbs(- (pass_count - 1 - pass) * pass_height, 1e-6));

    // The cube has a single outline: one fine outer wall per pass, and none at the layer height.
    CHECK(count_paths(paths.under, erExternalPerimeter, pass_height) == size_t(pass_count));
    CHECK(count_paths(paths.at_print_z, erExternalPerimeter, pass_height) == 0);
    CHECK(count_paths(paths.at_print_z, erExternalPerimeter, layer_height) == 0);
    // Only the outer wall is replaced: the inner wall and the infill stay at the layer height.
    CHECK(count_paths(paths.under, erPerimeter, pass_height) == 0);
    CHECK(count_paths(paths.at_print_z, erPerimeter, layer_height) == 1);
    CHECK(count_paths(paths.at_print_z, erInternalInfill, layer_height) > 0);
}

TEST_CASE("The first layer is not refined", "[FineLayers]")
{
    Print print;
    slice(print, Test::cube(20), pass_count);
    const LayerPaths paths = paths_of(*print.objects().front()->layers().front());
    CHECK(paths.under.empty());
    CHECK(count_paths(paths.at_print_z, erExternalPerimeter, pass_height) == 0);
}

TEST_CASE("Refining an upright wall extrudes the same volume", "[FineLayers]")
{
    Print coarse;
    slice(coarse, Test::cube(20), 0);
    Print refined;
    slice(refined, Test::cube(20), pass_count);
    CHECK_THAT(volume_of(refined), WithinRel(volume_of(coarse), 0.02));
}

TEST_CASE("A feature too thin for a wall behind the fine one is printed by the passes alone", "[FineLayers]")
{
    Print print;
    slice(print, make_cube(0.7, 0.7, 5.), pass_count);
    const LayerPaths paths = paths_of(middle_layer(print));
    CHECK(paths.pass_z_offsets.size() == size_t(pass_count));
    CHECK(count_paths(paths.under, erExternalPerimeter, pass_height) == size_t(pass_count));
    // Nothing of the layer is printed at its own height.
    CHECK(paths.at_print_z.empty());
}

TEST_CASE("A slope is refined over more than its outer wall", "[FineLayers]")
{
    // A flat pyramid 20 mm wide and 2 mm high narrows by 1 mm per side per layer, so that the outlines of the
    // passes of a layer spread 0.75 mm apart, further than one wall.
    Print print;
    slice(print, TriangleMesh({ {10, 10, 2}, {0, 0, 0}, {20, 0, 0}, {20, 20, 0}, {0, 20, 0} },
                              { {0, 1, 2}, {0, 3, 4}, {3, 1, 4}, {1, 3, 2}, {3, 0, 2}, {4, 1, 0} }), pass_count);
    const LayerPaths paths = paths_of(middle_layer(print));
    CHECK(count_paths(paths.under, erExternalPerimeter, pass_height) >= size_t(pass_count - 1));
    CHECK(count_paths(paths.under, erPerimeter, pass_height) > 0);
}

TEST_CASE("A partially refined shallow slope keeps the lowest pass outside the layer outline", "[FineLayers]")
{
    // At the first pass the side is 0.375 or 1.125 mm outside the nominal slice.
    const float h = GENERATE(6.f, 2.f);
    TriangleMesh pyramid({ {30, 30, h}, {0, 0, 0}, {60, 0, 0}, {60, 60, 0}, {0, 60, 0} },
                         { {0, 1, 2}, {0, 3, 4}, {3, 1, 4}, {1, 3, 2}, {3, 0, 2}, {4, 1, 0} });
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"layer_height", "0.2"}, {"initial_layer_print_height", "0.2"}, {"wall_loops", "2"}});
    Model model;
    ModelObject *object = model.add_object();
    object->add_volume(std::move(pyramid));
    TriangleMesh mask = make_cube(31., 62., 10.);
    mask.translate(-1.f, -1.f, -1.f);
    ModelVolume *modifier = object->add_volume(std::move(mask), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->config.set("fine_layer_count", pass_count);
    object->add_instance()->set_offset(Vec3d(100., 100., 0.));
    object->ensure_on_bed();
    Print print;
    print.apply(model, config);
    print.process();

    const Layer &layer = middle_layer(print);
    const auto bounds = get_extents(layer.lslices);
    bool found = false;
    for (const LayerRegion *region : layer.regions())
        for (const auto &pass : region->fine_layer_passes) {
            if (std::abs(pass.z_offset + 3 * pass_height) > EPSILON)
                continue;
            std::vector<const ExtrusionPath*> paths;
            collect_paths(pass.extrusions, paths);
            for (const ExtrusionPath *path : paths)
                for (const auto &point : path->polyline.points) {
                    CHECK(point.x() < bounds.center().x() + scale_(2.5));
                    if (path->role() == erExternalPerimeter && point.x() < bounds.min.x() - scale_(0.1))
                        found = true;
                }
        }
    CHECK(found);
}

// Slices a 20 mm cube with 2 walls at 0.2 mm, with a modifier over its side at x = 0 only that sets the number of
// fine layers, if any, the scarf length and further settings of its own, with further settings for the whole print.
static void slice_one_side_fine(Print &print, int fine_layer_count, double scarf_length,
                                   std::initializer_list<ConfigBase::SetDeserializeItem>   more          = {},
                                   std::initializer_list<std::pair<const char *, double>>   modifier_more = {})
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"sparse_infill_density", "15%"},
        {"fine_layer_count", "0"},
    });
    config.set_deserialize_strict(more);
    Model        model;
    ModelObject *object = model.add_object();
    object->add_volume(make_cube(20., 20., 20.));
    TriangleMesh modifier_mesh = make_cube(10., 30., 30.);
    modifier_mesh.translate(-5.f, -5.f, -5.f);
    ModelVolume *modifier = object->add_volume(std::move(modifier_mesh), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->config.set("fine_layer_count", fine_layer_count);
    modifier->config.set("fine_layer_scarf_length", scarf_length);
    for (const auto &[key, value] : modifier_more)
        modifier->config.set(key, value);
    object->add_instance()->set_offset(Vec3d(100., 100., 0.));
    object->ensure_on_bed();
    print.apply(model, config);
    print.process();
}

TEST_CASE("A modifier refines only the walls inside it", "[FineLayers]")
{
    Print print;
    slice_one_side_fine(print, pass_count, 0.);

    const Layer &layer           = middle_layer(print);
    size_t       refined_regions = 0;
    for (const LayerRegion *region : layer.regions())
        if (! region->fine_layer_passes.empty())
            ++ refined_regions;
    CHECK(refined_regions == 1);
    const LayerPaths paths = paths_of(layer);
    CHECK(count_paths(paths.under, erExternalPerimeter, pass_height) > 0);
    // The other sides keep their outer wall at the layer height.
    CHECK(count_paths(paths.at_print_z, erExternalPerimeter, layer_height) > 0);
    // Without a scarf, the outer wall of the layer is never thinned. A share of one pass height would be the top pass.
    for (int share = 2; share < pass_count; ++ share)
        CHECK(count_paths(paths.at_print_z, erExternalPerimeter, layer_height * share / pass_count) == 0);
}

TEST_CASE("A scarf joint ramps the wall of the layer over a wedge of the passes under it", "[FineLayers]")
{
    Print print;
    slice_one_side_fine(print, pass_count, 3.);
    const LayerPaths paths = paths_of(middle_layer(print));
    // The top line rises from the height of a pass to that of the layer over the ramp.
    size_t ramped = 0;
    for (const ExtrusionPath *path : paths.at_print_z)
        if (path->role() == erExternalPerimeter && path->height > pass_height + 1e-3 && path->height < layer_height - 1e-3)
            ++ ramped;
    CHECK(ramped > 0);
    // The lower passes run on lowered, as a wedge.
    size_t lowered = 0;
    for (const ExtrusionPath *path : paths.under)
        if (path->z_contoured)
            ++ lowered;
    CHECK(lowered > 0);
}

TEST_CASE("An outer wall past a scarf joint keeps its full height", "[FineLayers]")
{
    // Move the ramp endpoint through a 0.2 mm subdivision so a ramp piece can be
    // within the height merge tolerance of the coarse wall that follows.
    const double scarf_length = GENERATE(2.0, 2.025, 2.05, 2.075, 2.1, 2.125, 2.15, 2.175);
    CAPTURE(scarf_length);
    Print print;
    slice_one_side_fine(print, pass_count, scarf_length);

    const LayerPaths paths = paths_of(middle_layer(print));
    size_t long_outer_walls = 0;
    for (const ExtrusionPath *path : paths.at_print_z) {
        // The fine part itself can be long. A ramp cannot span half a side of the cube.
        if (path->role() != erExternalPerimeter || path->height <= pass_height + EPSILON ||
            unscale<double>(path->length()) < 10.)
            continue;
        ++long_outer_walls;
        CHECK_THAT(path->height, WithinAbs(layer_height, EPSILON));
    }
    CHECK(long_outer_walls > 0);
}

TEST_CASE("A fine layer scarf stays on the contour that meets the fine zone", "[FineLayers]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"fine_layer_count", "0"},
    });

    // Two islands are closer than the scarf length. Only the left island is refined.
    TriangleMesh mesh = make_cube(10., 10., 5.);
    TriangleMesh other = make_cube(10., 10., 5.);
    other.translate(10.6f, 0.f, 0.f);
    mesh.merge(other);
    Model model;
    ModelObject *object = model.add_object();
    object->add_volume(std::move(mesh));
    TriangleMesh modifier_mesh = make_cube(12.2, 14., 9.);
    modifier_mesh.translate(-2.f, -2.f, -2.f);
    ModelVolume *modifier = object->add_volume(std::move(modifier_mesh), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->config.set("fine_layer_count", pass_count);
    modifier->config.set("fine_layer_scarf_length", 2.);
    object->add_instance()->set_offset(Vec3d(100., 100., 0.));
    object->ensure_on_bed();
    Print print;
    print.apply(model, config);
    print.process();

    const Layer &layer = middle_layer(print);
    REQUIRE(layer.lslices.size() == 2);
    const auto split_x = get_extents(layer.lslices).center().x();
    const LayerPaths paths = paths_of(layer);
    REQUIRE(! paths.under.empty());
    for (const ExtrusionPath *path : paths.under)
        CHECK(path->last_point().x() < split_x);
    size_t coarse_walls = 0;
    for (const ExtrusionPath *path : paths.at_print_z) {
        if (path->role() == erExternalPerimeter && path->last_point().x() > split_x) {
            ++coarse_walls;
            CHECK_THAT(path->height, WithinAbs(layer_height, EPSILON));
        }
    }
    CHECK(coarse_walls > 0);
}

TEST_CASE("The top line of a layer runs through the fine and the coarse wall in one", "[FineLayers]")
{
    Print print;
    slice_one_side_fine(print, pass_count, 3.);
    const Layer &layer = middle_layer(print);
    // The outer wall of the layer is one loop holding both the top pass and the wall at the layer height.
    size_t mixed_loops = 0;
    for (const LayerRegion *region : layer.regions()) {
        std::vector<const ExtrusionEntity*> stack(region->perimeters.entities.begin(), region->perimeters.entities.end());
        while (! stack.empty()) {
            const ExtrusionEntity *entity = stack.back();
            stack.pop_back();
            if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection*>(entity))
                stack.insert(stack.end(), collection->entities.begin(), collection->entities.end());
            else if (const auto *loop = dynamic_cast<const ExtrusionLoop*>(entity)) {
                bool fine = false, coarse = false;
                for (const ExtrusionPath &path : loop->paths) {
                    fine   = fine || std::abs(path.height - pass_height) < 1e-4;
                    coarse = coarse || std::abs(path.height - layer_height) < 1e-4;
                }
                if (fine && coarse)
                    ++ mixed_loops;
            }
        }
    }
    CHECK(mixed_loops == 1);
}

TEST_CASE("The top pass spliced into the wall of an unrefined region prints as a fine layer", "[FineLayers]")
{
    Print print;
    slice_one_side_fine(print, pass_count, 3.);
    const std::string gcode = Test::gcode(print);
    // The region the top pass is spliced into has no fine layers of its own. Its wall at the height of a pass is
    // still a fine layer, with the speed, fan and overhang judgement of the passes under it.
    std::istringstream lines(gcode);
    std::string        role;
    double             height = 0.;
    size_t             fine = 0, outer_at_pass_height = 0;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";TYPE:", 0) == 0)
            role = line.substr(6);
        else if (line.rfind(";HEIGHT:", 0) == 0)
            height = std::atof(line.c_str() + 8);
        else if (line.rfind("G1 ", 0) == 0 && line.find(" E") != std::string::npos && line.find(" X") != std::string::npos &&
                 std::abs(height - pass_height) < 1e-3) {
            if (role == "Fine layer")
                ++ fine;
            else if (role == "Outer wall")
                ++ outer_at_pass_height;
        }
    }
    CHECK(fine > 0);
    CHECK(outer_at_pass_height == 0);
}

TEST_CASE("A scarf joint extrudes the same volume", "[FineLayers]")
{
    Print coarse;
    slice_one_side_fine(coarse, 0, 0.);
    Print scarfed;
    slice_one_side_fine(scarfed, pass_count, 3.);
    CHECK_THAT(volume_of(scarfed), WithinRel(volume_of(coarse), 0.02));
}

TEST_CASE("The passes are printed under the layer in the G-code", "[FineLayers]")
{
    // Whether the G-code moves to a height a pass height above a layer, which only a pass of a refined layer does.
    const auto moves_to_pass_height = [](const std::string &gcode) {
        std::istringstream lines(gcode);
        for (std::string line; std::getline(lines, line);) {
            if (line.rfind("G1 ", 0) != 0)
                continue;
            const size_t pos = line.find(" Z");
            if (pos == std::string::npos)
                continue;
            const double z = std::atof(line.c_str() + pos + 2);
            if (std::abs(std::fmod(z + 1e-6, layer_height) - pass_height) < 1e-3)
                return true;
        }
        return false;
    };

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"z_hop", "0"},
        {"fine_layer_count", std::to_string(pass_count)},
    });
    CHECK(moves_to_pass_height(Test::slice({Test::cube(20)}, config)));

    config.set_deserialize_strict({{"fine_layer_count", "0"}});
    CHECK_FALSE(moves_to_pass_height(Test::slice({Test::cube(20)}, config)));
}

TEST_CASE("A minimum step leaves upright walls at the layer height", "[FineLayers]")
{
    Print print;
    slice(print, Test::cube(20), pass_count, {{"fine_layer_min_step", "0.1"}});
    for (const Layer *layer : print.objects().front()->layers())
        CHECK(paths_of(*layer).under.empty());
}

TEST_CASE("A minimum step still refines a slope that steps further than it", "[FineLayers]")
{
    // The flat pyramid of the slope test: the outlines of the passes of a layer spread 0.75 mm apart.
    Print print;
    slice(print, TriangleMesh({ {10, 10, 2}, {0, 0, 0}, {20, 0, 0}, {20, 20, 0}, {0, 20, 0} },
                              { {0, 1, 2}, {0, 3, 4}, {3, 1, 4}, {1, 3, 2}, {3, 0, 2}, {4, 1, 0} }),
          pass_count, {{"fine_layer_min_step", "0.1"}});
    CHECK(count_paths(paths_of(middle_layer(print)).under, erExternalPerimeter, pass_height) >= size_t(pass_count - 1));
}

TEST_CASE("A helical fine layer prints the passes of a loop as one rising helix", "[FineLayers]")
{
    Print print;
    slice(print, Test::cube(20), pass_count, {{"fine_layer_helical", "1"}});
    const Layer &layer = middle_layer(print);
    size_t       helices = 0;
    for (const LayerRegion *region : layer.regions())
        for (const LayerRegion::FineLayerPass &pass : region->fine_layer_passes) {
            if (pass.turn_offsets.empty())
                continue;
            ++ helices;
            // A flat turn, a turn per further pass and a flat closing turn, the last one at print_z.
            REQUIRE(pass.turn_offsets.size() == size_t(pass_count + 1));
            CHECK_THAT(pass.turn_offsets.front(), WithinAbs(- (pass_count - 1) * pass_height, 1e-6));
            CHECK_THAT(pass.turn_offsets.back(), WithinAbs(0., 1e-6));
            CHECK(dynamic_cast<const ExtrusionPathSloped*>(pass.extrusions.entities[1]) != nullptr);
        }
    CHECK(helices == 1);
    // The helix ends at print_z, so no fine outer wall is left among the walls of the layer.
    CHECK(count_paths(paths_of(layer).at_print_z, erExternalPerimeter, pass_height) == 0);
}

TEST_CASE("A helical fine layer extrudes the same volume", "[FineLayers]")
{
    Print coarse;
    slice(coarse, Test::cube(20), 0);
    Print helical;
    slice(helical, Test::cube(20), pass_count, {{"fine_layer_helical", "1"}});
    // The ramps of the first and the closing turn make up for the extra turn.
    CHECK_THAT(volume_of(helical), WithinRel(volume_of(coarse), 0.02));
}

// The G-code of an object of two 10 mm cubes 10 mm apart, refined, with further settings.
static std::string two_island_gcode(std::initializer_list<ConfigBase::SetDeserializeItem> more)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"fine_layer_count", std::to_string(pass_count)},
    });
    config.set_deserialize_strict(more);
    TriangleMesh mesh = make_cube(10., 10., 10.);
    TriangleMesh other = make_cube(10., 10., 10.);
    other.translate(20.f, 0.f, 0.f);
    mesh.merge(other);
    return Test::slice({std::move(mesh)}, config);
}

// How often an extrusion is printed lower than the one before it.
static size_t extrusion_z_drops(const std::string &gcode)
{
    std::istringstream lines(gcode);
    double z = 0., last_z = 0.;
    size_t drops = 0;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind("G1 ", 0) != 0 && line.rfind("G0 ", 0) != 0)
            continue;
        const std::string move = line.substr(0, line.find(';'));
        if (const size_t pos = move.find(" Z"); pos != std::string::npos)
            z = std::atof(move.c_str() + pos + 2);
        const size_t e = move.find(" E");
        if (e == std::string::npos || std::atof(move.c_str() + e + 2) <= 0. || move.find(" X") == std::string::npos)
            continue;
        if (z < last_z - 1e-4)
            ++ drops;
        last_z = z;
    }
    return drops;
}

TEST_CASE("Chained passes print the passes of one island before the next", "[FineLayers]")
{
    // The passes go up through the layer: printed pass by pass over both islands they never go down, island by
    // island they go down once on each refined layer, to the lowest pass of the second island.
    CHECK(extrusion_z_drops(two_island_gcode({{"fine_layer_chain_passes", "0"}})) == 0);
    CHECK(extrusion_z_drops(two_island_gcode({{"fine_layer_chain_passes", "1"}})) > 0);
}

TEST_CASE("A fine layer acceleration is set for the passes", "[FineLayers]")
{
    const auto gcode_with = [](const char *acceleration) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({
            {"layer_height", std::to_string(layer_height)},
            {"initial_layer_print_height", std::to_string(layer_height)},
            {"gcode_flavor", "marlin2"},
            {"default_acceleration", "1000"},
            {"outer_wall_acceleration", "1000"},
            {"fine_layer_count", std::to_string(pass_count)},
            {"fine_layer_acceleration", acceleration},
        });
        return Test::slice({Test::cube(20)}, config);
    };
    // Marlin 2 sets the print acceleration with M204 P. A value under the machine limits is not clamped.
    CHECK(gcode_with("777").find("M204 P777") != std::string::npos);
    CHECK(gcode_with("0").find("M204 P777") == std::string::npos);
}

TEST_CASE("Inner walls keep the layer height where only one side of a layer moves inwards", "[FineLayers]")
{
    // A 20 mm box whose side at x = 20 leans out by 2 mm per mm of height. The passes of a layer on that side lie
    // further in the lower they are, so their outer walls run over the inner wall of the layer there, and only there.
    Print print;
    slice(print, TriangleMesh({ {0, 0, 0}, {20, 0, 0}, {20, 20, 0}, {0, 20, 0}, {0, 0, 5}, {30, 0, 5}, {30, 20, 5}, {0, 20, 5} },
                              { {0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5},
                                {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7} }),
          pass_count);
    const LayerPaths paths = paths_of(middle_layer(print));
    double inner_wall_length = 0.;
    for (const ExtrusionPath *path : paths.at_print_z)
        if (path->role() == erPerimeter && std::abs(path->height - layer_height) < 1e-4)
            inner_wall_length += unscale<double>(path->length());
    // The three upright sides, about 19 mm each, keep their inner wall at the layer height.
    CHECK(inner_wall_length > 50.);
}

TEST_CASE("A short travel from a fine layer goes without a retraction", "[FineLayers]")
{
    // Two cubes 10 mm apart, printed pass by pass over both: every pass travels 10 mm from one cube to the other.
    const auto retractions = [](const char *distance) {
        const std::string  gcode = two_island_gcode({{"fine_layer_chain_passes", "0"},
                                                     {"fine_layer_travel_without_retraction", distance}});
        size_t             count = 0;
        std::istringstream lines(gcode);
        for (std::string line; std::getline(lines, line);)
            if (line.rfind("G1 E-", 0) == 0)
                ++ count;
        return count;
    };
    CHECK(retractions("50") < retractions("0"));
}

TEST_CASE("A refined layer keeps its top surfaces ironed", "[FineLayers]")
{
    // A 20 mm block 10 mm high with a 10 mm tower on it: the layer at 10 mm has a top surface around the tower and an
    // inner area under it, which must keep their own types for the ironing to find the top.
    TriangleMesh mesh  = make_cube(20., 20., 10.);
    TriangleMesh tower = make_cube(10., 10., 20.);
    tower.translate(5.f, 5.f, 0.f);
    mesh.merge(tower);
    Print print;
    slice(print, std::move(mesh), pass_count, {{"ironing_type", "top"}});
    size_t ironing = 0;
    for (const Layer *layer : print.objects().front()->layers())
        if (std::abs(layer->print_z - 10.) < 0.01)
            for (const ExtrusionPath *path : paths_of(*layer).at_print_z)
                if (path->role() == erIroning)
                    ++ ironing;
    CHECK(ironing > 0);
}

TEST_CASE("All passes of a layer get the same speed on an overhang", "[FineLayers]")
{
    // A 20 mm box leaning out by 2 mm per mm on one side, refined whole, with overhang speeds and no slowdown for the
    // layer time. Every line of a pass, and every turn of a helix, is judged as the wall of the layer it replaces,
    // whatever its own width, so the passes of a layer print the upright and the leaning side of the box at the same
    // speeds. Only the corners differ: there the higher passes of the leaning side reach further out than the lower ones.
    const std::string helical = GENERATE("0", "1");
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"enable_overhang_speed", "1"},
        {"slow_down_for_layer_cooling", "0"},
        // No extrusion rate smoothing, which changes the speeds along the passes.
        {"fine_layer_joint_speed", "separate"},
        {"fine_layer_count", std::to_string(pass_count)},
        {"fine_layer_helical", helical},
    });
    const std::string gcode = Test::slice({TriangleMesh({ {0, 0, 0}, {20, 0, 0}, {20, 20, 0}, {0, 20, 0}, {0, 0, 5}, {30, 0, 5}, {30, 20, 5}, {0, 20, 5} },
                                                        { {0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5},
                                                          {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7} })},
                                          config);
    // The extrusions of the fine layers along the sides: layer, height of the pass or turn, x, y from and to, speed.
    struct Move
    {
        std::string layer, z;
        double      x, from_y, to_y;
        long        feedrate;
    };
    std::vector<Move>  moves;
    std::istringstream lines(gcode);
    std::string        layer, z, role;
    long               feedrate = 0;
    double             x = 0., y = 0.;
    const auto         value = [](const std::string &move, const char *axis, double &out) {
        if (const size_t pos = move.find(axis); pos != std::string::npos)
            out = std::atof(move.c_str() + pos + 2);
    };
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";Z:", 0) == 0)
            layer = line.substr(3);
        else if (line.rfind(";TYPE:", 0) == 0)
            role = line.substr(6);
        else if (line.rfind("G1 ", 0) == 0) {
            const std::string move = line.substr(0, line.find(';'));
            if (const size_t pos = move.find(" F"); pos != std::string::npos)
                feedrate = std::lround(std::atof(move.c_str() + pos + 2));
            if (const size_t pos = move.find(" Z"); pos != std::string::npos)
                z = move.substr(pos + 2, move.find(' ', pos + 1) - pos - 2);
            const double from_x = x, from_y = y;
            double       e      = 0.;
            value(move, " X", x);
            value(move, " Y", y);
            value(move, " E", e);
            if (role == "Fine layer" && e > 0. && std::abs(x - from_x) < 0.1 && std::abs(y - from_y) > 0.1)
                moves.push_back({layer, z, x, from_y, y, feedrate});
        }
    }
    REQUIRE(! moves.empty());
    // The box is 20 mm deep wherever it is placed: compare the stretch of the sides 2 mm or more from the corners.
    double min_x = moves.front().x, max_x = min_x, min_y = moves.front().from_y;
    for (const Move &move : moves) {
        min_x = std::min(min_x, move.x);
        max_x = std::max(max_x, move.x);
        min_y = std::min({min_y, move.from_y, move.to_y});
    }
    // Layer and side of the box, upright or leaning -> height of the pass or turn -> the speeds it prints at.
    std::map<std::pair<std::string, bool>, std::map<std::string, std::set<long>>> speeds;
    for (const Move &move : moves)
        if (std::max(move.from_y, move.to_y) > min_y + 2. && std::min(move.from_y, move.to_y) < min_y + 18.)
            speeds[{move.layer, move.x > 0.5 * (min_x + max_x)}][move.z].insert(move.feedrate);
    size_t compared = 0;
    for (const auto &[layer_side, passes] : speeds) {
        if (passes.size() < 2)
            continue;
        for (const auto &[pass_z, pass_speeds] : passes)
            CHECK(pass_speeds == passes.begin()->second);
        ++ compared;
    }
    CHECK(compared > 0);
}

TEST_CASE("A pass ending in a scarf wedge retracts at its tip before the nozzle rises", "[FineLayers]")
{
    // A cube refined on one side with a 3 mm scarf: each lower pass ends in the tip of a wedge, which it prints going
    // down. Even with short travels allowed to go without a retraction, the tip retracts, and the nozzle rises, also to
    // approach the next pass from above, only after that.
    Print print;
    slice_one_side_fine(print, pass_count, 3.,
                           {{"fine_layer_travel_without_retraction", "50"}, {"fine_layer_z_from_above", "1"}});
    const std::string  gcode = Test::gcode(print);
    std::istringstream lines(gcode);
    std::string        role;
    double             z = 0., last_extrusion_z = 0., tip_z = 0.;
    // After a fine layer extrusion that went down: whether the nozzle retracted, and whether it travelled away.
    bool               at_tip = false, retracted = false, travelled = false;
    size_t             tips = 0, lifted_before_retraction = 0, not_retracted = 0;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";TYPE:", 0) == 0) {
            role = line.substr(6);
            continue;
        }
        if (line.rfind("G1 ", 0) != 0)
            continue;
        const std::string move = line.substr(0, line.find(';'));
        if (const size_t pos = move.find(" Z"); pos != std::string::npos)
            z = std::atof(move.c_str() + pos + 2);
        double e = 0.;
        if (const size_t pos = move.find(" E"); pos != std::string::npos)
            e = std::atof(move.c_str() + pos + 2);
        if (e > 0. && move.find(" X") != std::string::npos) {
            if (at_tip && travelled) {
                ++ tips;
                if (! retracted)
                    ++ not_retracted;
            }
            at_tip           = role == "Fine layer" && z < last_extrusion_z - 1e-4;
            tip_z            = z;
            retracted        = false;
            travelled        = false;
            last_extrusion_z = z;
        } else if (at_tip) {
            if (e < 0.)
                retracted = true;
            else if (z > tip_z + 1e-4 && ! retracted)
                ++ lifted_before_retraction;
            if (move.find(" X") != std::string::npos || move.find(" Y") != std::string::npos)
                travelled = true;
        }
    }
    CHECK(tips > 0);
    CHECK(not_retracted == 0);
    CHECK(lifted_before_retraction == 0);
}

TEST_CASE("The wall of a layer rises fuller where it leaves a fine zone than it falls where it enters one", "[FineLayers]")
{
    // A cube refined on one side with a 3 mm scarf: the top line of a layer runs from the fine side over a ramp up to the
    // layer height and back down over the other ramp. Leaving the fine zone, it is pre-pressurised (u^0.8 with a bump),
    // entering it, linear: its mean height is the larger on the rise, whichever way the line is printed.
    Print print;
    slice_one_side_fine(print, pass_count, 3.);
    double rising_height = 0., rising_length = 0., falling_height = 0., falling_length = 0.;
    for (const LayerRegion *region : middle_layer(print).regions()) {
        std::vector<const ExtrusionPath*> paths;
        collect_paths(region->perimeters, paths);
        for (size_t idx = 0; idx < paths.size(); ++ idx) {
            const ExtrusionPath &path = *paths[idx];
            const ExtrusionPath &prev = *paths[(idx + paths.size() - 1) % paths.size()];
            if (path.role() != erExternalPerimeter || path.height <= pass_height + 1e-3 || path.height >= layer_height - 1e-3 ||
                prev.role() != erExternalPerimeter)
                continue;
            const double length = unscale<double>(path.length());
            (path.height > prev.height ? rising_height : falling_height) += path.height * length;
            (path.height > prev.height ? rising_length : falling_length) += length;
        }
    }
    REQUIRE(rising_length > 0.);
    REQUIRE(falling_length > 0.);
    CHECK(rising_height / rising_length > falling_height / falling_length + 0.005);
}

TEST_CASE("The joint speed sets how the speed follows the ramp of a scarf joint", "[FineLayers]")
{
    // No limit from the volumetric speed or the layer time, and no extrusion rate smoothing, so the slope of the flow
    // limited joint is 300 mm³/s². Over the ramp, the wall of the layer is between the height of a pass and that of the
    // layer, and prints as a fine layer. Over 3 mm, the section of a 0.2 mm wall gains about 0.06 mm² from that of a
    // 0.05 mm pass, so that the flow rises at 300 mm³/s² at about 120 mm/s.
    struct Case { const char *mode; double fine_speed, wall_speed; };
    const Case c = GENERATE(Case{"separate", 150., 150.}, Case{"flow_limited", 40., 150.},
                            Case{"flow_limited", 150., 40.}, Case{"flow_limited", 150., 150.});
    CAPTURE(c.mode, c.fine_speed, c.wall_speed);
    Print print;
    slice_one_side_fine(print, pass_count, 3.,
                           {{"fine_layer_speed", std::to_string(c.fine_speed)},
                            {"outer_wall_speed", std::to_string(c.wall_speed)},
                            {"filament_max_volumetric_speed", "100"},
                            {"slow_down_for_layer_cooling", "0"},
                            {"enable_overhang_speed", "0"},
                            {"max_volumetric_extrusion_rate_slope", "0"},
                            {"fine_layer_joint_speed", c.mode}});
    const std::string   gcode = Test::gcode(print);
    std::istringstream  lines(gcode);
    std::string         role;
    double              height = 0., feedrate = 0.;
    std::vector<double> ramp_speeds;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";TYPE:", 0) == 0)
            role = line.substr(6);
        else if (line.rfind(";HEIGHT:", 0) == 0)
            height = std::atof(line.c_str() + 8);
        else if (line.rfind("G1 ", 0) == 0) {
            const std::string move = line.substr(0, line.find(';'));
            if (const size_t pos = move.find(" F"); pos != std::string::npos)
                feedrate = std::atof(move.c_str() + pos + 2);
            const size_t e = move.find(" E");
            if (role != "Fine layer" || e == std::string::npos || std::atof(move.c_str() + e + 2) <= 0. ||
                move.find(" X") == std::string::npos || height <= pass_height + 1e-3 || height >= layer_height - 1e-3)
                continue;
            ramp_speeds.push_back(feedrate / 60.);
        }
    }
    REQUIRE(! ramp_speeds.empty());
    // The whole ramp prints at one speed.
    for (const double speed : ramp_speeds)
        CHECK_THAT(speed, WithinRel(ramp_speeds.front(), 0.01));
    if (std::string(c.mode) == "separate")
        CHECK_THAT(ramp_speeds.front(), WithinRel(c.fine_speed, 0.01));
    else if (c.fine_speed != c.wall_speed)
        // Not faster than the slower side.
        CHECK_THAT(ramp_speeds.front(), WithinRel(std::min(c.fine_speed, c.wall_speed), 0.01));
    else {
        // Both sides at 150 mm/s: slower over the ramp, to limit the rise of the flow.
        CHECK(ramp_speeds.front() < 140.);
        CHECK(ramp_speeds.front() > 90.);
    }
}

TEST_CASE("All fine layers of a layer take the fine layer speed of the refined region", "[FineLayers]")
{
    // The print sets 60 mm/s and the modifier 20 mm/s. The top pass spliced into the wall of the print and the wall of
    // the layer over the ramp belong to the region of the print, but are printed at 20 mm/s as the passes are. The joint
    // speed is separate, which leaves out the extrusion rate smoothing that changes the speeds along the walls.
    Print print;
    slice_one_side_fine(print, pass_count, 3.,
                           {{"fine_layer_speed", "60"},
                            {"outer_wall_speed", "100"},
                            {"filament_max_volumetric_speed", "100"},
                            {"slow_down_for_layer_cooling", "0"},
                            {"enable_overhang_speed", "0"},
                            {"fine_layer_joint_speed", "separate"}},
                           {{"fine_layer_speed", 20.}});
    const std::string  gcode = Test::gcode(print);
    std::istringstream lines(gcode);
    std::string        role;
    double             height = 0., feedrate = 0.;
    size_t             fine_moves = 0, ramp_moves = 0;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";TYPE:", 0) == 0)
            role = line.substr(6);
        else if (line.rfind(";HEIGHT:", 0) == 0)
            height = std::atof(line.c_str() + 8);
        else if (line.rfind("G1 ", 0) == 0) {
            const std::string move = line.substr(0, line.find(';'));
            if (const size_t pos = move.find(" F"); pos != std::string::npos)
                feedrate = std::atof(move.c_str() + pos + 2);
            const size_t e = move.find(" E");
            if (role != "Fine layer" || e == std::string::npos || std::atof(move.c_str() + e + 2) <= 0. ||
                move.find(" X") == std::string::npos)
                continue;
            ++ fine_moves;
            if (height > pass_height + 1e-3)
                ++ ramp_moves;
            CHECK_THAT(feedrate / 60., WithinRel(20., 0.01));
        }
    }
    CHECK(fine_moves > 0);
    CHECK(ramp_moves > 0);
}

TEST_CASE("The fine layer flow ratio scales the flow of the fine layers only", "[FineLayers]")
{
    // Extrusion of the fine layers at the height of a pass, and of all other extrusions.
    const auto extrusion = [](const char *flow_ratio) {
        Print print;
        slice(print, Test::cube(20), pass_count, {{"fine_layer_flow_ratio", flow_ratio}, {"use_relative_e_distances", "1"}});
        const std::string  gcode = Test::gcode(print);
        std::istringstream lines(gcode);
        std::string        role;
        double             height = 0.;
        std::pair<double, double> out { 0., 0. };
        for (std::string line; std::getline(lines, line);) {
            if (line.rfind(";TYPE:", 0) == 0)
                role = line.substr(6);
            else if (line.rfind(";HEIGHT:", 0) == 0)
                height = std::atof(line.c_str() + 8);
            else if (line.rfind("G1 ", 0) == 0) {
                const std::string move = line.substr(0, line.find(';'));
                const size_t      e    = move.find(" E");
                if (e == std::string::npos || move.find(" X") == std::string::npos)
                    continue;
                const double amount = std::atof(move.c_str() + e + 2);
                if (amount <= 0.)
                    continue;
                (role == "Fine layer" && std::abs(height - pass_height) < 1e-3 ? out.first : out.second) += amount;
            }
        }
        return out;
    };
    const auto [fine, other]                 = extrusion("1");
    const auto [fine_scaled, other_unscaled] = extrusion("1.2");
    REQUIRE(fine > 0.);
    CHECK_THAT(fine_scaled, WithinRel(1.2 * fine, 0.01));
    CHECK_THAT(other_unscaled, WithinRel(other, 0.01));
}

TEST_CASE("Fine layers print at the volumetric speed of the wall they replace", "[FineLayers]")
{
    // The speeds, in mm/s, of the extruding moves of a role above the first layer, which has a speed of its own.
    const auto speeds = [](const std::string &gcode, const std::string &wanted_role) {
        std::istringstream lines(gcode);
        std::string        role;
        double             feedrate = 0.;
        size_t             layers   = 0;
        std::set<long>     out;
        for (std::string line; std::getline(lines, line);) {
            if (line.rfind(";LAYER_CHANGE", 0) == 0)
                ++ layers;
            else if (line.rfind(";TYPE:", 0) == 0)
                role = line.substr(6);
            else if (line.rfind("G1 ", 0) == 0) {
                const std::string move = line.substr(0, line.find(';'));
                if (const size_t pos = move.find(" F"); pos != std::string::npos)
                    feedrate = std::atof(move.c_str() + pos + 2);
                const size_t e = move.find(" E");
                if (layers > 1 && role == wanted_role && e != std::string::npos && std::atof(move.c_str() + e + 2) > 0. &&
                    move.find(" X") != std::string::npos)
                    out.insert(std::lround(feedrate / 60.));
            }
        }
        return out;
    };
    const auto gcode = [](int fine_layer_count, const char *fine_layer_speed) {
        Print print;
        slice(print, Test::cube(20), fine_layer_count,
              {{"fine_layer_speed", fine_layer_speed}, {"enable_volumetric_speeds", "1"},
               {"outer_wall_volumetric_flow", "4"}, {"filament_max_volumetric_speed", "20"},
               {"slow_down_for_layer_cooling", "0"}, {"slow_down_layers", "0"}, {"enable_overhang_speed", "0"},
               {"small_perimeter_threshold", "0"}, {"use_relative_e_distances", "1"}});
        return Test::gcode(print);
    };
    const std::set<long> wall = speeds(gcode(0, "0"), "Outer wall");
    REQUIRE(wall.size() == 1);
    const std::set<long> fine = speeds(gcode(pass_count, "0"), "Fine layer");
    REQUIRE_FALSE(fine.empty());
    // A thin line is a little fuller than its share of a thick one, but nowhere near four times as fast.
    for (const long speed : fine)
        CHECK_THAT(double(speed), WithinRel(double(*wall.begin()), 0.2));

    // A fine layer speed is used as it is set.
    CHECK(speeds(gcode(pass_count, "25"), "Fine layer") == std::set<long>{25});
}

TEST_CASE("The spiral vase of a height range is not refined", "[FineLayers]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "1"},
        {"top_shell_layers", "0"},
        {"sparse_infill_density", "0"},
        {"fine_layer_count", std::to_string(pass_count)},
    });
    DynamicPrintConfig range_config;
    range_config.set_deserialize_strict({{"range_spiral_mode", "1"}, {"layer_height", std::to_string(layer_height)}});

    Model model;
    Print print;
    Test::init_print({Test::cube(20)}, print, model, config);
    model.objects.front()->layer_config_ranges[{8., 12.}].assign_config(range_config);
    print.apply(model, config);
    print.process();

    size_t spiral_layers = 0, refined_layers = 0;
    for (const Layer *layer : print.objects().front()->layers()) {
        if (layer->any_spiral_vase_active()) {
            ++ spiral_layers;
            CHECK_FALSE(layer->has_fine_layers);
            CHECK(paths_of(*layer).under.empty());
        } else if (layer->has_fine_layers)
            ++ refined_layers;
    }
    CHECK(spiral_layers > 0);
    CHECK(refined_layers > 0);
}

// Slices `mesh` at 0.2 mm with 2 walls and the given numbers of fine layers, printed with filament 1 where x is below
// `border` and with `filament` past it. 0 fine layers keep the layer height on that side.
static void slice_two_sides(Print &print, TriangleMesh mesh, double border, int filament, int fine_layer_count, int fine_layer_count_past,
                            std::initializer_list<ConfigBase::SetDeserializeItem> more = {})
{
    DynamicPrintConfig config = Test::multifilament_config(3, {
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"sparse_infill_density", "15%"},
        {"enable_prime_tower", "0"},
        {"outer_wall_filament_id", "1"},
        {"inner_wall_filament_id", "1"},
        {"fine_layer_count", std::to_string(fine_layer_count)},
        {"fine_layer_scarf_length", "2"},
    });
    config.set_deserialize_strict(more);
    Model        model;
    ModelObject *object = model.add_object();
    object->add_volume(std::move(mesh));
    TriangleMesh mask = make_cube(100., 100., 100.);
    mask.translate(float(border), -20.f, -20.f);
    ModelVolume *modifier = object->add_volume(std::move(mask), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->config.set("outer_wall_filament_id", filament);
    modifier->config.set("inner_wall_filament_id", filament);
    modifier->config.set("fine_layer_count", fine_layer_count_past);
    object->add_instance()->set_offset(Vec3d(100., 100., 0.));
    object->ensure_on_bed();
    print.apply(model, config);
    print.process();
}

// The lines of the passes of the regions of `layer` with the outer wall filament `filament`.
static std::vector<const ExtrusionPath*> passes_of_filament(const Layer &layer, int filament)
{
    std::vector<const ExtrusionPath*> out;
    for (const LayerRegion *region : layer.regions())
        if (region->region().config().outer_wall_filament_id.value == filament)
            for (const LayerRegion::FineLayerPass &pass : region->fine_layer_passes)
                collect_paths(pass.extrusions, out);
    return out;
}

static double length_of(const std::vector<const ExtrusionPath*> &paths)
{
    double length = 0.;
    for (const ExtrusionPath *path : paths)
        length += unscale<double>(path->length());
    return length;
}

TEST_CASE("Each filament prints the fine layers of its own walls", "[FineLayers][MultiFilament]")
{
    // The filament past the border comes after or before the one in front of it.
    const bool swapped = GENERATE(false, true);
    const int  first   = swapped ? 2 : 1;
    const int  second  = swapped ? 1 : 2;
    Print print;
    slice_two_sides(print, Test::cube(20), 10., second, pass_count, pass_count,
                    {{"outer_wall_filament_id", std::to_string(first)}, {"inner_wall_filament_id", std::to_string(first)}});

    const Layer &layer  = middle_layer(print);
    const double border = get_extents(layer.lslices).center().x();
    const auto   front  = passes_of_filament(layer, first);
    const auto   past   = passes_of_filament(layer, second);
    REQUIRE_FALSE(front.empty());
    REQUIRE_FALSE(past.empty());
    for (const ExtrusionPath *path : front)
        for (const auto &point : path->polyline.points)
            CHECK(point.x() < border + scale_(0.05));
    for (const ExtrusionPath *path : past)
        for (const auto &point : path->polyline.points)
            CHECK(point.x() > border - scale_(0.05));
    // Together they go once around the cube in every pass, half of it each.
    const double half = pass_count * 2. * (20. - 0.45);
    CHECK_THAT(length_of(front), WithinRel(half, 0.02));
    CHECK_THAT(length_of(past), WithinRel(half, 0.02));

    // The G-code prints them with both tools.
    std::istringstream    lines(Test::gcode(print));
    std::string           role;
    int                   tool = 0;
    std::map<int, size_t> fine_moves;
    for (std::string line; std::getline(lines, line);) {
        if (line.size() >= 2 && line[0] == 'T' && line[1] >= '0' && line[1] <= '9')
            tool = std::atoi(line.c_str() + 1);
        else if (line.rfind(";TYPE:", 0) == 0)
            role = line.substr(6);
        else if (role == "Fine layer" && line.rfind("G1 X", 0) == 0 && line.find(" E") != std::string::npos)
            ++ fine_moves[tool];
    }
    CHECK(fine_moves[0] > 0);
    CHECK(fine_moves[1] > 0);
    CHECK(fine_moves.size() == 2);
}

TEST_CASE("Fine layers end at the wall of another filament without a joint", "[FineLayers][MultiFilament]")
{
    Print print;
    slice_two_sides(print, Test::cube(20), 10., 2, pass_count, 0);

    const Layer &layer  = middle_layer(print);
    const double border = get_extents(layer.lslices).center().x();
    const auto   passes = passes_of_filament(layer, 1);
    REQUIRE_FALSE(passes.empty());
    for (const ExtrusionPath *path : passes) {
        CHECK_FALSE(path->z_contoured);
        for (const auto &point : path->polyline.points)
            CHECK(point.x() < border + scale_(0.05));
    }
    // The other filament keeps its walls whole, at the layer height.
    CHECK(passes_of_filament(layer, 2).empty());
    std::vector<const ExtrusionPath*> walls;
    for (const LayerRegion *region : layer.regions())
        if (region->region().config().outer_wall_filament_id.value == 2)
            collect_paths(region->perimeters, walls);
    REQUIRE_FALSE(walls.empty());
    for (const ExtrusionPath *path : walls) {
        CHECK_THAT(path->height, WithinAbs(layer_height, 1e-4));
        for (const auto &point : path->polyline.points)
            CHECK(point.x() > border - scale_(0.05));
    }
}

TEST_CASE("Two filaments leave no gap in the fine layers of a slope they share", "[FineLayers][MultiFilament]")
{
    // The lowest pass lies 0.375 mm outside the outline of its layer, where neither filament has a region.
    const auto lowest_outer_length = [](int filament) {
        const TriangleMesh pyramid({ {30, 30, 6}, {0, 0, 0}, {60, 0, 0}, {60, 60, 0}, {0, 60, 0} },
                                   { {0, 1, 2}, {0, 3, 4}, {3, 1, 4}, {1, 3, 2}, {3, 0, 2}, {4, 1, 0} });
        Print print;
        slice_two_sides(print, pyramid, 30., filament, pass_count, pass_count);
        std::vector<const ExtrusionPath*> paths;
        for (const LayerRegion *region : middle_layer(print).regions())
            for (const LayerRegion::FineLayerPass &pass : region->fine_layer_passes)
                if (std::abs(pass.z_offset + (pass_count - 1) * pass_height) < EPSILON)
                    collect_paths(pass.extrusions, paths);
        paths.erase(std::remove_if(paths.begin(), paths.end(), [](const ExtrusionPath *path) { return path->role() != erExternalPerimeter; }), paths.end());
        return length_of(paths);
    };
    const double one_filament = lowest_outer_length(1);
    REQUIRE(one_filament > 0.);
    CHECK_THAT(lowest_outer_length(2), WithinAbs(one_filament, 0.1));
}

TEST_CASE("Walls printed in sub-layers of a mixed filament keep the layer height", "[FineLayers][MixedFilament]")
{
    const bool sub_layers = GENERATE(false, true);
    Print print;
    slice_two_sides(print, Test::cube(20), 10., 3, pass_count, pass_count,
                    {{"filament_is_mixed", "0,0,1"},
                     {"filament_mixed_components", ";;1,2"},
                     {"filament_mixed_sublayer_ratios", ";;0.6,0.4"},
                     {"filament_mixed_gradient", "0,0,0"},
                     {"filament_mixed_gradient_range", ";;"},
                     {"filament_mixed_gradient_curve", ";;"},
                     {"filament_mixed_gradient_per_part", "0,0,0"},
                     {"enable_mixed_color_sublayer", sub_layers ? "1" : "0"}});

    const Layer &layer = middle_layer(print);
    CHECK_FALSE(passes_of_filament(layer, 1).empty());
    CHECK(passes_of_filament(layer, 3).empty() == sub_layers);
    // Its outer wall is still there where the passes do not replace it.
    if (sub_layers) {
        std::vector<const ExtrusionPath*> walls;
        for (const LayerRegion *region : layer.regions())
            if (region->region().config().outer_wall_filament_id.value == 3)
                collect_paths(region->perimeters, walls);
        const double side = get_extents(layer.lslices).max.x() - scale_(0.5);
        CHECK(std::any_of(walls.begin(), walls.end(), [side](const ExtrusionPath *path) {
            return path->role() == erExternalPerimeter &&
                   std::any_of(path->polyline.points.begin(), path->polyline.points.end(), [side](const auto &point) { return point.x() > side; });
        }));
    }
}

TEST_CASE("Thin features keep their walls and their volume in fine layers", "[FineLayers]")
{
    // From under one line wide to a little over two, long and as short as a letter, with a 0.42 mm wide outer wall.
    const double      width  = GENERATE(0.35, 0.5, 0.7, 1.);
    const double      length = GENERATE(4., 20.);
    const std::string walls  = GENERATE("classic", "thin", "arachne");
    CAPTURE(width, length, walls);
    // Without thin walls, the classic generator prints nothing at all here, which is an error of its own.
    if (walls == "classic" && width < 0.42) {
        SUCCEED("Not printable without fine layers either");
        return;
    }
    const auto slice_fin = [&](Print &print, int fine_layer_count) {
        slice(print, make_cube(length, width, 4.), fine_layer_count,
              {{"wall_generator", walls == "arachne" ? "arachne" : "classic"},
               {"detect_thin_wall", walls == "thin" ? "1" : "0"},
               {"outer_wall_line_width", "0.42"},
               {"inner_wall_line_width", "0.42"}});
    };
    const auto middle_volume = [](const Print &print) {
        const LayerPaths paths  = paths_of(middle_layer(print));
        double           volume = 0.;
        for (const ExtrusionPath *path : paths.at_print_z)
            volume += extruded_volume(*path);
        for (const ExtrusionPath *path : paths.under)
            volume += extruded_volume(*path);
        return volume;
    };
    Print coarse;
    slice_fin(coarse, 0);
    Print fine;
    slice_fin(fine, pass_count);
    CHECK_THAT(middle_volume(fine), WithinAbs(middle_volume(coarse), 0.08 * middle_volume(coarse)));
    if (middle_volume(coarse) > 0.)
        CHECK_FALSE(paths_of(middle_layer(fine)).under.empty());
}

TEST_CASE("Z contouring leaves the thinned walls of a fine layer joint alone", "[FineLayers]")
{
    // A 14 degree slope, half of it refined: contouring lowers the walls by up to 0.15 mm, more than a pass is high.
    TriangleMesh pyramid({ {30, 30, 7.5}, {0, 0, 0}, {60, 0, 0}, {60, 60, 0}, {0, 60, 0} },
                         { {0, 1, 2}, {0, 3, 4}, {3, 1, 4}, {1, 3, 2}, {3, 0, 2}, {4, 1, 0} });
    Print print;
    slice_two_sides(print, std::move(pyramid), 30., 1, pass_count, 0, {{"zaa_enabled", "1"}});
    size_t contoured = 0, thinned = 0;
    for (const Layer *layer : print.objects().front()->layers()) {
        const LayerPaths paths = paths_of(*layer);
        for (const ExtrusionPath *path : paths.at_print_z) {
            if (path->height < layer->height - 1e-4)
                ++ thinned;
            if (! path->z_contoured)
                continue;
            ++ contoured;
            bool positive = true;
            for (const auto &point : path->polyline.points)
                positive = positive && path->height + unscale<double>(point.z()) > 0.;
            CHECK(positive);
        }
    }
    CHECK(contoured > 0);
    CHECK(thinned > 0);
}

// How often the passes of `layer` cover the middle of each side of its outline, in the order left, right, front, back.
static std::vector<size_t> passes_along_sides(const Layer &layer, int filament)
{
    const BoundingBox box    = get_extents(layer.lslices);
    const Point       center = box.center();
    const Points      sides { { box.min.x(), center.y() }, { box.max.x(), center.y() }, { center.x(), box.min.y() }, { center.x(), box.max.y() } };
    std::vector<size_t> out(sides.size(), 0);
    for (const ExtrusionPath *path : passes_of_filament(layer, filament))
        for (const Line &line : path->polyline.to_polyline().lines())
            for (size_t side = 0; side < sides.size(); ++ side)
                if (line.distance_to(sides[side]) < scale_(0.5))
                    ++ out[side];
    return out;
}

TEST_CASE("A side of a box in another filament gets its fine layers from that filament alone", "[FineLayers][MultiFilament]")
{
    // The corners of the box lie in the regions of both filaments, only the edge between them does not.
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", std::to_string(layer_height)},
        {"initial_layer_print_height", std::to_string(layer_height)},
        {"wall_loops", "2"},
        {"enable_prime_tower", "0"},
        {"fine_layer_count", std::to_string(pass_count)},
    });
    Print print;
    Model model;
    Test::init_print({Test::cube(20)}, print, model, config);
    ModelVolume *volume = model.objects.front()->volumes.front();
    // Paint the side facing +X.
    TriangleSelector  selector(volume->mesh());
    const auto       &its = volume->mesh().its;
    const double      max = volume->mesh().bounding_box().max.x();
    size_t            painted = 0;
    for (size_t facet = 0; facet < its.indices.size(); ++ facet) {
        bool on_side = true;
        for (int corner = 0; corner < 3; ++ corner)
            on_side = on_side && std::abs(its.vertices[its.indices[facet][corner]].x() - max) < 1e-3;
        if (on_side) {
            selector.set_facet(int(facet), EnforcerBlockerType::Extruder2);
            ++ painted;
        }
    }
    REQUIRE(painted == 2);
    REQUIRE(volume->mmu_segmentation_facets.set(selector));
    print.apply(model, config);
    print.process();

    const Layer              &layer = middle_layer(print);
    const std::vector<size_t> own { pass_count, 0, pass_count, pass_count };
    const std::vector<size_t> past { 0, pass_count, 0, 0 };
    CHECK(passes_along_sides(layer, 1) == own);
    CHECK(passes_along_sides(layer, 2) == past);
}
