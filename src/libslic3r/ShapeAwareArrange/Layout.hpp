#ifndef slic3r_ShapeAwareArrange_Layout_hpp_
#define slic3r_ShapeAwareArrange_Layout_hpp_

// A layout being built on a Scene, and the placement moves every strategy shares.

#include "Exact.hpp"
#include "Raster.hpp"
#include "Scene.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

struct Placed
{
    int         plate    = -1;
    const Pose *pose     = nullptr;
    Point       t        = Point(0, 0);
    bool        drop_cal = false;
    Mask        cells;  // Layer T, board coordinates
    Mask        hcells; // Layer H, board coordinates, when the scene has objects with supports
    // The grown shape's rings at its pose, shared between copies of a layout.
    std::shared_ptr<const Rings> world_rings;
    BoundingBox                  world_bb;      // of the grown shape
    BoundingBox                  world_hull_bb; // of the Layer H hull
};

struct PlateState
{
    Board            tboard; // Layer T cells of everything on the plate
    Board            cboard; // Layer H cells of everything on the plate (with supports in the scene only)
    Board            sboard; // Layer H cells of what has supports
    std::vector<int> items;  // placement order
    BoundingBox      pile;
    double           used    = 0.; // area of the grown shapes placed
    uint64_t         version = 0;  // bumped on every change
};

struct Layout
{
    std::vector<Placed>       placed; // per scene item
    std::map<int, PlateState> plates;
    // Searches that found nothing, by item class (poses, obstacles, angles, search flags) and plate,
    // with the plate version they failed at: the same search fails again until the plate changes.
    std::map<std::tuple<const void *, const void *, int, int, int64_t>, uint64_t> failed;
};

// The lexicographic objective, smaller is better: unarranged items, plates, earlier plates fuller,
// smaller piles, piles nearer the alignment anchor, heights clustered by plate, fewer filaments per plate.
struct Objective
{
    int                  unplaced  = 0;
    int                  plates    = 0;
    std::vector<int64_t> fill;          // negated area per plate, mm^2
    int64_t              pile      = 0; // mm^2
    int64_t              anchor    = 0; // mm, pile centers to the alignment anchor
    int64_t              height    = 0; // 0.1 mm, height spread per plate
    int64_t              extruders = 0;
    bool operator<(const Objective &o) const;
};

// Deterministic generator, the same on every platform.
struct Rng
{
    uint64_t state;
    explicit Rng(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ULL + 0x632BE59BD9B4E019ULL) {}
    uint64_t next();
    size_t   below(size_t n) { return n == 0 ? 0 : size_t(next() % n); }
};

class Placer
{
public:
    Placer(const Scene &scene, const Budget &budget) : m_sc(scene), m_budget(budget) {}

    PlateState &plate_state(Layout &l, int plate) const;
    // Whether the item may join the plate by its materials.
    bool        admissible(const Layout &l, int item, int plate) const;
    // Whether everything on the plate may share it by its materials.
    bool        plate_valid(const Layout &l, int plate) const;
    // Places an item on a plate: raster search over its angles (the wide set too when `wide`),
    // then the exact contact search when the raster finds nothing and `exact`. Returns whether placed.
    bool place(Layout &l, int item, int plate, bool wide, bool exact, bool drop_cal) const;
    // Places on the earliest plate that takes it, retrying without calibration regions when no
    // empty plate takes it. Returns whether placed.
    bool place_anywhere(Layout &l, int item, bool exact) const;
    // Removes the items, refreshing each plate once.
    void remove_many(Layout &l, const std::vector<int> &items) const;
    void commit(Layout &l, int item, int plate, const Pose &pose, const Point &t, bool drop_cal) const;

    // Slides toward the bed's lower left corner until stuck. Returns the final translation.
    Point slide(const Layout &l, int item, int plate, const Pose &pose, Point t, bool drop_cal) const;
    // Exact checks of a pose against the bed, the obstacles applying to it and every object on the plate.
    bool certify(const Layout &l, int item, int plate, const Pose &pose, const Point &t, bool drop_cal, bool with_placed = true) const;

    Objective score(const Layout &l) const;
    double    candidate_score(const PlateState &ps, const BoundingBox &bb) const;
    // Moves a placed item to `t` without touching the plate's cells; rebuild_plate() refreshes them.
    void      repose(Layout &l, int item, const Point &t) const;
    void      rebuild_plate(Layout &l, int plate) const;
    struct Candidate
    {
        bool        found = false;
        double      score = 0.;
        const Pose *pose  = nullptr;
        Point       t;
    };
    // The best few raster candidates, best first.
    struct Shortlist
    {
        static constexpr size_t SIZE = 3;
        std::vector<Candidate>  best;
        void                    offer(const Candidate &c);
    };
    // The exact contact search: from the corners of everything on the plate, slid into place.
    Candidate exact_search(Layout &l, int item, int plate, const std::vector<double> &angles, bool drop_cal) const;
    // The lower left stable free anchors of `f` for `pose`, offered to `list` by score.
    void      scan(const Bitmap &f, const Pose &pose, const PlateState &ps, Shortlist &list) const;
    void      scan_row(const Bitmap &f, int j, const Pose &pose, const PlateState &ps, Shortlist &list) const;
    // A lower bound of candidate_score() over every pose of `pose` on anchor row py.
    double    row_bound(const PlateState &ps, const Pose &pose, int py) const;
    // Slides the shortlisted candidates into contact and keeps the best that certifies.
    Candidate refine(Layout &l, int item, int plate, const Shortlist &list, bool drop_cal) const;
    // The raster layers an item's pose is tested by on a plate.
    std::vector<Layer> layers(const Item &it, const Pose &pose, const PlateState &ps, const Board &hb) const;
    // Throws Canceled when the user canceled.
    void      check_cancel() const;
    const Budget &budget() const { return m_budget; }
    void      compact(Layout &l) const;
    void      align(Layout &l) const;

private:
    Candidate raster_search(Layout &l, int item, int plate, const std::vector<double> &angles, bool drop_cal) const;
    bool      plate_is_empty(const Layout &l, int plate) const;

    const Scene  &m_sc;
    const Budget &m_budget;
};

struct Canceled
{};

}}}} // namespace Slic3r::arrangement::shape_aware::detail

#endif // slic3r_ShapeAwareArrange_Layout_hpp_
