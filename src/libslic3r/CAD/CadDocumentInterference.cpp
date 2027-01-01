#include "CadDocument.hpp"

#include <BRepAlgoAPI_Common.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>

#include <tbb/parallel_for.h>

#include <cmath>
#include <cstddef>
#include <vector>

namespace Slic3r {

std::vector<CadDocument::Interference> CadDocument::check_interference(double min_volume) const
{
    std::vector<Interference> out;
    const int n = int(bodies.size());

    struct Pair { int i; int j; };
    std::vector<Pair> pairs;
    for (int i = 0; i < n; ++i) {
        if (bodies[i].shape.IsNull() || is_sheet_shape(bodies[i].shape)) continue;
        for (int j = i + 1; j < n; ++j) {
            if (bodies[j].shape.IsNull() || is_sheet_shape(bodies[j].shape)) continue;
            pairs.push_back({i, j});
        }
    }

    // BRepAlgoAPI_Common can retune the tolerances of the sub-shapes it is handed and bodies share
    // sub-shapes between pairs, so each task works on its own copies.
    std::vector<double> volumes(pairs.size(), 0);
    tbb::parallel_for(std::size_t(0), pairs.size(), [this, &pairs, &volumes](std::size_t k) {
        // A failing copy or boolean skips this pair and must not escape the task.
        try {
            BRepAlgoAPI_Common common(BRepBuilderAPI_Copy(bodies[pairs[k].i].shape).Shape(),
                                      BRepBuilderAPI_Copy(bodies[pairs[k].j].shape).Shape());
            common.Build();
            if (!common.IsDone()) return;
            const TopoDS_Shape s = common.Shape();
            if (s.IsNull()) return;
            GProp_GProps props;
            BRepGProp::VolumeProperties(s, props);
            volumes[k] = std::abs(props.Mass());
        } catch (const Standard_Failure&) {
        }
    });

    for (std::size_t k = 0; k < pairs.size(); ++k) {
        // Bodies that merely touch share a face and enclose no volume, so the
        // threshold is what separates contact from interference.
        if (volumes[k] > min_volume) out.push_back({pairs[k].i, pairs[k].j, volumes[k]});
    }
    return out;
}

} // namespace Slic3r
