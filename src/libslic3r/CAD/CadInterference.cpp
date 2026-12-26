#include "CadDocument.hpp"

#include <BRepAlgoAPI_Common.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>

#include <tbb/parallel_for.h>

#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace Slic3r {

bool CadDocument::interference_parallel()
{
    // The switch is a debug knob, so resolve it once instead of on every call.
    static const bool enabled = [] {
        const char* const value = std::getenv("ORCA_CAD_PAR_INTERFERENCE");
        return value == nullptr || std::strcmp(value, "0") != 0;
    }();
    return enabled;
}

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

    // A boolean that fails on one pair must not lose the report for the others.
    const auto volume_of = [](const TopoDS_Shape& a, const TopoDS_Shape& b) -> double {
        try {
            BRepAlgoAPI_Common common(a, b);
            common.Build();
            if (!common.IsDone()) return 0.0;
            const TopoDS_Shape s = common.Shape();
            if (s.IsNull()) return 0.0;
            GProp_GProps props;
            BRepGProp::VolumeProperties(s, props);
            return std::abs(props.Mass());
        } catch (const Standard_Failure&) {
            return 0.0;
        }
    };

    std::vector<double> volumes(pairs.size(), 0);
    if (interference_parallel()) {
        // BRepAlgoAPI_Common can retune the tolerances of the sub-shapes it is handed and
        // bodies share sub-shapes between pairs, so each task works on its own copies.
        tbb::parallel_for(std::size_t(0), volumes.size(),
                          [this, &pairs, &volumes, &volume_of](std::size_t k) {
            // A failing copy skips this pair, like a failing boolean, and must not escape the task.
            try {
                const TopoDS_Shape a = BRepBuilderAPI_Copy(bodies[pairs[k].i].shape).Shape();
                const TopoDS_Shape b = BRepBuilderAPI_Copy(bodies[pairs[k].j].shape).Shape();
                volumes[k] = volume_of(a, b);
            } catch (const Standard_Failure&) {
                volumes[k] = 0.0;
            }
        });
    }
    else {
        for (std::size_t k = 0; k < pairs.size(); ++k)
            volumes[k] = volume_of(bodies[pairs[k].i].shape, bodies[pairs[k].j].shape);
    }

    for (std::size_t k = 0; k < pairs.size(); ++k) {
        // Bodies that merely touch share a face and enclose no volume, so the
        // threshold is what separates contact from interference.
        if (volumes[k] > min_volume) out.push_back({pairs[k].i, pairs[k].j, volumes[k]});
    }
    return out;
}

} // namespace Slic3r
