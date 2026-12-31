#pragma once

#include <optional>
#include <string>
#include <vector>

#include <TopoDS_Shape.hxx>

#include "libslic3r/Point.hpp"

namespace Slic3r {

class TriangleMesh;
class CadDocument;
class DynamicPrintConfig;

// How a body would print with Z up, read off its mesh as the caller placed it.
namespace PrintCheck {

// The down-facing area gathered at one height: `z` above the lowest point, `min`/`max` its x-y box.
struct Level {
    double z{0}, area{0};
    Vec2d  min{Vec2d::Zero()}, max{Vec2d::Zero()};
};

struct Report {
    double             height{0};
    Vec2d              footprint{Vec2d::Zero()};
    double             bed_contact{0};   // flat faces at the lowest point
    double             overhang{0};      // faces leaning more than the angle from vertical
    double             overhang_pct{0};  // of the whole surface
    std::vector<Level> levels;           // largest first, at most six
    int                solids{0};        // of `shape`
};

// `overhang_angle` is in degrees from vertical, in (0, 90]; throws std::runtime_error otherwise.
Report check(const TopoDS_Shape& shape, const TriangleMesh& mesh, double overhang_angle);


// One thing the check has to say about a body. `at`, `normal` and `tris` are in the frame of the mesh it was given.
struct Note {
    std::string          kind;       // long_bridge, horizontal_hole, thin_wall, ...
    bool                 warning{false};   // else a suggestion
    std::string          text;
    std::optional<Vec3d> at;         // none: about the whole part
    Vec3d                normal{Vec3d::Zero()};
    std::vector<int>     tris;       // the faces concerned, for tinting; at most 2000
    int                  face{-1};   // wall_pattern: the face of the body that can take the pattern
    // The measured figure and the limit it was judged against, where the kind has them: mm, except where the
    // body_print_check entry says degrees, mm2 or %.
    std::optional<double> value, limit;
};

// A kind of note and its severity.
struct Kind {
    const char* name;
    bool        warning;
};
std::vector<Kind> kinds();   // every kind notes() can give

struct Options {
    double overhang_angle{45};   // degrees from vertical, in (0, 90)
    double line_width{0.42};
    double bridge_max{20};       // the longest flat roof a printer bridges
    double clearance{0.2};       // the gap bodies meant to fit each other need
    bool   elephant_foot{true};  // false where the slicer already compensates it
    Vec3d  bed{Vec3d::Zero()};   // build volume; zero: the fit is not judged
};

// From the printer and print presets in force (PresetBundle::full_config()).
Options options(const DynamicPrintConfig& config);

// What would print badly in body `body` of `doc`, read off `mesh` as the caller placed it with Z up. `placement` takes
// the body's shape to the mesh's frame. Read-only. Warnings are what will fail; suggestions what would print better.
std::vector<Note> notes(const CadDocument& doc, int body, const TriangleMesh& mesh, const Transform3d& placement, const Options& options = {});

} // namespace PrintCheck
} // namespace Slic3r
