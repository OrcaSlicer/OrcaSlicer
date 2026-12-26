#ifndef slic3r_CadDocumentInternal_hpp_
#define slic3r_CadDocumentInternal_hpp_

// Helpers shared between the CadDocument*.cpp files. Not part of the CadDocument interface:
// include it only from those files. Each one is documented at its definition.

#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/SheetMetal.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"

#include <TopoDS_Shape.hxx>
#include <gp_Ax1.hxx>
#include <TopoDS_Wire.hxx>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace Slic3r {

// Turns on OCCT's parallel mode for booleans and defeaturing (ORCA_CAD_PARALLEL=0 turns it off). Idempotent;
// called before any feature is applied.
void configure_occt_parallel();

// Sketches and curves
TopoDS_Wire       make_helix_spine(const CadFeature& f, std::string& err);
std::string       open_loop_message(const CadFeature& sketch,
                                    const std::string& head = _u8L("sketch entities do not form a closed loop"));
const CadFeature& feature_ref(const std::vector<CadFeature>& v, int i);
Vec2d             sample_entity_2d(const SketchEntity& e, double t);
gp_Ax1            revolve_axis_of(const CadFeature& f, const CadFeature& sk);

// Bodies and body references
int                pick_body(int ref, int nb);
int                solid_count(const TopoDS_Shape& s);
CadFeature::BodyId body_id_of(const std::vector<CadBody>& v, int i);
int                find_body(const std::vector<CadBody>& v, const CadFeature::BodyId& id);
void               settle_body_refs(CadFeature& f, const std::vector<CadBody>& v, bool running);
inline constexpr int kBodyRefCount = 10; // the number of fields for_each_body_ref visits

// A combine that could not do what its mode asks (Join that does not touch, Cut that eats the whole
// body, Intersect with no overlap, an OCCT failure). Carries the TOOL so route_feature can keep the
// user's shape as a NEW body and say so, instead of throwing their work away.
struct CombineFailed : std::runtime_error {
    TopoDS_Shape tool;
    CombineFailed(const std::string& m, const TopoDS_Shape& t) : std::runtime_error(m), tool(t) {}
};

// Replay cache keys
uint64_t fnv_chain(uint64_t h, const void* data, size_t n);
uint64_t feature_key(const CadFeature& f);

// Repeat rules, one per kind of feature, behind CadDocument::repeats_of(): `a` is the earlier feature, `b` the later.
bool same_sketch_plane(const SketchPlane& a, const SketchPlane& b);
bool repeats_hole(const CadFeature& a, const CadFeature& b);
bool repeats_sketch(const CadFeature& a, const CadFeature& b);
bool repeats_extrude(const CadDocument& doc, int a, int b);

// Sheet metal
SheetMetal::Rule sheet_rule_of(const CadFeature& f);

} // namespace Slic3r

#endif
