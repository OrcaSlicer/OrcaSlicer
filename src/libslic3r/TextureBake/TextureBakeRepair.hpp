#pragma once

// T-junction resolution and edge-defect accounting.
//
// A face whose corners end up collinear - a needle, which snapping to the export grid can still make
// of a face thin enough - is closed on paper but dropped by a slicer. Dropping it leaves its middle
// corner *on* the long edge rather than at an end: the edge has one incident face on one side, which
// a slicer reads as an open boundary. This drops such faces itself and splits the face across the
// long edge into a fan, so every on-edge vertex becomes a real corner. Decimation refuses collapses
// that would make a needle (DECIMATE_MIN_AREA_RATIO_SQ), so on a bake this is a safety net.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "TextureBakeIndex.hpp"

namespace Slic3r {
namespace TextureBake {

struct EdgeDefects
{
    size_t open = 0, non_manifold = 0, triangles = 0;
};

// Welds at the export grid first: counting on the un-snapped mesh reports defects the file does not
// have and misses ones it does.
EdgeDefects count_edge_defects(const TriSoup &geometry, double quant = WELD_GRID_EXPORT);

// Triangles a slicer would drop as degenerate. Each one, removed, punches a hole - so a non-zero
// count means watertight only on paper.
size_t count_area_slivers(const TriSoup &geometry);

struct RepairOptions
{
    // Coordinates are snapped onto this grid, matching the precision files are written with.
    double weld_quant = WELD_GRID_EXPORT;

    // How far off an edge a vertex may sit and still count as on it. The vertices this pass puts back
    // are the middle corners of the needles dropped below, collinear with their long edge to within
    // the degeneracy threshold, so ten export grid units is ample. A wider band reaches the corners of
    // whatever else runs alongside the edge: on a flat face meshed in rows the next row sits a few
    // hundredths of a millimetre away, and splicing its corners into the edge piles three or four
    // triangles onto edges that were sound.
    double on_seg_tol = 1e-3;

    // Splitting one face can expose another behind it, so the pass cascades.
    int max_iters = 16;
};

// `face_color`, when given, is read as one entry per input face and rewritten to match the output: a
// face split to close a T-junction hands its colour to every piece, and a degenerate face dropped on
// the way takes its entry with it. Without this the caller would have no way to keep a per-face colour
// across this pass, which changes the triangle count.
TriSoup resolve_t_junctions(const TriSoup &geometry, const RepairOptions &opts = {},
                            std::vector<int> *face_color = nullptr);

} // namespace TextureBake
} // namespace Slic3r
