#ifndef slic3r_ShapeAwareArrange_Scene_hpp_
#define slic3r_ShapeAwareArrange_Scene_hpp_

// The immutable scene of a shape-aware arrange, shared read-only by every strategy thread, and the
// per-strategy mutable layout built on it.
//
// Every item has two layers of geometry. Layer T, its true silhouette grown by its inflation, is what
// it keeps apart from other objects by. Layer H, the convex hull of its whole arrange polygon (parts
// below the bed included) grown the same, is what it keeps inside the bed and out of keep-out areas
// by, as Print::validate() checks them. An object with supports or a raft keeps apart from the others
// by Layer H, and so does any object next to it.

#include "Exact.hpp"
#include "Raster.hpp"

#include "libslic3r/Arrange.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "libslic3r/libslic3r.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

// An item's geometry at one absolute angle, the pivot at the origin.
struct Pose
{
    double      angle = 0.;
    ExPolygons  dil;         // Layer T: true shape grown by the item's inflation
    ExPolygons  shrunk;      // dil eroded by the certification tolerance
    BoundingBox bb;          // of dil
    Rings       rings;       // of dil
    Polygon     hull;        // Layer H: convex hull of dil and of the grown arrange polygon
    ExPolygons  hull_shrunk; // hull eroded by the certification tolerance
    BoundingBox hull_bb;
    Rings       hull_rings;
    BoundingBox raw_bb;      // of the shape and the arrange polygon, not grown
    Mask        mt, mh;      // cells of dil and hull, anchored at the pivot
    double      area = 0.;   // of dil, scaled units squared
};

// Lazily built poses of one item class (same shape, arrange polygon and inflation). Thread safe.
class PoseSet
{
public:
    PoseSet(ExPolygons base, Polygon hull_base, coord_t inflation, coord_t cell, std::vector<std::pair<double, ExPolygons>> posed = {});
    // The pose at the canonical angle of `angle`'s bucket, the same whichever angle of the bucket asked first.
    const Pose       &get(double angle) const;
    const ExPolygons &base() const { return m_base; }
    const Polygon    &base_hull() const { return m_base_hull; }
    double            base_area() const { return m_area; }
    coord_t           inflation() const { return m_inflation; }
    // Absolute angles allowed by exact posed shapes, empty when the shape turns rigidly.
    std::vector<double> posed_angles() const;

private:
    ExPolygons                                 m_base;
    Polygon                                    m_hull_base; // the arrange polygon at rotation 0
    Polygon                                    m_base_hull;
    double                                     m_area = 0.;
    coord_t                                    m_inflation, m_cell;
    std::vector<std::pair<double, ExPolygons>> m_posed;
    mutable std::mutex                         m_mutex;
    mutable std::map<int64_t, std::unique_ptr<Pose>> m_cache;
};

// Angles closer than a nanoradian are one bucket.
int64_t angle_key(double angle);

// The arrange bed with true geometry.
struct BedGeom
{
    enum Kind { Box, Circle, Poly } kind = Box;
    BoundingBox box;           // Box
    Point       center;        // Circle
    double      radius = 0.;   // Circle
    ExPolygons  region;        // Poly
    Rings       region_rings;  // Poly
    BoundingBox bb;
    double      area = 0.;     // scaled units squared

    static BedGeom make_box(const BoundingBox &b);
    static BedGeom make_circle(const Point &c, double r);
    static BedGeom make_poly(const ExPolygons &region);

    bool     contains(const Polygon &hull) const;
    coord_t  slide(const Polygon &hull, const Rings &hull_rings, int axis, int sign) const;
    // The bed as polygons; a circle by an inscribed one, so that its outside covers the circle's.
    Polygons inside() const;
    Polygons outside(const BoundingBox &around) const;
};

// Whether a scaled length fits the arithmetic on a bed: finite, and at most 10 m, far below where
// coordinates and the cells of the search raster overflow.
bool measurable(double length);
bool measurable(const Point &p);

// The geometry of a bed, the deferred margin applied; none for an infinite bed, for one with no room
// left and for one whose sizes or margins are not measurable().
std::optional<BedGeom> bed_geom(const BedShape &bed, const ArrangeParams &params, bool deferred);

// A fixed obstacle tested against an item's Layer H.
struct Obstacle
{
    ExPolygons            dil;
    ExPolygons            shrunk;
    BoundingBox           bb;
    Rings                 rings;
    const ArrangePolygon *src         = nullptr;
    bool                  calibration = false; // dropped when an item fits no empty plate otherwise
    bool                  conditional = false; // bed exclusion applying by nozzle and Z range
};

// A fixed real object, tested by Layer T, or by Layer H when it or the item has supports.
struct FixedObject
{
    ExPolygons            dil, shrunk;
    BoundingBox           bb;
    Rings                 rings;
    Polygon               hull;
    ExPolygons            hull_shrunk;
    BoundingBox           hull_bb;
    Rings                 hull_rings;
    bool                  support = false;
    const ArrangePolygon *src     = nullptr;
};

// What stays put on one plate.
struct PlateStatic
{
    std::vector<Obstacle>                    obstacles;
    std::vector<FixedObject>                 objects;
    std::vector<std::pair<coord_t, coord_t>> towers; // Y spans of compacted prime towers
    Board                                    tboard; // Layer T cells of the fixed objects
    Board                                    cboard; // Layer H cells of the fixed objects (with supports in the scene only)
    Board                                    sboard; // Layer H cells of the fixed objects with supports
    // Equal for plates whose obstacles and towers are the same, so an item failing on one empty plate
    // fails on the others.
    uint64_t                                 signature = 0;
};

// One item to arrange.
struct Item
{
    size_t                    input   = 0;
    const ArrangePolygon     *ap      = nullptr;
    std::shared_ptr<PoseSet>  poses;
    bool                      valid   = false;
    bool                      tall    = false; // must keep out of a compacted tower's Y span
    bool                      support = false; // keeps apart by Layer H
    double                    area    = 0.;    // mm^2 of the shape
    std::vector<double>       angles1, angles2;
    std::vector<int>          extruders;       // sorted, unique
};

// The search budget: a hard wall-clock deadline for the whole job and the user's cancel.
struct Budget
{
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::function<bool()>                 stop;
    // Canceled by the user, or out of time.
    bool expired() const;
    bool canceled() const { return stop && stop(); }
};

// Whether objects can share a plate: their filament temperature types are compatible, and unless
// several materials may share a plate, one of them uses every filament the others use.
bool materials_valid(const std::vector<const ArrangePolygon *> &on_plate, bool allow_multi_materials);

class Scene
{
public:
    Scene(const ArrangePolygons &items, const ArrangePolygons &fixed, BedGeom bed, const ArrangeParams &params);

    const ArrangeParams     &params() const { return m_params; }
    const Grid              &grid() const { return m_grid; }
    const BedGeom           &bed() const { return m_bed; }
    const std::vector<Item> &items() const { return m_items; }
    int                      plate_limit() const { return m_plate_limit; }
    // The last plate holding anything fixed of its own: every later plate has the same obstacles.
    int                      last_fixed_plate() const { return m_last_fixed_plate; }
    bool                     any_support() const { return m_any_support; }
    bool                     any_calibration() const { return m_any_calibration; }

    const PlateStatic &plate(int idx) const;
    // Cells forbidden to an item's hull on a plate: outside the bed, the obstacles applying to it, and
    // for a tall item the compacted towers' Y spans.
    const Board &hboard(int plate, const Item &item, bool drop_calibration) const;
    bool         applies(const Obstacle &o, const Item &item, bool drop_calibration) const;
    coord_t      tower_clearance() const;

    // The rasterized cells of a shape placed at `t`, in board coordinates.
    Mask cells(const ExPolygons &dil, const Point &t) const;
    Mask cells(const Polygon &hull, const Point &t) const;

private:
    void build_plate(int idx, PlateStatic &out) const;

    ArrangeParams                    m_params;
    BedGeom                          m_bed;
    Grid                             m_grid;
    std::vector<Item>                m_items;
    const ArrangePolygons           &m_fixed;
    ArrangePolygons                  m_every_plate; // excluded and non-preferred regions of the params
    int                              m_plate_limit      = 1;
    int                              m_last_fixed_plate = -1;
    bool                             m_any_support      = false;
    bool                             m_any_calibration  = false;
    mutable std::mutex               m_mutex;
    mutable std::map<int, std::unique_ptr<PlateStatic>> m_plates;
    mutable std::map<std::string, std::unique_ptr<Board>> m_hboards;
};

// The shape an item nests by: its footprint, or its polygon when it has none.
ExPolygons item_shape(const ArrangePolygon &ap);
// The shape at an absolute angle for posed footprints, else empty.
std::vector<std::pair<double, ExPolygons>> item_posed(const ArrangePolygon &ap);

// An item's geometry where it is placed, as the checks see it: its shape at its pose (the posed
// footprint at its rotation when there is one), grown by its inflation, and its Layer H hull.
struct PlacedGeometry
{
    ExPolygons  shape;  // at its pose, not grown
    ExPolygons  dil;
    BoundingBox bb;     // of dil
    Polygon     hull;   // Layer H, grown
    BoundingBox raw_bb; // of the shape and the arrange polygon at its pose, not grown
    coord_t     inflation = 0;
};
PlacedGeometry placed_geometry(const ArrangePolygon &ap);

}}}} // namespace Slic3r::arrangement::shape_aware::detail

#endif // slic3r_ShapeAwareArrange_Scene_hpp_
