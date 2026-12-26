#include "Raster.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

int count_trailing_zeros(uint64_t x)
{
    // De Bruijn multiplication on the isolated lowest set bit.
    static const int table[64] = {0,  1,  48, 2,  57, 49, 28, 3,  61, 58, 50, 42, 38, 29, 17, 4,  62, 55, 59, 36, 53, 51,
                                  43, 22, 45, 39, 33, 30, 24, 18, 12, 5,  63, 47, 56, 27, 60, 41, 37, 16, 54, 35, 52, 21,
                                  44, 32, 23, 11, 46, 26, 40, 15, 34, 20, 31, 10, 25, 14, 19, 9,  13, 8,  7,  6};
    return table[((x & (~x + 1)) * 0x03f79d71b4cb0a89ULL) >> 58];
}

int popcount(uint64_t x)
{
    x = x - ((x >> 1) & 0x5555555555555555ULL);
    x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
    x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0fULL;
    return int((x * 0x0101010101010101ULL) >> 56);
}

namespace {

coord_t floor_div(coord_t v, coord_t d) { return v >= 0 ? v / d : -((-v + d - 1) / d); }
coord_t ceil_div(coord_t v, coord_t d) { return -floor_div(-v, d); }

// Cells whose open interior meets the interval [lo, hi]. Two shapes whose interiors overlap share an
// open set, hence the interior of some cell, so marking these cells never misses an overlap, while
// shapes that only touch, such as rectangles on cell boundaries, need not share a cell.
int cell_lo(coord_t lo, coord_t cell) { return int(floor_div(lo, cell)); }
int cell_hi(coord_t hi, coord_t cell) { return int(ceil_div(hi, cell)) - 1; }

struct Edge
{
    double  x0, y0, x1, y1; // y0 <= y1
    coord_t ymin, ymax;
};

void merge_runs(Runs &runs)
{
    if (runs.empty())
        return;
    std::sort(runs.begin(), runs.end(), [](const Run &l, const Run &r) { return l.a < r.a; });
    size_t out = 0;
    for (size_t i = 1; i < runs.size(); ++i) {
        if (runs[i].a <= runs[out].b + 1)
            runs[out].b = std::max(runs[out].b, runs[i].b);
        else
            runs[++out] = runs[i];
    }
    runs.resize(out + 1);
}

Mask rasterize_rings(const std::vector<const Points *> &rings, coord_t cell, const Point &anchor)
{
    Mask                  mask;
    std::vector<Edge>     edges;
    BoundingBox           bb;
    for (const Points *ring : rings) {
        const size_t n = ring->size();
        if (n < 2)
            continue;
        for (size_t k = 0; k < n; ++k) {
            const Point p = (*ring)[k] - anchor, q = (*ring)[(k + 1) % n] - anchor;
            bb.merge(p);
            Edge e = p.y() <= q.y() ? Edge{double(p.x()), double(p.y()), double(q.x()), double(q.y()), p.y(), q.y()} :
                                      Edge{double(q.x()), double(q.y()), double(p.x()), double(p.y()), q.y(), p.y()};
            edges.push_back(e);
        }
    }
    if (edges.empty() || !bb.defined)
        return mask;

    std::sort(edges.begin(), edges.end(), [](const Edge &l, const Edge &r) { return l.ymin < r.ymin; });
    const int jlo = cell_lo(bb.min.y(), cell), jhi = cell_hi(bb.max.y(), cell);
    if (jhi < jlo)
        return mask;
    mask.j0       = jlo;
    mask.rows.resize(size_t(jhi - jlo + 1));
    mask.i0 = std::numeric_limits<int>::max();
    mask.i1 = std::numeric_limits<int>::min();

    std::vector<const Edge *> active;
    std::vector<std::pair<double, bool>> crossings; // x, exact
    size_t                    next = 0;
    for (int j = jlo; j <= jhi; ++j) {
        const coord_t y0 = coord_t(j) * cell, y1 = y0 + cell;
        while (next < edges.size() && edges[next].ymin < y1)
            active.push_back(&edges[next++]);
        active.erase(std::remove_if(active.begin(), active.end(), [y0](const Edge *e) { return e->ymax <= y0; }), active.end());

        Runs &runs = mask.rows[size_t(j - jlo)];
        // An interpolated end may be off by rounding, so it gets a unit of slack; exact ends do not.
        auto add = [&](double xa, double xb, bool exact) {
            const coord_t slack = exact ? 0 : 1;
            const int     a     = cell_lo(coord_t(std::floor(std::min(xa, xb))) - slack, cell);
            const int     b     = cell_hi(coord_t(std::ceil(std::max(xa, xb))) + slack, cell);
            if (a <= b)
                runs.push_back({a, b});
        };
        // Where the outline crosses the open band...
        const double ym = double(y0) + 0.5 * double(cell);
        crossings.clear();
        for (const Edge *e : active) {
            if (e->y1 == e->y0) {
                if (e->ymin > y0 && e->ymin < y1)
                    add(e->x0, e->x1, true);
                continue;
            }
            if (e->ymax <= y0 || e->ymin >= y1)
                continue;
            const double ya = std::max(double(y0), e->y0), yb = std::min(double(y1), e->y1);
            const double s  = (e->x1 - e->x0) / (e->y1 - e->y0);
            add(e->x0 + (ya - e->y0) * s, e->x0 + (yb - e->y0) * s, e->x0 == e->x1);
            if ((e->y0 <= ym) != (e->y1 <= ym))
                crossings.emplace_back(e->x0 + (ym - e->y0) * s, e->x0 == e->x1);
        }
        // ...and the spans inside it along the middle line: together they cover the shape in the band.
        std::sort(crossings.begin(), crossings.end());
        for (size_t k = 0; k + 1 < crossings.size(); k += 2) {
            const bool exact = crossings[k].second && crossings[k + 1].second;
            add(crossings[k].first, crossings[k + 1].first, exact);
        }
        merge_runs(runs);
        if (!runs.empty()) {
            mask.i0 = std::min(mask.i0, runs.front().a);
            mask.i1 = std::max(mask.i1, runs.back().b);
        }
    }
    if (mask.i0 > mask.i1) {
        mask = Mask();
        return mask;
    }
    // Trim empty rows at both ends.
    size_t first = 0, last = mask.rows.size();
    while (first < last && mask.rows[first].empty())
        ++first;
    while (last > first && mask.rows[last - 1].empty())
        --last;
    mask.rows = std::vector<Runs>(mask.rows.begin() + first, mask.rows.begin() + last);
    mask.j0 += int(first);
    return mask;
}

} // namespace

Mask rasterize(const ExPolygons &shape, coord_t cell, const Point &anchor)
{
    std::vector<const Points *> rings;
    for (const ExPolygon &e : shape) {
        rings.push_back(&e.contour.points);
        for (const Polygon &h : e.holes)
            rings.push_back(&h.points);
    }
    return rasterize_rings(rings, cell, anchor);
}

Mask rasterize(const Polygons &shape, coord_t cell, const Point &anchor)
{
    std::vector<const Points *> rings;
    for (const Polygon &p : shape)
        rings.push_back(&p.points);
    return rasterize_rings(rings, cell, anchor);
}

Grid make_grid(const BoundingBox &bed_bb)
{
    Grid         g;
    const double long_side = unscaled(std::max(bed_bb.size().x(), bed_bb.size().y()));
    // Coarse on purpose, as every pose found is slid into exact contact afterwards, yet never coarser
    // than a millimetre, which would close the gaps parts nest in.
    const double wanted    = long_side / 512.;
    const double cell_mm   = wanted <= 0.25 ? 0.25 : wanted <= 0.5 ? 0.5 : 1.0;
    g.cell                 = scaled(cell_mm);
    g.origin               = bed_bb.min;
    g.w                    = std::max(1, int((bed_bb.size().x() + g.cell - 1) / g.cell));
    g.h                    = std::max(1, int((bed_bb.size().y() + g.cell - 1) / g.cell));
    return g;
}

Board::Board(int w, int h) : m_w(w), m_h(h), m_words((w + 63) / 64), m_bits(size_t(m_words) * size_t(h), 0), m_runs(size_t(h)) {}

void Board::add(const Mask &m)
{
    for (size_t k = 0; k < m.rows.size(); ++k) {
        const int j = m.j0 + int(k);
        if (j < 0 || j >= m_h || m.rows[k].empty())
            continue;
        uint64_t *row = &m_bits[size_t(j) * m_words];
        for (const Run &r : m.rows[k]) {
            const int a = std::max(0, r.a), b = std::min(m_w - 1, r.b);
            for (int i = a; i <= b;) {
                const int      w    = i >> 6, lo = i & 63;
                const int      hi   = std::min(63, lo + (b - i));
                const uint64_t bits = (hi == 63 ? ~uint64_t(0) : ((uint64_t(1) << (hi + 1)) - 1)) & ~((uint64_t(1) << lo) - 1);
                row[w] |= bits;
                i += hi - lo + 1;
            }
        }
        update_runs(j);
        if (!m_runs[size_t(j)].empty()) {
            m_jlo = std::min(m_jlo, j);
            m_jhi = std::max(m_jhi, j);
        }
    }
}

void Board::update_runs(int j)
{
    Runs           &runs = m_runs[size_t(j)];
    const uint64_t *row  = &m_bits[size_t(j) * m_words];
    runs.clear();
    int i = 0;
    while (i < m_w) {
        // Next set bit.
        int w = i >> 6;
        uint64_t word = row[w] & (~uint64_t(0) << (i & 63));
        while (word == 0 && ++w < m_words)
            word = row[w];
        if (word == 0)
            break;
        const int a = (w << 6) + count_trailing_zeros(word);
        if (a >= m_w)
            break;
        // Next clear bit.
        int      v     = a >> 6;
        uint64_t clear = ~row[v] & (~uint64_t(0) << (a & 63));
        while (clear == 0 && ++v < m_words)
            clear = ~row[v];
        const int b = clear == 0 ? m_w : std::min(m_w, (v << 6) + count_trailing_zeros(clear));
        runs.push_back({a, b - 1});
        i = b;
    }
}

void Bitmap::set_range(int j, int lo, int hi)
{
    lo = std::max(lo, 0);
    hi = std::min(hi, m_w - 1);
    uint64_t *row = &m_bits[size_t(j) * m_words];
    for (int i = lo; i <= hi;) {
        const int      w    = i >> 6, l = i & 63;
        const int      h    = std::min(63, l + (hi - i));
        const uint64_t bits = (h == 63 ? ~uint64_t(0) : ((uint64_t(1) << (h + 1)) - 1)) & ~((uint64_t(1) << l) - 1);
        row[w] |= bits;
        i += h - l + 1;
    }
}

int Bitmap::next_free(int j, int i) const
{
    if (i >= m_w)
        return -1;
    const uint64_t *row  = &m_bits[size_t(j) * m_words];
    int             w    = i >> 6;
    uint64_t        free = ~row[w] & (~uint64_t(0) << (i & 63));
    while (free == 0 && ++w < m_words)
        free = ~row[w];
    if (free == 0)
        return -1;
    const int r = (w << 6) + count_trailing_zeros(free);
    return r < m_w ? r : -1;
}

int Bitmap::next_blocked(int j, int i) const
{
    if (i >= m_w)
        return m_w;
    const uint64_t *row  = &m_bits[size_t(j) * m_words];
    int             w    = i >> 6;
    uint64_t        bits = row[w] & (~uint64_t(0) << (i & 63));
    while (bits == 0 && ++w < m_words)
        bits = row[w];
    if (bits == 0)
        return m_w;
    return std::min(m_w, (w << 6) + count_trailing_zeros(bits));
}

int Bitmap::count_free() const
{
    int            n    = 0;
    const int      tail = m_w & 63;
    const uint64_t last = tail == 0 ? ~uint64_t(0) : ((uint64_t(1) << tail) - 1);
    for (int j = 0; j < m_h; ++j)
        for (int w = 0; w < m_words; ++w)
            n += popcount(~m_bits[size_t(j) * m_words + w] & (w + 1 == m_words ? last : ~uint64_t(0)));
    return n;
}

namespace {

// Marks in row j of `out` the anchors in columns [lo, hi] whose masks, the rows `step` apart only
// (and the last), meet their boards; bit i is anchor (i + pxlo, j + pylo). `diff` holds a zero for
// every anchor column and one more.
void forbid_row(Bitmap &out, std::vector<int> &diff, const std::vector<Layer> &layers, int j, int pxlo, int pylo, int lo, int hi, int step)
{
    const int py  = j + pylo;
    bool      any = false;
    for (const Layer &l : layers) {
        const Mask &m = *l.mask;
        if (l.board->empty() || m.empty())
            continue;
        const int last = int(m.rows.size()) - 1;
        // Only the mask rows over board rows holding cells.
        const int k0 = std::max(0, l.board->row_lo() - py - m.j0);
        const int k1 = std::min(last, l.board->row_hi() - py - m.j0);
        for (int k = k0; k <= k1; ++k) {
            if (step > 1 && k % step != 0 && k != last)
                continue;
            const Runs &mr = m.rows[size_t(k)];
            if (mr.empty())
                continue;
            const Runs &br = l.board->runs(py + m.j0 + k);
            for (const Run &c : br) {
                // Board runs right of every reachable anchor stop the row.
                if (c.a - m.i1 - pxlo > hi)
                    break;
                for (const Run &a : mr) {
                    const int s = std::max(lo, c.a - a.b - pxlo), e = std::min(hi, c.b - a.a - pxlo);
                    if (s <= e) {
                        ++diff[size_t(s)];
                        --diff[size_t(e) + 1];
                        any = true;
                    }
                }
            }
        }
    }
    if (!any)
        return;
    int sum = 0, start = -1;
    for (int i = lo; i <= hi + 1; ++i) {
        if (i <= hi) {
            sum += diff[size_t(i)];
            diff[size_t(i)] = 0;
        }
        const bool blocked = i <= hi && sum > 0;
        if (blocked && start < 0)
            start = i;
        else if (!blocked && start >= 0) {
            out.set_range(j, start, i - 1);
            start = -1;
        }
    }
    diff[size_t(hi) + 1] = 0;
}

} // namespace

Bitmap forbidden_anchors(const std::vector<Layer> &layers, int w, int h, const RowVisitor &visit)
{
    // Anchors keeping every mask inside the grid.
    int pxlo = std::numeric_limits<int>::min(), pxhi = std::numeric_limits<int>::max();
    int pylo = std::numeric_limits<int>::min(), pyhi = std::numeric_limits<int>::max();
    bool any = false;
    for (const Layer &l : layers) {
        if (l.mask->empty())
            continue;
        any  = true;
        pxlo = std::max(pxlo, -l.mask->i0);
        pxhi = std::min(pxhi, w - 1 - l.mask->i1);
        pylo = std::max(pylo, -l.mask->j0);
        pyhi = std::min(pyhi, h - 1 - l.mask->j1());
    }
    if (!any) {
        pxlo = pylo = 0;
        pxhi = w - 1;
        pyhi = h - 1;
    }
    // Bit (i, j) is anchor (i + pxlo, j + pylo); a mask no wider than the grid needs at most w x h bits.
    Bitmap out(w, h, pxlo, pylo);
    const int nx = pxhi - pxlo + 1, ny = pyhi - pylo + 1;
    if (nx <= 0 || ny <= 0) {
        for (int j = 0; j < h; ++j)
            out.set_row(j);
        return out;
    }
    std::vector<int> diff(size_t(nx) + 1, 0);
    // A few rows of each mask are a part of it, so an anchor they block is blocked: a cheap first pass
    // leaves the full test to the anchors it keeps, row by row between the first and last of them.
    constexpr int STEP = 6;
    for (int j = 0; j < h; ++j) {
        if (j >= ny) {
            out.set_row(j);
            continue;
        }
        if (visit.want && !visit.want(j + pylo)) {
            out.set_row(j);
            if (visit.done)
                visit.done(out, j);
            continue;
        }
        out.set_range(j, nx, w - 1);
        forbid_row(out, diff, layers, j, pxlo, pylo, 0, nx - 1, STEP);
        const int lo = out.next_free(j, 0);
        if (lo >= 0 && lo < nx) {
            int hi = nx - 1;
            while (hi > lo && out.test(hi, j))
                --hi;
            forbid_row(out, diff, layers, j, pxlo, pylo, lo, hi, 1);
        }
        if (visit.done)
            visit.done(out, j);
    }
    return out;
}

}}}} // namespace Slic3r::arrangement::shape_aware::detail
