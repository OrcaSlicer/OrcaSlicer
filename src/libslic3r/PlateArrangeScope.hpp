#pragma once

#include "Arrange.hpp"
#include "BoundingBox.hpp"
#include "Point.hpp"

#include <vector>

namespace Slic3r {

// What one automatic arrangement packs, and how its result reaches the workspace.
//
// Ordinary projects share one printer. Arranging the workspace packs every unlocked plate
// together, and Orca's uniform plate grid maps each packed bed back to a plate.
//
// Independent plates each have their own bed, exclusions, filaments and settings, and can
// sit anywhere on the workspace, so neither a shared pack nor the grid describes them:
// packing them together would move objects onto another printer's plate, keeping filament
// numbers that mean something else there. Arranging therefore packs only the active
// plate's own instances, on its own bed, and places them at that plate's workspace
// position. Arranging across different printers needs its own design.
struct PlateArrangeScope
{
    int  plate   = -1;    // The one plate packed; -1 packs every unlocked plate.
    bool own_bed = false; // Place results at the plate's own origin rather than through Orca's grid.

    bool one_plate() const { return plate >= 0; }
    // Whether an instance is packed with the plate. Orca also packs another plate's
    // instance that reaches onto it; an independent plate packs only its own.
    bool packs(bool owned, bool reaches_plate) const { return owned || (reaches_plate && !own_bed); }
};

// `whole_workspace` is the Arrange command, as opposed to a plate's own Arrange.
PlateArrangeScope plate_arrange_scope(bool independent_plates, bool whole_workspace, int active_plate);

// Places items packed for an independent plate at that plate's workspace origin, in mm.
// The arranger's first bed is the plate's own bed. An item it could only put on a further
// bed did not fit; it is marked unarranged so it keeps its place instead of landing on
// whatever lies beyond the plate.
void place_on_own_bed(arrangement::ArrangePolygons& items, const Vec2d& plate_origin);

// The rectangles of a printer's `bed_exclude_area`, in bed coordinates: each run of four
// points bounds one area, as the plate draws them. A trailing incomplete run is ignored.
std::vector<BoundingBoxf> bed_exclude_area_boxes(const Pointfs& area);

} // namespace Slic3r
