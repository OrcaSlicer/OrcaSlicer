#ifndef ARRANGEJOB_HPP
#define ARRANGEJOB_HPP


#include <map>
#include "libslic3r/Polygon.hpp"
#include <exception>
#include <optional>
#include <vector>

#include "Job.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/IMEXArrange.hpp"
#include "libslic3r/PlateArrangeScope.hpp"
#include "libslic3r/Point.hpp"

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

    arrangement::ArrangeParams params;
    int current_plate_index = 0;
    Polygon bed_poly;
    Plater *m_plater;

    // BBS: add flag for whether on current part plate
    bool only_on_partplate{false};
    // Which plates are packed; an independent plate is packed alone, on its own bed, and
    // its result placed at its workspace origin, snapshotted on the main thread.
    PlateArrangeScope m_scope;
    Vec2d m_plate_origin{Vec2d::Zero()};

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
// As above; `one_plate` takes the current plate's own print sequence.
arrangement::ArrangeParams init_arrange_params(Plater *p, bool one_plate);

}} // namespace Slic3r::GUI

#endif // ARRANGEJOB_HPP
