#include "PlateArrangeScope.hpp"

#include "Arrange.hpp"
#include "BoundingBox.hpp"
#include "Point.hpp"

#include <cstddef>
#include <vector>

namespace Slic3r {

PlateArrangeScope plate_arrange_scope(bool independent_plates, bool whole_workspace, int active_plate)
{
    PlateArrangeScope scope;
    scope.own_bed = independent_plates;
    if (independent_plates || !whole_workspace)
        scope.plate = active_plate;
    return scope;
}

void place_on_own_bed(arrangement::ArrangePolygons& items, const Vec2d& plate_origin)
{
    const Vec2crd origin = scaled(plate_origin);
    for (arrangement::ArrangePolygon& item : items) {
        if (item.bed_idx == 0)
            item.translation += origin;
        else
            item.bed_idx = arrangement::UNARRANGED;
    }
}

std::vector<BoundingBoxf> bed_exclude_area_boxes(const Pointfs& area)
{
    std::vector<BoundingBoxf> boxes;
    for (size_t first = 0; first + 4 <= area.size(); first += 4)
        boxes.emplace_back(Pointfs(area.begin() + first, area.begin() + first + 4));
    return boxes;
}

} // namespace Slic3r
