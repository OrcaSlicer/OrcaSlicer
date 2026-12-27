#ifndef slic3r_PaintedOutlineContacts_hpp_
#define slic3r_PaintedOutlineContacts_hpp_

#include "libslic3r.h"
#include "libslic3r/ExPolygon.hpp"
#include <cstddef>

namespace Slic3r {

// Two parts of an outline closer than this are treated as touching. Four scaled units are 4 nm.
// The value has to stay above 1.5 units: the Voronoi wrapper repairs a degenerate diagram by rotating
// its input and rounding it back to the grid, which moves every vertex by up to 0.71 units.
constexpr coord_t PaintedOutlineContactTolerance = 4;

struct OutlineContactStats
{
    // Vertices moved onto another vertex closer than the tolerance.
    size_t merged_vertices = 0;
    // Vertices inserted into a segment passing closer than the tolerance.
    size_t split_segments = 0;
    // Number of times the rings really overlapped and had to be united again.
    size_t rebuilds = 0;
    // False when some contact could not be made exact. Not expected to happen.
    bool exact = true;

    bool modified() const { return merged_vertices + split_segments + rebuilds > 0; }
};

// Clipper works on an integer grid. Where two rings of its output touch, or are separated by a wall
// thinner than one grid unit, a vertex of one ring usually ends up a fraction of a unit off an edge
// of the other one, on either side of it. The rings then cross each other by less than a nanometre,
// which Clipper cannot see, while a Voronoi diagram of crossing segments is undefined.
//
// This makes every such contact exact: afterwards any two segments of the outlines either share
// an end point or stay farther apart than the tolerance. A vertex closer than the tolerance to another
// vertex is moved onto it, a vertex closer than the tolerance to a segment is inserted into that
// segment. Merges are transitive. Outlines without such contacts are returned untouched, bit for bit.
OutlineContactStats make_outline_contacts_exact(ExPolygons& outlines, coord_t tolerance = PaintedOutlineContactTolerance);

// True when a vertex lies within the tolerance of a segment it is not an end point of,
// or when two segments cross or run on top of each other.
bool has_inexact_outline_contacts(const ExPolygons& outlines, coord_t tolerance = PaintedOutlineContactTolerance);

} // namespace Slic3r

#endif
