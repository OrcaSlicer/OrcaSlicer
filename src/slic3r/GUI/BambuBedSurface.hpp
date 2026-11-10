#pragma once

#include "libslic3r/Color.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <optional>

namespace Slic3r::GUI {

struct BambuBedSurface
{
    ColorRGBA color;
    ColorRGBA grid;
    float grain;
};

// Stylized surface colors, not measured swatches. The setting does not identify
// product generations (including the older black textured PEI), so use gold for
// textured PEI and the dark OEM finish for Smooth PEI / High Temp Plate.
inline std::optional<BambuBedSurface> bambu_bed_surface(BedType type)
{
    const ColorRGBA light_grid{0.90f, 0.90f, 0.88f, 0.22f};
    const ColorRGBA dark_grid{0.18f, 0.16f, 0.12f, 0.22f};
    switch (type) {
    case btPTE:       return BambuBedSurface{{0.72f, 0.56f, 0.29f, 1.f}, dark_grid, 0.16f};
    case btPEI:       return BambuBedSurface{{0.22f, 0.23f, 0.24f, 1.f}, light_grid, 0.f};
    case btSuperTack: return BambuBedSurface{{0.16f, 0.17f, 0.18f, 1.f}, light_grid, 0.04f};
    case btPC:        return BambuBedSurface{{0.38f, 0.40f, 0.43f, 1.f}, light_grid, 0.f};
    case btEP:        return BambuBedSurface{{0.55f, 0.57f, 0.59f, 1.f}, dark_grid, 0.f};
    default:         return std::nullopt;
    }
}

} // namespace Slic3r::GUI
