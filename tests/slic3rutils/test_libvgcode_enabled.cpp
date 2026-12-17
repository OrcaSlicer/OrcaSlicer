// The vertices libvgcode draws for a range, collected at once or as a range continued.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/src/Bitset.hpp"
#include "libvgcode/src/EnabledEntities.hpp"
#include "libvgcode/src/Settings.hpp"

using libvgcode::BitSet;
using libvgcode::EGCodeExtrusionRole;
using libvgcode::EMoveType;
using libvgcode::EOptionType;
using libvgcode::PathVertex;
using libvgcode::Settings;

namespace {

// A repeating pattern of moves: travel, perimeter, infill, a retraction, a wipe and a seam.
std::vector<PathVertex> moves(std::size_t count)
{
    std::vector<PathVertex> vertices;
    for (std::size_t i = 0; i < count; ++i) {
        PathVertex v;
        switch (i % 6) {
        case 0: v.type = EMoveType::Travel; break;
        case 1: v.type = EMoveType::Extrude; v.role = EGCodeExtrusionRole::Perimeter; break;
        case 2: v.type = EMoveType::Extrude; v.role = EGCodeExtrusionRole::InternalInfill; break;
        case 3: v.type = EMoveType::Retract; break;
        case 4: v.type = EMoveType::Wipe; break;
        default: v.type = EMoveType::Seam; break;
        }
        vertices.push_back(v);
    }
    return vertices;
}

} // namespace

TEST_CASE("A range continued collects what the whole range does", "[Libvgcode]")
{
    const std::vector<PathVertex> vertices = moves(600);
    BitSet<>                      valid(vertices.size());
    valid.setAll();
    valid.reset(7);
    valid.reset(301);
    Settings settings;
    settings.options_visibility[std::size_t(EOptionType::Travels)] = true;
    settings.options_visibility[std::size_t(EOptionType::Retractions)] = true;
    settings.extrusion_roles_visibility[std::size_t(EGCodeExtrusionRole::InternalInfill)] = false;

    std::vector<uint32_t> whole_segments, whole_options;
    libvgcode::collect_enabled_entities(vertices, valid, settings, 10, 550, whole_segments, whole_options);

    std::vector<uint32_t> segments, options;
    libvgcode::collect_enabled_entities(vertices, valid, settings, 10, 200, segments, options);
    libvgcode::collect_enabled_entities(vertices, valid, settings, 200, 550, segments, options);

    CHECK(segments == whole_segments);
    CHECK(options == whole_options);
}

TEST_CASE("Hidden kinds of moves and lines that cannot be drawn are left out", "[Libvgcode]")
{
    const std::vector<PathVertex> vertices = moves(12);
    BitSet<>                      valid(vertices.size());
    valid.setAll();
    valid.reset(1);
    Settings settings;
    settings.options_visibility[std::size_t(EOptionType::Travels)]     = false;
    settings.options_visibility[std::size_t(EOptionType::Wipes)]       = true;
    settings.options_visibility[std::size_t(EOptionType::Retractions)] = true;
    settings.options_visibility[std::size_t(EOptionType::Seams)]       = false;

    std::vector<uint32_t> segments, options;
    libvgcode::collect_enabled_entities(vertices, valid, settings, 0, vertices.size(), segments, options);

    // Vertex 1, a perimeter that cannot be drawn, and the travels and seams are left out.
    CHECK(segments == std::vector<uint32_t>{2, 4, 7, 8, 10});
    CHECK(options == std::vector<uint32_t>{3, 9});
}
