#ifndef slic3r_TreeSupportBSCompat_hpp_
#define slic3r_TreeSupportBSCompat_hpp_

// Helpers the classic tree support generator of Bambu Studio 2.9.2 (TreeSupportBS.cpp) takes from other
// Bambu Studio sources (Point, ExPolygon, MultiPoint, Brim, SupportCommon, Clipper2Utils). They are kept
// here, in their own namespace, so the generator of every other printer is left untouched.

#include <algorithm>
#include <boost/log/trivial.hpp>
#include <cstddef>
#include <vector>
#include <cmath>
#include <iterator>
#include <cstdlib>

#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../Polygon.hpp"
#include "../Polyline.hpp"
#include "../BoundingBox.hpp"
#include "../Line.hpp"
#include "../PrintConfig.hpp"
#include "Point.hpp"
#include "libslic3r.h"

namespace Slic3r {
namespace BS {

// Clipper names as Bambu Studio spells them.
namespace ClipperLib {
using Slic3r::JoinType;
using Slic3r::jtRound;
using Slic3r::jtSquare;
using Slic3r::jtMiter;
// Clipper1's PointInPolygon(): 1 inside, 0 outside, -1 on the boundary.
inline int PointInPolygon(const Point &pt, const Points &path)
{
    int result = 0;
    size_t cnt = path.size();
    if (cnt < 3) return 0;
    Point ip = path[0];
    for (size_t i = 1; i <= cnt; ++i) {
        Point ipNext = (i == cnt ? path[0] : path[i]);
        if (ipNext.y() == pt.y()) {
            if ((ipNext.x() == pt.x()) || (ip.y() == pt.y() && ((ipNext.x() > pt.x()) == (ip.x() < pt.x())))) return -1;
        }
        if ((ip.y() < pt.y()) != (ipNext.y() < pt.y())) {
            if (ip.x() >= pt.x()) {
                if (ipNext.x() > pt.x()) result = 1 - result;
                else {
                    double d = double(ip.x() - pt.x()) * double(ipNext.y() - pt.y()) - double(ipNext.x() - pt.x()) * double(ip.y() - pt.y());
                    if (!d) return -1;
                    if ((d > 0) == (ipNext.y() > ip.y())) result = 1 - result;
                }
            } else {
                if (ipNext.x() > pt.x()) {
                    double d = double(ip.x() - pt.x()) * double(ipNext.y() - pt.y()) - double(ipNext.x() - pt.x()) * double(ip.y() - pt.y());
                    if (!d) return -1;
                    if ((d > 0) == (ipNext.y() > ip.y())) result = 1 - result;
                }
            }
        }
        ip = ipNext;
    }
    return result;
}
} // namespace ClipperLib

inline Point turn90_ccw(const Point pt) { return Point(-pt(1), pt(0)); }

// Bambu Studio runs these on Clipper2; the result is the same union / round offset.
inline ExPolygons union_ex_2(const Polygons &polygons) { return union_ex(polygons); }
inline ExPolygons union_ex_2(const ExPolygons &expolygons) { return union_ex(expolygons); }
inline ExPolygons offset_ex_2(const ExPolygons &expolygons, double delta) { return offset_ex(expolygons, float(delta), jtRound, scaled<double>(0.01)); }

// Automatic branch wall count: Bambu Studio takes -1 for it and 0 for "infill only", this fork takes 0 for automatic.
inline int tree_support_wall_count(const PrintObjectConfig &config)
{
    return config.tree_support_wall_count.value <= 0 ? -1 : config.tree_support_wall_count.value;
}

// Points along the closed contour and the holes of an expolygon by their relative distance from the first vertex,
// as libnest2d::placers::EdgeCache of Bambu Studio lays them out. The libnest2d of this fork leaves the closing
// edge of a contour out.
class EdgeCache
{
    struct ContourCache {
        std::vector<Line>   emap;
        std::vector<double> distances;
        double              full_distance = 0;
        explicit ContourCache(const Points &pts)
        {
            if (pts.empty())
                return;
            distances.reserve(pts.size());
            auto add = [this](const Point &a, const Point &b) {
                emap.emplace_back(a, b);
                full_distance += (b - a).cast<double>().norm();
                distances.emplace_back(full_distance);
            };
            for (size_t i = 0; i + 1 < pts.size(); ++ i)
                add(pts[i], pts[i + 1]);
            if (pts.front() != pts.back())
                add(pts.back(), pts.front());
        }
        Point coords(double distance) const
        {
            if (distances.empty() || emap.empty()) return Point(0, 0);
            if (full_distance <= 0.0) return emap.front().a;
            if (distance > 1.0) distance = std::fmod(distance, 1.0);
            const double d   = distance * full_distance;
            auto         it  = std::lower_bound(distances.begin(), distances.end(), d);
            if (it == distances.end()) -- it;
            const Line  &edge  = emap[it - distances.begin()];
            const double ed    = d - (it != distances.begin() ? *std::prev(it) : 0);
            const double angle = std::atan2(double(edge.b.y() - edge.a.y()), double(edge.b.x() - edge.a.x()));
            return edge.a + Point(coord_t(std::round(ed * std::cos(angle))), coord_t(std::round(ed * std::sin(angle))));
        }
    };
    ContourCache              m_contour;
    std::vector<ContourCache> m_holes;

public:
    explicit EdgeCache(const ExPolygon &expoly) : m_contour(expoly.contour.points)
    {
        for (const Polygon &hole : expoly.holes)
            m_holes.emplace_back(hole.points);
    }
    Point  coords(double distance) const { return m_contour.coords(distance); }
    Point  coords(unsigned hidx, double distance) const { return m_holes[hidx].coords(distance); }
    double circumference() const { return m_contour.full_distance; }
    double circumference(unsigned hidx) const { return m_holes[hidx].full_distance; }
    size_t holeCount() const { return m_holes.size(); }
};

inline bool remove_colinear_points(Points &points)
{
    if (points.size() < 3) return false;
    bool changed = false;
    for (size_t i = 1; i < points.size() - 1; ) {
        if (Line::distance_to_infinite_squared(points[i], points[i - 1], points[i+1]) < SCALED_EPSILON) {
            points.erase(points.begin() + i);
            changed = true;
        } else {
            ++ i;
        }
    }
    if (points.size() < 3) points.clear();
    return changed;
}

inline bool remove_colinear_points(ExPolygon &expoly)
{
    bool removed = remove_colinear_points(expoly.contour.points);
    if (expoly.contour.size() < 3) {
        expoly.contour.points.clear();
        expoly.holes.clear();
        return true;
    }
    for (Polygon &hole : expoly.holes)
        removed |= remove_colinear_points(hole.points);
    return removed;
}

inline ExPolygons split_expoly_with_holes(const ExPolygon &self, coord_t gap_width, const ExPolygons& collision)
{
    ExPolygons sub_overhangs;
    Polygon  max_hole;
    coordf_t max_area = 0;
    bool is_collided = false;
    for (const auto &hole : self.holes) {
        if (!is_collided && Slic3r::overlaps({ExPolygon(hole)}, collision)) {
            max_area = abs(hole.area());
            max_hole = hole;
            is_collided = true;
        } else if (is_collided && Slic3r::overlaps({ExPolygon(hole)}, collision) && abs(hole.area()) > max_area) {
            max_area = abs(hole.area());
            max_hole = hole;
        } else if (!is_collided && !Slic3r::overlaps({ExPolygon(hole)}, collision) && abs(hole.area()) > max_area) {
            max_area = abs(hole.area());
            max_hole = hole;
        }
    }
    Point cent;
    if (max_hole.size() > 0) {
        auto overhang_bbx = get_extents(self);
        cent = max_hole.centroid();
        append(sub_overhangs, intersection_ex(ExPolygon(BoundingBox(overhang_bbx.min, Point(cent.x() - gap_width, cent.y() - gap_width)).polygon()), self));
        append(sub_overhangs, intersection_ex(ExPolygon(BoundingBox(Point(cent.x() + gap_width, cent.y() + gap_width), overhang_bbx.max).polygon()), self));
        append(sub_overhangs,
               intersection_ex(ExPolygon(BoundingBox(Point(overhang_bbx.min(0), cent.y() + gap_width), Point(cent.x() - gap_width, overhang_bbx.max(1))).polygon()), self));
        append(sub_overhangs,
               intersection_ex(ExPolygon(BoundingBox(Point(cent.x() + gap_width, overhang_bbx.min(1)), Point(overhang_bbx.max(0), cent.y() - gap_width)).polygon()), self));
    }
    return sub_overhangs;
}

// BBS: second moment of area of a polygon
inline bool compSecondMoment(Polygon poly, Vec2d& sm)
{
    if (poly.is_clockwise())
        poly.make_counter_clockwise();

    sm = Vec2d(0., 0.);
    if (poly.points.size() >= 3) {
        Vec2d p1 = poly.points.back().cast<double>();
        for (const Point& p : poly.points) {
            Vec2d p2 = p.cast<double>();
            double a = cross2(p1, p2);

            sm += Vec2d((p1.y() * p1.y() + p1.y() * p2.y() + p2.y() * p2.y()), (p1.x() * p1.x() + p1.x() * p2.x() + p2.x() * p2.x())) * a / 12;
            p1 = p2;
        }
        return true;
    }
    return false;
}
// BBS: properties of an expolygon
struct ExPolyProp
{
    double aera = 0;
    Vec2d  centroid;
    Vec2d  secondMomentOfAreaRespectToCentroid;

};
// BBS: second moment of area of an expolyon
inline bool compSecondMoment(const ExPolygon& expoly, ExPolyProp& expolyProp)
{
    double aera = expoly.contour.area();
    Vec2d cent = expoly.contour.centroid().cast<double>() * aera;
    Vec2d sm;
    if (!compSecondMoment(expoly.contour, sm))
        return false;

    for (auto& hole : expoly.holes) {
        double a = hole.area();
        aera += hole.area();
        cent += hole.centroid().cast<double>() * a;
        Vec2d smh;
        if (compSecondMoment(hole, smh))
            sm += -smh;
    }

    cent = cent / aera;
    sm = sm - Vec2d(cent.y() * cent.y(), cent.x() * cent.x()) * aera;
    expolyProp.aera = aera;
    expolyProp.centroid = cent;
    expolyProp.secondMomentOfAreaRespectToCentroid = sm;
    return true;
}

// BBS: second moment of area of expolygons
inline bool compSecondMoment(const ExPolygons& expolys, double& smExpolysX, double& smExpolysY)
{
    if (expolys.empty()) return false;
    std::vector<ExPolyProp> props;
    for (const ExPolygon& expoly : expolys) {
        ExPolyProp prop;
        if (compSecondMoment(expoly, prop))
            props.push_back(prop);
    }
    if (props.empty())
        return false;
    double totalArea = 0.;
    Vec2d staticMoment(0., 0.);
    for (const ExPolyProp& prop : props) {
        totalArea += prop.aera;
        staticMoment += prop.centroid * prop.aera;
    }
    double totalCentroidX = staticMoment.x() / totalArea;
    double totalCentroidY = staticMoment.y() / totalArea;

    smExpolysX = 0;
    smExpolysY = 0;
    for (const ExPolyProp& prop : props) {
        double deltaX = prop.centroid.x() - totalCentroidX;
        double deltaY = prop.centroid.y() - totalCentroidY;
        smExpolysX += prop.secondMomentOfAreaRespectToCentroid.x() + prop.aera * deltaY * deltaY;
        smExpolysY += prop.secondMomentOfAreaRespectToCentroid.y() + prop.aera * deltaX * deltaX;
    }

    return true;
}

inline double map_moment_to_expansion(const ExPolygon &self, double speed, double height)
{
    if (height <= 0 || speed <= 0) return 0;
    double Ixx = 0, Iyy = 0;
    compSecondMoment(ExPolygons{self}, Ixx, Iyy);
    Ixx           = Ixx * pow(SCALING_FACTOR, 4);
    Iyy           = Iyy * pow(SCALING_FACTOR, 4);

    auto bbox = get_extents(self);
    const double bboxX = bbox.size()(0);
    const double bboxY = bbox.size()(1);
    double        height_to_area = std::max(height / Ixx * (bboxY * SCALING_FACTOR), height / Iyy * (bboxX * SCALING_FACTOR)) * height / 1920;

    double brim_width = height_to_area * speed;
    return std::max(std::min(brim_width, 10.), 1.);
}

[[nodiscard]] inline Polygons safe_union(const Polygons first, const Polygons second = {})
{
    // unionPolygons can slowly remove Polygons under certain circumstances, because of rounding issues (Polygons that have a thin area).
    // This does not cause a problem when actually using it on large areas, but as influence areas (representing centerpoints) can be very thin, this does occur so this ugly
    // workaround is needed Here is an example of a Polygons object that will loose vertices when unioning, and will be gone after a few times unionPolygons was called:
    /*
    Polygons example;
    Polygon exampleInner;
    exampleInner.add(Point(120410,83599));//A
    exampleInner.add(Point(120384,83643));//B
    exampleInner.add(Point(120399,83618));//C
    exampleInner.add(Point(120414,83591));//D
    exampleInner.add(Point(120423,83570));//E
    exampleInner.add(Point(120419,83580));//F
    example.add(exampleInner);
    for(int i=0;i<10;i++){
         log("Iteration %d Example area: %f\n",i,area(example));
         example=example.unionPolygons();
    }
*/

    Polygons result;
    if (!first.empty() || !second.empty()) {
        result = union_(first, second);
        if (result.empty()) {
            BOOST_LOG_TRIVIAL(debug) << "Caught an area destroying union, enlarging areas a bit.";
            // just take the few lines we have, and offset them a tiny bit. Needs to be offsetPolylines, as offset may aleady have problems with the area.
            result = union_(offset(to_polylines(first), scaled<float>(0.002), jtMiter, 1.2), offset(to_polylines(second), scaled<float>(0.002), jtMiter, 1.2));
        }
    }

    return result;
}
[[nodiscard]] inline ExPolygons safe_union(const ExPolygons first, const ExPolygons second = {})
{
    ExPolygons result;
    if (!first.empty() || !second.empty()) {
        result = union_ex(first, second);
        if (result.empty()) {
            BOOST_LOG_TRIVIAL(debug) << "Caught an area destroying union, enlarging areas a bit.";
            // just take the few lines we have, and offset them a tiny bit. Needs to be offsetPolylines, as offset may aleady have problems with the area.
            Polygons result_polys = union_(offset(to_polylines(first), scaled<float>(0.002), jtMiter, 1.2), offset(to_polylines(second), scaled<float>(0.002), jtMiter, 1.2));
            for (auto &poly : result_polys) result.emplace_back(ExPolygon(poly));
        }
    }

    return result;
}

/*!
 * \brief Offsets (increases the area of) a polygons object in multiple steps to ensure that it does not lag through over a given obstacle.
 * \param me[in] Polygons object that has to be offset.
 * \param distance[in] The distance by which me should be offset. Expects values >=0.
 * \param collision[in] The area representing obstacles.
 * \param last_step_offset_without_check[in] The most it is allowed to offset in one step.
 * \param min_amount_offset[in] How many steps have to be done at least. As this uses round offset this increases the amount of vertices, which may be required if Polygons get
 * very small. Required as arcTolerance is not exposed in offset, which should result with a similar result. \return The resulting Polygons object.
 */
[[nodiscard]] inline Polygons safe_offset_inc(
    const Polygons &me, coord_t distance, const Polygons &collision, coord_t safe_step_size, coord_t last_step_offset_without_check, size_t min_amount_offset)
{
    bool     do_final_difference = last_step_offset_without_check == 0;
    Polygons ret                 = safe_union(me); // ensure sane input

    // Trim the collision polygons with the region of interest for diff() efficiency.
    Polygons collision_trimmed_buffer;
    auto     collision_trimmed = [&collision_trimmed_buffer, &collision, &ret, distance]() -> const Polygons     &{
        if (collision_trimmed_buffer.empty() && !collision.empty())
            collision_trimmed_buffer = ClipperUtils::clip_clipper_polygons_with_subject_bbox(collision, get_extents(ret).inflated(std::max<coord_t>(0, distance) + SCALED_EPSILON));
        return collision_trimmed_buffer;
    };

    if (distance == 0) return do_final_difference ? diff(ret, collision_trimmed()) : union_(ret);
    if (safe_step_size < 0 || last_step_offset_without_check < 0) {
        BOOST_LOG_TRIVIAL(error) << "Offset increase got invalid parameter!";
        return do_final_difference ? diff(ret, collision_trimmed()) : union_(ret);
    }

    coord_t step_size = safe_step_size;
    int     steps     = distance > last_step_offset_without_check ? (distance - last_step_offset_without_check) / step_size : 0;
    if (distance - steps * step_size > last_step_offset_without_check) {
        if ((steps + 1) * step_size <= distance)
            // This will be the case when last_step_offset_without_check >= safe_step_size
            ++steps;
        else
            do_final_difference = true;
    }
    if (steps + (distance < last_step_offset_without_check || (distance % step_size) != 0) < int(min_amount_offset) && min_amount_offset > 1) {
        // yes one can add a bool as the standard specifies that a result from compare operators has to be 0 or 1
        // reduce the stepsize to ensure it is offset the required amount of times
        step_size = distance / min_amount_offset;
        if (step_size >= safe_step_size) {
            // effectivly reduce last_step_offset_without_check
            step_size = safe_step_size;
            steps     = min_amount_offset;
        } else
            steps = distance / step_size;
    }
    // offset in steps
    for (int i = 0; i < steps; ++i) {
        ret = diff(offset(ret, step_size, ClipperLib::jtRound, scaled<float>(0.01)), collision_trimmed());
        // ensure that if many offsets are done the performance does not suffer extremely by the new vertices of jtRound.
        if (i % 10 == 7) ret = polygons_simplify(ret, scaled<double>(0.015));
    }
    // offset the remainder
    float last_offset = distance - steps * step_size;
    if (last_offset > SCALED_EPSILON) ret = offset(ret, distance - steps * step_size, ClipperLib::jtRound, scaled<float>(0.01));
    ret = polygons_simplify(ret, scaled<double>(0.015));

    if (do_final_difference) ret = diff(ret, collision_trimmed());
    return union_(ret);
}


/*!
 * \brief Offsets (increases the area of) a polygons object in multiple steps to ensure that it does not lag through over a given obstacle.
 * \param me[in] Polygons object that has to be offset.
 * \param distance[in] The distance by which me should be offset. Expects values >=0.
 * \param CollisionPolyType collision[in] The area representing obstacles. CollisionPolyType may be ExPolygons or Polygons.
 * \param last_step_offset_without_check[in] The most it is allowed to offset in one step.
 * \param min_amount_offset[in] How many steps have to be done at least. As this uses round offset this increases the amount of vertices, which may be required if Polygons get
 * very small. Required as arcTolerance is not exposed in offset, which should result with a similar result. \return The resulting Polygons object.
 */
template<typename CollisionPolyType>
[[nodiscard]] ExPolygons safe_offset_inc(
    const ExPolygons &me, coord_t distance, const CollisionPolyType &collision, coord_t safe_step_size, coord_t last_step_offset_without_check, size_t min_amount_offset)
{
    bool     do_final_difference = last_step_offset_without_check == 0;
    ExPolygons ret               = safe_union(me); // ensure sane input

    // Trim the collision polygons with the region of interest for diff() efficiency.
    Polygons collision_trimmed_buffer;
    auto     collision_trimmed = [&collision_trimmed_buffer, &collision, &ret, distance]() -> const Polygons     &{
        if (collision_trimmed_buffer.empty() && !collision.empty())
            collision_trimmed_buffer = ClipperUtils::clip_clipper_polygons_with_subject_bbox(collision, get_extents(ret).inflated(std::max<coord_t>(0, distance) + SCALED_EPSILON));
        return collision_trimmed_buffer;
    };

    if (distance == 0) return do_final_difference ? diff_ex(ret, collision_trimmed()) : union_ex(ret);
    if (safe_step_size < 0 || last_step_offset_without_check < 0) {
        BOOST_LOG_TRIVIAL(error) << "Offset increase got invalid parameter!";
        return do_final_difference ? diff_ex(ret, collision_trimmed()) : union_ex(ret);
    }

    coord_t step_size = safe_step_size;
    int     steps     = distance > last_step_offset_without_check ? (distance - last_step_offset_without_check) / step_size : 0;
    if (distance - steps * step_size > last_step_offset_without_check) {
        if ((steps + 1) * step_size <= distance)
            // This will be the case when last_step_offset_without_check >= safe_step_size
            ++steps;
        else
            do_final_difference = true;
    }
    if (steps + (distance < last_step_offset_without_check || (distance % step_size) != 0) < int(min_amount_offset) && min_amount_offset > 1) {
        // yes one can add a bool as the standard specifies that a result from compare operators has to be 0 or 1
        // reduce the stepsize to ensure it is offset the required amount of times
        step_size = distance / min_amount_offset;
        if (step_size >= safe_step_size) {
            // effectivly reduce last_step_offset_without_check
            step_size = safe_step_size;
            steps     = min_amount_offset;
        } else
            steps = distance / step_size;
    }
    // offset in steps
    for (int i = 0; i < steps; ++i) {
        ret = diff_ex(offset_ex(ret, step_size, ClipperLib::jtRound, scaled<float>(0.01)), collision_trimmed());
        // ensure that if many offsets are done the performance does not suffer extremely by the new vertices of jtRound.
        if (i % 10 == 7) ret = expolygons_simplify(ret, scaled<double>(0.015));
    }
    // offset the remainder
    float last_offset = distance - steps * step_size;
    if (last_offset > SCALED_EPSILON) ret = offset_ex(ret, distance - steps * step_size, ClipperLib::jtRound, scaled<float>(0.01));
    ret = expolygons_simplify(ret, scaled<double>(0.015));

    if (do_final_difference) ret = diff_ex(ret, collision_trimmed());
    return union_ex(ret);
}



} // namespace BS
} // namespace Slic3r

#endif /* slic3r_TreeSupportBSCompat_hpp_ */
