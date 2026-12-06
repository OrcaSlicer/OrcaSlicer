#include "ShadowBox.hpp"

#include "AABBTreeLines.hpp"
#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "Emboss.hpp"
#include "ExPolygon.hpp"
#include "Line.hpp"
#include "MarchingSquares.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "TriangleMesh.hpp"
#include "libslic3r.h"
#include "nanosvg/nanosvg.h"

#include <boost/algorithm/string/predicate.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace Slic3r::ShadowBox::detail {
// How dark a pixel is, inverted on request: marching squares traces values above the iso value.
struct Darkness
{
    const GrayImage *image;
    bool             invert;

    uint8_t get(size_t row, size_t col) const
    {
        const uint8_t gray = image->pixels[row * image->width + col];
        return invert ? gray : uint8_t(255 - gray);
    }
};
} // namespace Slic3r::ShadowBox::detail

namespace marchsq {
template<> struct _RasterTraits<Slic3r::ShadowBox::detail::Darkness>
{
    using Rst       = Slic3r::ShadowBox::detail::Darkness;
    using ValueType = uint8_t;

    static uint8_t get(const Rst &rst, size_t row, size_t col) { return rst.get(row, col); }
    static size_t  rows(const Rst &rst) { return rst.image->height; }
    static size_t  cols(const Rst &rst) { return rst.image->width; }
};
} // namespace marchsq

namespace Slic3r::ShadowBox {

Picture picture_from_raster(const GrayImage &image, uint8_t threshold, bool invert)
{
    Picture out;
    if (image.width < 2 || image.height < 2 || image.pixels.size() < image.width * image.height)
        return out;

    // A pixel is dark when gray < threshold, i.e. darkness > 255 - threshold.
    const uint8_t                    iso   = invert ? threshold : uint8_t(255 - threshold);
    const std::vector<marchsq::Ring> rings = marchsq::execute(detail::Darkness{&image, invert}, iso, {1, 1});

    Polygons polys;
    polys.reserve(rings.size());
    for (const marchsq::Ring &ring : rings) {
        Polygon poly;
        poly.points.reserve(ring.size());
        for (const marchsq::Coord &crd : ring)
            poly.points.emplace_back(scaled(double(crd.c)), scaled(double(crd.r)));
        polys.emplace_back(std::move(poly));
    }

    // Rows grow downwards: flip so y points up, which also flips the orientation back.
    const coord_t height = scaled(double(image.height));
    for (ExPolygon &expoly : union_ex(polys)) {
        for (Point &pt : expoly.contour.points)
            pt.y() = height - pt.y();
        expoly.contour.reverse();
        for (Polygon &hole : expoly.holes) {
            for (Point &pt : hole.points)
                pt.y() = height - pt.y();
            hole.reverse();
        }
        // Marching squares follows the pixel staircase; a quarter of a pixel smooths it out.
        append(out.shapes, expoly.simplify(scaled(0.25)));
    }
    out.frame = BoundingBox(Point(0, 0), Point(scaled(double(image.width)), height));
    return out;
}

namespace {
// Whether a paint casts shadow: anything but a light plain colour. NanoSVG keeps colours as ABGR.
bool is_dark(const NSVGpaint &paint)
{
    if (paint.type != NSVG_PAINT_COLOR)
        return true;
    const unsigned int c = paint.color;
    return 0.299 * (c & 0xFF) + 0.587 * ((c >> 8) & 0xFF) + 0.114 * ((c >> 16) & 0xFF) < 128.;
}

// A path of a shape as a run of points, in scaled millimetres with y up. Shapes are flattened here and
// not by NSVGUtils, which heals fills with a rule that drops the ones wound clockwise, circles and
// rectangles among them, and loses the strokes of curved paths.
Points flattened(const NSVGpath &path, double tolerance)
{
    Points out;
    if (path.npts < 4)
        return out;
    const auto at = [&path](int i) { return Vec2d(path.pts[2 * i], -path.pts[2 * i + 1]); };
    out.emplace_back(scaled(at(0).x()), scaled(at(0).y()));
    // Cubic Bezier segments, each sharing its first point with the one before.
    for (int i = 0; i + 3 < path.npts; i += 3) {
        const Vec2d  p0 = at(i), p1 = at(i + 1), p2 = at(i + 2), p3 = at(i + 3);
        const double length = (p1 - p0).norm() + (p2 - p1).norm() + (p3 - p2).norm();
        const int    steps  = std::clamp(int(std::ceil(std::sqrt(length / tolerance))), 1, 64);
        for (int step = 1; step <= steps; ++step) {
            const double t = double(step) / steps, u = 1. - t;
            const Vec2d  pt = u * u * u * p0 + 3. * u * u * t * p1 + 3. * u * t * t * p2 + t * t * t * p3;
            out.emplace_back(scaled(pt.x()), scaled(pt.y()));
        }
    }
    return out;
}

// The outlines a shape's fill lies between.
Polygons fill_outlines(const NSVGshape &shape, double tolerance)
{
    Polygons out;
    for (const NSVGpath *path = shape.paths; path != nullptr; path = path->next) {
        Points points = flattened(*path, tolerance);
        if (points.size() > 1 && points.front() == points.back())
            points.pop_back();
        if (points.size() >= 3)
            out.emplace_back(std::move(points));
    }
    return out;
}

// What a shape's stroke covers. Dashes are drawn as a whole line.
Polygons stroke_outlines(const NSVGshape &shape, double tolerance)
{
    Polygons    out;
    const float half = scaled<float>(0.5 * shape.strokeWidth);
    if (half <= 0.f)
        return out;
    const auto join = shape.strokeLineJoin == NSVG_JOIN_ROUND ? jtRound : shape.strokeLineJoin == NSVG_JOIN_BEVEL ? jtSquare : jtMiter;
    const auto cap  = shape.strokeLineCap == NSVG_CAP_ROUND ? etOpenRound : shape.strokeLineCap == NSVG_CAP_SQUARE ? etOpenSquare : etOpenButt;
    for (const NSVGpath *path = shape.paths; path != nullptr; path = path->next) {
        Polyline line(flattened(*path, tolerance));
        if (path->closed && line.points.size() > 2 && line.points.front() == line.points.back())
            line.points.pop_back();
        if (line.points.size() >= 2)
            append(out, offset(line, half, join, shape.miterLimit, path->closed ? etClosedLine : cap));
    }
    return out;
}
} // namespace

Picture picture_from_svg(const NSVGimage &image, double dpi)
{
    Picture out;
    // Shapes come in millimetres, the page size in pixels.
    const double   mm_per_px = 25.4 / dpi;
    const Vec2d    page(image.width * mm_per_px, image.height * mm_per_px);
    const double   tolerance = std::max(std::max(page.x(), page.y()) / 2000., 1e-3);

    // Painted in document order: dark paint adds shadow, light paint drawn over it takes it away.
    ExPolygons painted, layer;
    bool       layer_dark = true;
    const auto paint = [&](ExPolygons shape, bool dark) {
        if (shape.empty())
            return;
        if (dark != layer_dark) {
            if (!layer.empty())
                painted = layer_dark ? union_ex(painted, layer) : diff_ex(painted, layer);
            layer.clear();
            layer_dark = dark;
        }
        append(layer, std::move(shape));
    };
    for (const NSVGshape *shape = image.shapes; shape != nullptr; shape = shape->next) {
        if (!(shape->flags & NSVG_FLAGS_VISIBLE))
            continue;
        if (shape->fill.type != NSVG_PAINT_NONE)
            paint(union_ex(fill_outlines(*shape, tolerance), shape->fillRule == NSVG_FILLRULE_EVENODD ? pftEvenOdd : pftNonZero),
                  is_dark(shape->fill));
        if (shape->stroke.type != NSVG_PAINT_NONE)
            paint(union_ex(stroke_outlines(*shape, tolerance)), is_dark(shape->stroke));
    }
    paint({ExPolygon()}, !layer_dark); // ends the last layer
    // Round caps and joins come with far more points than the page's size can show.
    out.shapes = expolygons_simplify(painted, scaled(0.5 * tolerance));
    // The page keeps the margins the artist drew; y is negative because the SVG's runs down.
    if (page.x() > 0. && page.y() > 0.)
        out.frame = BoundingBox(Point(0, -scaled(page.y())), Point(scaled(page.x()), 0));
    else
        out.frame = get_extents(out.shapes);
    return out;
}

namespace {

// Stands in for "no limit" on a side of a box, in mm.
constexpr double FAR = 1e5;

// A right-handed frame: panel coordinates (a, b) run along ex and ey, c along n, away from the light.
struct Frame
{
    Vec3d origin{Vec3d::Zero()};
    Vec3d ex{Vec3d::UnitX()};
    Vec3d ey{Vec3d::UnitY()};
    Vec3d n{Vec3d::UnitZ()};

    static Frame make(const Vec3d &origin, const Vec3d &ey, const Vec3d &n) { return {origin, ey.cross(n), ey, n}; }

    Vec3d at(double a, double b, double c) const { return origin + a * ex + b * ey + c * n; }
};

struct Panel
{
    Frame        optical; // where it stands by the light, the side facing the light at c = 0
    Frame        placed;  // where it is printed
    BoundingBoxf rect;    // its light-facing side, panel coordinates in mm
    // Where cut-outs may be: on the light-facing side, and where their far ends may come out when the
    // cuts follow the rays. The rest of the panel is the rim.
    BoundingBoxf holes;
    BoundingBoxf far_holes{Vec2d(-FAR, -FAR), Vec2d(FAR, FAR)};
    // The far side is kept inside this when the cuts follow the rays.
    BoundingBoxf far_rect{Vec2d(-FAR, -FAR), Vec2d(FAR, FAR)};
    // Below this height the panel is cut straight whatever the rays do: the foot of a wall, which
    // has to fit the back plate.
    double       straight_below{-FAR};
    bool         casts{true};
    bool         base{false}; // goes to Result::base
    ExPolygons   solid;       // always material, scaled panel coordinates
    ExPolygons   cut;         // never material
    ExPolygons   relief;      // raised on the far side
};

// Extrudes panel shapes through the panel's thickness: straight, or along the rays of the light, which
// scales the far side about the foot of the light on the panel.
class PanelProjection : public Emboss::IProjection
{
public:
    PanelProjection(const Frame &frame, double from, double to) : m_frame(frame), m_from(from), m_to(to) {}
    PanelProjection(const Frame &frame, double thickness, const Vec2d &foot, double grow, const BoundingBoxf &far_rect, double straight_below)
        : m_frame(frame), m_to(thickness), m_foot(foot), m_grow(grow), m_far_rect(far_rect), m_straight_below(straight_below)
    {}

    std::pair<Vec3d, Vec3d> create_front_back(const Point &p) const override
    {
        const Vec2d a = unscaled(p);
        Vec2d       b = a;
        if (a.y() > m_straight_below + 1e-4) {
            b = m_foot + (a - m_foot) * m_grow;
            b = b.cwiseMax(m_far_rect.min).cwiseMin(m_far_rect.max);
        }
        return {m_frame.at(a.x(), a.y(), m_from), m_frame.at(b.x(), b.y(), m_to)};
    }
    Vec3d                project(const Vec3d &point) const override { return point + (m_to - m_from) * m_frame.n; }
    std::optional<Vec2d> unproject(const Vec3d &, double *) const override { return std::nullopt; }

private:
    Frame        m_frame;
    double       m_from{0.};
    double       m_to{0.};
    Vec2d        m_foot{Vec2d::Zero()};
    double       m_grow{1.};
    BoundingBoxf m_far_rect{Vec2d(-FAR, -FAR), Vec2d(FAR, FAR)};
    double       m_straight_below{-FAR};
};

Polygon rectangle(const BoundingBoxf &bb)
{
    return Polygon({Point(scaled(bb.min.x()), scaled(bb.min.y())), Point(scaled(bb.max.x()), scaled(bb.min.y())),
                    Point(scaled(bb.max.x()), scaled(bb.max.y())), Point(scaled(bb.min.x()), scaled(bb.max.y()))});
}

BoundingBoxf box(double a0, double b0, double a1, double b1) { return BoundingBoxf(Vec2d(a0, b0), Vec2d(a1, b1)); }

bool has_area(const BoundingBoxf &bb) { return bb.min.x() < bb.max.x() && bb.min.y() < bb.max.y(); }

// Every polygon's orientation flipped, so contours stay counter-clockwise after a mirroring map.
void reverse_all(ExPolygons &expolys)
{
    for (ExPolygon &expoly : expolys) {
        expoly.contour.reverse();
        for (Polygon &hole : expoly.holes)
            hole.reverse();
    }
}

template<class Fn> void for_each_point(ExPolygons &expolys, Fn fn)
{
    for (ExPolygon &expoly : expolys) {
        for (Point &pt : expoly.contour.points)
            fn(pt);
        for (Polygon &hole : expoly.holes)
            for (Point &pt : hole.points)
                fn(pt);
    }
}

// Left and right swapped: what someone facing a wall sees of shapes given as the light meets them.
void mirror_x(ExPolygons &expolys)
{
    for_each_point(expolys, [](Point &pt) { pt.x() = -pt.x(); });
    reverse_all(expolys);
}

// How a panel stands to the light and the room wall at wall_z.
struct Optics
{
    Vec3d  light;
    double wall_z;

    double wall_from_light() const { return wall_z - light.z(); }

    // The part of the panel whose rays reach the room wall: a millimetre short of the light's own
    // height keeps the map finite. Panels are upright or square to the axis, so height on a panel only
    // changes along ey.
    BoundingBoxf casting(const Panel &panel) const
    {
        const Frame &f    = panel.optical;
        const double side = wall_from_light() > 0. ? 1. : -1.;
        BoundingBoxf rect = panel.rect;
        const double z_at = light.z() + side;
        if (std::abs(f.ey.z()) > EPSILON) {
            const double b_at = (z_at - f.origin.z()) / f.ey.z();
            if (f.ey.z() * side > 0.)
                rect.min.y() = std::max(rect.min.y(), b_at);
            else
                rect.max.y() = std::min(rect.max.y(), b_at);
        } else if ((f.origin.z() - z_at) * side < 0.)
            return {};
        if (!has_area(rect))
            return {};
        rect.defined = true;
        return rect;
    }

    Point to_wall(const Panel &panel, const Vec2d &at) const
    {
        const Vec3d d = panel.optical.at(at.x(), at.y(), 0.) - light;
        const double k = wall_from_light() / d.z();
        return Point(scaled(d.x() * k), scaled(d.y() * k));
    }

    Point to_panel(const Panel &panel, const Point &on_wall) const
    {
        const Frame &f = panel.optical;
        const Vec2d  w = unscaled(on_wall);
        const Vec3d  d(w.x(), w.y(), wall_from_light());
        const Vec3d  x = light + d * (f.n.dot(f.origin - light) / f.n.dot(d)) - f.origin;
        return Point(scaled(x.dot(f.ex)), scaled(x.dot(f.ey)));
    }

    // Shapes between a panel and the wall, either way. Both maps are projective, and may mirror.
    template<class Fn> static ExPolygons mapped(ExPolygons shapes, Fn fn)
    {
        if (shapes.empty())
            return shapes;
        for_each_point(shapes, [&fn](Point &pt) { pt = fn(pt); });
        if (!shapes.front().contour.is_counter_clockwise())
            reverse_all(shapes);
        return shapes;
    }

    // The quad the casting part of a panel covers on the wall.
    Polygon wall_quad(const Panel &panel, const BoundingBoxf &rect) const
    {
        Polygon quad({to_wall(panel, rect.min), to_wall(panel, Vec2d(rect.max.x(), rect.min.y())), to_wall(panel, rect.max),
                      to_wall(panel, Vec2d(rect.min.x(), rect.max.y()))});
        if (!quad.is_counter_clockwise())
            quad.reverse();
        return quad;
    }

    // The foot of the light on the panel, and its distance from it.
    Vec2d  foot(const Panel &panel) const { return Vec2d((light - panel.optical.origin).dot(panel.optical.ex), (light - panel.optical.origin).dot(panel.optical.ey)); }
    double distance(const Panel &panel) const { return std::abs(panel.optical.n.dot(panel.optical.origin - light)); }
};

bool casts_backward(const Params &p) { return p.shape == Shape::Box && p.target == Target::Around; }

// How far behind the bottom of the back plate the room wall is: flat panels stand off it on their tabs.
double gap_behind(const Params &p) { return casts_backward(p) && p.layout == Layout::Flat && p.back_plate ? p.wall_gap : 0.; }

// Every size within what a lamp can have. A number that is no number becomes the low end. Settings
// come from project files too, and none of them may send the geometry out of the range of coordinates.
Params within_bounds(Params p)
{
    const auto bound = [](double &value, double lo, double hi) { value = std::isfinite(value) ? std::clamp(value, lo, hi) : lo; };
    bound(p.thickness, 0.2, 20.);
    bound(p.width, 5., 1000.);
    bound(p.height, 5., 1000.);
    bound(p.depth, 0., 1000.);
    bound(p.light_height, 0., 2000.);
    bound(p.wall_distance, 0., 1e5);
    bound(p.picture_width, 1., 1e5);
    bound(p.picture_offset.x(), -1e5, 1e5);
    bound(p.picture_offset.y(), -1e5, 1e5);
    bound(p.rim, 0., 500.);
    bound(p.min_feature, 0., 10.);
    bound(p.tie_width, 0., 10.);
    bound(p.relief, 0., 10.);
    bound(p.light_hole, 0., 900.);
    bound(p.joint_clearance, 0., 1.);
    bound(p.wall_gap, 0., 30.);
    bound(p.led_diameter, 2., 12.);
    return p;
}

Params sanitized(const Params &in)
{
    Params p        = within_bounds(in);
    p.rim           = std::clamp(p.rim, 0., 0.5 * std::min(p.width, p.height));
    p.joint_clearance = std::clamp(p.joint_clearance, 0., 1.);
    p.wall_gap      = std::clamp(p.wall_gap, 0., 30.);
    p.led_diameter  = std::clamp(p.led_diameter, 2., 12.);
    p.light_hole    = std::clamp(p.light_hole, 0., 0.9 * std::min(p.width, p.height));
    p.wall_distance = std::max(p.wall_distance, 1.);
    if (p.shape == Shape::Plate) {
        p.light_height  = std::max(p.light_height, 1.);
        p.wall_distance = std::max(p.wall_distance, p.light_height + 1.);
    } else if (p.target == Target::Around) {
        // The light stands clear of the walls, or their tops would shade nothing.
        p.depth        = std::max(p.depth, p.thickness + 2.);
        p.light_height = std::max(p.light_height, p.depth + 2.);
        p.front_plate  = false;
    } else {
        p.depth         = std::max(p.depth, p.thickness + 2.);
        p.light_height  = std::clamp(p.light_height, p.thickness + 0.5, p.depth - 1.);
        p.wall_distance = std::max(p.wall_distance, p.depth - p.light_height + 1.);
    }
    p.picture_width = std::max(p.picture_width, 1.);
    return p;
}

// A closed outline in (radius, z), none of it on the axis, turned about the Z axis into a ring.
indexed_triangle_set revolved(const std::vector<Vec2d> &outline, int steps)
{
    indexed_triangle_set its;
    const int            n = int(outline.size());
    for (int step = 0; step < steps; ++step) {
        const double angle = 2. * PI * step / steps;
        for (const Vec2d &at : outline)
            its.vertices.emplace_back(float(at.x() * std::cos(angle)), float(at.x() * std::sin(angle)), float(at.y()));
    }
    for (int step = 0; step < steps; ++step) {
        const int here = step * n, next = ((step + 1) % steps) * n;
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            its.indices.emplace_back(here + i, next + i, next + j);
            its.indices.emplace_back(here + i, next + j, here + j);
        }
    }
    if (its_volume(its) < 0.f)
        its_flip_triangles(its);
    return its;
}

// A bar between two rectangles given by their four corners in the same order.
indexed_triangle_set bar(const std::array<Vec3d, 4> &from, const std::array<Vec3d, 4> &to)
{
    indexed_triangle_set its;
    for (const Vec3d &v : from)
        its.vertices.emplace_back(v.cast<float>());
    for (const Vec3d &v : to)
        its.vertices.emplace_back(v.cast<float>());
    its.indices = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}};
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        its.indices.emplace_back(i, j, j + 4);
        its.indices.emplace_back(i, j + 4, i + 4);
    }
    if (its_volume(its) < 0.f)
        its_flip_triangles(its);
    return its;
}

// Where the parts of the light's holder are, in the lamp as it hangs.
struct HolderLayout
{
    double behind;     // the tube's foot reaches this far behind the back plate
    double plug;       // radius of the tube in the hole of the back plate
    double outer;      // and above it
    double tip;        // and at its top, to which it tapers from taper_from up to tube_top
    double taper_from;
    double tube_top;
    double hole;       // radius of the hole the LED is pushed through
    double ring_z;     // the cap with that hole, from ring_z to top
    double top;
    double angle;      // the two arms stand in the plane through the axis at this angle
};
constexpr double HOLDER_BORE = 1.6, HOLDER_BAR = 0.9, HOLDER_POSTS_AT = 9.5, HOLDER_CAP = 11.;

// None for a lamp that gets no holder: one that faces a wall, one without a back plate or with a hole
// too narrow for the tube, or one too small for the cap.
std::optional<HolderLayout> holder_layout(const Params &p)
{
    HolderLayout h;
    h.behind = gap_behind(p);
    h.plug   = 0.5 * p.light_hole - 0.15;
    h.outer  = h.plug + 1.2;
    h.tip    = HOLDER_BORE + 0.8;
    h.hole   = 0.5 * p.led_diameter + 0.1;
    // The LED's lens reaches from the cap about a millimetre to where it shines from.
    h.ring_z = p.light_height + 1.;
    h.top    = h.ring_z + 1.6;
    // The tube's shadow stays on the back plate: a ray past its top lands well within the plate.
    const double reach = 0.8 * 0.5 * std::min(p.width, p.height);
    h.tube_top   = p.light_height - std::max(12., h.tip * (p.light_height + h.behind) / reach);
    h.taper_from = std::max(p.thickness + 1., h.tube_top - 8.);
    // Towards two corners, where the walls' own joints already draw a line.
    h.angle = std::atan2(p.height, p.width);
    if (!casts_backward(p) || !p.led_holder || !p.back_plate || h.plug < h.tip || h.tube_top < p.thickness + 3. ||
        h.hole + 1.5 > HOLDER_POSTS_AT - 1. || std::min(p.width, p.height) < 30.)
        return std::nullopt;
    return h;
}

// What holds the light of a lamp on the wall where the walls were cut for, turned towards the wall: a
// tube that stands in the hole of the back plate and takes the wires, and a cap with a hole that a
// round LED is pushed through from the front, on two arms from the tube's top. The cap hides the LED
// from the room. The tube ends short of the light, so that it shades the middle of the back plate
// alone, and the arms pass the light far enough from it to draw one thin line each, towards two
// corners. It comes as it prints, the cap on the bed, with its foot at the origin.
indexed_triangle_set led_holder(const Params &p)
{
    indexed_triangle_set              its;
    const std::optional<HolderLayout> layout = holder_layout(p);
    if (!layout)
        return its;
    const HolderLayout &h = *layout;

    its = revolved({{HOLDER_BORE, -h.behind}, {h.plug, -h.behind}, {h.plug, p.thickness}, {h.outer, p.thickness}, {h.outer, h.taper_from},
                    {h.tip, h.tube_top}, {HOLDER_BORE, h.tube_top}},
                   48);
    its_merge(its, revolved({{h.hole, h.ring_z}, {HOLDER_CAP, h.ring_z}, {HOLDER_CAP, h.top}, {h.hole, h.top}}, 48));
    for (const double angle : {h.angle, h.angle + PI}) {
        // Blades edge on to the light: an arm from the tube's tip outwards, then a post up to the cap.
        const Vec3d out(std::cos(angle), std::sin(angle), 0.), side(-std::sin(angle), std::cos(angle), 0.);
        const auto  section = [&](double from, double to, double z) {
            return std::array<Vec3d, 4>{out * from - side * 0.5 * HOLDER_BAR + z * Vec3d::UnitZ(), out * to - side * 0.5 * HOLDER_BAR + z * Vec3d::UnitZ(),
                                        out * to + side * 0.5 * HOLDER_BAR + z * Vec3d::UnitZ(), out * from + side * 0.5 * HOLDER_BAR + z * Vec3d::UnitZ()};
        };
        const double elbow = h.tube_top + 8.;
        its_merge(its, bar(section(HOLDER_BORE + 0.2, h.tip, h.tube_top - 1.), section(HOLDER_POSTS_AT - 1., HOLDER_POSTS_AT + 1., elbow)));
        its_merge(its, bar(section(HOLDER_POSTS_AT - 1., HOLDER_POSTS_AT + 1., elbow - 0.5),
                           section(HOLDER_POSTS_AT - 1., HOLDER_POSTS_AT + 1., h.ring_z + 0.8)));
    }
    // Turned over, the cap on the bed.
    for (stl_vertex &v : its.vertices)
        v = stl_vertex(v.x(), -v.y(), float(h.top) - v.z());
    return its;
}

std::vector<Panel> make_panels(const Params &p, Optics &optics)
{
    const double       t = p.thickness, hw = 0.5 * p.width, hh = 0.5 * p.height;
    std::vector<Panel> panels;

    if (p.shape == Shape::Plate) {
        optics = {Vec3d::Zero(), p.wall_distance};
        Panel plate;
        plate.optical   = Frame::make(Vec3d(0., 0., p.light_height), Vec3d::UnitY(), Vec3d::UnitZ());
        plate.placed    = Frame::make(Vec3d::Zero(), Vec3d::UnitY(), Vec3d::UnitZ());
        plate.rect      = box(-hw, -hh, hw, hh);
        plate.holes     = box(-hw + p.rim, -hh + p.rim, hw - p.rim, hh - p.rim);
        plate.far_holes = plate.holes;
        plate.far_rect  = plate.rect;
        panels.push_back(std::move(plate));
        return panels;
    }

    const bool backward = casts_backward(p);
    const double behind = gap_behind(p);
    optics              = {Vec3d(0., 0., p.light_height), backward ? -behind : p.light_height + p.wall_distance};

    // Walls stand on the bed from z = 0. Cut along the rays they meet in a mitre through the light;
    // cut straight, the two walls along X run past the corners by the wall thickness and the other
    // two butt against them. Printed flat, they stand on the back plate, with two tabs each through
    // slots in it. The tabs of a lamp on the wall come out behind the plate as its feet, which leaves
    // room there for the wires of the light and the head of a nail.
    const bool   tabs = p.layout == Layout::Flat && p.back_plate;
    const double c    = p.joint_clearance;
    Panel        back;
    const struct { Vec3d n; double half; } walls[] = {
        {Vec3d::UnitY(), hw}, {-Vec3d::UnitY(), hw}, {Vec3d::UnitX(), hh}, {-Vec3d::UnitX(), hh}};
    for (const auto &w : walls) {
        const double half_depth = w.n.y() != 0. ? hh : hw;
        const double ext        = p.follow_rays || w.n.y() == 0. ? 0. : t;
        Panel        wall;
        wall.optical        = Frame::make(w.n * half_depth, Vec3d::UnitZ(), w.n);
        wall.placed         = wall.optical;
        wall.rect           = box(-w.half - ext, 0., w.half + ext, p.depth);
        wall.far_rect       = box(-FAR, 0., FAR, backward ? FAR : p.depth);
        wall.straight_below = t;
        if (backward) {
            // Shadows start at the foot of the walls and end ragged at their tops, as the picture does.
            wall.holes     = box(-w.half - ext, t + p.rim, w.half + ext, p.depth);
            wall.far_holes = box(-FAR, t + p.rim, FAR, FAR);
        } else {
            // The part at or below the light casts nothing onto the wall in front and stays solid.
            wall.holes     = box(-w.half + p.rim, std::max(t + p.rim, p.light_height), w.half - p.rim, p.depth - p.rim);
            wall.far_holes = box(-FAR, t + 0.05, FAR, p.depth - p.rim);
        }
        if (tabs) {
            const double tab = std::clamp(0.4 * w.half, 3., 20.);
            Polygons     tab_shapes, slots;
            for (double at : {-0.5 * w.half, 0.5 * w.half}) {
                tab_shapes.emplace_back(rectangle(box(at - 0.5 * tab, -behind - 1., at + 0.5 * tab, t)));
                // The slot in back plate coordinates: along the wall, across its thickness.
                const BoundingBoxf slot = box(at - 0.5 * tab - c, half_depth - c, at + 0.5 * tab + c, half_depth + t + c);
                slots.emplace_back(w.n.y() != 0. ? rectangle(box(slot.min.x(), w.n.y() > 0. ? slot.min.y() : -slot.max.y(), slot.max.x(),
                                                                 w.n.y() > 0. ? slot.max.y() : -slot.min.y())) :
                                                   rectangle(box(w.n.x() > 0. ? slot.min.y() : -slot.max.y(), slot.min.x(),
                                                                 w.n.x() > 0. ? slot.max.y() : -slot.min.y(), slot.max.x())));
            }
            // The wall reaches down as far as its tabs do, and all of that but the tabs is cut away.
            wall.rect.min.y() = -behind;
            wall.cut = diff_ex(Polygons{rectangle(box(wall.rect.min.x() - 1., -behind - 1., wall.rect.max.x() + 1., t))}, tab_shapes);
            append(back.cut, union_ex(slots));
        }
        panels.push_back(std::move(wall));
    }

    if (p.back_plate) {
        back.optical = Frame::make(Vec3d::Zero(), Vec3d::UnitY(), Vec3d::UnitZ());
        back.placed  = back.optical;
        // Inside the walls when it prints with them as a part of its own, under them otherwise.
        // With slots it runs a lip past the walls, which closes the slots.
        const double lip = tabs ? std::max(t, 1.5) : 0.;
        back.rect  = backward && !tabs ? box(-hw, -hh, hw, hh) : box(-hw - t - lip, -hh - t - lip, hw + t + lip, hh + t + lip);
        back.casts = false;
        back.base  = backward;
        back.solid = {ExPolygon(rectangle(back.rect))};
        if (p.light_hole > 0.)
            back.cut.emplace_back(make_circle(scaled(0.5 * p.light_hole), scaled(0.01)));
        // A keyhole near the top edge: the head of a nail or screw goes in through the round part and
        // the plate drops onto its shank. Only on a plate tall enough to keep it clear of the hole in
        // the middle and of the light's holder seated there.
        const double head = 8., shank = 4., rise = 6.;
        const Vec2d  at(0., hh - 0.5 * head - std::max(4., 0.1 * hh) - rise);
        if (p.hanger && behind >= 2. && at.y() - 0.5 * head >= 0.5 * p.light_hole + 3.) {
            Polygon      round = make_circle(scaled(0.5 * head), scaled(0.01));
            round.translate(scaled<coord_t>(at.x()), scaled<coord_t>(at.y()));
            Polygon slot = make_circle(scaled(0.5 * shank), scaled(0.01));
            slot.translate(scaled<coord_t>(at.x()), scaled<coord_t>(at.y() + rise));
            append(back.cut, union_ex(Polygons{round, slot, rectangle(box(at.x() - 0.5 * shank, at.y(), at.x() + 0.5 * shank, at.y() + rise))}));
        }
        panels.push_back(std::move(back));
    }
    if (p.front_plate) {
        Panel front;
        front.optical = Frame::make(Vec3d(0., 0., p.depth), Vec3d::UnitY(), Vec3d::UnitZ());
        // Printed flat next to the box, the side that faces the light on the bed.
        front.placed    = Frame::make(Vec3d(2. * (hw + t) + 10., 0., 0.), Vec3d::UnitY(), Vec3d::UnitZ());
        front.rect      = box(-hw - t, -hh - t, hw + t, hh + t);
        front.holes     = box(-hw + p.rim, -hh + p.rim, hw - p.rim, hh - p.rim);
        front.far_holes = front.holes;
        front.far_rect  = front.rect;
        panels.push_back(std::move(front));
    }

    if (p.layout == Layout::Flat) {
        // Rows along X about as wide as they are deep together, each panel with its light-facing side
        // on the bed. Cut along the rays, a panel's far side is the wider one.
        const double gap = 6. + 2. * t;
        double       area = 0.;
        for (const Panel &panel : panels)
            area += (panel.rect.size().x() + gap) * (panel.rect.size().y() + gap);
        // Room for two walls side by side at least.
        const double row_width = std::max(std::sqrt(area), 2. * (2. * std::max(hw, hh) + 2. * t) + gap);
        double       x = 0., y = 0., row_depth = 0.;
        for (Panel &panel : panels) {
            const Vec2d size = panel.rect.size();
            if (x > 0. && x + size.x() > row_width) {
                x = 0.;
                y -= row_depth + gap;
                row_depth = 0.;
            }
            panel.placed = Frame::make(Vec3d(x - panel.rect.min.x(), y - panel.rect.max.y(), 0.), Vec3d::UnitY(), Vec3d::UnitZ());
            x += size.x() + gap;
            row_depth = std::max(row_depth, size.y());
        }
    }
    return panels;
}

// The pieces of material that hang on nothing: those apart from the frame, or, on a panel without
// one, all but the largest.
std::vector<size_t> loose_pieces(const ExPolygons &material, const ExPolygons &frame)
{
    std::vector<size_t> loose;
    if (material.size() < 2)
        return loose;
    size_t largest = 0;
    for (size_t i = 1; i < material.size(); ++i)
        if (material[i].area() > material[largest].area())
            largest = i;
    const BoundingBox frame_box = get_extents(frame);
    for (size_t i = 0; i < material.size(); ++i) {
        const bool held = frame.empty() ? i == largest :
                                          frame_box.overlap(get_extents(material[i])) && !intersection_ex(ExPolygons{material[i]}, frame).empty();
        if (!held)
            loose.push_back(i);
    }
    return loose;
}

// Joins every loose piece to the held material with a bar from its nearest point. Returns the bars.
size_t tie_loose_pieces(ExPolygons &material, const ExPolygons &frame, double width)
{
    const std::vector<size_t> loose = loose_pieces(material, frame);
    if (loose.empty())
        return 0;
    Lines held;
    for (size_t i = 0, next = 0; i < material.size(); ++i) {
        if (next < loose.size() && loose[next] == i) {
            ++next;
            continue;
        }
        append(held, to_lines(material[i]));
    }
    if (held.empty())
        return 0;
    const AABBTreeLines::LinesDistancer<Line> distancer(std::move(held));

    Polygons bars;
    for (size_t i : loose) {
        double best = std::numeric_limits<double>::max();
        Vec2d  from = Vec2d::Zero(), to = Vec2d::Zero();
        for (const Point &pt : material[i].contour.points) {
            const auto [distance, line, nearest] = distancer.distance_from_lines_extra<false>(pt);
            if (distance < best) {
                best = distance;
                from = pt.cast<double>();
                to   = nearest;
            }
        }
        if (best == std::numeric_limits<double>::max() || best < 1.)
            continue;
        // Half a width into the material at both ends, so the joints are as wide as the bar.
        const Vec2d along  = (to - from).normalized() * scaled(0.5 * width);
        const Vec2d across = Vec2d(-along.y(), along.x());
        const auto  corner = [](const Vec2d &v) { return Point(coord_t(std::round(v.x())), coord_t(std::round(v.y()))); };
        bars.emplace_back(Polygon({corner(from - along - across), corner(to + along - across), corner(to + along + across),
                                   corner(from - along + across)}));
    }
    if (bars.empty())
        return 0;
    for (Polygon &bar : bars)
        material.emplace_back(std::move(bar));
    material = union_ex(material);
    return bars.size();
}

// A vertex wherever an edge crosses the height y, so that a map which changes there bends the edge.
void split_at_height(ExPolygons &expolys, coord_t y)
{
    const auto split = [y](Polygon &polygon) {
        Points out;
        out.reserve(polygon.points.size() + 4);
        for (size_t i = 0; i < polygon.points.size(); ++i) {
            const Point &from = polygon.points[i], &to = polygon.points[(i + 1) % polygon.points.size()];
            out.push_back(from);
            if ((from.y() < y && to.y() > y) || (from.y() > y && to.y() < y))
                out.emplace_back(from.x() + coord_t(std::llround(double(to.x() - from.x()) * double(y - from.y()) / double(to.y() - from.y()))), y);
        }
        polygon.points = std::move(out);
    };
    for (ExPolygon &expoly : expolys) {
        split(expoly.contour);
        for (Polygon &hole : expoly.holes)
            split(hole);
    }
}

// Shapes as they can be printed: lines thinner than min_feature are fattened towards it, and gaps
// narrower than it, which would let no light through, are closed.
ExPolygons printable(ExPolygons shapes, double min_feature)
{
    const float r = float(scaled(0.5 * min_feature));
    if (r <= 0.f || shapes.empty())
        return shapes;
    // What an opening takes away is the thin: lines, and the tips of sharp corners. Grown by a little
    // over half the radius, a hairline comes out 0.6 of the smallest detail wide, which a nozzle of
    // half that detail still draws, and anything from 0.4 of it up comes out full width.
    ExPolygons       wide = opening_ex(shapes, r);
    const ExPolygons thin = diff_ex(shapes, wide);
    if (!thin.empty())
        append(wide, offset_ex(thin, 0.6f * r));
    return closing_ex(union_ex(wide), r);
}

BoundingBoxf unscaled_box(const BoundingBox &bb) { return BoundingBoxf(unscaled(bb.min), unscaled(bb.max)); }

} // namespace

Result generate(const Picture &picture, const Params &params)
{
    const Params p        = sanitized(params);
    const bool   backward = casts_backward(p);
    Result       result;

    // The picture as it lies on the room wall, scaled coordinates centred on the axis. Someone looking
    // at the wall the lamp hangs on faces the light, and sees the wall as the light meets it; a wall
    // facing the lamp is seen from behind the light, left and right swapped.
    ExPolygons   on_wall;
    BoundingBox  frame_on_wall;
    if (!picture.empty()) {
        const double k      = p.picture_width / unscaled(double(picture.frame.size().x()));
        const Point  centre = picture.frame.center();
        const Point  offset(scaled(p.picture_offset.x()), scaled(p.picture_offset.y()));
        on_wall             = picture.shapes;
        for (ExPolygon &expoly : on_wall) {
            expoly.translate(-centre);
            expoly.scale(k);
            expoly.translate(offset);
        }
        const Point half(coord_t(0.5 * k * picture.frame.size().x()), coord_t(0.5 * k * picture.frame.size().y()));
        frame_on_wall = BoundingBox(offset - half, offset + half);
        if (!backward) {
            mirror_x(on_wall);
            frame_on_wall = BoundingBox(Point(-frame_on_wall.max.x(), frame_on_wall.min.y()), Point(-frame_on_wall.min.x(), frame_on_wall.max.y()));
        }
    }

    Optics             optics{Vec3d::Zero(), 0.};
    std::vector<Panel> panels = make_panels(p, optics);

    Polygons    lit_zone;
    ExPolygons  shadows;
    ExPolygons  relief_on_wall;
    for (const Panel &panel : panels) {
        const Polygon outline = rectangle(panel.rect);
        const Vec2d   foot    = optics.foot(panel);
        const double  reach   = optics.distance(panel);
        const bool    rays    = p.follow_rays && panel.casts && reach > EPSILON;
        const double  grow    = rays ? (reach + p.thickness) / reach : 1.;

        // Cut-outs keep off the rim on both sides of the panel.
        BoundingBoxf holes = panel.holes;
        if (rays) {
            holes.min = holes.min.cwiseMax(foot + (panel.far_holes.min - foot) / grow);
            holes.max = holes.max.cwiseMin(foot + (panel.far_holes.max - foot) / grow);
        }
        ExPolygons frame = !panel.casts ? ExPolygons{} :
                           has_area(holes) ? diff_ex(Polygons{outline}, Polygons{rectangle(holes)}) : ExPolygons{ExPolygon(outline)};
        append(frame, panel.solid);
        frame = union_ex(frame);

        const BoundingBoxf casting = panel.casts ? optics.casting(panel) : BoundingBoxf{};
        ExPolygons         material;
        if (casting.defined) {
            lit_zone.emplace_back(optics.wall_quad(panel, casting));
            // A little past the panel's ends, so that what is thinned or thickened below is so across
            // a corner as along a wall. The panel's outline cuts it back.
            BoundingBoxf wider = casting;
            wider.min.x() -= 3. * p.min_feature;
            wider.max.x() += 3. * p.min_feature;
            material = Optics::mapped(intersection_ex(on_wall, Polygons{optics.wall_quad(panel, wider)}),
                                      [&](const Point &pt) { return optics.to_panel(panel, pt); });
            // On the panel the picture is far finer than a nozzle draws.
            material = printable(expolygons_simplify(material, scaled(0.02)), p.min_feature);
        }
        append(material, frame);
        material = intersection_ex(union_ex(material), Polygons{outline});
        if (panel.casts) {
            if (p.tie_width > 0.) {
                const size_t ties = tie_loose_pieces(material, frame, p.tie_width);
                if (ties > 0) {
                    result.ties += ties;
                    material = intersection_ex(material, Polygons{outline});
                }
            }
            result.loose_pieces += loose_pieces(material, frame).size();
        }
        if (!panel.cut.empty())
            material = diff_ex(material, panel.cut);
        if (material.empty())
            continue;

        if (casting.defined)
            append(shadows, Optics::mapped(intersection_ex(material, Polygons{rectangle(casting)}),
                                           [&](const Point &pt) { return optics.to_wall(panel, unscaled(pt)); }));

        if (rays && panel.straight_below > -FAR) {
            // The straight foot ends here and the cut-outs start there: nothing but the rim between.
            split_at_height(material, scaled(panel.straight_below));
            split_at_height(material, scaled(holes.min.y()));
        }
        indexed_triangle_set its = Emboss::polygons2model(material, rays ? PanelProjection(panel.placed, p.thickness, foot, grow, panel.far_rect, panel.straight_below) :
                                                                           PanelProjection(panel.placed, 0., p.thickness));
        if (its_volume(its) < 0.f)
            its_flip_triangles(its);
        its_merge(panel.base ? result.base : result.lamp, its);

        if (backward && panel.base && p.relief > 0.) {
            // The middle of the picture, where the lamp itself covers the wall.
            const Polygon inside = rectangle(box(-0.5 * p.width, -0.5 * p.height, 0.5 * p.width, 0.5 * p.height));
            ExPolygons    relief = intersection_ex(on_wall, Polygons{inside});
            relief = printable(expolygons_simplify(relief, scaled(0.02)), p.min_feature);
            relief = diff_ex(intersection_ex(relief, Polygons{inside}), panel.cut);
            if (!relief.empty()) {
                indexed_triangle_set raised = Emboss::polygons2model(relief, PanelProjection(panel.placed, p.thickness, p.thickness + p.relief));
                if (its_volume(raised) < 0.f)
                    its_flip_triangles(raised);
                its_merge(result.lamp, raised);
                relief_on_wall = std::move(relief);
            }
        }
    }

    // The light's holder prints beside the rest.
    result.holder = led_holder(p);
    if (!result.holder.vertices.empty()) {
        BoundingBoxf3 printed = bounding_box(result.lamp);
        if (!result.base.vertices.empty())
            printed.merge(bounding_box(result.base));
        const BoundingBoxf3 own = bounding_box(result.holder);
        const Vec3f         to(float(printed.min.x() - own.max.x() - 8.), float(printed.max.y() - own.max.y()), float(printed.min.z()));
        for (stl_vertex &v : result.holder.vertices)
            v += to;
    }

    // What it does to the wall, turned to how the wall is seen.
    Preview &preview = result.preview;
    shadows          = union_ex(shadows);
    ExPolygons zone  = union_ex(lit_zone);
    // Around a lamp on the wall the view takes in all its walls shade. Walls close to a light that
    // faces a wall throw their light many metres wide: there the view keeps to the picture.
    BoundingBox view = backward || !frame_on_wall.defined ? get_extents(zone) : BoundingBox();
    if (frame_on_wall.defined)
        view.merge(frame_on_wall);
    const double t = p.thickness, hw = 0.5 * p.width, hh = 0.5 * p.height;
    if (backward) {
        const BoundingBoxf inside = box(-hw, -hh, hw, hh);
        // What the lamp itself hides of the wall: its walls' outer faces, or, held off the wall, the
        // shadow of its back plate, which runs a lip past the walls.
        const double behind = gap_behind(p);
        const double edge   = behind > 0. ? (t + std::max(t, 1.5)) : t;
        const double shade  = behind > 0. ? (p.light_height + behind) / (p.light_height - t) : 1.;
        preview.lamp           = box(-(hw + edge) * shade, -(hh + edge) * shade, (hw + edge) * shade, (hh + edge) * shade);
        preview.lamp.defined   = true;
        preview.light_distance = p.light_height + behind;
        if (const std::optional<HolderLayout> holder = holder_layout(p)) {
            // The light's holder shades too: each arm a narrow wedge, where it passes the light some
            // 7 mm from it, and the tube the middle of the back plate.
            const double spread = 0.5 * HOLDER_BAR / 7., far = 4000.;
            for (const double angle : {holder->angle, holder->angle + PI})
                shadows.emplace_back(Polygon{Point(0, 0), Point(scaled<coord_t>(far * std::cos(angle - spread)), scaled<coord_t>(far * std::sin(angle - spread))),
                                             Point(scaled<coord_t>(far * std::cos(angle + spread)), scaled<coord_t>(far * std::sin(angle + spread)))});
            const double on_plate = (p.light_height - t) * std::max(holder->tip / (p.light_height - holder->tube_top),
                                                                       holder->outer / (p.light_height - holder->taper_from));
            shadows.emplace_back(make_circle(scaled(on_plate), scaled(0.05)));
            shadows = union_ex(shadows);
        }
        view.merge(BoundingBox(Point(scaled(preview.lamp.min.x()), scaled(preview.lamp.min.y())),
                               Point(scaled(preview.lamp.max.x()), scaled(preview.lamp.max.y()))));
        view.offset(coord_t(0.04 * std::max(view.size().x(), view.size().y())));
        // The wall is lit all around the lamp, and the back plate around its picture; without a back
        // plate the wall shows through.
        ExPolygons lit = diff_ex(Polygons{rectangle(unscaled_box(view))}, Polygons{rectangle(preview.lamp)});
        append(lit, diff_ex(Polygons{rectangle(inside)}, to_polygons(relief_on_wall)));
        preview.bright = diff_ex(lit, shadows);
    } else {
        const BoundingBoxf opening = opening_on_wall(p);
        if (opening.defined) {
            zone.emplace_back(rectangle(opening));
            zone = union_ex(zone);
            view.merge(get_extents(Polygons{rectangle(opening)}));
        }
        if (view.defined)
            view.offset(coord_t(0.04 * std::max(view.size().x(), view.size().y())));
        // A plate shades only itself, the light passes around it. A box lets light out through its
        // walls and its open front alone.
        if (p.shape == Shape::Plate)
            zone = {ExPolygon(rectangle(unscaled_box(view)))};
        preview.bright = view.defined ? intersection_ex(diff_ex(zone, shadows), Polygons{rectangle(unscaled_box(view))}) : ExPolygons{};
        mirror_x(preview.bright);
        mirror_x(shadows);
        const coord_t left = -view.max.x(), right = -view.min.x();
        view.min.x() = left;
        view.max.x() = right;
    }
    preview.shadow       = std::move(shadows);
    preview.view         = unscaled_box(view);
    preview.view.defined = view.defined;
    return result;
}

double fit_picture_width(const Picture &picture, const Params &params)
{
    const Params p = sanitized(params);
    if (picture.empty())
        return p.picture_width;
    const Vec2d size = unscaled(picture.frame.size());
    Vec2d       avail;
    if (p.shape == Shape::Plate) {
        const double grow = p.wall_distance / p.light_height;
        avail             = Vec2d(std::max(p.width - 2. * p.rim, 1.), std::max(p.height - 2. * p.rim, 1.)) * grow;
    } else if (casts_backward(p))
        avail = shadow_reach(p).size();
    else {
        // With a front plate the picture runs a little past the opening, onto the walls.
        const double dz = (p.depth - p.light_height) / (p.front_plate ? 1.5 : 3.);
        avail           = Vec2d(p.width, p.height) * (p.wall_distance / dz);
    }
    return size.x() * std::min(avail.x() / size.x(), avail.y() / size.y());
}

BoundingBoxf opening_on_wall(const Params &params)
{
    const Params p = sanitized(params);
    if (p.shape != Shape::Box || p.front_plate || casts_backward(p))
        return {};
    const double grow = p.wall_distance / (p.depth - p.light_height);
    const Vec2d  half = 0.5 * Vec2d(p.width, p.height) * grow;
    return BoundingBoxf(-half, half);
}

BoundingBoxf shadow_reach(const Params &params)
{
    const Params p = sanitized(params);
    if (!casts_backward(p))
        return {};
    // A ray over the top of a wall lands this much farther from the axis than the wall stands.
    const double grow = (p.light_height + gap_behind(p)) / (p.light_height - p.depth);
    const Vec2d  half = 0.5 * Vec2d(p.width, p.height) * grow;
    return BoundingBoxf(-half, half);
}

GrayImage rasterize(const ExPolygons &polygons, const BoundingBoxf &view, size_t width, size_t height)
{
    GrayImage image;
    image.width  = width;
    image.height = height;
    image.pixels.assign(width * height, 0);
    if (width == 0 || height == 0 || !has_area(view))
        return image;

    // Even-odd scanlines, four to a pixel row, with exact coverage along each.
    constexpr int       SUB = 4;
    const double        sx  = double(width) / view.size().x(), sy = double(height * SUB) / view.size().y();
    std::vector<std::vector<double>> crossings(height * SUB);
    const auto          edge = [&](const Point &from, const Point &to) {
        // In pixel columns and sub-rows, the top of the view at row 0.
        Vec2d a((unscaled<double>(from.x()) - view.min.x()) * sx, (view.max.y() - unscaled<double>(from.y())) * sy);
        Vec2d b((unscaled<double>(to.x()) - view.min.x()) * sx, (view.max.y() - unscaled<double>(to.y())) * sy);
        if (a.y() > b.y())
            std::swap(a, b);
        const int first = std::max(0, int(std::ceil(a.y() - 0.5)));
        const int last  = std::min(int(crossings.size()) - 1, int(std::ceil(b.y() - 0.5)) - 1);
        for (int row = first; row <= last; ++row)
            crossings[row].push_back(a.x() + (b.x() - a.x()) * (row + 0.5 - a.y()) / (b.y() - a.y()));
    };
    const auto ring = [&](const Polygon &polygon) {
        for (size_t i = 0; i < polygon.points.size(); ++i)
            edge(polygon.points[i], polygon.points[(i + 1) % polygon.points.size()]);
    };
    for (const ExPolygon &expoly : polygons) {
        ring(expoly.contour);
        for (const Polygon &hole : expoly.holes)
            ring(hole);
    }

    std::vector<double> coverage(width);
    for (size_t y = 0; y < height; ++y) {
        std::fill(coverage.begin(), coverage.end(), 0.);
        for (int sub = 0; sub < SUB; ++sub) {
            std::vector<double> &xs = crossings[y * SUB + sub];
            std::sort(xs.begin(), xs.end());
            for (size_t i = 0; i + 1 < xs.size(); i += 2) {
                const double x0 = std::clamp(xs[i], 0., double(width)), x1 = std::clamp(xs[i + 1], 0., double(width));
                for (size_t x = size_t(x0); x < width && double(x) < x1; ++x)
                    coverage[x] += std::min(x1, double(x + 1)) - std::max(x0, double(x));
            }
        }
        for (size_t x = 0; x < width; ++x)
            image.pixels[y * width + x] = uint8_t(std::clamp(coverage[x] * 255. / SUB, 0., 255.));
    }
    return image;
}

namespace {
constexpr const char *DESIGN_MARK = "shadow-lamp 1";

// Every setting by the name it is stored under. Names stay as they are once a project holds them.
template<class P, class F> void each_setting(P &p, F &&f)
{
    f("shape", p.shape);
    f("target", p.target);
    f("layout", p.layout);
    f("width", p.width);
    f("height", p.height);
    f("depth", p.depth);
    f("thickness", p.thickness);
    f("rim", p.rim);
    f("light_height", p.light_height);
    f("wall_distance", p.wall_distance);
    f("picture_width", p.picture_width);
    f("offset_x", p.picture_offset.x());
    f("offset_y", p.picture_offset.y());
    f("back_plate", p.back_plate);
    f("light_hole", p.light_hole);
    f("front_plate", p.front_plate);
    f("relief", p.relief);
    f("min_feature", p.min_feature);
    f("follow_rays", p.follow_rays);
    f("tie_width", p.tie_width);
    f("joint_clearance", p.joint_clearance);
    f("wall_gap", p.wall_gap);
    f("hanger", p.hanger);
    f("led_holder", p.led_holder);
    f("led_diameter", p.led_diameter);
}

template<class T> double as_number(const T &value)
{
    if constexpr (std::is_enum_v<T>)
        return double(static_cast<int>(value));
    else
        return double(value);
}

template<class T> void from_number(T &value, double number)
{
    if constexpr (std::is_enum_v<T>)
        value = static_cast<T>(int(std::lround(number)));
    else if constexpr (std::is_same_v<T, bool>)
        value = number != 0.;
    else
        value = T(number);
}

// A file name with all but letters, digits, dots, dashes and underscores as %XX.
std::string escaped(const std::string &text)
{
    std::string out;
    for (const unsigned char c : text)
        if (std::isalnum(c) || c == '.' || c == '-' || c == '_')
            out += char(c);
        else {
            char code[4];
            std::snprintf(code, sizeof(code), "%%%02X", c);
            out += code;
        }
    return out;
}

std::string unescaped(const std::string &text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); ++i)
        if (text[i] == '%' && i + 2 < text.size() && std::isxdigit(static_cast<unsigned char>(text[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(text[i + 2]))) {
            // Nothing below a space: the name is shown, and names an object.
            if (const long code = std::strtol(text.substr(i + 1, 2).c_str(), nullptr, 16); code >= 0x20)
                out += char(code);
            i += 2;
        } else
            out += text[i];
    return out;
}

constexpr double MICRON = 1e-3;

void write_ring(std::ostringstream &out, char kind, const Polygon &ring)
{
    out << "ring=" << kind;
    for (const Point &at : ring.points)
        out << ' ' << std::llround(unscaled<double>(at.x()) / MICRON) << ' ' << std::llround(unscaled<double>(at.y()) / MICRON);
    out << ';';
}
} // namespace

std::string design_to_text(const Design &design)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(10);
    out << DESIGN_MARK << ";name=" << escaped(design.picture_name) << ";raster=" << int(design.raster) << ";threshold=" << design.threshold
        << ";invert=" << int(design.invert) << ';';
    each_setting(design.params, [&out](const char *name, const auto &value) { out << name << '=' << as_number(value) << ';'; });
    const BoundingBox &frame = design.picture.frame;
    if (frame.defined)
        out << "frame=" << std::llround(unscaled<double>(frame.min.x()) / MICRON) << ' ' << std::llround(unscaled<double>(frame.min.y()) / MICRON)
            << ' ' << std::llround(unscaled<double>(frame.max.x()) / MICRON) << ' ' << std::llround(unscaled<double>(frame.max.y()) / MICRON) << ';';
    for (const ExPolygon &shape : design.picture.shapes) {
        write_ring(out, 'c', shape.contour);
        for (const Polygon &hole : shape.holes)
            write_ring(out, 'h', hole);
    }
    return out.str();
}

std::optional<Design> design_from_text(const std::string &text)
{
    if (!boost::starts_with(text, std::string(DESIGN_MARK) + ";"))
        return std::nullopt;
    Design                        design;
    std::map<std::string, double> numbers;
    const auto                    point = [](long long x, long long y) { return Point(scaled<coord_t>(x * MICRON), scaled<coord_t>(y * MICRON)); };
    // No picture reaches a hundred metres from its origin: text that says so is not a design.
    constexpr long long           FARTHEST = 100000000;
    const auto                    near = [](long long v) { return v >= -FARTHEST && v <= FARTHEST; };
    size_t                        from  = std::strlen(DESIGN_MARK) + 1;
    while (from < text.size()) {
        size_t end = text.find(';', from);
        if (end == std::string::npos)
            end = text.size();
        const std::string entry = text.substr(from, end - from);
        from                    = end + 1;
        const size_t equals     = entry.find('=');
        if (equals == std::string::npos)
            continue;
        const std::string name = entry.substr(0, equals), value = entry.substr(equals + 1);
        std::istringstream in(value);
        in.imbue(std::locale::classic());
        if (name == "name")
            design.picture_name = unescaped(value);
        else if (name == "frame") {
            long long x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (!(in >> x0 >> y0 >> x1 >> y1) || !near(x0) || !near(y0) || !near(x1) || !near(y1) || x1 <= x0 || y1 <= y0)
                return std::nullopt;
            design.picture.frame = BoundingBox(point(x0, y0), point(x1, y1));
        } else if (name == "ring") {
            char    kind = 0;
            Polygon ring;
            in >> kind;
            for (long long x = 0, y = 0; in >> x >> y;) {
                if (!near(x) || !near(y))
                    return std::nullopt;
                ring.points.emplace_back(point(x, y));
            }
            if (ring.points.size() < 3)
                continue;
            if (kind == 'c')
                design.picture.shapes.emplace_back(std::move(ring));
            else if (kind == 'h' && !design.picture.shapes.empty())
                design.picture.shapes.back().holes.emplace_back(std::move(ring));
        } else if (double number = 0.; in >> number && std::isfinite(number))
            numbers[name] = number;
    }
    const auto number = [&numbers](const char *name, double otherwise) {
        const auto found = numbers.find(name);
        return found == numbers.end() ? otherwise : found->second;
    };
    design.raster    = number("raster", 0.) != 0.;
    design.threshold = int(std::clamp(number("threshold", 128.), 1., 254.));
    design.invert    = number("invert", 0.) != 0.;
    // A setting the text does not name keeps what a new lamp starts with.
    // Whole numbers are read through a range every one of them fits.
    each_setting(design.params,
                 [&number](const char *name, auto &value) { from_number(value, std::clamp(number(name, as_number(value)), -1e9, 1e9)); });
    design.params = within_bounds(design.params);
    Params &p     = design.params;
    p.shape   = p.shape == Shape::Plate ? Shape::Plate : Shape::Box;
    p.target  = p.target == Target::Front ? Target::Front : Target::Around;
    p.layout  = p.layout == Layout::Assembled ? Layout::Assembled : Layout::Flat;
    return design;
}

} // namespace Slic3r::ShadowBox
