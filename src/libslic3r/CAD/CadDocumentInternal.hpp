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
#include <TopoDS_Wire.hxx>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Slic3r {

// Sketches and curves
TopoDS_Wire       make_helix_spine(const CadFeature& f, std::string& err);
std::string       open_loop_message(const CadFeature& sketch,
                                    const std::string& head = _u8L("sketch entities do not form a closed loop"));
const CadFeature& feature_ref(const std::vector<CadFeature>& v, int i);
Vec2d             sample_entity_2d(const SketchEntity& e, double t);

// Bodies and body references
int                pick_body(int ref, int nb);
int                solid_count(const TopoDS_Shape& s);
CadFeature::BodyId body_id_of(const std::vector<CadBody>& v, int i);
int                find_body(const std::vector<CadBody>& v, const CadFeature::BodyId& id);
void               settle_body_refs(CadFeature& f, const std::vector<CadBody>& v, bool running);
inline constexpr int kBodyRefCount = 10; // the number of fields for_each_body_ref visits

// Replay cache keys
uint64_t fnv_chain(uint64_t h, const void* data, size_t n);
uint64_t feature_key(const CadFeature& f);

// Sheet metal
SheetMetal::Rule sheet_rule_of(const CadFeature& f);

} // namespace Slic3r

#endif
