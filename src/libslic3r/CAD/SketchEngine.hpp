#ifndef slic3r_SketchEngine_hpp_
#define slic3r_SketchEngine_hpp_

#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Point.hpp"

#include <gp_Pln.hxx>
#include <gp_Ax1.hxx>
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Vec.hxx>
#include <TopoDS_Wire.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Face.hxx>
#include <cmath>
#include <ios>
#include <locale>
#include <sstream>
#include <string>
#include <vector>
#include <utility>

namespace Slic3r {

struct SketchSegment {
    enum Type { Line, Arc, Circle, Rectangle, Polygon };
    Type type{Line};
    Vec2d p0{0,0}, p1{0,0};
    Vec2d center{0,0};
    double radius{0}, start_angle{0}, end_angle{0};
    std::vector<Vec2d> points;
    template<class Archive>
    void serialize(Archive& ar) { ar(type, p0, p1, center, radius, start_angle, end_angle, points); }
};

struct SketchEntity {
    enum class Type { Line, Arc, Circle, Point, Ellipse, EllipseArc, BSpline };
    Type   type{Type::Line};
    Vec2d  p0{0,0};            // Line: start; Arc/EllipseArc: start; Circle/Point/Ellipse: center; BSpline: first pole
    Vec2d  p1{0,0};            // Line: end;   Arc/EllipseArc: end;   (unused for Circle/Point/Ellipse); BSpline: last pole
    Vec2d  center{0,0};        // Arc/Circle/Ellipse(Arc) center
    double radius{0};          // Circle/Arc radius; Ellipse(Arc): semi-major axis (a)
    double start_angle{0};     // Arc sweep start; Ellipse(Arc): parametric start angle (radians)
    double end_angle{0};       // Arc sweep end;   Ellipse(Arc): parametric end angle
    bool   construction{false};
    double rminor{0};          // Ellipse(Arc): semi-minor axis (b)
    double rotation{0};        // Ellipse(Arc): major-axis angle phi (radians, about center)
    std::vector<Vec2d> ctrl;   // BSpline: control points (poles); p0/p1 mirror first/last pole
    template<class Archive>
    void serialize(Archive& ar) {
        // Append-only: rminor/rotation added for Ellipse(Arc) (P2 Tier-B.1); ctrl for BSpline (B.2).
        ar(type, p0, p1, center, radius, start_angle, end_angle, construction, rminor, rotation, ctrl);
    }
};

struct SketchPlane {
    Vec3d origin{0,0,0};
    Vec3d normal{0,0,1};
    Vec3d x_axis{1,0,0};
    Vec3d y_axis{0,1,0};

    static SketchPlane from_face(const TopoDS_Face& face);
    static SketchPlane XY() { return {}; }
    // NOTE: XZ's stored normal (+Y) is the OPPOSITE of x_axis x y_axis (-Y). Kept as it is —
    // extrude directions and saved recipes depend on it — so anything that needs the frame's
    // own handedness takes x_axis.cross(y_axis) instead of `normal` (see make_elips).
    static SketchPlane XZ() { return {{0,0,0}, {0,1,0}, {1,0,0}, {0,0,1}}; }
    static SketchPlane YZ() { return {{0,0,0}, {1,0,0}, {0,1,0}, {0,0,1}}; }

    Vec2d project(const Vec3d& ray_origin, const Vec3d& ray_dir) const;
    Vec3d to_world(const Vec2d& pt) const;

    template<class Archive>
    void serialize(Archive& ar) { ar(origin, normal, x_axis, y_axis); }
};

struct SketchProfile {
    std::vector<Vec2d> points;
    bool closed{false};

    void clear() { points.clear(); closed = false; }
    TopoDS_Wire to_occt_wire(const SketchPlane& plane) const;

    template<class Archive>
    void serialize(Archive& ar) { ar(points, closed); }
};

// Two sketch endpoints this close are ONE joint. Shared deliberately by the viewport
// (region_loops / connected_loop / open-end detection) and by the kernel
// (entities_to_wires): the viewport is what shades a region closed and offers it for
// extrude, so the kernel MUST be able to build every loop the viewport shades. When
// these two numbers disagreed the viewport promised a closed region at 1e-3 and the
// kernel refused it at 1e-4, which extruded a solid the user never drew.
// Nothing legitimate in a mm-scale sketch is 1 um apart.
inline constexpr double kSketchJoinTol = 1e-3;   // mm

// Nearest multiple of `step` (half-way rounds away from zero, so the grid is symmetric about 0).
// step <= 0 means "no grid" and returns v untouched.
inline double snap_to_step(double v, double step)
{
    return step > 0. ? std::round(v / step) * step : v;
}
// A length for a label: at most `decimals` places, trailing zeros dropped, never "-0", always a '.'
// (a stream imbued with the classic locale ignores LC_NUMERIC, unlike snprintf, which wx points at the user's locale;
// std::to_chars is not used: its floating-point overloads need macOS 13.3).
inline std::string format_dim_number(double v, int decimals = 2)
{
    std::ostringstream os;
    os.imbue(std::locale::classic());
    os.setf(std::ios::fixed, std::ios::floatfield);
    os.precision(decimals);
    os << v;
    std::string s = os.str();
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return (s == "-0") ? std::string("0") : s;
}
inline Vec2d snap_to_grid(const Vec2d& p, double step) { return {snap_to_step(p.x(), step), snap_to_step(p.y(), step)}; }

// Effective sketch joint tolerance. ONE value for the viewport (region_loops /
// loop_report / connected_loop) and the kernel (entities_to_wires): if these ever
// disagree again, the viewport shades a region closed that the kernel refuses to
// build, which is how a sketch got extruded into the wrong solid. The document's
// own setting (CadDocument::auto_close_loops) is pushed in via set_sketch_auto_close();
// the kernel defaults to ON so headless/kernel-only callers keep welding.
double sketch_join_tol();
void   set_sketch_auto_close(bool on);

enum class SketchConstraintType {
    Fix, Coincident, Horizontal, Vertical, Distance,
    LockX, LockY, EqualLength, Parallel, Perpendicular,
    Concentric,
    Tangent, Midpoint, Symmetric, Angle,
    Radius, Diameter,
    PointOnLine,  // a point lies on a line (or at signed perpendicular distance `value`)
    PointOnObject, // a point lies on an entity edge (line -> PT_ON_LINE, circle -> PT_ON_CIRCLE)
    // Append-only: cereal serializes this enum positionally as its underlying int, so
    // inserting anywhere but the end reinterprets every constraint in every saved recipe.
    EqualRadius,
    Collinear,
    DistanceX,     // signed dx between two points (eb - ea), projected onto the sketch X axis
    DistanceY,     // signed dy between two points (eb - ea), projected onto the sketch Y axis
    SymmetricAboutY, // mirror across the sketch's vertical axis (x = 0); axis is implicit
    SymmetricAboutX, // mirror across the sketch's horizontal axis (y = 0); axis is implicit
    // A REFERENCE quote: a dimension the sketch already fixes, kept to report its value. The solver ignores it. The measured
    // kind and orientation travel in `rc` (kind * 3 + orient), `value` is the last measurement. Always stored AFTER the real
    // constraints, so it never moves the index of one ("dim:<k>" names, formulas).
    Reference
};

// Constraint on a SketchProfile, referencing profile point indices (a,b,c,d).
// `value` carries the target for Distance/LockX/LockY (ignored otherwise).
struct SketchConstraintDef {
    SketchConstraintType type{SketchConstraintType::Coincident};
    int    a{-1}, b{-1}, c{-1}, d{-1};
    double value{0.0};
    template<class Archive> void serialize(Archive& ar) { ar(type, a, b, c, d, value); }
};

// Which point of an entity a constraint reference names.
//   P0 = SketchEntity::p0 (Line start / Point position)
//   P1 = SketchEntity::p1 (Line end)
//   Center = SketchEntity::center (Arc/Circle center)
enum class SketchPointRole { P0, P1, Center };

// Constraint on coexisting SketchEntity objects (Fase 4.2). Each reference is an
// (entity index, point role) pair. Point-form constraints
// (Fix/Coincident/Horizontal/Vertical/Distance/LockX/LockY) use refs A and B as
// individual points. Segment-form constraints (Parallel/Perpendicular/EqualLength)
// use entity indices `ea`/`eb` as whole line segments (their P0->P1); roles are
// ignored for those. `value` carries the target for Distance/LockX/LockY.
struct SketchEntityConstraintDef {
    SketchConstraintType type{SketchConstraintType::Coincident};
    int             ea{-1}, eb{-1};                     // entity indices
    SketchPointRole ra{SketchPointRole::P0};            // role within ea
    SketchPointRole rb{SketchPointRole::P0};            // role within eb
    double          value{0.0};
    int             ec{-1};                             // third entity ref (Symmetric axis)
    SketchPointRole rc{SketchPointRole::P0};            // role within ec
    // While a committed sketch is edited: this constraint's index in it, -1 for a new one. Not saved. It is what
    // CadDocument::carry_dimensions() moves a dimension's name and binding by.
    int             origin{-1};
    template<class Archive> void serialize(Archive& ar) { ar(type, ea, eb, ra, rb, value, ec, rc); }
};

// Implicit references every sketch has, addressable from a constraint's ea/eb/ec without
// existing as SketchEntity objects. NEGATIVE so they cannot collide with an entity index;
// -1 is already "unset" and stays that way. Values are serialized inside existing int
// fields, so they are append-only in spirit: never renumber these.
constexpr int kSketchRefOrigin = -2;   // the sketch origin point (0,0)
constexpr int kSketchRefAxisX  = -3;   // the sketch X axis, through the origin, +X
constexpr int kSketchRefAxisY  = -4;   // the sketch Y axis, through the origin, +Y

inline bool is_sketch_ref(int ei) { return ei <= kSketchRefOrigin; }

// How many real endpoints a type exposes, and which roles they are. p1 is UNUSED for
// Circle/Point/Ellipse (SketchEntity::p1 above) and reads (0,0) — walking {P0,P1} blindly
// over those invents a phantom endpoint at the origin, which for a pair of Points always
// wins a closest-pair search at distance 0 and binds a role the solver silently refuses.
int  sketch_entity_ends(const SketchEntity& e, std::pair<SketchPointRole, Vec2d> out[2]);
bool sketch_closest_ends(const SketchEntity& A, const SketchEntity& B,
                         SketchPointRole& ra, SketchPointRole& rb, Vec2d& pa, Vec2d& pb);

// Where a CLOSED loop fails to bound one region, although every joint meets: two of its
// entities touch somewhere other than a joint they share (the loop crosses itself), or a joint
// where the curve turns straight back along itself (a cusp: an arc leaving a line tangent to it
// but heading the other way). Either makes a face OCCT accepts and then builds an invalid solid
// from. `order` lists the loop's entity indices in traversal order, as the chainer found them.
// Lines and arcs are judged exactly; a loop holding any other kind is not judged (false).
// On true, `at` is the offending point in sketch coordinates.
bool sketch_loop_defect(const std::vector<SketchEntity>& ents, const std::vector<int>& order, Vec2d& at);

// Why an entity-constraint pick is refused. The caller maps a reason to a localized string;
// the planner itself stays translation-free.
enum class ConstraintReject {
    None, NeedOneEntity, NeedTwoEntities, NeedALine, NeedTwoLines,
    NeedTwoRounds, NeedTangentPair, NeedJoinablePoints, NeedMeasurablePoints,
    // The following are not in the GUI's current switch but are the faithful outcomes of
    // its remaining branches; they need a reason too or the caller cannot tell them apart.
    NeedPointAndLine,     // Midpoint: one Point + one Line
    NeedTwoPointsOrLines, // Symmetric / SymmetricAboutX/Y: two Points or two Lines
    NeedAxisLine,         // Symmetric: e2 must be a Line to act as the axis
    NeedRound,            // Radius/Diameter: a Circle or Arc
    Unsupported           // entity-constraint path has no binding for this type
};

struct ConstraintPlan {
    enum class Kind { Reject, Apply, AskValue };
    Kind                                   kind{Kind::Reject};
    ConstraintReject                       reason{ConstraintReject::None};
    // Apply/AskValue only: the defs to commit. One element for every ordinary type, TWO for
    // Symmetric/SymmetricAboutX/Y on two lines (P0/P0 and P1/P1), matching the GUI's builds.
    std::vector<SketchEntityConstraintDef> defs{};
    double                                 prefill{0.0};   // AskValue only: the value to show pre-filled
};

// Pure: no wx, no translation, no UI. The caller maps `reason` to a localized string.
// e2 is the axis-line pick Symmetric needs (def.ec); every other type ignores it.
ConstraintPlan plan_entity_constraint(const std::vector<SketchEntity>& ents,
                                      int e0, int e1, int e2, SketchConstraintType type);
// Write the value for a planned constraint into every def. The planner's prefill, and the value a
// person types, are in display units; Angle is the one type stored otherwise (degrees shown,
// radians stored).
void write_plan_value(std::vector<SketchEntityConstraintDef>& defs, double v);

// Solve a bare entity list in place against entity-form constraints. Shared by
// CadDocument::solve_sketch_feature (committed features) and the in-session GUI
// sketch tool (live solving as dimensions/constraints are added). Returns true on
// convergence; an empty constraint list is a no-op that returns true.
bool solve_sketch_entities(std::vector<SketchEntity>& entities,
                           const std::vector<SketchEntityConstraintDef>& constraints);

class SketchEngine
{
public:
    // Throws on a zero vector, for which OCCT returns a degenerate solid.
    static TopoDS_Shape make_prism(const TopoDS_Shape& base, const gp_Vec& vec);
    static TopoDS_Shape make_extrude(const TopoDS_Wire& wire, const SketchPlane& plane,
                                     double length, bool symmetric = false, double taper_deg = 0.0);
    static TopoDS_Shape make_extrude(const TopoDS_Face& face, const SketchPlane& plane,
                                     double length, bool symmetric = false, double taper_deg = 0.0);
    // Asymmetric two-sided prism: extrude the wire's face by `up` along +normal and `down`
    // along -normal, fused into one solid. up/down are non-negative magnitudes.
    // Tapered (draft) extrude of a planar wire: the top profile is the base wire offset in its
    // plane by length*tan(taper_deg), lofted from base to top. Falls back to a straight prism on
    // any failure (self-intersecting offset / loft error). taper_deg>0 widens the top.
    static TopoDS_Shape make_extrude_taper(const TopoDS_Wire& wire, const SketchPlane& plane,
                                           double length, double taper_deg);
    static TopoDS_Shape make_extrude_two_sided(const TopoDS_Wire& wire, const SketchPlane& plane,
                                               double up, double down);
    static TopoDS_Shape make_extrude_two_sided(const TopoDS_Face& face, const SketchPlane& plane,
                                               double up, double down);
    static TopoDS_Shape make_extrude_face(const TopoDS_Face& face, const SketchPlane& plane,
                                          double length, bool symmetric = false, double taper_deg = 0.0);

    // Extrude a set of imported rigid regions (Text/SVG). Each region is
    // contour[0]=outer loop + contour[1..]=hole loops, in plane (u,v) mm. Builds
    // one planar face-with-holes per region, extrudes it, and fuses all region
    // solids into a single shape. Empty/degenerate contours are skipped.
    static TopoDS_Shape make_extrude_regions(
        const std::vector<std::vector<std::vector<Vec2d>>>& regions,
        const SketchPlane& plane, double length, bool symmetric = false);

    // Revolve the closed profile wire about `axis` (world) by angle_deg; a negative angle sweeps
    // the other way (Flip). The profile must lie to one side of the axis (Onshape rule): one that
    // straddles it sweeps through itself, and that is refused rather than returned broken.
    static TopoDS_Shape make_revolve(const TopoDS_Wire& wire, const gp_Ax1& axis, double angle_deg = 360.0);

    // Sweep a planar profile wire along a path (spine) wire. The profile is turned
    // into a face and swept with BRepOffsetAPI_MakePipe, which keeps the profile
    // perpendicular to the spine along its length. The path may be open or closed;
    // for a clean solid the path's first point should sit on/near the profile plane.
    static TopoDS_Shape make_sweep(const TopoDS_Wire& profile, const TopoDS_Wire& path);
    // Sweep along a helix whose axis is `binormal`: the profile keeps its angle to that axis the
    // whole way round, as a spring's or a thread's wire does (BRepOffsetAPI_MakePipeShell with a
    // fixed binormal). The moving frame of the sweep above turns a profile about a helix, so a
    // square wire would twist on its way up.
    static TopoDS_Shape make_sweep(const TopoDS_Wire& profile, const TopoDS_Wire& path, const gp_Dir& binormal);

    // Loft a solid through 2+ closed profile wires (each on its own plane), in the
    // given order. ruled=true => straight (ruled) sections; false => smooth (C2).
    // start_cond / end_cond: 0 = Contact, 1 = Normal to profile (smooth lofts only). Normal adds an
    // auxiliary section a fraction `strength` of the gap to the neighbouring profile, along the
    // profile's own plane normal, so the interpolated surface leaves perpendicular to the profile.
    static TopoDS_Shape make_loft(const std::vector<TopoDS_Wire>& profiles, bool ruled,
                                  int start_cond = 0, int end_cond = 0, double strength = 0.25);

    // Loft that ends (or starts) in a single point: `profiles` are the wire sections, `apex_first` / `apex_last` a vertex placed
    // before the first / after the last of them (a pyramid or a cone tip).
    static TopoDS_Shape make_loft_to_point(const std::vector<TopoDS_Wire>& profiles, bool ruled,
                                           const gp_Pnt* apex_first, const gp_Pnt* apex_last);

    // Skin `profiles` WITHOUT end caps -> an open shell (sheet). Same as make_loft but the
    // ThruSections solid flag is false. // ponytail: a sibling instead of a bool param, so no
    // existing call site changes.
    static TopoDS_Shape make_loft_surface(const std::vector<TopoDS_Wire>& profiles, bool ruled);

    static TopoDS_Shape make_pocket(const TopoDS_Wire& wire, const SketchPlane& plane,
                                    const TopoDS_Shape& target, double depth);

    static TriangleMesh tessellate(const TopoDS_Shape& shape,
                                   double linear_deflection = 0.01,
                                   double angular_deflection = 0.5);

    static TriangleMesh tessellate(const TopoDS_Shape& shape,
                                   std::vector<int>& tri_face,
                                   double linear_deflection = 0.01,
                                   double angular_deflection = 0.5);

    static TopoDS_Wire entities_to_wire(const std::vector<SketchEntity>& entities,
                                        const SketchPlane& plane,
                                        bool closed_only = false);

    // Every loop the sketch holds, in the order each loop's FIRST entity appears in
    // `entities`. A Circle or Ellipse is a loop on its own; Line/Arc/EllipseArc/BSpline
    // entities are grouped into loops by shared endpoints. An OPEN chain is returned too —
    // a sweep path is legitimately open, so open-ness is not an error here — unless
    // `closed_only` is true, in which case an open chain is DISCARDED (skipped, not an
    // error). Empty vector = nothing usable; the caller decides whether that is an error.
    // `loop_entities`, when given, receives for each returned wire the indices (into `entities`) of the
    // entities that make it: what lets a caller pick ONE closed loop of a sketch rather than the sketch.
    static std::vector<TopoDS_Wire> entities_to_wires(const std::vector<SketchEntity>& entities,
                                                      const SketchPlane& plane,
                                                      bool closed_only = false,
                                                      std::vector<std::vector<int>>* loop_entities = nullptr);

    // A planar face from a set of coplanar loops: the largest-area loop is the outer boundary
    // and every other loop is a hole in it. Throws std::runtime_error with a message naming the
    // problem when the loops do not describe one such region.
    // Every closed region of a set of loops, as faces: a loop inside another one is a hole of the region around it, a loop inside
    // a hole is a region of its own again (even depth = region, odd depth = hole). Unlike wires_to_face, disjoint regions are fine.
    static std::vector<TopoDS_Face> wires_to_faces(const std::vector<TopoDS_Wire>& wires, const SketchPlane& plane);
    // Sketches whose curves meet in T-junctions (a line ending on a circle or on the middle of another line / arc, as in a belt
    // around two pulleys) do not break into closed chains: the circle belongs to several regions at once. For those the regions
    // are the faces of the planar subdivision. Only lines, arcs and circles take part; any other entity answers false.
    // Also true when two curves CROSS (a triangle over an ellipse): the sketch is then a set of overlapping loops, not disjoint ones, and
    // the regions a user can point at are the cells of the subdivision (5 of them for a triangle crossing an ellipse), not the loops.
    static bool arrangement_needed(const std::vector<SketchEntity>& entities);
    // One cell of the subdivision as exact sketch entities (lines, arcs, ellipse arcs; a whole circle / ellipse when a cell is bounded by
    // one): `outer` is its boundary, `holes` the boundaries of the regions inside it. Pieces of a cell meet end to end, so a cell is an
    // ordinary closed loop to everything downstream (Extrude of the entity subset, preview, centroid).
    struct SketchCell {
        std::vector<SketchEntity>              outer;
        std::vector<std::vector<SketchEntity>> holes;
    };
    static std::vector<SketchCell> arrangement_cells(const std::vector<SketchEntity>& entities, const SketchPlane& plane);
    // The bounded regions of the subdivision as faces, holes by the same even / odd rule as wires_to_faces (a region wholly
    // inside another region's boundary is its hole).
    static std::vector<TopoDS_Face> arrangement_faces(const std::vector<SketchEntity>& entities, const SketchPlane& plane);
    static TopoDS_Face wires_to_face(const std::vector<TopoDS_Wire>& wires,
                                     const SketchPlane& plane);

    static std::vector<SketchEntity> mirror_entities(
        const std::vector<SketchEntity>& src, const Vec2d& a, const Vec2d& b);

    // Offset a sketch by `d`, PRESERVING CHAINS. Entities joined by shared endpoints are
    // offset together and their seams repaired (miter join), so a closed profile comes back
    // closed and can still be extruded; per-entity offsetting cannot do that. Sign convention:
    // +d moves each curve to the LEFT of its direction of travel, which for a CCW closed loop
    // is inward; a full circle counts as CCW, so +d shrinks it. Ellipses and splines are not offset (a parallel of either is not the same
    // kind of curve) and are dropped from the result.
    static std::vector<SketchEntity> offset_entities(
        const std::vector<SketchEntity>& src, double d);

    // Rigid-transform array. Returns the (count-1) copies for instance i=1..count-1
    // (the originals in `src` are NOT included). Each copy i is `src` rigidly
    // transformed by: rotate by i*angle_step about `pivot`, then translate by i*step.
    //   Rectangular/linear array: angle_step = 0, step = spacing*direction (pivot unused).
    //   Polar array:              step = (0,0), angle_step = sweep/count, pivot = centre.
    // Orientation-preserving, so arc/ellipse parametric angles shift by i*angle_step.
    static std::vector<SketchEntity> array_entities(
        const std::vector<SketchEntity>& src, int count,
        const Vec2d& step, double angle_step, const Vec2d& pivot);

    // General affine transform (move / rotate / scale), applied IN PLACE: returns
    // the SAME entities (same count and order), each mapped by
    //   p -> pivot + scale * R(angle) * (p - pivot) + move
    // (radii scale by |scale|; arc/ellipse parametric/rotation angles shift by
    // `angle`). Unlike array_entities this mutates the subjects rather than adding
    // copies. Move: angle=0, scale=1. Rotate-in-place: move=(0,0), scale=1,
    // pivot=centroid. Scale: angle=0.
    static std::vector<SketchEntity> transform_entities(
        const std::vector<SketchEntity>& src,
        const Vec2d& move, double angle, double scale, const Vec2d& pivot);

    static bool fillet_lines(const SketchEntity& a, const SketchEntity& b, double r,
                             SketchEntity& a_out, SketchEntity& b_out, SketchEntity& arc_out);

    // Symmetric chamfer between two lines meeting at a corner: trims each line back
    // by setback distance `d` from the shared corner and returns the connecting
    // straight segment (seg_out) in place of the corner. a_out/b_out are the trimmed
    // lines; seg_out goes seg_out.p0 (on a) -> seg_out.p1 (on b). False if the lines
    // are parallel or `d` overruns either line.
    static bool chamfer_lines(const SketchEntity& a, const SketchEntity& b, double d,
                              SketchEntity& a_out, SketchEntity& b_out, SketchEntity& seg_out);

    static bool trim_entity(SketchEntity& e, const std::vector<SketchEntity>& others,
                            const Vec2d& pick);

    static bool extend_entity(SketchEntity& e, const std::vector<SketchEntity>& others,
                              const Vec2d& pick);

    // Trim as every CAD does it: `e` is cut at each crossing with `others` and only the piece under `pick` goes, so a line crossed
    // twice leaves two lines. `out` is the surviving pieces, in order along `e` (empty = the whole entity goes: nothing crosses it).
    // For each piece: whether it still has `e`'s original start / end, and for a cut end the index into `others` of the entity that
    // cut it (-1 for an original end), so the caller can keep the cut point on that entity.
    struct TrimPiece {
        SketchEntity ent;
        bool has_p0{false}, has_p1{false};   // the piece starts / ends where `e` did
        int  cutter_p0{-1}, cutter_p1{-1};   // else: the entity (in `others`) that made this end
    };
    static bool trim_split(const SketchEntity& e, const std::vector<SketchEntity>& others, const Vec2d& pick,
                           std::vector<TrimPiece>& out);
    // Split a line or an arc in two at the point of it nearest `pick` (two pieces, the first keeps the start, the second the end,
    // out[0].ent.p1 == out[1].ent.p0 is the cut). False for any other type, or when the pick is on an end (nothing to split).
    static bool split_at(const SketchEntity& e, const Vec2d& pick, std::vector<TrimPiece>& out);

    // Build a cubic-Bezier G1 bridge (as a BSpline entity, 4 poles) connecting endpoint
    // `a_end` of `a` to endpoint `b_end` of `b` (0 = start/p0 side, 1 = end/p1 side).
    // Tangent-continuous with both entities where the endpoint tangent is defined.
    static SketchEntity make_bridge(const SketchEntity& a, int a_end,
                                    const SketchEntity& b, int b_end);
};

// Free endpoints of a sketch: the sketch-space points where a chain fails to close.
// Same weld tolerance as the wire build, so it can never contradict it.
std::vector<Vec2d> sketch_open_ends(const std::vector<SketchEntity>&, const SketchPlane&);

} // namespace Slic3r

#endif // slic3r_SketchEngine_hpp_
