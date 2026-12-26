#include "MultiMaterialSegmentation.hpp"
#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "Config.hpp"
#include "EdgeGrid.hpp"
#include "Geometry/VoronoiOffset.hpp"
#include "Geometry/Voronoi.hpp"
#include "Flow.hpp"
#include "ExPolygon.hpp"
#include "Layer.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Line.hpp"
#include "Model.hpp"
#include "Print.hpp"
#include "Geometry/VoronoiVisualUtils.hpp"
#include "Geometry/VoronoiUtils.hpp"
#include "MutablePolygon.hpp"
#include "Utils.hpp"
#include "PrintConfig.hpp"
#include "TriangleMeshSlicer.hpp"
#include "Surface.hpp"
#include "libslic3r.h"

#include <numeric>
#include <cmath>
#include <cstddef>
#include <list>
#include <cstdint>
#include <cassert>
#include <algorithm>
#include <cstdlib>
#include <boost/container_hash/hash.hpp>
#include <math.h>
#include <functional>
#include <iterator>
#include <array>
#include <limits>
#include <utility>
#include <unordered_set>

#include <boost/log/trivial.hpp>
#include <tbb/parallel_for.h>
#include <mutex>
#include <boost/thread/lock_guard.hpp>
#include <vector>
#include <queue>
#include "SurfaceCollection.hpp"

namespace Slic3r { enum class EnforcerBlockerType : int8_t; }

//#define MM_SEGMENTATION_DEBUG_GRAPH
//#define MM_SEGMENTATION_DEBUG_REGIONS
//#define MM_SEGMENTATION_DEBUG_INPUT
//#define MM_SEGMENTATION_DEBUG_PAINTED_LINES
//#define MM_SEGMENTATION_DEBUG_COLORIZED_POLYGONS

#if defined(MM_SEGMENTATION_DEBUG_GRAPH) || defined(MM_SEGMENTATION_DEBUG_REGIONS) || \
    defined(MM_SEGMENTATION_DEBUG_INPUT) || defined(MM_SEGMENTATION_DEBUG_PAINTED_LINES) || \
    defined(MM_SEGMENTATION_DEBUG_COLORIZED_POLYGONS)
#define MM_SEGMENTATION_DEBUG
#endif

//#define MM_SEGMENTATION_DEBUG_TOP_BOTTOM

namespace Slic3r {
using boost::polygon::voronoi_diagram;
using VD = Geometry::VoronoiDiagram;

static inline Point mk_point(const Voronoi::VD::vertex_type *point) { return {coord_t(point->x()), coord_t(point->y())}; }

static inline Point mk_point(const Voronoi::Internal::point_type &point) { return {coord_t(point.x()), coord_t(point.y())}; }

static inline Point mk_point(const voronoi_diagram<double>::vertex_type &point) { return {coord_t(point.x()), coord_t(point.y())}; }

static inline Point mk_point(const Vec2d &point) { return {coord_t(std::round(point.x())), coord_t(std::round(point.y()))}; }

static inline Vec2d mk_vec2(const voronoi_diagram<double>::vertex_type *point) { return {point->x(), point->y()}; }

static bool vertex_equal_to_point(const Voronoi::VD::vertex_type &vertex, const Vec2d &ipt)
{
    // Convert ipt to doubles, force the 80bit FPU temporary to 64bit and then compare.
    // This should work with any settings of math compiler switches and the C++ compiler
    // shall understand the memcpies as type punning and it shall optimize them out.
    using ulp_cmp_type = boost::polygon::detail::ulp_comparison<double>;
    ulp_cmp_type         ulp_cmp;
    static constexpr int ULPS = boost::polygon::voronoi_diagram_traits<double>::vertex_equality_predicate_type::ULPS;
    return ulp_cmp(vertex.x(), ipt.x(), ULPS) == ulp_cmp_type::EQUAL && ulp_cmp(vertex.y(), ipt.y(), ULPS) == ulp_cmp_type::EQUAL;
}

static inline bool vertex_equal_to_point(const Voronoi::VD::vertex_type *vertex, const Vec2d &ipt) { return vertex_equal_to_point(*vertex, ipt); }

struct MMU_Graph
{
    enum class ARC_TYPE { BORDER, NON_BORDER };

    struct Arc
    {
        size_t   from_idx;
        size_t   to_idx;
        int      color;
        ARC_TYPE type;

        bool operator==(const Arc &rhs) const { return (from_idx == rhs.from_idx) && (to_idx == rhs.to_idx) && (color == rhs.color) && (type == rhs.type); }
        bool operator!=(const Arc &rhs) const { return !operator==(rhs); }
    };

    struct Node
    {
        Vec2d             point;
        std::list<size_t> arc_idxs;

        void remove_edge(const size_t to_idx, MMU_Graph &graph)
        {
            for (auto arc_it = this->arc_idxs.begin(); arc_it != this->arc_idxs.end(); ++arc_it) {
                MMU_Graph::Arc &arc = graph.arcs[*arc_it];
                if (arc.to_idx == to_idx) {
                    assert(arc.type != ARC_TYPE::BORDER);
                    this->arc_idxs.erase(arc_it);
                    break;
                }
            }
        }
    };

    std::vector<MMU_Graph::Node> nodes;
    std::vector<MMU_Graph::Arc>  arcs;
    size_t                       all_border_points{};

    std::vector<size_t> polygon_idx_offset;
    std::vector<size_t> polygon_sizes;

    void remove_edge(const size_t from_idx, const size_t to_idx)
    {
        nodes[from_idx].remove_edge(to_idx, *this);
        nodes[to_idx].remove_edge(from_idx, *this);
    }

    [[nodiscard]] size_t get_global_index(const size_t poly_idx, const size_t point_idx) const { return polygon_idx_offset[poly_idx] + point_idx; }

    void append_edge(const size_t &from_idx, const size_t &to_idx, int color = -1, ARC_TYPE type = ARC_TYPE::NON_BORDER)
    {
        // Don't append duplicate edges between the same nodes.
        for (const size_t &arc_idx : this->nodes[from_idx].arc_idxs)
            if (arcs[arc_idx].to_idx == to_idx) return;
        for (const size_t &arc_idx : this->nodes[to_idx].arc_idxs)
            if (arcs[arc_idx].to_idx == from_idx) return;

        this->nodes[from_idx].arc_idxs.push_back(this->arcs.size());
        this->arcs.push_back({from_idx, to_idx, color, type});

        // Always insert only one directed arc for the input polygons.
        // Two directed arcs in both directions are inserted if arcs aren't between points of the input polygons.
        if (type == ARC_TYPE::NON_BORDER) {
            this->nodes[to_idx].arc_idxs.push_back(this->arcs.size());
            this->arcs.push_back({to_idx, from_idx, color, type});
        }
    }

    // It assumes that between points of the input polygons is always only one directed arc,
    // with the same direction as lines of the input polygon.
    [[nodiscard]] MMU_Graph::Arc get_border_arc(size_t idx) const
    {
        assert(idx < this->all_border_points);
        return this->arcs[idx];
    }

    [[nodiscard]] size_t nodes_count() const { return this->nodes.size(); }

    void remove_nodes_with_one_arc()
    {
        std::queue<size_t> update_queue;
        for (const MMU_Graph::Node &node : this->nodes) {
            size_t node_idx = &node - &this->nodes.front();
            // Skip nodes that represent points of input polygons.
            if (node.arc_idxs.size() == 1 && node_idx >= this->all_border_points) update_queue.emplace(&node - &this->nodes.front());
        }

        while (!update_queue.empty()) {
            size_t           node_from_idx = update_queue.front();
            MMU_Graph::Node &node_from     = this->nodes[update_queue.front()];
            update_queue.pop();
            if (node_from.arc_idxs.empty()) continue;

            assert(node_from.arc_idxs.size() == 1);
            size_t           node_to_idx = arcs[node_from.arc_idxs.front()].to_idx;
            MMU_Graph::Node &node_to     = this->nodes[node_to_idx];
            this->remove_edge(node_from_idx, node_to_idx);
            if (node_to.arc_idxs.size() == 1 && node_to_idx >= this->all_border_points) update_queue.emplace(node_to_idx);
        }
    }

    void add_contours(const std::vector<std::vector<ColoredLine>> &color_poly)
    {
        this->all_border_points = nodes.size();
        this->polygon_sizes     = std::vector<size_t>(color_poly.size());
        for (size_t polygon_idx = 0; polygon_idx < color_poly.size(); ++polygon_idx) this->polygon_sizes[polygon_idx] = color_poly[polygon_idx].size();
        this->polygon_idx_offset    = std::vector<size_t>(color_poly.size());
        this->polygon_idx_offset[0] = 0;
        for (size_t polygon_idx = 1; polygon_idx < color_poly.size(); ++polygon_idx) {
            this->polygon_idx_offset[polygon_idx] = this->polygon_idx_offset[polygon_idx - 1] + color_poly[polygon_idx - 1].size();
        }

        size_t poly_idx = 0;
        for (const std::vector<ColoredLine> &color_lines : color_poly) {
            size_t line_idx = 0;
            for (const ColoredLine &color_line : color_lines) {
                size_t from_idx = this->get_global_index(poly_idx, line_idx);
                size_t to_idx   = this->get_global_index(poly_idx, (line_idx + 1) % color_lines.size());
                this->append_edge(from_idx, to_idx, color_line.color, ARC_TYPE::BORDER);
                ++line_idx;
            }
            ++poly_idx;
        }
    }

    // Nodes 0..all_border_points are only one with are on countour. Other vertexis are consider as not on coouter. So we check if base on attach index
    inline bool is_vertex_on_contour(const Voronoi::VD::vertex_type *vertex) const
    {
        assert(vertex != nullptr);
        return vertex->color() < this->all_border_points;
    }

    [[nodiscard]] inline bool is_edge_attach_to_contour(const voronoi_diagram<double>::const_edge_iterator &edge_iterator) const
    {
        return this->is_vertex_on_contour(edge_iterator->vertex0()) || this->is_vertex_on_contour(edge_iterator->vertex1());
    }

    [[nodiscard]] inline bool is_edge_connecting_two_contour_vertices(const voronoi_diagram<double>::const_edge_iterator &edge_iterator) const
    {
        return this->is_vertex_on_contour(edge_iterator->vertex0()) && this->is_vertex_on_contour(edge_iterator->vertex1());
    }

    // All Voronoi vertices are post-processes to merge very close vertices to single. Witch eliminates issues with intersection edges.
    // Also, Voronoi vertices outside of the bounding of input polygons are throw away by marking them.
    void append_voronoi_vertices(const Geometry::VoronoiDiagram &vd, const Polygons &color_poly_tmp, BoundingBox bbox)
    {
        bbox.offset(SCALED_EPSILON);

        struct CPoint
        {
            CPoint() = delete;
            CPoint(const Vec2d &point, size_t contour_idx, size_t point_idx) : m_point_double(point), m_point(mk_point(point)), m_point_idx(point_idx), m_contour_idx(contour_idx)
            {}
            CPoint(const Vec2d &point, size_t point_idx) : m_point_double(point), m_point(mk_point(point)), m_point_idx(point_idx), m_contour_idx(0) {}
            const Vec2d m_point_double;
            const Point m_point;
            size_t      m_point_idx;
            size_t      m_contour_idx;

            [[nodiscard]] const Vec2d &point_double() const { return m_point_double; }
            [[nodiscard]] const Point &point() const { return m_point; }
            bool                       operator==(const CPoint &rhs) const
            {
                return this->m_point_double == rhs.m_point_double && this->m_contour_idx == rhs.m_contour_idx && this->m_point_idx == rhs.m_point_idx;
            }
        };
        struct CPointAccessor
        {
            const Point *operator()(const CPoint &pt) const { return &pt.point(); }
        };
        typedef ClosestPointInRadiusLookup<CPoint, CPointAccessor> CPointLookupType;

        CPointLookupType closest_voronoi_point(coord_t(SCALED_EPSILON));
        CPointLookupType closest_contour_point(3 * coord_t(SCALED_EPSILON));
        for (const Polygon &polygon : color_poly_tmp)
            for (const Point &pt : polygon.points) closest_contour_point.insert(CPoint(Vec2d(pt.x(), pt.y()), &polygon - &color_poly_tmp.front(), &pt - &polygon.points.front()));

        for (const voronoi_diagram<double>::vertex_type &vertex : vd.vertices()) {
            vertex.color(-1);
            Vec2d vertex_point_double = Vec2d(vertex.x(), vertex.y());
            Point vertex_point        = mk_point(vertex);

            const Vec2d &first_point_double  = this->nodes[this->get_border_arc(vertex.incident_edge()->cell()->source_index()).from_idx].point;
            const Vec2d &second_point_double = this->nodes[this->get_border_arc(vertex.incident_edge()->twin()->cell()->source_index()).from_idx].point;

            if (vertex_equal_to_point(&vertex, first_point_double)) {
                assert(vertex.color() != vertex.incident_edge()->cell()->source_index());
                assert(vertex.color() != vertex.incident_edge()->twin()->cell()->source_index());
                vertex.color(this->get_border_arc(vertex.incident_edge()->cell()->source_index()).from_idx);
            } else if (vertex_equal_to_point(&vertex, second_point_double)) {
                assert(vertex.color() != vertex.incident_edge()->cell()->source_index());
                assert(vertex.color() != vertex.incident_edge()->twin()->cell()->source_index());
                vertex.color(this->get_border_arc(vertex.incident_edge()->twin()->cell()->source_index()).from_idx);
            } else if (bbox.contains(vertex_point)) {
                if (auto [contour_pt, c_dist_sqr] = closest_contour_point.find(vertex_point); contour_pt != nullptr && c_dist_sqr < Slic3r::sqr(3 * SCALED_EPSILON)) {
                    vertex.color(this->get_global_index(contour_pt->m_contour_idx, contour_pt->m_point_idx));
                } else if (auto [voronoi_pt, v_dist_sqr] = closest_voronoi_point.find(vertex_point); voronoi_pt == nullptr || v_dist_sqr >= Slic3r::sqr(SCALED_EPSILON / 10.0)) {
                    closest_voronoi_point.insert(CPoint(vertex_point_double, this->nodes_count()));
                    vertex.color(this->nodes_count());
                    this->nodes.push_back({vertex_point_double});
                } else {
                    // Boost Voronoi diagram generator sometimes creates two very closed points instead of one point.
                    // For the example points (146872.99999999997, -146872.99999999997) and (146873, -146873), this example also included in Voronoi generator test cases.
                    std::vector<std::pair<const CPoint *, double>> all_closes_c_points = closest_voronoi_point.find_all(vertex_point);
                    int                                            merge_to_point      = -1;
                    for (const std::pair<const CPoint *, double> &c_point : all_closes_c_points)
                        if ((vertex_point_double - c_point.first->point_double()).squaredNorm() <= Slic3r::sqr(EPSILON)) {
                            merge_to_point = int(c_point.first->m_point_idx);
                            break;
                        }

                    if (merge_to_point != -1) {
                        vertex.color(merge_to_point);
                    } else {
                        closest_voronoi_point.insert(CPoint(vertex_point_double, this->nodes_count()));
                        vertex.color(this->nodes_count());
                        this->nodes.push_back({vertex_point_double});
                    }
                }
            }
        }
    }

    void garbage_collect()
    {
        std::vector<int> nodes_map(this->nodes.size(), -1);
        int              nodes_count = 0;
        size_t           arcs_count  = 0;
        for (const MMU_Graph::Node &node : this->nodes)
            if (size_t node_idx = &node - &this->nodes.front(); !node.arc_idxs.empty()) {
                nodes_map[node_idx] = nodes_count++;
                arcs_count += node.arc_idxs.size();
            }

        std::vector<MMU_Graph::Node> new_nodes;
        std::vector<MMU_Graph::Arc>  new_arcs;
        new_nodes.reserve(nodes_count);
        new_arcs.reserve(arcs_count);
        for (const MMU_Graph::Node &node : this->nodes)
            if (size_t node_idx = &node - &this->nodes.front(); nodes_map[node_idx] >= 0) {
                new_nodes.push_back({node.point});
                for (const size_t &arc_idx : node.arc_idxs) {
                    const Arc &arc = this->arcs[arc_idx];
                    new_nodes.back().arc_idxs.emplace_back(new_arcs.size());
                    new_arcs.push_back({size_t(nodes_map[arc.from_idx]), size_t(nodes_map[arc.to_idx]), arc.color, arc.type});
                }
            }

        this->nodes = std::move(new_nodes);
        this->arcs  = std::move(new_arcs);
    }
};

static Polygon colored_points_to_polygon(const std::vector<ColoredLine> &lines)
{
    Polygon out;
    out.points.reserve(lines.size());
    for (const ColoredLine &l : lines) out.points.emplace_back(l.line.a);
    return out;
}

static Polygons colored_points_to_polygon(const std::vector<std::vector<ColoredLine>> &lines)
{
    Polygons out;
    out.reserve(lines.size());
    for (const std::vector<ColoredLine> &l : lines) out.emplace_back(colored_points_to_polygon(l));
    return out;
}

static std::vector<std::vector<const MMU_Graph::Arc *>> get_all_next_arcs(
    const MMU_Graph &graph, std::vector<bool> &used_arcs, const Linef &process_line, const MMU_Graph::Arc &original_arc, const int color)
{
    std::vector<std::vector<const MMU_Graph::Arc *>> all_next_arcs;
    for (const size_t &arc_idx : graph.nodes[original_arc.to_idx].arc_idxs) {
        std::vector<const MMU_Graph::Arc *> next_continue_arc;

        const MMU_Graph::Arc &arc = graph.arcs[arc_idx];
        if (graph.nodes[arc.to_idx].point == process_line.a || used_arcs[arc_idx]) continue;

        if (original_arc.type == MMU_Graph::ARC_TYPE::BORDER && original_arc.color != color) continue;

        if (arc.type == MMU_Graph::ARC_TYPE::BORDER && arc.color != color) continue;

        Vec2d arc_line = graph.nodes[arc.to_idx].point - graph.nodes[arc.from_idx].point;
        next_continue_arc.emplace_back(&arc);
        all_next_arcs.emplace_back(next_continue_arc);
    }
    return all_next_arcs;
}

static std::vector<const MMU_Graph::Arc *> get_next_arc(
    const MMU_Graph &graph, std::vector<bool> &used_arcs, const Linef &process_line, const MMU_Graph::Arc &original_arc, const int color)
{
    std::vector<const MMU_Graph::Arc *> res;

    std::vector<std::vector<const MMU_Graph::Arc *>> all_next_arcs = get_all_next_arcs(graph, used_arcs, process_line, original_arc, color);
    if (all_next_arcs.empty()) {
        res.emplace_back(&original_arc);
        return res;
    }

    std::vector<std::pair<std::vector<const MMU_Graph::Arc *>, double>> sorted_arcs;
    for (auto next_arc : all_next_arcs) {
        if (next_arc.empty()) continue;

        Vec2d process_line_vec_n   = (process_line.a - process_line.b).normalized();
        Vec2d neighbour_line_vec_n = (graph.nodes[next_arc.back()->to_idx].point - graph.nodes[next_arc.back()->from_idx].point).normalized();

        double angle = ::acos(std::clamp(neighbour_line_vec_n.dot(process_line_vec_n), -1.0, 1.0));
        if (Slic3r::cross2(neighbour_line_vec_n, process_line_vec_n) < 0.0) angle = 2.0 * (double) PI - angle;

        sorted_arcs.emplace_back(next_arc, angle);
    }

    std::sort(sorted_arcs.begin(), sorted_arcs.end(),
              [](std::pair<std::vector<const MMU_Graph::Arc *>, double> &l, std::pair<std::vector<const MMU_Graph::Arc *>, double> &r) -> bool { return l.second < r.second; });

    // Try to return left most edge witch is unused
    for (auto &sorted_arc : sorted_arcs) {
        if (size_t arc_idx = sorted_arc.first.back() - &graph.arcs.front(); !used_arcs[arc_idx]) return sorted_arc.first;
    }

    if (sorted_arcs.empty()) {
        res.emplace_back(&original_arc);
        return res;
    }

    return sorted_arcs.front().first;
}

static bool is_profile_self_interaction(Polygon poly)
{
    auto  lines = poly.lines();
    Point intersection;
    for (int i = 0; i < lines.size(); ++i) {
        for (int j = i + 2; j < std::min(lines.size(), lines.size() + i - 1); ++j) {
            if (lines[i].intersection(lines[j], &intersection)) return true;
        }
    }
    return false;
}

static inline Polygon to_polygon(const std::vector<std::pair<size_t, Linef>> &id_to_lines)
{
    std::vector<Linef> lines;
    for (auto id_to_line : id_to_lines) lines.emplace_back(id_to_line.second);

    Polygon poly_out;
    poly_out.points.reserve(lines.size());
    for (const Linef &line : lines) poly_out.points.emplace_back(mk_point(line.a));
    return poly_out;
}

static std::vector<ExPolygons> extract_colored_segments(const MMU_Graph& graph, const size_t num_facets_states)
{
    std::vector<bool> used_arcs(graph.arcs.size(), false);

    auto all_arc_used = [&used_arcs](const MMU_Graph::Node &node) -> bool {
        return std::all_of(node.arc_idxs.cbegin(), node.arc_idxs.cend(), [&used_arcs](const size_t &arc_idx) -> bool { return used_arcs[arc_idx]; });
    };

    std::vector<ExPolygons> expolygons_segments(num_facets_states);
    for (size_t node_idx = 0; node_idx < graph.all_border_points; ++node_idx) {
        const MMU_Graph::Node &node = graph.nodes[node_idx];

        for (const size_t &arc_idx : node.arc_idxs) {
            const MMU_Graph::Arc &arc = graph.arcs[arc_idx];
            if (arc.type == MMU_Graph::ARC_TYPE::NON_BORDER || used_arcs[arc_idx]) continue;

            Linef process_line(graph.nodes[arc.from_idx].point, graph.nodes[arc.to_idx].point);
            used_arcs[arc_idx] = true;

            std::vector<std::pair<size_t, Linef>> arc_id_to_face_lines;
            arc_id_to_face_lines.emplace_back(std::make_pair(arc_idx, process_line));
            Vec2d start_p = process_line.a;

            Linef                 p_vec = process_line;
            const MMU_Graph::Arc *p_arc = &arc;
            bool                  flag  = false;
            do {
                std::vector<const MMU_Graph::Arc *> nexts = get_next_arc(graph, used_arcs, p_vec, *p_arc, arc.color);
                for (auto next : nexts) {
                    size_t next_arc_idx = next - &graph.arcs.front();
                    if (used_arcs[next_arc_idx]) {
                        flag = true;
                        break;
                    }
                }

                if (flag) break;

                for (auto next : nexts) {
                    size_t next_arc_idx = next - &graph.arcs.front();
                    arc_id_to_face_lines.emplace_back(std::make_pair(next_arc_idx, Linef(graph.nodes[next->from_idx].point, graph.nodes[next->to_idx].point)));
                    used_arcs[next_arc_idx] = true;
                }

                p_vec = Linef(graph.nodes[nexts.back()->from_idx].point, graph.nodes[nexts.back()->to_idx].point);
                p_arc = nexts.back();

            } while (graph.nodes[p_arc->to_idx].point != start_p || !all_arc_used(graph.nodes[p_arc->to_idx]));

            if (Polygon poly = to_polygon(arc_id_to_face_lines); poly.is_counter_clockwise() && poly.is_valid()) {
                expolygons_segments[arc.color].emplace_back(std::move(poly));
            } else {
                while (arc_id_to_face_lines.size() > 1) {
                    auto id_to_line             = arc_id_to_face_lines.back();
                    used_arcs[id_to_line.first] = false;
                    arc_id_to_face_lines.pop_back();
                    Linef add_line(arc_id_to_face_lines.back().second.b, arc_id_to_face_lines.front().second.a);
                    arc_id_to_face_lines.emplace_back(std::make_pair(-1, add_line));
                    Polygon poly = to_polygon(arc_id_to_face_lines);
                    if (!is_profile_self_interaction(poly) && poly.is_counter_clockwise() && poly.is_valid()) {
                        expolygons_segments[arc.color].emplace_back(std::move(poly));
                        break;
                    }
                    arc_id_to_face_lines.pop_back();
                }
            }
        }
    }
    return expolygons_segments;
}

bool is_equal(float left, float right, float eps = 1e-3) {
    return abs(left - right) <= eps;
}

bool is_less(float left, float right, float eps = 1e-3) {
    return left + eps < right;
}

// Assumes that is at most same projected_l length or below than projection_l
static bool project_line_on_line(const Line &projection_l, const Line &projected_l, Line *new_projected)
{
    const Vec2d  v1 = (projection_l.b - projection_l.a).cast<double>();
    const Vec2d  va = (projected_l.a - projection_l.a).cast<double>();
    const Vec2d  vb = (projected_l.b - projection_l.a).cast<double>();
    const double l2 = v1.squaredNorm(); // avoid a sqrt
    if (l2 == 0.0)
        return false;
    double t1 = va.dot(v1) / l2;
    double t2 = vb.dot(v1) / l2;
    t1        = std::clamp(t1, 0., 1.);
    t2        = std::clamp(t2, 0., 1.);
    assert(t1 >= 0.);
    assert(t2 >= 0.);
    assert(t1 <= 1.);
    assert(t2 <= 1.);

    Point p1       = projection_l.a + (t1 * v1).cast<coord_t>();
    Point p2       = projection_l.a + (t2 * v1).cast<coord_t>();
    *new_projected = Line(p1, p2);
    return true;
}

struct PaintedLine
{
    size_t contour_idx;
    size_t line_idx;
    Line   projected_line;
    int    color;
};

struct PaintedLineVisitor
{
    PaintedLineVisitor(const EdgeGrid::Grid &grid, std::vector<PaintedLine> &painted_lines, std::mutex &painted_lines_mutex, size_t reserve) : grid(grid), painted_lines(painted_lines), painted_lines_mutex(painted_lines_mutex)
    {
        painted_lines_set.reserve(reserve);
    }

    void reset() { painted_lines_set.clear(); }

    bool operator()(coord_t iy, coord_t ix)
    {
        // Called with a row and column of the grid cell, which is intersected by a line.
        auto         cell_data_range        = grid.cell_data_range(iy, ix);
        const Vec2d  v1                     = line_to_test.vector().cast<double>();
        const double v1_sqr_norm            = v1.squaredNorm();
        const double heuristic_thr_part     = line_to_test.length() + append_threshold;
        for (auto it_contour_and_segment = cell_data_range.first; it_contour_and_segment != cell_data_range.second; ++it_contour_and_segment) {
            Line        grid_line         = grid.line(*it_contour_and_segment);
            const Vec2d v2                = grid_line.vector().cast<double>();
            double      heuristic_thr_sqr = Slic3r::sqr(heuristic_thr_part + grid_line.length());

            // An inexpensive heuristic to test whether line_to_test and grid_line can be somewhere close enough to each other.
            // This helps filter out cases when the following expensive calculations are useless.
            if ((grid_line.a - line_to_test.a).cast<double>().squaredNorm() > heuristic_thr_sqr ||
                (grid_line.b - line_to_test.a).cast<double>().squaredNorm() > heuristic_thr_sqr ||
                (grid_line.a - line_to_test.b).cast<double>().squaredNorm() > heuristic_thr_sqr ||
                (grid_line.b - line_to_test.b).cast<double>().squaredNorm() > heuristic_thr_sqr)
                continue;

            // When lines have too different length, it is necessary to normalize them
            if (Slic3r::sqr(v1.dot(v2)) > cos_threshold2 * v1_sqr_norm * v2.squaredNorm()) {
                // The two vectors are nearly collinear (their mutual angle is lower than 30 degrees)
                if (painted_lines_set.find(*it_contour_and_segment) == painted_lines_set.end()) {
                    if (grid_line.distance_to_squared(line_to_test.a) < append_threshold2 ||
                        grid_line.distance_to_squared(line_to_test.b) < append_threshold2 ||
                        line_to_test.distance_to_squared(grid_line.a) < append_threshold2 ||
                        line_to_test.distance_to_squared(grid_line.b) < append_threshold2) {
                        Line line_to_test_projected;
                        project_line_on_line(grid_line, line_to_test, &line_to_test_projected);

                        if ((line_to_test_projected.a - grid_line.a).cast<double>().squaredNorm() > (line_to_test_projected.b - grid_line.a).cast<double>().squaredNorm())
                            line_to_test_projected.reverse();

                        painted_lines_set.insert(*it_contour_and_segment);
                        {
                            boost::lock_guard<std::mutex> lock(painted_lines_mutex);
                            painted_lines.push_back({it_contour_and_segment->first, it_contour_and_segment->second, line_to_test_projected, this->color});
                        }
                    }
                }
            }
        }
        // Continue traversing the grid along the edge.
        return true;
    }

    const EdgeGrid::Grid                                                                 &grid;
    std::vector<PaintedLine>                                                             &painted_lines;
    std::mutex                                                                           &painted_lines_mutex;
    Line                                                                                  line_to_test;
    std::unordered_set<std::pair<size_t, size_t>, boost::hash<std::pair<size_t, size_t>>> painted_lines_set;
    int                                                                                   color             = -1;

    static inline const double                                                            cos_threshold2    = Slic3r::sqr(cos(M_PI * 30. / 180.));
    static inline const double                                                            append_threshold  = 50 * SCALED_EPSILON;
    static inline const double                                                            append_threshold2 = Slic3r::sqr(append_threshold);
};

BoundingBox get_extents(const std::vector<ColoredLines> &colored_polygons) {
    BoundingBox bbox;
    for (const ColoredLines &colored_lines : colored_polygons) {
        for (const ColoredLine &colored_line : colored_lines) {
            bbox.merge(colored_line.line.a);
            bbox.merge(colored_line.line.b);
        }
    }
    return bbox;
}

// Flatten the vector of vectors into a vector.
static inline ColoredLines to_lines(const std::vector<ColoredLines> &c_lines)
{
    size_t n_lines = 0;
    for (const auto &c_line : c_lines)
        n_lines += c_line.size();
    ColoredLines lines;
    lines.reserve(n_lines);
    for (const auto &c_line : c_lines)
        lines.insert(lines.end(), c_line.begin(), c_line.end());
    return lines;
}

static std::vector<std::pair<size_t, size_t>> get_segments(const ColoredLines &polygon)
{
    std::vector<std::pair<size_t, size_t>> segments;

    size_t segment_end = 0;
    while (segment_end + 1 < polygon.size() && polygon[segment_end].color == polygon[segment_end + 1].color)
        segment_end++;

    if (segment_end == polygon.size() - 1)
        return {std::make_pair(0, polygon.size() - 1)};

    size_t first_different_color = (segment_end + 1) % polygon.size();
    for (size_t line_offset_idx = 0; line_offset_idx < polygon.size(); ++line_offset_idx) {
        size_t start_s = (first_different_color + line_offset_idx) % polygon.size();
        size_t end_s   = start_s;

        while (line_offset_idx + 1 < polygon.size() && polygon[start_s].color == polygon[(first_different_color + line_offset_idx + 1) % polygon.size()].color) {
            end_s = (first_different_color + line_offset_idx + 1) % polygon.size();
            line_offset_idx++;
        }
        segments.emplace_back(start_s, end_s);
    }
    return segments;
}



static std::vector<PaintedLine> filter_painted_lines(const Line &line_to_process, const size_t start_idx, const size_t end_idx, const std::vector<PaintedLine> &painted_lines)
{
    const int                filter_eps_value = scale_(0.1f);
    std::vector<PaintedLine> filtered_lines;
    filtered_lines.emplace_back(painted_lines[start_idx]);
    for (size_t line_idx = start_idx + 1; line_idx <= end_idx; ++line_idx) {
        // line_to_process is already all colored. Skip another possible duplicate coloring.
        if(filtered_lines.back().projected_line.b == line_to_process.b)
            break;

        PaintedLine &prev = filtered_lines.back();
        const PaintedLine &curr = painted_lines[line_idx];

        double prev_length        = prev.projected_line.length();
        double curr_dist_start    = (curr.projected_line.a - prev.projected_line.a).cast<double>().norm();
        double dist_between_lines = curr_dist_start - prev_length;

        if (dist_between_lines >= 0) {
            if (prev.color == curr.color) {
                if (dist_between_lines <= filter_eps_value) {
                    prev.projected_line.b = curr.projected_line.b;
                } else {
                    filtered_lines.emplace_back(curr);
                }
            } else {
                filtered_lines.emplace_back(curr);
            }
        } else {
            double curr_dist_end = (curr.projected_line.b - prev.projected_line.a).cast<double>().norm();
            if (curr_dist_end > prev_length) {
                if (prev.color == curr.color)
                    prev.projected_line.b = curr.projected_line.b;
                else
                    filtered_lines.push_back({curr.contour_idx, curr.line_idx, Line{prev.projected_line.b, curr.projected_line.b}, curr.color});
            }
        }
    }

    if (double dist_to_start = (filtered_lines.front().projected_line.a - line_to_process.a).cast<double>().norm(); dist_to_start <= filter_eps_value)
        filtered_lines.front().projected_line.a = line_to_process.a;

    if (double dist_to_end = (filtered_lines.back().projected_line.b - line_to_process.b).cast<double>().norm(); dist_to_end <= filter_eps_value)
        filtered_lines.back().projected_line.b = line_to_process.b;

    return filtered_lines;
}

static std::vector<std::vector<PaintedLine>> post_process_painted_lines(const std::vector<EdgeGrid::Contour> &contours, std::vector<PaintedLine> &&painted_lines)
{
    if (painted_lines.empty())
        return {};

    // The painted lines were appended by parallel workers, so their order is arbitrary. The sort must
    // therefore be a total order: two projections of the same span from facets of different colours
    // tie on every geometric key, and whichever sorts first wins the span in filter_painted_lines().
    // The colour and the end points break such ties so the result does not depend on scheduling.
    auto comp = [&contours](const PaintedLine &first, const PaintedLine &second) {
        if (first.contour_idx != second.contour_idx)
            return first.contour_idx < second.contour_idx;
        if (first.line_idx != second.line_idx)
            return first.line_idx < second.line_idx;
        const Point  start_p     = contours[first.contour_idx].segment_start(first.line_idx);
        const double first_dist  = (first.projected_line.a - start_p).cast<double>().squaredNorm();
        const double second_dist = (second.projected_line.a - start_p).cast<double>().squaredNorm();
        if (first_dist != second_dist)
            return first_dist < second_dist;
        const double first_len  = (first.projected_line.b - first.projected_line.a).cast<double>().squaredNorm();
        const double second_len = (second.projected_line.b - second.projected_line.a).cast<double>().squaredNorm();
        if (first_len != second_len)
            return first_len < second_len;
        if (first.color != second.color)
            return first.color < second.color;
        if (first.projected_line.a != second.projected_line.a)
            return first.projected_line.a < second.projected_line.a;
        return first.projected_line.b < second.projected_line.b;
    };
    std::sort(painted_lines.begin(), painted_lines.end(), comp);

    std::vector<std::vector<PaintedLine>> filtered_painted_lines(contours.size());
    size_t prev_painted_line_idx = 0;
    for (size_t curr_painted_line_idx = 0; curr_painted_line_idx < painted_lines.size(); ++curr_painted_line_idx) {
        size_t next_painted_line_idx = curr_painted_line_idx + 1;
        if (next_painted_line_idx >= painted_lines.size() || painted_lines[curr_painted_line_idx].contour_idx != painted_lines[next_painted_line_idx].contour_idx || painted_lines[curr_painted_line_idx].line_idx != painted_lines[next_painted_line_idx].line_idx) {
            const PaintedLine &start_line      = painted_lines[prev_painted_line_idx];
            const Line        &line_to_process = contours[start_line.contour_idx].get_segment(start_line.line_idx);
            Slic3r::append(filtered_painted_lines[painted_lines[curr_painted_line_idx].contour_idx], filter_painted_lines(line_to_process, prev_painted_line_idx, curr_painted_line_idx, painted_lines));
            prev_painted_line_idx = next_painted_line_idx;
        }
    }

    return filtered_painted_lines;
}

#ifndef NDEBUG
static bool are_lines_connected(const ColoredLines &colored_lines)
{
    for (size_t line_idx = 1; line_idx < colored_lines.size(); ++line_idx)
        if (colored_lines[line_idx - 1].line.b != colored_lines[line_idx].line.a)
            return false;
    return true;
}
#endif

static ColoredLines colorize_line(const Line &line_to_process,
                                              const size_t              start_idx,
                                              const size_t              end_idx,
                                              const std::vector<PaintedLine> &painted_contour)
{
    assert(start_idx < painted_contour.size() && end_idx < painted_contour.size() && start_idx <= end_idx);
    assert(std::all_of(painted_contour.begin() + start_idx, painted_contour.begin() + end_idx + 1, [&painted_contour, &start_idx](const auto &p_line) { return painted_contour[start_idx].line_idx == p_line.line_idx; }));

    const int          filter_eps_value = scale_(0.1f);
    ColoredLines       final_lines;
    const PaintedLine &first_line = painted_contour[start_idx];
    if (double dist_to_start = (first_line.projected_line.a - line_to_process.a).cast<double>().norm(); dist_to_start > filter_eps_value)
        final_lines.push_back({Line(line_to_process.a, first_line.projected_line.a), 0});
    final_lines.push_back({first_line.projected_line, first_line.color});

    for (size_t line_idx = start_idx + 1; line_idx <= end_idx; ++line_idx) {
        ColoredLine       &prev = final_lines.back();
        const PaintedLine &curr = painted_contour[line_idx];

        double line_dist = (curr.projected_line.a - prev.line.b).cast<double>().norm();
        if (line_dist <= filter_eps_value) {
            if (prev.color == curr.color) {
                prev.line.b = curr.projected_line.b;
            } else {
                prev.line.b = curr.projected_line.a;
                final_lines.push_back({curr.projected_line, curr.color});
            }
        } else {
            final_lines.push_back({Line(prev.line.b, curr.projected_line.a), 0});
            final_lines.push_back({curr.projected_line, curr.color});
        }
    }

    // If there is non-painted space, then inserts line painted by a default color.
    if (double dist_to_end = (final_lines.back().line.b - line_to_process.b).cast<double>().norm(); dist_to_end > filter_eps_value)
        final_lines.push_back({Line(final_lines.back().line.b, line_to_process.b), 0});

    // Make sure all the lines are connected.
    assert(are_lines_connected(final_lines));

    for (size_t line_idx = 2; line_idx < final_lines.size(); ++line_idx) {
        const ColoredLine &line_0 = final_lines[line_idx - 2];
        ColoredLine       &line_1 = final_lines[line_idx - 1];
        const ColoredLine &line_2 = final_lines[line_idx - 0];

        if (line_0.color == line_2.color && line_0.color != line_1.color)
            if (line_1.line.length() <= scale_(0.2)) line_1.color = line_0.color;
    }

    ColoredLines colored_lines_simple;
    colored_lines_simple.emplace_back(final_lines.front());
    for (size_t line_idx = 1; line_idx < final_lines.size(); ++line_idx) {
        const ColoredLine &line_0 = final_lines[line_idx];

        if (colored_lines_simple.back().color == line_0.color)
            colored_lines_simple.back().line.b = line_0.line.b;
        else
            colored_lines_simple.emplace_back(line_0);
    }

    final_lines = colored_lines_simple;

    if (final_lines.size() > 1)
        if (final_lines.front().color != final_lines[1].color && final_lines.front().line.length() <= scale_(0.2)) {
            final_lines[1].line.a = final_lines.front().line.a;
            final_lines.erase(final_lines.begin());
        }

    if (final_lines.size() > 1)
        if (final_lines.back().color != final_lines[final_lines.size() - 2].color && final_lines.back().line.length() <= scale_(0.2)) {
            final_lines[final_lines.size() - 2].line.b = final_lines.back().line.b;
            final_lines.pop_back();
        }

    return final_lines;
}

static ColoredLines filter_colorized_polygon(ColoredLines &&new_lines) {
    for (size_t line_idx = 2; line_idx < new_lines.size(); ++line_idx) {
        const ColoredLine &line_0 = new_lines[line_idx - 2];
        ColoredLine       &line_1 = new_lines[line_idx - 1];
        const ColoredLine &line_2 = new_lines[line_idx - 0];

        if (line_0.color == line_2.color && line_0.color != line_1.color && line_0.color >= 1) {
            if (line_1.line.length() <= scale_(0.5)) line_1.color = line_0.color;
        }
    }

    for (size_t line_idx = 3; line_idx < new_lines.size(); ++line_idx) {
        const ColoredLine &line_0 = new_lines[line_idx - 3];
        ColoredLine       &line_1 = new_lines[line_idx - 2];
        ColoredLine       &line_2 = new_lines[line_idx - 1];
        const ColoredLine &line_3 = new_lines[line_idx - 0];

        if (line_0.color == line_3.color && (line_0.color != line_1.color || line_0.color != line_2.color) && line_0.color >= 1 && line_3.color >= 1) {
            if ((line_1.line.length() + line_2.line.length()) <= scale_(0.5)) {
                line_1.color = line_0.color;
                line_2.color = line_0.color;
            }
        }
    }

    std::vector<std::pair<size_t, size_t>> segments       = get_segments(new_lines);
    auto                                   segment_length = [&new_lines](const std::pair<size_t, size_t> &segment) {
        double total_length = 0;
        for (size_t seg_start_idx = segment.first; seg_start_idx != segment.second; seg_start_idx = (seg_start_idx + 1 < new_lines.size()) ? seg_start_idx + 1 : 0)
            total_length += new_lines[seg_start_idx].line.length();
        total_length += new_lines[segment.second].line.length();
        return total_length;
    };

    if (segments.size() >= 2)
        for (size_t curr_idx = 0; curr_idx < segments.size(); ++curr_idx) {
            size_t next_idx = next_idx_modulo(curr_idx, segments.size());
            assert(curr_idx != next_idx);

            int color0 = new_lines[segments[curr_idx].first].color;
            int color1 = new_lines[segments[next_idx].first].color;

            double seg0l = segment_length(segments[curr_idx]);
            double seg1l = segment_length(segments[next_idx]);

            if (color0 != color1 && seg0l >= scale_(0.1) && seg1l <= scale_(0.2)) {
                for (size_t seg_start_idx = segments[next_idx].first; seg_start_idx != segments[next_idx].second; seg_start_idx = (seg_start_idx + 1 < new_lines.size()) ? seg_start_idx + 1 : 0)
                    new_lines[seg_start_idx].color = color0;
                new_lines[segments[next_idx].second].color = color0;
            }
        }

    segments = get_segments(new_lines);
    if (segments.size() >= 2)
        for (size_t curr_idx = 0; curr_idx < segments.size(); ++curr_idx) {
            size_t next_idx = next_idx_modulo(curr_idx, segments.size());
            assert(curr_idx != next_idx);

            int    color0 = new_lines[segments[curr_idx].first].color;
            int    color1 = new_lines[segments[next_idx].first].color;
            double seg1l  = segment_length(segments[next_idx]);

            if (color0 >= 1 && color0 != color1 && seg1l <= scale_(0.2)) {
                for (size_t seg_start_idx = segments[next_idx].first; seg_start_idx != segments[next_idx].second; seg_start_idx = (seg_start_idx + 1 < new_lines.size()) ? seg_start_idx + 1 : 0)
                    new_lines[seg_start_idx].color = color0;
                new_lines[segments[next_idx].second].color = color0;
            }
        }

    segments = get_segments(new_lines);
    if (segments.size() >= 3)
        for (size_t curr_idx = 0; curr_idx < segments.size(); ++curr_idx) {
            size_t next_idx      = next_idx_modulo(curr_idx, segments.size());
            size_t next_next_idx = next_idx_modulo(next_idx, segments.size());

            int color0 = new_lines[segments[curr_idx].first].color;
            int color1 = new_lines[segments[next_idx].first].color;
            int color2 = new_lines[segments[next_next_idx].first].color;

            if (color0 > 0 && color0 == color2 && color0 != color1 && segment_length(segments[next_idx]) <= scale_(0.5)) {
                for (size_t seg_start_idx = segments[next_next_idx].first; seg_start_idx != segments[next_next_idx].second; seg_start_idx = (seg_start_idx + 1 < new_lines.size()) ? seg_start_idx + 1 : 0)
                    new_lines[seg_start_idx].color = color0;
                new_lines[segments[next_next_idx].second].color = color0;
            }
        }

    return std::move(new_lines);
}

static ColoredLines colorize_contour(const EdgeGrid::Contour &contour, const std::vector<PaintedLine> &painted_contour) {
    assert(painted_contour.empty() || std::all_of(painted_contour.begin(), painted_contour.end(), [&painted_contour](const auto &p_line) { return painted_contour.front().contour_idx == p_line.contour_idx; }));

    ColoredLines colorized_contour;
    if (painted_contour.empty()) {
        // Appends contour with default color for lines before the first PaintedLine.
        colorized_contour.reserve(contour.num_segments());
        for (const Line &line : contour.get_segments())
            colorized_contour.emplace_back(ColoredLine{line, 0});
        return colorized_contour;
    }

    colorized_contour.reserve(contour.num_segments() + painted_contour.size());
    for (size_t idx = 0; idx < painted_contour.front().line_idx; ++idx)
        colorized_contour.emplace_back(ColoredLine{contour.get_segment(idx), 0});

    size_t prev_painted_line_idx = 0;
    for (size_t curr_painted_line_idx = 0; curr_painted_line_idx < painted_contour.size(); ++curr_painted_line_idx) {
        size_t next_painted_line_idx = curr_painted_line_idx + 1;
        if (next_painted_line_idx >= painted_contour.size() || painted_contour[curr_painted_line_idx].line_idx != painted_contour[next_painted_line_idx].line_idx) {
            const std::vector<PaintedLine> &painted_contour_copy = painted_contour;
            Slic3r::append(colorized_contour, colorize_line(contour.get_segment(painted_contour[prev_painted_line_idx].line_idx), prev_painted_line_idx, curr_painted_line_idx, painted_contour_copy));

            // Appends contour with default color for lines between the current and the next PaintedLine.
            if (next_painted_line_idx < painted_contour.size())
                for (size_t idx = painted_contour[curr_painted_line_idx].line_idx + 1; idx < painted_contour[next_painted_line_idx].line_idx; ++idx)
                    colorized_contour.emplace_back(ColoredLine{contour.get_segment(idx), 0});

            prev_painted_line_idx = next_painted_line_idx;
        }
    }

    // Appends contour with default color for lines after the last PaintedLine.
    for (size_t idx = painted_contour.back().line_idx + 1; idx < contour.num_segments(); ++idx)
        colorized_contour.emplace_back(ColoredLine{contour.get_segment(idx), 0});

    assert(!colorized_contour.empty());
    return filter_colorized_polygon(std::move(colorized_contour));
}

static std::vector<ColoredLines> colorize_contours(const std::vector<EdgeGrid::Contour> &contours, const std::vector<std::vector<PaintedLine>> &painted_contours)
{
    assert(contours.size() == painted_contours.size());
    std::vector<ColoredLines> colorized_contours(contours.size());
    for (const std::vector<PaintedLine> &painted_contour : painted_contours) {
        size_t contour_idx              = &painted_contour - &painted_contours.front();
        colorized_contours[contour_idx] = colorize_contour(contours[contour_idx], painted_contours[contour_idx]);
    }

    size_t poly_idx = 0;
    for (ColoredLines &color_lines : colorized_contours) {
        size_t line_idx = 0;
        for (size_t color_line_idx = 0; color_line_idx < color_lines.size(); ++color_line_idx) {
            color_lines[color_line_idx].poly_idx       = int(poly_idx);
            color_lines[color_line_idx].local_line_idx = int(line_idx);
            ++line_idx;
        }
        ++poly_idx;
    }

    return colorized_contours;
}

// Determines if the line points from the point between two contour lines is pointing inside polygon or outside.
static inline bool points_inside(const Line &contour_first, const Line &contour_second, const Point &new_point)
{
    // TODO: Used in points_inside for decision if line leading thought the common point of two lines is pointing inside polygon or outside
    auto three_points_inward_normal = [](const Point &left, const Point &middle, const Point &right) -> Vec2d {
        assert(left != middle);
        assert(middle != right);
        return (perp(Point(middle - left)).cast<double>().normalized() + perp(Point(right - middle)).cast<double>().normalized()).normalized();
    };

    assert(contour_first.b == contour_second.a);
    Vec2d  inward_normal = three_points_inward_normal(contour_first.a, contour_first.b, contour_second.b);
    Vec2d  edge_norm     = (new_point - contour_first.b).cast<double>().normalized();
    double side          = inward_normal.dot(edge_norm);
    //    assert(side != 0.);
    return side > 0.;
}

enum VD_ANNOTATION : Voronoi::VD::cell_type::color_type {
    VERTEX_ON_CONTOUR = 1,
    DELETED           = 2
};

#ifdef MM_SEGMENTATION_DEBUG_GRAPH
static void export_graph_to_svg(const std::string &path, const Voronoi::VD& vd, const std::vector<ColoredLines>& colored_polygons) {
    const coordf_t                 stroke_width = scaled<coordf_t>(0.05f);
    const BoundingBox              bbox         = get_extents(colored_polygons);

    SVG svg(path.c_str(), bbox);
    for (const ColoredLines &colored_lines : colored_polygons)
        for (const ColoredLine &colored_line : colored_lines)
            svg.draw(colored_line.line, "black", stroke_width);

    for (const Voronoi::VD::vertex_type &vertex : vd.vertices()) {
        if (Geometry::VoronoiUtils::is_in_range<coord_t>(vertex)) {
            if (const Point pt = Geometry::VoronoiUtils::to_point(&vertex).cast<coord_t>(); vertex.color() == VD_ANNOTATION::VERTEX_ON_CONTOUR) {
                svg.draw(pt, "blue", coord_t(stroke_width));
            } else if (vertex.color() != VD_ANNOTATION::DELETED) {
                svg.draw(pt, "green", coord_t(stroke_width));
            }
        }
    }

    for (const Voronoi::VD::edge_type &edge : vd.edges()) {
        if (edge.is_infinite() || !Geometry::VoronoiUtils::is_in_range<coord_t>(edge))
            continue;

        const Point from = Geometry::VoronoiUtils::to_point(edge.vertex0()).cast<coord_t>();
        const Point to   = Geometry::VoronoiUtils::to_point(edge.vertex1()).cast<coord_t>();

        if (edge.color() != VD_ANNOTATION::DELETED)
            svg.draw(Line(from, to), "red", stroke_width);
    }
}
#endif // MM_SEGMENTATION_DEBUG_GRAPH

static size_t non_deleted_edge_count(const VD::vertex_type &vertex) {
    size_t               non_deleted_edge_cnt = 0;
    const VD::edge_type *edge                 = vertex.incident_edge();
    do {
        if (edge->color() != VD_ANNOTATION::DELETED)
            ++non_deleted_edge_cnt;
    } while (edge = edge->prev()->twin(), edge != vertex.incident_edge());

    return non_deleted_edge_cnt;
}

static bool can_vertex_be_deleted(const VD::vertex_type &vertex) {
    if (vertex.color() == VD_ANNOTATION::VERTEX_ON_CONTOUR || vertex.color() == VD_ANNOTATION::DELETED)
        return false;

    return non_deleted_edge_count(vertex) <= 1;
}

static void delete_vertex_deep(const VD::vertex_type &vertex) {
    std::queue<const VD::vertex_type *> vertices_to_delete;
    vertices_to_delete.emplace(&vertex);

    while (!vertices_to_delete.empty()) {
        const VD::vertex_type &vertex_to_delete = *vertices_to_delete.front();
        vertices_to_delete.pop();
        vertex_to_delete.color(VD_ANNOTATION::DELETED);

        const VD::edge_type *edge = vertex_to_delete.incident_edge();
        do {
            edge->color(VD_ANNOTATION::DELETED);
            edge->twin()->color(VD_ANNOTATION::DELETED);

            if (edge->is_finite() && can_vertex_be_deleted(*edge->vertex1()))
                vertices_to_delete.emplace(edge->vertex1());
        } while (edge = edge->prev()->twin(), edge != vertex_to_delete.incident_edge());
    }
}

static inline Vec2d mk_point_vec2d(const VD::vertex_type *point) {
    assert(point != nullptr);
    return {point->x(), point->y()};
}

static inline Vec2d mk_vector_vec2d(const VD::edge_type *edge) {
    assert(edge != nullptr);
    return mk_point_vec2d(edge->vertex1()) - mk_point_vec2d(edge->vertex0());
}

static inline Vec2d mk_flipped_vector_vec2d(const VD::edge_type *edge) {
    assert(edge != nullptr);
    return mk_point_vec2d(edge->vertex0()) - mk_point_vec2d(edge->vertex1());
}

static double edge_length(const VD::edge_type &edge) {
    assert(edge.is_finite());
    return mk_vector_vec2d(&edge).norm();
}

// Used in remove_multiple_edges_in_vertices()
// Returns length of edge with is connected to contour. To this length is include other edges with follows it if they are almost straight (with the
// tolerance of 15) And also if node between two subsequent edges is connected only to these two edges.
static inline double calc_total_edge_length(const VD::edge_type &starting_edge)
{
    double               total_edge_length = edge_length(starting_edge);
    const VD::edge_type *prev              = &starting_edge;
    do {
        if (prev->is_finite() && non_deleted_edge_count(*prev->vertex1()) > 2)
            break;

        bool                 found_next_edge = false;
        const VD::edge_type *current         = prev->next();
        do {
            if (current->color() == VD_ANNOTATION::DELETED)
                continue;

            Vec2d  first_line_vec_n  = mk_flipped_vector_vec2d(prev).normalized();
            Vec2d  second_line_vec_n = mk_vector_vec2d(current).normalized();
            double angle             = ::acos(std::clamp(first_line_vec_n.dot(second_line_vec_n), -1.0, 1.0));
            if (Slic3r::cross2(first_line_vec_n, second_line_vec_n) < 0.0)
                angle = 2.0 * (double) PI - angle;

            if (std::abs(angle - PI) >= (PI / 12))
                continue;

            prev               = current;
            found_next_edge    = true;
            total_edge_length += edge_length(*current);

            break;
        } while (current = current->prev()->twin(), current != prev->next());

        if (!found_next_edge)
            break;

    } while (prev != &starting_edge);

    return total_edge_length;
}

// When a Voronoi vertex has more than one Voronoi edge (for example, in concave parts of a polygon),
// we leave just one Voronoi edge in the Voronoi vertex.
// This Voronoi edge is selected based on a heuristic.
static void remove_multiple_edges_in_vertex(const VD::vertex_type &vertex) {
    if (non_deleted_edge_count(vertex) <= 1)
        return;

    std::vector<std::pair<const VD::edge_type *, double>> edges_to_check;
    const VD::edge_type *edge = vertex.incident_edge();
    do {
        if (edge->color() == VD_ANNOTATION::DELETED)
            continue;

        edges_to_check.emplace_back(edge, calc_total_edge_length(*edge));
    } while (edge = edge->prev()->twin(), edge != vertex.incident_edge());

    std::sort(edges_to_check.begin(), edges_to_check.end(), [](const auto &l, const auto &r) -> bool {
        return l.second > r.second;
    });

    while (edges_to_check.size() > 1) {
        const VD::edge_type &edge_to_check = *edges_to_check.back().first;
        edge_to_check.color(VD_ANNOTATION::DELETED);
        edge_to_check.twin()->color(VD_ANNOTATION::DELETED);

        if (const VD::vertex_type &vertex_to_delete = *edge_to_check.vertex1(); can_vertex_be_deleted(vertex_to_delete))
            delete_vertex_deep(vertex_to_delete);

        edges_to_check.pop_back();
    }
}

static constexpr int   kMaxPaintSmoothLayers     = 32;
static constexpr int   kPaintMinWallLines        = 2;
static constexpr int   kPaintMaxWallLines        = 100;
static constexpr float kPaintWallMarginMm        = 0.02f;
static constexpr float kPaintSearchTolMm         = 0.02f;
static constexpr float kPaintJumpNoiseMm         = 0.22f;
static constexpr float kPaintTouchEpsMm          = 0.25f;
static constexpr float kPaintSeamEpsMm           = 0.15f;
static constexpr float kPaintInsetBridgeMm       = 1.80f;
static constexpr float kPaintFullTermAspect      = 0.40f;
static constexpr int   kPaintFullTermMinLayers   = 3;
static constexpr float kPaintSideSmoothAspect    = 0.60f;
static constexpr int   kPaintSideSmoothMinLayers = 4;

int normalize_min_paint_walls(const int min_walls)
{
    if (min_walls < kPaintMinWallLines)
        return kPaintMinWallLines;
    if (min_walls >= kPaintMaxWallLines)
        return kPaintMaxWallLines;
    return (min_walls % 2 != 0) ? (min_walls + 1) : min_walls;
}

struct LayerWallMetrics {
    float min_strip_depth = 0.f; // Scaled radial thickness for min_walls (even in [2, 100]) wall lines.
    float min_core_radius = 0.f; // Scaled morphological opening radius to prune unprintable core tips.
};

static LayerWallMetrics compute_layer_wall_metrics(const PrintObject &print_object,
                                                   const float        layer_height,
                                                   const int          min_walls_raw,
                                                   const bool         first_layer = false)
{
    const int min_walls     = normalize_min_paint_walls(min_walls_raw);
    float     max_strip_mm  = 0.f;
    float     max_core_r_mm = 0.f;

    for (size_t region_idx = 0; region_idx < print_object.num_printing_regions(); ++region_idx) {
        const PrintRegion &region   = print_object.printing_region(region_idx);
        const Flow         ext_flow = region.flow(print_object, frExternalPerimeter, layer_height, first_layer);
        const Flow         in_flow  = region.flow(print_object, frPerimeter, layer_height, first_layer);
        // 1 closed loop (2 lines) spans ext_width + ext_spacing across the strip thickness;
        // each additional loop adds 2 inner wall lines (2 * in_spacing, since ext->in spacing is 0.5 * (ext_s + in_s)).
        float strip_mm = ext_flow.width() + ext_flow.spacing() + float(min_walls - 2) * in_flow.spacing();
        // Small safety margin so Clipper rounding does not drop the innermost perimeter loop.
        strip_mm += kPaintWallMarginMm;
        max_strip_mm  = std::max(max_strip_mm, strip_mm);
        // Prune isolated base-filament cores narrower than a single closed external loop.
        max_core_r_mm = std::max(max_core_r_mm, 0.5f * (ext_flow.width() + ext_flow.spacing()));
    }
    return {float(scale_(max_strip_mm)), float(scale_(max_core_r_mm))};
}

// Finds the largest inward offset distance d for which offset_ex(expolygons, -d) stays non-empty,
// matching Clipper's exact inward offset semantics used when cutting the base-filament core.
static float compute_max_inscribed_radius(const ExPolygons &expolygons, const float lower_bound = 0.f)
{
    if (expolygons.empty())
        return 0.f;
    float hi = 0.f;
    for (const ExPolygon &ex : expolygons) {
        const BoundingBox bb = get_extents(ex.contour);
        if (bb.defined) {
            const Point sz = bb.size();
            hi = std::max(hi, 0.5f * float(std::min(sz.x(), sz.y())));
        }
    }
    if (hi <= lower_bound)
        return lower_bound;

    float       lo  = std::max(0.f, lower_bound);
    const float tol = float(scale_(kPaintSearchTolMm));
    for (int iter = 0; iter < 14 && (hi - lo) > tol; ++iter) {
        const float mid = 0.5f * (lo + hi);
        if (offset_ex(expolygons, -mid).empty())
            hi = mid;
        else
            lo = mid;
    }
    return lo;
}

// Samples a CCW regular polygon approximating a disk of `radius` around `center`
// with chord error bounded by ~0.04 mm.
static Polygon make_disk_polygon(const Vec2d &center, const double radius)
{
    Polygon poly;
    if (radius <= double(SCALED_EPSILON))
        return poly;
    const double tol       = double(scale_(0.04));
    const double cos_arg   = std::clamp(1.0 - tol / std::max(radius, tol), -1.0, 1.0);
    const double max_delta = std::max(2.0 * std::acos(cos_arg), 0.15);
    const int    n_steps   = std::clamp(int(std::ceil(2.0 * double(PI) / max_delta)), 8, 32);
    poly.points.reserve(size_t(n_steps));
    for (int i = 0; i < n_steps; ++i) {
        const double ang = (2.0 * double(PI) * double(i)) / double(n_steps);
        const Point  pt(coord_t(std::llround(center.x() + radius * std::cos(ang))),
                        coord_t(std::llround(center.y() + radius * std::sin(ang))));
        if (poly.points.empty() || poly.points.back() != pt)
            poly.points.push_back(pt);
    }
    if (poly.points.size() > 1 && poly.points.front() == poly.points.back())
        poly.points.pop_back();
    return poly;
}

// Samples the exact CCW convex hull (tapered capsule) of two disks (p0, rho0) and (p1, rho1).
static Polygon make_tapered_capsule_polygon(const Vec2d &p0, const double rho0, const Vec2d &p1, const double rho1)
{
    const Vec2d  delta = p1 - p0;
    const double L     = delta.norm();
    const double r_max = std::max(rho0, rho1);
    const double r_min = std::min(rho0, rho1);
    if (r_max <= double(SCALED_EPSILON))
        return {};
    if (L + r_min <= r_max + double(SCALED_EPSILON))
        return make_disk_polygon(rho0 >= rho1 ? p0 : p1, r_max);

    const double theta_seg = std::atan2(delta.y(), delta.x());
    const double alpha     = std::acos(std::clamp((rho0 - rho1) / L, -0.999999, 0.999999));
    const double tol       = double(scale_(0.04));

    auto append_arc = [&](Polygon &poly, const Vec2d &c, const double r, const double a_start, const double a_end) {
        if (r <= double(SCALED_EPSILON)) {
            const Point pt(coord_t(std::llround(c.x())), coord_t(std::llround(c.y())));
            if (poly.points.empty() || poly.points.back() != pt)
                poly.points.push_back(pt);
            return;
        }
        const double sweep     = std::max(0.0, a_end - a_start);
        const double cos_arg   = std::clamp(1.0 - tol / std::max(r, tol), -1.0, 1.0);
        const double max_delta = std::max(2.0 * std::acos(cos_arg), 0.15);
        const int    n_steps   = std::clamp(int(std::ceil(sweep / max_delta)), 2, 24);
        for (int i = 0; i <= n_steps; ++i) {
            const double ang = a_start + (sweep * double(i)) / double(n_steps);
            const Point  pt(coord_t(std::llround(c.x() + r * std::cos(ang))),
                            coord_t(std::llround(c.y() + r * std::sin(ang))));
            if (poly.points.empty() || poly.points.back() != pt)
                poly.points.push_back(pt);
        }
    };

    Polygon poly;
    poly.points.reserve(32);
    append_arc(poly, p0, rho0, theta_seg + alpha, theta_seg + 2.0 * double(PI) - alpha);
    append_arc(poly, p1, rho1, theta_seg - alpha, theta_seg + alpha);
    if (poly.points.size() > 1 && poly.points.front() == poly.points.back())
        poly.points.pop_back();
    if (poly.points.size() < 3 || poly.area() <= 0.0)
        return {};
    return poly;
}

// Computes the base-filament interior core for a single 2D island using its exact Voronoi Medial Axis
// Transform (MAT): at every interior medial point p with local inscribed radius r(p), the paint depth is
// max(r(p) * depth_ratio, d_min), leaving a local core radius rho(p) = r(p) - max(r(p) * depth_ratio, d_min).
// Thick regions cut proportionally to their own local radius while thin necks, wrists, and ring walls
// gracefully floor at d_min without being severed by a distant thick lobe's global R_max.
static ExPolygons compute_local_adaptive_core_for_island(const ExPolygon  &island,
                                                         const ExPolygons &island_safe,
                                                         const float       depth_ratio,
                                                         const float       d_min,
                                                         float            &out_r_max)
{
    out_r_max = d_min;
    if (island_safe.empty())
        return {};
    if (depth_ratio <= 0.f) {
        out_r_max = compute_max_inscribed_radius({island}, d_min);
        return island_safe;
    }

    Lines lines = to_lines(island);
    if (lines.empty())
        return {};

    Geometry::VoronoiDiagram vd;
    vd.construct_voronoi(lines.begin(), lines.end());
    if (!vd.is_valid()) {
        ExPolygons closed = closing_ex({island}, float(2. * SCALED_EPSILON));
        lines             = to_lines(closed);
        if (!lines.empty()) {
            vd.clear();
            vd.construct_voronoi(lines.begin(), lines.end());
        }
    }

    auto fallback_uniform = [&]() -> ExPolygons {
        out_r_max            = compute_max_inscribed_radius({island}, d_min);
        const float d_target = std::max(out_r_max * depth_ratio, d_min);
        if (d_target + float(SCALED_EPSILON) >= out_r_max)
            return {};
        return intersection_ex(offset_ex(island, -d_target), island_safe);
    };

    if (!vd.is_valid() || vd.vertices().empty())
        return fallback_uniform();

    Voronoi::annotate_inside_outside(vd, lines);
    const std::vector<double> signed_dists = Voronoi::signed_vertex_distances(vd, lines);
    const auto               *first_vertex = &vd.vertices().front();

    double max_r = 0.0;
    for (size_t i = 0; i < signed_dists.size(); ++i)
        if (Voronoi::vertex_category(first_vertex[i]) == Voronoi::VertexCategory::Inside && signed_dists[i] < 0.0)
            max_r = std::max(max_r, -signed_dists[i]);

    if (max_r <= double(d_min) + double(SCALED_EPSILON)) {
        out_r_max = float(std::max(double(d_min), max_r));
        return {};
    }
    out_r_max = float(max_r);

    // If even the thickest point in the island floors at d_min, the entire safe interior is the exact core.
    if (max_r * double(depth_ratio) <= double(d_min) + double(SCALED_EPSILON))
        return island_safe;

    const double d_min_d   = double(d_min);
    const double ratio_d   = double(depth_ratio);
    const double dedup_tol = double(scale_(0.02));
    auto local_core_radius = [d_min_d, ratio_d](const double r) -> double {
        if (r <= d_min_d)
            return 0.0;
        return std::max(0.0, r - std::max(r * ratio_d, d_min_d));
    };

    struct Disk {
        Vec2d  c;
        double r;
    };
    Polygons          capsules;
    std::vector<Disk> standalone_disks;

    const double r_kink = (ratio_d > 1e-6) ? (d_min_d / ratio_d) : std::numeric_limits<double>::infinity();
    auto emit_linear_piece = [&](const Vec2d &pa, const double r0, const Vec2d &pb, const double r1) {
        const double rho0 = local_core_radius(r0);
        const double rho1 = local_core_radius(r1);
        const double rmax = std::max(rho0, rho1);
        const double rmin = std::min(rho0, rho1);
        if (rmax <= double(SCALED_EPSILON))
            return;
        const double L = (pb - pa).norm();
        if (L + rmin <= rmax + dedup_tol) {
            standalone_disks.push_back({rho0 >= rho1 ? pa : pb, rmax});
        } else {
            if (Polygon cap = make_tapered_capsule_polygon(pa, rho0, pb, rho1); !cap.empty())
                capsules.push_back(std::move(cap));
        }
    };

    auto emit_subsegment = [&](const Vec2d &a, const double ra, const Vec2d &b, const double rb) {
        if (ra <= d_min_d && rb <= d_min_d)
            return;
        Vec2d  pa = a, pb = b;
        double r0 = ra, r1 = rb;
        if (r0 <= d_min_d) {
            const double u = (d_min_d - r0) / std::max(r1 - r0, double(SCALED_EPSILON));
            pa             = a + std::clamp(u, 0.0, 1.0) * (b - a);
            r0             = d_min_d;
        } else if (r1 <= d_min_d) {
            const double u = (r0 - d_min_d) / std::max(r0 - r1, double(SCALED_EPSILON));
            pb             = a + std::clamp(u, 0.0, 1.0) * (b - a);
            r1             = d_min_d;
        }
        if ((r0 < r_kink && r1 > r_kink) || (r0 > r_kink && r1 < r_kink)) {
            const double u_kink = std::clamp((r_kink - r0) / (r1 - r0), 0.0, 1.0);
            const Vec2d  p_kink = pa + u_kink * (pb - pa);
            emit_linear_piece(pa, r0, p_kink, r_kink);
            emit_linear_piece(p_kink, r_kink, pb, r1);
            return;
        }
        emit_linear_piece(pa, r0, pb, r1);
    };

    // Always include inside vertices as standalone disk candidates so degenerate single-vertex
    // centers (e.g. perfect circles / regular polygons) are always covered.
    for (size_t i = 0; i < signed_dists.size(); ++i) {
        if (Voronoi::vertex_category(first_vertex[i]) == Voronoi::VertexCategory::Inside && signed_dists[i] < -d_min_d) {
            const double rho = local_core_radius(-signed_dists[i]);
            if (rho > double(SCALED_EPSILON))
                standalone_disks.push_back({Voronoi::vertex_point(first_vertex[i]), rho});
        }
    }

    // Walk every finite primary strictly-interior Voronoi edge once (skipping OnContour convex-corner
    // bisector rays, which do not represent thin necks and would falsely thin square/prism corners).
    const auto &edges = vd.edges();
    for (size_t ei = 0; ei < edges.size(); ei += 2) {
        const Voronoi::VD::edge_type &edge = edges[ei];
        if (!edge.is_primary() || !edge.is_finite())
            continue;
        const Voronoi::VD::vertex_type *v0 = edge.vertex0();
        const Voronoi::VD::vertex_type *v1 = edge.vertex1();
        if (v0 == nullptr || v1 == nullptr)
            continue;
        if (Voronoi::vertex_category(v0) != Voronoi::VertexCategory::Inside ||
            Voronoi::vertex_category(v1) != Voronoi::VertexCategory::Inside)
            continue;

        const double r0 = -signed_dists[size_t(v0 - first_vertex)];
        const double r1 = -signed_dists[size_t(v1 - first_vertex)];
        if (r0 <= d_min_d && r1 <= d_min_d)
            continue;

        const Vec2d p0 = Voronoi::vertex_point(v0);
        const Vec2d p1 = Voronoi::vertex_point(v1);

        const Voronoi::VD::cell_type *cell_l = edge.cell();
        const Voronoi::VD::cell_type *cell_r = edge.twin()->cell();

        if (edge.is_curved() && (cell_l->contains_point() != cell_r->contains_point())) {
            // Exact parabolic Point-Segment bisector sampling (preserves reflex-corner waists).
            const Voronoi::VD::cell_type *pt_cell  = cell_l->contains_point() ? cell_l : cell_r;
            const Voronoi::VD::cell_type *seg_cell = cell_l->contains_point() ? cell_r : cell_l;
            const Vec2d                   P        = Voronoi::contour_point(*pt_cell, lines).cast<double>();
            const Line                   &seg      = lines[seg_cell->source_index()];
            const Vec2d                   A        = seg.a.cast<double>();
            const Vec2d                   seg_v    = (seg.b - seg.a).cast<double>();
            const double                  seg_len  = seg_v.norm();
            if (seg_len > double(SCALED_EPSILON)) {
                const Vec2d u_vec = seg_v / seg_len;
                Vec2d       n_vec(-u_vec.y(), u_vec.x());
                if ((P - A).dot(n_vec) < 0.0)
                    n_vec = -n_vec;
                const double px = (P - A).dot(u_vec);
                const double py = (P - A).dot(n_vec);
                if (py > double(SCALED_EPSILON)) {
                    const double x0        = (p0 - A).dot(u_vec);
                    const double x1        = (p1 - A).dot(u_vec);
                    const double chord_len = (p1 - p0).norm();
                    const int    steps     = std::clamp(int(std::ceil(chord_len / double(scale_(0.5)))), 2, 12);
                    std::vector<double> xs;
                    xs.reserve(size_t(steps) + 2);
                    for (int s = 0; s <= steps; ++s)
                        xs.push_back(x0 + (x1 - x0) * (double(s) / double(steps)));
                    if ((px > std::min(x0, x1) + double(SCALED_EPSILON)) && (px < std::max(x0, x1) - double(SCALED_EPSILON))) {
                        xs.push_back(px);
                        if (x0 <= x1)
                            std::sort(xs.begin(), xs.end());
                        else
                            std::sort(xs.begin(), xs.end(), std::greater<double>());
                    }
                    Vec2d  prev_q = p0;
                    double prev_r = r0;
                    for (size_t s = 1; s < xs.size(); ++s) {
                        const double x    = xs[s];
                        const double y    = ((x - px) * (x - px) + py * py) / (2.0 * py);
                        const Vec2d  cur_q = (s + 1 == xs.size()) ? p1 : (A + x * u_vec + y * n_vec);
                        const double cur_r = (s + 1 == xs.size()) ? r1 : y;
                        emit_subsegment(prev_q, prev_r, cur_q, cur_r);
                        prev_q = cur_q;
                        prev_r = cur_r;
                    }
                    continue;
                }
            }
        } else if (cell_l->contains_point() && cell_r->contains_point()) {
            // Point-Point linear bisector: split at the exact analytical waist saddle whenever it lies strictly
            // inside (p0, p1), and sample each monotone half-segment with the exact hyperbolic radius r(s).
            const Vec2d  pt_l = Voronoi::contour_point(*cell_l, lines).cast<double>();
            const Vec2d  pt_r = Voronoi::contour_point(*cell_r, lines).cast<double>();
            const Vec2d  mid  = 0.5 * (pt_l + pt_r);
            const Vec2d  dv   = p1 - p0;
            const double len2 = dv.squaredNorm();
            if (len2 > double(SCALED_EPSILON) * double(SCALED_EPSILON)) {
                const double L = std::sqrt(len2);
                const double u = (mid - p0).dot(dv) / len2;
                auto emit_pp_span = [&](const Vec2d &p_start, const double r_start, const Vec2d &p_end, const double r_end) {
                    const double seg_len = (p_end - p_start).norm();
                    const int    steps   = std::clamp(int(std::ceil(seg_len / double(scale_(0.5)))), 2, 12);
                    Vec2d        prev_q  = p_start;
                    double       prev_r  = r_start;
                    for (int s = 1; s <= steps; ++s) {
                        const double frac  = double(s) / double(steps);
                        const Vec2d  cur_q = (s == steps) ? p_end : (p_start + frac * (p_end - p_start));
                        const double cur_r = (s == steps) ? r_end : (cur_q - pt_l).norm();
                        emit_subsegment(prev_q, prev_r, cur_q, cur_r);
                        prev_q = cur_q;
                        prev_r = cur_r;
                    }
                };
                if (u * L > double(SCALED_EPSILON) && (1.0 - u) * L > double(SCALED_EPSILON)) {
                    const Vec2d  p_sad = p0 + u * dv;
                    const double r_sad = (p_sad - pt_l).norm();
                    emit_pp_span(p0, r0, p_sad, r_sad);
                    emit_pp_span(p_sad, r_sad, p1, r1);
                } else {
                    emit_pp_span(p0, r0, p1, r1);
                }
                continue;
            }
        }

        emit_subsegment(p0, r0, p1, r1);
    }

    // Deduplicate standalone disks (collapses dense circle-center Voronoi vertex clusters into 1 disk).
    if (!standalone_disks.empty()) {
        std::sort(standalone_disks.begin(), standalone_disks.end(), [](const Disk &a, const Disk &b) { return a.r > b.r; });
        std::vector<Disk> kept;
        kept.reserve(std::min<size_t>(standalone_disks.size(), 64));
        for (const Disk &d : standalone_disks) {
            bool covered = false;
            for (const Disk &k : kept) {
                if (d.r <= k.r + dedup_tol && (d.c - k.c).norm() + d.r <= k.r + dedup_tol) {
                    covered = true;
                    break;
                }
            }
            if (!covered) {
                kept.push_back(d);
                if (Polygon dp = make_disk_polygon(d.c, d.r); !dp.empty())
                    capsules.push_back(std::move(dp));
            }
        }
    }

    // Union interior MAT capsules with the exact global-depth inward offset so flat walls and convex
    // corners of boxes/prisms stay crisp at d_global while thin necks, rings, and limbs retain their
    // local-radius adaptive core down to d_min.
    const float d_global = std::max(out_r_max * depth_ratio, d_min);
    ExPolygons  core;
    if (d_global + float(SCALED_EPSILON) < out_r_max)
        core = offset_ex(island, -d_global);
    if (!capsules.empty()) {
        ExPolygons mat_core = union_ex(capsules);
        append(core, std::move(mat_core));
        core = union_ex(core);
    }
    if (core.empty())
        return {};
    return intersection_ex(core, island_safe);
}

struct LayerPaintCoverage {
    // One entry per island in input_expolygons[layer_idx]: 1 if the island's outer/hole contours
    // expose the base filament (unpainted color 0 or explicitly painted with the island's base filament).
    std::vector<uint8_t> island_has_surface_body;
    // Base-filament regions on this layer before depth cutting.
    ExPolygons           base_regions_before_cut;
    // True when unpainted regions (index 0) belong to a filament other than an explicit base_filament override.
    bool                 unpainted_is_non_base = false;
};

static void cut_segmented_layers(const std::vector<ExPolygons>        &input_expolygons,
                                 std::vector<std::vector<ExPolygons>> &segmented_regions,
                                 const float                           cut_width,
                                 const float                           interlocking_depth,
                                 const std::function<void()>          &throw_on_cancel_callback)
{
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - cutting segmented layers in parallel - begin";
    tbb::parallel_for(tbb::blocked_range<size_t>(0, segmented_regions.size()),
    [&segmented_regions, &input_expolygons, &cut_width, &interlocking_depth, &throw_on_cancel_callback](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx) {
            throw_on_cancel_callback();
            const float  region_cut_width       = ((layer_idx % 2 == 0) && (interlocking_depth != 0.f)) ? interlocking_depth : cut_width;
            const size_t num_extruders_plus_one = segmented_regions[layer_idx].size();
            if (region_cut_width > 0.f) {
                std::vector<ExPolygons> segmented_regions_cuts(num_extruders_plus_one); // Indexed by extruder_id
                for (size_t extruder_idx = 0; extruder_idx < num_extruders_plus_one; ++extruder_idx)
                    if (const ExPolygons &ex_polygons = segmented_regions[layer_idx][extruder_idx]; !ex_polygons.empty())
                        segmented_regions_cuts[extruder_idx] = diff_ex(ex_polygons, offset_ex(input_expolygons[layer_idx], -region_cut_width));
                segmented_regions[layer_idx] = std::move(segmented_regions_cuts);
            }
        }
    }); // end of parallel_for
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - cutting segmented layers in parallel - end";
}

// Keeps only connected ExPolygons of `candidates` that overlap `anchor`, so per-color Z smoothing
// expands the existing base-filament core without conjuring disconnected base islands inside
// purely multi-color layers that have no base filament.
static ExPolygons filter_overlapping_islands(const ExPolygons &candidates, const ExPolygons &anchor)
{
    if (candidates.empty() || anchor.empty())
        return {};
    std::vector<BoundingBox> anchor_bbs;
    anchor_bbs.reserve(anchor.size());
    for (const ExPolygon &a : anchor)
        anchor_bbs.emplace_back(get_extents(a));

    ExPolygons out;
    out.reserve(candidates.size());
    for (const ExPolygon &cand : candidates) {
        const BoundingBox cbb = get_extents(cand);
        bool overlaps = false;
        for (size_t i = 0; i < anchor.size(); ++i) {
            if (cbb.overlap(anchor_bbs[i]) && !intersection_ex(cand, anchor[i]).empty()) {
                overlaps = true;
                break;
            }
        }
        if (overlaps)
            out.push_back(cand);
    }
    return out;
}

// Limits side-painted regions by a percentage of each island's maximum inscribed radius (with a minimum wall-line
// thickness floor), omits internal base-filament cores on fully painted islands to avoid unnecessary toolchanges,
// and optionally applies bidirectional variable-slope dome smoothing across layers — independently per painted
// color at multi-color boundaries while always preserving d_min at every seam.
static void cut_segmented_layers_by_depth_percent(const PrintObject                            &print_object,
                                                  const std::vector<ExPolygons>                &input_expolygons,
                                                  const std::vector<LayerPaintCoverage>        &coverage,
                                                  const std::vector<std::vector<ExPolygons>>   *top_and_bottom_layers,
                                                  std::vector<std::vector<ExPolygons>>         &segmented_regions,
                                                  const SegmentationDepthParams                &depth_params,
                                                  const std::function<void()>                  &throw_on_cancel_callback)
{
    const size_t                num_layers = segmented_regions.size();
    const ConstLayerPtrsAdaptor layers     = print_object.layers();
    assert(num_layers == input_expolygons.size() && num_layers == coverage.size() && num_layers == layers.size());
    if (num_layers == 0)
        return;

    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - cutting segmented layers by depth percentage - begin";

    const float  depth_ratio            = std::clamp(depth_params.depth_percent, 0.f, 100.f) * 0.01f;
    const size_t num_extruders_plus_one = segmented_regions.front().size();
    const int    base_filament          = (depth_params.base_filament > 0 && depth_params.base_filament < int(num_extruders_plus_one)) ?
                                              depth_params.base_filament : 0;

    // If an explicit base_filament override never appears on any outer surface (e.g. a dedicated internal filler),
    // treat all non-base islands as eligible to receive the interior base core; otherwise respect per-island surface exposure.
    bool any_layer_exposes_base = (base_filament == 0);
    if (base_filament > 0) {
        for (size_t z = 0; z < num_layers && !any_layer_exposes_base; ++z)
            for (uint8_t v : coverage[z].island_has_surface_body)
                if (v != 0) {
                    any_layer_exposes_base = true;
                    break;
                }
    }

    auto is_non_base_ext = [base_filament, &coverage](const size_t z, const size_t ext) -> bool {
        if (ext == 0)
            return base_filament > 0 && coverage[z].unpainted_is_non_base;
        return int(ext) != base_filament;
    };

    std::vector<LayerWallMetrics> layer_metrics(num_layers);
    std::vector<ExPolygons>       safe_inner(num_layers);
    std::vector<ExPolygons>       raw_core(num_layers);
    std::vector<ExPolygons>       raw_body_in_safe(num_layers);
    std::vector<float>            layer_max_depth(num_layers, 0.f);
    std::vector<uint8_t>          layer_has_paint(num_layers, 0);

    // Phase 1: Per-layer, per-island safe interior and target core computation.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t z = range.begin(); z < range.end(); ++z) {
            throw_on_cancel_callback();
            const bool first_layer = (layers[z]->id() == 0);
            layer_metrics[z]       = compute_layer_wall_metrics(print_object, float(layers[z]->height), depth_params.min_walls, first_layer);
            const float d_min      = layer_metrics[z].min_strip_depth;

            bool has_non_base = false;
            for (size_t ext = 0; ext < segmented_regions[z].size(); ++ext) {
                if (is_non_base_ext(z, ext) && !segmented_regions[z][ext].empty()) {
                    has_non_base = true;
                    break;
                }
            }
            layer_has_paint[z] = has_non_base ? 1 : 0;

            const ExPolygons &islands = input_expolygons[z];
            for (size_t island_idx = 0; island_idx < islands.size(); ++island_idx) {
                const ExPolygon &island      = islands[island_idx];
                ExPolygons       island_safe = (d_min > 0.f) ? offset_ex(island, -d_min) : ExPolygons{island};
                if (island_safe.empty())
                    continue;
                append(safe_inner[z], island_safe);

                const bool has_surface_body = !any_layer_exposes_base ||
                                              (island_idx < coverage[z].island_has_surface_body.size() &&
                                               coverage[z].island_has_surface_body[island_idx] != 0);
                if (!has_non_base || !has_surface_body)
                    continue;

                float       r_max       = d_min;
                ExPolygons  island_core = compute_local_adaptive_core_for_island(island, island_safe, depth_ratio, d_min, r_max);
                const float d_target    = std::max(r_max * depth_ratio, d_min);
                layer_max_depth[z]      = std::max(layer_max_depth[z], d_target);
                if (!island_core.empty())
                    append(raw_core[z], std::move(island_core));
            }

            if (depth_params.smooth_transition && !safe_inner[z].empty()) {
                if (!has_non_base) {
                    raw_body_in_safe[z] = safe_inner[z];
                } else {
                    ExPolygons body_z = coverage[z].base_regions_before_cut;
                    append(body_z, raw_core[z]);
                    if (!body_z.empty())
                        raw_body_in_safe[z] = intersection_ex(union_ex(body_z), safe_inner[z]);
                }
            }
        }
    });

    // Prevent wider step layers whose exposed top/bottom ledge is painted with the SAME color as
    // the adjacent narrower wall from falsely propagating their deeper interior core across the
    // corner and pinching the narrower wall's end thin.
    const bool has_valid_tb = (top_and_bottom_layers != nullptr && top_and_bottom_layers->size() >= num_extruders_plus_one);
    const auto same_color_step_shield = [&](const size_t z0, const size_t z_next, const int single_color) -> ExPolygons {
        if (!has_valid_tb || !layer_has_paint[z_next] || safe_inner[z_next].empty())
            return {};
        const float  touch_eps = float(scale_(kPaintTouchEpsMm));
        const size_t c_begin   = (single_color >= 0) ?
                                     size_t(single_color) :
                                     ((base_filament > 0 && coverage[z_next].unpainted_is_non_base) ? size_t(0) : size_t(1));
        const size_t c_end     = (single_color >= 0) ?
                                     std::min(num_extruders_plus_one, size_t(single_color) + 1) :
                                     num_extruders_plus_one;
        ExPolygons shield;
        for (size_t c = c_begin; c < c_end; ++c) {
            if (!is_non_base_ext(z_next, c) || segmented_regions[z_next][c].empty())
                continue;
            const auto &tb_c = (*top_and_bottom_layers)[c];
            if (z0 >= tb_c.size() || tb_c[z0].empty())
                continue;
            if (intersection_ex(segmented_regions[z_next][c], offset_ex(tb_c[z0], touch_eps)).empty())
                continue;
            ExPolygons side_c_next = raw_core[z_next].empty() ?
                                         segmented_regions[z_next][c] :
                                         diff_ex(segmented_regions[z_next][c], raw_core[z_next]);
            side_c_next = intersection_ex(side_c_next, safe_inner[z_next]);
            if (side_c_next.empty())
                continue;
            const float base_reach = (layer_max_depth[z_next] > float(SCALED_EPSILON)) ?
                                         layer_max_depth[z_next] :
                                         (layer_metrics[z_next].min_strip_depth + 2.f * compute_max_inscribed_radius(side_c_next));
            const float reach      = base_reach + touch_eps;
            ExPolygons  local_shield = intersection_ex(side_c_next, offset_ex(tb_c[z0], reach));
            if (!local_shield.empty())
                append(shield, std::move(local_shield));
        }
        return shield.size() > 1 ? union_ex(shield) : shield;
    };

    // Phase 2: Optional bidirectional variable-slope dome Z-axis smoothing.
    // Reused both for the global base core (handling base-to-paint edges, geometry steps, and fully painted bands)
    // and independently per painted accent color (so vertically adjacent colors each dome-taper back to d_min
    // with the base filament wedging smoothly between them).
    using LayerContributions = std::vector<std::pair<size_t, ExPolygons>>;
    const auto propagate_field = [&](const std::vector<ExPolygons> &field_in_safe, std::vector<ExPolygons> &out_extra, const int single_color = -1) {
        out_extra.assign(num_layers, ExPolygons{});
        std::vector<LayerContributions> contrib_up(num_layers);
        std::vector<LayerContributions> contrib_down(num_layers);

        const auto propagate_dir = [&](const int dir, std::vector<LayerContributions> &out_contribs) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
                for (size_t z0 = range.begin(); z0 < range.end(); ++z0) {
                    throw_on_cancel_callback();
                    const int z_next = int(z0) + dir;
                    if (z_next < 0 || z_next >= int(num_layers))
                        continue;
                    if (field_in_safe[z0].empty() || safe_inner[size_t(z_next)].empty())
                        continue;

                    // Ignore sub-single-wall jitter between adjacent sloped/curved layers while catching real >= 0.5 mm steps.
                    const float jump_noise_r = float(scale_(kPaintJumpNoiseMm));
                    const float dz_ref       = std::max(0.05f, float(layers[size_t(z_next)]->height));
                    const float z0_mm        = float(layers[z0]->slice_z);

                    // Clip the source field to the neighbor layer's safe interior before measuring any jump
                    // or eroding inward. Otherwise, a wider stage protruding outside a contracted neighbor
                    // wastes the early gentle slope of the quarter-ellipse dome in empty air and leaves a
                    // flat d_min shelf followed by an abrupt jump on the narrower stage.
                    ExPolygons clipped_sources = intersection_ex(field_in_safe[z0], safe_inner[size_t(z_next)]);
                    if (clipped_sources.empty())
                        continue;
                    if (ExPolygons shield = same_color_step_shield(z0, size_t(z_next), single_color); !shield.empty()) {
                        clipped_sources = diff_ex(clipped_sources, shield);
                        if (clipped_sources.empty())
                            continue;
                    }

                    // Process each connected island independently so sibling islands do not skew dome scale.
                    for (const ExPolygon &src_island : clipped_sources) {
                        const ExPolygons overlap_next = field_in_safe[size_t(z_next)].empty() ?
                                                            ExPolygons{} :
                                                            intersection_ex(src_island, field_in_safe[size_t(z_next)]);
                        ExPolygons jump = overlap_next.empty() ?
                                              ExPolygons{src_island} :
                                              diff_ex(src_island, overlap_next);
                        if (jump.empty())
                            continue;

                        jump = opening_ex(jump, jump_noise_r);
                        if (jump.empty())
                            continue;

                        const ExPolygons src_single{src_island};
                        const float      r_src = compute_max_inscribed_radius(src_single);
                        if (r_src <= float(SCALED_EPSILON))
                            continue;

                        const bool is_full_termination = overlap_next.empty();
                        float      width_scaled        = r_src;
                        if (!is_full_termination) {
                            const float r_jump = compute_max_inscribed_radius(jump);
                            width_scaled       = std::min(r_src, 2.f * r_jump);
                        }
                        if (width_scaled <= float(SCALED_EPSILON))
                            continue;

                        // Pure shape-adaptive layer count capped at kMaxPaintSmoothLayers (no fixed mm ceiling).
                        // Full-paint termination uses a quarter-ellipse bowl (smooth round bottom, zero spike);
                        // all side-wall / multi-color / step transitions use a C1 cosine S-curve (zero kink at both ends).
                        const float width_mm    = float(unscale<double>(width_scaled));
                        const float aspect      = is_full_termination ? kPaintFullTermAspect : kPaintSideSmoothAspect;
                        const int   min_layers  = is_full_termination ? kPaintFullTermMinLayers : kPaintSideSmoothMinLayers;
                        const int   dome_layers = std::clamp(int(std::lround(aspect * width_mm / dz_ref)), min_layers, kMaxPaintSmoothLayers);
                        const int   raw_cap_z   = int(z0) + dir * kMaxPaintSmoothLayers;
                        const int   cap_z       = std::clamp(raw_cap_z, 0, int(num_layers) - 1);
                        float       dome_h      = float(dome_layers) * dz_ref;
                        if (raw_cap_z == cap_z)
                            dome_h = std::min(dome_h, std::abs(float(layers[size_t(cap_z)]->slice_z) - z0_mm));
                        if (dome_h <= float(EPSILON))
                            continue;

                        int steps_taken = 0;
                        for (int z = z_next; z >= 0 && z < int(num_layers) && steps_taken < kMaxPaintSmoothLayers; z += dir, ++steps_taken) {
                            throw_on_cancel_callback();
                            const float h_mm = std::abs(float(layers[size_t(z)]->slice_z) - z0_mm);
                            if (h_mm >= dome_h)
                                break;
                            if (safe_inner[size_t(z)].empty())
                                break;

                            const float t       = h_mm / dome_h; // strictly in (0, 1)
                            const float erosion = is_full_termination
                                ? width_scaled * (1.f - std::sqrt(std::max(0.f, 1.f - t * t)))
                                : width_scaled * 0.5f * (1.f - std::cos(float(PI) * t));
                            ExPolygons  eroded  = (erosion > float(SCALED_EPSILON)) ? offset_ex(src_single, -erosion) : src_single;
                            if (eroded.empty())
                                break;
                            ExPolygons prop = intersection_ex(eroded, safe_inner[size_t(z)]);
                            if (prop.empty())
                                break;
                            if (!field_in_safe[size_t(z)].empty() && diff_ex(prop, field_in_safe[size_t(z)]).empty())
                                break;

                            out_contribs[z0].emplace_back(size_t(z), std::move(prop));
                        }
                    }
                }
            });
        };

        propagate_dir(+1, contrib_up);
        propagate_dir(-1, contrib_down);

        // Gather in deterministic source-layer order.
        for (size_t z0 = 0; z0 < num_layers; ++z0) {
            for (auto &[target_z, poly] : contrib_up[z0])
                append(out_extra[target_z], std::move(poly));
            for (auto &[target_z, poly] : contrib_down[z0])
                append(out_extra[target_z], std::move(poly));
        }
    };

    std::vector<ExPolygons>              smoothed_extra(num_layers);
    std::vector<std::vector<ExPolygons>> color_smoothed_extra;

    if (depth_params.smooth_transition && num_layers > 1) {
        // Phase 2A: Global base core smoothing (base/paint transitions, geometry steps, fully painted bands).
        propagate_field(raw_body_in_safe, smoothed_extra);

        // Phase 2B: Per-color independent smoothing when multiple non-base colors are active.
        std::vector<std::vector<ExPolygons>> color_in_safe(num_extruders_plus_one, std::vector<ExPolygons>(num_layers));
        std::vector<uint8_t>                 color_is_active(num_extruders_plus_one, 0);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t z = range.begin(); z < range.end(); ++z) {
                throw_on_cancel_callback();
                if (!layer_has_paint[z] || safe_inner[z].empty())
                    continue;
                for (size_t ext = 0; ext < num_extruders_plus_one; ++ext) {
                    if (!is_non_base_ext(z, ext) || segmented_regions[z][ext].empty())
                        continue;
                    ExPolygons non_base = coverage[z].base_regions_before_cut.empty() ?
                                              segmented_regions[z][ext] :
                                              diff_ex(segmented_regions[z][ext], coverage[z].base_regions_before_cut);
                    if (non_base.empty())
                        continue;
                    if (!raw_core[z].empty())
                        non_base = diff_ex(non_base, raw_core[z]);
                    if (non_base.empty())
                        continue;
                    ExPolygons in_safe = intersection_ex(non_base, safe_inner[z]);
                    if (!in_safe.empty())
                        color_in_safe[ext][z] = std::move(in_safe);
                }
            }
        });

        size_t active_color_count = 0;
        for (size_t ext = 0; ext < num_extruders_plus_one; ++ext) {
            for (size_t z = 0; z < num_layers; ++z) {
                if (!color_in_safe[ext][z].empty()) {
                    color_is_active[ext] = 1;
                    ++active_color_count;
                    break;
                }
            }
        }

        if (active_color_count >= 2) {
            color_smoothed_extra.resize(num_extruders_plus_one);
            for (size_t ext = 0; ext < num_extruders_plus_one; ++ext) {
                if (!color_is_active[ext])
                    continue;
                // Complement of color `ext` inside safe_inner: wherever color `ext` is absent on a layer,
                // the non-`ext` field extends all the way to d_min, causing color `ext` to taper smoothly
                // down to d_min on adjacent layers where it starts or ends against another color.
                std::vector<ExPolygons> non_color_in_safe(num_layers);
                tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
                    for (size_t z = range.begin(); z < range.end(); ++z) {
                        throw_on_cancel_callback();
                        if (safe_inner[z].empty())
                            continue;
                        non_color_in_safe[z] = color_in_safe[ext][z].empty() ?
                                                   safe_inner[z] :
                                                   diff_ex(safe_inner[z], color_in_safe[ext][z]);
                    }
                });
                propagate_field(non_color_in_safe, color_smoothed_extra[ext], int(ext));
            }
        }
    }

    // Phase 3: Apply the final cut mask per layer (and per color when multi-color smoothing is active)
    // after pruning unprintable isolated core specks.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t z = range.begin(); z < range.end(); ++z) {
            throw_on_cancel_callback();
            if (!layer_has_paint[z] || safe_inner[z].empty())
                continue;

            ExPolygons cut_mask = std::move(raw_core[z]);
            if (!smoothed_extra[z].empty())
                append(cut_mask, std::move(smoothed_extra[z]));

            // Prune isolated unprintable core tips (e.g. final dome tip on a fully painted layer) without
            // clipping smooth bevels that are already contiguous with the layer's unpainted base region.
            ExPolygons total_base = coverage[z].base_regions_before_cut;
            if (!cut_mask.empty())
                append(total_base, cut_mask);
            if (total_base.empty())
                continue;
            total_base = opening_ex(union_ex(total_base), layer_metrics[z].min_core_radius);
            if (total_base.empty())
                continue;
            const ExPolygons global_cut_mask = intersection_ex(total_base, safe_inner[z]);

            ExPolygons added_to_base;
            for (size_t extruder_idx = 0; extruder_idx < num_extruders_plus_one; ++extruder_idx) {
                if (!is_non_base_ext(z, extruder_idx) || segmented_regions[z][extruder_idx].empty())
                    continue;
                const bool has_per_color = extruder_idx < color_smoothed_extra.size() &&
                                           z < color_smoothed_extra[extruder_idx].size() &&
                                           !color_smoothed_extra[extruder_idx][z].empty();
                ExPolygons active_mask;
                if (!has_per_color) {
                    active_mask = global_cut_mask;
                } else {
                    ExPolygons cand_base = total_base;
                    append(cand_base, color_smoothed_extra[extruder_idx][z]);
                    cand_base   = opening_ex(union_ex(cand_base), layer_metrics[z].min_core_radius);
                    cand_base   = filter_overlapping_islands(cand_base, total_base);
                    active_mask = intersection_ex(cand_base, safe_inner[z]);
                }
                if (active_mask.empty())
                    continue;
                if (base_filament > 0)
                    append(added_to_base, intersection_ex(segmented_regions[z][extruder_idx], active_mask));
                segmented_regions[z][extruder_idx] = diff_ex(segmented_regions[z][extruder_idx], active_mask);
            }
            if (base_filament > 0 && !added_to_base.empty()) {
                append(segmented_regions[z][size_t(base_filament)], std::move(added_to_base));
                segmented_regions[z][size_t(base_filament)] = union_ex(segmented_regions[z][size_t(base_filament)]);
            }
        }
    });

    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - cutting segmented layers by depth percentage - end";
}

// Smoothly bevels top/bottom paint penetration slabs into adjacent layers' side-painted regions
// without altering the penetration layers themselves or adding extra toolchange layers on unpainted sides.
static void smooth_top_bottom_penetration_bevels(
    const PrintObject                            &print_object,
    const std::vector<ExPolygons>                &input_expolygons,
    const std::vector<std::vector<ExPolygons>>   &top_and_bottom_layers,
    std::vector<std::vector<ExPolygons>>         &segmented_regions,
    const SegmentationDepthParams                &depth_params,
    const std::function<void()>                  &throw_on_cancel_callback)
{
    const size_t num_layers = segmented_regions.size();
    if (!depth_params.smooth_transition || num_layers <= 1 || top_and_bottom_layers.empty())
        return;

    const ConstLayerPtrsAdaptor layers     = print_object.layers();
    const size_t                num_colors = segmented_regions.front().size();
    if (top_and_bottom_layers.size() < num_colors)
        return;

    const int base_filament = (depth_params.base_filament > 0 && depth_params.base_filament < int(num_colors)) ?
                                  depth_params.base_filament : 0;

    // Precompute per-layer safe interior, available base core (disjoint from all non-base side colors),
    // and uniform default filament (for base_filament == 0).
    std::vector<ExPolygons> base_available(num_layers);
    std::vector<int>        uniform_default_fid(num_layers, -1);

    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t z = range.begin(); z < range.end(); ++z) {
            throw_on_cancel_callback();
            if (input_expolygons[z].empty())
                continue;

            int ufid = -1;
            for (const LayerRegion *lr : layers[z]->regions()) {
                if (lr->slices.empty())
                    continue;
                const int fid = lr->region().config().outer_wall_filament_id.value;
                if (ufid == -1) ufid = fid;
                else if (ufid != fid) { ufid = 0; break; }
            }
            uniform_default_fid[z] = ufid;

            const bool       first_layer = (layers[z]->id() == 0);
            const float      d_min       = compute_layer_wall_metrics(print_object, float(layers[z]->height), depth_params.min_walls, first_layer).min_strip_depth;
            const ExPolygons safe_z      = offset_ex(input_expolygons[z], -d_min);
            if (safe_z.empty())
                continue;

            ExPolygons non_base_side;
            for (size_t ext = 0; ext < num_colors; ++ext) {
                if (segmented_regions[z][ext].empty())
                    continue;
                if (base_filament == 0) {
                    if (ext == 0 || (ufid > 0 && int(ext) == ufid))
                        continue;
                } else {
                    if (int(ext) == base_filament)
                        continue;
                    if (ext == 0 && ufid == base_filament)
                        continue;
                }
                append(non_base_side, segmented_regions[z][ext]);
            }
            base_available[z] = non_base_side.empty() ? safe_z : diff_ex(safe_z, non_base_side);
        }
    });

    const float jump_noise_r = float(scale_(kPaintJumpNoiseMm));
    const float inset_bridge = float(scale_(kPaintInsetBridgeMm));
    const float touch_eps    = float(scale_(kPaintTouchEpsMm));
    const float seam_eps     = float(scale_(kPaintSeamEpsMm));

    std::vector<std::vector<ExPolygons>> bevel_additions(num_layers, std::vector<ExPolygons>(num_colors));
    std::vector<uint8_t>                 layer_has_bevel(num_layers, 0);

    struct IslandBevelSource {
        ExPolygon  island_z0;
        ExPolygons tb_island;
        ExPolygons side_z0_isl;
        ExPolygons closed_z0_isl;
    };

    for (size_t c = 1; c < num_colors; ++c) {
        if (base_filament > 0 && int(c) == base_filament)
            continue;
        const auto &tb_c = top_and_bottom_layers[c];
        if (tb_c.size() != num_layers)
            continue;
        bool any_tb = false;
        for (size_t z = 0; z < num_layers; ++z)
            if (!tb_c[z].empty()) { any_tb = true; break; }
        if (!any_tb)
            continue;

        // Precompute painted_islands[z] and per-island localized closed_z0_isl once per color outside the dir loop.
        std::vector<ExPolygons>                     painted_islands(num_layers);
        std::vector<std::vector<IslandBevelSource>> island_sources(num_layers);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t z = range.begin(); z < range.end(); ++z) {
                throw_on_cancel_callback();
                if (input_expolygons[z].empty())
                    continue;
                if (!segmented_regions[z][c].empty())
                    painted_islands[z] = filter_overlapping_islands(input_expolygons[z], segmented_regions[z][c]);

                if (tb_c[z].empty() || (base_filament == 0 && uniform_default_fid[z] == int(c)))
                    continue;

                const BoundingBox tb_bb = get_extents(tb_c[z]);
                for (const ExPolygon &island_z0 : input_expolygons[z]) {
                    if (!tb_bb.overlap(get_extents(island_z0)))
                        continue;
                    const ExPolygons island_vec{island_z0};
                    ExPolygons tb_island = intersection_ex(tb_c[z], island_vec);
                    if (tb_island.empty())
                        continue;

                    // Restrict inset_bridge closing strictly to the neighborhood of tb_island within island_z0
                    // so we bridge the perimeter inset gap near tb_island without bridging unrelated thin ribs elsewhere.
                    ExPolygons side_z0_isl = segmented_regions[z][c].empty() ?
                                                 ExPolygons{} :
                                                 intersection_ex(segmented_regions[z][c], island_vec);
                    ExPolygons side_near_tb = side_z0_isl.empty() ?
                                                  ExPolygons{} :
                                                  intersection_ex(side_z0_isl, offset_ex(tb_island, 2.f * inset_bridge));
                    ExPolygons combined_near = tb_island;
                    if (!side_near_tb.empty())
                        append(combined_near, std::move(side_near_tb));
                    ExPolygons closed_z0_isl = intersection_ex(offset2_ex(union_ex(combined_near), inset_bridge, -inset_bridge), island_vec);
                    if (!side_z0_isl.empty()) {
                        append(closed_z0_isl, side_z0_isl);
                        closed_z0_isl = union_ex(closed_z0_isl);
                    }
                    if (closed_z0_isl.empty())
                        continue;

                    island_sources[z].push_back({island_z0, std::move(tb_island), std::move(side_z0_isl), std::move(closed_z0_isl)});
                }
            }
        });

        for (const int dir : {-1, +1}) {
            std::vector<std::vector<std::pair<size_t, ExPolygons>>> contribs(num_layers);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
                for (size_t z0 = range.begin(); z0 < range.end(); ++z0) {
                    throw_on_cancel_callback();
                    if (island_sources[z0].empty())
                        continue;

                    const int z_next = int(z0) + dir;
                    if (z_next < 0 || z_next >= int(num_layers))
                        continue;
                    // Only bevel into layers where color `c` is already side-painted (0 extra toolchange layers
                    // and no hanging color blobs under flat painted top logos on unpainted walls).
                    if (painted_islands[size_t(z_next)].empty() || base_available[size_t(z_next)].empty())
                        continue;

                    const int   z_prev    = int(z0) - dir;
                    const float z0_mm     = float(layers[z0]->slice_z);
                    const int   raw_cap_z = int(z0) + dir * kMaxPaintSmoothLayers;
                    const int   cap_z     = std::clamp(raw_cap_z, 0, int(num_layers) - 1);

                    for (const IslandBevelSource &src : island_sources[z0]) {
                        const ExPolygons island_z0_vec{src.island_z0};

                        // Source 1: Same-color inner-corner continuity across a geometry step.
                        // When the adjacent narrower layer (`z_prev = z0 - dir`) has a side-painted wall of color `c`
                        // landing directly on `tb_island`, extend its footprint across the inner corner on `z0` and
                        // sweep one unbroken C1-smooth cosine S-curve from that corner wall out to the wider stage's
                        // side-paint depth (always preserving all top/bottom penetration layers untouched).
                        if (z_prev >= 0 && z_prev < int(num_layers) &&
                            !segmented_regions[size_t(z_prev)][c].empty() &&
                            !src.side_z0_isl.empty() &&
                            !base_available[z0].empty() &&
                            !painted_islands[z0].empty() &&
                            (tb_c[size_t(z_prev)].empty() || !diff_ex(src.tb_island, tb_c[size_t(z_prev)]).empty())) {
                            const ExPolygons touch = intersection_ex(segmented_regions[size_t(z_prev)][c], offset_ex(src.tb_island, touch_eps));
                            if (!touch.empty()) {
                                const ExPolygons adj_wall  = filter_overlapping_islands(segmented_regions[size_t(z_prev)][c], touch);
                                const float      adj_reach = 2.f * compute_max_inscribed_radius(adj_wall) + touch_eps;
                                const ExPolygons adj_local = intersection_ex(adj_wall, offset_ex(src.tb_island, adj_reach));
                                if (!adj_local.empty()) {
                                    ExPolygons corner_src = src.closed_z0_isl;
                                    append(corner_src, adj_local);
                                    const ExPolygons corner_z0 = intersection_ex(offset2_ex(union_ex(corner_src), seam_eps, -seam_eps), island_z0_vec);
                                    ExPolygons jump_corner = !corner_z0.empty() ?
                                                                 opening_ex(intersection_ex(corner_z0, intersection_ex(base_available[z0], painted_islands[z0])), jump_noise_r) :
                                                                 ExPolygons{};
                                    const ExPolygons inner_core_corner = !jump_corner.empty() ? diff_ex(island_z0_vec, corner_z0) : ExPolygons{};
                                    const float      r_jump_c          = !inner_core_corner.empty() ? compute_max_inscribed_radius(jump_corner) : 0.f;
                                    if (r_jump_c > float(SCALED_EPSILON)) {
                                        const float width_scaled_c = 2.f * r_jump_c;
                                        const float width_mm_c     = float(unscale<double>(width_scaled_c));
                                        const float dz_ref_c       = std::max(0.05f, float(layers[z0]->height));
                                        const int   dome_layers_c  = std::clamp(int(std::lround(kPaintSideSmoothAspect * width_mm_c / dz_ref_c)),
                                                                                kPaintSideSmoothMinLayers, kMaxPaintSmoothLayers);
                                        float       dome_h_c       = float(dome_layers_c) * dz_ref_c;
                                        if (raw_cap_z == cap_z)
                                            dome_h_c = std::min(dome_h_c, std::abs(float(layers[size_t(cap_z)]->slice_z) - z0_mm));

                                        int steps_taken_c = 0;
                                        for (int z = int(z0); dome_h_c > float(EPSILON) && z >= 0 && z < int(num_layers) && steps_taken_c < kMaxPaintSmoothLayers; z += dir, ++steps_taken_c) {
                                            throw_on_cancel_callback();
                                            const float h_mm = std::abs(float(layers[size_t(z)]->slice_z) - z0_mm);
                                            if (h_mm >= dome_h_c)
                                                break;
                                            if (painted_islands[size_t(z)].empty() || base_available[size_t(z)].empty())
                                                break;

                                            const float t        = h_mm / dome_h_c; // in [0, 1)
                                            const float erosion  = width_scaled_c * 0.5f * (1.f - std::cos(float(PI) * t));
                                            ExPolygons  exp_core = (erosion > float(SCALED_EPSILON)) ? offset_ex(inner_core_corner, erosion) : inner_core_corner;

                                            ExPolygons bevel = intersection_ex(corner_z0, intersection_ex(base_available[size_t(z)], painted_islands[size_t(z)]));
                                            if (!exp_core.empty() && !bevel.empty())
                                                bevel = diff_ex(bevel, exp_core);
                                            if (bevel.empty())
                                                break;
                                            if (!tb_c[size_t(z)].empty())
                                                bevel = diff_ex(bevel, tb_c[size_t(z)]);
                                            if (!bevel.empty())
                                                contribs[z0].emplace_back(size_t(z), std::move(bevel));
                                        }
                                    }
                                }
                            }
                        }

                        // Source 2: Penetration-slab bottom/top bevel when no adjacent same-color corner covered it
                        // (e.g. unpainted narrower stage above a painted step, or deep penetration slabs).
                        const ExPolygons inner_core_z0 = diff_ex(island_z0_vec, src.closed_z0_isl);
                        if (inner_core_z0.empty())
                            continue;

                        ExPolygons jump = intersection_ex(src.closed_z0_isl, intersection_ex(base_available[size_t(z_next)], painted_islands[size_t(z_next)]));
                        if (!tb_c[size_t(z_next)].empty() && !jump.empty())
                            jump = diff_ex(jump, tb_c[size_t(z_next)]);
                        if (jump.empty())
                            continue;

                        jump = opening_ex(jump, jump_noise_r);
                        if (jump.empty())
                            continue;

                        const float r_jump = compute_max_inscribed_radius(jump);
                        if (r_jump <= float(SCALED_EPSILON))
                            continue;
                        const float width_scaled = 2.f * r_jump;
                        const float width_mm     = float(unscale<double>(width_scaled));
                        const float dz_ref       = std::max(0.05f, float(layers[size_t(z_next)]->height));
                        const int   dome_layers  = std::clamp(int(std::lround(kPaintSideSmoothAspect * width_mm / dz_ref)),
                                                              kPaintSideSmoothMinLayers, kMaxPaintSmoothLayers);
                        float       dome_h       = float(dome_layers) * dz_ref;
                        if (raw_cap_z == cap_z)
                            dome_h = std::min(dome_h, std::abs(float(layers[size_t(cap_z)]->slice_z) - z0_mm));
                        if (dome_h <= float(EPSILON))
                            continue;

                        int steps_taken = 0;
                        for (int z = z_next; z >= 0 && z < int(num_layers) && steps_taken < kMaxPaintSmoothLayers; z += dir, ++steps_taken) {
                            throw_on_cancel_callback();
                            const float h_mm = std::abs(float(layers[size_t(z)]->slice_z) - z0_mm);
                            if (h_mm >= dome_h)
                                break;
                            if (painted_islands[size_t(z)].empty() || base_available[size_t(z)].empty())
                                break;

                            // C1-smooth cosine S-curve: vertical tangent at both ends (zero cliff leaving the
                            // penetration slab and zero kink merging back into the vertical side-paint wall).
                            const float t        = h_mm / dome_h; // strictly in (0, 1)
                            const float erosion  = width_scaled * 0.5f * (1.f - std::cos(float(PI) * t));
                            ExPolygons  exp_core = (erosion > float(SCALED_EPSILON)) ? offset_ex(inner_core_z0, erosion) : inner_core_z0;

                            ExPolygons bevel = intersection_ex(src.closed_z0_isl, intersection_ex(base_available[size_t(z)], painted_islands[size_t(z)]));
                            if (!exp_core.empty() && !bevel.empty())
                                bevel = diff_ex(bevel, exp_core);
                            if (!tb_c[size_t(z)].empty() && !bevel.empty())
                                bevel = diff_ex(bevel, tb_c[size_t(z)]);
                            if (bevel.empty())
                                break;

                            contribs[z0].emplace_back(size_t(z), std::move(bevel));
                        }
                    }
                }
            });

            for (size_t z0 = 0; z0 < num_layers; ++z0)
                for (auto &[tz, poly] : contribs[z0]) {
                    append(bevel_additions[tz][c], std::move(poly));
                    layer_has_bevel[tz] = 1;
                }
        }
    }

    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t z = range.begin(); z < range.end(); ++z) {
            throw_on_cancel_callback();
            if (!layer_has_bevel[z])
                continue;
            ExPolygons claimed;
            for (size_t c = 1; c < num_colors; ++c) {
                if (bevel_additions[z][c].empty())
                    continue;
                ExPolygons add = claimed.empty() ?
                                     union_ex(bevel_additions[z][c]) :
                                     diff_ex(union_ex(bevel_additions[z][c]), claimed);
                if (add.empty())
                    continue;
                append(claimed, add);
                append(segmented_regions[z][c], std::move(add));
                segmented_regions[z][c] = union_ex(segmented_regions[z][c]);
            }
            if (!claimed.empty()) {
                if (base_filament > 0) {
                    if (!segmented_regions[z][size_t(base_filament)].empty())
                        segmented_regions[z][size_t(base_filament)] = diff_ex(segmented_regions[z][size_t(base_filament)], claimed);
                } else if (const int ufid = uniform_default_fid[z];
                           ufid > 0 && size_t(ufid) < segmented_regions[z].size() && !segmented_regions[z][size_t(ufid)].empty()) {
                    segmented_regions[z][size_t(ufid)] = diff_ex(segmented_regions[z][size_t(ufid)], claimed);
                }
            }
        }
    });
}

static bool is_volume_sinking(const indexed_triangle_set &its, const Transform3d &trafo)
{
    const Transform3f trafo_f = trafo.cast<float>();
    for (const stl_vertex &vertex : its.vertices)
        if ((trafo_f * vertex).z() < SINKING_Z_THRESHOLD) return true;
    return false;
}

//#define MMU_SEGMENTATION_DEBUG_TOP_BOTTOM

double resolve_outer_wall_line_width(const PrintRegionConfig &region_config, const PrintObjectConfig &object_config, const PrintConfig &print_config)
{
    // A filament id of 0 underflows, and get_at() then falls back to the first nozzle.
    const double               nozzle_diameter = print_config.nozzle_diameter.get_at(region_config.outer_wall_filament_id - 1);
    ConfigOptionFloatOrPercent width           = region_config.outer_wall_line_width;
    if (width.value == 0)
        width = object_config.line_width;
    if (!width.percent && width.value <= 0.)
        return Flow::auto_extrusion_width(frExternalPerimeter, float(nozzle_diameter));
    return width.get_abs_value(nozzle_diameter);
}

// Layers a painted top or bottom surface colors; 0 follows the shell layer count.
static int color_penetration_layers(const ConfigOptionInt &penetration_layers, const ConfigOptionInt &shell_layers)
{
    return penetration_layers.value > 0 ? penetration_layers.value : shell_layers.value;
}

// Returns segmentation of top and bottom layers based on painting in segmentation gizmos.
static inline std::vector<std::vector<ExPolygons>> segmentation_top_and_bottom_layers(const PrintObject                                               &print_object,
                                                                                      const std::vector<ExPolygons>                                   &input_expolygons,
                                                                                      const std::function<ModelVolumeFacetsInfo(const ModelVolume &)> &extract_facets_info,
                                                                                      const size_t                                                     num_facets_states,
                                                                                      const std::function<void()>                                     &throw_on_cancel_callback)
{
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - Segmentation of top and bottom layers in parallel - Begin";
    const size_t num_layers    = input_expolygons.size();
    const ConstLayerPtrsAdaptor layers = print_object.layers();

    int max_top_layers = 0;
    int max_bottom_layers = 0;
    for (size_t i = 0; i < print_object.num_printing_regions(); ++ i) {
        const PrintRegionConfig &config = print_object.printing_region(i).config();
        max_top_layers    = std::max(max_top_layers, color_penetration_layers(config.top_color_penetration_layers, config.top_shell_layers));
        max_bottom_layers = std::max(max_bottom_layers, color_penetration_layers(config.bottom_color_penetration_layers, config.bottom_shell_layers));
    }

    // Project upwards pointing painted triangles over top surfaces,
    // project downards pointing painted triangles over bottom surfaces.
    std::vector<std::vector<Polygons>> top_raw(num_facets_states), bottom_raw(num_facets_states);
    std::vector<float> zs = zs_from_layers(layers);
    Transform3d        object_trafo = print_object.trafo_sliced();

#ifdef MM_SEGMENTATION_DEBUG_TOP_BOTTOM
    static int iRun = 0;
#endif // MM_SEGMENTATION_DEBUG_TOP_BOTTOM

    if (max_top_layers > 0 || max_bottom_layers > 0) {
        for (const ModelVolume *mv : print_object.model_object()->volumes)
            if (mv->is_model_part()) {
                const Transform3d volume_trafo = object_trafo * mv->get_matrix();
                for (size_t extruder_idx = 0; extruder_idx < num_facets_states; ++extruder_idx) {
                    const indexed_triangle_set painted = extract_facets_info(*mv).facets_annotation.get_facets_strict(*mv, EnforcerBlockerType(extruder_idx));
#ifdef MM_SEGMENTATION_DEBUG_TOP_BOTTOM
                    {
                        static int iRun = 0;
                        its_write_obj(painted, debug_out_path("mm-painted-patch-%d-%d.obj", iRun ++, extruder_idx).c_str());
                    }
#endif // MM_SEGMENTATION_DEBUG_TOP_BOTTOM
                    if (! painted.indices.empty()) {
                        std::vector<Polygons> top, bottom;
                        if (!zs.empty() && is_volume_sinking(painted, volume_trafo)) {
                            std::vector<float> zs_sinking = {0.f};
                            Slic3r::append(zs_sinking, zs);
                            slice_mesh_slabs(painted, zs_sinking, volume_trafo, max_top_layers > 0 ? &top : nullptr, max_bottom_layers > 0 ? &bottom : nullptr, nullptr, throw_on_cancel_callback);

                            MeshSlicingParams slicing_params;
                            slicing_params.trafo = volume_trafo;
                            Polygons bottom_slice = slice_mesh(painted, zs[0], slicing_params);

                            // Only the requested projections exist: with no top
                            // penetration layers `top` is empty and erasing its begin() was
                            // undefined (found by fuzzing: a sunk, painted object crashed here).
                            if (! top.empty())
                                top.erase(top.begin());
                            if (! bottom.empty()) {
                                bottom.erase(bottom.begin());
                                if (! bottom.empty())
                                    bottom[0] = union_(bottom[0], bottom_slice);
                            }
                        } else
                            slice_mesh_slabs(painted, zs, volume_trafo, max_top_layers > 0 ? &top : nullptr, max_bottom_layers > 0 ? &bottom : nullptr, nullptr, throw_on_cancel_callback);
                        auto merge = [](std::vector<Polygons> &&src, std::vector<Polygons> &dst) {
                            auto it_src = find_if(src.begin(), src.end(), [](const Polygons &p){ return ! p.empty(); });
                            if (it_src != src.end()) {
                                if (dst.empty()) {
                                    dst = std::move(src);
                                } else {
                                    assert(src.size() == dst.size());
                                    auto it_dst = dst.begin() + (it_src - src.begin());
                                    for (; it_src != src.end(); ++ it_src, ++ it_dst)
                                        if (! it_src->empty()) {
                                            if (it_dst->empty())
                                                *it_dst = std::move(*it_src);
                                            else
                                                append(*it_dst, std::move(*it_src));
                                        }
                                }
                            }
                        };
                        merge(std::move(top),    top_raw[extruder_idx]);
                        merge(std::move(bottom), bottom_raw[extruder_idx]);
                    }
                }
            }
    }

    auto filter_out_small_polygons = [&num_facets_states, &num_layers](std::vector<std::vector<Polygons>> &raw_surfaces, double min_area) -> void {
        for (size_t extruder_idx = 0; extruder_idx < num_facets_states; ++extruder_idx)
            if (!raw_surfaces[extruder_idx].empty())
                for (size_t layer_idx = 0; layer_idx < num_layers; ++layer_idx)
                    if (!raw_surfaces[extruder_idx][layer_idx].empty())
                        remove_small(raw_surfaces[extruder_idx][layer_idx], min_area);
    };

    // Filter out polygons less than 0.1mm^2, because they are unprintable and causing dimples on outer primers (#7104)
    filter_out_small_polygons(top_raw, Slic3r::sqr(scale_(0.1f)));
    filter_out_small_polygons(bottom_raw, Slic3r::sqr(scale_(0.1f)));

#ifdef MM_SEGMENTATION_DEBUG_TOP_BOTTOM
    {
        const char* colors[] = { "aqua", "black", "blue", "fuchsia", "gray", "green", "lime", "maroon", "navy", "olive", "purple", "red", "silver", "teal", "yellow" };
        static int iRun = 0;
        for (size_t layer_id = 0; layer_id < zs.size(); ++layer_id) {
            std::vector<std::pair<Slic3r::ExPolygons, SVG::ExPolygonAttributes>> svg;
            for (size_t extruder_idx = 0; extruder_idx < num_extruders; ++ extruder_idx) {
                if (! top_raw[extruder_idx].empty() && ! top_raw[extruder_idx][layer_id].empty())
                    if (ExPolygons expoly = union_ex(top_raw[extruder_idx][layer_id]); ! expoly.empty()) {
                        const char *color = colors[extruder_idx];
                        svg.emplace_back(expoly, SVG::ExPolygonAttributes{ format("top%d", extruder_idx), color, color, color });
                    }
                if (! bottom_raw[extruder_idx].empty() && ! bottom_raw[extruder_idx][layer_id].empty())
                    if (ExPolygons expoly = union_ex(bottom_raw[extruder_idx][layer_id]); ! expoly.empty()) {
                        const char *color = colors[extruder_idx + 8];
                        svg.emplace_back(expoly, SVG::ExPolygonAttributes{ format("bottom%d", extruder_idx), color, color, color });
                    }
            }
            SVG::export_expolygons(debug_out_path("mm-segmentation-top-bottom-%d-%d-%lf.svg", iRun, layer_id, zs[layer_id]), svg);
        }
        ++ iRun;
    }
#endif // MM_SEGMENTATION_DEBUG_TOP_BOTTOM

    // When the upper surface of an object is occluded, it should no longer be considered the upper surface.
    // Every (colour, layer) pair is trimmed on its own, so they all run at once: the painted faces of a finely
    // textured part project hundreds of thousands of triangles onto one layer, which used to be trimmed serially.
    {
        const size_t occluded_pairs = num_facets_states * layers.size();
        tbb::parallel_for(tbb::blocked_range<size_t>(0, occluded_pairs), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t pair_idx = range.begin(); pair_idx < range.end(); ++pair_idx) {
                const size_t extruder_idx = pair_idx / layers.size();
                const size_t layer_idx    = pair_idx % layers.size();
                if (!top_raw[extruder_idx].empty() && !top_raw[extruder_idx][layer_idx].empty() && layer_idx + 1 < layers.size()) {
                    top_raw[extruder_idx][layer_idx] = diff(top_raw[extruder_idx][layer_idx], input_expolygons[layer_idx + 1]);
                }
                if (!bottom_raw[extruder_idx].empty() && !bottom_raw[extruder_idx][layer_idx].empty() && layer_idx > 0) {
                    bottom_raw[extruder_idx][layer_idx] = diff(bottom_raw[extruder_idx][layer_idx], input_expolygons[layer_idx - 1]);
                }
            }
        });
    }

    std::vector<std::vector<ExPolygons>> triangles_by_color_bottom(num_facets_states);
    std::vector<std::vector<ExPolygons>> triangles_by_color_top(num_facets_states);
    triangles_by_color_bottom.assign(num_facets_states, std::vector<ExPolygons>(num_layers));
    triangles_by_color_top.assign(num_facets_states, std::vector<ExPolygons>(num_layers));

    // BBS: the painted top / bottom surfaces are also projected onto the shell layers below / above them.
    // Each layer only writes the projections it produced, keyed by the layer they land on, so the
    // parallel loop shares nothing; they are gathered per target layer afterwards, in source-layer
    // order, which keeps the result independent of how the layers were scheduled.
    using ShellProjections = std::vector<std::pair<size_t, ExPolygons>>;  // (target layer, projection)
    std::vector<std::vector<ShellProjections>> shell_triangles_by_color_bottom(num_facets_states, std::vector<ShellProjections>(num_layers));
    std::vector<std::vector<ShellProjections>> shell_triangles_by_color_top(num_facets_states, std::vector<ShellProjections>(num_layers));

    struct LayerColorStat {
        // Number of regions for a queried color.
        int     num_regions             { 0 };
        // Maximum perimeter extrusion width for a queried color.
        float   extrusion_width         { 0.f };
        // Minimum radius of a region to be printable. Used to filter regions by morphological opening.
        float   small_region_threshold  { 0.f };
        // Maximum number of top layers for a queried color.
        int     top_penetration_layers    { 0 };
        // Maximum number of bottom layers for a queried color.
        int     bottom_penetration_layers { 0 };
        //BBS: spacing according to width and layer height
        float   extrusion_spacing{ 0.f };
    };
    auto layer_color_stat = [&layers = std::as_const(layers), &print_object](const size_t layer_idx, const size_t color_idx) -> LayerColorStat {
        LayerColorStat out;
        const Layer &layer = *layers[layer_idx];
        for (const LayerRegion *region : layer.regions())
            if (const PrintRegionConfig &config = region->region().config();
                // color_idx == 0 means "don't know" extruder aka the underlying extruder.
                // As this region may split existing regions, we collect statistics over all regions for color_idx == 0.
                color_idx == 0 || config.outer_wall_filament_id == int(color_idx)) {
                //BBS: the extrusion line width is outer wall rather than inner wall
                double outer_wall_line_width = resolve_outer_wall_line_width(config, print_object.config(), print_object.print()->config());
                out.extrusion_width     = std::max<float>(out.extrusion_width, outer_wall_line_width);
                out.top_penetration_layers    = std::max(out.top_penetration_layers, color_penetration_layers(config.top_color_penetration_layers, config.top_shell_layers));
                out.bottom_penetration_layers = std::max(out.bottom_penetration_layers, color_penetration_layers(config.bottom_color_penetration_layers, config.bottom_shell_layers));
                out.small_region_threshold = config.gap_infill_speed.get_at(print_object.print()->get_extruder_id(config.outer_wall_filament_id - 1)) > 0 ?
                                             // Gap fill enabled. Enable a single line of 1/2 extrusion width.
                                             0.5f * outer_wall_line_width :
                                             // Gap fill disabled. Enable two lines slightly overlapping.
                                             outer_wall_line_width + 0.7f * Flow::rounded_rectangle_extrusion_spacing(outer_wall_line_width, float(layer.height));
                out.small_region_threshold = scaled<float>(out.small_region_threshold * 0.5f);
                out.extrusion_spacing = Flow::rounded_rectangle_extrusion_spacing(float(outer_wall_line_width), float(layer.height));
                ++ out.num_regions;
            }
        assert(out.num_regions > 0);
        out.extrusion_width = scaled<float>(out.extrusion_width);
        out.extrusion_spacing = scaled<float>(out.extrusion_spacing);
        return out;
    };

    // Projects a painted top or bottom face `ex` of layer `layer_idx` onto the shell layers below or above it (in
    // `shell_layers`, nearest first), one more perimeter in on each, stopping at the first layer where nothing is left.
    // Only the slices within the deepest offset of `ex` (three times that with the miter joins) decide the result, so the
    // work is done per tile of `ex`'s ExPolygons on the slices cut to the tile's box grown by that much: the same result, but
    // each Clipper call stays the size of a tile rather than of a layer cut through a fine relief, and the tiles run in
    // parallel.
    const auto project_to_shells = [&input_expolygons](const ExPolygons &ex, size_t layer_idx, const std::vector<size_t> &shell_layers,
                                                       const LayerColorStat &stat, ShellProjections &dst) {
        std::vector<float> offsets(shell_layers.size());
        float              offset = 0.f;
        for (size_t i = 0; i < shell_layers.size(); ++i) {
            //BBS: offset width should be 2*spacing to avoid too narrow area which has overlap of wall line
            offset -= (stat.extrusion_spacing + stat.extrusion_width);
            offsets[i] = offset;
        }
        if (offsets.empty())
            return;
        const coord_t reach = coord_t(std::ceil(DefaultMiterLimit * std::abs(offsets.back()))) + 10 * SCALED_EPSILON;
        const std::vector<ClipperUtils::ExPolygonsTile> tiles = ClipperUtils::tile_expolygons(ex, 16);
        // [shell layer][tile]
        std::vector<std::vector<ExPolygons>> shells(shell_layers.size(), std::vector<ExPolygons>(tiles.size()));
        tbb::parallel_for(size_t(0), tiles.size(), [&](size_t tile_idx) {
            const ClipperUtils::ExPolygonsTile &tile = tiles[tile_idx];
            const BoundingBox                   bbox = tile.bbox.inflated(reach);
            ExPolygons                          tile_ex;
            tile_ex.reserve(tile.members.size());
            for (size_t i : tile.members)
                tile_ex.emplace_back(ex[i]);
            Polygons layer_slices_trimmed = ClipperUtils::clip_clipper_polygons_with_subject_bbox(input_expolygons[layer_idx], bbox);
            for (size_t i = 0; i < shell_layers.size() && ! layer_slices_trimmed.empty(); ++i) {
                const ExPolygons trimmed = intersection_ex(layer_slices_trimmed, ClipperUtils::clip_clipper_polygons_with_subject_bbox(input_expolygons[shell_layers[i]], bbox));
                shells[i][tile_idx]  = opening_ex(intersection_ex(tile_ex, offset_ex(trimmed, offsets[i])), stat.small_region_threshold);
                layer_slices_trimmed = to_polygons(trimmed);
            }
        });
        for (size_t i = 0; i < shell_layers.size(); ++i) {
            ExPolygons shell;
            for (ExPolygons &tile_shell : shells[i])
                append(shell, std::move(tile_shell));
            if (shell.empty())
                break;
            dst.emplace_back(shell_layers[i], std::move(shell));
        }
    };

    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&num_layers, &num_facets_states, &layer_color_stat, &top_raw, &triangles_by_color_top,
                                                                  &throw_on_cancel_callback, &bottom_raw, &triangles_by_color_bottom, &project_to_shells,
                                                                  &shell_triangles_by_color_top, &shell_triangles_by_color_bottom](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
            // Each colour writes only its own vectors, so the colours run in parallel: a painted top or bottom face
            // projects onto a single layer, which otherwise did all of its colours on one thread.
            tbb::parallel_for(size_t(0), size_t(num_facets_states), [&](size_t color_idx) {
                throw_on_cancel_callback();
                LayerColorStat stat = layer_color_stat(layer_idx, color_idx);
                if (std::vector<Polygons> &top = top_raw[color_idx]; ! top.empty() && ! top[layer_idx].empty())
                    if (ExPolygons top_ex = union_ex(top[layer_idx]); ! top_ex.empty()) {
                        // Clean up thin projections. They are not printable anyways.
                        top_ex = opening_ex(top_ex, stat.small_region_threshold);
                        if (! top_ex.empty()) {
                            append(triangles_by_color_top[color_idx][layer_idx], top_ex);
                            std::vector<size_t> shell_layers;
                            for (int last_idx = int(layer_idx) - 1; last_idx > std::max(int(layer_idx - stat.top_penetration_layers), int(0)); --last_idx)
                                shell_layers.emplace_back(size_t(last_idx));
                            project_to_shells(top_ex, layer_idx, shell_layers, stat, shell_triangles_by_color_top[color_idx][layer_idx]);
                        }
                    }
                if (std::vector<Polygons> &bottom = bottom_raw[color_idx]; ! bottom.empty() && ! bottom[layer_idx].empty())
                    if (ExPolygons bottom_ex = union_ex(bottom[layer_idx]); ! bottom_ex.empty()) {
                        // Clean up thin projections. They are not printable anyways.
                        bottom_ex = opening_ex(bottom_ex, stat.small_region_threshold);
                        if (! bottom_ex.empty()) {
                            append(triangles_by_color_bottom[color_idx][layer_idx], bottom_ex);
                            std::vector<size_t> shell_layers;
                            for (size_t last_idx = layer_idx + 1; last_idx < std::min(layer_idx + stat.bottom_penetration_layers, num_layers); ++last_idx)
                                shell_layers.emplace_back(last_idx);
                            project_to_shells(bottom_ex, layer_idx, shell_layers, stat, shell_triangles_by_color_bottom[color_idx][layer_idx]);
                        }
                    }
            });
        }
    });

    // Gather the shell projections per target layer, walking the source layers in order.
    std::vector<std::vector<ExPolygons>> shell_top_by_layer(num_facets_states, std::vector<ExPolygons>(num_layers));
    std::vector<std::vector<ExPolygons>> shell_bottom_by_layer(num_facets_states, std::vector<ExPolygons>(num_layers));
    for (size_t color_idx = 0; color_idx < num_facets_states; ++color_idx)
        for (size_t layer_idx = 0; layer_idx < num_layers; ++layer_idx) {
            for (auto &[target, projection] : shell_triangles_by_color_top[color_idx][layer_idx])
                append(shell_top_by_layer[color_idx][target], std::move(projection));
            for (auto &[target, projection] : shell_triangles_by_color_bottom[color_idx][layer_idx])
                append(shell_bottom_by_layer[color_idx][target], std::move(projection));
        }

    std::vector<std::vector<ExPolygons>> triangles_by_color_merged(num_facets_states);
    triangles_by_color_merged.assign(num_facets_states, std::vector<ExPolygons>(num_layers));
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&triangles_by_color_merged, &triangles_by_color_bottom, &triangles_by_color_top, &throw_on_cancel_callback,
                                                                  &shell_top_by_layer, &shell_bottom_by_layer](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
            throw_on_cancel_callback();
            // The per-colour unions below are independent of each other, so they run in parallel (a painted top or
            // bottom face puts all of its colours on one layer); whatever combines the colours stays in colour order.
            const auto merge_colour_union = [&](size_t color_idx) {
                auto &self = triangles_by_color_merged[color_idx][layer_idx];
                append(self, std::move(triangles_by_color_bottom[color_idx][layer_idx]));
                append(self, std::move(triangles_by_color_top[color_idx][layer_idx]));
                self = union_ex(self);
            };
            tbb::parallel_for(size_t(0), triangles_by_color_merged.size(), merge_colour_union);

            ExPolygons painted_exploys;
            for (size_t color_idx = 0; color_idx < triangles_by_color_merged.size(); ++color_idx)
                append(painted_exploys, triangles_by_color_merged[color_idx][layer_idx]);
            painted_exploys = union_ex(painted_exploys);

            //BBS: merge the top and bottom shell layers
            tbb::parallel_for(size_t(0), triangles_by_color_merged.size(), [&](size_t color_idx) {
                auto &self = triangles_by_color_merged[color_idx][layer_idx];

                auto top_area    = diff_ex(union_ex(shell_top_by_layer[color_idx][layer_idx]), painted_exploys);
                auto bottom_area = diff_ex(union_ex(shell_bottom_by_layer[color_idx][layer_idx]), painted_exploys);

                append(self, top_area);
                append(self, bottom_area);
                self = union_ex(self);
            });
            // Trim one region by the other if some of the regions overlap.
            ExPolygons painted_regions;
            for (size_t color_idx = 1; color_idx < triangles_by_color_merged.size(); ++color_idx) {
                triangles_by_color_merged[color_idx][layer_idx] = diff_ex(triangles_by_color_merged[color_idx][layer_idx], painted_regions);
                append(painted_regions, triangles_by_color_merged[color_idx][layer_idx]);
            }
            triangles_by_color_merged[0][layer_idx] = diff_ex(triangles_by_color_merged[0][layer_idx], painted_regions);
        }
    });
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - Segmentation of top and bottom layers in parallel - End";

    return triangles_by_color_merged;
}

// For every ColoredLine in lines_colored_out, assign the index of the polygon to which belongs and also the index of this line inside of the polygon.
static inline void init_polygon_indices(const MMU_Graph &graph, const std::vector<std::vector<ColoredLine>> &color_poly, std::vector<ColoredLine> &lines_colored_out)
{
    size_t poly_idx = 0;
    for (const std::vector<ColoredLine> &color_lines : color_poly) {
        size_t line_idx = 0;
        for (size_t color_line_idx = 0; color_line_idx < color_lines.size(); ++color_line_idx) {
            size_t from_idx                            = graph.get_global_index(poly_idx, line_idx);
            lines_colored_out[from_idx].poly_idx       = int(poly_idx);
            lines_colored_out[from_idx].local_line_idx = int(line_idx);
            ++line_idx;
        }
        ++poly_idx;
    }
}

static inline bool line_intersection_with_epsilon(const Line &line_to_extend, const Line &other, Point *intersection)
{
    Line extended_line = line_to_extend;
    extended_line.extend(15 * SCALED_EPSILON);
    return extended_line.intersection(other, intersection);
}

static inline void mark_processed(const voronoi_diagram<double>::const_edge_iterator &edge_iterator)
{
    edge_iterator->color(true);
    edge_iterator->twin()->color(true);
}

static inline bool is_point_closer_to_beginning_of_line(const Line &line, const Point &p)
{
    return (p - line.a).cast<double>().squaredNorm() < (p - line.b).cast<double>().squaredNorm();
}

static inline Line clip_finite_voronoi_edge(const Voronoi::VD::edge_type &edge, const BoundingBoxf &bbox)
{
    assert(edge.is_finite());
    Vec2d v0          = mk_vec2(edge.vertex0());
    Vec2d v1          = mk_vec2(edge.vertex1());
    bool  contains_v0 = bbox.contains(v0);
    bool  contains_v1 = bbox.contains(v1);
    if ((contains_v0 && contains_v1) || (!contains_v0 && !contains_v1)) return {mk_point(edge.vertex0()), mk_point(edge.vertex1())};

    Vec2d vector = (v1 - v0).normalized() * bbox.size().norm();
    if (!contains_v0)
        v0 = (v1 - vector);
    else
        v1 = (v0 + vector);

    return {v0.cast<coord_t>(), v1.cast<coord_t>()};
}

static inline bool has_same_color(const ColoredLine &cl1, const ColoredLine &cl2) { return cl1.color == cl2.color; }

static MMU_Graph build_graph(size_t layer_idx, const std::vector<std::vector<ColoredLine>> &color_poly)
{
    const Polygons color_poly_tmp = colored_points_to_polygon(color_poly);
    const Points   points         = to_points(color_poly_tmp);
    const Lines    lines          = to_lines(color_poly_tmp);

    // The algorithm adds edges to the graph that are between two different colors.
    // If a polygon is colored entirely with one color, we need to add at least one edge from that polygon artificially.
    // Adding this edge is necessary for cases where the expolygon has an outer contour colored whole with one color
    // and a hole colored with a different color. If an edge wasn't added to the graph,
    // the entire expolygon would be colored with single random color instead of two different.
    std::vector<bool> force_edge_adding(color_poly.size());

    // For each polygon, check if it is all colored with the same color. If it is, we need to force adding one edge to it.
    for (const std::vector<ColoredLine> &c_poly : color_poly) {
        bool force_edge = true;
        for (const ColoredLine &c_line : c_poly)
            if (c_line.color != c_poly.front().color) {
                force_edge = false;
                break;
            }
        force_edge_adding[&c_poly - &color_poly.front()] = force_edge;
    }

    ColoredLines       lines_colored = to_lines(color_poly);
    const ColoredLines colored_lines = lines_colored;

    Voronoi::VD vd;
    vd.construct_voronoi(colored_lines.begin(), colored_lines.end());
    // boost::polygon::construct_voronoi(lines_colored.begin(), lines_colored.end(), &vd);
    MMU_Graph graph;
    graph.nodes.reserve(points.size() + vd.vertices().size());
    for (const Point &point : points) graph.nodes.push_back({Vec2d(double(point.x()), double(point.y()))});

    graph.add_contours(color_poly);
    init_polygon_indices(graph, color_poly, lines_colored);

    assert(graph.nodes.size() == lines_colored.size());
    BoundingBox bbox = get_extents(color_poly_tmp);
    graph.append_voronoi_vertices(vd, color_poly_tmp, bbox);

    auto get_prev_contour_line = [&lines_colored, &color_poly, &graph](const voronoi_diagram<double>::const_edge_iterator &edge_it) -> ColoredLine {
        size_t contour_line_local_idx = lines_colored[edge_it->cell()->source_index()].local_line_idx;
        size_t contour_line_size      = color_poly[lines_colored[edge_it->cell()->source_index()].poly_idx].size();
        size_t contour_prev_idx       = graph.get_global_index(lines_colored[edge_it->cell()->source_index()].poly_idx,
                                                         (contour_line_local_idx > 0) ? contour_line_local_idx - 1 : contour_line_size - 1);
        return lines_colored[contour_prev_idx];
    };

    auto get_next_contour_line = [&lines_colored, &color_poly, &graph](const voronoi_diagram<double>::const_edge_iterator &edge_it) -> ColoredLine {
        size_t contour_line_local_idx = lines_colored[edge_it->cell()->source_index()].local_line_idx;
        size_t contour_line_size      = color_poly[lines_colored[edge_it->cell()->source_index()].poly_idx].size();
        size_t contour_next_idx       = graph.get_global_index(lines_colored[edge_it->cell()->source_index()].poly_idx, (contour_line_local_idx + 1) % contour_line_size);
        return lines_colored[contour_next_idx];
    };

    bbox.offset(scale_(10.));
    const BoundingBoxf bbox_clip(bbox.min.cast<double>(), bbox.max.cast<double>());
    const double       bbox_dim_max = double(std::max(bbox.size().x(), bbox.size().y()));

    // Make a copy of the input segments with the double type.
    std::vector<Voronoi::Internal::segment_type> segments;
    for (const Line &line : lines)
        segments.emplace_back(Voronoi::Internal::point_type(double(line.a(0)), double(line.a(1))), Voronoi::Internal::point_type(double(line.b(0)), double(line.b(1))));

    for (auto edge_it = vd.edges().begin(); edge_it != vd.edges().end(); ++edge_it) {
        // Skip second half-edge
        if (edge_it->cell()->source_index() > edge_it->twin()->cell()->source_index() || edge_it->color()) continue;

        if (edge_it->is_infinite() && (edge_it->vertex0() != nullptr || edge_it->vertex1() != nullptr)) {
            // Infinite edge is leading through a point on the counter, but there are no Voronoi vertices.
            // So we could fix this case by computing the intersection between the contour line and infinity edge.
            std::vector<Voronoi::Internal::point_type> samples;
            Voronoi::Internal::clip_infinite_edge(points, segments, *edge_it, bbox_dim_max, &samples);
            if (samples.empty()) continue;

            const Line         edge_line(mk_point(samples[0]), mk_point(samples[1]));
            const ColoredLine &contour_line = lines_colored[edge_it->cell()->source_index()];
            Point              contour_intersection;

            if (line_intersection_with_epsilon(contour_line.line, edge_line, &contour_intersection)) {
                const MMU_Graph::Arc &graph_arc = graph.get_border_arc(edge_it->cell()->source_index());
                const size_t          from_idx  = (edge_it->vertex1() != nullptr) ? edge_it->vertex1()->color() : edge_it->vertex0()->color();
                size_t                to_idx    = ((contour_line.line.a - contour_intersection).cast<double>().squaredNorm() <
                                 (contour_line.line.b - contour_intersection).cast<double>().squaredNorm()) ?
                                                      graph_arc.from_idx :
                                                      graph_arc.to_idx;
                if (from_idx != to_idx && from_idx < graph.nodes_count() && to_idx < graph.nodes_count()) {
                    graph.append_edge(from_idx, to_idx);
                    mark_processed(edge_it);
                }
            }
        } else if (edge_it->is_finite()) {
            // Both points are on contour, so skip them. In cases of duplicate Voronoi vertices, skip edges between the same two points.
            if (graph.is_edge_connecting_two_contour_vertices(edge_it) || (edge_it->vertex0()->color() == edge_it->vertex1()->color())) continue;

            const Line        edge_line         = clip_finite_voronoi_edge(*edge_it, bbox_clip);
            const Line        contour_line      = lines_colored[edge_it->cell()->source_index()].line;
            const ColoredLine colored_line      = lines_colored[edge_it->cell()->source_index()];
            const ColoredLine contour_line_prev = get_prev_contour_line(edge_it);
            const ColoredLine contour_line_next = get_next_contour_line(edge_it);

            if (edge_it->vertex0()->color() >= graph.nodes_count() || edge_it->vertex1()->color() >= graph.nodes_count()) {
                enum class Vertex { VERTEX0, VERTEX1 };
                auto append_edge_if_intersects_with_contour = [&graph, &lines_colored, &edge_line,
                                                               &contour_line](const voronoi_diagram<double>::const_edge_iterator &edge_iterator, const Vertex vertex) {
                    Point intersection;
                    Line  contour_line_twin = lines_colored[edge_iterator->twin()->cell()->source_index()].line;
                    if (line_intersection_with_epsilon(contour_line_twin, edge_line, &intersection)) {
                        const MMU_Graph::Arc &graph_arc = graph.get_border_arc(edge_iterator->twin()->cell()->source_index());
                        const size_t          to_idx_l  = is_point_closer_to_beginning_of_line(contour_line_twin, intersection) ? graph_arc.from_idx : graph_arc.to_idx;
                        graph.append_edge(vertex == Vertex::VERTEX0 ? edge_iterator->vertex0()->color() : edge_iterator->vertex1()->color(), to_idx_l);
                    } else if (line_intersection_with_epsilon(contour_line, edge_line, &intersection)) {
                        const MMU_Graph::Arc &graph_arc = graph.get_border_arc(edge_iterator->cell()->source_index());
                        const size_t          to_idx_l  = is_point_closer_to_beginning_of_line(contour_line, intersection) ? graph_arc.from_idx : graph_arc.to_idx;
                        graph.append_edge(vertex == Vertex::VERTEX0 ? edge_iterator->vertex0()->color() : edge_iterator->vertex1()->color(), to_idx_l);
                    }
                    mark_processed(edge_iterator);
                };

                if (edge_it->vertex0()->color() < graph.nodes_count() && !graph.is_vertex_on_contour(edge_it->vertex0()))
                    append_edge_if_intersects_with_contour(edge_it, Vertex::VERTEX0);

                if (edge_it->vertex1()->color() < graph.nodes_count() && !graph.is_vertex_on_contour(edge_it->vertex1()))
                    append_edge_if_intersects_with_contour(edge_it, Vertex::VERTEX1);
            } else if (graph.is_edge_attach_to_contour(edge_it)) {
                mark_processed(edge_it);
                // Skip edges witch connection two points on a contour
                if (graph.is_edge_connecting_two_contour_vertices(edge_it)) continue;

                const size_t from_idx = edge_it->vertex0()->color();
                const size_t to_idx   = edge_it->vertex1()->color();
                if (graph.is_vertex_on_contour(edge_it->vertex0())) {
                    if (is_point_closer_to_beginning_of_line(contour_line, edge_line.a)) {
                        if ((!has_same_color(contour_line_prev, colored_line) || force_edge_adding[colored_line.poly_idx]) &&
                            points_inside(contour_line_prev.line, contour_line, edge_line.b)) {
                            graph.append_edge(from_idx, to_idx);
                            force_edge_adding[colored_line.poly_idx] = false;
                        }
                    } else {
                        if ((!has_same_color(contour_line_next, colored_line) || force_edge_adding[colored_line.poly_idx]) &&
                            points_inside(contour_line, contour_line_next.line, edge_line.b)) {
                            graph.append_edge(from_idx, to_idx);
                            force_edge_adding[colored_line.poly_idx] = false;
                        }
                    }
                } else {
                    assert(graph.is_vertex_on_contour(edge_it->vertex1()));
                    if (is_point_closer_to_beginning_of_line(contour_line, edge_line.b)) {
                        if ((!has_same_color(contour_line_prev, colored_line) || force_edge_adding[colored_line.poly_idx]) &&
                            points_inside(contour_line_prev.line, contour_line, edge_line.a)) {
                            graph.append_edge(from_idx, to_idx);
                            force_edge_adding[colored_line.poly_idx] = false;
                        }
                    } else {
                        if ((!has_same_color(contour_line_next, colored_line) || force_edge_adding[colored_line.poly_idx]) &&
                            points_inside(contour_line, contour_line_next.line, edge_line.a)) {
                            graph.append_edge(from_idx, to_idx);
                            force_edge_adding[colored_line.poly_idx] = false;
                        }
                    }
                }
            } else if (Point intersection; line_intersection_with_epsilon(contour_line, edge_line, &intersection)) {
                mark_processed(edge_it);
                Vec2d real_v0_double = graph.nodes[edge_it->vertex0()->color()].point;
                Vec2d real_v1_double = graph.nodes[edge_it->vertex1()->color()].point;
                Point real_v0        = Point(coord_t(real_v0_double.x()), coord_t(real_v0_double.y()));
                Point real_v1        = Point(coord_t(real_v1_double.x()), coord_t(real_v1_double.y()));

                if (is_point_closer_to_beginning_of_line(contour_line, intersection)) {
                    Line first_part(intersection, real_v0);
                    Line second_part(intersection, real_v1);

                    if (!has_same_color(contour_line_prev, colored_line)) {
                        if (points_inside(contour_line_prev.line, contour_line, first_part.b))
                            graph.append_edge(edge_it->vertex0()->color(), graph.get_border_arc(edge_it->cell()->source_index()).from_idx);

                        if (points_inside(contour_line_prev.line, contour_line, second_part.b))
                            graph.append_edge(edge_it->vertex1()->color(), graph.get_border_arc(edge_it->cell()->source_index()).from_idx);
                    }
                } else {
                    const size_t int_point_idx    = graph.get_border_arc(edge_it->cell()->source_index()).to_idx;
                    const Vec2d  int_point_double = graph.nodes[int_point_idx].point;
                    const Point  int_point        = Point(coord_t(int_point_double.x()), coord_t(int_point_double.y()));

                    const Line first_part(int_point, real_v0);
                    const Line second_part(int_point, real_v1);

                    if (!has_same_color(contour_line_next, colored_line)) {
                        if (points_inside(contour_line, contour_line_next.line, first_part.b)) graph.append_edge(edge_it->vertex0()->color(), int_point_idx);

                        if (points_inside(contour_line, contour_line_next.line, second_part.b)) graph.append_edge(edge_it->vertex1()->color(), int_point_idx);
                    }
                }
            }
        }
    }

    for (auto edge_it = vd.edges().begin(); edge_it != vd.edges().end(); ++edge_it) {
        // Skip second half-edge and processed edges
        if (edge_it->cell()->source_index() > edge_it->twin()->cell()->source_index() || edge_it->color()) continue;

        if (edge_it->is_finite() && !bool(edge_it->color()) && edge_it->vertex0()->color() < graph.nodes_count() && edge_it->vertex1()->color() < graph.nodes_count()) {
            // Skip cases, when the edge is between two same vertices, which is in cases two near vertices were merged together.
            if (edge_it->vertex0()->color() == edge_it->vertex1()->color()) continue;

            size_t from_idx = edge_it->vertex0()->color();
            size_t to_idx   = edge_it->vertex1()->color();
            graph.append_edge(from_idx, to_idx);
        }
        mark_processed(edge_it);
    }

    graph.remove_nodes_with_one_arc();
    return graph;
}

static std::vector<std::vector<std::pair<size_t, size_t>>> get_all_segments(const std::vector<std::vector<ColoredLine>> &color_poly)
{
    std::vector<std::vector<std::pair<size_t, size_t>>> all_segments(color_poly.size());
    for (size_t poly_idx = 0; poly_idx < color_poly.size(); ++poly_idx) {
        const std::vector<ColoredLine> &c_polygon = color_poly[poly_idx];
        all_segments[poly_idx]                    = get_segments(c_polygon);
    }
    return all_segments;
}

static inline double compute_edge_length(const MMU_Graph &graph, const size_t start_idx, const size_t &start_arc_idx)
{
    assert(start_arc_idx < graph.arcs.size());
    std::vector<bool> used_arcs(graph.arcs.size(), false);

    used_arcs[start_arc_idx]                = true;
    const MMU_Graph::Arc *arc               = &graph.arcs[start_arc_idx];
    size_t                idx               = start_idx;
    double                line_total_length = (graph.nodes[arc->to_idx].point - graph.nodes[idx].point).norm();
    while (graph.nodes[arc->to_idx].arc_idxs.size() == 2) {
        bool found = false;
        for (const size_t &arc_idx : graph.nodes[arc->to_idx].arc_idxs) {
            if (const MMU_Graph::Arc &arc_n = graph.arcs[arc_idx]; arc_n.type == MMU_Graph::ARC_TYPE::NON_BORDER && !used_arcs[arc_idx] && arc_n.to_idx != idx) {
                Linef first_line(graph.nodes[idx].point, graph.nodes[arc->to_idx].point);
                Linef second_line(graph.nodes[arc->to_idx].point, graph.nodes[arc_n.to_idx].point);

                Vec2d  first_line_vec    = (first_line.a - first_line.b);
                Vec2d  second_line_vec   = (second_line.b - second_line.a);
                Vec2d  first_line_vec_n  = first_line_vec.normalized();
                Vec2d  second_line_vec_n = second_line_vec.normalized();
                double angle             = ::acos(std::clamp(first_line_vec_n.dot(second_line_vec_n), -1.0, 1.0));
                if (Slic3r::cross2(first_line_vec_n, second_line_vec_n) < 0.0) angle = 2.0 * (double) PI - angle;

                if (std::abs(angle - PI) >= (PI / 12)) continue;

                idx = arc->to_idx;
                arc = &arc_n;

                line_total_length += (graph.nodes[arc->to_idx].point - graph.nodes[idx].point).norm();
                used_arcs[arc_idx] = true;
                found              = true;
                break;
            }
        }
        if (!found) break;
    }

    return line_total_length;
}

static void remove_multiple_edges_in_vertices(MMU_Graph &graph, const std::vector<std::vector<ColoredLine>> &color_poly)
{
    std::vector<std::vector<std::pair<size_t, size_t>>> colored_segments = get_all_segments(color_poly);
    for (const std::vector<std::pair<size_t, size_t>> &colored_segment_p : colored_segments) {
        size_t poly_idx = &colored_segment_p - &colored_segments.front();
        for (const std::pair<size_t, size_t> &colored_segment : colored_segment_p) {
            size_t first_idx  = graph.get_global_index(poly_idx, colored_segment.first);
            size_t second_idx = graph.get_global_index(poly_idx, (colored_segment.second + 1) % graph.polygon_sizes[poly_idx]);
            Linef  seg_line(graph.nodes[first_idx].point, graph.nodes[second_idx].point);

            if (graph.nodes[first_idx].arc_idxs.size() >= 3) {
                std::vector<std::pair<MMU_Graph::Arc *, double>> arc_to_check;
                for (const size_t &arc_idx : graph.nodes[first_idx].arc_idxs) {
                    MMU_Graph::Arc &n_arc = graph.arcs[arc_idx];
                    if (n_arc.type == MMU_Graph::ARC_TYPE::NON_BORDER) {
                        double total_len = compute_edge_length(graph, first_idx, arc_idx);
                        arc_to_check.emplace_back(&n_arc, total_len);
                    }
                }
                std::sort(arc_to_check.begin(), arc_to_check.end(),
                          [](std::pair<MMU_Graph::Arc *, double> &l, std::pair<MMU_Graph::Arc *, double> &r) -> bool { return l.second > r.second; });

                while (arc_to_check.size() > 1) {
                    graph.remove_edge(first_idx, arc_to_check.back().first->to_idx);
                    arc_to_check.pop_back();
                }
            }
        }
    }
}


namespace {
// Finds the islands (layer ExPolygons) a region piece overlaps. A top or bottom region is projected from the neighbouring
// layers and may reach past the island it belongs to, or over several islands.
class IslandLocator
{
public:
    explicit IslandLocator(const ExPolygons &islands) : m_islands(islands)
    {
        m_bboxes.reserve(islands.size());
        for (const ExPolygon &island : islands) {
            m_bboxes.emplace_back(get_extents(island));
            m_extent.merge(m_bboxes.back());
        }
        if (!m_extent.defined)
            return;
        const Point size = m_extent.size();
        m_cell_w = std::max<coord_t>(1, size.x() / GRID + 1);
        m_cell_h = std::max<coord_t>(1, size.y() / GRID + 1);
        m_grid.assign(GRID * GRID, {});
        for (size_t i = 0; i < m_bboxes.size(); ++i)
            for_cells(m_bboxes[i], [&](int cell) { m_grid[cell].emplace_back(i); });
    }

    void find(const ExPolygon &piece, std::vector<size_t> &out) const
    {
        out.clear();
        const BoundingBox bbox = get_extents(piece);
        if (!m_extent.defined || !m_extent.overlap(bbox))
            return;
        for_cells(bbox, [&](int cell) {
            for (size_t i : m_grid[cell])
                if (m_bboxes[i].overlap(bbox))
                    out.emplace_back(i);
        });
        sort_remove_duplicates(out);
        if (out.size() > 1)
            out.erase(std::remove_if(out.begin(), out.end(), [&](size_t i) {
                const BoundingBox common(m_bboxes[i].min.cwiseMax(bbox.min), m_bboxes[i].max.cwiseMin(bbox.max));
                return intersection(ClipperUtils::clip_clipper_polygons_with_subject_bbox(piece, common.inflated(SCALED_EPSILON)),
                                    ClipperUtils::clip_clipper_polygons_with_subject_bbox(m_islands[i], common.inflated(SCALED_EPSILON))).empty();
            }), out.end());
    }

private:
    static constexpr int GRID = 64;
    template<typename Fn> void for_cells(const BoundingBox &bb, Fn &&fn) const
    {
        const int x0 = std::clamp(int((bb.min.x() - m_extent.min.x()) / m_cell_w), 0, GRID - 1), x1 = std::clamp(int((bb.max.x() - m_extent.min.x()) / m_cell_w), 0, GRID - 1);
        const int y0 = std::clamp(int((bb.min.y() - m_extent.min.y()) / m_cell_h), 0, GRID - 1), y1 = std::clamp(int((bb.max.y() - m_extent.min.y()) / m_cell_h), 0, GRID - 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                fn(y * GRID + x);
    }

    const ExPolygons                &m_islands;
    std::vector<BoundingBox>         m_bboxes;
    BoundingBox                      m_extent;
    coord_t                          m_cell_w = 1, m_cell_h = 1;
    std::vector<std::vector<size_t>> m_grid;
};
} // namespace

static std::vector<std::vector<ExPolygons>> merge_segmented_layers(const std::vector<ExPolygons>              &input_expolygons,
                                                                   const std::vector<std::vector<ExPolygons>> &segmented_regions,
                                                                   std::vector<std::vector<ExPolygons>>      &&top_and_bottom_layers,
                                                                   const size_t                                num_facets_states,
                                                                   const std::function<void()>                &throw_on_cancel_callback)
{
    const size_t                         num_layers = segmented_regions.size();
    std::vector<std::vector<ExPolygons>> segmented_regions_merged(num_layers);
    segmented_regions_merged.assign(num_layers, std::vector<ExPolygons>(num_facets_states - 1));
    assert(!top_and_bottom_layers.size() || num_facets_states == top_and_bottom_layers.size());

    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - Merging segmented layers in parallel - Begin";
    // Every region of a layer is merged together with the regions of the islands it overlaps, and the islands are further
    // apart than the dimple removal below reaches, so this gives the same result as merging the layer at once. On a layer
    // cut through a fine relief every region shares thousands of hole contours with every other, and Clipper, splitting
    // and re-linking one huge polygon over and over, took anything up to half an hour for a layer; per island each operation
    // stays the size of the island, and the islands run in parallel.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx) {
            assert(segmented_regions[layer_idx].size() == num_facets_states);
            throw_on_cancel_callback();
            // Group the islands joined by a region overlapping several of them; the last group takes the regions lying
            // outside every island.
            const ExPolygons   &islands = input_expolygons[layer_idx];
            const IslandLocator locator(islands);
            std::vector<size_t> parent(islands.size() + 1);
            std::iota(parent.begin(), parent.end(), 0);
            const auto root = [&parent](size_t i) {
                while (parent[i] != i)
                    i = parent[i] = parent[parent[i]];
                return i;
            };
            // Islands of every piece: side regions of colours 1.., then top/bottom regions of colours 0..
            std::vector<const ExPolygon *> pieces;
            for (size_t extruder_id = 1; extruder_id < num_facets_states; ++extruder_id)
                for (const ExPolygon &piece : segmented_regions[layer_idx][extruder_id])
                    pieces.emplace_back(&piece);
            if (!top_and_bottom_layers.empty())
                for (size_t color_idx = 0; color_idx < num_facets_states; ++color_idx)
                    for (const ExPolygon &piece : top_and_bottom_layers[color_idx][layer_idx])
                        pieces.emplace_back(&piece);
            std::vector<std::vector<size_t>> overlapped(pieces.size());
            tbb::parallel_for(size_t(0), pieces.size(), [&](size_t i) { locator.find(*pieces[i], overlapped[i]); });
            std::vector<size_t> piece_island(pieces.size());
            for (size_t i = 0; i < pieces.size(); ++i) {
                piece_island[i] = overlapped[i].empty() ? islands.size() : overlapped[i].front();
                for (size_t island : overlapped[i])
                    parent[root(island)] = root(piece_island[i]);
            }
            std::vector<size_t> bucket_of(parent.size(), size_t(-1));
            size_t              num_buckets = 0;
            for (size_t i = 0; i < parent.size(); ++i)
                if (size_t &b = bucket_of[root(i)]; b == size_t(-1))
                    b = num_buckets++;

            // [bucket][colour]
            std::vector<std::vector<ExPolygons>> sides(num_buckets, std::vector<ExPolygons>(num_facets_states));
            std::vector<std::vector<ExPolygons>> tops(num_buckets, std::vector<ExPolygons>(num_facets_states));
            size_t                               piece_idx = 0;
            for (size_t extruder_id = 1; extruder_id < num_facets_states; ++extruder_id)
                for (const ExPolygon &piece : segmented_regions[layer_idx][extruder_id])
                    sides[bucket_of[root(piece_island[piece_idx++])]][extruder_id].emplace_back(piece);
            if (!top_and_bottom_layers.empty())
                for (size_t color_idx = 0; color_idx < num_facets_states; ++color_idx)
                    for (const ExPolygon &piece : top_and_bottom_layers[color_idx][layer_idx])
                        tops[bucket_of[root(piece_island[piece_idx++])]][color_idx].emplace_back(piece);

            // Side regions minus the top/bottom regions of every colour.
            std::vector<std::vector<ExPolygons>> merged(num_buckets, std::vector<ExPolygons>(num_facets_states));
            tbb::parallel_for(size_t(0), num_buckets, [&](size_t bucket) {
                Polygons tops_all;
                for (const ExPolygons &t : tops[bucket])
                    polygons_append(tops_all, t);
                for (size_t extruder_id = 1; extruder_id < num_facets_states; ++extruder_id)
                    if (!sides[bucket][extruder_id].empty())
                        merged[bucket][extruder_id] = tops_all.empty() ? std::move(sides[bucket][extruder_id]) :
                                                                         diff_ex_by_piece(sides[bucket][extruder_id], tops_all);
            });

            // Then this colour's top/bottom regions, with the dimples removed (#7235) when the layer has side regions left.
            for (size_t extruder_id = 1; extruder_id < num_facets_states; ++extruder_id) {
                if (top_and_bottom_layers.empty() || top_and_bottom_layers[extruder_id][layer_idx].empty()) {
                    for (size_t bucket = 0; bucket < num_buckets; ++bucket)
                        append(segmented_regions_merged[layer_idx][extruder_id - 1], std::move(merged[bucket][extruder_id]));
                    continue;
                }
                bool was_top_and_bottom_empty = true;
                for (size_t bucket = 0; bucket < num_buckets && was_top_and_bottom_empty; ++bucket)
                    was_top_and_bottom_empty = merged[bucket][extruder_id].empty();
                tbb::parallel_for(size_t(0), num_buckets, [&](size_t bucket) {
                    ExPolygons &region = merged[bucket][extruder_id];
                    append(region, tops[bucket][extruder_id]);
                    if (!was_top_and_bottom_empty && !region.empty())
                        region = offset2_ex(union_ex(region), float(SCALED_EPSILON), -float(SCALED_EPSILON));
                });
                for (size_t bucket = 0; bucket < num_buckets; ++bucket)
                    append(segmented_regions_merged[layer_idx][extruder_id - 1], std::move(merged[bucket][extruder_id]));
            }
        }
    }); // end of parallel_for
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - Merging segmented layers in parallel - End";

    return segmented_regions_merged;
}

#ifdef MM_SEGMENTATION_DEBUG_REGIONS
static void export_regions_to_svg(const std::string &path, const std::vector<ExPolygons> &regions, const ExPolygons &lslices)
{
    const std::vector<std::string> colors       = {"blue", "cyan", "red", "orange", "magenta", "pink", "purple", "yellow"};
    coordf_t                       stroke_width = scale_(0.05);
    BoundingBox                    bbox         = get_extents(lslices);
    bbox.offset(scale_(1.));
    ::Slic3r::SVG svg(path.c_str(), bbox);

    svg.draw_outline(lslices, "green", "lime", stroke_width);
    for (const ExPolygons &by_extruder : regions) {
        size_t extrude_idx = &by_extruder - &regions.front();
        if (extrude_idx < int(colors.size()))
            svg.draw(by_extruder, colors[extrude_idx]);
        else
            svg.draw(by_extruder, "black");
    }
}
#endif // MM_SEGMENTATION_DEBUG_REGIONS

#ifdef MM_SEGMENTATION_DEBUG_INPUT
void export_processed_input_expolygons_to_svg(const std::string &path, const LayerRegionPtrs &regions, const ExPolygons &processed_input_expolygons)
{
    coordf_t    stroke_width = scale_(0.05);
    BoundingBox bbox         = get_extents(regions);
    bbox.merge(get_extents(processed_input_expolygons));
    bbox.offset(scale_(1.));
    ::Slic3r::SVG svg(path.c_str(), bbox);

    for (LayerRegion *region : regions)
        for (const Surface &surface : region->slices.surfaces)
            svg.draw_outline(surface, "blue", "cyan", stroke_width);

    svg.draw_outline(processed_input_expolygons, "red", "pink", stroke_width);
}
#endif // MM_SEGMENTATION_DEBUG_INPUT

#ifdef MM_SEGMENTATION_DEBUG_PAINTED_LINES
static void export_painted_lines_to_svg(const std::string &path, const std::vector<std::vector<PaintedLine>> &all_painted_lines, const ExPolygons &lslices)
{
    const std::vector<std::string> colors       = {"blue", "cyan", "red", "orange", "magenta", "pink", "purple", "yellow"};
    coordf_t                       stroke_width = scale_(0.05);
    BoundingBox                    bbox         = get_extents(lslices);
    bbox.offset(scale_(1.));
    ::Slic3r::SVG svg(path.c_str(), bbox);

    for (const Line &line : to_lines(lslices))
        svg.draw(line, "green", stroke_width);

    for (const std::vector<PaintedLine> &painted_lines : all_painted_lines)
        for (const PaintedLine &painted_line : painted_lines)
            svg.draw(painted_line.projected_line, painted_line.color < int(colors.size()) ? colors[painted_line.color] : "black", stroke_width);
}
#endif // MM_SEGMENTATION_DEBUG_PAINTED_LINES

#ifdef MM_SEGMENTATION_DEBUG_COLORIZED_POLYGONS
static void export_colorized_polygons_to_svg(const std::string &path, const std::vector<ColoredLines> &colorized_polygons, const ExPolygons &lslices)
{
    const std::vector<std::string> colors       = {"blue", "cyan", "red", "orange", "magenta", "pink", "purple", "green", "yellow"};
    coordf_t                       stroke_width = scale_(0.05);
    BoundingBox                    bbox         = get_extents(lslices);
    bbox.offset(scale_(1.));
    ::Slic3r::SVG svg(path.c_str(), bbox);

    for (const ColoredLines &colorized_polygon : colorized_polygons)
        for (const ColoredLine &colorized_line : colorized_polygon)
            svg.draw(colorized_line.line, colorized_line.color < int(colors.size())? colors[colorized_line.color] : "black", stroke_width);
}
#endif // MM_SEGMENTATION_DEBUG_COLORIZED_POLYGONS

// Check if all ColoredLine representing a single layer uses the same color.
static bool has_layer_only_one_color(const std::vector<ColoredLines> &colored_polygons)
{
    assert(!colored_polygons.empty());
    assert(!colored_polygons.front().empty());
    int first_line_color = colored_polygons.front().front().color;
    for (const ColoredLines &colored_polygon : colored_polygons)
        for (const ColoredLine &colored_line : colored_polygon)
            if (first_line_color != colored_line.color)
                return false;

    return true;
}

// Merges the slices of a layer and removes the defects that break the Voronoi diagrams of the segmentation.
static ExPolygons segmentation_input_expolygons(const ExPolygons &slices)
{
    ExPolygons ex_polygons;
    for (const ExPolygon &expolygon : slices)
        Slic3r::append(ex_polygons, offset_ex(expolygon, float(10 * SCALED_EPSILON)));
    // All expolygons are expanded by SCALED_EPSILON, merged, and then shrunk again by SCALED_EPSILON
    // to ensure that very close polygons will be merged.
    ex_polygons = union_ex(ex_polygons);
    // Remove all expolygons and holes with an area less than 0.1mm^2
    remove_small_and_small_holes(ex_polygons, Slic3r::sqr(scale_(0.1f)));
    // Occasionally, some input polygons contained self-intersections that caused problems with Voronoi diagrams
    // and consequently with the extraction of colored segments by function extract_colored_segments.
    // Calling simplify_polygons removes these self-intersections.
    // Also, occasionally input polygons contained several points very close together (distance between points is 1 or so).
    // Such close points sometimes caused that the Voronoi diagram has self-intersecting edges around these vertices.
    // This consequently leads to issues with the extraction of colored segments by function extract_colored_segments.
    // Calling expolygons_simplify fixed these issues.
    return remove_duplicates(expolygons_simplify(offset_ex(ex_polygons, -10.f * float(SCALED_EPSILON)), 5 * SCALED_EPSILON), scaled<coord_t>(0.01), PI/6);
}

// Splits each layer by the state of the nearest painted part of its contour, after projecting the painted facets of painted_volumes onto the contours.
static std::vector<std::vector<ExPolygons>> segment_layers_by_painted_contours(const PrintObject                                               &print_object,
                                                                               const std::vector<ExPolygons>                                   &input_expolygons,
                                                                               const std::vector<BoundingBox>                                  &layer_bboxes,
                                                                               const std::vector<const ModelVolume *>                          &painted_volumes,
                                                                               const std::function<ModelVolumeFacetsInfo(const ModelVolume &)> &extract_facets_info,
                                                                               const size_t                                                     num_facets_states,
                                                                               std::vector<LayerPaintCoverage>                                 *coverage_out,
                                                                               const int                                                        base_filament_override,
                                                                               const std::function<void()>                                     &throw_on_cancel_callback)
{
    const size_t                          num_layers = input_expolygons.size();
    std::vector<std::vector<ExPolygons>>  segmented_regions(num_layers, std::vector<ExPolygons>(num_facets_states));
    std::vector<std::vector<PaintedLine>> painted_lines(num_layers);
    std::array<std::mutex, 64>            painted_lines_mutex;
    std::vector<EdgeGrid::Grid>           edge_grids(num_layers);
    const ConstLayerPtrsAdaptor           layers = print_object.layers();
    assert(layers.size() == num_layers);
    if (coverage_out != nullptr)
        coverage_out->assign(num_layers, LayerPaintCoverage{});

#ifdef MM_SEGMENTATION_DEBUG
    static int iRun = 0;
#endif // MM_SEGMENTATION_DEBUG

    for (size_t layer_idx = 0; layer_idx < num_layers; ++layer_idx) {
        throw_on_cancel_callback();
        BoundingBox bbox = layer_bboxes[layer_idx];
        // Projected triangles could, in rare cases (as in GH issue #7299), belongs to polygons printed in the previous or the next layer.
        // Let's merge the bounding box of the current layer with bounding boxes of the previous and the next layer to ensure that
        // every projected triangle will be inside the resulting bounding box.
        if (layer_idx > 1) bbox.merge(layer_bboxes[layer_idx - 1]);
        if (layer_idx < num_layers - 1) bbox.merge(layer_bboxes[layer_idx + 1]);
        // Projected triangles may slightly exceed the input polygons.
        bbox.offset(20 * SCALED_EPSILON);
        edge_grids[layer_idx].set_bbox(bbox);
        edge_grids[layer_idx].create(input_expolygons[layer_idx], coord_t(scale_(10.)));
    }

    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - Projection of painted triangles - Begin";
    // The layers were sliced in this frame (belt rotation, remap and Z lift included), and it already centers the object.
    const Transform3d object_trafo = print_object.trafo_sliced();
    for (const ModelVolume *mv : painted_volumes) {
        const ModelVolumeFacetsInfo facets_info = extract_facets_info(*mv);
        tbb::parallel_for(tbb::blocked_range<size_t>(1, num_facets_states), [&mv, &object_trafo, &facets_info, &layers, &edge_grids, &painted_lines, &painted_lines_mutex, &input_expolygons, &throw_on_cancel_callback](const tbb::blocked_range<size_t> &range) {
            for (size_t extruder_idx = range.begin(); extruder_idx < range.end(); ++extruder_idx) {
                throw_on_cancel_callback();
                const indexed_triangle_set custom_facets = facets_info.facets_annotation.get_facets(*mv, EnforcerBlockerType(extruder_idx));
                if (custom_facets.indices.empty())
                    continue;

                const Transform3f tr = (object_trafo * mv->get_matrix()).cast<float>();
                tbb::parallel_for(tbb::blocked_range<size_t>(0, custom_facets.indices.size()), [&tr, &custom_facets, &layers, &edge_grids, &input_expolygons, &painted_lines, &painted_lines_mutex, &extruder_idx](const tbb::blocked_range<size_t> &range) {
                    for (size_t facet_idx = range.begin(); facet_idx < range.end(); ++facet_idx) {
                        float min_z = std::numeric_limits<float>::max();
                        float max_z = std::numeric_limits<float>::lowest();

                        std::array<Vec3f, 3> facet;
                        for (int p_idx = 0; p_idx < 3; ++p_idx) {
                            facet[p_idx] = tr * custom_facets.vertices[custom_facets.indices[facet_idx](p_idx)];
                            max_z        = std::max(max_z, facet[p_idx].z());
                            min_z        = std::min(min_z, facet[p_idx].z());
                        }

                        if (is_equal(min_z, max_z))
                            continue;

                        // Sort the vertices by z-axis for simplification of projected_facet on slices
                        std::sort(facet.begin(), facet.end(), [](const Vec3f &p1, const Vec3f &p2) { return p1.z() < p2.z(); });

                        // Find lowest slice not below the triangle.
                        auto first_layer = std::upper_bound(layers.begin(), layers.end(), float(min_z - EPSILON),
                                                            [](float z, const Layer *l1) { return z < l1->slice_z; });
                        auto last_layer  = std::upper_bound(layers.begin(), layers.end(), float(max_z + EPSILON),
                                                           [](float z, const Layer *l1) { return z < l1->slice_z; });
                        --last_layer;

                        for (auto layer_it = first_layer; layer_it != (last_layer + 1); ++layer_it) {
                            const Layer *layer     = *layer_it;
                            size_t       layer_idx = layer_it - layers.begin();
                            if (input_expolygons[layer_idx].empty() || is_less(layer->slice_z, facet[0].z()) || is_less(facet[2].z(), layer->slice_z))
                                continue;

                            // https://kandepet.com/3d-printing-slicing-3d-objects/
                            float t            = (float(layer->slice_z) - facet[0].z()) / (facet[2].z() - facet[0].z());
                            Vec3f line_start_f = facet[0] + t * (facet[2] - facet[0]);
                            Vec3f line_end_f;

                            // BBS: When one side of a triangle coincides with the slice_z.
                            if ((is_equal(facet[0].z(), facet[1].z()) && is_equal(facet[1].z(), layer->slice_z))
                                || (is_equal(facet[1].z(), facet[2].z()) && is_equal(facet[1].z(), layer->slice_z))) {
                                line_end_f = facet[1];
                            }
                            else if (facet[1].z() > layer->slice_z) {
                                // [P0, P2] and [P0, P1]
                                float t1   = (float(layer->slice_z) - facet[0].z()) / (facet[1].z() - facet[0].z());
                                line_end_f = facet[0] + t1 * (facet[1] - facet[0]);
                            } else {
                                // [P0, P2] and [P1, P2]
                                float t2   = (float(layer->slice_z) - facet[1].z()) / (facet[2].z() - facet[1].z());
                                line_end_f = facet[1] + t2 * (facet[2] - facet[1]);
                            }

                            Line line_to_test(Point(scale_(line_start_f.x()), scale_(line_start_f.y())),
                                              Point(scale_(line_end_f.x()), scale_(line_end_f.y())));

                            // BoundingBoxes for EdgeGrids are computed from printable regions. It is possible that the painted line (line_to_test) could
                            // be outside EdgeGrid's BoundingBox, for example, when the negative volume is used on the painted area (GH #7618).
                            // To ensure that the painted line is always inside EdgeGrid's BoundingBox, it is clipped by EdgeGrid's BoundingBox in cases
                            // when any of the endpoints of the line are outside the EdgeGrid's BoundingBox.
                            BoundingBox edge_grid_bbox = edge_grids[layer_idx].bbox();
                            edge_grid_bbox.offset(10 * scale_(EPSILON));
                            if (!edge_grid_bbox.contains(line_to_test.a) || !edge_grid_bbox.contains(line_to_test.b)) {
                                // If the painted line (line_to_test) is entirely outside EdgeGrid's BoundingBox, skip this painted line.
                                if (!edge_grid_bbox.overlap(BoundingBox(Points{line_to_test.a, line_to_test.b})) ||
                                    !line_to_test.clip_with_bbox(edge_grid_bbox))
                                    continue;
                            }

                            size_t mutex_idx = layer_idx & 0x3F;
                            assert(mutex_idx < painted_lines_mutex.size());

                            PaintedLineVisitor visitor(edge_grids[layer_idx], painted_lines[layer_idx], painted_lines_mutex[mutex_idx], 16);
                            visitor.line_to_test = line_to_test;
                            visitor.color        = int(extruder_idx);
                            edge_grids[layer_idx].visit_cells_intersecting_line(line_to_test.a, line_to_test.b, visitor);
                        }
                    }
                }); // end of parallel_for
            }
        }); // end of parallel_for
    }
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - projection of painted triangles - end";
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - painted layers count: "
                             << std::count_if(painted_lines.begin(), painted_lines.end(), [](const std::vector<PaintedLine> &pl) { return !pl.empty(); });

    const int valid_base_override = (base_filament_override > 0 && base_filament_override < int(num_facets_states)) ? base_filament_override : 0;

    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - layers segmentation in parallel - begin";
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&edge_grids, &input_expolygons, &painted_lines, &segmented_regions, &layers, coverage_out, valid_base_override, &num_facets_states, &throw_on_cancel_callback](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx) {
            throw_on_cancel_callback();
            if (painted_lines[layer_idx].empty()) {
                if (coverage_out != nullptr) {
                    LayerPaintCoverage &cov     = (*coverage_out)[layer_idx];
                    const ExPolygons   &islands = input_expolygons[layer_idx];
                    if (valid_base_override == 0) {
                        cov.island_has_surface_body.assign(islands.size(), 1);
                        cov.base_regions_before_cut = islands;
                    } else {
                        cov.island_has_surface_body.assign(islands.size(), 0);
                        int uniform_base_filament = -1;
                        for (const LayerRegion *lr : layers[layer_idx]->regions()) {
                            if (lr->slices.empty())
                                continue;
                            const int fid = lr->region().config().outer_wall_filament_id.value;
                            if (uniform_base_filament == -1)
                                uniform_base_filament = fid;
                            else if (uniform_base_filament != fid)
                                uniform_base_filament = 0;
                        }
                        ExPolygons  base_override_polys;
                        BoundingBox base_override_bb;
                        if (uniform_base_filament == 0) {
                            for (const LayerRegion *lr : layers[layer_idx]->regions()) {
                                if (lr->slices.empty() || lr->region().config().outer_wall_filament_id.value != valid_base_override)
                                    continue;
                                for (const Surface &s : lr->slices.surfaces) {
                                    base_override_polys.push_back(s.expolygon);
                                    base_override_bb.merge(get_extents(s.expolygon));
                                }
                            }
                        }
                        for (size_t island_idx = 0; island_idx < islands.size(); ++island_idx) {
                            if (uniform_base_filament == valid_base_override) {
                                cov.island_has_surface_body[island_idx] = 1;
                                cov.base_regions_before_cut.push_back(islands[island_idx]);
                            } else if (uniform_base_filament == 0) {
                                const ExPolygons  island_vec{islands[island_idx]};
                                const BoundingBox ibb = get_extents(islands[island_idx]);
                                ExPolygons base_part = (!base_override_polys.empty() && base_override_bb.overlap(ibb)) ?
                                                           intersection_ex(island_vec, base_override_polys) :
                                                           ExPolygons{};
                                if (!base_part.empty()) {
                                    cov.island_has_surface_body[island_idx] = 1;
                                    ExPolygons non_base_part = diff_ex(island_vec, base_part);
                                    append(cov.base_regions_before_cut, std::move(base_part));
                                    if (!non_base_part.empty()) {
                                        cov.unpainted_is_non_base = true;
                                        append(segmented_regions[layer_idx][0], std::move(non_base_part));
                                    }
                                } else {
                                    cov.unpainted_is_non_base = true;
                                    segmented_regions[layer_idx][0].push_back(islands[island_idx]);
                                }
                            } else {
                                cov.unpainted_is_non_base = true;
                                segmented_regions[layer_idx][0].push_back(islands[island_idx]);
                            }
                        }
                    }
                }
                continue;
            }
            if (!painted_lines[layer_idx].empty()) {
#ifdef MM_SEGMENTATION_DEBUG_PAINTED_LINES
                export_painted_lines_to_svg(debug_out_path("0-mm-painted-lines-%d-%d.svg", layer_idx, iRun), {painted_lines[layer_idx]}, input_expolygons[layer_idx]);
#endif // MM_SEGMENTATION_DEBUG_PAINTED_LINES

                std::vector<std::vector<PaintedLine>> post_processed_painted_lines = post_process_painted_lines(edge_grids[layer_idx].contours(), std::move(painted_lines[layer_idx]));

#ifdef MM_SEGMENTATION_DEBUG_PAINTED_LINES
                export_painted_lines_to_svg(debug_out_path("1-mm-painted-lines-post-processed-%d-%d.svg", layer_idx, iRun), post_processed_painted_lines, input_expolygons[layer_idx]);
#endif // MM_SEGMENTATION_DEBUG_PAINTED_LINES

                std::vector<ColoredLines> color_poly = colorize_contours(edge_grids[layer_idx].contours(), post_processed_painted_lines);

#ifdef MM_SEGMENTATION_DEBUG_COLORIZED_POLYGONS
                export_colorized_polygons_to_svg(debug_out_path("2-mm-colorized_polygons-%d-%d.svg", layer_idx, iRun), color_poly, input_expolygons[layer_idx]);
#endif // MM_SEGMENTATION_DEBUG_COLORIZED_POLYGONS

                assert(!color_poly.empty());
                assert(!color_poly.front().empty());
                // Each island (an ExPolygon with its holes) is segmented on its own. Any point of an island is closer to
                // that island's contours than to any other island's - the way out crosses its own boundary first - so its
                // Voronoi cells, and with them its colour regions, depend on nothing else. A layer cut through a fine relief
                // has thousands of islands, and one Voronoi diagram over all of them degenerated into overlapping regions
                // that every boolean afterwards had to untangle. Per island the diagrams stay small and the islands run in
                // parallel; an island in a single colour needs no diagram at all.
                const ExPolygons                      &islands = input_expolygons[layer_idx];
                std::vector<std::pair<size_t, size_t>> island_contours(islands.size()); // [first, last) into color_poly
                {
                    // The same order EdgeGrid::Grid::create() lists the contours in, and so colorize_contours().
                    size_t idx = 0;
                    for (size_t island_idx = 0; island_idx < islands.size(); ++island_idx) {
                        const size_t first = idx;
                        if (!islands[island_idx].contour.empty())
                            ++idx;
                        for (const Polygon &hole : islands[island_idx].holes)
                            if (!hole.empty())
                                ++idx;
                        island_contours[island_idx] = {first, idx};
                    }
                    assert(idx == color_poly.size());
                }
                // Precompute base filament(s) on this layer when tracking per-island surface body exposure.
                struct RegionOwnership {
                    int         fid;
                    BoundingBox bbox;
                    ExPolygons  polys;
                };
                std::vector<RegionOwnership> region_ownership;
                int                          uniform_base_filament = -1;
                if (coverage_out != nullptr) {
                    (*coverage_out)[layer_idx].island_has_surface_body.assign(islands.size(), 0);
                    for (const LayerRegion *lr : layers[layer_idx]->regions()) {
                        if (lr->slices.empty())
                            continue;
                        const int fid = lr->region().config().outer_wall_filament_id.value;
                        if (uniform_base_filament == -1)
                            uniform_base_filament = fid;
                        else if (uniform_base_filament != fid)
                            uniform_base_filament = 0; // Multiple base filaments present on this layer.
                    }
                    if (uniform_base_filament == 0) {
                        for (const LayerRegion *lr : layers[layer_idx]->regions()) {
                            if (lr->slices.empty())
                                continue;
                            const int fid = lr->region().config().outer_wall_filament_id.value;
                            auto      it  = std::find_if(region_ownership.begin(), region_ownership.end(), [fid](const RegionOwnership &ro) { return ro.fid == fid; });
                            if (it == region_ownership.end()) {
                                region_ownership.push_back({fid, BoundingBox{}, ExPolygons{}});
                                it = std::prev(region_ownership.end());
                            }
                            for (const Surface &s : lr->slices.surfaces) {
                                it->polys.push_back(s.expolygon);
                                it->bbox.merge(get_extents(s.expolygon));
                            }
                        }
                    }
                }

                std::vector<std::vector<ExPolygons>> island_regions(islands.size());
                std::vector<ExPolygons>              island_base_regions(coverage_out != nullptr ? islands.size() : 0);
                std::vector<uint8_t>                 island_unpainted_non_base(coverage_out != nullptr ? islands.size() : 0, 0);
                tbb::parallel_for(size_t(0), islands.size(), [&](size_t island_idx) {
                    const auto [first, last] = island_contours[island_idx];
                    if (first == last)
                        return;
                    const std::vector<ColoredLines> island_poly(color_poly.begin() + first, color_poly.begin() + last);
                    std::vector<ExPolygons>        &regions = island_regions[island_idx];
                    if (has_layer_only_one_color(island_poly)) {
                        regions.assign(num_facets_states, ExPolygons());
                        regions[size_t(island_poly.front().front().color)].emplace_back(islands[island_idx]);
                    } else {
                        MMU_Graph graph = build_graph(layer_idx, island_poly);
                        remove_multiple_edges_in_vertices(graph, island_poly);
                        graph.remove_nodes_with_one_arc();
                        regions = extract_colored_segments(graph, num_facets_states);
                        // The faces of one colour tile it without overlapping; merged here, where an island is small,
                        // every later boolean gets a few regions instead of thousands of faces sharing their edges. An
                        // island with many holes keeps its faces: merged, each colour would be one region with thousands
                        // of holes, and subtracting from that is far slower than from the faces one at a time.
                        if (island_poly.size() <= 64)
                            for (ExPolygons &faces : regions)
                                if (faces.size() > 1)
                                    faces = union_ex(faces);
                    }

                    if (coverage_out != nullptr) {
                        if (uniform_base_filament != 0) {
                            const bool default_matches_base = (valid_base_override == 0) || (uniform_base_filament == valid_base_override);
                            auto is_body_color = [valid_base_override, default_matches_base, uniform_base_filament](const int color) {
                                if (valid_base_override > 0)
                                    return color == valid_base_override || (color == 0 && default_matches_base);
                                return color == 0 || (uniform_base_filament > 0 && color == uniform_base_filament);
                            };
                            bool has_body_on_surface = false;
                            for (const ColoredLines &clines : island_poly) {
                                for (const ColoredLine &cl : clines) {
                                    if (is_body_color(cl.color)) {
                                        has_body_on_surface = true;
                                        break;
                                    }
                                }
                                if (has_body_on_surface)
                                    break;
                            }
                            (*coverage_out)[layer_idx].island_has_surface_body[island_idx] = has_body_on_surface ? 1 : 0;
                            if (valid_base_override > 0 && !default_matches_base && !regions[0].empty())
                                island_unpainted_non_base[island_idx] = 1;
                            for (size_t color_idx = 0; color_idx < regions.size(); ++color_idx)
                                if (!regions[color_idx].empty() && is_body_color(int(color_idx)))
                                    append(island_base_regions[island_idx], regions[color_idx]);
                        } else {
                            // Multi-filament layer: intersect with each LayerRegion's actual surfaces so a filament
                            // is treated as body color only where it overlaps a LayerRegion owned by that filament.
                            auto find_owner = [&region_ownership](const int fid) -> const RegionOwnership * {
                                for (const RegionOwnership &ro : region_ownership)
                                    if (ro.fid == fid)
                                        return &ro;
                                return nullptr;
                            };
                            bool has_body_on_surface = false;
                            if (valid_base_override == 0) {
                                if (!regions[0].empty()) {
                                    has_body_on_surface = true;
                                    append(island_base_regions[island_idx], regions[0]);
                                }
                                for (size_t color_idx = 1; color_idx < regions.size(); ++color_idx) {
                                    if (regions[color_idx].empty())
                                        continue;
                                    const RegionOwnership *ro = find_owner(int(color_idx));
                                    if (ro == nullptr || !ro->bbox.overlap(get_extents(regions[color_idx])))
                                        continue;
                                    ExPolygons owned = intersection_ex(regions[color_idx], ro->polys);
                                    if (!owned.empty()) {
                                        has_body_on_surface = true;
                                        append(island_base_regions[island_idx], std::move(owned));
                                    }
                                }
                            } else {
                                if (size_t(valid_base_override) < regions.size() && !regions[size_t(valid_base_override)].empty()) {
                                    has_body_on_surface = true;
                                    append(island_base_regions[island_idx], regions[size_t(valid_base_override)]);
                                }
                                if (!regions[0].empty()) {
                                    const RegionOwnership *ro = find_owner(valid_base_override);
                                    ExPolygons owned = (ro != nullptr && ro->bbox.overlap(get_extents(regions[0]))) ?
                                                           intersection_ex(regions[0], ro->polys) :
                                                           ExPolygons{};
                                    if (!owned.empty()) {
                                        has_body_on_surface = true;
                                        ExPolygons non_base_unpainted = diff_ex(regions[0], owned);
                                        append(island_base_regions[island_idx], std::move(owned));
                                        if (!non_base_unpainted.empty()) {
                                            island_unpainted_non_base[island_idx] = 1;
                                            regions[0] = std::move(non_base_unpainted);
                                        } else {
                                            regions[0].clear();
                                        }
                                    } else {
                                        island_unpainted_non_base[island_idx] = 1;
                                    }
                                }
                            }
                            (*coverage_out)[layer_idx].island_has_surface_body[island_idx] = has_body_on_surface ? 1 : 0;
                        }
                    }
                });
                if (coverage_out != nullptr) {
                    for (ExPolygons &base_ex : island_base_regions)
                        append((*coverage_out)[layer_idx].base_regions_before_cut, std::move(base_ex));
                    for (uint8_t flag : island_unpainted_non_base)
                        if (flag != 0) {
                            (*coverage_out)[layer_idx].unpainted_is_non_base = true;
                            break;
                        }
                }
                for (std::vector<ExPolygons> &regions : island_regions)
                    for (size_t color_idx = 0; color_idx < regions.size(); ++color_idx)
                        append(segmented_regions[layer_idx][color_idx], std::move(regions[color_idx]));

#ifdef MM_SEGMENTATION_DEBUG_REGIONS
                export_regions_to_svg(debug_out_path("3-mm-regions-sides-%d-%d.svg", layer_idx, iRun), segmented_regions[layer_idx], input_expolygons[layer_idx]);
#endif // MM_SEGMENTATION_DEBUG_REGIONS
            }
        }
    }); // end of parallel_for
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - layers segmentation in parallel - end";

#ifdef MM_SEGMENTATION_DEBUG
    ++iRun;
#endif // MM_SEGMENTATION_DEBUG

    return segmented_regions;
}

std::vector<std::vector<ExPolygons>> segmentation_by_painting(const PrintObject                                               &print_object,
                                                              const std::function<ModelVolumeFacetsInfo(const ModelVolume &)> &extract_facets_info,
                                                              const size_t                                                     num_facets_states,
                                                              const SegmentationDepthParams                                   &depth_params,
                                                              const bool                                                       segmentation_interlocking_beam,
                                                              const IncludeTopAndBottomLayers                                  include_top_and_bottom_layers,
                                                              const std::function<void()>                                     &throw_on_cancel_callback)
{
    const size_t                          num_layers    = print_object.layers().size();
    const ConstLayerPtrsAdaptor           layers = print_object.layers();
    std::vector<ExPolygons>               input_expolygons(num_layers);

    throw_on_cancel_callback();

#ifdef MM_SEGMENTATION_DEBUG
    static int iRun = 0;
#endif // MM_SEGMENTATION_DEBUG

    // Merge all regions and remove small holes
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - Slices preprocessing in parallel - Begin";
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&layers, &input_expolygons, &throw_on_cancel_callback](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx) {
            throw_on_cancel_callback();
            ExPolygons slices;
            for (LayerRegion *region : layers[layer_idx]->regions())
                for (const Surface &surface : region->slices.surfaces)
                    slices.push_back(surface.expolygon);
            input_expolygons[layer_idx] = segmentation_input_expolygons(slices);

#ifdef MM_SEGMENTATION_DEBUG_INPUT
            export_processed_input_expolygons_to_svg(debug_out_path("mm-input-%d-%d.svg", layer_idx, iRun), layers[layer_idx]->regions(), input_expolygons[layer_idx]);
#endif // MM_SEGMENTATION_DEBUG_INPUT
        }
    }); // end of parallel_for
    BOOST_LOG_TRIVIAL(debug) << "Print object segmentation - Slices preprocessing in parallel - End";

    std::vector<BoundingBox> layer_bboxes(num_layers);
    for (size_t layer_idx = 0; layer_idx < num_layers; ++layer_idx) {
        throw_on_cancel_callback();
        layer_bboxes[layer_idx] = get_extents(layers[layer_idx]->regions());
        layer_bboxes[layer_idx].merge(get_extents(input_expolygons[layer_idx]));
    }

    const bool use_depth_percent = !segmentation_interlocking_beam && depth_params.depth_percent < 100.f;
    std::vector<LayerPaintCoverage> paint_coverage;

    std::vector<const ModelVolume *> model_parts;
    for (const ModelVolume *mv : print_object.model_object()->volumes)
        if (mv->is_model_part())
            model_parts.push_back(mv);
    std::vector<std::vector<ExPolygons>> segmented_regions = segment_layers_by_painted_contours(
        print_object, input_expolygons, layer_bboxes, model_parts,
        extract_facets_info, num_facets_states, use_depth_percent ? &paint_coverage : nullptr,
        use_depth_percent ? depth_params.base_filament : 0, throw_on_cancel_callback);
    throw_on_cancel_callback();

    // The first index is extruder number (includes default extruder), and the second one is layer number.
    // Compute top/bottom penetration regions before depth-percent smoothing so same-color step ledges
    // shield adjacent narrower walls from false pinching.
    std::vector<std::vector<ExPolygons>> top_and_bottom_layers;
    if (include_top_and_bottom_layers == IncludeTopAndBottomLayers::Yes) {
        top_and_bottom_layers = segmentation_top_and_bottom_layers(print_object, input_expolygons, extract_facets_info, num_facets_states, throw_on_cancel_callback);
        throw_on_cancel_callback();
    }

    if (use_depth_percent) {
        cut_segmented_layers_by_depth_percent(print_object, input_expolygons, paint_coverage,
                                              top_and_bottom_layers.empty() ? nullptr : &top_and_bottom_layers,
                                              segmented_regions, depth_params, throw_on_cancel_callback);
        throw_on_cancel_callback();
    } else if ((depth_params.max_width > 0.f || depth_params.interlocking_depth > 0.f) && !segmentation_interlocking_beam) {
        cut_segmented_layers(input_expolygons, segmented_regions, float(scale_(depth_params.max_width)), float(scale_(depth_params.interlocking_depth)), throw_on_cancel_callback);
        throw_on_cancel_callback();
    }

    if (use_depth_percent && depth_params.smooth_transition && !top_and_bottom_layers.empty()) {
        smooth_top_bottom_penetration_bevels(print_object, input_expolygons, top_and_bottom_layers, segmented_regions, depth_params, throw_on_cancel_callback);
        throw_on_cancel_callback();
    }

    std::vector<std::vector<ExPolygons>> segmented_regions_merged = merge_segmented_layers(input_expolygons, segmented_regions, std::move(top_and_bottom_layers), num_facets_states, throw_on_cancel_callback);
    throw_on_cancel_callback();

#ifdef MM_SEGMENTATION_DEBUG_REGIONS
    for (size_t layer_idx = 0; layer_idx < print_object.layers().size(); ++layer_idx)
        export_regions_to_svg(debug_out_path("4-mm-regions-merged-%d-%d.svg", layer_idx, iRun), segmented_regions_merged[layer_idx], input_expolygons[layer_idx]);
#endif // MM_SEGMENTATION_DEBUG_REGIONS

#ifdef MM_SEGMENTATION_DEBUG
    ++iRun;
#endif // MM_SEGMENTATION_DEBUG

    return segmented_regions_merged;
}

// Returns multi-material segmentation based on painting in multi-material segmentation gizmo
std::vector<std::vector<ExPolygons>> multi_material_segmentation_by_painting(const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback) {
    // apply_mm_segmentation() reads one entry per filament_diameter, and filament_colour can be shorter.
    const size_t num_facets_states = print_object.print()->config().filament_diameter.size() + 1;
    const PrintObjectConfig &cfg   = print_object.config();
    const SegmentationDepthParams depth_params{
        float(cfg.mmu_segmented_region_max_width.value),
        float(cfg.mmu_segmented_region_interlocking_depth.value),
        float(cfg.mmu_segmented_region_depth_percent.value),
        cfg.mmu_segmented_region_min_walls.value,
        cfg.mmu_segmented_region_smooth_transition.value,
        cfg.mmu_segmented_region_base_filament.value
    };
    const bool interlocking_beam = cfg.interlocking_beam.value;

    const auto extract_facets_info = [](const ModelVolume &mv) -> ModelVolumeFacetsInfo {
        return {mv.mmu_segmentation_facets, mv.is_mm_painted(), false};
    };

    return segmentation_by_painting(print_object, extract_facets_info, num_facets_states, depth_params, interlocking_beam, IncludeTopAndBottomLayers::Yes, throw_on_cancel_callback);
}

// Returns fuzzy skin segmentation based on painting in fuzzy skin segmentation gizmo
std::vector<std::vector<ExPolygons>> fuzzy_skin_segmentation_by_painting(const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback) {
    const size_t num_facets_states = 2; // Unpainted facets and facets painted with fuzzy skin.

    const auto extract_facets_info = [](const ModelVolume &mv) -> ModelVolumeFacetsInfo {
        return {mv.fuzzy_skin_facets, mv.is_fuzzy_skin_painted(), false};
    };

    // Because we apply fuzzy skin just on external perimeters, we limit the depth of fuzzy skin
    // by the maximal extrusion width of external perimeters.
    float max_external_perimeter_width = 0.;
    for (size_t region_idx = 0; region_idx < print_object.num_printing_regions(); ++region_idx) {
        const PrintRegion &region = print_object.printing_region(region_idx);
        max_external_perimeter_width = std::max<float>(max_external_perimeter_width, region.flow(print_object, frExternalPerimeter, print_object.config().layer_height).width());
    }

    const SegmentationDepthParams depth_params{max_external_perimeter_width, 0.f, 100.f, 2, false, 0};
    return segmentation_by_painting(print_object, extract_facets_info, num_facets_states, depth_params, false, IncludeTopAndBottomLayers::No, throw_on_cancel_callback);
}

// Projects the painted top / bottom surfaces of a painted modifier down / up through its slices.
// A depth of 0 reaches as deep as the top / bottom shells. The color penetration layers apply to color painting only.
static std::vector<ExPolygons> painted_modifier_top_and_bottom(const PrintObject             &print_object,
                                                               const ModelVolume             &painted_modifier,
                                                               const std::vector<ExPolygons> &input_expolygons,
                                                               const std::function<void()>   &throw_on_cancel_callback)
{
    const size_t            num_layers = input_expolygons.size();
    std::vector<ExPolygons> out(num_layers);
    const indexed_triangle_set painted = painted_modifier.painted_modifier_facets.get_facets_strict(painted_modifier, EnforcerBlockerType::ENFORCER);
    if (painted.indices.empty())
        return out;

    const float depth = painted_modifier.painted_modifier_depth;
    int max_top_layers = 0, max_bottom_layers = 0;
    for (size_t i = 0; i < print_object.num_printing_regions(); ++ i) {
        const PrintRegionConfig &config = print_object.printing_region(i).config();
        max_top_layers    = std::max(max_top_layers, config.top_shell_layers.value);
        max_bottom_layers = std::max(max_bottom_layers, config.bottom_shell_layers.value);
    }

    const std::vector<float> zs = zs_from_layers(print_object.layers());
    std::vector<Polygons>    top_raw, bottom_raw;
    slice_mesh_slabs(painted, zs, print_object.trafo_sliced() * painted_modifier.get_matrix(), &top_raw, &bottom_raw, nullptr, throw_on_cancel_callback);

    // Projections of each source layer, keyed by the layer they land on, gathered after the parallel loop.
    std::vector<std::vector<std::pair<size_t, ExPolygons>>> projections(num_layers);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
            throw_on_cancel_callback();
            auto project = [&](Polygons &raw, const Polygons &occluding, bool down) {
                remove_small(raw, Slic3r::sqr(scale_(0.1f)));
                // A surface covered by the next layer in its direction is not a top / bottom surface.
                ExPolygons surface = diff_ex(raw, occluding);
                if (surface.empty())
                    return;
                ExPolygons column = input_expolygons[layer_idx];
                for (int target = int(layer_idx), step = 0; target >= 0 && target < int(num_layers); target += down ? -1 : 1, ++ step) {
                    if (depth > 0.f ? std::abs(zs[target] - zs[layer_idx]) >= depth : step > 0 && step >= (down ? max_top_layers : max_bottom_layers))
                        break;
                    column = intersection_ex(column, input_expolygons[target]);
                    ExPolygons projection = intersection_ex(surface, column);
                    if (projection.empty())
                        break;
                    projections[layer_idx].emplace_back(size_t(target), std::move(projection));
                }
            };
            if (! top_raw.empty() && ! top_raw[layer_idx].empty())
                project(top_raw[layer_idx], layer_idx + 1 < num_layers ? to_polygons(input_expolygons[layer_idx + 1]) : Polygons(), true);
            if (! bottom_raw.empty() && ! bottom_raw[layer_idx].empty())
                project(bottom_raw[layer_idx], layer_idx > 0 ? to_polygons(input_expolygons[layer_idx - 1]) : Polygons(), false);
        }
    });

    for (std::vector<std::pair<size_t, ExPolygons>> &layer_projections : projections)
        for (auto &[target, projection] : layer_projections)
            append(out[target], std::move(projection));
    return out;
}

std::vector<ExPolygons> painted_modifier_segmentation(const PrintObject             &print_object,
                                                      const ModelVolume             &painted_modifier,
                                                      const std::vector<ExPolygons> &slices,
                                                      const std::function<void()>   &throw_on_cancel_callback)
{
    assert(painted_modifier.is_painted_modifier());
    const size_t num_layers = slices.size();
    assert(num_layers == print_object.layers().size());
    if (painted_modifier.painted_modifier_facets.empty())
        return std::vector<ExPolygons>(num_layers);

    std::vector<ExPolygons> input_expolygons(num_layers);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
            throw_on_cancel_callback();
            input_expolygons[layer_idx] = segmentation_input_expolygons(slices[layer_idx]);
        }
    });
    std::vector<BoundingBox> layer_bboxes(num_layers);
    for (size_t layer_idx = 0; layer_idx < num_layers; ++ layer_idx) {
        layer_bboxes[layer_idx] = get_extents(slices[layer_idx]);
        layer_bboxes[layer_idx].merge(get_extents(input_expolygons[layer_idx]));
    }

    const auto extract_facets_info = [](const ModelVolume &mv) -> ModelVolumeFacetsInfo {
        return {mv.painted_modifier_facets, true, false};
    };
    std::vector<std::vector<ExPolygons>> segmented = segment_layers_by_painted_contours(print_object, input_expolygons, layer_bboxes, {&painted_modifier},
                                                                                       extract_facets_info, 2, nullptr, 0, throw_on_cancel_callback);
    if (painted_modifier.painted_modifier_depth > 0.f)
        cut_segmented_layers(input_expolygons, segmented, float(scale_(painted_modifier.painted_modifier_depth)), 0.f, throw_on_cancel_callback);

    std::vector<ExPolygons> out = painted_modifier_top_and_bottom(print_object, painted_modifier, input_expolygons, throw_on_cancel_callback);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
            append(out[layer_idx], std::move(segmented[layer_idx][1]));
            out[layer_idx] = union_ex(out[layer_idx]);
        }
    });
    return out;
}

} // namespace Slic3r
