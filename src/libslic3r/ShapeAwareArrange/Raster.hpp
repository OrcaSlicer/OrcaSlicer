#ifndef slic3r_ShapeAwareArrange_Raster_hpp_
#define slic3r_ShapeAwareArrange_Raster_hpp_

// Occupancy rasters of the shape-aware arranger. A shape covers every cell its closed outline
// touches, so two shapes that overlap always share a cell: a free cell test never accepts an overlap.
// Rows are kept both as uint64_t words and as runs of set cells; the feasible anchors of a shape
// on a board come from the runs, as forbidden intervals [c - b, d - a] summed in a difference array.

#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

// Portable C++17 bit helpers (no C++20 <bit>).
int count_trailing_zeros(uint64_t x); // x != 0
int popcount(uint64_t x);

struct Run
{
    int a, b; // inclusive cell range
};
using Runs = std::vector<Run>;

// The cells a shape covers, relative to an anchor cell: row j0 + k holds rows[k].
struct Mask
{
    int               j0 = 0;
    int               i0 = 0, i1 = -1; // column range over all rows
    std::vector<Runs> rows;
    bool empty() const { return i1 < i0; }
    int  j1() const { return j0 + int(rows.size()) - 1; }
};

// Cells of side `cell` touched by `shape`, cell (i, j) spanning [anchor + i * cell, anchor + (i + 1) * cell).
Mask rasterize(const ExPolygons &shape, coord_t cell, const Point &anchor);
Mask rasterize(const Polygons &shape, coord_t cell, const Point &anchor);

// A fixed grid of cells over the bed's bounding box.
struct Grid
{
    Point   origin;
    coord_t cell = 1;
    int     w = 0, h = 0;
    Point   node(int i, int j) const { return origin + Point(coord_t(i) * cell, coord_t(j) * cell); }
};

// Cell: the long bed side over 512, snapped up to 0.25, 0.5 or 1 mm, never coarser than 1 mm.
Grid make_grid(const BoundingBox &bed_bb);

// Occupied cells of one plate layer. Only ever grows: removing a shape means rebuilding from the
// shapes kept, never clearing bits, since conservative shapes overlap in cells.
class Board
{
public:
    Board() = default;
    Board(int w, int h);
    int  width() const { return m_w; }
    int  height() const { return m_h; }
    // Marks the cells of `m`, clipped to the board.
    void add(const Mask &m);
    bool test(int i, int j) const { return (m_bits[size_t(j) * m_words + (i >> 6)] >> (i & 63)) & 1u; }
    const Runs &runs(int j) const { return m_runs[size_t(j)]; }
    // Rows holding any cell, empty when lo > hi.
    int  row_lo() const { return m_jlo; }
    int  row_hi() const { return m_jhi; }
    bool empty() const { return m_jhi < m_jlo; }

private:
    void update_runs(int j);
    int                   m_w = 0, m_h = 0, m_words = 0;
    int                   m_jlo = std::numeric_limits<int>::max(), m_jhi = -1;
    std::vector<uint64_t> m_bits;
    std::vector<Runs>     m_runs;
};

// Anchors of a mask on a board, 1 = forbidden. Bit (i, j) stands for the anchor cell (i + ox, j + oy),
// so a shape far off its pivot still reaches every edge of the grid. Bits of row j are words
// [j * words, ...).
class Bitmap
{
public:
    Bitmap() = default;
    Bitmap(int w, int h, int ox = 0, int oy = 0)
        : ox(ox), oy(oy), m_w(w), m_h(h), m_words((w + 63) / 64), m_bits(size_t(m_words) * size_t(h), 0)
    {}
    int  ox = 0, oy = 0;
    int  width() const { return m_w; }
    int  height() const { return m_h; }
    bool test(int i, int j) const { return (m_bits[size_t(j) * m_words + (i >> 6)] >> (i & 63)) & 1u; }
    void set_row(int j) { std::fill(m_bits.begin() + size_t(j) * m_words, m_bits.begin() + size_t(j + 1) * m_words, ~uint64_t(0)); }
    void set_range(int j, int lo, int hi); // inclusive
    // First free / forbidden anchor at or after column i in row j, or -1 / width().
    int next_free(int j, int i) const;
    int next_blocked(int j, int i) const;
    int count_free() const;

private:
    int                   m_w = 0, m_h = 0, m_words = 0;
    std::vector<uint64_t> m_bits;
};

// One mask tested against one board.
struct Layer
{
    const Mask  *mask;
    const Board *board;
};

// Forbidden anchors of every layer at once: an anchor is free when no layer's mask meets its board
// and every mask stays inside the grid. The bitmap's offsets put the lowest anchor keeping every mask
// inside the grid at bit 0.
//
// Rows are computed from the bottom up. When given, `want(py)` is asked before anchor row py, whose
// anchors stay forbidden when it says no, and `done(bitmap, j)` is told once bit row j is final.
struct RowVisitor
{
    std::function<bool(int py)>             want;
    std::function<void(const Bitmap &, int)> done;
};
Bitmap forbidden_anchors(const std::vector<Layer> &layers, int w, int h, const RowVisitor &visit = {});

}}}} // namespace Slic3r::arrangement::shape_aware::detail

#endif // slic3r_ShapeAwareArrange_Raster_hpp_
