#ifndef slic3r_CutBounded_hpp_
#define slic3r_CutBounded_hpp_

// A bounded ("Limit cut area") plane cut, built on top of the ordinary infinite plane cut.
//
// The infinite cut is made first, with every piece kept as a part and each part split into its connected shells.
// Each closed loop of the cross-section (a cut face, seen from both sides as the caps of the shells above and below
// it) is then compared with a rectangle in the plane:
//   Inside      the face lies fully within the rectangle: it stays cut.
//   Outside     the face lies fully outside: it is not cut, and the shells on both sides of it are joined again.
//   Straddling  the face crosses the rectangle's edge: the cut is refused, since no printable result is defined.
// The joined shells are welded into one watertight shell, so the region outside the rectangle is truly uncut.

#include "ExPolygon.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "CutUtils.hpp"

#include <cstddef>
#include <vector>

namespace Slic3r {

class Model;
class ModelObject;

// The cut area in the cut plane's own X/Y (the plane is z = 0 of the cut matrix), in mm.
struct CutRect
{
    Vec2d min{ Vec2d::Zero() };
    Vec2d max{ Vec2d::Zero() };

    Vec2d size() const { return max - min; }
    Vec2d center() const { return 0.5 * (min + max); }
    bool  empty() const { return !(max.x() > min.x() && max.y() > min.y()); }
};

enum class CapClass { Inside, Outside, Straddling };

// How a cut face relates to a cut area: a pure function of the two outlines.
CapClass classify_cap(const ExPolygon& cap, const Polygon& rect);
// The cut area as a scaled polygon in the cut plane's X/Y.
Polygon  cut_rect_polygon(const CutRect& rect);

struct BoundedCutPlan
{
    // One cut face: the region of the cross-section and the shells (volume indices of the split object) that close it
    // from above (their cap faces down) and from below (their cap faces up).
    struct Contour
    {
        ExPolygon           shape; // scaled, in the cut plane's X/Y
        std::vector<size_t> above;
        std::vector<size_t> below;
        CapClass            cls     = CapClass::Inside;
        bool                flipped = false; // Inside only: the shells above it ended up in the lower object
    };

    std::vector<Cut::Part>           parts;           // per volume of the split object, selected = upper
    std::vector<std::vector<size_t>> weld_groups;     // shells merged into one volume (groups of two or more)
    std::vector<ExPolygons>          inside_caps_2d;  // per Inside contour, for connector routing
    std::vector<bool>                contour_flipped; // per Inside contour: the group above it went to the lower object
    std::vector<Contour>             contours;        // every cut face, Inside, Outside and Straddling
    bool                             separates      = false;
    bool                             has_straddling = false;

    // The Inside contour holding the point (cut plane X/Y, mm), or -1.
    int  inside_contour_at(const Vec2d& pt) const;
    // The contour of any class holding the point (index into contours), or -1.
    int  contour_at(const Vec2d& pt) const;
    bool any_flipped() const;
    // Applies a side chosen by hand for some shells (upper = true, one entry per volume of the split object). Every
    // weld group takes the side of its first member, then the flipped faces and `separates` are worked out again.
    void set_selection(std::vector<bool> upper);
};

// `split_object` is the KeepAsParts infinite cut with every volume split into connected shells, as
// make_bounded_split_object() builds it (and as the Cut gizmo's part selection builds it).
BoundedCutPlan plan_bounded_cut(const ModelObject& split_object, int instance, const Transform3d& cut_matrix, const CutRect& rect);

// Builds that split object as the only object of `out` and returns it.
ModelObject* make_bounded_split_object(Model& out, const ModelObject& object, int instance, const Transform3d& cut_matrix);

// For every weld group of the plan: removes the Outside cap faces between its shells and welds them into one
// watertight mesh, kept in the group's first volume; the other volumes of the group are left with an empty mesh.
// A group whose weld would leave more open edges than its shells had is left as it was (plain concatenation later)
// and logged. Returns the number of groups that fell back that way.
size_t weld_rejoined_shells(ModelObject& object, const BoundedCutPlan& plan, int instance, const Transform3d& cut_matrix,
                            double weld_tol = 1e-4);

// Merges vertices closer than `tol` and drops the faces that collapse. Exposed for tests.
void its_weld_vertices(indexed_triangle_set& its, double tol);

} // namespace Slic3r

#endif // slic3r_CutBounded_hpp_
