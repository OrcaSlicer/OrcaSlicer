#ifndef slic3r_DesignSketchTool_hpp_
#define slic3r_DesignSketchTool_hpp_

#include "libslic3r/Point.hpp"
#include <limits>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/CadDocument.hpp"   // CadBody for per-body solid picking
#include <TopoDS_Shape.hxx>
#include "libslic3r/CAD/SketchInference.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/GLSelectionRectangle.hpp"   // left-drag rubber band over the committed bodies
#include <Eigen/Core>
#include <array>
#include <cstddef>
#include <wx/event.h>
#include <functional>
#include <map>
#include <optional>
#include "libslic3r/Color.hpp"
#include <math.h>
#include <vector>
#include <set>
#include <string>
#include <map>
#include <utility>
#include <algorithm>

class wxPoint;

namespace Slic3r {

class TriangleMesh;   // fwd (libslic3r) — solid-pick mesh, non-owning pointer
class GLVolumeCollection;

namespace GUI {

class GLCanvas3D;
struct Camera;    // fwd — move_gizmo_arm() sizes the gizmo from the current zoom

// Onshape-style sketch session. `begin` enters a session on a plane; the active
// drawing tool (Mode) can be switched mid-session via `set_tool` while entities
// accumulate. `finish` commits the whole entity list as one sketch feature;
// `cancel` aborts. Constrain is a separate legacy mode that operates on a
// committed profile's points (entity constraints land in a later chunk).


// ONE colour means SELECTED — a face, an edge, a vertex, a whole body, a 2D sketch region.
// Nothing else on screen may wear it. Before this there were four near-identical cyans plus a
// constant still named sel_gold that had long since become cyan, and the UNSELECTED region fill
// was blue (0.30,0.60,1.0) — one shade from the selected one — so an ordinary region read as
// picked. Selection is a state, not a decoration: it gets its own colour and keeps it.
inline ColorRGBA design_selection_color(float alpha = 1.0f)
{
    return ColorRGBA(0.20f, 0.85f, 1.00f, alpha);
}
// Unselected geometry — 2D regions and faces — is neutral translucent grey, so the only
// coloured thing in the viewport is the thing you picked.
inline ColorRGBA design_idle_face_color()
{
    return ColorRGBA(0.72f, 0.76f, 0.80f, 0.14f);
}

// A convex piece of the square drawn on planes[plane].
struct PlanePiece
{
    int                plane;
    std::vector<Vec3d> corners;
};
// The squares of half-extent `half` centred on `planes`' origins, cut where they cross one another
// and ordered back to front for an eye at `eye` (perspective) or looking along `forward`
// (orthographic). Translucent planes that cross cannot be drawn in any per-plane order: each is
// partly in front of and partly behind the others. Drawn piece by piece in this order, each one
// tints only what is behind it.
std::vector<PlanePiece> planes_back_to_front(const std::vector<SketchPlane>& planes, double half,
                                             const Vec3d& eye, const Vec3d& forward, bool perspective);

// The square a reference plane is drawn as, given as the frame at its centre, half-extent `half`.
// The base planes XY, XZ and YZ (`base` 0, 1, 2) sit in the octant (+X, -Y, +Z), the one all three
// names face, reference_square_gap(half) clear of the two axes bounding each, so the three never cross
// and the axes run between them. Any other base (a datum) stays centred on its own origin. The frame is the same
// plane moved within itself, so planes_back_to_front and pick_reference_square take it unchanged.
SketchPlane reference_square(const SketchPlane& plane, int base, double half);
inline double reference_square_gap(double half) { return 0.25 * half; }
// The corners of the box around a base square's label, in the square: inset from its (+x, +y) corner and
// written along the square's x axis with its y axis up, so it turns with the plane. The box the hit
// test takes for the label: round the strokes render_base_pick draws, from the same layout, with a
// margin to aim at.
std::array<Vec3d, 4> reference_label_box(const SketchPlane& square, double half, const std::string& text);
// The nearest of `squares` (half-extent `half`) the ray from `from` along `dir` crosses, or -1.
int pick_reference_square(const std::vector<SketchPlane>& squares, double half, const Vec3d& from, const Vec3d& dir);

class DesignSketchTool {
public:
    enum class Mode { Select, Dimension, Polyline, Line, CornerRect, CenterRect, ObliqueRect,
                      RoundedRect, CenterCircle, TwoPointCircle, Point,
                      ThreePointCircle, ThreePointArc, TangentArc, CenterArc, Slot, ArcSlot, Polygon,
                      Ellipse, EllipseArc, BSpline,
                      // In-canvas edit-op TOOLBAR tools (drag-arrow + label, no numeric card):
                      Fillet, Chamfer, Offset, Mirror,
                      // Standalone scissors: click a segment to trim/extend it (immediate, no card):
                      Trim, Extend,
                      // In-canvas transform TOOLBAR tools (pick targets + drag handle/label, no card):
                      Move, Rotate, Scale, Array, PolarArray,
                      // In-canvas bounding-box transform for imported Text/SVG art:
                      TransformArt,
                      Constrain,
                      Split };
    // Which tool is armed, and how many anchors it has down. Read-only, for the offer ladder:
    // "the menu armed the verb I chose" is otherwise unassertable, and a menu walk that lands one
    // item off arms a NEIGHBOURING tool and then grades whatever that drew. ekt9.
    Mode mode() const { return m_mode; }
    int  pending_points() const { return int(m_points.size()); }
    // Picks the armed tool is holding that are not yet an entity or a constraint: the Dimension
    // tool's first anchor, an edit-op's or a transform's subjects, Constrain's picks. Together
    // with pending_points() they are CadLevel::Gesture, so Esc drops them and keeps the tool.
    bool has_pending_picks() const {
        return m_dim_has0 || m_dim_draft_on || m_op_a >= 0 || !m_tf_targets.empty() || m_pick0 >= 0 || m_sel_a >= 0;
    }
    bool gesture_pending() const { return !m_points.empty() || has_pending_picks(); }
    // Enter while an edit-op or a transform is ready: apply it, as a one-value field's Enter does
    // (an array's two fields leave it pending). False when nothing is pending, so the key can fall
    // through to the tab's ✓.
    bool confirm_pending();
    bool end_chain();            // Polyline / Spline: finish the open chain as drawn
    void emit_step_hint();   // fires on_step_changed when the step actually moved
    // Is an in-canvas value field open? While one is, the canvas is frozen and every letter is
    // swallowed — the single most common reason a driven gesture "does nothing".
    bool value_field_open() const { return m_awaiting_length; }
    bool is_edit_op_mode() const { return m_mode == Mode::Fillet || m_mode == Mode::Chamfer ||
                                          m_mode == Mode::Offset || m_mode == Mode::Mirror; }
    bool is_transform_mode() const { return m_mode == Mode::Move || m_mode == Mode::Rotate ||
                                            m_mode == Mode::Scale || m_mode == Mode::Array ||
                                            m_mode == Mode::PolarArray; }
    // Creation tools that get draw-then-edit: on commit the new entity/feature is selected
    // and its primary value editor opens. Line is handled inline (its own length field);
    // Polyline/BSpline/Point have no single primary value, so they opt out.
    bool is_creation_autoedit_mode() const {
        switch (m_mode) {
        case Mode::Line:
        case Mode::CornerRect: case Mode::CenterRect: case Mode::ObliqueRect:
        case Mode::RoundedRect: case Mode::CenterCircle: case Mode::TwoPointCircle:
        case Mode::ThreePointCircle: case Mode::ThreePointArc: case Mode::TangentArc:
        case Mode::CenterArc: case Mode::Slot: case Mode::ArcSlot: case Mode::Polygon:
        case Mode::Ellipse: case Mode::EllipseArc:
            return true;
        default: return false;
        }
    }
    // The host (DesignCanvas) flags the canvas frozen while an inline value editor is open,
    // so a stray click/move can't draw under the floating field. Reuses m_awaiting_length
    // (Line's existing freeze flag) as the single "inline editor open" gate.
    void set_inline_busy(bool b) { m_awaiting_length = b; if (!b) m_drawn_field = false; }
    // The value field about to open belongs to the shape just drawn: what is typed there is part of drawing it.
    void note_drawn_field() { m_drawn_field = true; }
    // The direction a line drawn from `anchor` toward `raw` takes (the snaps' answer, as the next click would give it).
    Vec2d snapped_direction(const Vec2d& anchor, const Vec2d& raw) const { bool locked = false; return snap_dir(anchor, raw, locked); }
    bool inline_busy() const { return m_awaiting_length; }   // true while a value field is open
    // Does the live session hold anything a cancel would throw away? Escape must not silently
    // destroy drawn geometry; the panel asks this before treating Escape as "discard sketch".
    bool live_sketch_has_work() const { return !m_entities.empty(); }

    // Clicking the same sub-element again escalates to the whole body. That is right for free
    // picking and WRONG while a card has armed a face/edge pick: the card says "click a FACE",
    // the user clicks the face it is already showing, and the escalation turns it into a
    // whole-body pick that the armed capture then rejects. The host turns this off for as long
    // as a pick is armed.
    void set_escalate_on_repick(bool on) { m_escalate_repick = on; }

    // SELECT filter: which kinds a click or hover may take. A filtered-out kind is skipped, not
    // refused: with Vertex off, the pointer at a corner takes the edge (or the face) under it.
    struct PickFilter { bool face{true}, edge{true}, vertex{true}; };
    void              set_pick_filter(const PickFilter& f) { m_pick_filter = f; }
    const PickFilter& pick_filter() const { return m_pick_filter; }
    // Click mode. false (default): re-clicking the same thing escalates to the whole body. true:
    // re-clicking within a few pixels steps through every candidate under the pointer, nearest first.
    void set_click_cycle(bool on) { m_click_cycle = on; }
    bool click_cycle() const { return m_click_cycle; }

    // Select Other. A press held ~0.5 s without moving more than 4 px asks for the list (take_hold, polled
    // by the canvas each frame); the press is then consumed, so its release is no click.
    bool pick_waiting() const { return m_pick_pending; }
    // Type-first length: with a line's first point down and the pointer elsewhere, a typed digit completes the segment
    // at the pointer and opens its Length field with that character already in it. False when nothing is pending.
    // A digit typed with the first point of a shape down completes the shape at the cursor and types into its first value field
    // (a line: the length; a rectangle: the width; a circle: the radius ...), then the rest of its fields follow.
    bool begin_typed_length(char c);
    std::function<void(const std::string&)> on_inline_seed;
    // Double-click on a picked body edge: extend the selection over the edges that continue it tangentially
    // (within 2 degrees) — the whole smooth loop. False when the edge has no tangent neighbour.
    bool select_tangent_loop();
    bool take_hold(int& x, int& y);
    std::vector<std::string> open_other(GLCanvas3D& canvas, int x, int y);   // fills the list, returns its row labels
    void hover_other(int i);    // preview row i (-1 clears)
    void choose_other(int i);   // take row i
    bool constrain_value_anchor(wxPoint& out) const; // screen anchor over the picked constrain geometry

    // 3D sketch (slices 8b input + 8c snapping): click points in space. The cursor rides a virtual
    // plane through the last point whose normal is the chosen world axis (Tab cycles X/Y/Z), and
    // snaps to body vertices, edge midpoints and circle centres within a screen-px tolerance.
    void begin_sketch3d(const Vec3d& start, std::vector<Vec3d> snap_targets);
    void end_sketch3d() { m_s3_active = false; m_s3_pts.clear(); m_s3_targets.clear(); }
    bool sketch3d_active() const { return m_s3_active; }
    // Tab / Enter / Backspace / Esc / S. True when the key was consumed.
    bool sketch3d_key(int key);
    std::function<void(const std::vector<Vec3d>&, bool smooth)> on_sketch3d_done;
    std::function<void()>                                       on_sketch3d_cancel;
    std::function<void(int axis, int npoints, bool smooth)>     on_sketch3d_state;

    void begin(const SketchPlane& plane, Mode mode = Mode::Polyline);
    // Re-open a committed entity sketch for full in-canvas editing: load its entities +
    // driving constraints, re-detect the polygon/rect/slot grouping, and live-solve. The
    // caller re-commits via finish() (the panel replaces the feature, see m_edit_index).
    void begin_edit(const std::vector<SketchEntity>& entities,
                    const std::vector<SketchEntityConstraintDef>& constraints,
                    const SketchPlane& plane);
    // Drop rigid 2D art (Text / SVG outlines) INTO the live sketch as ordinary line entities,
    // so it joins the sketch being drawn instead of committing a separate Sketch feature.
    // `regions` are loops in PLANE coordinates; every closed loop becomes a closed polyline, so
    // the result is editable, constrainable and extrudable like anything else drawn by hand —
    // unlike imported_regions, which are rigid and carry no solver entities.
    // Returns false when no session is live, so the caller can fall back to a new feature.
    bool add_imported_regions(const std::vector<std::vector<std::vector<Vec2d>>>& regions);
    void set_tool(Mode mode);                 // switch tool, keep accumulated entities
    void set_construction(bool c) { m_construction = c; }
    // Face push/pull: the extrude arrow may be dragged past the face into the body (negative depth).
    void set_extrude_signed(bool on) { m_ex_signed = on; }
    // Grid snap: draw tools land on multiples of `step` (mm) in sketch (u,v). Inference snaps and
    // Shift (the existing "no snapping" modifier) take priority over it.
    void set_grid_shown(bool on, double step) { m_grid_on = on; m_grid_step = step; }   // show the grid, and its step
    // A new sketch's first entity: a construction point on the sketch origin, held there, for Fix / Coincident / dimensions to pick.
    void add_origin_reference();
    // The index of the sketch's origin point (a Point held on the origin), adding it when the sketch has none: what the Dimension
    // tool measures from when the bare origin is clicked. -1 when no sketch is open.
    int ensure_origin_point();
    // The same for a sketch axis: a construction line lying on the X (or Y) axis from the origin, added when the sketch has none. The
    // Dimension tool measures a point's distance to it. -1 when no sketch is open.
    int ensure_axis_line(bool y_axis);
    // Take entities from outside the sketch (the edges of the model it sits on) in as REFERENCE geometry: construction, and held where
    // they are, so new geometry can be constrained to them. One already in the sketch is skipped. Returns how many were added.
    int add_reference_entities(const std::vector<SketchEntity>& ents);
    // Is this sketch nothing but that point? Then there is nothing to commit.
    static bool is_only_origin_reference(const std::vector<SketchEntity>& ents, const std::vector<SketchEntityConstraintDef>& cons);
    void set_grid_magnet(bool on) { m_grid_snap = on; }                               // points snap to the grid, shown or not (set_grid_snap)
    void set_polygon_sides(int n) { m_polygon_sides = (n < 3 ? 3 : n); }
    void set_polygon_circumscribed(bool c) { m_polygon_circumscribed = c; }
    void finish();                            // emit accumulated entities, end session
    void cancel();
    bool is_active() const { return m_active; }
    bool has_entities() const { return !m_entities.empty(); }
    bool on_mouse(wxMouseEvent& evt, GLCanvas3D& canvas);
    // Right-click on a draw tool: true when an in-progress anchor was abandoned, false when
    // there was nothing to abandon — and false is what lets the offer menu open. ghcz.
    bool right_abandon();
    // Replays and clears the right press on_mouse kept for the camera: true if the tool used it as
    // a gesture terminator (end a polyline chain, abandon an anchor), so no offer opens.
    bool take_right_click(GLCanvas3D& canvas);
    void drop_right_click() { m_right_press.reset(); }
    void render(GLCanvas3D& canvas);
    // The in-canvas value field, drawn by render() before any early return. Owned by
    // DesignCanvas; null until it sets it. Not a window — see SketchInlineEditor.hpp.
    class SketchInlineEditor* inline_editor{nullptr};
    // The canvas's own overlays (its status and readout chips), drawn in this tool's ImGui pass.
    std::function<void()> render_overlays;

    // Persistent committed sketches to draw even when no session is active (e.g. an
    // un-consumed sketch left visible after its extrude is removed). Each carries its
    // own plane. render() draws these as translucent faces + outlines.
    struct DisplaySketch { std::vector<SketchEntity> entities; SketchPlane plane; int feature{-1}; };
    void set_display_sketches(std::vector<DisplaySketch> ds) { m_display_sketches = std::move(ds); }
    void set_highlight_sketches(std::vector<std::pair<int, ColorRGBA>> hl) { m_hl_sketches = std::move(hl); }
    // Solid pick is resolved on LeftUp (see on_mouse): consuming the press broke orbit/pan.
    int  m_pick_press_x = 0;
    int  m_pick_press_y = 0;
    bool m_pick_pending = false;

    bool has_display() const { return m_active || !m_display_sketches.empty()
                                      || (m_solid_bodies != nullptr && !m_solid_bodies->empty())
                                      || !m_datum_planes.empty()
                                      || m_show_planes || m_show_axes
                                      || m_s3_active || m_ex_active || m_mv_active || m_fl_active
                                      || m_hl_active || m_th_active || m_sh_active
                                      || m_dr_active || m_ct_active || m_dz_active || m_dbp_active || m_hx_active || m_rb_active; }

    // View helpers: the 3 world origin planes (XY/XZ/YZ) and the world axis triad, each
    // shown/hidden by a toggle (keys P / A). Off by default so the idle scene stays clean.
    void set_show_planes(bool s) { m_show_planes = s; }
    void set_show_axes(bool s)   { m_show_axes = s; }
    bool show_planes() const { return m_show_planes; }
    bool show_axes() const   { return m_show_axes; }

    // Solid topology selection on the committed bodies: clicking a solid cycles
    // whole-solid -> face -> edge (Onshape-style) to target fillet/chamfer/extrude. With
    // multiple bodies the pick resolves WHICH body was hit (per-triangle body id).
    // Appended, never reordered: DesignPanel maps this to a level int (Whole=1, Face=2,
    // Edge=3, Vertex=4) and the offer table keys off it.
    enum class SolidSel { None, Whole, Face, Edge, Vertex };
    // Point the tool at the current bodies + their concatenated tessellation (non-owning;
    // pass nullptr to clear). Call after each recompute — selection resets (ids invalidate).
    // tri_face = per-triangle face id within its body; tri_body = per-triangle body index.
    void set_solid_pick(const std::vector<CadBody>* bodies, const TriangleMesh* mesh,
                        const std::vector<int>* tri_face, const std::vector<int>* tri_body,
                        const std::vector<bool>* visible = nullptr,
                        const std::vector<Transform3d>* xform = nullptr);
    // Body-focus picking: >=0 restricts every pick to that one body, so a face behind
    // another solid is reachable without hiding anything. -1 = no restriction.
    // Survives set_solid_pick() — it is owned by the panel, not by the mesh feed.
    void set_pick_only_body(int b) { m_pick_only_body = b; }
    // Off while the bodies themselves are hidden (a dress-up previewing its result alone), so
    // their edges do not float over the preview.
    void set_body_edges_hidden(bool h) { m_body_edges_hidden = h; }
    void clear_solid_selection();
    // Resample the edges of each body whose shape changed and drop those of bodies that are gone.
    // Also expires a pick or hover on a rebuilt body. The canvas calls it whenever it gets the bodies.
    void refresh_body_edges();
    bool has_solid_selection() const { return m_solid_sel != SolidSel::None; }
    // Every picked edge when the selection is an edge set (Shift/Ctrl+click adds and removes
    // edges of the same body): the earlier picks first, the last-clicked edge at the end.
    // Empty unless the selection is at edge level.
    std::vector<int> selected_edges() const;
    // Select a whole body by index (from the Parts list) — Whole-level highlight, no face/edge.
    // body < 0 or out of range clears the selection.
    void select_body(int body);
    // Select by id what a click on the bodies picks (`kind` Face, Edge or Vertex): face `face`, the edge set
    // `edges` (the last the current edge, as a Shift+click set keeps it) or the vertex at `vertex_pt`, given in
    // the model's frame, of body `body`, from the pick shapes the tool holds, and fire on_solid_selection_changed as
    // the click does. No face is pointed at for edges or a vertex. What is stored and drawn is moved with the body,
    // as a click's pick is (body_xform_pt()). False, the selection as it was, where can_select_solid() is.
    bool select_solid(SolidSel kind, int body, int face, const std::vector<int>& edges,
                      const Vec3d& vertex_pt);
    // Whether body `body` takes a pick in the view now, whatever the ids: false, with the reason in `why` when given,
    // for a body with no shape in the view, or one that takes no click (hidden, or another body is the only one
    // picked). It is the view's state, which design_select refuses apart from ids that name nothing.
    bool body_takes_pick(int body, std::string* why = nullptr) const;
    // Whether select_solid() takes the pick: false, with the reason in `why` when given, for a body that is not
    // pickable (body_takes_pick()), an id its shape does not have, no edge or an edge listed twice. A caller checks a
    // pick with it before it changes anything, and select_solid() runs the same tests.
    bool can_select_solid(SolidSel kind, int body, int face, const std::vector<int>& edges,
                          std::string* why = nullptr) const;
    // The picked vertex's point, in the view's frame (where the moved body draws it).
    Vec3d selected_vertex_point() const { return m_sel_vertex_pt; }
    // Outline these (body, face id) faces as selected: the faces the Feature tree's selected
    // feature made. A body whose shape changes later drops out, its face ids being stale. The
    // canvas fills them (DesignCanvas::rebuild_bodies).
    void set_highlight_faces(const std::vector<std::pair<int, int>>& faces);
    // Every face drawn as selected, sorted: the committed pick's and the still-valid ones above.
    std::vector<std::pair<int, int>> selected_faces() const;
    // What the canvas's Fit button frames: the selection — faces (the Feature tree's included), a
    // body, edges, a vertex, a sketch region, the live sketch's picked entities — else everything
    // on show: the visible bodies, the preview of the feature being edited and every sketch.
    // Undefined when the tab shows none of it. `volumes` are the canvas's: bodies and preview.
    BoundingBoxf3 fit_box(const GLVolumeCollection& volumes) const;
    // The selection fit_box frames, with no fallback: undefined when nothing is selected.
    BoundingBoxf3 selection_box() const;
    // World box of (body, face id) faces on the pick mesh, hidden bodies included.
    BoundingBoxf3 faces_box(std::vector<std::pair<int, int>> faces) const;
    // World box of sketch entities drawn on `plane`.
    static BoundingBoxf3 sketch_box(const std::vector<SketchEntity>& entities, const SketchPlane& plane);
    // Grow a box the camera is to frame to at least a small extent on every axis: a vertex has no
    // size, nor has a sketch along its normal.
    static void pad_box(BoundingBoxf3& box);

    // Move-body gizmo (M5): translate a whole body with three world-axis drag arrows
    // (X red / Y green / Z blue) anchored at the body centroid. Display-only — the host
    // keeps a per-body Transform3d and re-feeds the moved display/pick meshes; the OCCT
    // shape (and thus face/edge global ids) is never touched. Drag fires on_body_move_changed
    // live; a stationary click on an arrow opens the inline offset editor for that axis.
    void set_move_gizmo(int body, const Vec3d& pivot, const Transform3d& base_xform,
                        double body_radius = 0.0);
    void clear_move_gizmo();
    int  move_body_index() const { return m_mv_body; }
    // Press, then drag, translate arrow `axis` (0..2 = X/Y/Z) with the mouse ray under the cursor.
    void grab_move_arrow(int axis, const Linef3& ray);
    void drag_move_arrow(const Linef3& ray);
    std::function<void(int body, const Transform3d& xform)> on_body_move_changed;
    // Fired on each cycle change: (level 0=None/1=Whole/2=Face/3=Edge, body index, face id, edge id).
    std::function<void(int level, int body, int face, int edge)> on_solid_selection_changed;
    // A click or rubber band (no live session) that took nothing, so the host can drop the
    // selections the tool does not hold, such as the panel's list rows.
    std::function<void()> on_empty_pick;
    // Click a committed sketch overlay (no live session) -> select that loop: the Sketch
    // feature index + the clicked closed-region index within it (-1 = no specific loop).
    // entity = the sketch entity index under the cursor when the click landed on a loop
    // STROKE, else -1 for an interior/region hit. Carried because a tool can legitimately
    // want the LINE you pointed at, not just the loop it belongs to (Rib, 3648).
    std::function<void(int feature, int region, int entity)> on_display_sketch_selected;
    // Double-click on a committed sketch stroke: open THAT feature for editing. Selecting a line
    // and then hunting for an Edit button in a panel is the dependency this tab exists to remove.
    std::function<void(int feature)> on_display_sketch_activated;
    // Entities forming the currently click-selected loop (for a per-loop extrude); empty
    // if no loop is selected.
    std::vector<SketchEntity> selected_loop_entities() const;
    std::vector<std::vector<SketchEntity>> selected_loop_groups() const;   // one per Ctrl-picked region
    // Per closed loop, the indices into `ents` that form it (for hiding already-extruded
    // loops from the committed-sketch overlay).
    std::vector<std::vector<int>> region_entity_indices(const std::vector<SketchEntity>& ents) const;
    // Same, but each region's entry is its OWN entities followed by the entities of each of its
    // holes, in that order — the exact list a per-loop extrude of a region WITH holes stores
    // (see selected_loop_entities()). Needed to match a consumed loop against its source sketch.
    std::vector<std::vector<int>> region_entity_indices_with_holes(const std::vector<SketchEntity>& ents) const;
    void clear_display_pick() { m_display_pick = -1; m_display_pick_region = -1; m_display_pick_extra.clear(); }
    // Adopt a loop pick the tool did not make itself. The live-sketch path resolves the region
    // BEFORE the sketch is committed, so once finish_sketch() has turned it into a display
    // sketch there is nothing left that would set this — and selected_loop_entities(), which is
    // what Extrude consumes, reads exactly these two fields.
    void set_display_pick(int feature, int region) { m_display_pick = feature; m_display_pick_region = region; m_display_pick_extra.clear(); }
    int  display_pick() const { return m_display_pick; }
    int  display_pick_region() const { return m_display_pick_region; }
    // The region of committed sketch `feature`, as the view shows it, whose own entities are `loop` (same_entities()):
    // the number a click on it picks and a loop pick holds (selected_loop_entities()); -1 when the view shows no such
    // region. The view leaves extruded loops out of a sketch, so this numbering is not the sketch's own.
    int  display_region_of(int feature, const std::vector<SketchEntity>& loop) const;
    // Two entity lists are the same loop: the same geometry in the same order. Exact up to rounding, as a
    // per-loop extrude keeps a verbatim copy of the loop it takes.
    static bool same_entities(const std::vector<SketchEntity>& a, const std::vector<SketchEntity>& b);

    // Visual Extrude gizmo (C5b). The Extrude tool is a DesignPanel docked card, so the
    // sketch tool is NOT active during it; the panel feeds the profile plane + a 2D centroid
    // (arrow anchor) + the live depths/flags, and the tool renders an in-canvas world-space
    // depth arrow along plane.normal with a draggable handle + editable label. TwoSided draws
    // a second arrow along -normal driven by depth2. Drag/edit fire on_extrude_depth_changed
    // back to the panel, which writes the spin value + refreshes the ghost preview.
    void set_extrude_gizmo(const SketchPlane& plane, const Vec2d& centroid,
                           double depth, double depth2, bool two_sided, bool flip);
    void clear_extrude_gizmo();
    // (new_depth, second_side): second_side=false drives the primary depth, true the 2nd side.
    std::function<void(double depth, bool second)> on_extrude_depth_changed;

    // Datum-plane resize gizmo (C3). The Plane tool is a DesignPanel docked card (sketch tool
    // NOT active), so the panel resolves the candidate plane's frame + current u/v extent and
    // feeds them here; the tool draws the rectangle outline + 4 edge-midpoint handles. Dragging a
    // handle changes the u (left/right) or v (top/bottom) extent live and fires on_datum_size_changed
    // back to the panel, which writes the Size spins + re-pushes the rendered datum.
    void set_datum_gizmo(const SketchPlane& plane, double usize, double vsize,
                         const Vec3d& base_origin, const Vec3d& base_normal,
                         double offset, bool offset_on);
    void clear_datum_gizmo();
    std::function<void(double usize, double vsize)> on_datum_size_changed;
    std::function<void(double offset)>              on_datum_offset_changed;

    // Visual Helix gizmo. The Helix tool is a DesignPanel docked card (sketch tool NOT active),
    // so the panel resolves the axis plane and feeds the live parameters here; the tool draws
    // the helix curve itself plus three handles — radius on the base circle, height at the top
    // of the axis, pitch at the end of the first turn. Taper and handedness stay on the card:
    // one is a shape modifier and the other is a flag, and L2 governs numbers you can point at.
    void set_helix_gizmo(const SketchPlane& plane, double radius, double pitch, double height,
                         double taper, bool left_handed);
    void clear_helix_gizmo();
    std::function<void(double radius, double pitch, double height)> on_helix_changed;

    // Visual Rib thickness gizmo. The rib is a thin slab grown either side of an open sketch
    // line, so its thickness is an IN-PLANE offset perpendicular to that line — the depth arrow
    // (which points along the plane normal) cannot express it. Two handles, one per side,
    // dragged symmetrically: the slab is centred on the line, so a drag on either side sets the
    // full thickness rather than one half.
    void set_rib_gizmo(const SketchPlane& plane, const Vec2d& p0, const Vec2d& p1, double thickness);
    void clear_rib_gizmo();
    std::function<void(double thickness)> on_rib_thickness_changed;

    // Graphical base/origin pick: while the Plane card is open, the candidate base planes
    // (XY/XZ/YZ origin planes + existing datums) draw as translucent clickable ghosts. A click
    // on one fires on_datum_base_picked(base) with that plane's base index (0/1/2 or 3+N).
    void set_base_pick(std::vector<SketchPlane> planes, std::vector<int> bases,
                       std::vector<std::string> labels = {});
    void clear_base_pick();
    std::function<void(int base)> on_datum_base_picked;
    std::function<void(int base)> on_datum_base_activated;   // double-click on a reference/datum plane: sketch on it
    // The base drawn as selected, or -1. Asked once a frame rather than set, because what decides it
    // (the panel's chosen sketch plane, a picked face, the Plane card's base) changes in many places.
    std::function<int()> selected_base;
    // The reference planes are drawn this frame, with their own half-axes and origin mark: the canvas
    // leaves out the bed's axes triad, which would sit on top of them.
    bool draws_reference_axes() const { return m_dbp_active && !m_active; }

    // Visual Fillet/Chamfer gizmo. The Dressup tool is a DesignPanel docked card, so the sketch
    // tool is NOT active during it; when a solid EDGE is picked the panel passes the body centroid
    // + current radius and the tool anchors a world-space radius arrow at the picked edge midpoint
    // (from m_sel_edge_pts), perpendicular to the edge, pointing outward (away from the centroid).
    // Dragging the arrow changes the radius live; a stationary click opens the inline editor; both
    // fire on_fillet_radius_changed back to the panel, which writes the spin + refreshes the ghost.
    // Returns true if it could anchor (needs a picked edge with >=2 sample points).
    bool set_fillet_gizmo(const Vec3d& body_centroid, double radius);
    void clear_fillet_gizmo();
    bool filleting() const { return m_fl_active; }
    // The world position of the value label a 3D gizmo drew this frame (consumed once): the canvas hangs a small confirm/cancel under it.
    bool take_label_rect(float r[4]) { const bool v = m_label_valid; m_label_valid = false; for (int i = 0; i < 4; ++i) r[i] = m_label_rect[i]; return v; }   // x, y, w, h on screen
    std::function<void(double radius)> on_fillet_radius_changed;

    // Visual Hole gizmo. Like Dressup, the Hole tool is a DesignPanel docked card, so the sketch
    // tool is NOT active during it; the panel passes the hole plane + position + diameter + depth +
    // through flag, and the tool draws an on-plane footprint circle plus a radial diameter arrow,
    // a normal-axis depth arrow (only when !through), and a draggable centre marker. Dragging the
    // centre repositions (plane u/v), the diameter arrow resizes, the depth arrow deepens — all
    // live; a stationary click on an arrow opens its inline editor. Every change fires
    // on_hole_changed back to the panel, which writes the spins + refreshes the ghost.
    void set_hole_gizmo(const SketchPlane& plane, double x, double y,
                        double diameter, double depth, bool through);
    // Provide the face (u,v) bounds so the hole's construction dims read from the face sides.
    void set_hole_face_bounds(bool has, double umin, double umax, double vmin, double vmax);
    void clear_hole_gizmo();
    bool holing() const { return m_hl_active; }
    std::function<void(double x, double y, double diameter, double depth)> on_hole_changed;

    // Visual Thread gizmo. Same docked-card story as Hole: the panel feeds the thread plane +
    // axis position + nominal radius + length; the tool draws an on-plane footprint circle plus a
    // radial radius arrow and a normal-axis length arrow (always shown — a thread has no "through")
    // and a draggable centre. Pitch/depth/internal stay in the card. Drag is live; a stationary
    // click on an arrow opens its inline editor; every change fires on_thread_changed.
    void set_thread_gizmo(const SketchPlane& plane, double x, double y,
                          double radius, double height);
    void clear_thread_gizmo();
    bool threading() const { return m_th_active; }
    std::function<void(double x, double y, double radius, double height)> on_thread_changed;

    // Visual Shell gizmo. The panel passes the picked open-face centroid + an inward direction
    // (-outward normal) + the current wall thickness; the tool anchors a single thickness arrow
    // there (mirrors the fillet radius arrow). Dragging sets the thickness live; a stationary
    // click opens the inline editor; both fire on_shell_thickness_changed.
    void set_shell_gizmo(const Vec3d& face_centroid, const Vec3d& inward_dir, double thickness);
    void clear_shell_gizmo();
    bool shelling() const { return m_sh_active; }
    std::function<void(double thickness)> on_shell_thickness_changed;

    // Datum/reference planes (Plane feature) carry no solid; the panel feeds their resolved
    // SketchPlanes so they render as translucent rectangles in feature mode (otherwise a
    // Plane feature is invisible in the canvas).
    // The part of space the sketch tool draws in outside the bodies and the bed: the live sketch plane and the datum planes. The
    // camera's clip range is cut tight around the scene, so a sketch on a plane above the bed was clipped away when looking along
    // its normal (the N view). Undefined when there is nothing.
    BoundingBoxf3 scene_bounds() const;
    void set_datum_planes(std::vector<SketchPlane> planes, std::vector<Vec2d> sizes = {}) {
        m_datum_planes = std::move(planes); m_datum_sizes = std::move(sizes);
    }

    // Mate connectors. Without a glyph a connector is visible only to a program —
    // resolve_datum_coordsys's one other consumer is the MCP server's Design commands — so the frame
    // a mate is built on could not be seen at all. The glyph has to answer two questions on sight
    // (wgsc): which way does Z point (the VERSE), and which of the pair is anchored versus driven
    // (the POLARITY). Nothing in any surveyed CAD system encodes the second one.
    struct MateConnectorGlyph {
        Vec3d origin{0, 0, 0};
        Vec3d x{1, 0, 0};          // roll reference; the filled quadrant spans x -> y
        Vec3d y{0, 1, 0};
        int   role{0};             // 0 = neutral, 1 = fixed (receives), 2 = driven (moves)
        bool  roll_undefined{false};
    };
    void set_mate_connectors(std::vector<MateConnectorGlyph> g) { m_mate_connectors = std::move(g); }
    // The pair line: the two origins of every mate — committed ones, plus the live pick of an open
    // Mate card. Two connectors a mate binds are ONE object with a gap still in it; drawn as two
    // separate frames they read as unrelated.
    void set_mate_links(std::vector<std::pair<Vec3d, Vec3d>> l) { m_mate_links = std::move(l); }
    void clear_mate_connectors() { m_mate_connectors.clear(); m_mate_links.clear(); }
    // Strategic points of the face a connector is being placed on (corners, midpoints, centre, circle centres...): drawn as orange squares,
    // the one under the cursor lit, and a click on one is handed to on_snap_marker_picked instead of picking the solid behind it.
    // `active` is the one the connector sits on now (-1 none). Empty list = nothing drawn, nothing intercepted.
    void set_snap_markers(std::vector<Vec3d> p, int active) { m_snap_markers = std::move(p); m_snap_active = active; m_snap_hover = -1; }
    std::function<void(int)> on_snap_marker_picked;

    // Visual Revolve gizmo. The panel feeds the sketch plane + profile centroid + the world axis
    // (a point on it and its direction) + angle + flip while its Revolve card is open; an
    // angle-arc is drawn in the revolve plane at the profile radius, and the axis dashed. Dragging the tip sweeps the angle, a stationary click
    // edits it; both fire on_revolve_angle_changed.
    void set_revolve_gizmo(const SketchPlane& plane, const Vec2d& centroid,
                           const Vec3d& axis_origin, const Vec3d& axis_dir, double angle, bool flip);
    void clear_revolve_gizmo();
    bool revolving() const { return m_rv_active; }
    std::function<void(double angle)> on_revolve_angle_changed;

    // Visual Draft angle-arc gizmo (taper a picked face; axis = world +Z, arc in XY).
    void set_draft_gizmo(const Vec3d& face_centroid, const Vec3d& face_normal, double angle);
    void clear_draft_gizmo();
    bool drafting() const { return m_dr_active; }
    void set_on_draft_angle_changed(std::function<void(double)> cb) { m_on_draft_angle_changed = std::move(cb); }

    // Visual Cut gizmo (plane normal arrow + plane rectangle preview).
    void set_cut_gizmo(const SketchPlane& plane, double offset, const Vec3d& body_center, double half_extent);
    void clear_cut_gizmo();
    bool cutting() const { return m_ct_active; }
    void set_on_cut_offset_changed(std::function<void(double)> cb) { m_on_cut_offset_changed = std::move(cb); }

    // Visual Pattern gizmo. Linear: a 3D arrow along the world axis (plane X/Y per `dir`) of length
    // spacing*(count-1) with a tick at each copy; dragging the end sets the spacing. Circular: a
    // revolve-style angle-arc about the plane normal through the plane origin sweeping `angle`.
    // Both fire on_pattern_changed (spacing for linear, angle for circular).
    void set_pattern_gizmo(const SketchPlane& plane, const Vec3d& body_centroid, bool circular,
                           int count, int dir, double spacing, double angle);
    void clear_pattern_gizmo();
    bool patterning() const { return m_pt_active; }
    std::function<void(double value)> on_pattern_changed;

    // Constrain mode: load an already-committed profile for entity picking +
    // constraint application (the geometry is solved in the kernel, not here).
    void begin_constrain(const SketchProfile& prof, const SketchPlane& plane);
    bool is_constraining() const { return m_active && m_mode == Mode::Constrain; }
    // Replace the displayed profile (e.g. after the kernel re-solved it).
    void set_profile_points(const std::vector<Vec2d>& pts) { m_points = pts; }
    // The currently picked segment's endpoint indices into the profile.
    bool selected_segment(int& a, int& b) const;

    // Entity-aware Constrain (Fase 4.2): load a committed entity sketch and pick
    // Line entities (constraints are solved against entity endpoints in the kernel).
    void begin_constrain_entities(const std::vector<SketchEntity>& ents, const SketchPlane& plane);
    bool is_constraining_entities() const { return m_active && m_mode == Mode::Constrain && m_constrain_entities; }

    // In-canvas bounding-box transform of imported Text/SVG art (replaces the Move/Scale
    // dialog). `base_regions` are the untransformed region contours; the gizmo shows the
    // current bbox with 4 corner scale-handles + a centre move-handle. Dragging fires
    // on_imported_transform live with the new offset/scale, which the host writes back to
    // the feature. Exiting (Esc/right-click) ends the session.
    void begin_imported_transform(int feat,
                                  const std::vector<std::vector<std::vector<Vec2d>>>& base_regions,
                                  const SketchPlane& plane, const Vec2d& offset,
                                  double scale_x, double scale_y);
    std::function<void(int feat, Vec2d offset, double scale_x, double scale_y)> on_imported_transform;
    // Up to two picked line-entity indices; returns true if at least one is picked.
    bool selected_constrain_entities(int& e0, int& e1) const { e0 = m_pick0; e1 = m_pick1; return m_pick0 >= 0; }
    // Third pick slot (Symmetric axis): only filled after slots 0 and 1 are set.
    int  pick2() const { return m_pick2; }
    // A Constrain-mode click at `p` in plane coordinates: fills the next pick slot with the entity
    // nearest `p` within `reach`, or drops the picks when none is that near. Either way it drops the
    // selected constraint, since a sketch holds one selection at a time.
    void constrain_pick(const Vec2d& p, double reach);
    // Plane-coords of the click that filled slot 0 (for pick-point edit ops: trim/extend).
    bool pick0_point(Vec2d& out) const { out = m_pick0_pt; return m_pick0 >= 0; }
    // Refresh the displayed entities after the kernel re-solved them.
    void set_constrain_entities(const std::vector<SketchEntity>& ents) { m_entities = ents; }
    // The committed feature's constraints, supplied so Constrain-mode render can draw
    // an iconic glyph badge per constraint near its primary entity (C3.4b). In Constrain mode a
    // set of another size drops the selected constraint, whose index no longer names it.
    void set_constraint_glyphs(std::vector<SketchEntityConstraintDef> v);

    // ---- Constraint selection -----------------------------------------------------------
    // One of the constraints on show, picked by a click on its badge or from the panel's list:
    // its badge wears the selection colour and the entities it binds are highlighted. The
    // constraints on show are the live session's, or in Constrain mode the committed feature's
    // (set_constraint_glyphs). A sketch holds one selection at a time, so selecting a constraint
    // drops the picked geometry and picking geometry drops the constraint. -1 for none.
    int  selected_constraint() const { return m_sel_con; }
    // Select constraint `con`; -1, or an index not on show, clears the selection.
    void select_constraint(int con);
    // Where constraint `con`'s badge is drawn at `unit_per_px` plane units per pixel. Badges stack
    // up the plane's +Y from the middle of the constraint's first entity, one 11 px cell each,
    // 1.5 cells apart. Nothing for an index not on show, or for a constraint whose first reference
    // is the origin or an axis, which has no badge.
    std::optional<Vec2d> constraint_badge(int con, double unit_per_px) const;
    // A plain Select-mode click at `p` on a constraint badge selects that constraint. It only
    // selects: a badge is small and sits where a person aims at the geometry and its labels, so
    // deleting takes Delete or the list's button. False, with nothing changed, when no badge lies
    // under `p`.
    bool click_constraint_badge(const Vec2d& p, double unit_per_px);
    // What Zoom to selection frames for constraint `con`: the entities it binds, in world
    // coordinates. Undefined when it binds none on show.
    BoundingBoxf3 constraint_box(int con) const;
    // The selected constraint changed; `con` is the new one, -1 for none.
    std::function<void(int con)> on_constraint_selected;

    // Line tool: after a single segment is placed, the panel pops a length dialog
    // (length, angle_deg are the as-drawn values); it then resolves via
    // apply_segment_length() (exact length) or keep_segment_as_drawn() (cancel).
    std::function<void(double length, double angle_deg)> on_segment_drawn;
    void apply_segment_length(double len);  // rescale the pending segment, then commit it
    void keep_segment_as_drawn();           // commit the pending segment unchanged

    // Live readout while drawing a Line/Polyline segment (anchor->cursor metrics).
    std::function<void(double length, double angle_deg, bool locked)> on_cursor_metrics;

    // Live step guidance (1c0c). The armed tool reports WHICH STEP of its gesture the
    // user is on, every time that changes, so the status line can name the next click instead of
    // repeating the one-shot sentence written when the tool was armed. step = anchors/picks
    // already down (Mirror: 0 = no axis, 1 = axis down, 2 = ready to apply); picks = size of the
    // set the gesture accumulates (mirror targets, transform targets, Select's selection).
    std::function<void(Mode mode, int step, int picks)> on_step_changed;
    // Fired when the live constraint SET changes (one added or removed), never on a re-solve.
    // The panel rebuilds its constraint rows from this; binding it to on_solve_state instead
    // would rebuild the whole list on every frame of a drag.
    std::function<void()> on_constraints_changed;

    // DoF feedback (P3): solver state after each live solve. dof>0 = under-constrained,
    // dof==0 = fully constrained, ok==false = conflicting/inconsistent constraints.
    // has_constraints is false while the sketch carries no driving constraints yet.
    std::function<void(int dof, bool ok, bool has_constraints)> on_solve_state;

    // Selection (Mode::Select): pick points/lines/arcs/circles of the in-session
    // sketch; Shift/Ctrl extends, double-click grabs the whole connected loop.
    const std::vector<int>& selection() const { return m_selection; }
    // Entities OR bare points: clear_selection() drops both, so "is anything picked" must ask
    // about both, or Esc at idle would report nothing to do while a point sat highlighted.
    bool sketch_has_selection() const { return !m_selection.empty() || !m_point_sel.empty() || m_sel_con >= 0; }
    // Type of the first selected entity. False when nothing is selected, so the offer menu can
    // tell a line from an arc from a point and stop collapsing every sketch selection to "none".
    bool first_selected_type(SketchEntity::Type& out) const {
        if (m_selection.empty()) return false;
        const int i = m_selection.front();
        if (i < 0 || i >= int(m_entities.size())) return false;
        out = m_entities[i].type;
        return true;
    }
    // Right-click pick: select the entity (or point handle) under the given canvas pixel, in
    // the canvas's GL pixels as its mouse events carry them, so the context menu describes
    // what was pointed at. No-op when it is already selected, or when nothing is there.
    // Returns true if the selection changed.
    bool select_at_screen(GLCanvas3D& canvas, int sx, int sy);
    // Open the in-canvas value field on the SELECTION's defining number (a line's length, an
    // arc's radius, a circle's diameter, the angle between two lines, a point-to-point or
    // point-to-line distance). False when the selection has no such number.
    bool open_selection_dimension_editor();
    // ---- Scripted surface (MCP) -------------------------------------------------------
    // The same operations the right-click offers, reachable without a mouse gesture, so the 2D
    // layer can be driven and asserted headlessly. Everything here goes through the SAME code a
    // gesture goes through — append + infer_auto_constraints + live solve — because a test that
    // exercises a private shortcut proves nothing about the tool the user drives.
    const std::vector<SketchEntity>&              entities()    const { return m_entities; }
    const SketchPlane&                            plane()       const { return m_plane; }
    int  dof()      const { return m_dof; }
    bool solve_ok() const { return m_solve_ok; }
    // Append entities exactly as a finished gesture does. Returns the index of the first one.
    // infer=false skips the exact-relation inference (coincident joints, axis-aligned H/V), so a caller that states its
    // own constraints is not rejected as redundant against ones the add would have made.
    int  add_entities_scripted(const std::vector<SketchEntity>& ents, bool infer = true);
    // Replace the selection with these entity indices (out-of-range ones are ignored).
    bool select_indices(const std::vector<int>& idx);
    // Fillet (radius) or chamfer (setback) the corner of lines `a` and `b`, through the same confirm_op a gesture ends in.
    // False when either is not a line, or the value overruns a leg / the lines do not meet.
    bool apply_corner_scripted(int a, int b, double value, bool fillet);
    // Trim / extend the entity nearest `p` (within tol), as the scissors tool does.
    bool trim_scripted(const Vec2d& p, double tol, bool extend) { return apply_live_trim(p, tol, extend); }
    // Append candidates, live-solve, and roll back the batch if it turns the system
    // inconsistent. Returns true when the batch was kept. Public so the panel's live-constraint
    // path can commit a plan through the SAME append→solve→keep-or-rollback the gestures use.
    bool try_add_constraints(const std::vector<SketchEntityConstraintDef>& cands);
    // The end of a point drag: a point let go on another point, a midpoint, a curve or the origin is placed exactly there and gets the
    // relation (coincident, midpoint, on object) so it stays through later edits. Shift / Ctrl / Alt bypass it, as for drawing.
    void snap_dragged_point(GLCanvas3D& canvas, const wxMouseEvent& evt, const Vec2d& at);
    // Drop constraint `idx` from the live session and re-solve.
    bool remove_constraint(int idx);
    void replace_constraint(int i, const SketchEntityConstraintDef& c);
    // The CONSTRAIN bar's commit: try_add_constraints, then the live solve that refreshes dof().
    // Returns the index of the first new constraint, -1 when the batch was rolled back.
    int  constrain_scripted(const std::vector<SketchEntityConstraintDef>& defs);

    // The edit tools' and drawing tools' own apply steps, for a caller with no mouse. Each keeps
    // the constraint upkeep a click gets: a fillet arc is bound Coincident and Tangent to its
    // trimmed legs, constraints an op invalidates are dropped, array copies are bound to their
    // source. Each refuses, changing nothing, while a gesture or a value field is pending (the
    // tool's own apply step would take those over), leaves the armed tool as it was, and does not
    // open a value field on what it added.
    // Fillet (or chamfer) the corner of lines a and b by `value`, the radius (or setback), as the
    // Fillet or Chamfer tool's Confirm does. False when the value overruns a leg.
    bool fillet_scripted(int a, int b, double value, bool chamfer);
    // Mirror `targets` about `axis` as the Mirror tool's Confirm does: each copy bound Symmetric to its source about
    // the axis, unless that would move anything off its reflection, when the copies stay unbound. `axis` is a line of
    // the sketch, or its X or Y axis (kSketchRefAxisX, kSketchRefAxisY), which no pick gives. `added` receives the
    // indices of the constraints kept. False, changing nothing, for an axis that is none of those, no target, a
    // target that is no entity, is the axis or is given twice.
    bool mirror_scripted(const std::vector<int>& targets, int axis, std::vector<int>& added);
    // Offset `entity` alone by `distance` as the Offset tool's Confirm does for a pick that is its own outline: the copy
    // is added as the tool adds it, with no constraint inferred for it, and bound Parallel (a line) or Concentric (an
    // arc or a circle) to it where the solver keeps that. `added` receives the index of the constraint kept. False,
    // changing nothing, while a gesture or a value field is pending, for an index that is no entity, and for an entity
    // that gives no offset (an ellipse, a spline).
    bool offset_scripted(int entity, double distance, std::vector<int>& added);
    // Cut back (or extend) the entity nearest `at`, within `tol`, to its nearest crossing with the
    // others, as a Trim or Extend click does. `picked` receives that entity, -1 when none is that
    // close; it is also set when the entity could not be cut.
    bool trim_scripted(const Vec2d& at, double tol, bool extend, int& picked);
    // Cut the line or arc nearest `at`, within `tol`, in two at the point of it nearest `at` (sketch_split). The first piece
    // keeps the entity's index, the second is appended: `second` receives its index. `picked` receives the entity picked, -1
    // when none is that close; it is also set when the entity could not be cut (another type, or `at` on an end). Constraints
    // that hold of a piece follow it, the cut is one coincident point and the pieces stay one curve. False, changing nothing,
    // while a gesture or a value field is pending.
    bool split_scripted(const Vec2d& at, double tol, int& picked, int& second);
    // Snap to grid: a point a click picks lands on the nearest multiple of `step` mm in the sketch plane, unless an endpoint, a
    // centre or an axis was snapped to, or Shift is held. Off at start; it stays as set across sketches, and it is no step of
    // any history. `step` must be > 0; one that is not leaves the setting as it was.
    bool set_grid_snap(bool on, double step);
    bool   grid_snap() const { return m_grid_snap; }
    // Dimension names: with the setting on, a dimension that has a name (sketch_name_dimension) or is bound to an expression is
    // labelled with it, not with its value. `labels` maps a constraint index to its label and to the value that label stands
    // for: a label whose constraint has been given another value since (the dimension was retyped) is not shown. Set when a
    // committed sketch is opened for editing; it follows its constraint when earlier ones are erased, and a session that
    // starts afresh has none. The setting itself stays as set across sketches.
    void set_dim_labels(std::map<int, std::pair<std::string, double>> labels) { m_dim_labels = std::move(labels); if (m_show_dim_names) set_show_dim_names(true); }
    bool has_dim_labels() const { return !m_dim_labels.empty(); }
    int  dim_label_count() const { return int(m_dim_labels.size()); }
    bool show_dim_names() const { return m_show_dim_names; }
    // The label constraint `con`'s dimension shows in place of its value: "" while names are off, when it has none, or when
    // its value is no longer the one the label stands for.
    std::string dim_label_for(int con) const;
    void set_show_dim_names(bool on);   // a reopened sketch has no placed quotes: those it labels get one while the names show
    double grid_step() const { return m_grid_step; }
    // Move, Rotate, Scale, Array or PolarArray `targets` as the transform gizmo's Confirm does: by
    // `delta` (Move; Array's step), `angle` (Rotate; PolarArray's whole sweep, radians) or `scale`,
    // `count` instances counting the original. About `pivot`, else the targets' centroid, the
    // gizmo's own pivot. Returns the pivot used, empty when refused.
    std::optional<Vec2d> transform_scripted(Mode mode, const std::vector<int>& targets, const Vec2d& delta, double angle,
                                            double scale, int count, const std::optional<Vec2d>& pivot);
    // A drawing tool's shape drawn from the clicks its gesture takes, with the builder and the shape
    // grouping its last click uses: polyline {points; the last equal to the first closes the loop},
    // corner rectangle {corner, opposite corner}, centre rectangle {centre, corner}, oblique
    // rectangle {corner, corner, a point the width off that side}, rounded rectangle {corner,
    // opposite corner, a point the corner radius from the nearest corner}, 2-point circle {the ends
    // of a diameter}, 3-point circle {three points on it}, 3-point arc {start, end, a point on it},
    // tangent arc {start, end}, which leaves `from_entity` (-1: the entity added last), a line or an
    // arc, along its direction at its end, and builds nothing where no arc fits (the gesture draws a
    // line there), slot {centre, centre, a point half the width off the centreline}, arc slot
    // {centre, start, a point in the end's direction, a point half the width off the centreline},
    // polygon {centre, vertex or edge midpoint}, ellipse {centre, major end, minor point} (+ start
    // and end points for an arc), spline {poles}. `sides` and `circumscribed` are the polygon's; the
    // tool's sticky polygon and construction settings are left as they were. Constraints are
    // inferred exactly, as add_entities_scripted infers them, and an oblique rectangle's right angles
    // and a tangent arc's tangency to the line it leaves, which the gesture's inference binds at any
    // slant, are added where that left them out. Returns the first new index, -1 when the clicks
    // build nothing.
    int  add_shape_scripted(Mode mode, const std::vector<Vec2d>& clicks, int sides, bool circumscribed, bool construction,
                            int from_entity = -1);
    // The drawn sketch as it stands: its entities, constraints, shape groups, dimensions and the readout of its
    // last solve. A caller that adds several shapes in one call keeps it before the first and puts the sketch back
    // with it when a later one is refused, so that the refused call leaves the sketch, and what one undo of it
    // takes off, as they were.
    struct DrawnState;
    DrawnState drawn_state();
    void       restore_drawn_state(const DrawnState& state);

    // The loop report: what is CLOSED, what its internal voids are, and where a chain is still
    // open. This is the answer to "is my profile buildable", and it is the one question the
    // sketch layer could never be asked from outside.
    struct LoopInfo {
        std::vector<int>   ents;         // entities of this loop, in chain order
        std::vector<int>   holes;        // indices into LoopReport::loops that this loop encloses
        bool               closed{false};
        double             area{0.0};    // area the loop encloses (mm^2), its holes not taken out
        bool               defect{false};      // crosses or folds back on itself (see RegionLoop)
        Vec2d              defect_at{0, 0};
    };
    struct LoopReport {
        std::vector<LoopInfo> loops;
        std::vector<Vec2d>    open_ends;   // free endpoints: where a chain fails to close
    };
    LoopReport loop_report() const { return loop_report(m_entities); }
    // The same report for entities outside the session, such as a committed sketch's. Its loops are
    // numbered as region_entity_indices_with_holes() numbers them.
    LoopReport loop_report(const std::vector<SketchEntity>& ents) const;

    // FreeCAD's ValidateSketch, as one call: weld endpoints that are within `tol` of each other
    // and RECORD the Coincident constraints, so a loop that was closed by floating-point luck
    // becomes closed by construction and survives every later solve. Returns how many pairs were
    // welded. Construction geometry is skipped when `ignore_construction`.
    int heal_coincidences(double tol, bool ignore_construction);

    void clear_selection();
    // Flip the selection between construction and real geometry (whole Feature groups).
    // Returns how many entities changed; 0 when nothing is selected.
    int  toggle_selection_construction();
    void delete_selected();                         // erase selected entities
    // Abort any pending/queued draw-then-edit value-field sequence. Removing an entity that
    // still has a deferred auto-edit would otherwise open a field on a now-deleted entity and
    // freeze the flow (its live quote label also lingers). Mirrors set_tool's resync.
    void reset_autoedit() {
        m_awaiting_length  = false;
        m_drawn_field      = false;
        m_autoedit_pending = false;
        m_autoedit_dims.clear();
        m_autoedit_dim_idx = -1;
        m_autoedit_seen    = int(m_entities.size());
        m_live_quotes.clear();   // rebuilt from current geometry on the next render
    }
    // Take down the session's floating chrome: the open value field (dismiss = keep-as-drawn),
    // the queue of fields behind it, and the corner readout. All three are top-level windows fed
    // only while the tool is live, so nothing else would ever clear them — reset_autoedit() alone
    // clears the flag and leaves the frame on screen. Called by finish()/cancel(); safe when
    // nothing is open.
    void close_session_chrome() {
        if (on_inline_dismiss) on_inline_dismiss();   // no-op when no field is open
        reset_autoedit();
        if (on_readout) on_readout(std::string());    // the HUD is not redrawn once the tool stops
    }
    // Ctrl+Z while sketching: drop the last thing DRAWN — a whole rectangle, slot or polygon
    // when the last entity belongs to one, since that was one gesture. Undoing one side of a
    // rectangle left three lines and dissolved the shape.
    bool undo_last_entity();
    // Ctrl+Y / Ctrl+Shift+Z while sketching: bring back what undo_last_entity removed, as long
    // as nothing was drawn or deleted since (then the old state is no longer "the next step").
    bool redo_last_entity();
    bool can_undo_entity() const { return m_active && (!m_undo_hist.empty() || !m_entities.empty()); }
    bool can_redo_entity() const;
    std::function<void(int count)> on_selection_changed;

    // Dimension tool: infer a driving dimension from the current selection and set
    // it exactly. Sizing: 1 line=Length, 1 circle=Diameter, 1 arc=Radius,
    // 2 lines=Angle. Positioning (a value of 0 makes them coincident):
    // 2 point-likes (point/circle-centre/arc-centre)=Distance, moving the 2nd onto
    // the 1st; a point-like + a line=DistanceToLine, moving the point-like's
    // reference point onto/away-from the line (e.g. a circle centre onto an axis).
    enum class DimType { None, Length, Diameter, Radius, Angle, Distance, DistanceToLine };
    DimType dimension_kind() const;     // what the selection supports (None if invalid)
    double  dimension_current() const;  // current value, to pre-fill the dialog
    void    apply_dimension(double v);  // set it exactly, then clear the selection

    // Onshape-style Dimension tool (Mode::Dimension): with the tool active you click
    // directly in the viewport — 2 points -> Distance, a line -> Length, a circle ->
    // Diameter, an arc -> Radius, a point then a line -> DistanceToLine. A quote line
    // with extension lines, arrowheads and a numeric label is PLACED in the sketch and
    // drives the geometry (auto-offset; label editable). on_dimension_pick_complete
    // fires when a pick resolves so the panel can pop the value card pre-filled.
    std::function<void(double current)> on_dimension_pick_complete;
    DimType pending_dimension_type() const;  // type of the dim awaiting a value, or None
    void    set_dimension_value(double v);   // apply the typed value to the placed dim
    void    cancel_dimension_value();        // keep the placed dim at its measured value

    // Onshape-style in-canvas value editing: open a floating text editor at the given
    // screen pixel, pre-filled with `current`; commit applies the value, cancel keeps
    // it. The owner (DesignCanvas) hosts the wxTextCtrl over the GL canvas. This is the
    // single numeric-entry path for all sketch dimensions (replaces the modal cards).
    std::function<void(wxPoint screen_px, double current, const std::string& title,
                        std::function<void(double)> commit,
                        std::function<void()> cancel)> on_inline_edit;
    // Force-close any open inline field (runs its cancel = keep-as-drawn). Used by the polyline
    // terminators (right-click / double-click) to end the chain even mid per-segment edit.
    std::function<void()> on_inline_dismiss;
    // Accept and close an open inline value field. dismiss() CANCELS; this one keeps the value,
    // which is what leaving a tool should do — see set_tool().
    std::function<void()> on_inline_commit;

    // Bottom-right viewport readout: emitted each frame with the active tool's current
    // values (live segment length/angle while drawing a line, or the selected entity's
    // characteristic dimensions). Empty string -> hide the HUD. The owner (DesignCanvas)
    // shows it as a floating corner label over the GL canvas.
    std::function<void(const std::string&)> on_readout;
    // Why something did not happen, or what a gesture did as a side effect. NOT on_readout:
    // that one is rewritten every frame from build_readout(), so a message sent through it was
    // gone before anyone could read it. The host shows this on its persistent status line.
    std::function<void(const std::string& msg, bool error)> on_notice;
    void notify(const std::string& msg, bool error = true) { if (on_notice) on_notice(msg, error); }
    // A typed value the tool cannot take: the open value field comes back with the reason, or,
    // when no field is committing, the reason goes to the status line.
    void show_refusal(const std::string& why);

    // Driving dimension constraints accumulated during the session (the Dimension
    // tool records a SketchEntityConstraintDef per applied dimension); committed
    // alongside the entities on finish() so the kernel keeps enforcing them.
    const std::vector<SketchEntityConstraintDef>& constraints() const { return m_constraints; }
    std::vector<int> quoted_constraints() const;   // the constraint of each placed quote that drives one, in quote order

    // Emitted by finish() with the accumulated entities + driving constraints.
    std::function<void(const std::vector<SketchEntity>&,
                       const std::vector<SketchEntityConstraintDef>&,
                       const SketchPlane&)> on_commit_entities;
    // Legacy single-profile commit (kept for compatibility; unused by entity tools).
    std::function<void(const SketchProfile&, const SketchPlane&)> on_commit;
    // Emitted when a closed-loop face is clicked in Select mode (Onshape: a region
    // becomes a selectable face → extrude). The panel commits the sketch + extrudes.
    std::function<void(int)> on_face_selected;   // region index into region_loops(m_entities)
    // Esc pressed while the tool is active with nothing left to unwind and no geometry to
    // lose: leave the session (the panel restores Feature mode).
    std::function<void()> on_exit;
    // request_exit() declined to leave because the session holds geometry. The panel owns the
    // status line, so the tool reports through this instead of writing text itself.
    std::function<void()> on_exit_refused;
    // The two inner Esc levels, callable on their own so the panel can route one press to one
    // level (see DesignInteraction.hpp). Each returns whether it had anything to unwind.
    bool abort_gesture();   // CadLevel::Gesture — drop the entity being drawn
    bool disarm_tool();     // CadLevel::Tool    — armed draw/edit tool falls back to Select
    void request_exit();

private:
    bool screen_to_plane(GLCanvas3D& canvas, const wxMouseEvent& evt, Vec2d& out) const;
    // True when the cursor is close enough to the open chain's FIRST point to close the loop,
    // on the same screen tolerance as every other snap; snaps `p` exactly onto that point so
    // the rubber band previews the closing segment and the snap marker lights.
    bool snap_chain_start(GLCanvas3D& canvas, const wxMouseEvent& evt, Vec2d& p) const;

    // Onshape-style angle inference: snap the direction anchor->raw to the nearest
    // of {0,30,45,60,90} deg (replicated every 90 deg) when within tolerance, keeping
    // the same length. Sets `locked` when a snap was applied. Suppressed by m_snap_off.
    Vec2d snap_dir(const Vec2d& anchor, const Vec2d& raw, bool& locked) const;
    void  draw_guide_line();   // highlights the line the rubber band is parallel/perpendicular to
    // Snap a placed point onto the nearest existing entity endpoint within ~8 px so
    // chains join across entities (a line + an arc can close into one loop). Shift
    // disables it. `snapped` reports whether a vertex was hit.
    Vec2d snap_vertex(GLCanvas3D& canvas, const wxMouseEvent& evt, const Vec2d& raw, bool& snapped) const;
    bool  click_snaps() const;   // does the NEXT click of the armed draw tool land on a snap target?

    // --- P1 inference / auto-constraint engine ---------------------------------
    // Plane-units tolerance equivalent to ~`px` screen pixels at the cursor.
    // The sketcher's pick budgets, in screen pixels, converted to plane units by screen_tol().
    // One set for every tool, so the same thing is equally easy to hit whichever tool is armed.
    static constexpr double kPickPx     = 8.0;    // grab a point, a handle or an edge; hover uses the same
    static constexpr double kToolPickPx = 24.0;   // pick an entity for a tool to act on (trim, edit-ops,
                                                  // transforms, constrain)
    static constexpr double kLabelPx    = 24.0;   // click or double-click a value label
    static constexpr double kBadgePx    = 11.0;   // a constraint badge's cell
    double screen_tol(GLCanvas3D& canvas, const wxMouseEvent& evt, const Vec2d& at, double px = kPickPx) const;
    // Run kernel inference at the cursor, cache the target for the hint renderer.
    InferenceSnap infer_at(GLCanvas3D& canvas, const wxMouseEvent& evt, const Vec2d& raw) const;
    // True if m_constraints already holds an equivalent Coincident between the two refs.
    bool has_coincident(int ea, SketchPointRole ra, int eb, SketchPointRole rb) const;
    // After entities [base, end) were committed, auto-emit the constraints that make
    // the new geometry stick: Coincident between co-located endpoints (so loops close
    // on their own) and Horizontal/Vertical on axis-aligned new segments.
    // ang_tol_rad is how far from an axis a segment may be and still be CALLED axis-aligned.
    // A gesture needs the default 3 degrees — nobody clicks a horizontal line exactly — but
    // that same slack MOVES geometry that was given exactly, so the scripted path passes a
    // tolerance tight enough to recognise only what is already true. See add_entities_scripted.
    // ang_tol_rad: how far off axis a segment may be and still be called Horizontal/Vertical.
    // weld_tol:    how far apart two endpoints may be and still be called Coincident.
    // Both default to GESTURE slack. A scripted add passes zero for both: the caller has
    // already said exactly what it means, and every non-zero window is a window in which the
    // inference rewrites it. 8xg1.
    void infer_auto_constraints(int base, double ang_tol_rad = 3.0 * M_PI / 180.0,
                                double weld_tol = 1e-3);

    // Selection helpers (Mode::Select).
    int hit_test(const Vec2d& p, double tol) const;       // nearest entity within tol, or -1
    std::vector<int> connected_loop(int seed) const;      // entities joined by shared endpoints
    void apply_angle_between(int ia, int ib, double deg); // rotate line B to set the A^B angle
    bool selection_valid() const;                         // all selection indices in range
    void record_dimension_constraint(double v);           // append the driving def for the selection
    void resolve_live();                                  // solve accumulated constraints on m_entities now
    void announce_loop_defects();                         // status line, once, when a loop starts crossing itself
    bool m_loop_defect_shown{false};
    // Drag-aware re-solve: pins the dragged point at its current coord and lets the
    // solver move the rest (Slvs dragged[]). Used live while a point grab is active.
    void resolve_live_drag(int dragged_ei, SketchPointRole dragged_role);

    // Placed dimension annotation. References entity points/entities (not cached
    // coords) so the quote follows the geometry as the kernel solves it. `value`
    // drives the constraint stored at index `con` in m_constraints.
    struct DimAnnot {
        DimType         kind{DimType::None};
        int             ea{-1}; SketchPointRole ra{SketchPointRole::P0};
        int             eb{-1}; SketchPointRole rb{SketchPointRole::P0};
        double          value{0.0};
        double          side{1.0};   // perpendicular offset sign of the quote line
        int             con{-1};     // slot in m_constraints driving this dimension
        Vec2d           label_pos{0, 0};  // cached label centre (plane coords), for picking
        int             orient{0};        // Distance / Length: 0 aligned, 1 horizontal (DistanceX), 2 vertical (DistanceY)
        double          lvl{std::numeric_limits<double>::quiet_NaN()};   // horizontal / vertical: where the quote line sits (y, or x); NaN = clear of the geometry
        bool            driven{false};    // a REFERENCE quote: the sketch already fixes this value, so it only reports it (no constraint, drawn in brackets)
    };

    // --- Onshape-style visual editing: handles + parametric feature grouping -----
    // A draggable handle on a defining point of an entity (or a derived point of a
    // feature group). GUI-only; recomputed from solved geometry every frame (never
    // persisted), so handles always track the current solve. Derived roles (radius,
    // slot width/centres, rect corners, polygon vertex, ellipse axes) let tools that
    // decompose into raw Line/Arc entities still expose their parametric controls.
    enum class HandleRole { P0, P1, Center, RadiusHandle,
                            SlotCenter0, SlotCenter1, SlotWidth,
                            RectCorner, PolygonVertex, MajorAxis, MinorAxis, BSplineCtrl };
    struct Handle {
        HandleRole role{HandleRole::P0};
        int   ei{-1};          // primary entity index
        int   group{-1};       // index into m_features, or -1 for a raw-entity handle
        int   ctrl_index{-1};  // BSplineCtrl pole index
        Vec2d pos{0, 0};       // current plane coords (recomputed each frame)
        bool  hovered{false};
    };
    // A parametric grouping over a contiguous run of entities produced by one gesture.
    // Slot/Rect/Polygon/etc. have no SketchEntity type of their own — they decompose
    // into raw Line/Arc entities — so the Feature carries the gesture's anchors so
    // derived handles + characteristic dimensions can be reconstructed.
    enum class FeatureKind { Free, Line, Circle, Arc, CornerRect, CenterRect,
                             Slot, ArcSlot, Polygon, Ellipse, RoundedRect, BSpline };
    struct Feature {
        FeatureKind kind{FeatureKind::Free};
        int    begin{0}, end{0};   // [begin,end) into m_entities
        Vec2d  c0{0, 0}, c1{0, 0}; // slot centres / rect corners / ellipse centre+major
        double param{0.0};         // slot half-width / polygon circumradius / fillet radius
        int    sides{0};           // polygon side count
    };

public:
    // drawn_state()'s, defined here, past the private types it holds.
    struct DrawnState {
        std::vector<SketchEntity>              entities;
        std::vector<SketchEntityConstraintDef> constraints;
        std::vector<Feature>                   features;
        std::vector<DimAnnot>                  dimensions;
        int                                    dof{-1};
        bool                                   solve_ok{true};
        std::vector<char>                      entity_conflict;
        std::vector<int>                       bad_dims;
        int                                    autoedit_seen{-1};
        int                                    skipped_last{0};
        bool                                   loop_defect_shown{false};
        size_t                                 undo_depth{0};
    };

private:
    // Build the live handle set for the current selection / just-drawn feature.
    std::vector<Handle> build_handles() const;
    // Nearest handle to plane-point p within tol; fills `out`. (Phase A: stub.)
    bool hit_test_handle(const Vec2d& p, double tol, Handle& out) const;
    // Move a handle to `target`, applying the role-specific geometry edit + re-solve.
    void set_handle(const Handle& h, const Vec2d& target);
    // On a no-button move, recompute the hovered handle; returns true iff it changed
    // (so the caller forces exactly one repaint). No-op for non-Moving events.
    bool update_hover(GLCanvas3D& canvas, wxMouseEvent& evt);
    // Index of the Feature whose [begin,end) entity span contains ei, or -1.
    int  feature_of(int ei) const;
    // Re-detect parametric Feature groups (polygon / rect / slot) from the raw entity
    // list — used when a committed sketch is re-opened, where m_features is empty.
    void rebuild_features_from_entities();
    // Open/close a Feature record around the entities a single gesture appends.
    void begin_feature(FeatureKind kind);
    void end_feature(const Vec2d& c0 = Vec2d(0, 0), const Vec2d& c1 = Vec2d(0, 0),
                     double param = 0.0, int sides = 0);

    bool point_at(int ei, SketchPointRole role, Vec2d& out) const;          // current coords
    void set_point(int ei, SketchPointRole role, const Vec2d& v);           // move an entity point
    bool hit_test_point(const Vec2d& p, double tol, int& ei, SketchPointRole& role) const;
    int  hit_test_dimension(const Vec2d& p, double tol) const;              // nearest dim label
    void edit_dimension(int di);                                            // reopen value card for di
    // Representative plane-coords anchor of a dimension (label centre if known, else a
    // geometric midpoint/centre) — where the in-canvas value editor is positioned.
    Vec2d dim_anchor(const DimAnnot& a) const;
    // Open the in-canvas value editor on dimension `di` (falls back to the modal
    // pick-complete callback when no inline-edit host is wired).
    void open_value_editor(int di);
    // In-canvas editor for a line's angle-to-horizontal; commit rotates the segment
    // geometrically about P0 (no single-line angle constraint in libslvs).
    void open_angle_editor(int ei);
    void set_line_angle(int ei, double deg);
    // Draw-then-edit (all creation tools): open the inline editor on the freshly-drawn
    // selection's PRIMARY characteristic value. Called after render_live_quotes has computed
    // the selection's quotes, so it dispatches on the same live-quote state a Select-mode
    // click would use.
    void open_primary_autoedit();
    // Compact "current values" string for the bottom-right HUD (see on_readout).
    std::string build_readout() const;
    std::string guide_tag() const;      // what the cursor is locked onto: "//", "T" (perpendicular), "End", "Mid", "On", "Ctr", "Origin"; "" when free
    // Open a characteristic live quote as a TENTATIVE driving dimension: the constraint is
    // appended only if the user commits a value (Enter); cancel (Esc) adds nothing — so
    // drawing never silently over-constrains. (place_dimension is the eager Select-mode twin.)
    void open_next_autoedit_dim();   // opens m_autoedit_dims[idx]; commit -> next, Esc -> stop
    void arm_polyline_segment_edit();// per-segment Length+Angle edit of the pending chain vertex
    // In-canvas editors for a regular polygon's side length and orientation. Both edit
    // the whole loop GEOMETRICALLY (polygon has no centre entity): side scales it
    // uniformly about its centre, angle rotates it. set_polygon_radius is the shared
    // uniform-scale primitive (circumradius).
    void open_polygon_side_editor(int fi);
    void open_polygon_angle_editor(int fi);
    void set_polygon_side(int fi, double side);
    void set_polygon_angle(int fi, double deg);
    void set_polygon_radius(int fi, double R);
    // Arc sweep-angle quote: geometric edit (SLVS angle is line-to-line only). Keeps the
    // arc start point + radius fixed and moves the end point to span `deg` degrees.
    void open_arc_angle_editor(int ei);
    void set_arc_sweep(int ei, double deg);
    // Arc handle drag (3 grips): Center rigidly translates; the START point changes the
    // radius (keeps both sweep angles); the END point changes the sweep angle (keeps the
    // radius). Geometric — no solver (SLVS has no arc radius/angle handle concept here).
    void drag_arc_handle(int ei, SketchPointRole role, const Vec2d& target);
    // Ellipse axis labels (geometric edit of the semi-axes a/b; phi via the major grip).
    void open_ellipse_axis_editor(int ei, bool major);
    void set_ellipse_axis(int ei, bool major, double v);
    void set_ellipsearc_sweep(int ei, double deg);   // draw-then-edit: included sweep of an elliptical arc
    void set_rect_angle(int fi, double deg);         // draw-then-edit: orientation of an oblique rect
    // EllipseArc endpoint drag: Center translates; P0/P1 move the sweep start/end to the
    // parametric angle of the cursor on the ellipse frame (radius/shape preserved).
    void drag_ellipsearc_handle(int ei, SketchPointRole role, const Vec2d& target);
    // The ONE way to remove constraints. m_dimensions[i].con caches a POSITIONAL index into
    // m_constraints, so an erase that does not repair those links leaves a dimension pointing
    // at whatever slid into the hole — and set_dimension_value then writes a def into that
    // slot, silently overwriting an unrelated constraint. `drop(idx, def)` returns true to
    // remove. Every removal in this file routes through here.
    // Returns how many were removed.
    int  erase_constraints(const std::function<bool(int, const SketchEntityConstraintDef&)>& drop);
    // Drop orientation constraints (H/V/Parallel/Perp/Angle/LockX/LockY) on entities in
    // [begin,end). A ROTATION makes inferred per-edge H/V inconsistent, so re-solving
    // against them collapses the shape — drop them first.
    void drop_orientation_constraints(int begin, int end);
    // Drop every live constraint that references entity `ei` (Trim/Extend slide an endpoint,
    // invalidating its constraints).
    void drop_constraints_referencing(int ei);
    // Standalone Trim/Extend scissors on the LIVE sketch: pick the entity nearest `p` (within
    // `tol` plane units) and cut it back to / out to its nearest intersection with the others.
    // Returns true if an entity was modified; `picked`, when given, receives the entity picked.
    bool apply_live_trim(const Vec2d& p, double tol, bool extend, int* picked = nullptr);
    // Split: cut the line / arc under the pick in two at that point (they stay joined: Coincident + Collinear / same circle).
    // split_preview finds the pieces without touching the sketch (the hover marker).
    bool split_preview(const Vec2d& p, double tol, int& bi, std::vector<SketchEngine::TrimPiece>& pieces) const;
    bool apply_live_split(const Vec2d& p, double tol);
    // Trim: swap entity `bi` for the pieces the engine left (0 = delete it, 1 = shortened, 2 = split), carrying its constraints,
    // dimensions and formulas over to the piece that still has the point or the whole they were on.
    // `joined`: the pieces meet at a point (a Split) instead of leaving a gap (a Trim).
    bool replace_with_trim_pieces(int bi, const std::vector<SketchEngine::TrimPiece>& pieces, const std::vector<int>& other_idx, bool joined = false);
    // Pure-computation hover preview for Trim/Extend: mirror apply_live_trim's pick + the
    // engine's cut on a COPY (mutating nothing) and return, via `removed_poly`, the polyline
    // of the sub-portion a click would REMOVE (Trim) or ADD (Extend). `subject_ei` is the
    // picked entity. Returns false if nothing is in range or nothing would change.
    bool compute_trim_preview(const Vec2d& p, double tol, bool extend,
                              int& subject_ei, std::vector<Vec2d>& removed_poly) const;
    // Drag a polygon vertex while keeping the loop REGULAR: scale + rotate the whole
    // polygon about its centroid so the grabbed vertex follows `target` (adjusts
    // circumradius + orientation together).
    void drag_polygon_vertex(int fi, int ei, SketchPointRole role, const Vec2d& target);
    double measure_dim(const DimAnnot& a) const;                            // value from geometry
    std::string dimtype_title(DimType k) const;
    SketchEntityConstraintDef constraint_for(const DimAnnot& a) const;      // driving def
    void oriented_constraint(const DimAnnot& a, SketchEntityConstraintDef& c) const;   // DistanceX / DistanceY form of a Distance / Length
    // One driving constraint (and one visible quote) per kind+operands: re-typing a value must
    // UPDATE it, not append a rival asking for something else. Both return the index.
    int upsert_constraint(const SketchEntityConstraintDef& c);
    int upsert_dimension(const DimAnnot& a);
    // The same slot rule for the DRIVING constraint: a Distance and its zero case (recorded as
    // a Coincident) are one dimension, so they replace each other instead of stacking.
    int upsert_dimension_constraint(const SketchEntityConstraintDef& c);
    int  place_dimension(DimAnnot a);                                       // create+drive+notify
public:
    void set_dim_exprs(std::map<int, std::pair<std::string, double>> e) { m_dim_exprs = std::move(e); }
    void set_dim_named(std::map<int, std::string> n) { m_dim_named = std::move(n); }
    // What the edit left of them, keyed by the NEW constraint indices: the document stores both by index and must be given them back.
    const std::map<int, std::pair<std::string, double>>& dim_exprs() const { return m_dim_exprs; }
    const std::map<int, std::string>& dim_named() const { return m_dim_named; }
    bool dim_names() const { return m_show_dim_names; }
    void toggle_dim_names() { set_show_dim_names(!m_show_dim_names); }
    bool has_dim_exprs() const { return !m_dim_exprs.empty(); }
    // The members of `known` named by the expressions of the dimensions that touch the hovered entity.
    std::set<std::string> hover_variable_names(const std::set<std::string>& known) const;
private:
    std::string dim_text(const DimAnnot& a) const;                          // rendered label string
    double px_unit(const Camera& cam) const;   // world units per screen pixel on the sketch plane
    void render_dimensions(double unit_per_px);                            // quote lines + labels
    void render_dim_draft(double unit_per_px);
    // Draw ONE dimension's quote (extension/dimension lines, arrowheads, label) and
    // return its label centre in out_label; false if the annot can't be drawn. Shared
    // by render_dimensions (placed driving quotes) and render_live_quotes (live ones).
    bool draw_dim_quote(const DimAnnot& a, double th, const ColorRGBA& col, Vec2d& out_label);
    // Live, non-driving characteristic quotes for the entity being edited (point/handle
    // drag, or a lone selection): the tool's defining dimensions shown Onshape-style so
    // editing shows live values; click one (m_live_quotes) to promote it to a driving
    // dim. Self-gates; skips a dim already driven on that entity.
    void render_live_quotes(double unit_per_px);
    // Iconic constraint badges (C3.4b): for each constraint on show, append a small
    // screen-constant glyph (H, V, ∥, ⊥, =, ○, …) at its constraint_badge() into `out`, the
    // selected constraint's into `out_selected`, so it can be drawn in the selection colour.
    void build_constraint_glyphs(double unit_per_px,
                                 std::vector<std::pair<Vec2d, Vec2d>>& out,
                                 std::vector<std::pair<Vec2d, Vec2d>>& out_selected) const;
    // Draw every badge of the constraints on show, the selected one in the selection colour.
    void draw_constraint_badges(double unit_per_px);
    // Every badge centre of the constraints on show, in order (see constraint_badge()).
    std::vector<std::optional<Vec2d>> constraint_badges(double unit_per_px) const;
    // The live session's constraints, or in Constrain mode the committed feature's.
    const std::vector<SketchEntityConstraintDef>& shown_constraints() const
    {
        return m_mode == Mode::Constrain ? m_constrain_cons : m_constraints;
    }
    // Whether entity `ei` is one the selected constraint binds, to highlight it.
    bool bound_by_selected_constraint(int ei) const;
    // The one write of m_sel_con: reports a change through on_constraint_selected.
    void set_selected_constraint(int con);
    // After the live constraints were rewritten, `remap[i]` being constraint i's new index
    // (-1 for dropped): keep the selected constraint selected under its new index.
    void remap_selected_constraint(const std::vector<int>& remap);
    void draw_strokes(GLModel& model, const std::vector<std::pair<Vec2d, Vec2d>>& segs,
                      double hw, const ColorRGBA& color);
    void draw_text(GLModel& model, const std::string& s, const Vec2d& center,
                   double height, const ColorRGBA& color);                  // GL stroke font
    void draw_dim_label(const std::string& txt, const Vec2d& plane_center);

    // Entity builders: append to m_entities (honoring the construction flag).
    void push_line(const Vec2d& a, const Vec2d& b);
    void push_closed_lines(const std::vector<Vec2d>& corners);
    void push_open_chain(const std::vector<Vec2d>& pts);
    void push_circle(const Vec2d& center, double radius);
    void push_point(const Vec2d& p);

    // Multi-click tool builders: return the entities for a finished gesture so
    // both on_mouse (append) and render (preview) share one geometry path.
    std::vector<SketchEntity> make_three_point_circle(const Vec2d& a, const Vec2d& b, const Vec2d& c) const;
    std::vector<SketchEntity> make_three_point_arc(const Vec2d& start, const Vec2d& end, const Vec2d& on_arc) const;
    // The arc leaves start along the exit direction of entity `from`, a line or an arc; -1 is the last entity.
    std::vector<SketchEntity> make_tangent_arc(const Vec2d& start, const Vec2d& end, int from = -1) const;
    // Center-start-end arc: click center, then start (sets radius), then a third
    // point whose direction from the center sets the CCW end angle.
    std::vector<SketchEntity> make_center_arc(const Vec2d& center, const Vec2d& start, const Vec2d& end_dir) const;
    std::vector<SketchEntity> make_slot(const Vec2d& c0, const Vec2d& c1, double half_width) const;
    std::vector<SketchEntity> make_arc_slot(const Vec2d& center, const Vec2d& start,
                                            const Vec2d& end_dir, double half_width) const;
    std::vector<SketchEntity> make_rounded_rect(const Vec2d& a, const Vec2d& b, const Vec2d& radius_pt) const;
    std::vector<SketchEntity> rounded_rect_entities(double xmin, double ymin,
                                                    double xmax, double ymax, double r) const;
    // Rounded-rect grouped edit: W/H/fillet-R labels rebuild the 8-entity span in place.
    void open_rounded_rect_editor(int fi, int which);   // 0=Width 1=Height 2=fillet R
    void set_rounded_rect(int fi, double w, double h, double r);
    // Arc-slot grouped edit: centreline-radius + width labels rebuild the 4-arc span.
    void open_arc_slot_editor(int fi, bool radius);     // true=centreline R, false=width
    void set_arc_slot(int fi, double Rc, double w);
    // Straight-slot grouped edit: centreline-length + width labels rebuild the 4-entity span.
    void open_slot_editor(int fi, int which);           // 0=inter-centre distance, 1=radius, 2=angle
    void set_slot(int fi, double length, double w);
    void set_slot_angle(int fi, double deg);            // rotate the centreline about c0, keep len+radius
    // Grouped derived-handle drag: resize an axis-aligned rect by a corner (opposite corner
    // fixed); move a slot end by its cap centre. Both rebuild the feature span geometrically.
    void drag_rect_corner(int fi, const Vec2d& cursor);
    void drag_slot_handle(int fi, const Vec2d& cursor);
    std::vector<SketchEntity> make_polygon(const Vec2d& center, const Vec2d& vertex, int sides) const;
    // Ellipse: click center, then major-axis endpoint (sets a + rotation phi),
    // then a point whose perpendicular distance to the major axis sets b.
    std::vector<SketchEntity> make_ellipse(const Vec2d& center, const Vec2d& major_end,
                                           const Vec2d& minor_pt) const;
    // Elliptical arc: same 3 axis clicks, then start and end points whose parametric
    // angles on the ellipse bound the CCW sweep.
    std::vector<SketchEntity> make_bspline(const std::vector<Vec2d>& ctrl) const;
    std::vector<SketchEntity> make_ellipse_arc(const Vec2d& center, const Vec2d& major_end,
                                               const Vec2d& minor_pt, const Vec2d& start_pt,
                                               const Vec2d& end_pt) const;
    void append_entities(const std::vector<SketchEntity>& ents);
    void draw_entities_preview(const std::vector<SketchEntity>& ents, const ColorRGBA& color);

    // --- In-canvas edit-op gizmo (Fillet/Chamfer/Offset/Mirror toolbar tools) --------
    // These replace the docked numeric card: pick the entities in-canvas, then a draggable
    // arrow with a value label is projected toward the corner/centre (Fillet/Chamfer/Offset),
    // or a two-phase pick (axis line, then targets) drives a live mirrored ghost. The
    // SketchEngine op is recomputed live so a translucent ghost previews the result; confirm
    // applies the geometry and binds constraints into m_constraints (try_add_constraints).
    bool op_corner(int a, int b, Vec2d& C, Vec2d& bis, double& theta) const; // line-line vertex + inward bisector
    void op_pick(int ei);                       // route an entity pick to the active op
    void recompute_op_ghost();                  // rebuild m_op_ghost from m_op_value
    void render_op_gizmo(double unit_per_px);   // ghost + arrow + value label (caches m_op_label)
    bool hit_test_op_arrow(const Vec2d& p, double tol) const;
    void drag_op_arrow(const Vec2d& target);    // project cursor onto m_op_dir -> value
    void open_op_editor();                      // inline-edit the value label
    bool confirm_op();                          // apply + bind, then reset; false when refused
    void reset_op();                            // clear gizmo state (keeps the tool active)
    bool op_ready() const;                      // required entities picked -> arrow/ghost live

    // Sample an entity into a 2D polyline for the overlay renderer.
    static std::vector<Vec2d> entity_polyline(const SketchEntity& e, bool& closed);

    // Closed regions formed by the current (non-construction) entities: each a CCW-
    // ordered boundary polygon on the plane. A circle is its own region; line/arc
    // chains are walked endpoint-to-endpoint into loops. Used to fill faces.
    std::vector<std::vector<Vec2d>> closed_regions() const;
    std::vector<std::vector<Vec2d>> closed_regions(const std::vector<SketchEntity>& ents) const;
    // Same loops, but each carries the indices of the entities that form it — so a single
    // loop can be highlighted / extruded on its own (per-region selection on the plate).
    // A selectable sketch region: its own boundary, plus the loops nested INSIDE it, which
    // are its holes. Modelling holes is what makes "the plate with the hole in it" a thing the
    // user can point at — without it a sketch is N disjoint filled polygons and the only
    // selectable things are the rectangle alone or the circle alone (txp8).
    struct RegionLoop {
        std::vector<Vec2d> poly;
        std::vector<int>   ents;
        std::vector<int>   holes;   // indices into the same vector; one nesting level
        // Closed, but crossing itself or turning straight back somewhere (sketch_loop_defect):
        // it does not bound one region, whatever the chainer says. defect_at names the place.
        bool               defect{false};
        Vec2d              defect_at{0, 0};
        // Overlapping curves: the regions are the cells of the planar subdivision, not loops of the entities, so a cell has no entity
        // indices (ents is empty) but its own exact boundary: `pieces` (what Extrude is handed) and the boundaries of its holes.
        std::vector<SketchEntity>       pieces;
        std::vector<std::vector<Vec2d>> hole_polys;
        std::vector<SketchEntity>       hole_pieces;
    };
    // The regions a user can point at. Curves that cross (a triangle over an ellipse) are cut at every crossing first: 5 regions there.
    std::vector<RegionLoop> region_loops(const std::vector<SketchEntity>& ents) const;
    std::vector<RegionLoop> region_loops_chained(const std::vector<SketchEntity>& ents) const;   // the loops of the entities as they are
    // Index of the closed region containing plane-point p (point-in-polygon), or -1.
    int region_at(const Vec2d& p) const;

    void draw_quad_strip(GLModel& model, const std::vector<Vec2d>& pts, bool closed, const ColorRGBA& color);
    // half_size is the square marker half-extent in PLANE units; callers pass N * px_unit() for a handle of N px. <= 0 (the default)
    // is a ~3.5 px marker.
    void draw_vertices(GLModel& model, const std::vector<Vec2d>& pts, const ColorRGBA& color,
                       double half_size = -1.0);
    void draw_fill(GLModel& model, const std::vector<Vec2d>& poly, const ColorRGBA& color);
    // Same, with the region's holes cut out, so a selected plate-with-a-hole is drawn as an
    // ANNULUS instead of a filled rectangle painted straight across its own bore.
    void draw_fill_holed(GLModel& model, const std::vector<Vec2d>& outer,
                         const std::vector<std::vector<Vec2d>>& holes, const ColorRGBA& color);
    const ColorRGBA* sketch_hl_color(int feature) const;

    bool                m_active{false};
    SketchPlane         m_plane;
    std::vector<Vec2d>  m_points;       // clicks of the in-progress entity / chain
    std::vector<SketchEntity> m_entities; // committed entities of this session
    bool                m_construction{false};
    bool                m_grid_snap{false};     // clicks land on the grid (set_grid_snap)
    std::vector<int>    m_label_quotes;            // placed quotes set_show_dim_names() added for labelled constraints
    bool                m_show_dim_names{false};   // a dimension shows its name or expression, not its value (set_show_dim_names)
    std::map<int, std::pair<std::string, double>> m_dim_labels;   // constraint index -> (label, the value it stands for)
    void remap_dim_labels(const std::vector<int>& remap);   // old constraint index -> new (-1 = erased)
    double              m_grid_step{1.0};       // its step, mm
    int                 m_polygon_sides{6};
    bool                m_polygon_circumscribed{false};
    Vec2d               m_cursor{0,0};
    bool                m_has_cursor{false};
    mutable Vec2d       m_pre_grid{0, 0};       // the cursor as snap_vertex received it, before the grid moved it
    mutable int         m_guide_kind{0};         // 1 parallel, 2 perpendicular (with m_guide_ent)
    mutable int         m_guide_ent{-1};        // the line the rubber band is parallel/perpendicular to (-1: none)
    bool                m_infer_off{false};     // Ctrl/Alt held -> no snapping and no auto-constraints
    bool                m_snap_off{false};      // Shift held -> suppress angle snapping
    bool                m_grid_on{false};       // the grid is drawn
    bool                m_ex_signed{false};     // extrude gizmo depth may be negative (face push/pull)
    InferenceSnap       m_cursor_snap;          // last cursor inference target (for hint render)
    bool                m_cursor_locked{false}; // rubber-band segment is angle-locked
    // Press-drag-release drawing for the two-point shapes: a press that places the first point and is released
    // elsewhere (> 6 px away) places the second, so the shape can be drawn click-click or in one drag.
    GLCanvas3D*         m_last_canvas{nullptr};   // the canvas of the last mouse event: a typed digit completes a shape through the same path as a click
    int                 m_dr_n{-1}, m_dr_x{0}, m_dr_y{0};   // points held when the press landed (-1: no press), and where
    bool                m_awaiting_length{false}; // inline value editor open -> freeze canvas
    bool                m_drawn_field{false};     // ...and it is one of the fields a drawn shape opened
    bool                m_typed_line{false};      // a length was typed on a free line: its field opens
    int                 m_autoedit_seen{-1};      // entity count baseline for draw-then-edit
    bool                m_autoedit_pending{false};// a new entity just committed -> open editor
    // Draw-then-edit step queue: every characteristic dimension of the freshly-drawn shape
    // (scalar quote OR geometric editor) becomes one step, opened in sequence over its label.
    struct AutoEditStep {
        Vec2d                       label;   // anchor (plane coords) — field opens over this
        double                      value;   // initial value shown
        std::function<void(double)> apply;   // commit: set the dimension
        std::vector<int>            hi;      // entities to highlight while THIS field is open
        std::string                 title;   // label shown above the value field
    };
    std::vector<AutoEditStep> m_autoedit_dims;    // queued steps to edit in sequence
    int                 m_autoedit_dim_idx{-1};   // index into m_autoedit_dims (-1 = idle)
    // Plane coords of the label the OPEN value field sits on. The field is anchored OVER its
    // label (open_next_autoedit_dim) and the label is drawn after it, on top — the same number
    // twice at the same spot. draw_text skips exactly this position while a step is open; the
    // shape's other values stay legible as the chain walks them. Far-off sentinel = suppress
    // nothing.
    Vec2d               m_autoedit_label_pos{1e18, 1e18};
    std::vector<int>    m_selection;              // selected entity indices (Mode::Select)
    std::vector<std::pair<int, SketchPointRole>> m_point_sel;  // selected individual points
    int                 m_last_mouse_x{0};        // last cursor pos (canvas client px), for
    int                 m_last_mouse_y{0};        // anchoring the in-canvas value editor
    bool                m_dragging_point{false};  // a point grab is in progress (Mode::Select)
    int                 m_drag_ei{-1};            // entity whose point is being dragged
    int                 m_drag_poly_fi{-1};       // >=0 if the grabbed point is a polygon
                                                  // vertex: drag scales+rotates the loop
    int                 m_drag_rect_fi{-1};       // >=0 if dragging an axis-aligned rect corner
    Vec2d               m_drag_rect_anchor{0,0};  //   the fixed (opposite) corner
    int                 m_drag_slot_fi{-1};       // >=0 if dragging a slot cap centre
    bool                m_drag_slot_c1{false};    //   true=cap@c1, false=cap@c0
    SketchPointRole     m_drag_role{SketchPointRole::P0};
    std::vector<SketchEntityConstraintDef> m_constraints; // driving dims, committed on finish

    // Onshape-style visual editing state.
    bool                  m_show_handles{false};   // draw + interact with handles
    bool                  m_dragging_handle{false};// a handle grab is in progress
    Handle                m_drag_handle;           // the handle being dragged
    bool                  m_has_hover_handle{false};// cursor is near a handle (highlight it)
    Handle                m_hover_handle;          // the hovered handle (recomputed on move)
    int                   m_op_hover{-1};          // Fillet/Chamfer/Mirror/Offset: the entity the NEXT click would take, or -1
    int                   m_hover_ent{-1};         // entity under the cursor (handle or segment), or -1
    int                   m_hover_axis{0};         // a bare axis under the cursor, which a click would pick: 1 = X axis, 2 = Y axis
    int                   m_hover_dim{-1};         // dimension label under the cursor, or -1
    std::vector<DimAnnot> m_live_quotes;           // live non-driving characteristic quotes,
                                                   // clickable to promote to driving dims
    Vec2d                 m_live_poly_side_label{0,0};  // polygon side-length quote label
    Vec2d                 m_live_poly_angle_label{0,0}; // polygon orientation quote label
    int                   m_live_poly_fi{-1};           // their Feature (geometric edits)
    Vec2d                 m_live_arc_angle_label{0,0};  // arc sweep-angle quote label
    int                   m_live_arc_ei{-1};            // the arc it belongs to (geometric edit)
    Vec2d                 m_live_ellipse_major_label{0,0}; // ellipse semi-major quote label
    Vec2d                 m_live_ellipse_minor_label{0,0}; // ellipse semi-minor quote label
    Vec2d                 m_live_ellipsearc_sweep_label{0,0}; // elliptical-arc sweep quote label
    int                   m_live_ellipse_ei{-1};        // the ellipse the labels belong to
    Vec2d                 m_live_obrect_angle_label{0,0}; // oblique-rect orientation quote label
    int                   m_live_obrect_fi{-1};         // an OBLIQUE rect Feature (angle editable)
    Vec2d                 m_live_rrect_w_label{0,0};    // rounded-rect width quote label
    Vec2d                 m_live_rrect_h_label{0,0};    // rounded-rect height quote label
    Vec2d                 m_live_rrect_r_label{0,0};    // rounded-rect fillet-radius label
    int                   m_live_rrect_fi{-1};          // the rounded-rect Feature (rebuild edits)
    Vec2d                 m_live_aslot_r_label{0,0};    // arc-slot centreline-radius label
    Vec2d                 m_live_aslot_w_label{0,0};    // arc-slot width label
    int                   m_live_aslot_fi{-1};          // the arc-slot Feature (rebuild edits)
    Vec2d                 m_live_slot_len_label{0,0};   // straight-slot inter-centre distance label
    Vec2d                 m_live_slot_w_label{0,0};     // straight-slot radius (half-width) label
    Vec2d                 m_live_slot_angle_label{0,0}; // straight-slot centreline angle label
    int                   m_live_slot_fi{-1};           // the straight-slot Feature (rebuild edits)
    std::vector<Feature>  m_features;              // parametric groups over m_entities
    // Sketch-local undo/redo: ONE step per command, whatever it was (a shape, a dimension, a constraint, a trim, a move, a drag).
    // commit_undo_point() compares the sketch with the last committed state and, when it differs, pushes that state onto the undo
    // stack; it runs after every mouse event and every frame (not while a button is down, so a drag is one step).
    struct SketchSnap {
        std::vector<SketchEntity> entities; std::vector<SketchEntityConstraintDef> constraints;
        std::vector<Feature> features;      std::vector<DimAnnot> dimensions;
        std::map<int, std::pair<std::string, double>> dim_exprs;
        std::map<int, std::string> dim_names;
        bool rewrote{false};   // the step from here to the next state rewrote a kept entity
    };
    bool only_appended_since(const SketchSnap& s) const;
    std::vector<SketchSnap> m_undo_hist;      // states to go back to, oldest first
    std::vector<SketchSnap> m_sketch_redo;    // states undone, newest last; cleared by any new edit
    SketchSnap              m_undo_cur;       // the last committed state
    std::string             m_undo_fp;        // its fingerprint
    bool                    m_undo_cur_valid{false};
    bool                    m_mouse_down{false};
    bool                    m_rewrote{false};     // ...the change since the last point rewrote an entity
    SketchSnap capture_snap() const;
    void       restore_snap(const SketchSnap& s);
    std::string snap_fingerprint() const;
    void commit_undo_point();
    bool m_undo_field_open{false};   // a value field was open at the last undo point (see commit_undo_point)
    void reset_undo() { m_undo_hist.clear(); m_sketch_redo.clear(); m_undo_cur_valid = false; m_mouse_down = false; m_undo_field_open = false; m_rewrote = false; }
    int    m_skipped_last{0};       // constraints the last solve could not apply (reported on change)
    double m_chain_dup_tol{1e-9};   // plane units ~3 px at the last chain click (double-click repeat)
    int                   m_open_feature{-1};      // index of the Feature being built, or -1

    // In-canvas edit-op gizmo state (Fillet/Chamfer/Offset/Mirror). GUI-only, reset by
    // set_tool/cancel. Fillet/Chamfer: m_op_a,m_op_b = the two lines; Offset: m_op_a = src;
    // Mirror: m_op_a = axis line, m_mirror_targets = entities to mirror.
    // Last (mode, step, picks) reported through on_step_changed; -1 mode = nothing reported yet.
    int    m_step_mode_last{-1};
    int    m_step_last{-1};
    int    m_step_picks_last{-1};
    int    m_op_a{-1};
    int    m_op_b{-1};
    double m_op_value{0.0};                 // radius / setback / signed offset distance
    Vec2d  m_op_anchor{0,0};                // arrow base (corner vertex / entity midpoint)
    Vec2d  m_op_dir{0,0};                   // unit arrow direction (inward bisector / outward normal)
    Vec2d  m_op_label{1e18,1e18};           // cached arrow-label centre, for picking
    std::vector<SketchEntity> m_op_ghost;   // live result preview (recomputed on value change)
    bool   m_op_dragging_arrow{false};      // arrowhead drag in progress
    std::vector<int> m_mirror_targets;      // Mirror: entities to be mirrored (axis = m_op_a)
    // Offset: the whole chain the picked entity belongs to (connected by shared endpoints), so
    // an outline offsets as one outline. A single entity when it is not part of a chain.
    std::vector<int> m_op_chain;
    std::vector<SketchEntity> op_chain_entities() const;

    // In-canvas imported-art transform gizmo (Mode::TransformArt). GUI-only. The art's
    // untransformed contours + its bbox in base coords; the live offset/scale; the grabbed
    // handle (0..3 = corners, 4 = centre move, -1 = none) and the fixed world anchor (the
    // opposite corner during a corner-scale drag).
    std::vector<std::vector<std::vector<Vec2d>>> m_xform_base;
    int    m_xform_feat{-1};
    Vec2d  m_xform_min{0,0}, m_xform_max{0,0};   // bbox of m_xform_base (untransformed)
    Vec2d  m_xform_offset{0,0};
    double m_xform_sx{1.0}, m_xform_sy{1.0};
    int    m_xform_handle{-1};
    Vec2d  m_xform_anchor{0,0};
    void   xform_world_corners(Vec2d out[4]) const;   // 4 bbox corners in plane coords
    int    hit_test_xform_handle(const Vec2d& p, double tol) const;
    void   drag_xform_handle(const Vec2d& target);
    void   render_xform_gizmo();
    void   emit_xform();
    void   reset_xform();

    // In-canvas transform gizmo state (Mode::Move/Rotate/Scale/Array/PolarArray). GUI-only,
    // reset by set_tool/cancel. Pick one or more subject entities (m_tf_targets), then a
    // single draggable handle drives the continuous parameter and a live translucent ghost
    // previews the result; Array/PolarArray add a second editable label for the copy count.
    // Mutating ops (Move/Rotate/Scale) drop the constraint classes the map invalidates;
    // additive ops (Array/PolarArray) bind each copy to its source. See confirm_transform().
    std::vector<int>          m_tf_targets;       // picked subject entity indices
    Vec2d                     m_tf_pivot{0,0};    // rotate/scale/polar pivot = set centroid
    Vec2d                     m_tf_delta{0,0};    // Move translation / Array per-step vector
    double                    m_tf_angle{0.0};    // Rotate angle / PolarArray total sweep (rad)
    double                    m_tf_scale{1.0};    // Scale factor
    int                       m_tf_count{3};      // Array/PolarArray copy count (incl. original)
    double                    m_tf_handle_r{1.0}; // ring/handle reference radius (set on pick)
    std::vector<SketchEntity> m_tf_ghost;         // live result preview
    int                       m_tf_handle{-1};    // 0 = primary drag handle grabbed, -1 = none
    bool                      m_tf_dragging{false};
    Vec2d                     m_tf_label_a{1e18,1e18};  // primary-param label centre (picking)
    Vec2d                     m_tf_label_b{1e18,1e18};  // count label centre (Array/PolarArray)
    bool                      tf_ready() const;   // >=1 target picked -> gizmo + ghost live
    void                      tf_pick(int ei);    // accumulate a subject, seed defaults once
    void                      compute_tf_pivot(); // centroid + extent of the target set
    void                      recompute_tf_ghost();
    Vec2d                     tf_handle_pos() const;   // world position of the drag handle
    bool                      hit_test_tf_handle(const Vec2d& p, double tol) const;
    void                      drag_tf_handle(const Vec2d& target);
    void                      render_tf_gizmo(double unit_per_px);
    void                      open_tf_editor_a();      // inline-edit the continuous parameter
    void                      open_tf_editor_count();  // inline-edit the copy count
    void                      confirm_transform();     // apply geometry + constraint web
    void                      reset_tf();

    // DoF feedback state, refreshed by resolve_live() from the libslvs solve result.
    int               m_dof{-1};          // remaining DoF; 0 = fully constrained, <0 = unknown
    bool              m_solve_ok{true};   // solver consistent (no conflicting constraints)
    std::vector<char> m_entity_conflict;  // per-entity flag: touched by a conflicting constraint
    // Per-entity "still has a free DoF" (sketch_entity_free), recomputed only when the entity list
    // or constraint set changes — a drag frame keeps both, so it reuses this. Empty = unknown, the
    // renderer then falls back to the sketch-wide DoF.
    std::vector<char> m_entity_free;
    size_t            m_entity_free_key{0};
    void              refresh_entity_free();
    std::vector<DimAnnot> m_dimensions;           // placed dimension quotes (Mode::Dimension)
    std::vector<int>      m_bad_dims;             // dims whose driving constraint CONFLICTS with the others (red)
    std::vector<int>      m_redundant_dims;       // dims the sketch already implies (amber): the solver refuses them too
    size_t                m_over_key{0};          // which over-constrained state was last said in the status line
    int                 m_dim_e0{-1};             // first picked point's entity (Dimension)
    SketchPointRole     m_dim_r0{SketchPointRole::P0};
    bool                m_dim_has0{false};        // a first point is pending
    // A Distance / Length the picks fixed, not placed yet: its quote follows the cursor, and where the cursor sits decides aligned,
    // horizontal or vertical (FreeCAD, SolidCraft). A click places it and opens the value card.
    bool                m_dim_draft_on{false};
    DimAnnot            m_dim_draft;
    void                begin_dim_draft(DimAnnot a, const Vec2d& cur);
    void                update_dim_draft(const Vec2d& cur);
    static int          dim_orientation(const Vec2d& a, const Vec2d& b, const Vec2d& cur);
    bool                dim_ends(const DimAnnot& a, Vec2d& pa, Vec2d& pb) const;
    bool                m_dim_line_first{false};  // ...or, when set, a first LINE (an axis): the second pick is the point to measure
    int                 m_pending_dim{-1};        // dim awaiting a value-card entry
    // The expressions bound to the dimensions of the sketch being edited (m_constraints index -> expression, and the value it
    // had when loaded: a dimension whose value has moved on since is no longer that expression's, and shows its number).
    std::map<int, std::pair<std::string, double>> m_dim_exprs;
    std::map<int, std::string> m_dim_named;   // the names given to dimensions (constraint index -> name): positions too, so they follow
    void remap_dim_exprs(const std::vector<int>& remap);   // old constraint index -> new (-1 = erased)
    Mode                m_mode{Mode::Polyline};
    int                 m_sel_a{-1};   // picked segment endpoints (legacy Constrain mode)
    int                 m_sel_b{-1};
    bool                m_constrain_entities{false}; // Constrain mode acts on entities
    int                 m_pick0{-1};   // picked line-entity indices (entity Constrain)
    int                 m_pick1{-1};
    int                 m_pick2{-1};   // third slot (Symmetric axis)
    Vec2d               m_pick0_pt{0,0}; // plane-coords of the slot-0 pick (trim/extend)
    std::vector<SketchEntityConstraintDef> m_constrain_cons; // for glyph badges (C3.4b)
    int                 m_sel_con{-1};   // the selected constraint, an index into shown_constraints()
    GLModel             m_line_model;
    GLModel             m_vertex_model;
    GLModel             m_highlight_model;
    int                 m_dim_label_seq{0};
    // Screen rects of the labels already drawn this frame (cleared with m_dim_label_seq). Two
    // labels on a SMALL feature collide: every anchor offset in this file is a multiple of the
    // text height, so once the feature's on-screen size drops below one, a line's Length and
    // Angle labels land on the same spot. Each label is its own centred window and nothing
    // detects proximity, so the later one is pushed clear before it is drawn.
    struct LabelRect { double x{0}, y{0}, w{0}, h{0}; };
    std::vector<LabelRect> m_label_rects;
    float               m_render_scale{1.0f};   // canvas scale for Measure-style dim labels
    GLModel             m_fill_model;       // translucent face fill for closed regions
    std::vector<DisplaySketch> m_display_sketches;  // committed sketches drawn persistently
    std::vector<std::pair<int, ColorRGBA>> m_hl_sketches;  // feature index -> outline colour (Sweep/Loft operands)
    int m_display_pick{-1};        // FEATURE index of the click-selected display sketch (-1 none)

    // Solid (whole/face/edge) selection on the committed bodies. Pointers are non-owning,
    // into CadDocument (bodies + display_mesh + per-triangle face/body ids), refreshed each
    // recompute via set_solid_pick. m_sel_edge_pts caches the picked edge's world polyline.
    const std::vector<CadBody>* m_solid_bodies{nullptr};
    const TriangleMesh*     m_solid_mesh{nullptr};
    const std::vector<int>* m_solid_tri_face{nullptr};
    const std::vector<int>* m_solid_tri_body{nullptr};
    const std::vector<bool>* m_solid_visible{nullptr};  // per-body visibility; hidden bodies aren't pickable
    int m_pick_only_body{-1};        // >=0: only this body catches clicks (body-focus x-ray for CoordSys picking)
    const std::vector<Transform3d>* m_solid_xform{nullptr};  // per-body display transform (for edge sampling)
    Vec3d body_xform_pt(int body, const Vec3d& p) const;     // map an OCCT-shape point through the body xform
    // The bodies' B-rep edges, drawn as dark lines over the solids so faces and features read
    // apart. One polyline set per body in its own shape coordinates, resampled only for a body
    // whose shape changed (see is_current_shape).
    std::vector<std::vector<std::vector<Vec3d>>> m_body_edges;
    std::vector<TopoDS_Shape>                    m_body_edges_shape;   // the shape each set was sampled from
    std::vector<double>                          m_body_edges_tol;   // the chord tolerance they were sampled at
    bool                                         m_body_edges_hidden{false};
    void render_body_edges();
    const TopoDS_Shape* body_shape(int body) const;   // nullptr when there is no such body or it has no shape
    bool is_current_shape(int body, const TopoDS_Shape& sampled) const;   // `sampled` is still the body's shape
    void append_ribbons(GLModel::Geometry& g, int body, const std::vector<std::vector<Vec3d>>& polylines,
                        const Vec3d& vd, const Vec3d& pull, double hw) const;
    bool body_pickable(int b) const;                    // false when the body is explicitly hidden
    SolidSel                m_solid_sel{SolidSel::None};
    int                     m_sel_body{-1};   // which body the face/edge selection is on
    TopoDS_Shape            m_sel_shape;      // that body's shape when picked: the ids index into it
    int                     m_sel_face{-1};
    int                     m_sel_edge{-1};
    std::vector<Vec3d>      m_sel_edge_pts;
    // Edges picked BEFORE m_sel_edge in a Shift/Ctrl+click set, same body, with their world
    // polylines for the highlight. m_sel_edge stays the last-clicked one, so everything that
    // reads a single edge (the radius gizmo, the offer header) keeps working unchanged.
    std::vector<int>                m_sel_edges_more;
    std::vector<std::vector<Vec3d>> m_sel_edges_more_pts;
    Vec3d                   m_sel_vertex_pt{Vec3d::Zero()};   // world point of a picked vertex
    bool handle_solid_click(GLCanvas3D& canvas, const wxMouseEvent& evt);  // pick + notify
    // What a click at (mx,my) WOULD take, resolved without touching the selection. One
    // implementation, two callers: the click, and the hover pre-highlight that promises what the
    // click is about to do. Split so the promise cannot drift from the act.
    struct SolidPick {
        SolidSel           kind{SolidSel::None};
        int                body{-1}, face{-1}, edge{-1};
        std::vector<Vec3d> edge_pts;
        Vec3d              vertex_pt{Vec3d::Zero()};
    };
    bool resolve_solid_pick(GLCanvas3D& canvas, int mx, int my, SolidPick& out) const;
    std::vector<SolidPick> candidate_picks(GLCanvas3D& canvas, int mx, int my) const;
    std::vector<SolidPick> m_other;                       // the rows of the Select Other list
    long long  m_pick_press_ms{0};
    int        m_pick_cur_x{0}, m_pick_cur_y{0};          // last pointer position while the press is down
    PickFilter m_pick_filter;
    bool       m_click_cycle{false};
    int        m_cyc_x{0}, m_cyc_y{0}, m_cyc_i{0}, m_cyc_n{0};   // click-cycling: where, which, of how many
    size_t     m_cyc_sig{0};                                     // model signature: a rebuild restarts the cycle
    // HOVER PRE-HIGHLIGHT (9xw part 3). Vertex-beats-edge-beats-face is a rule the user
    // cannot see until after they commit to a click; showing the outcome under the pointer is
    // what makes the precedence learnable at all, and is the charter's L5 (one click, one visible
    // change) read honestly — the change has to be predictable before the click, not only after.
    SolidPick m_pre;                       // what the pointer is currently over (kind None = nothing)
    bool update_solid_hover(GLCanvas3D& canvas, const wxMouseEvent& evt);  // true when it changed
    // Left-drag rubber band: sweep a rectangle over the plate to take a whole body. While
    // Preferences give left-drag to the camera it takes Shift+left-drag, as in Prepare.
    GLSelectionRectangle m_rubber;
    void pick_bodies_in_rectangle();       // resolve the swept rectangle -> whole-body selection
    bool on_mouse_impl(wxMouseEvent& evt, GLCanvas3D& canvas);   // the body; on_mouse wraps it
    // Nearest stroke + enclosing region of ONE committed sketch. Shared by the click and
    // double-click paths so they cannot disagree about what is under the pointer.
    void hit_display_sketch(const DisplaySketch& d, const Vec2d& p, double tol,
                            int& edge_feat, int& edge_reg, int& edge_ent,
                            double& edge_d, int& face_feat, int& face_reg) const;
    std::optional<wxMouseEvent> m_right_press;   // right press not yet known to be a click
    bool m_escalate_repick{true};          // re-picking the same sub-element takes the whole body
    void render_solid_highlight();
    // The above's edge and vertex highlight, from explicit arguments, so the committed selection
    // and the hover pre-highlight cannot drift apart in how they look.
    void render_solid_sel(SolidSel kind, const std::vector<Vec3d>& edge_pts, const Vec3d& vertex_pt,
                          const ColorRGBA& rgb);
    // A set of selected faces of one body, with their edges sampled once, keyed by the body's
    // shape so a recompute that rebuilt the body retires it.
    struct FaceHighlight {
        int                             body{-1};
        std::vector<int>                faces;   // sorted
        TopoDS_Shape                    shape;
        std::vector<std::vector<Vec3d>> edges;   // in the body's shape coordinates
    };
    FaceHighlight make_face_highlight(int body, std::vector<int> faces) const;
    // The faces the committed pick names: the one face of a face pick, every face of a picked
    // body. Empty for an edge or vertex pick.
    std::vector<std::pair<int, int>> picked_faces() const;
    // `cache`, rebuilt only when it no longer holds these faces of this body's current shape.
    const FaceHighlight& cached_face_highlight(FaceHighlight& cache, int body, std::vector<int> faces) const;
    void          render_face_outline(const FaceHighlight& h, bool quiet);
    std::vector<FaceHighlight> m_hl_faces;   // set_highlight_faces, one entry per body
    FaceHighlight              m_sel_hl;     // the committed Face/Whole pick
    FaceHighlight              m_pre_hl;     // the face under the pointer
    void render_datum_planes();           // translucent rectangles for datum/reference planes
    void render_sketch_plane_frame();     // the plane the live sketch is on: tint + frame, in every view (top included)
    void sketch_plane_extent(double& hu, double& hv) const;   // half sizes of that frame: the datum's own, grown to hold the sketch
    void render_view_helpers();           // world origin planes + axis triad (P / A toggles)
    bool m_show_planes{false};
    bool m_show_axes{false};
    std::vector<SketchPlane> m_datum_planes;
    std::vector<Vec2d>       m_datum_sizes;   // per-plane (u,v) full extent; empty -> default
    void render_mate_connectors();            // disc + roll quadrant + one-sided Z arrow
    // The face treatment of the same connector: a shaded low-poly relief of a bear's head in the
    // connector's own frame. Draws the plate, the snout tent and the marks; the caller still draws
    // the Z arrow, which is shared with the disc treatment.
    void render_mate_face(const Vec3d& origin, const Vec3d& X, const Vec3d& Y, const Vec3d& Z,
                          double R, const ColorRGBA& body);
    std::vector<MateConnectorGlyph> m_mate_connectors;
    std::vector<std::pair<Vec3d, Vec3d>> m_mate_links;
    GLModel m_mc_stroke_model;
    std::vector<Vec3d> m_snap_markers;
    int m_snap_active{-1};
    int m_snap_hover{-1};
    GLModel m_snap_model;
    void render_snap_markers();
    GLModel m_mc_fill_model;      // the face treatment's shaded facets
    GLModel m_solid_edge_model;
    GLModel m_body_edges_model;
    GLModel m_solid_vertex_model;
    int m_display_pick_region{-1}; // selected closed-region index within that feature (-1 none)
    // Ctrl+click adds more regions of the SAME sketch (the Onshape multi-profile pick). The primary
    // above is the latest click; these are the earlier ones. All of them extrude together.
    std::vector<int> m_display_pick_extra;
    bool region_picked(int feature, int region) const {
        return feature == m_display_pick && region >= 0
            && (region == m_display_pick_region
                || std::find(m_display_pick_extra.begin(), m_display_pick_extra.end(), region) != m_display_pick_extra.end());
    }
    // Apply a loop click: plain = replace the pick; Ctrl on a region of the same sketch = toggle it.
    void apply_loop_click(int feature, int region, bool additive);

    // Visual Extrude gizmo state (C5b). GUI-only; fed by the panel each refresh_preview.
    bool        m_ex_active{false};
    SketchPlane m_ex_plane;             // profile plane (gives normal + to_world anchor)
    Vec2d       m_ex_centroid{0,0};     // arrow base in plane coords (profile centroid)
    double      m_ex_depth{0.0};        // primary depth (= m_distance)
    double      m_ex_depth2{0.0};       // second-side depth (TwoSided, = m_distance2)
    bool        m_ex_two_sided{false};
    bool        m_ex_flip{false};
    int         m_ex_drag{-1};          // 0 = primary arrow, 1 = second arrow, -1 = none
    int         m_ex_press_x{0}, m_ex_press_y{0};   // press px to tell click-to-edit from drag
    void  render_extrude_gizmo();
    bool  hit_test_extrude_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt, int& which) const;
    void  drag_extrude_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt, int which);
    void  open_extrude_editor(int which);
    GLModel m_ex_arrow_model;

    // Datum-plane resize gizmo state (C3). GUI-only; fed by the panel while the Plane card is open.
    bool        m_dz_active{false};
    SketchPlane m_dz_plane;              // resolved datum frame (origin + axes)
    double      m_dz_usize{60.0};        // current u extent (full width)
    double      m_dz_vsize{60.0};        // current v extent (full height)
    int         m_dz_drag{-1};           // 0=+u,1=-u,2=+v,3=-v handle, 4=offset tip, -1 none
    int         m_dz_press_x{0}, m_dz_press_y{0};
    Vec3d       m_dz_anchor{Vec3d::Zero()};   // base-plane origin (offset arrow tail)
    Vec3d       m_dz_normal{0.0, 0.0, 1.0};   // base normal (offset arrow direction)
    double      m_dz_offset{0.0};             // current signed offset along the base normal
    bool        m_dz_offset_on{false};        // draw/allow the offset arrow (Offset-from-base only)
    void  render_datum_gizmo();
    bool  hit_test_datum_handle(GLCanvas3D& canvas, const wxMouseEvent& evt, int& which) const;
    void  drag_datum_handle(GLCanvas3D& canvas, const wxMouseEvent& evt, int which);
    // Helix gizmo state (plane-anchored curve + 3 drag handles). Fed by the panel while the
    // Helix card is open (sketch tool NOT active); the tool draws the live helix plus a handle
    // on each length parameter (radius/height/pitch). Taper and handedness stay on the card.
    bool        m_hx_active{false};
    SketchPlane m_hx_plane;                  // axis = plane normal, base circle in the plane
    double      m_hx_radius{10.0};
    double      m_hx_pitch{2.0};
    double      m_hx_height{20.0};
    double      m_hx_taper{0.0};             // DEGREES (cone half-angle), as the kernel reads it
    bool        m_hx_left{false};
    int         m_hx_drag{-1};               // 0=radius, 1=height, 2=pitch, -1 none
    int         m_hx_press_x{0}, m_hx_press_y{0};
    Vec3d helix_point(double t) const;       // curve point at parameter t (shared render/hit/drag)
    void  render_helix_gizmo();
    bool  hit_test_helix_handle(GLCanvas3D& canvas, const wxMouseEvent& evt, int& which) const;
    void  drag_helix_handle(GLCanvas3D& canvas, const wxMouseEvent& evt, int which);
    // Rib thickness gizmo state (plane-anchored slab footprint + 2 drag handles). Fed by the
    // panel while the Rib card is open (sketch tool NOT active); the tool draws the rib's
    // footprint outline and a handle on each side of the line at half-thickness. Dragging either
    // handle sets the full thickness (the slab is centred on the line).
    bool        m_rb_active{false};
    SketchPlane m_rb_plane;
    Vec2d       m_rb_p0{Vec2d::Zero()};      // rib line endpoints, in plane coords
    Vec2d       m_rb_p1{Vec2d::Zero()};
    double      m_rb_thickness{2.0};
    int         m_rb_drag{-1};               // 0 = +perp handle, 1 = -perp handle, -1 none
    void  render_rib_gizmo();
    bool  hit_test_rib_handle(GLCanvas3D& canvas, const wxMouseEvent& evt, int& which) const;
    void  drag_rib_handle(GLCanvas3D& canvas, const wxMouseEvent& evt, int which);
    // Datum base picker (translucent clickable origin/datum planes)
    bool        m_dbp_active{false};
    std::vector<SketchPlane>  m_dbp_planes;
    std::vector<int>          m_dbp_base;
    std::vector<std::string>  m_dbp_labels;
    int         m_dbp_hover{-1};
    double      dbp_half_extent() const;   // bed-derived square size
    std::vector<SketchPlane> dbp_squares(double half) const;   // reference_square of each entry
    void render_reference_axes(const Vec3d& origin, double half);
    void render_base_pick();
    int  hit_test_base_pick(GLCanvas3D& canvas, const wxMouseEvent& evt) const;

    // 3D sketch state.
    bool               m_s3_active{false};
    std::vector<Vec3d> m_s3_pts;
    std::vector<Vec3d> m_s3_targets;
    Vec3d              m_s3_start{Vec3d::Zero()};   // working plane origin until the first point exists
    int                m_s3_axis{2};                // working-plane normal: 0 X, 1 Y, 2 Z
    bool               m_s3_smooth{false};
    Vec3d              m_s3_cursor{Vec3d::Zero()};
    bool               m_s3_has_cursor{false};
    bool               m_s3_snapped{false};
    int                m_s3_press_x{0}, m_s3_press_y{0};
    bool               m_s3_pending{false};
    GLModel            m_s3_model;
    void   s3_update_cursor(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   s3_finish();
    void   s3_notify() const { if (on_sketch3d_state) on_sketch3d_state(m_s3_axis, int(m_s3_pts.size()), m_s3_smooth); }
    void   render_sketch3d();
    void   draw_strokes3d(GLModel& model, const std::vector<std::pair<Vec3d, Vec3d>>& segs, double hw, const ColorRGBA& color);

    // Move-body gizmo state: 3 world-axis translate arrows + 3 world-axis rotate rings.
    // Delta model: offset/rot are deltas about a fixed pivot, composed onto m_mv_base_xform
    // (the body's pose when Move opened) so rotation works even on an already-placed body.
    bool        m_mv_active{false};
    int         m_mv_body{-1};
    Vec3d       m_mv_base{Vec3d::Zero()};      // pivot = body's world centroid at Move-open
    Vec3d       m_mv_offset{Vec3d::Zero()};    // delta translation along world X/Y/Z
    Transform3d m_mv_base_xform{Transform3d::Identity()};  // pose when Move opened
    Eigen::Matrix3d m_mv_rot{Eigen::Matrix3d::Identity()}; // accumulated delta rotation (world, about pivot)
    Eigen::Matrix3d m_mv_rot_start{Eigen::Matrix3d::Identity()}; // rot snapshot at arc-drag start
    double      m_mv_arc_a0{0.0};              // mouse angle on the ring at drag start
    int         m_mv_drag{-1};                 // 0..2 = X/Y/Z arrow, 3..5 = X/Y/Z ring, -1 none
    double      m_mv_radius{0.0};              // body bounding-sphere radius (mm); 0 = unknown
    int         m_mv_press_x{0}, m_mv_press_y{0};
    double      m_mv_grab_along{0.0};          // arrow grab point's distance from the anchor; NaN = unknown
    Transform3d compose_move_xform() const;    // T(offset)*T(pivot)*rot*T(-pivot)*base_xform
    void  ring_basis(int axis, Vec3d& e, Vec3d& u, Vec3d& v) const;  // world axis + in-plane basis
    void  render_move_gizmo();
    // Gizmo arm length (world mm): scales with the body so the rings clear its surface.
    double move_gizmo_arm(const Camera& cam) const;
    bool  hit_test_move_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt, int& axis) const;
    bool  hit_test_move_arc(GLCanvas3D& canvas, const wxMouseEvent& evt, int& axis) const;
    void  drag_move_arc(GLCanvas3D& canvas, const wxMouseEvent& evt, int axis);
    bool  arc_mouse_angle(GLCanvas3D& canvas, const wxMouseEvent& evt, int axis, double& ang) const;
    void  open_move_editor(int axis);
    GLModel m_mv_arrow_model;

    // Fillet/Chamfer radius gizmo state (single world-space arrow at the picked edge midpoint).
    bool        m_fl_active{false};
    float       m_label_rect[4]{0, 0, 0, 0};
    bool        m_label_valid{false}, m_label_pending{false};
    void        note_label(const Vec2d&) { m_label_pending = true; }   // the next draw_text is the gizmo's value label
    Vec3d       m_fl_anchor{Vec3d::Zero()};    // edge midpoint (world, already body-transformed)
    Vec3d       m_fl_dir{Vec3d::UnitZ()};      // unit radius direction (perp to edge, outward)
    double      m_fl_radius{1.0};              // current radius (= dressup size)
    bool        m_fl_drag{false};
    int         m_fl_press_x{0}, m_fl_press_y{0};
    double      m_fl_grab_proj{0.0};           // axis projection at grab (relative drag reference)
    double      m_fl_grab_radius{1.0};         // radius at grab (relative drag reference)
    void  render_fillet_gizmo();
    bool  hit_test_fillet_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt) const;
    double fillet_axis_proj(GLCanvas3D& canvas, const wxMouseEvent& evt) const;  // NaN if camera∥axis
    void  start_fillet_drag(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void  drag_fillet_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void  open_fillet_editor();
    GLModel m_fl_arrow_model;

    // Hole gizmo state. The hole is a positioned circular cut on m_hl_plane at (m_hl_x, m_hl_y);
    // the footprint circle is drawn on the plane, the diameter arrow runs along the plane u-axis,
    // the depth arrow along +normal (matching the kernel's make_extrude). Three draggable handles:
    // 0 = centre (reposition in plane u/v), 1 = diameter, 2 = depth (only shown when !through).
    bool        m_hl_active{false};
    SketchPlane m_hl_plane;
    double      m_hl_x{0.0}, m_hl_y{0.0};      // centre on the plane (u/v mm)
    double      m_hl_diameter{6.0};
    double      m_hl_depth{10.0};
    bool        m_hl_through{true};
    // #2 Part B: face (u,v) bounds, so the construction dims read as distance from the face SIDES
    // (umin/vmin = two adjacent edges) rather than from the centre. Off for a dropdown-plane hole.
    bool        m_hl_has_bounds{false};
    double      m_hl_umin{0}, m_hl_umax{0}, m_hl_vmin{0}, m_hl_vmax{0};
    int         m_hl_drag{-1};                 // 0=centre, 1=diameter, 2=depth, 3=X-dim, 4=Y-dim, -1=none
    int         m_hl_press_x{0}, m_hl_press_y{0};
    double      m_hl_grab_proj{0.0};           // diameter/depth axis projection at grab (relative)
    double      m_hl_grab_val{0.0};            // radius (diameter drag) or depth at grab
    Vec2d       m_hl_grab_uv{0.0, 0.0};        // centre drag: plane-projected grab point
    double      m_hl_grab_x{0.0}, m_hl_grab_y{0.0};   // centre drag: x/y at grab
    void   render_hole_gizmo();
    int    hit_test_hole_handle(GLCanvas3D& canvas, const wxMouseEvent& evt) const;  // 0/1/2/-1
    double hole_axis_proj(GLCanvas3D& canvas, const wxMouseEvent& evt,
                          const Vec3d& anchor, const Vec3d& dir) const;   // NaN if camera∥axis
    void   start_hole_drag(GLCanvas3D& canvas, const wxMouseEvent& evt, int which);
    void   drag_hole_handle(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   open_hole_editor(int which);
    GLModel m_hl_stroke_model;

    // Thread gizmo state (mirrors the hole gizmo; radius arrow uses an R label, length arrow is
    // always shown). Handles: 0 = centre (thread_x/y), 1 = radius, 2 = length.
    bool        m_th_active{false};
    SketchPlane m_th_plane;
    double      m_th_x{0.0}, m_th_y{0.0};
    double      m_th_radius{5.0};
    double      m_th_height{10.0};
    int         m_th_drag{-1};                 // 0=centre, 1=radius, 2=length, -1=none
    int         m_th_press_x{0}, m_th_press_y{0};
    double      m_th_grab_proj{0.0};
    double      m_th_grab_val{0.0};
    Vec2d       m_th_grab_uv{0.0, 0.0};
    double      m_th_grab_x{0.0}, m_th_grab_y{0.0};
    void   render_thread_gizmo();
    int    hit_test_thread_handle(GLCanvas3D& canvas, const wxMouseEvent& evt) const;  // 0/1/2/-1
    void   start_thread_drag(GLCanvas3D& canvas, const wxMouseEvent& evt, int which);
    void   drag_thread_handle(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   open_thread_editor(int which);
    GLModel m_th_stroke_model;

    // Shell gizmo state (single inward thickness arrow at the picked face centroid).
    bool        m_sh_active{false};
    Vec3d       m_sh_anchor{Vec3d::Zero()};    // picked face centroid (world)
    Vec3d       m_sh_dir{Vec3d::UnitZ()};      // inward unit direction (-outward normal)
    double      m_sh_thickness{2.0};
    bool        m_sh_drag{false};
    int         m_sh_press_x{0}, m_sh_press_y{0};
    double      m_sh_grab_proj{0.0};
    double      m_sh_grab_val{2.0};
    void   render_shell_gizmo();
    bool   hit_test_shell_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt) const;
    void   start_shell_drag(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   drag_shell_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   open_shell_editor();
    GLModel m_sh_stroke_model;

    // Revolve gizmo state (arc center = projection of the profile centroid onto the axis).
    bool        m_rv_active{false};
    Vec3d       m_rv_center{Vec3d::Zero()};   // arc center on the axis (world)
    Vec3d       m_rv_axis{Vec3d::UnitX()};    // revolve axis unit dir (world)
    Vec3d       m_rv_ref{Vec3d::UnitY()};     // angle-0 reference dir (perp to axis, toward profile)
    double      m_rv_radius{10.0};            // arc radius = profile perpendicular distance (world)
    double      m_rv_angle{360.0};            // current sweep magnitude (deg, 1..360)
    bool        m_rv_flip{false};             // sweep sense (matches the kernel's negative-angle flip)
    bool        m_rv_drag{false};
    int         m_rv_press_x{0}, m_rv_press_y{0};
    void   render_revolve_gizmo();
    bool   hit_test_revolve_handle(GLCanvas3D& canvas, const wxMouseEvent& evt) const;
    void   drag_revolve_arc(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   open_revolve_editor();
    GLModel m_rv_stroke_model;

    // Draft gizmo state (arc center = picked face centroid; axis = world +Z, taper pull direction).
    bool        m_dr_active{false};
    Vec3d       m_dr_center{Vec3d::Zero()};   // arc center = face centroid (world)
    Vec3d       m_dr_axis{Vec3d::UnitZ()};    // draft axis = world +Z (pull direction)
    Vec3d       m_dr_ref{Vec3d::UnitX()};     // angle-0 reference dir (perp to axis)
    double      m_dr_radius{10.0};            // arc radius (world)
    double      m_dr_angle{5.0};              // current sweep magnitude (deg, [-89, 89])
    bool        m_dr_drag{false};
    int         m_dr_press_x{0}, m_dr_press_y{0};
    void   render_draft_gizmo();
    bool   hit_test_draft_handle(GLCanvas3D& canvas, const wxMouseEvent& evt) const;
    void   drag_draft_arc(GLCanvas3D& canvas, const wxMouseEvent& evt);
    GLModel m_dr_stroke_model;
    std::function<void(double)> m_on_draft_angle_changed;

    // Cut gizmo state (plane normal arrow + wire rectangle at the current offset).
    bool        m_ct_active{false};
    Vec3d       m_ct_base{Vec3d::Zero()};       // body centre projected into the cut plane
    Vec3d       m_ct_n{Vec3d::UnitZ()};         // cut plane normal (unit)
    Vec3d       m_ct_u{Vec3d::UnitX()};         // cut plane U axis (unit)
    Vec3d       m_ct_v{Vec3d::UnitY()};         // cut plane V axis (unit)
    double      m_ct_offset{0.0};
    double      m_ct_half{10.0};
    bool        m_ct_drag{false};
    double      m_ct_grab_val{0.0};
    double      m_ct_grab_proj{0.0};
    void   render_cut_gizmo();
    bool   hit_test_cut_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt) const;
    void   start_cut_drag(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   drag_cut_arrow(GLCanvas3D& canvas, const wxMouseEvent& evt);
    GLModel m_ct_stroke_model;
    GLModel m_ct_rect_model;
    std::function<void(double)> m_on_cut_offset_changed;

    // Pattern gizmo state. Linear arrow along m_pt_dirw from m_pt_base; circular arc like Revolve
    // but axis = m_pt_normal through m_pt_origin (the world XY plane by default).
    bool   m_pt_active{false};
    bool   m_pt_circular{false};
    Vec3d  m_pt_base{Vec3d::Zero()};     // target body centroid (world): linear anchor / radius ref
    Vec3d  m_pt_dirw{Vec3d::UnitX()};    // linear march direction (world)
    Vec3d  m_pt_origin{Vec3d::Zero()};   // circular rotation axis origin (world)
    Vec3d  m_pt_normal{Vec3d::UnitZ()};  // circular rotation axis (world)
    Vec3d  m_pt_cref{Vec3d::UnitX()};    // circular angle-0 reference dir (perp to normal, toward body)
    Vec3d  m_pt_ccenter{Vec3d::Zero()};  // circular arc center (foot of body centroid on the axis)
    double m_pt_radius{10.0};            // circular arc radius (world)
    int    m_pt_count{3};
    double m_pt_spacing{20.0};
    double m_pt_angle{360.0};
    bool   m_pt_drag{false};
    int    m_pt_press_x{0}, m_pt_press_y{0};
    void   render_pattern_gizmo();
    bool   hit_test_pattern_handle(GLCanvas3D& canvas, const wxMouseEvent& evt) const;
    void   drag_pattern_handle(GLCanvas3D& canvas, const wxMouseEvent& evt);
    void   open_pattern_editor();
    GLModel m_pt_stroke_model;
};

// What a constraint verb needs picked, in the words a user can act on BEFORE clicking. Mirrors
// plan_entity_constraint (SketchEngine.cpp) case for case: when that planner changes what it
// accepts, change this. Returns nullptr for types with no entity-pick route. Untranslated
// literals - the caller wraps them (_L / _u8L).
inline const char* constraint_requirement(SketchConstraintType t)
{
    using T = SketchConstraintType;
    switch (t) {
    case T::Horizontal: case T::Vertical:   return "pick 1 straight line";
    case T::Parallel: case T::Perpendicular:
    case T::Collinear:                      return "pick 2 straight lines";
    case T::EqualLength:                    return "pick 2 straight lines (or 2 circles/arcs for equal radius)";
    case T::EqualRadius: case T::Concentric:return "pick 2 circles or arcs";
    case T::Angle:                          return "pick 2 straight lines";
    case T::Coincident:                     return "pick 2 entities; their nearest points are joined";
    case T::Tangent:                        return "pick a line and a circle/arc, or 2 circles/arcs";
    case T::Midpoint:                       return "pick 1 point and 1 straight line";
    case T::Symmetric:                      return "pick 2 points (or 2 lines), then the mirror axis line LAST";
    case T::SymmetricAboutX:
    case T::SymmetricAboutY:                return "pick 2 points or 2 lines";
    case T::Radius: case T::Diameter:       return "pick 1 circle or arc";
    case T::Fix:                            return "pick 1 entity (its point or centre is anchored)";
    case T::DistanceX: case T::DistanceY:   return "pick 2 entities; their nearest points are measured";
    default:                                return nullptr;
    }
}

}} // namespace Slic3r::GUI

#endif // slic3r_DesignSketchTool_hpp_
