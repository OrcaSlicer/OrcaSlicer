#pragma once

#include "../Polygon.hpp"

namespace Slic3r {

// Geometry of a perforated ("Abreißkante") contact layer, all in mm.
// The tear line runs along X, so stubs sit side by side along X and the
// tear lines are stacked along Y.
struct PerforationParams {
    double stub_length; // extent of one stub along the tear line
    double gap_length;  // free space between two neighbouring stubs on one tear line
    double neck_width;  // stub extent across the tear line, at the model contact
    double row_pitch;   // distance between neighbouring tear lines
};

// Cuts a contact region into stubs placed on a regular grid. The grid is
// anchored at the bounding box of `contact`, so the result is deterministic.
// Returns the part of `contact` covered by a stub; everything else stays open.
Polygons perforate_contact(const Polygons &contact, const PerforationParams &params);

} // namespace Slic3r
