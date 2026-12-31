#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <Eigen/Core>
#include <Eigen/Geometry>
#include "libslic3r/CAD/TopoRemap.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <boost/log/trivial.hpp>
#include <atomic>
#include <exception>
#include <functional>
#include <cstdint>
#include <cereal/details/helpers.hpp>
#include <BRepAdaptor_Surface.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <mutex>
#include <BOPAlgo_Options.hxx>
#include <OSD_Parallel.hxx>
#include <OSD_ThreadPool.hxx>
#include <list>
#include <unordered_map>
#include <chrono>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <algorithm>
#include <sstream>
#include <cereal/archives/binary.hpp>
#include <string>
#include <vector>
#include <utility>
#include "libslic3r/Color.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include <cstdlib>
#include <ratio>
#include "libslic3r/CAD/CadFeatureFields.hpp"

namespace Slic3r {

// Compound of all body shapes (1 body => that body verbatim, so single-body display and
// global face/edge ids are byte-identical to the pre-multi-body behaviour).
static TopoDS_Shape compound_of(const std::vector<CadBody>& bodies)
{
    if (bodies.size() == 1) return bodies[0].shape;
    TopoDS_Compound comp;
    BRep_Builder bld;
    bld.MakeCompound(comp);
    for (const CadBody& b : bodies)
        if (!b.shape.IsNull()) bld.Add(comp, b.shape);
    return comp;
}

// Tessellate every body separately and concatenate into one mesh, recording per-triangle
// (body index, face id WITHIN that body). Single-body => byte-identical to tessellate(body).
static TriangleMesh tessellate_bodies(const std::vector<CadBody>& bodies,
                                      std::vector<int>& tri_face, std::vector<int>& tri_body,
                                      std::vector<TriangleMesh>& body_meshes,
                                      double lin, double ang)
{
    tri_face.clear();
    tri_body.clear();
    body_meshes.clear();
    indexed_triangle_set merged;
    for (int bi = 0; bi < int(bodies.size()); ++bi) {
        std::vector<int> tf;
        // The deflection is a fixed 0.003 mm so a small part reads as smooth as an imported one, but on a 200 mm body with a thread that
        // meant minutes of meshing (65 s measured). It is floored at a fraction of the body's size: 0.02 % of it is invisible on screen.
        Bnd_Box bb; BRepBndLib::Add(bodies[bi].shape, bb);
        const double diag = bb.IsVoid() ? 0.0 : std::sqrt(bb.SquareExtent());
        TriangleMesh bm = SketchEngine::tessellate(bodies[bi].shape, tf, std::max(lin, diag * 2e-4), ang);
        const indexed_triangle_set& its = bm.its;
        const int voff = int(merged.vertices.size());
        for (const auto& v : its.vertices) merged.vertices.push_back(v);
        for (const auto& t : its.indices)
            merged.indices.emplace_back(t[0] + voff, t[1] + voff, t[2] + voff);
        for (int fid : tf) { tri_face.push_back(fid); tri_body.push_back(bi); }
        body_meshes.push_back(std::move(bm));   // per-body mesh kept for distinct GLVolume colors
    }
    return TriangleMesh(merged);
}

// The next CadFeature::uid. One count for the whole process, so that a copy of a document (a card's preview, the history
// before a feature) never hands its new features a number the document it was copied from gives one of its own.
static uint64_t next_feature_uid()
{
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

void CadDocument::replay_feature(size_t fi, std::vector<CadBody>& built)
{
    CadFeature& f = features[fi];
    if (!f.enabled) return;
    if (f.type == CadFeatureType::Sketch) return; // consumed by an extrude
    if (f.type == CadFeatureType::Helix)  return; // consumed by Sweep as a path
    if (f.type == CadFeatureType::Sketch3D) {     // no solid, but a curve that cannot be built is an Error now,
        std::string e3;                           // not a surprise when a Sweep later reads it
        if (build_sketch3d_wire(f, e3).IsNull()) throw std::runtime_error(e3);
        return;
    }
    if (f.type == CadFeatureType::SmRule)  return; // rule only
    if (f.type == CadFeatureType::Plane)   return; // datum: no solid, derived on demand
    if (f.type == CadFeatureType::Axis)    return; // datum axis
    if (f.type == CadFeatureType::CoordSys) return; // datum coordinate system
    settle_body_refs(f, built, true);
    m_pending_warnings.clear();
    // What this feature hands on to a body it makes or changes: itself and, where it names a body without sketching on
    // it (union, mirror, copy, split), what built that body.
    std::vector<int>          built_by{int(fi)};
    std::vector<TopoDS_Shape> before;
    for (const CadBody& b : built)
        before.push_back(b.shape);
    if (f.sketch_ref < 0 && !built.empty())
        for (const int ref : {f.target_body, f.bool_tool_body}) {
            const CadBody& from = built[ref >= 0 && ref < int(built.size()) ? size_t(ref) : built.size() - 1];   // pick_body's rule
            built_by.insert(built_by.end(), from.built_by.begin(), from.built_by.end());
        }
    if (f.type == CadFeatureType::Project) { apply_project(built, f, fi); }
    else                                   { route_feature(built, f); }
    for (const std::string& w : m_pending_warnings) feature_warnings.emplace_back(int(fi), w);
    m_pending_warnings.clear();
    // Record which feature made each body. "Still unset?" is the whole rule, and it is
    // sufficient because of an invariant worth stating: NO feature ever replaces a whole
    // CadBody. Every in-place op writes only `.shape` (boolean, cut, mirror-fuse,
    // transform, dress-up — checked, all 8 sites), so an existing body keeps the stamp it
    // was born with; a consumed body is erased outright, taking its stamp with it; and
    // the only bodies still at -1 here are the ones THIS feature just pushed. That also
    // means a feature type added later needs no change here, as long as it keeps to the
    // same invariant.
    for (CadBody& b : built) {
        if (b.source_feature < 0)
            b.source_feature = int(fi);
        if (std::any_of(before.begin(), before.end(), [&b](const TopoDS_Shape& was) { return was.IsSame(b.shape); }))
            continue;
        b.built_by.insert(b.built_by.end(), built_by.begin(), built_by.end());
        std::sort(b.built_by.begin(), b.built_by.end());
        b.built_by.erase(std::unique(b.built_by.begin(), b.built_by.end()), b.built_by.end());
    }
}

// ---- replay cache ------------------------------------------------------------------------------------------------
struct CadDocument::ReplayCache {
    struct Entry { std::vector<CadBody> built; CadFeature after; std::vector<std::string> warnings; };
    std::mutex mu;
    std::unordered_map<uint64_t, Entry> map;
    std::list<uint64_t> lru;   // front = most recent
    static constexpr size_t kMax = 512;
    bool get(uint64_t k, Entry& out) {
        std::lock_guard<std::mutex> g(mu);
        auto it = map.find(k);
        if (it == map.end()) return false;
        lru.remove(k); lru.push_front(k);
        out = it->second;
        return true;
    }
    void put(uint64_t k, Entry e) {
        std::lock_guard<std::mutex> g(mu);
        if (map.emplace(k, std::move(e)).second) lru.push_front(k);
        while (map.size() > kMax) { map.erase(lru.back()); lru.pop_back(); }
    }
};


// Features that never touch the body list: replayed every time (cheap) but not worth a cache entry.
static bool replay_is_trivial(const CadFeature& f)
{
    return !f.enabled || f.type == CadFeatureType::Sketch || f.type == CadFeatureType::Helix || f.type == CadFeatureType::Sketch3D
        || f.type == CadFeatureType::Plane || f.type == CadFeatureType::Axis || f.type == CadFeatureType::CoordSys
        || f.type == CadFeatureType::SmRule;
}

// Carry every face/edge id of `f` from the bodies it was written against (`was`) to the rebuilt ones (`now`). `target` is
// the body the feature works on; a field that names another body (a cut face, a project source, a datum's body) is
// followed on that one. Returns how many it could not place; those keep their id. Every id-valued field of CadFeature
// is listed here: one added without a line below silently points elsewhere after the first upstream edit (see the
// "every id field is followed" test in test_caddocument.cpp).
static int remap_feature_refs(CadFeature& f, const std::vector<CadBody>& was, const std::vector<CadBody>& now, int target)
{
    int lost = 0;
    auto usable = [&](int body) { return body >= 0 && body < int(was.size()) && body < int(now.size()) && !was[body].shape.IsSame(now[body].shape); };
    auto face = [&](int body, int& id) { if (id < 0 || !usable(body)) return; const int n = TopoRemap::remap_face(was[body].shape, now[body].shape, id); if (n < 0) ++lost; else id = n; };
    auto edge = [&](int body, int& id) { if (id < 0 || !usable(body)) return; const int n = TopoRemap::remap_edge(was[body].shape, now[body].shape, id); if (n < 0) ++lost; else id = n; };
    auto last = [&](int ref) { return ref == -1 ? int(now.size()) - 1 : ref; };   // pick_body's rule
    const int t = target;
    face(t, f.up_to_face); face(t, f.extrude_src_face); face(t, f.shell_face); face(t, f.draft_face);
    for (int& id : f.shell_faces) face(t, id);
    for (int& id : f.draft_faces) face(t, id);
    for (int& id : f.delete_faces) face(t, id);
    edge(t, f.dressup_edge);
    for (int& id : f.dressup_edges) edge(t, id);
    face(t, f.thicken_face);
    face(t, f.bool_target_face); face(last(f.bool_tool_body), f.bool_tool_face);
    face(f.cut_face_body == -1 ? t : f.cut_face_body, f.cut_face);
    const int src = last(f.project_source_body);
    for (int& id : f.project_edges) edge(src, id);
    face(src, f.project_face);
    // datum planes, axes and coordinate systems: their bodies are explicit (-1 = no reference)
    face(f.plane_face_body, f.plane_face);   face(f.plane_face2_body, f.plane_face2);
    edge(f.plane_edge_body, f.plane_edge);   edge(f.plane_edge2_body, f.plane_edge2);
    face(f.axis_body, f.axis_face);          edge(f.axis_body, f.axis_edge);
    face(f.coordsys_body, f.coordsys_face);  edge(f.coordsys_body, f.coordsys_edge);
    return lost;
}

void CadDocument::carry_dimensions(const CadFeature& was, CadFeature& now)
{
    std::map<int, std::string>         names;
    std::map<std::string, std::string> expr;
    for (const auto& [field, e] : now.expr)
        if (field.rfind("dim:", 0) != 0) expr[field] = e;
    std::set<int> moved;   // a constraint an edit copied keeps its name on the first of the two
    for (int i = 0; i < int(now.entity_constraints.size()); ++i) {
        const int from = now.entity_constraints[i].origin;
        if (from < 0 || !moved.insert(from).second) continue;
        if (const auto name = was.dim_names.find(from); name != was.dim_names.end()) names[i] = name->second;
        if (const auto bound = was.expr.find("dim:" + std::to_string(from)); bound != was.expr.end())
            expr["dim:" + std::to_string(i)] = bound->second;
    }
    now.dim_names = std::move(names);
    now.expr      = std::move(expr);
}

size_t CadDocument::retained_replay_states() const
{
    return (m_replay_cache ? m_replay_cache->map.size() : 0) + m_seen_by_feature.size() + m_whole_bodies.size() + m_pre_states.size()
         + m_rigid_log.size();
}

// OCCT runs its booleans (BRepAlgoAPI_*) and defeaturing in parallel when BOPAlgo_Options' global default says so; every
// algorithm built afterwards inherits it, so one call covers all of them. The bundled OCCT is built with USE_TBB=OFF, so the
// work goes to OCCT's own OSD_ThreadPool. Process-wide OCCT settings belong here: a constructor runs before any modelling.
static void configure_occt()
{
    static std::once_flag once;
    std::call_once(once, [] {
        BOPAlgo_Options::SetParallelMode(true);
        BOOST_LOG_TRIVIAL(info) << "CAD: OCCT parallel mode ON, " << (OSD_Parallel::ToUseOcctThreads() ? "OCCT thread pool" : "TBB")
                                << ", " << OSD_ThreadPool::DefaultPool()->NbDefaultThreadsToLaunch() << " threads";
    });
}

CadDocument::CadDocument() { configure_occt(); }

bool CadDocument::recompute()
{
    // Where a rebuild spends its time beyond the features themselves: logged when it took 20 ms or more.
    struct Prof {
        using clock = std::chrono::steady_clock;
        clock::time_point t0 = clock::now();
        double remap_ms = 0; int remaps = 0;
        double bind_ms = 0, hash_ms = 0, cache_ms = 0, loop_ms = 0;
        static double since(clock::time_point t) { return std::chrono::duration<double, std::milli>(clock::now() - t).count(); }
        ~Prof() {
            const double ms = since(t0);
            if (ms >= 20)
                BOOST_LOG_TRIVIAL(info) << "CadDocument::recompute " << ms << " ms: bind " << bind_ms << ", hashing " << hash_ms << ", cache " << cache_ms
                                        << ", loop " << loop_ms << ", after the loop " << (ms - loop_ms - bind_ms) << ", following face/edge ids " << remap_ms
                                        << " in " << remaps << " features";
        }
    } prof;
    m_bar = -1;
    error.clear();
    // A feature added since the last rebuild, or read from a project, gets its identity.
    for (CadFeature& f : features)
        if (f.uid == 0) f.uid = next_feature_uid();
    feature_warnings.clear();
    set_sketch_auto_close(auto_close_loops);   // this document's weld rule, not the last one's
    detect_mate_conflicts();
    std::vector<CadBody> built;
    bodies_before.assign(features.size(), std::nullopt);
    // Did any feature in this document even ASK for a solid? A document made only of sketches
    // and datums has nothing to build, and that is a legitimate state — it is every document
    // between drawing the first profile and extruding it. Reporting it as a failure is what
    // made a sketch-only design unsaveable AND unopenable: DesignPanel::recompute_guarded syncs
    // the 3MF recipe only "on success", so nothing was written, and deserialize_recipe ends with
    // `return recompute()`, so a project that did carry a recipe was refused on load with
    // "Could not restore the CAD model" while its features sat correctly in the list. mtav.
    // (Only the replayed prefix counts: rolled back to a sketch, "no solid yet" is the right answer.)
    bool any_solid_feature = false;
    for (size_t i = 0; i < features.size() && (rollback_index < 0 || int(i) <= rollback_index); ++i)
        if (features[i].enabled && produces_body(features[i].type)) { any_solid_feature = true; break; }
    error_feature = -1;
    m_rigid_log.clear();   // refilled by the features replayed below
    // An edit upstream may change how many bodies a feature makes (a deeper cut splits a body, a join that now fails adds one), which
    // moves every body index after it: have each feature follow the bodies it named by identity, as after a move or a delete.
    for (CadFeature& f : features)
        if (f.body_ref_ids.size() == size_t(kBodyRefCount)) f.body_refs_pending = true;
    size_t replaying = 0;
    try {
        { const auto tb = Prof::clock::now(); bind_expressions(); prof.bind_ms = Prof::since(tb); }
        const auto t_loop = Prof::clock::now();
        replay_stats = ReplayStats{};
        replay_stats.feature_ms.assign(features.size(), 0.0);
        if (!m_replay_cache) m_replay_cache = std::make_shared<ReplayCache>();
        uint64_t fp = 1469598103934665603ull;   // chain seed: everything outside the features that changes a build
        { const uint32_t v = ORCA_CAD_RECIPE_VERSION; fp = fnv_chain(fp, &v, sizeof v); }
        fp = fnv_chain(fp, modeling_origin.data(), 3 * sizeof(double));
        fp = fnv_chain(fp, &auto_close_loops, sizeof auto_close_loops);
        std::map<uint64_t, std::vector<CadBody>> seen_now;
        auto own_hash = [&prof](const CadFeature& f) {
            const auto th = Prof::clock::now();
            const uint64_t h = feature_key(f);
            prof.hash_ms += Prof::since(th);
            return h;
        };
        // A sketch or hole drawn on a face (a thread on a cylinder) follows that face: find where the face went, and move
        // the plane onto it.
        auto attach_update = [&](size_t fi, auto was) {
            CadFeature& f = features[fi];
            const std::string what = f.type == CadFeatureType::Sketch ? _u8L("the sketch") : f.type == CadFeatureType::Hole ? _u8L("the hole") : _u8L("the thread");
            auto warn = [&](const std::string& why) { feature_warnings.emplace_back(int(fi), what + why + _u8L("; it stays where it is")); };
            const int tb = f.attach_body;
            if (tb < 0 || tb >= int(built.size())) { warn(_u8L("'s body no longer exists at this point")); return; }
            int face = f.attach_face;
            if (was != m_seen_by_feature.end() && tb < int(was->second.size()) && !was->second[tb].shape.IsSame(built[tb].shape)) {
                face = TopoRemap::remap_face(was->second[tb].shape, built[tb].shape, face);
                if (face < 0) { warn(_u8L(" lost the face it was drawn on")); return; }
            }
            const TopoDS_Face fc = GeometryEngine::face_by_index(built[tb].shape, face);
            if (f.type == CadFeatureType::Thread) {   // the axis of the cylinder it was cut on
                const GeometryEngine::CylinderFace cf = fc.IsNull() ? GeometryEngine::CylinderFace() : GeometryEngine::cylinder_of_face(fc);
                if (!cf.ok) { warn(_u8L("'s cylinder is gone")); return; }
                SketchPlane np = f.plane;
                np.origin = cf.base;
                np.normal = cf.axis.dot(f.plane.normal) < 0 ? Vec3d(-cf.axis) : cf.axis;
                const Vec3d ref = std::abs(np.normal.z()) < 0.9 ? Vec3d(0, 0, 1) : Vec3d(1, 0, 0);
                np.x_axis = ref.cross(np.normal).normalized();
                np.y_axis = np.normal.cross(np.x_axis).normalized();
                if ((np.origin - f.plane.origin).norm() > 1e-9 || (np.normal - f.plane.normal).norm() > 1e-9 || (np.x_axis - f.plane.x_axis).norm() > 1e-9) f.plane = np;
                f.attach_face = face;
                return;
            }
            if (fc.IsNull() || BRepAdaptor_Surface(fc).GetType() != GeomAbs_Plane) { warn(_u8L("'s face is no longer planar")); return; }
            Vec3d n = GeometryEngine::face_normal_world(fc);
            if (n.norm() < 1e-9) return;
            n.normalize();
            const Vec3d p = GeometryEngine::face_centroid_world(fc);
            // The face may only have MOVED (its body was moved or turned): same size, same outline. What is on it then goes with
            // it, whole, as one rigid motion; a face that changed shape (a stretch) keeps the plane's place in its own plane.
            SketchPlane base = f.plane;
            if (attached_follow_moves && was != m_seen_by_feature.end() && tb < int(was->second.size()) && !was->second[tb].shape.IsSame(built[tb].shape)) {
                const TopoDS_Face old_fc = GeometryEngine::face_by_index(was->second[tb].shape, f.attach_face);
                if (!old_fc.IsNull() && BRepAdaptor_Surface(old_fc).GetType() == GeomAbs_Plane) {
                    GProp_GProps g0, g1; BRepGProp::SurfaceProperties(old_fc, g0); BRepGProp::SurfaceProperties(fc, g1);
                    Vec3d n0 = GeometryEngine::face_normal_world(old_fc);
                    if (n0.norm() > 1e-9 && std::abs(g0.Mass() - g1.Mass()) <= 1e-6 * std::max(g0.Mass(), 1.0)
                        && GeometryEngine::edges_of_face(old_fc).size() == GeometryEngine::edges_of_face(fc).size()) {
                        n0.normalize();
                        const Eigen::Quaterniond rot = Eigen::Quaterniond::FromTwoVectors(n0, n);
                        const Vec3d shift = p - rot * GeometryEngine::face_centroid_world(old_fc);
                        base.origin = rot * f.plane.origin + shift;
                        base.normal = rot * f.plane.normal;
                        base.x_axis = rot * f.plane.x_axis;
                        base.y_axis = rot * f.plane.y_axis;
                    }
                }
            }
            if (n.dot(base.normal) < 0) n = -n;                                      // the side the sketch was on
            SketchPlane np = base;
            np.normal = n;
            np.origin = base.origin - n * ((base.origin - p).dot(n));                // slide along the normal onto the face
            Vec3d x = base.x_axis - n * base.x_axis.dot(n);
            if (x.norm() < 1e-9) {
                x = std::abs(n.x()) < 0.9 ? Vec3d(1, 0, 0) : Vec3d(0, 1, 0);
                x -= n * x.dot(n);
            }
            x.normalize();
            np.x_axis = x;
            const bool right = base.x_axis.cross(base.y_axis).dot(base.normal) > 0;   // keep the frame's handedness
            np.y_axis = right ? Vec3d(n.cross(x)) : Vec3d(x.cross(n));
            const bool same = (np.origin - f.plane.origin).norm() < 1e-9 && (np.normal - f.plane.normal).norm() < 1e-9 && (np.x_axis - f.plane.x_axis).norm() < 1e-9;
            if (!same) f.plane = np;
            f.attach_face = face;
        };
        // A sketch on a datum plane lies on that plane as it is NOW (its offset may be bound to a variable).
        auto datum_update = [&](size_t fi) {
            CadFeature& f = features[fi];
            const int pi = f.attach_datum;
            if (pi < 0 || pi >= int(features.size()) || features[pi].type != CadFeatureType::Plane || !features[pi].enabled) {
                feature_warnings.emplace_back(int(fi), _u8L("the datum plane this sketch was drawn on is gone; the sketch stays where it is"));
                return;
            }
            size_t k = 0;
            for (int j = 0; j < pi; ++j)
                if (features[j].type == CadFeatureType::Plane && features[j].enabled) ++k;
            const auto datums = resolve_datum_planes();
            if (k < datums.size()) f.plane = datums[k].second;
        };
        m_pre_states.clear();
        struct ReplayFlag { bool& f; explicit ReplayFlag(bool& x) : f(x) { f = true; } ~ReplayFlag() { f = false; } } replay_flag(m_in_replay);
        for (size_t fi = 0; fi < features.size(); ++fi) {
            if (rollback_index >= 0 && int(fi) > rollback_index) break;   // rolled back to rollback_index
            replaying = fi;
            m_pre_states.push_back(built);   // the state this feature starts from (feature patterns look back at it)
            // The bodies the feature starts from, which feature_describe lists.
            std::vector<BodyBefore>& was_bodies = bodies_before[fi].emplace();
            for (int b = 0; b < int(built.size()); ++b) was_bodies.push_back({built[size_t(b)].name, body_id_of(built, b)});
            if (features[fi].enabled && features[fi].type == CadFeatureType::Sketch && features[fi].attach_datum >= 0) datum_update(fi);
            if (!incremental) { replay_feature(fi, built); ++replay_stats.replayed; continue; }
            const bool solid_feature = !replay_is_trivial(features[fi]);
            const bool on_face = features[fi].enabled && features[fi].attach_face >= 0
                              && (features[fi].type == CadFeatureType::Sketch || features[fi].type == CadFeatureType::Hole || features[fi].type == CadFeatureType::Thread);
            // What this feature saw last time, found under its bytes as they are now: before the face follow and the id remap
            // below change them.
            auto was = m_seen_by_feature.end();
            if ((solid_feature || on_face) && remap_refs && !m_seen_by_feature.empty()) was = m_seen_by_feature.find(own_hash(features[fi]));
            if (on_face) {
                attach_update(fi, was);
                if (!solid_feature) seen_now[own_hash(features[fi])] = built;
            }
            if (solid_feature && was != m_seen_by_feature.end()) {
                // An upstream edit rebuilt the body this feature's ids were written against: follow them.
                // The body refs may still be waiting to be re-pointed (a body before them was deleted), and the ids
                // belong to the body they named then. Re-point first, then lay the old bodies out at the new indices.
                CadFeature&      f   = features[fi];
                const CadFeature old = f;
                settle_body_refs(f, built, true);
                std::vector<CadBody> then = built;   // a body no ref names stays as it is: nothing to follow
                const auto lay = [&](int from, int to) {
                    if (from == -1) from = int(was->second.size()) - 1;
                    if (to == -1) to = int(built.size()) - 1;
                    if (from >= 0 && from < int(was->second.size()) && to >= 0 && to < int(then.size()))
                        then[size_t(to)] = was->second[size_t(from)];
                };
                lay(old.bool_tool_body, f.bool_tool_body);
                lay(old.project_source_body, f.project_source_body);
                if (old.cut_face_body >= 0) lay(old.cut_face_body, f.cut_face_body);
                lay(old.target_body, f.target_body);
                const int t = f.target_body == -1 ? int(built.size()) - 1 : f.target_body;
                if (t >= 0) {
                    const auto tr = std::chrono::steady_clock::now();
                    const int lost = remap_feature_refs(f, then, built, t);
                    prof.remap_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tr).count(); ++prof.remaps;
                    if (lost > 0)
                        feature_warnings.emplace_back(int(fi), _u8L("Some face/edge references could not be followed through the edit and may point elsewhere"));
                }
            }
            std::vector<CadBody> before;
            if (solid_feature) before = built;   // what this feature is about to see, recorded under the feature as it ends up
            auto note = [&]() { if (solid_feature) seen_now[own_hash(features[fi])] = std::move(before); };
            {   // chain: this feature's bytes (fields already bound to the variables) on top of everything before it
                const auto th = Prof::clock::now();
                std::ostringstream fos;
                // cad_save_feature, not fa(features[fi]): that is the frozen legacy list, blind to every field added since v7,
                // so a changed xf_scale (or any newer field) hit the cache entry of the old value.
                { cereal::BinaryOutputArchive fa(fos); cad_save_feature(fa, features[fi]); }
                const std::string fb = fos.str();
                fp = fnv_chain(fp, fb.data(), fb.size());
                prof.hash_ms += Prof::since(th);
            }
            if (replay_is_trivial(features[fi])) { replay_feature(fi, built); continue; }
            ReplayCache::Entry hit;
            const auto tc = Prof::clock::now();
            if (m_replay_cache->get(fp, hit)) {
                built = std::move(hit.built);
                features[fi] = std::move(hit.after);
                for (const std::string& w : hit.warnings) feature_warnings.emplace_back(int(fi), w);
                ++replay_stats.restored;
                note();
                prof.cache_ms += Prof::since(tc);
                continue;
            }
            const size_t nw = feature_warnings.size();
            const auto t0 = std::chrono::steady_clock::now();
            replay_feature(fi, built);
            replay_stats.feature_ms[fi] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ++replay_stats.replayed;
            ReplayCache::Entry e{built, features[fi], {}};
            for (size_t k = nw; k < feature_warnings.size(); ++k) e.warnings.push_back(feature_warnings[k].second);
            m_replay_cache->put(fp, std::move(e));
            note();
        }
        if (incremental) {
            // Rolled back, the features past the bar were not replayed: they keep what they saw, to follow it later.
            if (rollback_index >= 0) seen_now.merge(m_seen_by_feature);
            m_seen_by_feature = std::move(seen_now);
        }
        prof.loop_ms = Prof::since(t_loop);
    } catch (const std::exception& e) {
        error_feature = int(replaying);
        error = *e.what() ? e.what() : _u8L("OCCT operation failed");
        return false;
    } catch (...) {
        error_feature = int(replaying);
        error = _u8L("unknown geometry error");
        return false;
    }
    if (built.empty() && any_solid_feature) { error = _u8L("no solid-producing features"); return false; }

    // A feature that leaves a body with a null shape fails the rebuild loudly. Were recompute() to
    // return true, the document would go on listing the body: design_describe would count it, error
    // would be empty, and only body_mass_properties on that body would show anything was wrong. Returning
    // false hands the caller its normal rollback path, so the operation that destroyed the body is
    // undone rather than committed.
    for (size_t i = 0; i < built.size(); ++i) {
        if (!built[i].shape.IsNull()) continue;
        const int src = built[i].source_feature;
        // source_feature is -1 for a body no feature claims. "feature 0" would be a lie, and
        // this message exists precisely to be trusted about which feature to look at.
        const std::string fname =
            (src < 0 || src >= int(features.size()))
                ? _u8L("an unidentified feature")
                : (features[src].name.empty() ? format(_u8L("feature %1%"), src + 1)
                                              : features[src].name);
        error = format(_u8L("body %1% was destroyed by %2% (the operation produced an empty shape)"), i + 1, fname);
        return false;
    }

    // recompute() replaces the bodies vector wholesale, which would drop any per-body
    // colour override (Color tool) and the name the user gave a body. They are carried forward
    // by the body's IDENTITY — the feature that made it and which of its bodies it is — not by
    // its index: a Boolean consuming its tool, a Mirror replacing its source or a Cut splitting
    // one body into two all shift every later index, and by index the colour and the name
    // moved to a different body.
    for (size_t i = 0; i < bodies.size(); ++i) {
        if (!bodies[i].has_color && !bodies[i].has_user_name) continue;
        const int j = find_body(built, body_id_of(bodies, int(i)));
        if (j < 0) continue;
        if (bodies[i].has_color) {
            built[j].has_color = true;
            built[j].color     = bodies[i].color;
        }
        if (bodies[i].has_user_name) {
            built[j].has_user_name = true;
            built[j].user_name     = bodies[i].user_name;
        }
    }
    // Datum planes, axes and coordinate systems name faces and edges of the FINISHED body list: follow them from the list
    // the last rebuild made to this one, before the old one is gone.
    if (remap_refs && rollback_index < 0 && !m_whole_bodies.empty()) {
        for (int fi = 0; fi < int(features.size()); ++fi) {
            CadFeature& f = features[fi];
            if (!f.enabled || (f.type != CadFeatureType::Plane && f.type != CadFeatureType::Axis && f.type != CadFeatureType::CoordSys)) continue;
            const int lost = remap_feature_refs(f, m_whole_bodies, built, -1);
            if (lost > 0)
                feature_warnings.emplace_back(fi, _u8L("Some face/edge references could not be followed through the edit and may point elsewhere"));
        }
    }
    bodies = std::move(built);
    if (rollback_index < 0) m_whole_bodies = bodies;
    // Datum references index the FINISHED body list; settle them against it, and close every
    // pending re-point now that both kinds have been through settle_body_refs.
    try {
        for (CadFeature& f : features) {
            if (!f.enabled) continue;   // a hidden feature keeps its pending re-point for when it returns
            settle_body_refs(f, bodies, false);
            f.body_refs_pending = false;
        }
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
    // The face and edge maps have just been rebuilt, so every global id handed out before this
    // point now means something else. Bump here rather than in each mutator: this is the single
    // line where the topology is actually replaced, so it cannot be forgotten by a new feature
    // type the way a per-mutator bump would be.
    ++topo_generation;

    // A sketch on a datum plane built from a face was seated, in the loop above, on the plane the PREVIOUS bodies gave: a plane
    // from a face is only known once the bodies are. They are final now, and the datum ids have followed them: if a sketch's plane
    // is not where its datum is, seat it there and rebuild once more (the second pass finds it in place, so it ends).
    if (!m_datum_redo) {
        const auto datums = resolve_datum_planes();
        bool moved = false;
        for (int fi = 0; fi < int(features.size()) && !moved; ++fi) {
            const CadFeature& f = features[fi];
            const int pi = f.attach_datum;
            if (!f.enabled || f.type != CadFeatureType::Sketch || pi < 0 || pi >= int(features.size())
                || features[pi].type != CadFeatureType::Plane || !features[pi].enabled)
                continue;
            size_t k = 0;
            for (int j = 0; j < pi; ++j)
                if (features[j].type == CadFeatureType::Plane && features[j].enabled) ++k;
            if (k >= datums.size()) continue;
            const SketchPlane& np = datums[k].second;
            moved = (np.origin - f.plane.origin).norm() > 1e-9 || (np.normal - f.plane.normal).norm() > 1e-9 || (np.x_axis - f.plane.x_axis).norm() > 1e-9;
        }
        if (moved) {
            struct Pass { bool& b; explicit Pass(bool& x) : b(x) { b = true; } ~Pass() { b = false; } } pass(m_datum_redo);
            return recompute();
        }
    }

    // Face-drift fingerprint for FaceAndDirection CoordSys connectors. This runs AFTER the
    // bodies are final and APPENDS to mate_conflicts (detect_mate_conflicts() cleared it at
    // the top of recompute() and must not run again here). A mismatch is a WARNING, not an
    // error: a legitimate Draft on a mated face renumbers nothing but a real renumber after a
    // dress-up silently points the connector at a different face, and that must not abort.
    for (int fi = 0; fi < int(features.size()); ++fi) {
        CadFeature& f = features[fi];
        if (!f.enabled) continue;
        if (f.type != CadFeatureType::CoordSys) continue;
        if (f.coordsys_type != CoordSysType::FaceAndDirection) continue;
        if (f.coordsys_body < 0 || f.coordsys_body >= int(bodies.size())) continue;
        TopoDS_Face face = GeometryEngine::face_by_index(bodies[f.coordsys_body].shape, f.coordsys_face);
        if (face.IsNull()) continue; // "face not found" is already reported by datum_frame()
        const int kind  = int(BRepAdaptor_Surface(face).GetType());
        const int edges = int(GeometryEngine::edges_of_face(face).size());
        if (f.coordsys_face_kind < 0) {
            // No fingerprint yet (old recipe, or a connector never resolved): adopt the state
            // the user last saw. Self-heals old recipes on first load, and gives both existing
            // writers the fingerprint for free.
            f.coordsys_face_kind  = kind;
            f.coordsys_face_edges = edges;
            continue;
        }
        if (f.coordsys_face_kind != kind || f.coordsys_face_edges != edges) {
            mate_conflicts.emplace_back(int(fi),
                format(_u8L("Connector \"%1%\" may have moved to a different face (an upstream edit "
                            "renumbered this body's faces)"), f.name));
        }
    }

    body = compound_of(bodies);
    const auto mesh_t0 = std::chrono::steady_clock::now();
    display_mesh = tessellate_bodies(bodies, display_tri_face, display_tri_body,
                                     display_body_meshes,
                                     linear_deflection, angular_deflection);
    replay_stats.mesh_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mesh_t0).count();
    if (display_mesh.its.indices.empty() && any_solid_feature) {
        // Empty only because there are no bodies to tessellate is the same legitimate state as
        // above: a sketch-only document has nothing to draw as a solid, and that is not a fault.
        error = _u8L("tessellation produced an empty mesh");
        return false;
    }
    return true;
}

bool CadDocument::preview(const CadFeature& candidate, TriangleMesh& out_mesh,
                          std::vector<TriangleMesh>& out_body_meshes, std::string& err) const
{
    err.clear();
    out_body_meshes.clear();
    std::vector<CadBody> tmp = bodies;     // start from the current committed bodies
    try {
        route_feature(tmp, candidate);     // candidate may append a new body or mutate one
    } catch (const std::exception& e) {
        err = *e.what() ? e.what() : _u8L("OCCT operation failed");
        return false;
    } catch (...) {
        err = _u8L("unknown geometry error");
        return false;
    }
    if (tmp.empty()) {
        err = _u8L("preview produced no geometry");
        return false;
    }
    // Tessellate per body (same path as recompute) so the GUI can re-apply its display-only
    // per-body Move transforms to the ghost; out_mesh is the merged whole.
    std::vector<int> tf, tb;
    out_mesh = tessellate_bodies(tmp, tf, tb, out_body_meshes,
                                 std::max(linear_deflection, preview_linear_deflection), angular_deflection);
    if (out_mesh.its.indices.empty()) {
        err = _u8L("preview produced an empty mesh");
        return false;
    }
    return true;
}

bool CadDocument::preview(const CadFeature& candidate, TriangleMesh& out_mesh, std::string& err) const
{
    std::vector<TriangleMesh> ignore;
    return preview(candidate, out_mesh, ignore, err);
}

bool CadDocument::default_cut_flip(CadFeature cut, const std::function<bool(const CadFeature&)>& builds) const
{
    // Art placed on a face turns inward. Otherwise keep the sketch normal unless only the other side cuts.
    const bool on_face = cut.sketch_ref >= 0 && cut.sketch_ref < int(features.size()) && features[cut.sketch_ref].import_on_face;
    auto ok = [&](bool flip) {
        cut.flip = flip;
        if (builds) return builds(cut);
        TriangleMesh mesh;
        std::string  err;
        return preview(cut, mesh, err);
    };
    return !ok(on_face) && ok(!on_face) ? !on_face : on_face;
}

} // namespace Slic3r
