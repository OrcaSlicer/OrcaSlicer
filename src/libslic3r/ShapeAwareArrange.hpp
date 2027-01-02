#ifndef slic3r_ShapeAwareArrange_hpp_
#define slic3r_ShapeAwareArrange_hpp_

// Shape-aware arrangement: nests items by their true silhouettes, concavities and holes included,
// instead of by their convex hulls. arrangement::arrange() dispatches here when
// ArrangeParams::shape_aware is set and the plate qualifies (see enabled()); anything else, and
// any failure in here, falls back to the convex hull arranger unchanged.
//
// The search runs on a coarse occupancy raster that only ever over-covers the shapes, so it never
// accepts an overlap; every pose is then slid into exact contact along the bed axes and certified
// with Clipper on the real (scaled integer) geometry before it is returned. Objects are checked
// against each other by their true silhouettes, unless one of the two has supports or a raft, which
// reach past the silhouette: then by their convex hulls. The bed, the prime tower, exclusion and IMEX
// keep-out areas, the clumping detection area and calibration regions are checked against the convex
// hull of an object's whole arrange polygon, as Print::validate() checks them.

#include "libslic3r/Arrange.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
class ModelInstance;
class ModelObject;
class TriangleMesh;

namespace arrangement {

// Immutable inputs of a footprint: shared meshes with the transformation from mesh to the
// get_arrange_polygon() frame. Captured where the Model may be read (the UI thread in the GUI),
// then built anywhere, as ModelVolume's own caches must not be touched from worker threads.
struct ArrangeFootprintSource
{
    struct Part
    {
        std::shared_ptr<const TriangleMesh> mesh;
        Transform3d                         trafo = Transform3d::Identity();
    };
    std::vector<Part> parts;
    // Close Holes slicing fills every hole, so nothing may nest in one.
    bool close_holes = false;
};

// The model parts of `instance` with their transformations; negative volumes and modifiers are
// left out, so a blind pocket never becomes a hole another part could nest in.
std::shared_ptr<const ArrangeFootprintSource> capture_footprint_source(const ModelInstance &instance,
                                                                        const DynamicPrintConfig &config);

// Projects the source to the XY plane. A part reaching below the bed is cut at Z = 0 when its mesh
// is closed, and projected whole otherwise. The result is grown outward by a small tolerance and then
// simplified to at most 256 points per contour, so it contains the real silhouette.
std::shared_ptr<const ArrangeFootprint> build_footprint(const ArrangeFootprintSource &source,
                                                        const std::function<void()> &throw_on_cancel = {});

// Builds the footprint of every item with a source and none yet, in parallel, sharing it between
// items with the same meshes and transformation. Returns false when canceled.
bool build_footprints(ArrangePolygons &items, const std::function<bool()> &stop = {});

// The silhouette of an object's model parts under `trafo`, as build_footprint() projects them but not
// grown: with a PrintObject's trafo(), which holds the filament shrinkage compensation, what
// Print::validate() compares once two convex hulls meet, shifted to each instance.
ExPolygons object_silhouette(const ModelObject &object, const Transform3d &trafo, bool close_holes);

namespace shape_aware {

// How an item may turn. Inherit takes the policy from ArrangeParams::allow_rotations. The legacy
// ArrangePolygon::allowed_rotations and locked_plate fields are not read anywhere and mean nothing here.
enum class RotationMode { Inherit, Fixed, ExplicitDeltas, Automatic };

struct RotationPolicy
{
    RotationMode        mode         = RotationMode::Inherit;
    double              original_yaw = 0.; // absolute radians
    std::vector<double> allowed_deltas;    // ExplicitDeltas only
};

RotationPolicy rotation_policy(const ArrangePolygon &item, const ArrangeParams &params);

// Absolute angles to try. Tier 1 is the default search, tier 2 the wider one for an item that does
// not fit and for lattice discovery, tier 3 the local polish around `around`.
std::vector<double> angle_schedule(const RotationPolicy &policy, const ExPolygons &shape, int tier, double around = 0.);

// Whether the shape-aware arranger handles these parameters at all: by-layer, not belt, opt-in.
bool enabled(const ArrangeParams &params);

// A bed as the shape-aware arranger and its checks see it, with the rules of BuildVolume: a box only
// when the polygon fills its bounding box, a circle only when every vertex lies on it and no edge cuts
// into it by more than 3 mm; anything else stays the polygon it is.
struct BedShape
{
    enum Kind { Infinite, Box, Circle, Poly } kind = Infinite;
    BoundingBox box;         // Box
    Point       center;      // Circle
    double      radius = 0.; // Circle, scaled
    Polygon     poly;        // Poly, counter-clockwise
};
BedShape classify_bed(const Points &bed);

// Whether anything is left of the bed once its margin is taken, when `shrink_deferred` tells it has yet
// to be. False also for an infinite bed and for sizes or margins that are not finite or past 10 m.
bool has_room(const BedShape &bed, const ArrangeParams &params, bool shrink_deferred);

// Whether arrange() should pass a non-box bed without the bed margin, which the shape-aware arranger
// then applies with true geometry (a smaller circle, a Clipper erosion keeping every region).
bool defers_bed_shrink(const Points &bed, const ArrangeParams &params);

// Time spent per phase of one shape-aware arrange, in milliseconds.
struct Timings
{
    double scene = 0., construct = 0., improve = 0., compact = 0., align = 0., total = 0.;
};

// How a shape-aware arrange is run.
struct Control
{
    // The job's hard deadline, job_deadline() from the start of the search when not given. The search
    // returns the best layout found by then; the user's cancel stays params.stopcondition.
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    // Set, when given, to whether the deadline passed before every item left unarranged was tried to
    // the end: a larger layout may exist, so this one is not to be used as finished.
    bool *cut_incomplete = nullptr;
    // Filled in when given.
    Timings *timings = nullptr;
};

// The longest an arrange or fill takes, verification included, and the part of it kept for
// verifying and choosing between the layouts found.
constexpr double TIME_LIMIT_S     = 5.0;
constexpr double VERIFY_RESERVE_S = 0.75;
// When the search of a job starting now has to end.
std::chrono::steady_clock::time_point job_deadline();

// Arranges `items` around `fixed` on a bed, one given by its points as classify_bed() sees it.
// `shrink_deferred` tells that the bed margin has yet to be applied (see defers_bed_shrink()).
// Returns false when canceled by the user, leaving the items untouched; throws on internal failure.
bool arrange(ArrangePolygons &items, const ArrangePolygons &fixed, const BedShape &bed, const ArrangeParams &params,
             bool shrink_deferred, const Control &control = {});

// Fills bed 0 with as many copies of `templ` as fit around `fixed`, at most `max_copies`. Returns the
// copies placed, each a copy of `templ` with its translation, rotation, bed_idx 0 and itemid 0..k-1,
// and checked by verify(); empty when canceled. Never calls params.on_packed. Points is the bed as
// get_shrink_bedpts() gives it.
ArrangePolygons fill_bed(const ArrangePolygon &templ, const ArrangePolygons &fixed, const Points &bed,
                         const ArrangeParams &params, size_t max_copies = 100000, const Control &control = {});

// Geometric upper bound of fill_bed(): the free bed area over the area of the copy grown by its
// inflation, which copies never share. Rounded so that it never undercounts.
size_t fill_bed_upper_bound(const ArrangePolygon &templ, const ArrangePolygons &fixed, const Points &bed);

// Independent exact check of a finished layout with the rules above, materials included: returns one
// line per violation, none for a valid layout. `bed` as given to arrange(); `shrink_deferred` as for
// arrange().
std::vector<std::string> verify(const ArrangePolygons &items, const ArrangePolygons &fixed, const BedShape &bed,
                                const ArrangeParams &params, bool shrink_deferred = false);
std::vector<std::string> verify(const ArrangePolygons &items, const ArrangePolygons &fixed, const Points &bed,
                                const ArrangeParams &params, bool shrink_deferred = false);

} // namespace shape_aware
} // namespace arrangement
} // namespace Slic3r

#endif // slic3r_ShapeAwareArrange_hpp_
