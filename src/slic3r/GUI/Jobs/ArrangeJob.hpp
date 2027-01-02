#ifndef ARRANGEJOB_HPP
#define ARRANGEJOB_HPP


#include "libslic3r/Point.hpp"
#include <map>
#include "libslic3r/Polygon.hpp"
#include <exception>
#include <optional>
#include <set>
#include <vector>

#include "Job.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/IMEXArrange.hpp"

namespace Slic3r {

class ModelInstance;
class ModelObject;

namespace GUI {

class Plater;
class PartPlate;

void set_arrange_polygon_bed_exclusion_extruders(arrangement::ArrangePolygon &polygon,
                                                  const ModelObject &object,
                                                  const PartPlate &plate,
                                                  const DynamicPrintConfig &config);

class ArrangeJob : public Job
{
    using ArrangePolygon = arrangement::ArrangePolygon;
    using ArrangePolygons = arrangement::ArrangePolygons;

    //BBS: add locked logic
    ArrangePolygons m_selected, m_unselected, m_unprintable, m_locked;
    std::vector<ModelInstance*> m_unarranged;
    std::map<int, ArrangePolygons> m_selected_groups;   // groups of selected items for sequential printing
    std::vector<int> m_uncompatible_plates;  // plate indices with different printing sequence than global

    // IMEX zone snapshot, taken on the main thread in prepare().
    //
    // process() runs on the worker thread (see Job::process). PartPlate::imex_primary_zone() is
    // non-const and calls ensure_imex_zones(), which reads wxGetApp().preset_bundle -- main-thread
    // GUI state -- on every call, and on a cache miss calls calc_imex_zones(), which destroys and
    // rebuilds std::vector<GLModel> members. ~GLModel issues glDeleteBuffers/glDeleteVertexArrays,
    // and no GL context is current on the worker, while the GUI thread may be painting those same
    // vectors from GLCanvas3D::on_paint. (imex_collision_zones() is itself const and merely reads
    // the member -- but it is only valid once imex_primary_zone() has warmed the cache, so it
    // cannot be moved off the main thread on its own.) Snapshotting plain geometry here keeps
    // every one of those touches on the main thread.
    //
    // The zones are stored already converted to plate-local coordinates, which is the space the
    // arranger works in.
    ImexArrangeInput m_imex;

    // Shape-aware arrangement: where each selected item sat before arranging, by its itemid from
    // prepare(), in plate-local coordinates on its arranger bed. An item that fits nowhere stays
    // there, so nothing arranged may land on it.
    std::map<int, ArrangePolygon> m_home;
    // No layout passed the exact check: nothing moves.
    bool m_failed = false;

    arrangement::ArrangeParams params;
    int current_plate_index = 0;
    Polygon bed_poly;
    Plater *m_plater;

    // BBS: add flag for whether on current part plate
    bool only_on_partplate{false};

    // clear m_selected and m_unselected, reserve space for next usage
    void clear_input();

    // Prepare the selected and unselected items separately. If nothing is
    // selected, behaves as if everything would be selected.
    void prepare_selected();

    void prepare_all();

    //BBS:prepare the items from current selected partplate
    void prepare_partplate();
    void prepare_wipe_tower();
    void prepare_belt_regions(int num_plates);
    void prepare_imex_zones();

    ArrangePolygon prepare_arrange_polygon(void *instance, const PartPlate *mapping_plate = nullptr);
    // Shape-aware arrangement only: checks the final layout with the items left unarranged where they
    // were, and arranges again, or by convex hulls, when it does not pass. `homes` by m_selected index;
    // `bedpts` is the bed m_selected was arranged on, `legacy_bedpts` the convex hull arranger's.
    void settle(const std::vector<std::optional<ArrangePolygon>> &homes, const ArrangePolygons &before, const Points &bedpts,
                const Points &legacy_bedpts, const ImexArranger &imex);

protected:

    void check_unprintable();

public:

    void prepare();

    void process(Ctl &ctl) override;

    ArrangeJob();

    int status_range() const
    {
        // ensure finalize() is called after all operations in process() is finished.
        return int(m_selected.size() + m_unprintable.size() + 1);
    }

    void finalize(bool canceled, std::exception_ptr &e) override;
};

// The prime tower of the plate being sliced, to arrange around. A tower compacted by "No sparse
// layers" comes grown by the clearance the objects in placed need from it, which is then recorded in
// params; the inflation they will get counts towards it, so leave placed empty when they get none,
// and the tower keeps the whole toolhead radius.
std::optional<arrangement::ArrangePolygon> get_wipe_tower_arrangepoly(const Plater &, arrangement::ArrangeParams &params,
                                                                      const arrangement::ArrangePolygons &placed = {});

// The gap between logical beds in the x axis expressed in ratio of
// the current bed width.
static const constexpr double LOGICAL_BED_GAP = 1. / 5.;

//BBS: add sudoku-style strides for x and y
// Stride between logical beds
double bed_stride_x(const Plater* plater);
double bed_stride_y(const Plater* plater);

arrangement::ArrangeParams init_arrange_params(Plater *p);

class PartPlate;
// The IDEX/IQEX zones of `plates`, in order, read on the UI thread so that the arrange never touches
// PartPlate's IMEX cache from a worker; Arrange and shape-aware Fill bed share it.
ImexArrangeInput capture_imex_zones(const std::vector<PartPlate *> &plates, bool adds_plates);

// The prime tower a plate would get for `extruder_ids`, as an arrange obstacle on bed `plate_index`.
arrangement::ArrangePolygon estimate_wipe_tower_info(int plate_index, std::set<int> &extruder_ids);

// Orca: a prime tower compacted by "No sparse layers" stays low, so the toolhead comes down beside it
// at every tool change. The objects in placed have to keep from it the clearance
// compacted_tower_arrange_clearance() gives, as they do from one another when printing by object, so
// the arranger is given the tower grown by that much, less the gap it keeps around those objects
// anyway. params.compacted_tower says whether the tower is compacted at all; once grown,
// params.compacted_tower_growth holds by how much (scaled) the polygon now reaches past the tower's
// own zone, which the arranger needs to find the tower's Y span again.
void grow_compacted_wipe_tower(arrangement::ArrangePolygon &ap, arrangement::ArrangeParams &params, const arrangement::ArrangePolygons &placed);

}} // namespace Slic3r::GUI

#endif // ARRANGEJOB_HPP
