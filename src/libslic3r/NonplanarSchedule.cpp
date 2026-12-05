#include "NonplanarSchedule.hpp"

#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "Exception.hpp"
#include "ExtrusionEntity.hpp"
#include "ExtrusionEntityCollection.hpp"
#include "Layer.hpp"
#include "NonplanarSurface.hpp"
#include "Point.hpp"
#include "Polyline.hpp"
#include "Print.hpp"
#include "PrintBase.hpp"
#include "libslic3r.h"

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ios>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Slic3r {

const NonplanarDeferral::PathPlan* NonplanarDeferral::find(size_t layer_id, size_t source_path_id,
                                                           const Polyline3 &polyline3, bool &reversed) const
{
    if (layer_id >= layers.size() || polyline3.points.size() < 2)
        return nullptr;
    // Plans match by XY: Orca keeps the (projected) height in Point3::z.
    const Polyline polyline = polyline3.to_polyline();
    const auto it = layers[layer_id].find(source_path_id);
    if (it == layers[layer_id].end())
        return nullptr;
    auto close_to = [](const Point &a, const Point &b) { return (a - b).cast<double>().norm() <= 2.; };
    const Points &pts = polyline.points;
    for (const PathPlan &plan : it->second) {
        if (close_to(plan.first, pts.front()) && close_to(plan.second, pts[1]) &&
            close_to(plan.last, pts.back()) && close_to(plan.before_last, pts[pts.size() - 2])) {
            reversed = false;
            return &plan;
        }
        if (close_to(plan.first, pts.back()) && close_to(plan.second, pts[pts.size() - 2]) &&
            close_to(plan.last, pts.front()) && close_to(plan.before_last, pts[1])) {
            reversed = true;
            return &plan;
        }
    }
    return nullptr;
}

namespace {

struct Sample {
    double x, y, z;
    double half_width;
    int    layer;      // nominal layer; home layer of a conformal task
    int    slot;       // emission time, see NonplanarDeferral
    size_t path_id;
    int    path;       // index into the sampled paths
    double s;          // arc length along the path, scaled units
    int    group { -1 }; // unit that is emitted at once (shell or wall entity)
};

// Paths with the entity the G-code emitter handles as one unit (a loop, a
// multi path or a single path).
void collect_paths(const ExtrusionEntity *entity, std::vector<std::pair<const ExtrusionPath*, const ExtrusionEntity*>> &out)
{
    if (auto *path = dynamic_cast<const ExtrusionPath*>(entity))
        out.emplace_back(path, entity);
    else if (auto *loop = dynamic_cast<const ExtrusionLoop*>(entity))
        for (const ExtrusionPath &p : loop->paths) out.emplace_back(&p, entity);
    else if (auto *multi = dynamic_cast<const ExtrusionMultiPath*>(entity))
        for (const ExtrusionPath &p : multi->paths) out.emplace_back(&p, entity);
    else if (auto *collection = dynamic_cast<const ExtrusionEntityCollection*>(entity))
        for (const ExtrusionEntity *child : collection->entities) collect_paths(child, out);
}

// Samples along a path, including both end points.  Conformal paths carry Z
// per point; planar paths are at the print height of their layer.
void sample_path(const ExtrusionPath &path, double planar_z, int layer, int slot, double step,
                 int index, std::vector<Sample> &out)
{
    const Points3 &pts = path.polyline.points;
    // A conformal path carries the absolute projected height in Point3::z.
    auto z_of = [planar_z, &path](const Point3 &p) { return path.nonplanar_source ? unscale<double>(p.z()) : planar_z; };
    const double hw = 0.5 * double(path.width);
    double walked = 0.;
    for (size_t i = 0; i < pts.size(); ++ i) {
        const double x1 = unscale<double>(pts[i].x()), y1 = unscale<double>(pts[i].y()), z1 = z_of(pts[i]);
        if (i == 0) {
            out.push_back({ x1, y1, z1, hw, layer, slot, path.source_path_id, index, 0. });
            continue;
        }
        const double x0 = unscale<double>(pts[i-1].x()), y0 = unscale<double>(pts[i-1].y()), z0 = z_of(pts[i-1]);
        const double length = std::hypot(x1 - x0, y1 - y0);
        // Arc length in XY (scaled), as the emitter measures 2D polylines.
        const double scaled_length = (pts[i].to_point() - pts[i-1].to_point()).cast<double>().norm();
        const int n = std::max(1, int(std::ceil(length / step)));
        for (int k = 1; k <= n; ++ k) {
            const double t = double(k) / n;
            out.push_back({ x0 + t * (x1 - x0), y0 + t * (y1 - y0), z0 + t * (z1 - z0), hw, layer, slot,
                            path.source_path_id, index, walked + t * scaled_length });
        }
        walked += scaled_length;
    }
}

// Cells of floor(v / cell) over the bounding box of the samples, stored
// densely; cells outside the box hold nothing.
class Grid {
public:
    Grid(double cell, double x_min, double y_min, double x_max, double y_max) :
        m_cell(cell), m_x0(index(x_min)), m_y0(index(y_min)),
        m_nx(std::max(1, index(x_max) - m_x0 + 1)), m_ny(std::max(1, index(y_max) - m_y0 + 1)),
        m_cells(size_t(m_nx) * size_t(m_ny)) {}
    void insert(int idx, double x, double y) { m_cells[slot(index(x), index(y))].push_back(idx); }
    template<typename F> void visit(double x, double y, double radius, F &&f) const {
        const int ix0 = std::max(index(x - radius), m_x0), ix1 = std::min(index(x + radius), m_x0 + m_nx - 1);
        const int iy0 = std::max(index(y - radius), m_y0), iy1 = std::min(index(y + radius), m_y0 + m_ny - 1);
        for (int ix = ix0; ix <= ix1; ++ ix)
            for (int iy = iy0; iy <= iy1; ++ iy)
                for (int idx : m_cells[slot(ix, iy)]) f(idx);
    }
    // Sorts every cell by height (z_of(idx)), for visit_z().
    template<typename Z> void sort_cells(Z &&z_of) {
        for (std::vector<int> &cell : m_cells)
            std::stable_sort(cell.begin(), cell.end(), [&z_of](int a, int b) { return z_of(a) < z_of(b); });
    }
    // Like visit(), but only entries with z_lo < z < z_hi (cells sorted by height).
    template<typename Z, typename F> void visit_z(double x, double y, double radius, double z_lo, double z_hi, Z &&z_of, F &&f) const {
        const int ix0 = std::max(index(x - radius), m_x0), ix1 = std::min(index(x + radius), m_x0 + m_nx - 1);
        const int iy0 = std::max(index(y - radius), m_y0), iy1 = std::min(index(y + radius), m_y0 + m_ny - 1);
        for (int ix = ix0; ix <= ix1; ++ ix)
            for (int iy = iy0; iy <= iy1; ++ iy) {
                const std::vector<int> &cell = m_cells[slot(ix, iy)];
                auto it = std::upper_bound(cell.begin(), cell.end(), z_lo, [&z_of](double z, int idx) { return z < z_of(idx); });
                for (; it != cell.end() && z_of(*it) < z_hi; ++ it)
                    f(*it);
            }
    }
    int    index(double v) const { return int(std::floor(v / m_cell)); }
    // Dense slot of cell (ix, iy), -1 outside.
    int    cell_slot(int ix, int iy) const {
        return ix < m_x0 || iy < m_y0 || ix >= m_x0 + m_nx || iy >= m_y0 + m_ny ? -1 : int(slot(ix, iy));
    }
    size_t cell_count() const { return m_cells.size(); }
    int    x0() const { return m_x0; }
    int    y0() const { return m_y0; }
    int    x1() const { return m_x0 + m_nx - 1; }
    int    y1() const { return m_y0 + m_ny - 1; }
private:
    size_t slot(int ix, int iy) const { return size_t(ix - m_x0) * size_t(m_ny) + size_t(iy - m_y0); }
    double m_cell;
    int    m_x0, m_y0, m_nx, m_ny;
    std::vector<std::vector<int>> m_cells;
};

std::string describe(const Sample &s, const char *what)
{
    std::ostringstream out;
    out.precision(4);
    out << what << " at X" << std::fixed << s.x << " Y" << s.y << " Z" << s.z << " (layer " << s.layer << ")";
    return out.str();
}

} // namespace

NonplanarDeferral plan_nonplanar_deferral(const PrintObject &object, const NonplanarClearanceModel &model)
{
    NonplanarDeferral result;
    // The plan can take minutes: honour a cancel from the GUI (otherwise the
    // GUI waits for the whole plan after its stop button was pressed).
    const PrintBase *print = object.print();
    auto throw_if_canceled = [print]() {
        if (print != nullptr && print->canceled())
            throw CanceledException();
    };
    const auto layers = object.layers();
    size_t layer_slots = 0;
    for (const Layer *layer : layers)
        layer_slots = std::max(layer_slots, layer->id() + 1);
    result.layers.assign(layer_slots, {});

    std::vector<Sample> conformal;
    std::vector<std::tuple<const ExtrusionPath*, const ExtrusionEntity*, int, double>> planar_paths;
    // Sampled paths: path, emitted entity and layer (home layer for conformal).
    struct Sampled { const ExtrusionPath *path; const ExtrusionEntity *entity; int layer; };
    std::vector<Sampled> sampled;
    for (const Layer *layer : layers) {
        const int lid = int(layer->id());
        for (const LayerRegion *layerm : layer->regions()) {
            std::vector<std::pair<const ExtrusionPath*, const ExtrusionEntity*>> paths;
            for (const ExtrusionEntity *entity : layerm->perimeters.entities) collect_paths(entity, paths);
            for (const ExtrusionEntity *entity : layerm->fills.entities) collect_paths(entity, paths);
            for (const auto &[path, unit] : paths) {
                if (path->role() == erIroning || path->polyline.points.empty())
                    continue;
                if (path->nonplanar_source)
                {
                    sample_path(*path, layer->print_z, lid, 2 * lid, model.sample_step, int(sampled.size()), conformal);
                    sampled.push_back({ path, unit, lid });
                }
                else
                    planar_paths.emplace_back(path, unit, lid, layer->print_z);
            }
        }
    }
    if (conformal.empty())
        return result;

    // Material m obstructs the tool at t: higher than a component's underside
    // within its footprint.  Both paths are sampled every sample_step, so the
    // closest points of the segments may be up to one step closer.
    struct Model : NonplanarClearanceModel { std::vector<Ring> ring_list; };
    Model m_model;
    static_cast<NonplanarClearanceModel&>(m_model) = model;
    m_model.ring_list = model.rings();
    double min_bottom = std::numeric_limits<double>::max();
    double ring_reach = 0., box_reach = 0.;
    for (const NonplanarClearanceModel::Ring &r : m_model.ring_list) {
        min_bottom = std::min(min_bottom, r.bottom);
        ring_reach = std::max(ring_reach, r.radius);
    }
    for (const NonplanarClearanceModel::Box &b : model.boxes) {
        min_bottom = std::min(min_bottom, b.bottom);
        box_reach = std::max({ box_reach, std::abs(b.x_min), std::abs(b.x_max), std::abs(b.y_min), std::abs(b.y_max) });
    }
    const double threshold = min_bottom - model.safety_mm;
    // tolerant: without sampling slack and safety margin (cycle resolution).
    auto blocks = [&m_model](const Sample &m, const Sample &t, bool tolerant = false) {
        // Tolerant drops the safety margin: dz > bottom instead of bottom - safety.
        const double dz = m.z - t.z - (tolerant ? m_model.safety_mm : 0.);
        const double grow = m.half_width + m_model.bead_margin + (tolerant ? 0. : m_model.safety_mm + m_model.sample_step);
        const double d = std::hypot(m.x - t.x, m.y - t.y);
        for (const NonplanarClearanceModel::Ring &r : m_model.ring_list)
            if (dz > r.bottom - m_model.safety_mm && d < r.radius + grow)
                return true;
        const double rx = m.x - t.x, ry = m.y - t.y;
        for (const NonplanarClearanceModel::Box &b : m_model.boxes)
            if (dz > b.bottom - m_model.safety_mm &&
                rx > b.x_min - grow && rx < b.x_max + grow && ry > b.y_min - grow && ry < b.y_max + grow)
                return true;
        return false;
    };

    double zmin = std::numeric_limits<double>::max();
    double zmax_conformal = std::numeric_limits<double>::lowest();
    BoundingBoxf bbox;
    for (const Sample &c : conformal) {
        zmin = std::min(zmin, c.z);
        zmax_conformal = std::max(zmax_conformal, c.z);
        bbox.merge(Vec2d(c.x, c.y));
    }
    bbox.offset(box_reach + ring_reach + 1.);

    // Planar material that can matter: higher than the lowest conformal point
    // by more than the lowest component underside.  Layers above the last home
    // layer are included because deferred material may be emitted after them.
    std::vector<Sample> planar;
    double zmax = zmin;
    for (const auto &[path, unit, lid, z] : planar_paths) {
        throw_if_canceled();
        if (z <= zmin + threshold)
            continue;
        const size_t first = planar.size();
        sample_path(*path, z, lid, 2 * lid, model.sample_step, int(sampled.size()), planar);
        // Keep the samples of a path together even if part of it lies outside
        // the box; the box only discards paths that are entirely outside.
        bool inside = false;
        for (size_t i = first; i < planar.size() && ! inside; ++ i)
            inside = bbox.contains(Vec2d(planar[i].x, planar[i].y));
        if (! inside)
            planar.resize(first);
        else {
            sampled.push_back({ path, unit, lid });
            zmax = std::max(zmax, z);
        }
    }
    result.conformal_samples = conformal.size();
    result.planar_samples    = planar.size();

    // One sample set: planar first, then conformal.  base is the regular
    // emission time (2 * layer, home layer for conformal); slot only grows.
    std::vector<Sample> all = std::move(planar);
    const size_t first_conformal = all.size();
    all.insert(all.end(), conformal.begin(), conformal.end());
    std::vector<int> base(all.size());
    int max_layer = 0;
    for (size_t i = 0; i < all.size(); ++ i) {
        base[i] = all[i].slot;
        max_layer = std::max(max_layer, all[i].layer);
        zmax = std::max(zmax, all[i].z);
    }
    for (const Layer *layer : layers)
        max_layer = std::max(max_layer, int(layer->id()));

    // Every dependency points upwards (an obstruction is higher than the
    // obstructed tool position, resting material higher than its support),
    // so between single samples there is never a cycle.  Units can form one.
    double sx_min = 0., sy_min = 0., sx_max = 0., sy_max = 0.;
    for (size_t i = 0; i < all.size(); ++ i) {
        sx_min = i == 0 ? all[i].x : std::min(sx_min, all[i].x); sx_max = i == 0 ? all[i].x : std::max(sx_max, all[i].x);
        sy_min = i == 0 ? all[i].y : std::min(sy_min, all[i].y); sy_max = i == 0 ? all[i].y : std::max(sy_max, all[i].y);
    }
    Grid grid(0.5, sx_min, sy_min, sx_max, sy_max);
    for (int i = 0; i < int(all.size()); ++ i)
        grid.insert(i, all[i].x, all[i].y);
    auto z_of = [&all](int i) { return all[size_t(i)].z; };
    grid.sort_cells(z_of);
    // blocks(m, t) needs m.z - t.z > bottom - safety of some ring or box: lower
    // material is skipped before the test (1e-6 mm below the bound: the test
    // itself still decides).
    double block_dz_min = std::numeric_limits<double>::max();
    for (const NonplanarClearanceModel::Ring &r : m_model.ring_list)
        block_dz_min = std::min(block_dz_min, r.bottom - m_model.safety_mm);
    for (const NonplanarClearanceModel::Box &b : m_model.boxes)
        block_dz_min = std::min(block_dz_min, b.bottom - m_model.safety_mm);
    block_dz_min -= 1e-6;

    // Coarse cells with the highest material for the toolhead boxes.
    constexpr double coarse_cell = 2.;
    Grid coarse(coarse_cell, sx_min, sy_min, sx_max, sy_max);
    // Dense slot of the coarse cell containing (x, y), -1 outside the samples.
    auto coarse_key = [&coarse](double x, double y) { return coarse.cell_slot(coarse.index(x), coarse.index(y)); };
    std::vector<double> coarse_zmax(coarse.cell_count(), -std::numeric_limits<double>::max());
    std::vector<char>   coarse_used(coarse.cell_count(), 0);
    for (int i = 0; i < int(all.size()); ++ i) {
        coarse.insert(i, all[i].x, all[i].y);
        if (i + 1 == int(all.size()))
            coarse.sort_cells(z_of);
        const int k = coarse_key(all[i].x, all[i].y);
        coarse_zmax[size_t(k)] = coarse_used[size_t(k)] ? std::max(coarse_zmax[size_t(k)], all[i].z) : all[i].z;
        coarse_used[size_t(k)] = 1;
    }
    // Toolhead boxes by ascending underside: the test "material above the
    // underside" fails for all later boxes once it fails for one.
    std::vector<NonplanarClearanceModel::Box> boxes_by_bottom(model.boxes.begin(), model.boxes.end());
    std::stable_sort(boxes_by_bottom.begin(), boxes_by_bottom.end(),
        [](const NonplanarClearanceModel::Box &a, const NonplanarClearanceModel::Box &b) { return a.bottom < b.bottom; });
    auto reach = [&](int t) {
        return zmax - all[t].z > threshold ? ring_reach + 0.5 + model.sample_step : 0.;
    };
    // Candidates under the toolhead boxes (heater block and body).  The boxes
    // are nested height bands; each coarse cell is visited once if any box
    // covers it with material above that box's underside (blocks() decides).
    double box_x_min = 0., box_x_max = 0., box_y_min = 0., box_y_max = 0.;
    for (const NonplanarClearanceModel::Box &b : model.boxes) {
        box_x_min = std::min(box_x_min, b.x_min); box_x_max = std::max(box_x_max, b.x_max);
        box_y_min = std::min(box_y_min, b.y_min); box_y_max = std::max(box_y_max, b.y_max);
    }
    auto visit_boxes = [&](int t, auto &&f) {
        if (model.boxes.empty())
            return;
        const Sample &s0 = all[t];
        double lowest_floor = std::numeric_limits<double>::max();
        for (const NonplanarClearanceModel::Box &b : model.boxes)
            lowest_floor = std::min(lowest_floor, s0.z + b.bottom - model.safety_mm);
        if (zmax <= lowest_floor)
            return;
        // Only cells that hold samples (the others are empty).
        for (double cx = std::max(std::floor((s0.x + box_x_min - 0.5) / coarse_cell), double(coarse.x0()));
             cx <= std::min(std::floor((s0.x + box_x_max + 0.5) / coarse_cell), double(coarse.x1())); cx += 1.)
            for (double cy = std::max(std::floor((s0.y + box_y_min - 0.5) / coarse_cell), double(coarse.y0()));
                 cy <= std::min(std::floor((s0.y + box_y_max + 0.5) / coarse_cell), double(coarse.y1())); cy += 1.) {
                const double x = (cx + 0.5) * coarse_cell, y = (cy + 0.5) * coarse_cell;
                const int k = coarse_key(x, y);
                if (k < 0 || ! coarse_used[size_t(k)] || coarse_zmax[size_t(k)] <= lowest_floor)
                    continue;
                const double cell_zmax = coarse_zmax[size_t(k)];
                bool covered = false;
                for (const NonplanarClearanceModel::Box &b : boxes_by_bottom) {
                    if (cell_zmax <= s0.z + b.bottom - model.safety_mm)
                        break;
                    if (cx >= std::floor((s0.x + b.x_min - 0.5) / coarse_cell) && cx <= std::floor((s0.x + b.x_max + 0.5) / coarse_cell) &&
                        cy >= std::floor((s0.y + b.y_min - 0.5) / coarse_cell) && cy <= std::floor((s0.y + b.y_max + 0.5) / coarse_cell)) {
                        covered = true;
                        break;
                    }
                }
                if (covered)
                    coarse.visit_z(x, y, 0., s0.z + block_dz_min, std::numeric_limits<double>::max(), z_of, f);
            }
    };
    auto i_is_conformal = [&](int i) { return size_t(i) >= first_conformal; };

    // Emission units.  A conformal shell (home layer, target surface, shell
    // offset) is one unit: its beads keep the order of the unplanned export.
    // Planar material moves as whole loops, multi paths or paths.  A unit
    // caught in a cycle of units loses only its edge (see edge_level).  The
    // top shell is never cut; the two shells below it and wall loops only at
    // such edges, as decided by the user.
    // Edge refinement: the samples of a unit within edge_band of the other
    // units of a cycle become separate units (one per contiguous run along a
    // path, then 1 mm, 0.25 mm chunks and single samples); the rest of the
    // unit stays whole.
    constexpr double edge_band = 1.5;
    constexpr int    max_level = 4;     // 4: single samples
    std::vector<int> edge_level(all.size(), 0);  // 0: part of its whole unit
    auto chunk_length = [](int l) { return l <= 1 ? 1e30 : scaled<double>(l == 2 ? 1. : l == 3 ? 0.25 : 0.01); };
    // All shells are first planned whole.  Only if a lower shell takes part
    // in a cycle, the lower shells are planned in height bands, starting as
    // early as possible (after every layer below them, +0.03 mm interpolation
    // margin): hidden under the top shell, they may be interrupted, as decided
    // by the user.  The top shell always stays whole.
    std::vector<int> earliest(all.size());
    bool banded = false;
    auto compute_earliest = [&]() {
        std::vector<std::pair<double, int>> tops;
        for (const Layer *layer : layers)
            tops.emplace_back(layer->print_z, int(layer->id()));
        std::sort(tops.begin(), tops.end());
        for (size_t i = 0; i < all.size(); ++ i) {
            earliest[i] = base[i];
            const ExtrusionPath &path = *sampled[size_t(all[i].path)].path;
            if (! banded || ! path.nonplanar_source || path.distance_to_top < 0.001f)
                continue;
            auto it = std::upper_bound(tops.begin(), tops.end(), std::make_pair(all[i].z + 0.03, std::numeric_limits<int>::max()));
            if (it != tops.begin())
                earliest[i] = std::min(base[i], 2 * std::prev(it)->second + 1);
        }
    };
    compute_earliest();
    std::vector<int> unit_of(all.size());
    // Samples that must follow sample t: material obstructing its tool
    // position, and material resting on it.  Computed on demand and never
    // stored per sample pair (wide toolhead boxes give millions of pairs).
    // `wanted` filters candidates before the exact test; `found` may see a
    // sample more than once.
    auto visit_followers = [&](int t, auto &&wanted, auto &&found, bool with_boxes = true) {
        const Sample &s0 = all[size_t(t)];
        auto check = [&](int m) {
            if (m != t && wanted(m) && blocks(all[size_t(m)], s0))
                found(m);
        };
        const double r = reach(t);
        if (r > 0)
            grid.visit_z(s0.x, s0.y, r, s0.z + block_dz_min, std::numeric_limits<double>::max(), z_of, check);
        if (with_boxes)
            visit_boxes(t, check);
        grid.visit_z(s0.x, s0.y, 2. * s0.half_width, s0.z + 0.1 - 1e-6, s0.z + 0.35 + 1e-6, z_of, [&](int r2) {
            const Sample &s1 = all[size_t(r2)];
            // Stacked, not a neighbouring bead on a slope: within the
            // overlap distance a 12 degree slope rises less than 0.1 mm.
            if (r2 != t && wanted(r2) && s1.z - s0.z > 0.1 && s1.z - s0.z < 0.35 &&
                std::hypot(s1.x - s0.x, s1.y - s0.y) < 0.5 * (s1.half_width + s0.half_width))
                found(r2);
        });
    };
    // Units already known to follow the unit being collected (by unit index).
    std::vector<int> collected_for;
    // Coarse cells grouped by unit (rebuilt per attempt): the highest material
    // of a group decides whether its samples can obstruct a toolhead box at all,
    // and a unit already collected is skipped as a whole.
    struct CellGroup { int unit; double zmax; int begin, end; };
    std::vector<std::vector<CellGroup>> cell_groups(coarse.cell_count());
    std::vector<int> cell_samples;
    // Units under the toolhead boxes at sample t that follow unit u (exact:
    // blocks() decides per sample; the rings are visited separately).
    auto collect_box_dependents = [&](int t, int u, std::vector<int> &out, const std::vector<char> *only = nullptr) {
        if (model.boxes.empty())
            return;
        const Sample &s0 = all[size_t(t)];
        double lowest_floor = std::numeric_limits<double>::max();
        for (const NonplanarClearanceModel::Box &b : model.boxes)
            lowest_floor = std::min(lowest_floor, s0.z + b.bottom - model.safety_mm);
        if (zmax <= lowest_floor)
            return;
        // Only cells that hold samples (the others are empty).
        for (double cx = std::max(std::floor((s0.x + box_x_min - 0.5) / coarse_cell), double(coarse.x0()));
             cx <= std::min(std::floor((s0.x + box_x_max + 0.5) / coarse_cell), double(coarse.x1())); cx += 1.)
            for (double cy = std::max(std::floor((s0.y + box_y_min - 0.5) / coarse_cell), double(coarse.y0()));
                 cy <= std::min(std::floor((s0.y + box_y_max + 0.5) / coarse_cell), double(coarse.y1())); cy += 1.) {
                const int key = coarse_key((cx + 0.5) * coarse_cell, (cy + 0.5) * coarse_cell);
                if (key < 0 || cell_groups[size_t(key)].empty() || coarse_zmax[size_t(key)] <= lowest_floor)
                    continue;
                for (const CellGroup &g : cell_groups[size_t(key)]) {
                    if (g.unit == u || collected_for[size_t(g.unit)] == u || g.zmax <= lowest_floor ||
                        (only != nullptr && ! (*only)[size_t(g.unit)]))
                        continue;
                    bool covered = false;
                    for (const NonplanarClearanceModel::Box &b : boxes_by_bottom) {
                        if (g.zmax <= s0.z + b.bottom - model.safety_mm)
                            break;
                        if (cx >= std::floor((s0.x + b.x_min - 0.5) / coarse_cell) && cx <= std::floor((s0.x + b.x_max + 0.5) / coarse_cell) &&
                            cy >= std::floor((s0.y + b.y_min - 0.5) / coarse_cell) && cy <= std::floor((s0.y + b.y_max + 0.5) / coarse_cell)) {
                            covered = true;
                            break;
                        }
                    }
                    if (! covered)
                        continue;
                    for (int k = g.begin; k < g.end && all[size_t(cell_samples[size_t(k)])].z > s0.z + block_dz_min; ++ k)
                        if (cell_samples[size_t(k)] != t && blocks(all[size_t(cell_samples[size_t(k)])], s0)) {
                            collected_for[size_t(g.unit)] = u;
                            out.push_back(g.unit);
                            break;
                        }
                }
            }
    };
    // visit_followers(t, [unit_of[m] == unit && extra(m)], found) with the same
    // result, but the toolhead boxes test only the samples of `unit` in each
    // covered cell (its cell group) instead of every sample there.
    auto visit_unit_followers = [&](int t, int unit, auto &&extra, auto &&found) {
        const Sample &s0 = all[size_t(t)];
        auto check = [&](int m) {
            if (m != t && unit_of[size_t(m)] == unit && extra(m) && blocks(all[size_t(m)], s0))
                found(m);
        };
        const double r = reach(t);
        if (r > 0)
            grid.visit_z(s0.x, s0.y, r, s0.z + block_dz_min, std::numeric_limits<double>::max(), z_of, check);
        if (! model.boxes.empty()) {
            double lowest_floor = std::numeric_limits<double>::max();
            for (const NonplanarClearanceModel::Box &b : model.boxes)
                lowest_floor = std::min(lowest_floor, s0.z + b.bottom - model.safety_mm);
            if (zmax > lowest_floor)
                for (double cx = std::max(std::floor((s0.x + box_x_min - 0.5) / coarse_cell), double(coarse.x0()));
                     cx <= std::min(std::floor((s0.x + box_x_max + 0.5) / coarse_cell), double(coarse.x1())); cx += 1.)
                    for (double cy = std::max(std::floor((s0.y + box_y_min - 0.5) / coarse_cell), double(coarse.y0()));
                         cy <= std::min(std::floor((s0.y + box_y_max + 0.5) / coarse_cell), double(coarse.y1())); cy += 1.) {
                        const int k = coarse_key((cx + 0.5) * coarse_cell, (cy + 0.5) * coarse_cell);
                        if (k < 0 || ! coarse_used[size_t(k)] || coarse_zmax[size_t(k)] <= lowest_floor)
                            continue;
                        // Same cell coverage as visit_boxes (highest material of the cell).
                        const double cell_zmax = coarse_zmax[size_t(k)];
                        bool covered = false;
                        for (const NonplanarClearanceModel::Box &b : boxes_by_bottom) {
                            if (cell_zmax <= s0.z + b.bottom - model.safety_mm)
                                break;
                            if (cx >= std::floor((s0.x + b.x_min - 0.5) / coarse_cell) && cx <= std::floor((s0.x + b.x_max + 0.5) / coarse_cell) &&
                                cy >= std::floor((s0.y + b.y_min - 0.5) / coarse_cell) && cy <= std::floor((s0.y + b.y_max + 0.5) / coarse_cell)) {
                                covered = true;
                                break;
                            }
                        }
                        if (! covered)
                            continue;
                        // Groups of a cell are sorted by unit; samples of a group by descending height.
                        const std::vector<CellGroup> &groups = cell_groups[size_t(k)];
                        const auto g = std::lower_bound(groups.begin(), groups.end(), unit,
                            [](const CellGroup &a, int u) { return a.unit < u; });
                        if (g == groups.end() || g->unit != unit)
                            continue;
                        for (int q = g->begin; q < g->end && all[size_t(cell_samples[size_t(q)])].z > s0.z + block_dz_min; ++ q)
                            check(cell_samples[size_t(q)]);
                    }
        }
        grid.visit_z(s0.x, s0.y, 2. * s0.half_width, s0.z + 0.1 - 1e-6, s0.z + 0.35 + 1e-6, z_of, [&](int r2) {
            const Sample &s1 = all[size_t(r2)];
            if (r2 != t && unit_of[size_t(r2)] == unit && extra(r2) && s1.z - s0.z > 0.1 && s1.z - s0.z < 0.35 &&
                std::hypot(s1.x - s0.x, s1.y - s0.y) < 0.5 * (s1.half_width + s0.half_width))
                found(r2);
        });
    };
    std::vector<int> unit_slot, unit_base;
    std::vector<std::vector<int>> members;
    std::vector<std::vector<int>> dependents;   // units that must follow, cached
    std::vector<char> dependents_known;
    std::vector<std::string> conflicts;
    // First conflict for the message: samples of two units that must each
    // precede the other (-1: none).
    int conflict_a = -1, conflict_b = -1;
    // Dependents carried across attempts.  Which units follow u is a purely
    // geometric relation of their samples (blocks() and the stacking test use
    // positions and widths only), so it stays valid for every unit whose
    // members are unchanged; a refinement only splits the units of one cycle.
    // raw: dependents before the `dropped` filter (applied per attempt).
    // pending: the list misses the units changed by the last refinement.
    // NONPLANAR_PLAN_VERIFY=1: every carried list is checked against a fresh one.
    const bool verify_dependents = std::getenv("NONPLANAR_PLAN_VERIFY") != nullptr;
    std::vector<std::vector<int>> raw, old_raw, old_members;
    std::vector<char> raw_known, pending, old_known, changed;
    std::vector<int> old_unit_of;
    size_t refined_units = 0;
    // Access edges of a cycle that do not hold without sampling slack and
    // safety margin, keyed by the first samples of both units.
    std::set<std::pair<int, int>> dropped;
    size_t dropped_edges = 0;
    for (int attempt = 0;; ++ attempt) {
        throw_if_canceled();
        // Units.
        {
            old_members = std::move(members);
            old_raw     = std::move(raw);
            old_known   = std::move(raw_known);
            for (size_t o = 0; o < old_known.size(); ++ o)
                if (pending[o])
                    old_known[o] = 0;                       // not completed: recompute
            old_unit_of = unit_of;
            std::map<std::tuple<int, int, long, int>, int> shells;
            std::map<const void*, int> entities;
            std::map<std::tuple<long, int, long>, int> chunks;
            long edge_run = 0;
            int next = 0;
            for (size_t i = 0; i < all.size(); ++ i) {
                const Sampled &src = sampled[size_t(all[i].path)];
                // Contiguous edge samples of one path form one run.
                if (edge_level[i] > 0 && ! (i > 0 && all[i - 1].path == all[i].path && edge_level[i - 1] > 0))
                    ++ edge_run;
                if (edge_level[i] > 0) {
                    const auto key = std::make_tuple(edge_run, edge_level[i], long(all[i].s / chunk_length(edge_level[i])));
                    unit_of[i] = chunks.try_emplace(key, next).first->second;
                } else if (src.path->nonplanar_source) {
                    // Top shell: one unit.  Lower shells: one unit per height band.
                    const auto key = std::make_tuple(src.layer, src.path->source_surface_id,
                        std::lround(src.path->distance_to_top * 1000.f), earliest[i]);
                    unit_of[i] = shells.try_emplace(key, next).first->second;
                } else {
                    unit_of[i] = entities.try_emplace(src.entity, next).first->second;
                }
                if (unit_of[i] == next)
                    ++ next;
            }
            members.assign(size_t(next), {});
            unit_slot.assign(size_t(next), 0);
            unit_base.assign(size_t(next), 0);
            for (size_t i = 0; i < all.size(); ++ i) {
                members[size_t(unit_of[i])].push_back(int(i));
                unit_base[size_t(unit_of[i])] = base[i];
                unit_slot[size_t(unit_of[i])] = earliest[i];
                all[i].slot = earliest[i];
            }
            dependents.assign(size_t(next), {});
            dependents_known.assign(size_t(next), 0);
            collected_for.assign(size_t(next), -1);
            for (std::vector<CellGroup> &groups : cell_groups)
                groups.clear();
            {
                // Within a group: descending height (the box test stops below its bound).
                std::vector<std::tuple<int, int, double, int>> order;
                order.reserve(all.size());
                for (size_t i = 0; i < all.size(); ++ i)
                    order.emplace_back(coarse_key(all[i].x, all[i].y), unit_of[i], - all[i].z, int(i));
                std::sort(order.begin(), order.end());
                cell_samples.resize(order.size());
                for (size_t k = 0; k < order.size(); ++ k) {
                    cell_samples[k] = std::get<3>(order[k]);
                    const double z = all[size_t(cell_samples[k])].z;
                    std::vector<CellGroup> &groups = cell_groups[std::get<0>(order[k])];
                    if (k > 0 && std::get<0>(order[k - 1]) == std::get<0>(order[k]) && std::get<1>(order[k - 1]) == std::get<1>(order[k])) {
                        groups.back().zmax = std::max(groups.back().zmax, z);
                        groups.back().end  = int(k) + 1;
                    } else
                        groups.push_back({ std::get<1>(order[k]), z, int(k), int(k) + 1 });
                }
            }
            // Carry the dependents of unchanged units over (old -> new unit ids).
            raw.assign(size_t(next), {});
            raw_known.assign(size_t(next), 0);
            pending.assign(size_t(next), 0);
            changed.assign(size_t(next), 1);
            std::vector<int> new_of(old_members.size(), -1);
            if (attempt > 0)
                for (int u = 0; u < next; ++ u) {
                    const int o = old_unit_of[size_t(members[size_t(u)].front())];
                    if (old_members[size_t(o)] == members[size_t(u)]) {
                        new_of[size_t(o)] = u;
                        changed[size_t(u)] = 0;
                    }
                }
            for (int u = 0; u < next; ++ u) {
                if (changed[size_t(u)])
                    continue;
                const int o = old_unit_of[size_t(members[size_t(u)].front())];
                if (! old_known[size_t(o)])
                    continue;
                for (int v : old_raw[size_t(o)]) {
                    if (new_of[size_t(v)] >= 0)
                        raw[size_t(u)].push_back(new_of[size_t(v)]);
                    else
                        pending[size_t(u)] = 1;             // v was split
                }
                std::sort(raw[size_t(u)].begin(), raw[size_t(u)].end());
                raw_known[size_t(u)] = 1;
            }
        }
        // Units that must be printed after unit u: material obstructing the
        // tool at u's samples, and material resting on them.
        // Fresh: every unit; pending: only the changed units (the others are
        // carried over).  Exact: the same existence test as a fresh list.
        auto collect_dependents = [&](int u, bool only_changed, std::vector<int> &out) {
            // A unit found once is not tested again for further samples
            // (collected_for holds the collecting unit, reset per attempt).
            for (int t : members[size_t(u)]) {
                visit_followers(t,
                    [&](int m) { const int v = unit_of[size_t(m)]; return v != u && collected_for[size_t(v)] != u && (! only_changed || changed[size_t(v)]); },
                    [&](int m) { const int v = unit_of[size_t(m)]; if (collected_for[size_t(v)] != u) { collected_for[size_t(v)] = u; out.push_back(v); } },
                    false);
                collect_box_dependents(t, u, out, only_changed ? &changed : nullptr);
            }
        };
        auto dependents_of = [&](int u) -> const std::vector<int>& {
            if (! dependents_known[size_t(u)]) {
                std::vector<int> &list = raw[size_t(u)];
                const bool carried = raw_known[size_t(u)];
                if (! carried) {
                    collect_dependents(u, false, list);
                    std::sort(list.begin(), list.end());
                    raw_known[size_t(u)] = 1;
                } else if (pending[size_t(u)]) {
                    for (int v : list)
                        collected_for[size_t(v)] = u;
                    collect_dependents(u, true, list);
                    std::sort(list.begin(), list.end());
                    pending[size_t(u)] = 0;
                }
                if (carried && verify_dependents) {
                    std::vector<int> saved = collected_for, fresh;
                    std::fill(collected_for.begin(), collected_for.end(), -1);
                    collect_dependents(u, false, fresh);
                    std::sort(fresh.begin(), fresh.end());
                    collected_for = std::move(saved);
                    if (fresh != list)
                        throw Slic3r::RuntimeError("Nonplanar deposition order: carried dependents differ from a fresh computation (attempt " +
                                                   std::to_string(attempt + 1) + ", unit " + std::to_string(u) + ")");
                }
                for (int v : list)
                    if (! dropped.count({ members[size_t(u)].front(), members[size_t(v)].front() }))
                        dependents[size_t(u)].push_back(v);
                dependents_known[size_t(u)] = 1;
            }
            return dependents[size_t(u)];
        };
        // Emission order is (slot, base); equal keys are unordered.
        auto unit_after = [&](int a, int b) {
            return unit_slot[size_t(a)] > unit_slot[size_t(b)] ||
                (unit_slot[size_t(a)] == unit_slot[size_t(b)] && unit_base[size_t(a)] > unit_base[size_t(b)]);
        };
        // Earliest slot in which v is emitted after u.  Moved material is
        // emitted at the end of a layer (odd slot) in ascending base order.
        auto slot_after = [&](int u, int v) {
            const int su = unit_slot[size_t(u)];
            if (su % 2 == 0)
                return su + 1;
            return unit_base[size_t(v)] > unit_base[size_t(u)] ? su : su + 2;
        };

        // Early failure (first attempt): a top shell T and a planar sample p
        // that strictly block each other, p not already after T.  T is never
        // cut, p never becomes finer than itself, strict edges are never
        // dropped, and the search below is the planner's own ring and stacking
        // search, so every attempt would find a cycle of T and p's unit: the
        // plan fails in any case, only after all other conflicts.  Not complete
        // (rings and stacking only); nothing found changes nothing.
        if (attempt == 0) {
            auto rests_on = [](const Sample &upper, const Sample &lower) {
                return upper.z - lower.z > 0.1 && upper.z - lower.z < 0.35 &&
                    std::hypot(upper.x - lower.x, upper.y - lower.y) < 0.5 * (upper.half_width + lower.half_width);
            };
            const double below_margin = std::min(block_dz_min, 0.1 - 1e-6);
            std::set<std::pair<int, int>> tried;               // (top unit, planar sample)
            for (size_t T = 0; T < members.size() && conflict_a < 0; ++ T) {
                const int t0 = members[T].front();
                if (! i_is_conformal(t0))
                    continue;
                const ExtrusionPath &tp = *sampled[size_t(all[size_t(t0)].path)].path;
                if (! (tp.nonplanar_source && tp.distance_to_top < 0.001f))
                    continue;
                double top_zmax = -std::numeric_limits<double>::max();
                for (int t : members[T])
                    top_zmax = std::max(top_zmax, all[size_t(t)].z);
                // p must be able to lie under T (B below): p.z < max z of T - margin.
                const double p_zmax = top_zmax - below_margin + 1e-6;
                for (int t : members[T]) {
                    if (conflict_a >= 0)
                        break;
                    throw_if_canceled();
                    const Sample &st = all[size_t(t)];
                    auto candidate = [&](int p) {
                        if (conflict_a >= 0 || i_is_conformal(p) || ! tried.insert({ int(T), p }).second)
                            return;
                        const int v = unit_of[size_t(p)];
                        if (unit_after(v, int(T)))
                            return;                                // regular order already satisfies it
                        const Sample &sp = all[size_t(p)];
                        // B: T strictly obstructs p, or rests on it.
                        bool back = false;
                        const double rp = reach(p);
                        if (rp > 0)
                            grid.visit_z(sp.x, sp.y, rp, sp.z + block_dz_min, std::numeric_limits<double>::max(), z_of, [&](int m) {
                                back = back || (m != p && unit_of[size_t(m)] == int(T) && blocks(all[size_t(m)], sp, true));
                            });
                        if (! back)
                            grid.visit_z(sp.x, sp.y, 2. * sp.half_width, sp.z + 0.1 - 1e-6, sp.z + 0.35 + 1e-6, z_of, [&](int m) {
                                back = back || (m != p && unit_of[size_t(m)] == int(T) && rests_on(all[size_t(m)], sp));
                            });
                        if (back) {
                            conflict_a = t;
                            conflict_b = p;
                        }
                    };
                    // A: p strictly obstructs the tool at t, or rests on it.
                    const double r = reach(t);
                    if (r > 0)
                        grid.visit_z(st.x, st.y, r, st.z + block_dz_min, p_zmax, z_of, [&](int p) {
                            if (p != t && ! i_is_conformal(p) && blocks(all[size_t(p)], st, true))
                                candidate(p);
                        });
                    grid.visit_z(st.x, st.y, 2. * st.half_width, st.z + 0.1 - 1e-6, std::min(st.z + 0.35 + 1e-6, p_zmax), z_of, [&](int p) {
                        if (p != t && ! i_is_conformal(p) && rests_on(all[size_t(p)], st))
                            candidate(p);
                    });
                }
            }
            if (conflict_a >= 0) {
                conflicts.emplace_back(describe(all[size_t(conflict_b)], "planar material") + " and " +
                    describe(all[size_t(conflict_a)], "top shell") + " strictly obstruct each other (early check)");
                break;
            }
        }

        std::vector<int> parent(members.size(), -1);
        std::vector<int> worklist;
        std::vector<int> cycle;
        // Initially only conformal shells can be preceded by material that
        // obstructs them; the regular order satisfies everything else.
        for (size_t u = 0; u < members.size(); ++ u)
            if (i_is_conformal(members[u].front()))
                worklist.push_back(int(u));
        size_t visited = 0;
        while (! worklist.empty() && cycle.empty()) {
            if ((++ visited & 255) == 0)
                throw_if_canceled();
            const int u = worklist.back();
            worklist.pop_back();
            for (int v : dependents_of(u)) {
                if (unit_after(v, u))
                    continue;
                // v must follow u.  If v already caused u (directly or not),
                // the units form a cycle and cannot be ordered uncut.
                for (int w = u, steps = 0; w != -1 && steps < 100000; w = parent[size_t(w)], ++ steps)
                    if (w == v) {
                        for (int c = u; c != v; c = parent[size_t(c)])
                            cycle.push_back(c);
                        cycle.push_back(v);
                        break;
                    }
                if (! cycle.empty())
                    break;
                unit_slot[size_t(v)] = slot_after(u, v);
                parent[size_t(v)] = u;
                worklist.push_back(v);
            }
        }
        if (cycle.empty())
            break;
        if (! banded) {
            bool lower_shell = false;
            for (int c : cycle) {
                const ExtrusionPath &path = *sampled[size_t(all[size_t(members[size_t(c)].front())].path)].path;
                lower_shell |= path.nonplanar_source && path.distance_to_top > 0.001f;
            }
            if (lower_shell) {
                banded = true;
                compute_earliest();
                std::fill(edge_level.begin(), edge_level.end(), 0);
                dropped.clear();
                refined_units = 0;
                dropped_edges = 0;
                BOOST_LOG_TRIVIAL(info) << "Nonplanar deposition order: a lower shell is in a cycle; planning the lower shells in height bands";
                continue;
            }
        }
        // A cycle that cannot be refined (top shell and single chunks only)
        // has no admissible order without cutting the top shell.
        bool progress = false;
        // Refine the edges of the planar and lower-shell units of the cycle.
        for (size_t k = 0; k < cycle.size(); ++ k) {
            throw_if_canceled();
            const int c = cycle[k];
            const int i0 = members[size_t(c)].front();
            const Sampled &src = sampled[size_t(all[size_t(i0)].path)];
            if (src.path->nonplanar_source && src.path->distance_to_top < 0.001f)
                continue;                                   // top shell: never cut
            if (members[size_t(c)].size() <= 1)
                continue;
            bool all_edge = true;
            for (int t : members[size_t(c)])
                all_edge &= edge_level[size_t(t)] > 0;
            if (all_edge) {
                // Already an edge unit: cut it finer.
                if (edge_level[size_t(i0)] < max_level) {
                    for (int t : members[size_t(c)])
                        ++ edge_level[size_t(t)];
                    progress = true;
                    ++ refined_units;
                }
                continue;
            }
            // Samples of c that take part in an edge of the cycle: c follows
            // its leader cycle[k+1], and cycle[k-1] follows c.
            std::set<int> involved;
            const int leader   = cycle[(k + 1) % cycle.size()];
            const int follower = cycle[(k + cycle.size() - 1) % cycle.size()];
            // The cycle enters c at the samples that follow the leader and
            // leaves it at the samples the follower depends on.  Cutting off
            // the smaller of the two sets separates them: c no longer both
            // follows the leader and precedes the follower as one unit.
            std::set<int> entering, leaving;
            for (int t : members[size_t(leader)])
                visit_unit_followers(t, c, [](int) { return true; },
                                     [&](int m) { entering.insert(m); });
            for (int t : members[size_t(c)])
                visit_unit_followers(t, follower, [&](int) { return ! leaving.count(t); },
                                     [&](int) { leaving.insert(t); });
            if (entering.empty() || (! leaving.empty() && leaving.size() < entering.size()))
                involved = leaving;
            else
                involved = entering;
            // Widen along the paths by edge_band so the cut pieces are runs.
            bool marked = false;
            for (int t : members[size_t(c)]) {
                if (edge_level[size_t(t)] > 0)
                    continue;
                for (int m : involved)
                    if (all[size_t(m)].path == all[size_t(t)].path && std::abs(all[size_t(m)].s - all[size_t(t)].s) < scaled<double>(edge_band)) {
                        edge_level[size_t(t)] = 1;
                        marked = true;
                        break;
                    }
            }
            if (marked) {
                progress = true;
                ++ refined_units;
            }
        }
        if (! progress) {
            // Cycle edges are "c follows parent(c)", and "v follows u" closed it.
            // Drop access edges that do not hold without slack; support stays.
            auto holds_strictly_needed = [&](int u, int v) {
                for (int t : members[size_t(u)])
                    for (int m : members[size_t(v)]) {
                        const Sample &st = all[size_t(t)], &sm = all[size_t(m)];
                        if (blocks(sm, st, true))
                            return true;
                        if (sm.z - st.z > 0.1 && sm.z - st.z < 0.35 &&
                            std::hypot(sm.x - st.x, sm.y - st.y) < 0.5 * (sm.half_width + st.half_width))
                            return true;
                    }
                return false;
            };
            const size_t n = cycle.size();
            for (size_t k = 0; k < n; ++ k) {
                // cycle[k] follows cycle[k+1] (its parent); the last follows the first.
                const int follower = cycle[k], leader = cycle[(k + 1) % n];
                if (! holds_strictly_needed(leader, follower) &&
                    dropped.insert({ members[size_t(leader)].front(), members[size_t(follower)].front() }).second) {
                    progress = true;
                    ++ dropped_edges;
                }
            }
        }
        if (! progress) {
            // Witness of each cycle edge for the diagnosis.
            const size_t n = cycle.size();
            for (size_t k = 0; k < n && conflicts.size() < 8; ++ k) {
                const int follower = cycle[k], leader = cycle[(k + 1) % n];
                for (int t : members[size_t(leader)]) {
                    bool found = false;
                    for (int m : members[size_t(follower)]) {
                        const Sample &st = all[size_t(t)], &sm = all[size_t(m)];
                        const bool access = blocks(sm, st, true);
                        const bool rests  = sm.z - st.z > 0.1 && sm.z - st.z < 0.35 &&
                            std::hypot(sm.x - st.x, sm.y - st.y) < 0.5 * (sm.half_width + st.half_width);
                        if (access || rests) {
                            if (conflict_a < 0) {
                                conflict_a = t;
                                conflict_b = m;
                            }
                            conflicts.emplace_back(describe(sm, i_is_conformal(m) ? "conformal shell" : "planar material") +
                                (access ? " obstructs the tool at " : " rests on ") +
                                describe(st, i_is_conformal(t) ? "conformal shell" : "planar material"));
                            found = true;
                            break;
                        }
                    }
                    if (found)
                        break;
                }
            }
        }
        if (! progress) {
            if (conflict_a < 0 && cycle.size() >= 2) {
                conflict_a = members[size_t(cycle[0])].front();
                conflict_b = members[size_t(cycle[1])].front();
            }
            if (conflicts.empty())
            for (int c : cycle)
                if (conflicts.size() < 8)
                    conflicts.emplace_back(describe(all[size_t(members[size_t(c)].front())],
                        i_is_conformal(members[size_t(c)].front()) ? "conformal shell" : "planar material"));
            break;
        }
        BOOST_LOG_TRIVIAL(info) << "Nonplanar deposition order: cycle of " << cycle.size()
            << " units resolved by refining wall loops or dropping marginal access edges (attempt " << attempt + 1 << ")";
    }
    for (size_t i = 0; i < all.size(); ++ i)
        all[i].slot = unit_slot[size_t(unit_of[i])];

    // Diagnostics: NONPLANAR_PLAN_DEBUG="x,y,radius" in object coordinates.
    if (const char *debug = std::getenv("NONPLANAR_PLAN_DEBUG")) {
        double dx = 0, dy = 0, dr = 0;
        if (std::sscanf(debug, "%lf,%lf,%lf", &dx, &dy, &dr) == 3) {
            for (size_t i = 0; i < all.size(); ++ i)
                if (std::hypot(all[i].x - dx, all[i].y - dy) <= dr)
                    BOOST_LOG_TRIVIAL(error) << "plan sample " << i << (i >= first_conformal ? " conformal" : " planar")
                        << " x=" << all[i].x << " y=" << all[i].y << " z=" << all[i].z << " layer=" << all[i].layer
                        << " base=" << base[i] << " slot=" << all[i].slot << " unit=" << unit_of[i] << " edge=" << edge_level[i]
                        << " path=" << all[i].path_id;
        }
    }

    if (! conflicts.empty()) {
        // The usual cause is a target surface edge that meanders up a slope
        // close to the nonplanar angle; a smaller angle moves the edge onto
        // flatter ground (propblade3: fails at 12 and 11 degrees, slices at 10).
        std::string details = "Nonplanar deposition order: these units must each precede and follow one another: ";
        for (size_t i = 0; i < conflicts.size(); ++ i)
            details += (i ? "; " : "") + conflicts[i];
        BOOST_LOG_TRIVIAL(error) << details;
        // What the user sees in the preview: top surface, lower shell, walls, infill.
        auto kind = [&](int i) -> std::string {
            const ExtrusionPath &path = *sampled[size_t(all[size_t(i)].path)].path;
            if (path.nonplanar_source)
                return path.distance_to_top < 0.001f ? "nonplanar top surface" : "nonplanar shell below the top surface";
            return is_perimeter(path.role()) ? "walls" : "infill";
        };
        const double angle = object.config().nonplanar_layers_angle.value;
        std::string message = "Nonplanar slicing failed";
        if (conflict_a >= 0) {
            const Sample &a = all[size_t(conflict_a)];
            const std::string ka = kind(conflict_a), kb = kind(conflict_b);
            message += nonplanar_location(a.z, size_t(std::max(0, a.layer))) + ": no print order avoids a hotend collision there. " +
                (ka == kb ? "Two parts of the " + ka : "The " + ka + " and the " + kb) +
                " would each have to be printed before the other.";
        } else
            message += ": no print order avoids a hotend collision.";
        char hint[160];
        std::snprintf(hint, sizeof(hint), " Lower \"Maximum nonplanar angle\" to %g° or less and slice again.", nonplanar_suggested_angle(angle));
        message += hint;
        throw Slic3r::SlicingError(message, object.id().id);
    }

    // Per path: one slot, or (refined wall loops only) a slot change halfway
    // between consecutive samples.
    for (size_t i = 0; i < all.size();) {
        size_t j = i;
        while (j < all.size() && all[j].path == all[i].path)
            ++ j;
        const int regular = 2 * all[i].layer;
        bool moved = false;
        for (size_t k = i; k < j; ++ k)
            moved |= all[k].slot != regular;
        if (moved) {
            bool earlier = false;
            for (size_t k = i; k < j; ++ k)
                earlier |= all[k].slot < regular;
            ++ (earlier ? result.advanced_paths : result.deferred_paths);
            result.deferred_samples += j - i;
            const Points pts = sampled[size_t(all[i].path)].path->polyline.to_polyline().points;
            NonplanarDeferral::PathPlan plan { pts.front(), pts[1], pts[pts.size() - 2], pts.back(), all[j - 1].s, {} };
            plan.breaks.emplace_back(0., all[i].slot);
            for (size_t k = i + 1; k < j; ++ k)
                if (all[k].slot != all[k - 1].slot)
                    plan.breaks.emplace_back(0.5 * (all[k - 1].s + all[k].s), all[k].slot);
            if (plan.breaks.size() > 1)
                ++ result.cut_paths;
            result.layers[size_t(all[i].layer)][all[i].path_id].push_back(std::move(plan));
        }
        i = j;
    }
    result.refined_units = refined_units;
    BOOST_LOG_TRIVIAL(info) << "Nonplanar deposition order: " << result.conformal_samples << " conformal and "
        << result.planar_samples << " planar samples; " << result.deferred_paths << " paths ("
        << result.deferred_samples << " samples) moved, " << result.cut_paths << " planar paths cut in "
        << result.refined_units << " refined wall units, " << dropped_edges << " marginal access edges dropped"
        << (banded ? ", lower shells in height bands" : ", all shells whole");
    return result;
}

void NonplanarHeightMap::clear()
{
    m_fine.h.clear();
    m_mid.h.clear();
    m_coarse.h.clear();
    m_max_z = -1e9;
}

void NonplanarHeightMap::allocate()
{
    for (auto [grid, cell] : { std::make_pair(&m_fine, 0.25), std::make_pair(&m_mid, 0.5), std::make_pair(&m_coarse, 2.) }) {
        grid->cell = cell;
        grid->n    = int(std::lround(extent / cell));
        grid->h.assign(size_t(grid->n) * size_t(grid->n), -1e9f);
    }
}

bool NonplanarHeightMap::Grid::index(double x, double y, int &ix, int &iy) const
{
    ix = int(std::floor((x - origin) / cell));
    iy = int(std::floor((y - origin) / cell));
    return ix >= 0 && iy >= 0 && ix < n && iy < n;
}

static double distance_to_segment(const Vec2d &p, const Vec2d &a, const Vec2d &b)
{
    const Vec2d  d  = b - a;
    const double l2 = d.squaredNorm();
    const double t  = l2 > 0. ? std::clamp((p - a).dot(d) / l2, 0., 1.) : 0.;
    return (a + t * d - p).norm();
}

// Pieces of at most `step` mm along the polyline.
static std::vector<std::pair<Vec2d, Vec2d>> pieces(const std::vector<Vec2d> &path, double step)
{
    std::vector<std::pair<Vec2d, Vec2d>> out;
    for (size_t i = 1; i < path.size(); ++ i) {
        const Vec2d a = path[i - 1], b = path[i];
        const int   n = std::max(1, int(std::ceil((b - a).norm() / step)));
        for (int k = 0; k < n; ++ k)
            out.emplace_back(a + (b - a) * (double(k) / n), a + (b - a) * (double(k + 1) / n));
    }
    if (path.size() == 1)
        out.emplace_back(path.front(), path.front());
    return out;
}

void NonplanarHeightMap::deposit(const Vec2d &a, const Vec2d &b, double z, double half_width)
{
    if (m_fine.h.empty())
        this->allocate();
    m_max_z = std::max(m_max_z, z);
    const double reach = half_width + m_fine.cell * std::sqrt(0.5);
    for (const auto &[pa, pb] : pieces({ a, b }, 1.)) {
        int ix0, iy0, ix1, iy1;
        m_fine.index(std::min(pa.x(), pb.x()) - reach, std::min(pa.y(), pb.y()) - reach, ix0, iy0);
        m_fine.index(std::max(pa.x(), pb.x()) + reach, std::max(pa.y(), pb.y()) + reach, ix1, iy1);
        ix0 = std::max(ix0, 0); iy0 = std::max(iy0, 0);
        ix1 = std::min(ix1, m_fine.n - 1); iy1 = std::min(iy1, m_fine.n - 1);
        for (int iy = iy0; iy <= iy1; ++ iy)
            for (int ix = ix0; ix <= ix1; ++ ix) {
                const Vec2d c(origin + (ix + 0.5) * m_fine.cell, origin + (iy + 0.5) * m_fine.cell);
                if (distance_to_segment(c, pa, pb) > reach)
                    continue;
                for (Grid *grid : { &m_fine, &m_mid, &m_coarse }) {
                    int gx, gy;
                    if (grid->index(c.x(), c.y(), gx, gy)) {
                        float &h = grid->h[size_t(gy) * size_t(grid->n) + size_t(gx)];
                        h = std::max(h, float(z));
                    }
                }
            }
    }
}

double NonplanarHeightMap::max_in_rect(const Grid &grid, double x0, double y0, double x1, double y1) const
{
    int ix0, iy0, ix1, iy1;
    grid.index(x0, y0, ix0, iy0);
    grid.index(x1, y1, ix1, iy1);
    ix0 = std::max(ix0, 0); iy0 = std::max(iy0, 0);
    ix1 = std::min(ix1, grid.n - 1); iy1 = std::min(iy1, grid.n - 1);
    double out = -1e9;
    for (int iy = iy0; iy <= iy1; ++ iy)
        for (int ix = ix0; ix <= ix1; ++ ix)
            out = std::max(out, double(grid.at(ix, iy)));
    return out;
}

double NonplanarHeightMap::travel_height(const std::vector<Vec2d> &path, const NonplanarClearanceModel &model, double min_z) const
{
    double       z      = min_z;
    const double safety = model.safety_mm;
    if (m_fine.h.empty() || m_max_z + safety <= z)
        return z;
    // Tip and cone; a travel gets no process-contact allowance.
    std::vector<NonplanarClearanceModel::Ring> rings = model.rings();
    rings.front().bottom = 0.;
    const double half_diagonal = m_fine.cell * std::sqrt(0.5);
    const double reach         = rings.back().radius + half_diagonal;
    for (const auto &[a, b] : pieces(path, 2.)) {
        int ix0, iy0, ix1, iy1;
        m_fine.index(std::min(a.x(), b.x()) - reach, std::min(a.y(), b.y()) - reach, ix0, iy0);
        m_fine.index(std::max(a.x(), b.x()) + reach, std::max(a.y(), b.y()) + reach, ix1, iy1);
        ix0 = std::max(ix0, 0); iy0 = std::max(iy0, 0);
        ix1 = std::min(ix1, m_fine.n - 1); iy1 = std::min(iy1, m_fine.n - 1);
        for (int iy = iy0; iy <= iy1; ++ iy)
            for (int ix = ix0; ix <= ix1; ++ ix) {
                const double h = m_fine.at(ix, iy);
                if (h + safety <= z)
                    continue;
                const Vec2d  c(origin + (ix + 0.5) * m_fine.cell, origin + (iy + 0.5) * m_fine.cell);
                const double d = distance_to_segment(c, a, b);
                // Ring bottoms grow with their radius: the narrowest ring
                // reaching the cell is the lowest one over it.
                for (const NonplanarClearanceModel::Ring &ring : rings)
                    if (d <= ring.radius + half_diagonal) {
                        z = std::max(z, h - ring.bottom + safety);
                        break;
                    }
            }
    }
    // Heater block and toolhead body, swept along the path.
    for (const NonplanarClearanceModel::Box &box : model.boxes) {
        if (m_max_z - box.bottom + safety <= z)
            continue;
        const bool  large = box.x_max - box.x_min > 20.;
        const Grid &grid  = large ? m_coarse : m_mid;
        for (const auto &[a, b] : pieces(path, large ? 4. : 1.)) {
            const double h = this->max_in_rect(grid,
                std::min(a.x(), b.x()) + box.x_min, std::min(a.y(), b.y()) + box.y_min,
                std::max(a.x(), b.x()) + box.x_max, std::max(a.y(), b.y()) + box.y_max);
            z = std::max(z, h - box.bottom + safety);
        }
    }
    return z;
}

} // namespace Slic3r
