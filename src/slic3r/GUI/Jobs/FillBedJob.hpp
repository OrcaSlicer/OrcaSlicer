#ifndef FILLBEDJOB_HPP
#define FILLBEDJOB_HPP

#include "ArrangeJob.hpp"
#include "slic3r/GUI/Jobs/Job.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/IMEXArrange.hpp"
#include "libslic3r/Point.hpp"
#include <exception>

namespace Slic3r { namespace GUI {

class Plater;

class FillBedJob : public Job
{
    int     m_object_idx = -1;
    // ORCA: Source instance of the copies.
    int     m_instance_idx = 0;

    using ArrangePolygon  = arrangement::ArrangePolygon;
    using ArrangePolygons = arrangement::ArrangePolygons;

    ArrangePolygons m_selected;
    ArrangePolygons m_unselected;
    //BBS: add partplate related logic
    ArrangePolygons m_locked;;

    Points m_bedpts;

    arrangement::ArrangeParams params;

    int m_status_range = 0;
    Plater *m_plater;

    bool m_instances;

    // Shape-aware fill: everything that stays on the plate, in plate-local coordinates, the copy to
    // repeat, the plate's IDEX/IQEX zones, and the plate's origin (scaled) to put the copies back in
    // world coordinates.
    bool             m_shape_aware = false;
    ArrangePolygons  m_fill_fixed;
    ArrangePolygon   m_fill_template;
    ImexArrangeInput m_imex;
    Point            m_plate_origin{0, 0};

    // The convex hull fill's speculative copies, made only when it runs.
    ArrangePolygon m_copy_template;
    int            m_needed_items = 0;
    void           add_fill_copies();

    // Fills the plate with shape-aware arrangement. Returns false to fill as before.
    bool process_shape_aware(Ctl &ctl);

public:

    void prepare();
    void process(Ctl &ctl) override;

    FillBedJob(bool instances = false);

    int status_range() const
    {
        return m_status_range;
    }

    void finalize(bool canceled, std::exception_ptr &e) override;
};

}} // namespace Slic3r::GUI

#endif // FILLBEDJOB_HPP
