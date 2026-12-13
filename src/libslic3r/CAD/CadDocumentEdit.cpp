#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include <cstddef>
#include <functional>
#include <cstdint>
#include <cereal/details/helpers.hpp>
#include <map>
#include <stdexcept>
#include <algorithm>
#include <sstream>
#include <cereal/archives/binary.hpp>
#include <string>
#include <vector>
#include <utility>
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/CAD/CadFeatureFields.hpp"

namespace Slic3r {

// ---- body and datum-plane references across a change of history ---------------------------
//
// A feature names a body by its INDEX and a datum plane by its ORDINAL (3 + N = the Nth enabled
// Plane feature). Both are positions, and a position only means something against the history
// it was taken in: delete, reorder or hide a feature that makes a body or a datum plane and every
// later reference silently lands on a different one. The fix-up for features[] indices
// (for_each_feature_ref) never covered these two bases.

// Every field holding a BODY index, and which list it indexes: `true` = the bodies as they stand
// while the feature is applied (recompute's running list), `false` = the finished list (datums
// are resolved against it afterwards).
template<class Visit>
static void for_each_body_ref(CadFeature& f, Visit&& visit)
{
    visit(f.target_body,         true);
    visit(f.bool_tool_body,      true);
    visit(f.cut_face_body,       true);
    visit(f.project_source_body, true);
    visit(f.coordsys_body,       false);
    visit(f.axis_body,           false);
    visit(f.plane_face_body,     false);
    visit(f.plane_face2_body,    false);
    visit(f.plane_edge_body,     false);
    visit(f.plane_edge2_body,    false);
}
// A body reference whose body was made by a feature that has since been deleted or hidden.
static constexpr int kBodyGone = -1000;

// Identity of bodies[i]: the feature that made it, and which of that feature's bodies it is.
CadFeature::BodyId body_id_of(const std::vector<CadBody>& v, int i)
{
    CadFeature::BodyId id;
    if (i < 0 || i >= int(v.size())) return id;
    id.src = v[i].source_feature;
    for (int j = 0; j < i; ++j)
        if (v[j].source_feature == id.src) ++id.ord;
    return id;
}
int find_body(const std::vector<CadBody>& v, const CadFeature::BodyId& id)
{
    int ord = 0;
    for (int i = 0; i < int(v.size()); ++i)
        if (v[i].source_feature == id.src && ord++ == id.ord) return i;
    return -1;
}

CadFeature::BodyId CadDocument::body_id(int body) const { return body_id_of(bodies, body); }

int CadDocument::body_index(const CadFeature::BodyId& id) const { return find_body(bodies, id); }

CadDocument CadDocument::history_before(int f) const
{
    CadDocument out;
    out.features.assign(features.begin(), features.begin() + std::clamp(f, 0, int(features.size())));
    out.variables          = variables;
    out.bodies             = bodies;
    out.modeling_origin    = modeling_origin;
    out.origin_from_recipe = origin_from_recipe;
    out.auto_close_loops   = auto_close_loops;
    out.linear_deflection  = linear_deflection;
    out.angular_deflection = angular_deflection;
    out.topo_generation    = topo_generation;
    return out;
}

// Re-point `f`'s body fields of one kind (`running`) from the identities recorded last time,
// then record the identities they resolve to now. Throws when a pending reference cannot be
// found: the body it named is gone, and working on some other body instead is the bug this
// exists to prevent.
void settle_body_refs(CadFeature& f, const std::vector<CadBody>& v, bool running)
{
    if (f.body_ref_ids.size() != size_t(kBodyRefCount)) f.body_ref_ids.assign(kBodyRefCount, {});
    int k = 0;
    for_each_body_ref(f, [&](int& ref, bool kind) {
        CadFeature::BodyId& id = f.body_ref_ids[k++];
        if (kind != running) return;
        if (ref == kBodyGone)
            throw std::runtime_error(format(_u8L("\"%1%\" works on a body made by a feature that was deleted or hidden"), f.name));
        if (f.body_refs_pending && id.src >= 0) {
            const int i = find_body(v, id);
            if (i < 0)
                throw std::runtime_error(format(_u8L("\"%1%\" works on a body that does not exist at that point in the history"), f.name));
            ref = i;
        }
        id = ref >= 0 ? body_id_of(v, ref) : CadFeature::BodyId{};
    });
}

// Prepare every reference for a change of history in which feature `i` ends up at
// `map_feature(i)` (-1 = removed) and enabled as `enabled_after(i)`. Runs on the OLD history and
// writes into `features` in the old order; the caller then performs the change.
static void stage_history_change(std::vector<CadFeature>& features,
                                 const std::function<int(int)>& map_feature,
                                 const std::function<bool(int)>& enabled_after,
                                 int inserted_plane = -1)   // new index of an enabled Plane the change inserts (it takes an ordinal too)
{
    const int n = int(features.size());
    auto alive = [&](int i) { return i >= 0 && i < n && map_feature(i) >= 0 && enabled_after(i); };

    // Datum planes: ordinal -> old feature index, then -> new ordinal.
    std::vector<int> planes_before;
    for (int i = 0; i < n; ++i)
        if (features[i].type == CadFeatureType::Plane && features[i].enabled) planes_before.push_back(i);
    std::vector<std::pair<int, int>> after;   // (new index, old index) of planes enabled after
    for (int i = 0; i < n; ++i)
        if (features[i].type == CadFeatureType::Plane && alive(i)) after.emplace_back(map_feature(i), i);
    if (inserted_plane >= 0) after.emplace_back(inserted_plane, -1);   // -1: no old feature, nothing refers to it yet
    std::sort(after.begin(), after.end());
    auto new_ordinal = [&](int old_feature) {
        for (int k = 0; k < int(after.size()); ++k)
            if (after[k].second == old_feature) return k;
        return -1;
    };

    for (int j = 0; j < n; ++j) {
        if (map_feature(j) < 0) continue;
        CadFeature& f = features[j];
        CadDocument::for_each_datum_ref(f, [&](int& ref) {
            if (ref < 3) return;
            const int N = ref - 3;
            const int oldf = (N < int(planes_before.size())) ? planes_before[N] : -1;
            const int nn = oldf >= 0 ? new_ordinal(oldf) : -1;
            // A plane that is gone or hidden stays pointed PAST the end, where resolution
            // reports it, rather than quietly sliding onto the next plane.
            ref = nn >= 0 ? 3 + nn : 3 + int(after.size()) + 1000;
        });
        if (f.body_ref_ids.size() != size_t(kBodyRefCount)) continue;   // never resolved: nothing to follow
        // A feature hidden after the change is not replayed, so a hidden source is no reason to
        // drop its body: it keeps following it and re-points when shown. Shown while the source
        // is still hidden, it is staged as replayed and loses the body then. Only deleting the
        // source drops a hidden feature's body.
        const bool replayed = enabled_after(j);
        int k = 0;
        for_each_body_ref(f, [&](int& ref, bool) {
            CadFeature::BodyId& id = f.body_ref_ids[k++];
            if (ref < 0 || id.src < 0) return;
            if (replayed ? !alive(id.src) : map_feature(id.src) < 0) { ref = kBodyGone; id = {}; return; }
            id.src = map_feature(id.src);
        });
        f.body_refs_pending = true;
    }
}

// Re-run recompute(); if it fails for a GENUINE geometry error, restore `snapshot`
// and recompute that instead, so a rejected edit leaves the document exactly as it
// was. recompute() also returns false for the BENIGN case where the edit simply
// leaves no solid-producing feature (empty document, or only a sketch) — that is a
// valid result of a deletion, not a failure, so we accept it with an empty body.
static bool commit_or_rollback(CadDocument& doc, std::vector<CadFeature>& snapshot)
{
    if (doc.recompute())
        return true;

    bool has_solid_feature = false;
    for (const auto& f : doc.features)
        if (f.enabled && CadDocument::produces_body(f.type)) { has_solid_feature = true; break; }
    if (!has_solid_feature) {
        doc.bodies.clear();
        doc.body         = TopoDS_Shape();
        doc.display_mesh = TriangleMesh{};
        doc.display_body_meshes.clear();
        doc.display_tri_face.clear();
        doc.display_tri_body.clear();
        doc.error.clear();
        return true;
    }

    std::string fail_err = doc.error;   // why the attempted edit failed
    doc.features.swap(snapshot);
    doc.recompute();                    // restore the previous good body (clears error)
    doc.error = fail_err.empty() ? _u8L("feature is used by a later feature")
                                 : fail_err;
    return false;
}

CadDocument::FeatureClip CadDocument::copy_features(const std::vector<int>& rows) const
{
    FeatureClip clip;
    for (int i = 0; i < int(features.size()); ++i) {
        clip.uids.push_back(features[size_t(i)].uid);
        if (features[size_t(i)].type == CadFeatureType::Plane && features[size_t(i)].enabled) clip.planes.push_back(i);
    }
    for (int r : rows)
        if (r >= 0 && r < int(features.size())) clip.items.emplace_back(r, features[size_t(r)]);
    return clip;
}

int CadDocument::paste_features(const FeatureClip& clip)
{
    std::map<int, int> was_now;   // copied row -> its copy's row
    // Where the feature that stood on row `was` at the copy stands now: its copy when it was copied too, -1 when gone.
    const auto now_at = [&](int was) {
        if (const auto copied = was_now.find(was); copied != was_now.end()) return copied->second;
        if (was < 0 || was >= int(clip.uids.size()) || clip.uids[size_t(was)] == 0) return -1;
        for (int i = 0; i < int(features.size()); ++i)
            if (features[size_t(i)].uid == clip.uids[size_t(was)]) return i;
        return -1;
    };
    // Refuse before adding anything, so a refused paste leaves the document as it was.
    for (const auto& item : clip.items) {
        CadFeature f       = item.second;
        bool       missing = false;
        const auto need    = [&](int was) {
            const bool copied = std::any_of(clip.items.begin(), clip.items.end(), [was](const auto& other) { return other.first == was; });
            if (!copied && now_at(was) < 0) missing = true;
        };
        for_each_feature_ref(f, [&](int& ref) { if (ref >= 0) need(ref); });
        for_each_datum_ref(f, [&](int& ref) {
            if (ref < 3) return;
            if (ref - 3 < int(clip.planes.size())) need(clip.planes[size_t(ref - 3)]);
            else missing = true;
        });
        if (f.body_ref_ids.size() == size_t(kBodyRefCount)) {
            int k = 0;
            for_each_body_ref(f, [&](int& ref, bool) {
                const CadFeature::BodyId& id = f.body_ref_ids[size_t(k++)];
                if (ref >= 0 && id.src >= 0) need(id.src);
            });
        }
        if (missing) {
            error = format(_u8L("\"%1%\" reads a feature that was deleted since it was copied"), f.name);
            return -1;
        }
    }
    int first = -1;
    for (const auto& item : clip.items) {
        CadFeature f = item.second;
        f.uid        = 0;   // a feature of its own: recompute() numbers it, so its bodies are not the original's
        for_each_feature_ref(f, [&](int& ref) { if (ref >= 0) ref = now_at(ref); });
        for_each_datum_ref(f, [&](int& ref) {
            if (ref < 3) return;
            const int row = now_at(clip.planes[size_t(ref - 3)]);
            ref           = 3;
            for (int i = 0; i < row; ++i)
                if (features[size_t(i)].type == CadFeatureType::Plane && features[size_t(i)].enabled) ++ref;
        });
        if (f.body_ref_ids.size() == size_t(kBodyRefCount)) {
            // recompute() re-points a body field from the identity of its body: name the maker where it stands now
            int k = 0;
            for_each_body_ref(f, [&](int& ref, bool) {
                CadFeature::BodyId& id = f.body_ref_ids[size_t(k++)];
                if (ref < 0 || id.src < 0) return;
                id.src              = now_at(id.src);
                f.body_refs_pending = true;
            });
        }
        f.name += " copy";
        const int now       = append_feature(f);
        was_now[item.first] = now;
        if (first < 0) first = now;
    }
    return first;
}

uint64_t fnv_chain(uint64_t h, const void* data, size_t n)
{
    const unsigned char* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

// A feature's own bytes, under which m_seen_by_feature records what it saw.
uint64_t feature_key(const CadFeature& f)
{
    std::ostringstream o;
    { cereal::BinaryOutputArchive a(o); cad_save_feature(a, f); }
    const std::string s = o.str();
    return fnv_chain(1469598103934665603ull, s.data(), s.size());
}

int CadDocument::append_feature(const CadFeature& f0)
{
    CadFeature f = f0;
    const int bar = rollback_index >= 0 ? rollback_index : m_bar;
    int pos = int(features.size());
    if (bar >= 0 && bar + 1 < pos) {
        // a feature may only read what lies above it: if it points at one below the bar it goes to the end instead
        bool ok = true;
        for_each_feature_ref(f, [&](int& ref) { if (ref > bar) ok = false; });
        if (ok) {
            pos = bar + 1;
            // Later features keep their body and datum-plane references by identity, as in a move: the new feature may add
            // a body or a plane ahead of them, which would otherwise shift every index they hold by one.
            std::vector<uint64_t> keys;
            for (int i = pos; i < int(features.size()); ++i) keys.push_back(feature_key(features[size_t(i)]));
            stage_history_change(features, [&](int i) { return i >= pos ? i + 1 : i; }, [&](int i) { return features[size_t(i)].enabled; },
                                 f.type == CadFeatureType::Plane && f.enabled ? pos : -1);
            for (CadFeature& g : features)
                for_each_feature_ref(g, [&](int& ref) { if (ref >= pos) ++ref; });
            for (int i = pos; i < int(features.size()); ++i)
                if (auto node = m_seen_by_feature.extract(keys[size_t(i - pos)])) {
                    node.key() = feature_key(features[size_t(i)]);
                    m_seen_by_feature.insert(std::move(node));
                }
            if (error_feature >= pos) ++error_feature;
            features.insert(features.begin() + pos, f);
            rollback_index = pos;
            last_added = pos;
            return pos;
        }
    }
    features.push_back(f);
    last_added = int(features.size()) - 1;
    return last_added;
}

bool CadDocument::remove_feature(int index)
{
    if (index < 0 || index >= int(features.size()))
        return false;

    // A sketch that a Use / Project feature reads cannot be deleted from under it: refused with the
    // reason, rather than letting the dependent derive nothing (or keep stale geometry) in silence.
    for (int j = 0; j < int(features.size()); ++j)
        if (features[j].project_from_sketch && features[j].project_source_sketch == index) {
            error = format(_u8L("This sketch is the source of %1% (Use). Delete that first."), features[j].name);
            return false;
        }

    std::vector<CadFeature> snapshot = features;

    // Deleting a Sketch cascades to every feature that consumes it AS ITS PROFILE — the
    // reason is the original one ("a dangling Extrude would have no wire"), and it applies
    // unchanged to Revolve, Sweep, Rib and the Surface* family, which all read the profile
    // through sketch_ref, plus the sweep spine and the rib line. Testing the FIELD rather
    // than the type is what makes that true without a list to keep up to date.
    //
    // pattern_curve_sketch and loft_profile_refs are deliberately NOT cascaded: a Pattern or
    // a Loft that loses one of several inputs is degraded, not meaningless, so those refs go
    // to -1 in the remap below and the feature survives. A lone Sketch is harmless either way.
    std::vector<int> remove{index};
    if (features[index].type == CadFeatureType::Sketch) {
        for (int j = 0; j < int(features.size()); ++j) {
            const CadFeature& c = features[j];
            if (c.sketch_ref == index || c.sweep_path_ref == index || c.rib_sketch_ref == index)
                remove.push_back(j);
        }
    }
    std::sort(remove.begin(), remove.end());
    remove.erase(std::unique(remove.begin(), remove.end()), remove.end());

    stage_history_change(features,
        [&remove](int i) {
            if (std::binary_search(remove.begin(), remove.end(), i)) return -1;
            int shift = 0;
            for (int r : remove) if (r < i) ++shift;
            return i - shift;
        },
        [this](int i) { return features[i].enabled; });

    // Erase high-to-low so earlier indices stay valid.
    for (auto it = remove.rbegin(); it != remove.rend(); ++it)
        features.erase(features.begin() + *it);

    // Remap surviving feature references through the deletions: subtract the count of
    // removed indices that sat before it; orphaned refs (target removed) -> -1.
    //
    // This must cover EVERY field holding a feature index, not just sketch_ref. A mate's two
    // connectors are such indices, and leaving them behind slid them onto whatever features
    // landed on those slots — silently, because recompute() only rejects out-of-range and
    // non-CoordSys targets, and a shifted index usually lands on the assembly's other CoordSys.
    auto remap = [&remove](int& ref) {
        if (ref < 0)
            return;
        if (std::binary_search(remove.begin(), remove.end(), ref)) {
            ref = -1;
        } else {
            int shift = 0;
            for (int r : remove)
                if (r < ref) ++shift;
            ref -= shift;
        }
    };
    for (auto& f : features)
        for_each_feature_ref(f, remap);

    return commit_or_rollback(*this, snapshot);
}

bool CadDocument::move_feature(int index, int delta)
{
    if (index < 0 || index >= int(features.size()))
        return false;
    int target = index + delta;
    if (target < 0 || target >= int(features.size()))
        return true; // clamped at the ends — no-op, not a failure

    std::vector<CadFeature> snapshot = features;
    stage_history_change(features,
        [index, target](int i) { return i == index ? target : i == target ? index : i; },
        [this](int i) { return features[i].enabled; });
    std::swap(features[index], features[target]);

    // The two slots traded places: fix every feature reference that pointed at either —
    // a mate's connectors as well as sketch_ref, for the reason given in remove_feature().
    auto swap_ref = [index, target](int& ref) {
        if (ref == index)       ref = target;
        else if (ref == target) ref = index;
    };
    for (auto& f : features)
        for_each_feature_ref(f, swap_ref);

    // History runs top to bottom: a feature may only consume what comes BEFORE it. Moving a
    // consumer above its sketch (or a sketch below its consumer) would make it read whatever the
    // input held the last time round — or, for a Project, nothing. Refuse the move and say so.
    for (int fi = 0; fi < int(features.size()); ++fi) {
        CadFeature& f = features[fi];
        std::string bad;
        auto check = [&](int& ref) { if (ref >= fi && bad.empty()) bad = features[ref].name; };
        check(f.sketch_ref); check(f.sweep_path_ref); check(f.pattern_curve_sketch); check(f.rib_sketch_ref);
        for (int& r : f.loft_profile_refs) check(r);
        for (int& r : f.pattern_features) check(r);
        if (!bad.empty()) {
            // TRN Feature reorder error. %1% is the moved feature, %2% the feature it depends on.
            error = format(_u8L("\"%1%\" uses \"%2%\", so it cannot come before it"), f.name, bad);
            features.swap(snapshot);
            return false;
        }
    }

    return commit_or_rollback(*this, snapshot);
}

bool CadDocument::set_feature_enabled(int index, bool enabled)
{
    if (index < 0 || index >= int(features.size())) return false;
    if (features[index].enabled == enabled) return true;
    std::vector<CadFeature> snapshot = features;
    stage_history_change(features, [](int i) { return i; },
        [this, index, enabled](int i) { return i == index ? enabled : features[i].enabled; });
    features[index].enabled = enabled;
    return commit_or_rollback(*this, snapshot);
}

bool CadDocument::replace_feature(int index, const CadFeature& edited)
{
    if (index < 0 || index >= int(features.size()))
        return false;

    std::vector<CadFeature> snapshot = features;

    // Preserve identity (name and uid) and the structural link (sketch_ref) from the
    // original; only the user-editable parameters come from `edited`.
    CadFeature f      = edited;
    f.name            = features[index].name;
    f.uid             = features[index].uid;
    f.type            = features[index].type;
    if (f.type == CadFeatureType::Extrude)
        f.sketch_ref  = features[index].sketch_ref;
    features[index]   = f;
    // A ref the edit moves names a body of the model as it is now. recompute() marks every feature to follow its bodies by
    // identity, which would re-point it from the pre-edit record and undo the move: forget that one record. A ref left alone
    // keeps its record, and a re-point still pending on a hidden feature.
    CadFeature& now = features[index];
    CadFeature  was = snapshot[index];
    now.body_ref_ids      = was.body_ref_ids;
    now.body_refs_pending = was.body_refs_pending;
    if (now.body_ref_ids.size() == size_t(kBodyRefCount)) {
        std::vector<int> refs;
        for_each_body_ref(was, [&](int& ref, bool) { refs.push_back(ref); });
        int k = 0;
        for_each_body_ref(now, [&](int& ref, bool) {
            if (ref != refs[k]) now.body_ref_ids[k] = {};
            ++k;
        });
    }

    return commit_or_rollback(*this, snapshot);
}

bool CadDocument::replace_sketch_extrude(int sketch_idx, int extrude_idx,
                                         const CadFeature& edited)
{
    if (sketch_idx  < 0 || sketch_idx  >= int(features.size())) return false;
    if (extrude_idx < 0 || extrude_idx >= int(features.size())) return false;

    std::vector<CadFeature> snapshot = features;

    // A box in the tree is two linked features: the Sketch consumes the profile
    // params (shape/plane/width/height/radius), the Extrude consumes the solid
    // params (distance/symmetric/mode). `edited` carries all of them; split it
    // back into the two slots, preserving each slot's name/type and the link.
    CadFeature& sk = features[sketch_idx];
    sk.shape  = edited.shape;
    sk.plane  = edited.plane;
    sk.width  = edited.width;
    sk.height = edited.height;
    sk.radius = edited.radius;

    CadFeature& ex = features[extrude_idx];
    ex.distance  = edited.distance;
    ex.symmetric = edited.symmetric;
    ex.mode      = edited.mode;

    return commit_or_rollback(*this, snapshot);
}

} // namespace Slic3r
