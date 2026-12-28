#pragma once

#include "../PrintConfig.hpp"

namespace Slic3r {

class Print;
struct FakeWipeTower;
struct WipeTowerData;

// What differs between the two purge tower designs for the code that plans, places and prints one.
class PurgeTower
{
public:
    virtual ~PurgeTower() = default;

    // Plans the tool changes and generates the tower, once the print's tool ordering is built and has a tower.
    virtual void build(Print &print, WipeTowerData &data, FakeWipeTower &fake, bool foundation_required) const = 0;

    // Whether the tool ordering counts a priming extrusion for every filament at the start of the print.
    virtual bool primes_every_extruder() const = 0;
    // Whether the priming towers are printed before the first layer.
    virtual bool primes_at_print_start(const PrintConfig &config) const = 0;
    // Whether the print ends with the last filament unloaded over the tower.
    virtual bool has_final_purge() const = 0;
    // Whether the tower's rib offset is applied before the tower is rotated.
    virtual bool offsets_ribs_before_rotating() const = 0;
    // Whether the tower prints a stabilization cone with a cone wall.
    virtual bool supports_cone_wall() const = 0;
};

const PurgeTower &purge_tower(WipeTowerType type);

} // namespace Slic3r
