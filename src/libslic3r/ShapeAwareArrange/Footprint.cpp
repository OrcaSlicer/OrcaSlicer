// Stage 0 of shape-aware arrangement: conservative true silhouettes of model instances.

#include "libslic3r/Arrange.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <boost/container_hash/hash.hpp>
#include <boost/functional/hash.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <tbb/parallel_for.h>
#include <vector>

namespace Slic3r { namespace arrangement {

namespace {

constexpr size_t MAX_CONTOUR_POINTS = 256;

// Projects one part; a part reaching below the bed is cut at Z = 0 when its mesh is closed, since
// only what is above the bed is printed. An open mesh may not cut cleanly, so it is projected whole.
Polygons project_part(const ArrangeFootprintSource::Part &part, const std::function<void()> &throw_on_cancel)
{
    const indexed_triangle_set &its = part.mesh->its;
    float                        zmin = std::numeric_limits<float>::max();
    for (const stl_vertex &v : its.vertices)
        zmin = std::min(zmin, float((part.trafo * v.cast<double>()).z()));
    if (zmin < 0.f && its_num_open_edges(its) == 0) {
        indexed_triangle_set moved = its;
        its_transform(moved, part.trafo, true);
        indexed_triangle_set upper;
        cut_mesh(moved, 0.f, &upper, nullptr, true);
        if (!upper.indices.empty())
            return project_mesh(upper, Transform3d::Identity(), throw_on_cancel);
        return {};
    }
    return project_mesh(its, part.trafo, throw_on_cancel);
}

ExPolygons project_source(const ArrangeFootprintSource &source, const std::function<void()> &throw_on_cancel)
{
    const std::function<void()> cancel = throw_on_cancel ? throw_on_cancel : []() {};
    Polygons                    all;
    for (const ArrangeFootprintSource::Part &part : source.parts)
        if (part.mesh && !part.mesh->its.indices.empty())
            append(all, project_part(part, cancel));
    ExPolygons shape = union_ex(all);
    if (source.close_holes) {
        for (ExPolygon &e : shape)
            e.holes.clear();
        shape = union_ex(shape);
    }
    return shape;
}

size_t largest_ring(const ExPolygons &shape)
{
    size_t n = 0;
    for (const ExPolygon &e : shape) {
        n = std::max(n, e.contour.size());
        for (const Polygon &h : e.holes)
            n = std::max(n, h.size());
    }
    return n;
}

// Douglas-Peucker alone may cut into a shape, so the shape is grown by the tolerance first: no point
// of the grown outline is nearer than the tolerance to the shape, and simplifying moves the outline
// by at most the tolerance. The tolerance doubles, up to a millimetre, until every contour and hole
// has at most 256 points and the result still holds the whole shape; past that the convex hull does,
// simplified the same way, and past that the bounding box.
ExPolygons conservative_simplify(const ExPolygons &shape)
{
    if (shape.empty())
        return shape;
    for (double tol = scaled(0.025); tol <= scaled(1.) * 1.0001; tol *= 2.) {
        const ExPolygons grown      = offset_ex(shape, float(tol), jtMiter, 2.);
        ExPolygons       simplified = expolygons_simplify(grown, tol);
        if (simplified.empty())
            simplified = grown;
        if (largest_ring(simplified) <= MAX_CONTOUR_POINTS && diff_ex(shape, simplified).empty())
            return simplified;
    }
    const Polygon hull = Geometry::convex_hull(shape);
    if (shape.size() == 1 && shape.front().holes.empty() && shape.front().contour.size() == hull.size())
        return ExPolygons{ExPolygon(get_extents(shape).polygon())};
    return conservative_simplify(ExPolygons{ExPolygon(hull)});
}

size_t source_key(const ArrangeFootprintSource &source)
{
    size_t seed = 0;
    boost::hash_combine(seed, source.close_holes);
    for (const ArrangeFootprintSource::Part &part : source.parts) {
        boost::hash_combine(seed, reinterpret_cast<uintptr_t>(part.mesh.get()));
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                boost::hash_combine(seed, part.trafo(r, c));
    }
    return seed;
}

bool same_source(const ArrangeFootprintSource &a, const ArrangeFootprintSource &b)
{
    if (a.close_holes != b.close_holes || a.parts.size() != b.parts.size())
        return false;
    for (size_t i = 0; i < a.parts.size(); ++i)
        if (a.parts[i].mesh != b.parts[i].mesh || !a.parts[i].trafo.isApprox(b.parts[i].trafo, 0.))
            return false;
    return true;
}

struct CanceledBuild
{};

} // namespace

std::shared_ptr<const ArrangeFootprintSource> capture_footprint_source(const ModelInstance &instance, const DynamicPrintConfig &config)
{
    auto source = std::make_shared<ArrangeFootprintSource>();
    // The frame of ModelInstance::get_arrange_polygon(): no XY offset, no Z rotation.
    Vec3d rotation = instance.get_rotation();
    rotation.z()   = 0.;
    Geometry::Transformation t(instance.get_transformation());
    t.set_offset(instance.get_offset().z() * Vec3d::UnitZ());
    t.set_rotation(rotation);
    ModelObject *object = instance.get_object();
    for (const ModelVolume *v : object->volumes)
        if (v->is_model_part())
            source->parts.push_back({v->mesh_ptr(), t.get_matrix() * v->get_matrix()});
    const auto *mode    = object->get_config_value<ConfigOptionEnum<SlicingMode>>(config, "slicing_mode");
    source->close_holes = mode != nullptr && mode->value == SlicingMode::CloseHoles;
    return source;
}

std::shared_ptr<const ArrangeFootprint> build_footprint(const ArrangeFootprintSource &source, const std::function<void()> &throw_on_cancel)
{
    auto fp   = std::make_shared<ArrangeFootprint>();
    fp->shape = conservative_simplify(project_source(source, throw_on_cancel));
    fp->key   = source_key(source);
    return fp;
}

bool build_footprints(ArrangePolygons &items, const std::function<bool()> &stop)
{
    // One footprint per distinct source.
    std::vector<std::shared_ptr<const ArrangeFootprintSource>> unique;
    std::vector<size_t>                                        slot(items.size(), size_t(-1));
    std::multimap<size_t, size_t>                              by_key;
    for (size_t i = 0; i < items.size(); ++i) {
        const auto &src = items[i].footprint_source;
        if (!src || items[i].footprint)
            continue;
        const size_t key = source_key(*src);
        size_t       hit = size_t(-1);
        for (auto [it, end] = by_key.equal_range(key); it != end; ++it)
            if (same_source(*unique[it->second], *src))
                hit = it->second;
        if (hit == size_t(-1)) {
            hit = unique.size();
            unique.push_back(src);
            by_key.emplace(key, hit);
        }
        slot[i] = hit;
    }

    std::vector<std::shared_ptr<const ArrangeFootprint>> built(unique.size());
    const std::function<void()> cancel = [&stop]() {
        if (stop && stop())
            throw CanceledBuild();
    };
    try {
        tbb::parallel_for(size_t(0), unique.size(), [&](size_t k) { built[k] = build_footprint(*unique[k], cancel); });
    } catch (const CanceledBuild &) {
        return false;
    }
    for (size_t i = 0; i < items.size(); ++i)
        if (slot[i] != size_t(-1))
            items[i].footprint = built[slot[i]];
    return true;
}

ExPolygons object_silhouette(const ModelObject &object, const Transform3d &trafo, bool close_holes)
{
    ArrangeFootprintSource source;
    source.close_holes = close_holes;
    for (const ModelVolume *v : object.volumes)
        if (v->is_model_part())
            source.parts.push_back({v->mesh_ptr(), trafo * v->get_matrix()});
    return project_source(source, {});
}

}} // namespace Slic3r::arrangement
