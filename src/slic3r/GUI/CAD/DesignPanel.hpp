#ifndef slic3r_DesignPanel_hpp_
#define slic3r_DesignPanel_hpp_

#include <cstddef>
#include <cstdint>
#include <cstddef>
#include <libslic3r/Color.hpp>
#include <string>
#include <utility>
#include "libslic3r/Color.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include <wx/accel.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/colour.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/statline.h>

#include <set>
#include <vector>
#include <memory>
#include <functional>
#include <map>
#include <optional>

#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/GeometryEngine.hpp"   // MeshBrepStats
#include "libslic3r/CAD/Quotes.hpp"
#include "libslic3r/CAD/SketchImport.hpp"         // ImportRegions: Text and SVG outlines
#include "libslic3r/CAD/Quotes.hpp"
#include "slic3r/GUI/CAD/DesignCardModel.hpp"
#include "slic3r/GUI/CAD/DesignImGuiUi.hpp"
#include "slic3r/GUI/CAD/DesignInteraction.hpp"   // CadLevel: what one Esc press means
#include "slic3r/GUI/AuiMgr.hpp"
#include "slic3r/GUI/Lazy.hpp"
#include "slic3r/GUI/CAD/DesignOffer.hpp"
#include <wx/stattext.h>

class ComboBox;    // Orca dropdown (Widgets/ComboBox.hpp) — replaces wxChoice everywhere here
class StaticBox;   // Orca rounded card frame (Widgets/StaticBox.hpp)
class wxCheckBox;
class wxCheckListBox;
class wxSpinCtrl;
class wxSpinCtrlDouble;
class wxStaticText;
class wxStaticLine;
class Button;      // Orca-styled button (Widgets/Button.hpp)
class CheckBox;    // Orca teal checkbox (Widgets/CheckBox.hpp)
class DropDown;    // Orca themed popup list (Widgets/DropDown.hpp)
class wxSizer;
// wxBoxSizer, wxTextCtrl and wxListCtrl are used here as pointers only, so a forward
// declaration is enough — but they must be declared. Every ordinary build happened to pull
// them in transitively through the wx/panel.h + wx/scrolwin.h chain. The Snapmaker fork's
// Flatpak build does not, and it failed to compile this header with "'wxTextCtrl' does not
// name a type; did you mean 'wxTreeCtrl'?". Declaring them keeps the header self-contained
// instead of relying on whatever a particular wx configuration happens to include.
class wxBoxSizer;
class wxTextCtrl;
class wxListCtrl;
class wxFont;
class Button;
class wxPanel;
class ScalableButton;

namespace Slic3r { namespace GUI {

// Logs "Design: <name> <ms> ms" when its scope took 5 ms or more: where the time of an edit goes (kernel rebuild or UI refresh).
struct PhaseLog {
    explicit PhaseLog(const char* name);
    ~PhaseLog();
private:
    const char* m_name;
    long long   m_t0;
};

class DesignTextDialog;
class DesignRowList;

class DesignCanvas;

// What design_select selects in the model at rest (DesignPanel::mcp_select()), by the kind of click that would
// select it: a body (its row of the Bodies list), a face, an edge set or a vertex of `body` (a click in the view;
// `edges` the last the current edge, `vertex` its id as body_describe numbers them), a reference plane (`plane`: 0
// XY, 1 XZ, 2 YZ), a closed loop of committed sketch `sketch` (`loop`, numbered as sketch_describe numbers the
// sketch's closed_loops and extrude takes it), or a row of the Feature list (`feature`). None clears the selection.
struct DesignSelection
{
    enum class Kind { None, Body, Face, Edges, Vertex, Plane, Loop, Feature } kind = Kind::None;
    int              body = -1;
    int              face = -1;
    std::vector<int> edges;
    int              vertex  = -1;
    int              plane   = -1;
    int              sketch  = -1;
    int              loop    = -1;
    int              feature = -1;
};

// Design (CAD) tab: a sketch-first, Onshape-style form-driven CAD panel.
// Sketch and Extrude are independent tools: the user creates a Sketch first,
// then selects it and Extrudes to produce a solid.
struct SidebarCtx;   // DesignSidebarMirror.cpp

class DesignPanel : public wxPanel, public LazyInstance<DesignPanel>
{
public:
    explicit DesignPanel(wxWindow* parent);
    void on_tab_shown();        // re-sync bed to the active printer when the Design tab is activated
    void on_tab_hidden();       // another tab took over: take the viewport status line down with us
    void focus_viewport();      // the tab was selected: the viewport, the keyboard's owner in this tab, takes it
    // Prepare -> Design: each mesh becomes its own editable B-rep body (Import feature), the group centred on the bed.
    // Same path as the Import mesh button on a 3MF, without the file in between.
    void import_mesh_parts(const std::vector<TriangleMesh>& parts, const wxString& label);
    // From MainFrame, like the other pages: re-rasterise the icons at the new scale, and on a theme
    // switch also move every token colour onto the new theme.
    void msw_rescale();
    void on_sys_color_changed();
    void unbind_canvas_event_handlers();   // app close / language switch, from the plater's teardown
    void reset_canvas_volumes();
    void shutdown();            // app close / language switch, from MainFrame: save the window layout
    void reset_window_layout(); // View > Reset Window Layout, with Prepare's
    void clear_document();      // New Project / Open Project: drop the document with the project
    // Rebuild off the UI thread (progress dialog only if it turns out to be slow), so a feature
    // op on a heavy imported solid does not freeze the window. Returns m_doc.recompute()'s result.
    // Push the document's recipe into the Model so ANY save path persists it (vjk5).
    void sync_recipe_to_model();
    bool recompute_guarded(const wxString& message);

    // What Commit to Plate sends: one object with a part per body (an assembly, which keeps the
    // bodies' relative placement), or, "as bodies", one Prepare object per body. The split
    // button's dropdown switches it, like Prepare's Slice button, without committing.
    enum class CommitMode { Assembly, Bodies };
    CommitMode commit_mode() const { return m_commit_mode; }
    // Commit to Plate in `mode`, as one Prepare undo step, then show Prepare. An open feature card is confirmed first
    // (confirm_card_first()), and a Confirm that does not take stops it there. Returns the new object indices (empty
    // when nothing was sent: no body, every body hidden, or that Confirm) and, in `bodies_sent`, the bodies they carry.
    // The button and MCP's commit both run this.
    std::vector<size_t> commit_to_plate(CommitMode mode, std::vector<int>* bodies_sent = nullptr);
    // Export STEP… without its file dialog: every body at its Move-gizmo position, as native
    // B-rep, to a UTF-8 path; the status line reports the result. False with `err` on failure.
    bool export_step_to(const std::string& path_utf8, std::string& err);

    // The Feature tree's edits of several rows, each batch one undo step.
    void delete_features(std::vector<int> rows);              // several Feature tree rows, one undo step
    void toggle_features(const std::vector<int>& rows);       // show/hide them, one undo step
    void reorder_feature(int f, int dst);                     // move row f to dst, one undo step
    void finish_batch_edit(bool any, const std::string& why);

    // The Feature tree's and Bodies list's edits, by index rather than the selected row: their
    // handlers resolve the row and call these, and so does MCP. Each refreshes the tree, viewport
    // and status line. A tree edit is one Design undo step, and one the kernel refuses (a consumer
    // moved above its input, a feature a later one cannot do without) leaves none, with
    // m_doc.error saying why. False when refused, or when an open tool or Move holds an index
    // (delete and move only).
    bool delete_feature(int f);
    bool move_feature(int f, int delta);   // -1 up, +1 down; false past either end
    bool show_feature(int f, bool shown);  // CadFeature::enabled; true when it already was
    void rename_feature(int f, const std::string& name);   // its own undo step
    // The body behind body b goes by deleting the feature that made it (CadBody::source_feature),
    // which can take other features with it; false when no feature claims the body.
    bool delete_body(int b);
    // A body's name and colour are saved in the recipe but are not in the undo history; its
    // visibility is view state, in neither.
    void rename_body(int b, const std::string& name);
    void set_body_color(int b, const ColorRGBA& color);
    void show_body(int b, bool shown);

    // MCP hooks: let the MCP server's Design commands (Mcp/Tools/Design*.cpp) drive and
    // perceive the SAME kernel the GUI uses. Called only on the wx main thread.
    CadDocument& mcp_doc()        { return m_doc; }            // live document (read + mutate)
    CadUndoRun&  mcp_undo_run()   { return m_mcp_undo_run; }   // the MCP undos in a row on m_doc's history
    // Refresh tree + viewport + status after a change; `ok` false says "Edit rejected: <m_doc.error>".
    void         mcp_after_change(bool ok = true) { after_tree_edit(ok); }
    // The name a card gives the feature it adds ("Extrude 3"), numbered on from the GUI's features.
    std::string  mcp_feature_name(const wxString& kind) { ++m_feature_counter; return feature_name(kind); }
    DesignCanvas* mcp_viewport()  { return m_viewport; }        // live sketch + 3D view
    // The dimensions of the selected body (every body while none is selected) drawn over the viewport, as a drawing office
    // draws them (design_show_dimensions). Returns whether they are shown now; the quotes counted are what is drawn.
    // Refuses, drawing nothing, to show them where the design has no body.
    bool mcp_show_dimensions(bool show, std::string& why, int* count = nullptr);
    // View state of body b that the recipe does not hold: whether its eye in the Bodies list is
    // on, and whether the Move gizmo, Place on Face or body_place placed it away from where the
    // recipe builds it (Commit and STEP export send it where it is shown).
    bool mcp_body_shown(int b) const { return b < 0 || b >= int(m_body_visible.size()) || m_body_visible[b]; }
    bool mcp_body_moved(int b) const
    {
        return b >= 0 && b < int(m_body_xform.size()) && !m_body_xform[b].isApprox(Transform3d::Identity());
    }
    // Open a sketch session on `plane` as picking that plane or face for a sketch does, without the
    // tool menu the click pops up; `on` names the plane on the status line.
    void mcp_begin_sketch(const SketchPlane& plane, const wxString& on) { m_attach_body = m_attach_face = -1; begin_sketch_session(plane, on, false); }
    // Re-open committed sketch `feature` in the sketch session, as Edit on its Feature tree row does
    // (begin_sketch_edit()). False, with the reason in `why`, while a sketch is open, and for a feature
    // begin_sketch_edit() refuses.
    bool mcp_edit_sketch(int feature, std::string& why);
    // The committed sketch the open sketch session edits, or -1 for a new sketch or none.
    int  mcp_edited_sketch() const { return m_ui_mode == UiMode::Sketch ? m_edit_index : -1; }
    // Drop the open sketch session without the Discard dialog a person gets, the edit of a re-opened sketch
    // with it, and leave Sketch mode: the panel's mode, which the keyboard map is dispatched on, as well as
    // the canvas tool's.
    void mcp_cancel_sketch();
    // What the sketch commit handler did with the session it was handed: added a new Sketch feature
    // (`committed`), or put the edited one in its place (`replaced` too), at `index`; or neither, and
    // `error` says why.
    struct SketchFinish
    {
        bool        committed = false;
        bool        replaced  = false;
        int         index     = -1;
        std::string error;
    };
    // The sketch's Confirm: keep a ready edit-op, transform or chain, commit the open sketch through the
    // commit handler, and leave Sketch mode. Returns what the handler did.
    SketchFinish mcp_finish_sketch();
    // The axis a fresh Revolve card offers for a sketch's entities: its only centerline (construction
    // line), which is what a profile is drawn around, or -1 for the plane axis.
    static int default_revolve_axis_entity(const std::vector<SketchEntity>& ents);
    // The offer table's verbs without a right-click: a Design command with no arguments, a Speed Dial
    // action or an agent's call, fires one by id, so every verb is reachable — including the items with
    // no keyboard shortcut, which are otherwise invisible to anything that parses key tables.
    int  mcp_offer_selection_kind() const { return offer_selection_kind(); }  // OfferSel as int
    // A ribbon / menu verb that opens a tool card. Always available outside the sketch: the card shows its settings and says what
    // is still to be selected.
    static bool offer_verb_opens_card(const struct DesignTool& v);
    // Whether the right-click menu offers the sketch's verbs now, not the model's (sketch_map_applies()).
    bool mcp_sketch_map_applies() const { return sketch_map_applies(); }
    void mcp_run_action(const char* action) { run_offer_action(action); }     // dispatch an entry's handler (`action`)
    // Defined out of line in DesignPanel.cpp: it needs kDesignTools, which this header deliberately
    // does not include (the table is generated and belongs to the offer-menu code).
    bool mcp_run_verb(const char* verb_id);
    // The text the status line shows, as the person reads it, in the UI's language.
    wxString mcp_status() const;
    // Whether the Text dialog is open: the tab's one modeless dialog, which leaves a call that opened it free.
    bool mcp_text_dialog_open() const { return m_text_dlg != nullptr; }
    // A Text feature's outline: f.text_string, f.text_height mm high, in `font`, written to f.imported_regions, with
    // the font as f.text_font (WxFontUtils::store_wxFont). The Text dialog outlines what is typed through it. False,
    // with the reason in `why` and `f` as it was, for a font that cannot be loaded and for text with no outline.
    bool outline_text(CadFeature& f, const wxFont& font, std::string& why) const;
    // sketch_text's and feature_edit's outline: `text` in face `font` with `bold` and `italic`, or with `font` empty in
    // f's own font (f.text_font, the stored value), or for a new text with none the face a new text starts in, the
    // Text dialog's; `height` mm high (0: the height a new text starts at). Written to f.text_string, f.text_height
    // and as outline_text() writes. Changes nothing else, so that a command refuses with it before any change. False,
    // with the reason in `why`, for a face that is not installed and what outline_text() refuses.
    bool mcp_outline_text(CadFeature& f, const std::string& text, const std::string& font, bool bold, bool italic,
                          double height, std::string& why) const;
    // The Text feature the Text dialog adds, from arguments: mcp_outline_text()'s, centred at `position` on `plane`,
    // on the face of body `face_body` unless that is -1. Appended without a checkpoint or a rebuild; returns its index,
    // or -1 with the reason in `why`, adding nothing, for what mcp_outline_text() refuses.
    int mcp_push_text(const std::string& text, const std::string& font, bool bold, bool italic, double height,
                      const SketchPlane& plane, int face_body, const Vec2d& position, std::string& why);
    // The art feature Insert SVG adds on the model, named after `base_name`: `regions`, which are centred on the
    // origin, placed with their centre at `position` on `plane`, on the face of body `face_body` unless that is -1.
    // Appended without a checkpoint or a rebuild; returns its index.
    int mcp_push_art(const ImportRegions& regions, const wxString& base_name, const SketchPlane& plane, int face_body,
                     const Vec2d& position);
    // Would a call of the MCP server's Design commands collide with what the GUI is doing — a
    // rebuild in progress, an open feature card, a sketch session? A rebuild refuses every call,
    // since its worker owns the document; the rest refuse only one that changes something
    // (`read_only` false). `sketch_method` = it drives the live sketch rather than the feature
    // list, which a sketch session admits, a re-opened sketch's as a new one's. Fills `why` when
    // it would.
    bool mcp_busy(bool read_only, bool sketch_method, std::string& why) const;
    // Load the project's recipe into an empty document, as showing the tab does. The MCP server's
    // Design commands may be the first thing to touch the Design tab after a project was opened.
    void hydrate_from_model();

    // The view switches that are not the canvas's, set by value for view_set; the toolbar's and the rows'
    // toggles go through these. The section view is one horizontal clip at world height `z` that keeps the
    // lower half, or the upper one with `keep_upper`; turned on with no z it cuts at the model's middle
    // height. Turned off, z and keep_upper are left as they were.
    struct SectionView
    {
        bool   on         = false;
        double z          = 0;
        bool   keep_upper = false;
    };
    SectionView section_view() const { return {m_section_on, m_section_cut_z, m_section_upper}; }
    void        set_section_view(bool on, std::optional<double> z, bool keep_upper);
    // The Origin row's eye: the XY, XZ and YZ planes kept up, where a click picks one. Off drops a picked
    // plane. Saved in the app's config, as the row's eye saves it.
    void set_origin_shown(bool on);
    bool origin_shown() const { return m_show_origin; }
    // The Bed row's eye: the printer bed drawn, or not; saved in the app's config too.
    void set_bed_shown(bool on);
    bool bed_shown() const { return m_show_bed; }

    // design_select: select `s` as the click that selects it does, through the handlers that click runs. The whole
    // request is checked first, every id against the model and against what a click could pick now (a body shown, a
    // loop the view shows, a plane while the Origin row's planes are up or Sketch waits for its plane); one that fails
    // changes nothing: an id that names nothing, or the wrong kind of thing, returns false with the reason in `why`,
    // and what the view cannot take now (a suppressed sketch, a loop not on show, no plane up for a click) throws
    // Mcp::CadPrecondition, as a view not built throws Mcp::no_design_view(). Otherwise whatever is selected goes first, of every
    // kind (the solid and loop picks, the Feature list's and Bodies list's rows, the picked reference plane), so that
    // one form never leaves another's behind, and a feature's highlight is in place when this returns. For the model
    // at rest: design_gate() refuses the call while a card or anything else a click would feed is open.
    bool mcp_select(const DesignSelection& s, std::string& why);
    // The selected row of the Feature list, a feature index, or -1.
    int mcp_feature_row() const;
    // The reference plane picked in the view (0 XY, 1 XZ, 2 YZ), which the next Sketch opens on, or -1.
    int mcp_picked_plane() const;

    // What design_confirm_tool and design_cancel_tool act on now: "text" (the Text dialog), then in the order tool_cancel() takes
    // them "value" (a value field), "move" (a body Move), "insert" (a text or art placement), "card" (a feature card),
    // "plane_pick" (Sketch waiting for its plane), "sketch" (a sketch session), "constrain" (Constrain mode); nullptr
    // for nothing. The Confirm, tool_confirm(), acts on each of them but "text", which has its own OK and Cancel, and
    // "plane_pick".
    const char* mcp_open_tool() const;
    // What design_confirm_tool did: what was open (mcp_open_tool()), whether it took the Confirm, the feature it added or
    // edited (-1 for none) and what is still open ("" for nothing).
    struct ConfirmOutcome
    {
        std::string was;
        bool        ok      = false;
        int         feature = -1;
        std::string open;
    };
    // design_confirm_tool: the Text dialog's OK, else the tab's Confirm, as tool_confirm() runs it. False, changing nothing,
    // with the reason in `why`: nothing is open, Sketch waits for its plane, the Text dialog's OK is off (its size line
    // as the reason), or the Confirm is off (confirm_enabled()), with the status line as the reason.
    bool mcp_confirm_tool(ConfirmOutcome& out, std::string& why);
    // design_cancel_tool: the Text dialog's Cancel, else the tab's Cancel, as tool_cancel() runs it, but an open sketch is
    // discarded without the dialog a person gets, as mcp_cancel_sketch() discards it. `was` names what was open; false
    // with `why` when nothing is.
    bool mcp_cancel_tool(std::string& was, std::string& why);

    // body_place: where body `body` stands for Commit to Plate and Export STEP, outside the history, as the Bodies row's
    // Move and Place on Face set it. Moved by `move` (world mm) and turned by `angle_deg` about world axis `axis` (0 x,
    // 1 y, 2 z; -1 for no turn) through its centre, added to where it stands, as the Move / Rotate card composes it.
    // False, changing nothing, with the reason in `why`, for a body the model does not have; throws
    // Mcp::CadPrecondition, changing nothing, for one its display does not show.
    bool mcp_place_body(int body, const Vec3d& move, int axis, double angle_deg, std::string& why);
    // Place on Face of body `body`'s face `face`; false, changing nothing, with `why` for a body or face the model does
    // not have; throws Mcp::CadPrecondition, changing nothing, for a body its display does not show or whose
    // placement turns the face's normal into no direction.
    bool mcp_place_body_on_face(int body, int face, std::string& why);
    // Body `body` back where the model has it.
    void mcp_reset_body_placement(int body);
    // Where body `body` stands: its placement, the identity where the model has it.
    Transform3d mcp_body_placement(int body) const;

private:
    enum class Tool { None, Sketch, Extrude, Dressup, Hole, Thread, Shell, Revolve, Sweep, Pattern, Plane, Loft, Draft, Boolean, Cut, Insert, Axis, CoordSys, SurfaceExtrude, SurfaceRevolve, SurfaceLoft, SurfaceFill, SurfaceOffset, ThickenSurface, Transform, Mirror, Thicken, Rib, Project, DeleteFace, Helix, Mate, Sheet };
    // Which numeric fields an expression can be bound to, per feature type. A member rather
    // than a file-static helper so Tool — 32 values of purely internal card state — does not
    // have to become part of this panel's public API just to be named in a signature.
    static std::vector<std::string> fields_for_tool(Tool t);
    // Plane tool: which datum reference the next solid pick fills (declared early so the
    // method decls + card lambdas below can name it).
    enum class PlanePick { None, FaceA, FaceB, EdgeA, EdgeB };
    enum class AxisPick { None, Face, Edge };
    // The reference slot of the open card that waits for the next click in the viewport (a card's pick slots, DesignCardModel.hpp).
    SlotField* m_armed_slot{nullptr};
    void arm_slot(SlotField* s);   // light `s`, un-light the one armed before, tell the user what to click
    void sync_slots();             // names, lit state and the hint line of the open card follow the state
    // Revolve / Surface Revolve: a click on a committed sketch in the viewport lands in the armed slot
    bool sketch_take_pick(int feat, int entity);
    void fill_sweep_paths();   // the path list: every sketch but the profile
    enum class CoordSysPick { None, Face, Edge };

    // Onshape-style contextual top toolbar: only the active mode's tool group is
    // shown (Feature = sketch/extrude/dress/hole/thread; Sketch = entity tools;
    // Constrain = constraints + edit ops), never every tool at once.
    enum class UiMode { Feature, Sketch, Constrain };
    void set_ui_mode(UiMode m);
    void apply_dof_status(int dof, bool ok, bool has_constraints);
    // Unified action-bar dispatch: one Confirm / one Cancel for every tool and mode.
    // ✓ : commit the active feature / sketch / constrain session. False when what was open did not take it: a value
    // that is no number, a card that refused its feature or could not rebuild with it, a sketch not committed.
    bool tool_confirm();
    void tool_cancel();         // ✗ : cancel the active feature / discard / exit
    // Esc. ONE press unwinds ONE level of the interaction stack (DesignInteraction.hpp), and no
    // level of it destroys committed work. escape_level() answers which level the press belongs
    // to; escape() acts on exactly that one. Every Esc in the tab routes through here: handled
    // in places that cannot see each other, two presses in a row could reach past a tool and
    // discard the sketch under it.
    CadLevel escape_level() const;
    bool confirm_enabled() const;   // would the ✓ act right now? (its greying follows this)
    // What the open tool still needs the user to select, as one sentence; empty = every reference is there. The ✓ stays grey
    // while it is not empty, and the sidebar shows it above the card.
    wxString missing_reference_text(Tool t) const;
    void require_references();                     // registers on each card what it needs before Confirm
    CardModel* card_of(Tool t) const;              // the tool's card (null for none)
    void     escape();
    void update_action_bar();   // show the ✓/✗ bar iff a tool or mode is active
    void update_confirm_button();   // grey the ✓ to confirm_enabled()
    // Lay the panel out again when the toolbar's height is not the one its scrollbar now asks for.
    void fit_toolbar_height();
    int  m_toolbar_fitted_y{-1};   // the height fit_toolbar_height() laid the panel out for, while the toolbar lacks it

    void on_shape_changed();
    void on_add_sketch();
    std::string feature_name(const wxString& kind) const;
    void on_add_extrude();
    void on_add_dressup();
    void on_add_hole();
    void on_add_thread();
    void apply_thread_standard();   // fill pitch/depth/radius from m_thread_std selection
    void infer_thread_spec(double diameter, bool internal);  // nearest standard from a picked cylinder
    void on_add_revolve();
    void on_add_sweep();
    void on_add_loft();
    void on_add_pattern();
    bool on_add_plane();   // false = refused, card stays open
    void arm_plane_pick(PlanePick target);   // Plane tool: next solid pick fills this reference
    void apply_plane_refs(CadFeature& f) const; // copy type + face/edge refs + sizes from the card
    void refresh_plane_labels();             // update the 4 pick labels from the captured refs
    void reset_plane_refs();                 // clear captured refs (fresh Plane add)
    void on_add_shell();
    void on_add_draft();
    void on_add_boolean();
    void on_add_cut();              // commit a plane Cut (split-by-plane)
    void on_add_axis();
    void arm_axis_pick(AxisPick target);
    void apply_axis_refs(CadFeature& f) const;
    void refresh_axis_labels();
    void reset_axis_refs();
    void on_add_coordsys();
    void arm_coordsys_pick(CoordSysPick target);
    void apply_coordsys_refs(CadFeature& f) const;
    void refresh_coordsys_labels();
    void update_cs_snap_markers();   // the face's strategic points on screen while the CoordSys card has a face
    void refresh_cs_body_choice();   // fill the CoordSys body chooser from current document
    void reset_coordsys_refs();
    void on_add_surface_extrude();
    void on_add_surface_revolve();
    void on_add_surface_loft();
    void on_add_surface_fill();
    void on_add_surface_offset();
    void on_add_thicken_surface();
    void on_add_transform();
    void xf_live_preview();    // typed Transform fields -> body display transform (live)
    void xf_clear_preview();   // hand a previewed body back to its pre-card pose
    void on_add_mirror();
    void on_add_thicken();
    void on_add_rib();
    // Sheet metal: ONE card with a mode (rule / base flange / edge flange / contour flange / hem / unfold / refold).
    void on_add_sheet();
    void open_sheet(int mode);              // the ribbon verbs: preset the mode, check the document, open the card
    void sheet_sync_mode();                 // show the rows of the chosen mode
    void sheet_sync_edges();                // the "N edges picked" label
    void load_sheet_feature(const CadFeature& f);
    void on_add_project();
    void on_add_delete_face();
    void on_add_helix();
    void on_add_mate();
    void on_check_interference();
    void on_mass_properties();          // read-only report on the selected solid; edits nothing
    // Fill m_bool_target / m_bool_tool / m_cut_target. as_of_feature < 0 = current bodies (add);
    // >= 0 = the bodies as they existed just before that feature index (Boolean re-edit, so a
    // consumed tool body still appears and its saved selection round-trips).
    // Which body a tool should act on when it opens: the one picked in the VIEWPORT, else
    // the first. Selection comes first and the tool consumes it: with every body combo on
    // index 0, picking body 3 and opening Mirror would silently mirror body 1. Clamped to the
    // list, so it is safe to hand straight to SetSelection.
    int  selected_body_default() const;
    void populate_body_choices(int as_of_feature = -1);
    // Fill `c` with the bodies as they existed just before `as_of_feature` and select
    // `want`. Re-editing any feature that stores a body index needs this: the index was
    // recorded against the body list at that point in the timeline, not the final one.
    template<class C> void fill_body_choice(C* c, int as_of_feature, int want);
    template<class C> void populate_sheet_body_choices(C* c) const;   // bodies where is_sheet_shape() is true
    // Rows of a sheet-filtered picker are not body indices; go through these two, never
    // GetSelection()/SetSelection() directly.
    template<class C> static int  sheet_choice_body(C* c);            // real body index of the current row, or -1
    template<class C> static void select_sheet_choice(C* c, int body);// select the row holding this body index
    // Import rigid 2D art (Text / SVG) as a new Sketch feature carrying
    // imported_regions (no solver entities). on_add_text/on_import_svg gather
    // input; add_imported_sketch builds the feature, refreshes tree + display.
    void on_add_text();
    // Text is its own feature ("Text N"), drawn in the canvas while its (modeless) dialog is
    // open. feat < 0 starts a new one; otherwise the text feature `feat` is reopened for editing.
    void open_text_dialog(int feat);
    void text_dialog_changed();
    void text_dialog_done(bool accepted);
    // Appends `outlined` (outline_text()) as a Text feature, "Text N", centred at `position` on `plane`, on the face of
    // body `face_body` unless that is -1, without a checkpoint or a rebuild; returns its index. The Text dialog and
    // mcp_push_text() add their text through it.
    int  push_text_feature(CadFeature outlined, const SketchPlane& plane, int face_body, const Vec2d& position);
    void on_import_svg();
    void on_import_step();   // STEP -> editable B-rep body (keeps the OCCT solid, not a mesh)
    bool       confirm_large_mesh(size_t triangles);   // asks before converting a dense mesh
    void       warn_open_shell(const GeometryEngine::MeshBrepStats& stats);
    void on_import_mesh();   // STL/OBJ -> B-rep body via GeometryEngine::mesh_to_brep
    bool place_on_face();    // Prepare's Place on Face (F): lay the selected body face on the bed
    bool place_on_face(int body, int face);   // ...of that body's face; false for a face it lacks or with no normal
    void add_imported_sketch(const std::vector<std::vector<std::vector<Vec2d>>>& regions,
                             const wxString& base_name);
    // Imported Text/SVG art is placed/sized in-canvas then explicitly committed via a
    // small Confirm/Cancel card (Onshape Button->Dialog->Preview->Confirm). The feature
    // is added provisionally by add_imported_sketch; Confirm keeps it, Cancel undoes it.
    void open_insert_card(const wxString& base_name);
    void finalize_insert();   // Confirm: keep the placed art, leave the placement gizmo
    void cancel_insert();     // Cancel: undo the provisional insert
    // Move / enlarge / stretch (independent X/Y) an imported Text/SVG sketch:
    // a modal dialog editing the feature's placement transform in place.
    void on_transform_imported(int feat_idx);
    // Re-place the imported art (an SVG's or a Text's outline) of feature `feat` with the placement gizmo, behind the
    // Insert card: a checkpoint first, so that its Confirm keeps one undo step and its Cancel restores the placement.
    // Edit on an SVG art row and any art row's Scale artwork run it.
    void edit_art_placement(int feat);
    void on_commit();
    void set_commit_mode(CommitMode mode);
    void on_export_step();   // write all bodies to a .step file (native B-rep)
    // Before Commit to Plate and Export STEP: the open feature card's Confirm, which adds or edits the feature it
    // previews, so that what goes out is what is shown. False when it does not take, and the caller then sends or
    // writes nothing: an add the card refuses or whose rebuild fails keeps the card open with the reason on the status
    // line, and an edit the rebuild rejects says so there. True with no card open and under the Insert placement, which
    // its own Confirm ends.
    bool confirm_card_first();
    // Rehydrate the parametric model from a project's saved recipe (3MF
    // Metadata/orca_cad.bin): deserialize -> recompute -> refresh viewport + tree.
    void load_recipe(const std::string& blob);
    void refresh_tree();
    void set_status_ok();

    // Feature-tree editing (Onshape-style): act on the selected tree row.
    void on_delete_feature();
    std::set<int> m_tree_multi;                                  // the ImGui tree's multi-selection (the primary row is the wx tree's)
    CadDocument::FeatureClip m_feature_clip;                     // what Copy took, for Paste
    void copy_selected_features();
    void paste_features();
    std::vector<int> tree_selected_rows() const;                 // the multi-selection, or the single selected row
    // "Delete Body" — the geometry-first counterpart, reached by pointing at a body or any of
    // its faces. Resolves the body to the feature that created it and removes THAT, because a
    // body is a recomputed result and has nothing else to delete.
    void on_delete_body();
    void on_new_design();
    void on_move_feature(int delta);   // -1 = up, +1 = down
    void on_toggle_visibility();       // show/hide the selected feature (CadFeature::enabled)

    // Constrain mode: enter on the tree-selected sketch, then apply a geometric
    // constraint to the in-canvas picked segment and re-solve in the kernel.
    void on_begin_constrain(int sel_override = -1);
    // Sketch-toolbar Constrain entry: commit the live sketch in place, then enter Constrain
    // mode on it (so the CONSTRAIN group's tools and Trim/Extend are reachable without leaving
    // the sketch flow). Returns true if constrain mode was entered.
    bool enter_constrain_inline();
    void apply_constraint(SketchConstraintType type);
    void apply_entity_constraint(SketchConstraintType type);  // Fase 4.2 entity path
    void apply_live_constraint(SketchConstraintType type);    // Fase 4.2 live-sketch path (no commit needed)
    enum class EditOp { Mirror, Offset, Fillet, Trim, Extend, Array, Move, Chamfer, Rotate, Scale, PolarArray }; // Fase 4.4/4.5/4.6 sketch edit ops
    void apply_edit_op(EditOp op);                            // mutate selected sketch entities
    // Onshape-style docked value entry (replaces wxGetTextFromUser popups for
    // Angle/Radius/Diameter constraints + Offset/Fillet edit ops). request_value
    // shows the card and stows a continuation run by confirm_value().
    void request_value(const wxString& label, double def, double mn, double mx,
                       std::function<void(double)> cont,
                       std::function<void()> on_cancel = nullptr);
    bool confirm_value();   // false when no value is pending or the field holds no number
    void cancel_value();
    void commit_entity_constraints(const std::vector<SketchEntityConstraintDef>& defs); // multi-def (Symmetric)

    // Constraint manager (C3.4): a docked list of the constrained sketch's
    // entity-constraints with per-row select (highlight the referenced entities in
    // the viewport) and delete (drop the constraint + re-solve). Shown in Constrain
    // mode only; operates on m_doc.features[m_constrain_feat].entity_constraints.
    // True when the constraint UI must address the LIVE sketch session rather than a committed
    // feature. Same discriminator apply_constraint uses to choose apply_live_constraint: both
    // Constrain modes set m_active too, so is_sketching() alone would claim the live scope while
    // the committed manager is open.
    bool live_constraint_scope() const;
    void rebuild_constraint_list();                                      // refill m_constraint_list
    void delete_constraint(int idx);                                     // erase + re-solve + refresh
    // The constraints the card lists: the live session's, or the constrained feature's.
    const std::vector<SketchEntityConstraintDef>& shown_constraints() const;
    void on_constraint_selected(int con);                                // the canvas's selection moved
    void zoom_to_constraint(int con);                                    // frame the entities it binds
    // Delete what the open sketch has selected, geometry or a constraint; false when nothing is.
    bool delete_sketch_selection();
    void refresh_constrain_dof();                                        // re-solve feature, mirror DoF readout
    wxString constraint_label(const SketchEntityConstraintDef& d) const; // human-readable row text
    void after_edit_op();                                                // shared edit-op refresh tail
    void on_edit_feature();            // reopen the selected feature's dialog populated
    // Re-open committed sketch `feature`, drawn from entities, for in-canvas editing: the session opens on its
    // entities and constraints with its overlay hidden, the panel enters Sketch mode, and m_edit_index tells the
    // commit handler to replace it in place. False, with the reason in `why`, for a feature that is not a Sketch,
    // a Project sketch, Text, imported art and a sketch not drawn from entities, which Edit opens otherwise.
    bool begin_sketch_edit(int feature, std::string* why = nullptr);
    // A sketch session is over: no feature is being edited, the panel is back in Feature mode, and the
    // committed sketches' overlays and the tree show again.
    void end_sketch_edit();
    // Commit the open sketch for a tool that opens on what it becomes: a click inside one of its loops (the Extrude
    // card), the Text dialog, Constrain mode. False when it was a re-opened sketch the commit handler did not put back:
    // the handler has ended the edit and said why on the status line, and the tool would open on the sketch as it
    // was, so the caller stops. A new sketch's commit returns true, whatever the handler did with it, and the caller
    // goes on.
    bool finish_sketch_first();
    void edit_feature_at(int sel);     // ... of feature `sel` (the tree row's Edit)
    void after_tree_edit(bool ok);     // shared post-op refresh of tree/viewport/status
    void drop_selection();             // forget the selection (solid, hit face, sketch loop): the feature list was replaced or renumbered
    void drop_solid_pick();            // the solid and hit-face part of drop_selection
    bool begin_renumber();             // before delete/reorder: refuse while an index is held, else close the card, checkpoint, drop picks
    void load_feature_into_dialog(const CadFeature& f);
    void reset_edit_state();
    // Edit Sketch rolls the history back to just after the sketch (what comes later is not built while it is edited);
    // these put the full history back. `commit` = a replace_feature follows, which rebuilds anyway.
    bool m_edit_rolled{false};
    void end_edit_rollback(bool commit = false);           // back to add-mode (m_edit_index = -1)

    // Onshape loop: Button -> open_tool (show dialog) -> refresh_preview (ghost) ->
    // confirm_tool (commit) / cancel_tool (abort).
    void       open_tool(Tool t);
    void       close_tool();
    void       refresh_preview();
    // Commit the open card's feature in one undo step, editing the feature it edits or adding a new one, and close the
    // card. An add the card's on_add_ function refuses, or whose rebuild fails, leaves no feature and no undo step and
    // keeps the card open, its picks and the status line's reason with it. The Insert placement, and no card, take no
    // undo step either. True when the feature was added or edited.
    bool       confirm_tool();
    void       cancel_tool();
    // Ctrl+Z / Ctrl+Shift+Z (Ctrl+Y) from the viewport. With a tool/dialog open it
    // cancels that (Esc-like); otherwise it undoes/redoes the committed feature history.
    void       do_undo_redo(bool redo);
public:
    // Edit > Undo / Redo while this tab is shown: the same route and the same gate as the keys
    // and the toolbar buttons.
    void menu_undo_redo(bool redo) { do_undo_redo(redo); }
    bool menu_can_undo_redo(bool redo) const;
    // Grey the app's Undo/Redo to this tab's history and gate (shown tab only).
    void update_undo_redo_buttons();
private:
    // The plane the Hole tool drills on: a picked face (inward, centred) or the dropdown.
    SketchPlane hole_plane() const;
    void        attach_to_face(CadFeature& f, int body, int face, bool cylinder) const;
    // The plane the Thread tool builds on: a picked cylindrical face (axis) or the dropdown.
    SketchPlane thread_plane() const;
    // Name the geometry the card has LATCHED, so it never has to be inferred from the viewport.
    // Pass -1 for "none, falling back to the plane dropdown". See 200.
    void        set_hole_target_label(int face);
    void        set_thread_target_label(int face, int edge);
    CadFeature build_candidate(Tool t) const;
    // Merge per-body ghost meshes with the per-body display transforms applied. The kernel builds
    // a ghost from the untransformed bodies, so without this it floats back at the origin once a
    // body has been moved.
    TriangleMesh ghost_from_bodies(const std::vector<TriangleMesh>& per_body) const;
    // A mate makes no new geometry but it MOVES a body, and the moved assembly is the ghost worth
    // showing. Used both by the Mate card and by hovering an item of the offer's Mate section.
    bool       show_mate_ghost(int kind, int cs_a, int cs_b,
                               double offset, double angle_deg, bool flip, std::string& err);
    int        resolve_extrude_sketch() const;
    // Plane pickers: fill a choice with XY/XZ/YZ + the document's datum planes, and
    // map a choice row back to the actual SketchPlane (rows 0-2 base, 3+ datum).
    template<class C> void        populate_plane_choices(C* c) const;
    wxString    ref_plane_name(int row) const;   // "XY" / a datum's name, for the on-geometry hint
    SketchPlane plane_from_choice(int row) const;
    // Where a new sketch goes, resolved from what is SELECTED IN THE VIEWPORT rather than from a
    // list: a picked planar face wins, otherwise the reference plane last clicked in 3D. `what`
    // comes back as something to show the user, so the choice is visible without a combo.
    SketchPlane sketch_plane_from_selection(wxString& what) const;
    // Whether that resolution has anything the USER picked behind it, rather than the default
    // reference plane. Lets a caller say "sketching on XZ" only when it is actually true.
    bool sketch_plane_target(wxString& what) const;
    // True when Extrude should build only the click-selected loop (a region of the
    // resolved sketch is selected and it carries entities).
    bool       extrude_uses_loop() const;
    void       sync_sketch_display();   // push un-consumed committed sketches to the viewport
    // The enabled Extrude that takes committed sketch `sketch` whole, which hides it from the view, or -1.
    int        sketch_extruded_by(int sketch) const;
    // Per entity of committed sketch `sketch`, the enabled per-loop Extrude (sketch_ref < 0) that took the loop it
    // bounds, matched by the verbatim copy of the loop it keeps, or -1. The view leaves those entities out.
    std::vector<int> loops_extruded_by(int sketch) const;
    // Feed the viewport's visual Extrude depth-arrow gizmo (C5b) with the current profile
    // plane + centroid + live depths while the Extrude card is open (self-gates on m_active).
    void       update_extrude_gizmo();
    void       update_fillet_gizmo();     // edge-anchored radius arrow (Dressup card)
    void       sync_dressup_target();     // Dressup card: show picked edge vs group, gate the combo
    std::vector<int> dressup_edges() const; // the picked edge(s) a dress-up targets; empty = face group
    void       update_hole_gizmo();       // footprint circle + diameter/depth arrows (Hole card)
    // A FEATURE button whose tool needs bodies it may not have yet. Greyed with an explanatory
    // tooltip below min_bodies, rather than accepting the click and refusing afterwards.
    struct BodyGate { wxWindow* btn{nullptr}; int min_bodies{1}; wxString tip_live, tip_gated; };
    std::vector<BodyGate> m_body_gates;
    void       update_body_gates();       // re-evaluate them against the current body count
    void       update_thread_gizmo();     // footprint circle + radius/length arrows (Thread card)
    void       update_shell_gizmo();      // inward thickness arrow on the picked face (Shell card)
    void       update_revolve_gizmo();    // angle-arc around the axis (Revolve card)
    void       update_draft_gizmo();      // angle-arc around the face centroid (Draft card)
    void       update_cut_gizmo();        // plane-rectangle + offset arrow (Cut card)
    void       update_operand_highlight(); // Boolean/Sweep/Loft operand tinting on the canvas
    void       update_pattern_gizmo();    // linear spacing arrow / circular angle-arc (Pattern card)
    void       update_datum_gizmo();      // resize handles on the datum plane being created/edited (C3)
    void       update_helix_gizmo();      // live helix curve + radius/height/pitch handles (Helix card)
    void       update_rib_gizmo();        // in-plane slab footprint + thickness handles (Rib card)
    void       refresh_datum_planes();    // push resolved datum frames + per-plane u/v extents to viewport
    void       refresh_mate_connectors(); // push connector frames so verse + polarity are visible
    void       update_reference_planes(); // the XY/XZ/YZ planes + axes: Origin row, plane choice, Plane tool
    void       toggle_origin();           // the Origin row's eye (and Ctrl+Shift+O): keep the reference planes up
    void       toggle_toolbar();          // the Toolbar row's eye: show or hide the ribbon
    void       apply_toolbar_visibility();
    void       toggle_bed();              // the Bed row's eye (and Ctrl+Shift+B): draw the printer bed, or not
    void       refresh_pinned();          // rebuild the Origin and Bed rows (their eyes and label colours)
    // Sketch: open a session on the picked face or plane, or with none picked, put the planes up
    // and wait for one (m_choosing_sketch_plane).
    void       start_sketch();
    void       start_sketch_on_target(bool offer_tools);   // a session on sketch_plane_from_selection()
    // The session itself: the sketch tool on `plane`, the pick it consumed dropped, Sketch mode, and
    // `on` naming the plane on the status line and the Sketch card; `offer_tools` then opens the
    // tool menu, as a click that picked the plane does.
    void       begin_sketch_session(const SketchPlane& plane, const wxString& on, bool offer_tools);
    void       end_sketch_plane_choice(); // leave the plane choice without a sketch; no-op outside it
    bool       sketch_plane_pick_live() const;   // may a pick made now still open the sketch?

    CadDocument m_doc;
    CadUndoRun  m_mcp_undo_run;   // counts the undos in a row of m_doc's history (Mcp::cad_undo_warnings)
    // While a card edits features[f], the model as it stood just before f, rebuilt, which the viewport's solid pick
    // reads: the feature reads its body indices and face and edge ids there. Null while no card edits a feature,
    // and for a datum's card, whose references are read in the finished model (for_each_body_ref()).
    std::unique_ptr<CadDocument> m_pick_before;
    // Which of m_pick_before's bodies the pick takes: all but those whose body in the model shown the person hid.
    std::vector<bool>            m_pick_before_visible;
    // Where the view draws each of m_pick_before's bodies: the placement of the body it became in the model shown
    // (m_body_xform), and m_pick_before's tessellation moved there, which the pick reads so that a click lands where
    // the body is drawn. Stable addresses, as the pick holds pointers to them.
    std::vector<Transform3d>     m_pick_before_xform;
    TriangleMesh                 m_pick_before_mesh;
    // The model the viewport's solid pick reads, where a picked body index and face and edge id are turned into
    // geometry: m_pick_before while a card edits a feature, else the model shown.
    const CadDocument& pick_doc() const { return m_pick_before ? *m_pick_before : m_doc; }
    // Point the viewport's solid pick at the model before features[f] (m_pick_before), leaving what the view shows.
    // A history that does not rebuild there leaves the pick in the model shown.
    void pick_before(int f);
    // Point the sketch tool's solid pick at m_pick_before, with the bodies the person hid left out and each body where
    // the view draws it.
    void pick_in_before();
    // Feed the viewport's solid pick the model shown after it or its bodies' visibility changed, dropping the
    // selection; while a card edits a feature, the pick stays in the model before it, which `rebuilt` (the history
    // may have changed) builds again.
    void feed_pick(bool rebuilt);
    // Give the solid pick back to the model shown once no card edits a feature; nothing when it has it.
    void pick_shown();

    Tool      m_active{Tool::None};

    // Keyboard shortcuts (Onshape-style, three scoped layers). Keys are encoded as the
    // upper-cased letter, OR'd with 0x10000 when Shift is required. m_keys_sketch fires only
    // while a sketch is open (single letters = sketch tools); m_keys_feature fires only when
    // no sketch is open (Shift+letter = feature tools; single letters = view toggles/section).
    static constexpr int SC_SHIFT = 0x10000;
    // ...and with 0x20000 when Ctrl is required too. The Shift+letter space is full, so an
    // action that arrives late lives on Ctrl+Shift; plain Ctrl-combos are still passed
    // straight through, which is what leaves this layer free.
    static constexpr int SC_CTRL = 0x20000;
    std::map<int, std::function<void()>> m_keys_sketch;
    std::map<int, std::function<void()>> m_keys_feature;

    CardModel* m_tree_box{nullptr};   // framed feature-tree section
    CardModel* m_parts_box{nullptr};  // framed bodies section (hidden while empty)
    void      update_cards_frame();     // show that frame iff some card inside it is visible
    void      show_move_card(bool show);
    void      apply_move_card();       // numeric move/rotate -> same xform the gizmo builds
    void      push_polygon_params();
    wxSizer*  m_tb_commit{nullptr};   // far-right Commit to Plate split button, beside Confirm/Cancel
    CommitMode      m_commit_mode{CommitMode::Assembly};
    ScalableButton* m_commit_btn{nullptr};   // main face: runs the current commit mode
    DropDown*       m_commit_drop{nullptr};  // commit-mode choices, owned via m_flyout_keepalive
    // The 3D (Solid, Surface) and 2D (Sketch) tool groups of the ribbon table, as buttons in the top row next to
    // New / Import / Export: always shown, greyed by the same verb_state the ribbon uses (projects-is6a).
    struct ToolboxBtn { ScalableButton* btn{nullptr}; ScalableButton* arrow{nullptr}; std::string group; std::vector<const DesignTool*> verbs; const DesignTool* cur{nullptr}; };
    std::vector<ToolboxBtn> m_toolbox;
    wxSizer*  m_tb_tools{nullptr};
    wxTimer   m_toolbox_timer;
    void build_toolbox();
    void update_toolbox();
    wxSizer*  m_tb_doc{nullptr};      // toolbar document/view actions (new, commit, export, section, place)
    std::vector<DesignTopBar::Doc> m_doc_actions;   // new, the imports, export: the wx row's and the top bar's
    // The tool cards that are tables, by the (empty) sizer that places each in the card stack.
    std::vector<std::unique_ptr<CardModel>> m_card_models;   // the tool cards, in the order the sidebar draws them
    std::vector<std::unique_ptr<CardModel>> m_list_cards;    // the feature tree, the bodies and the variables
    std::unique_ptr<CardText> m_status_text, m_dof_status_text;
    CardModel*  m_box_move{nullptr};      // Move/Rotate numeric options (distance, axis, angle)
    CardModel*  m_box_sketch{nullptr};
    CardModel*  m_box_extrude{nullptr};
    CardModel*  m_box_dressup{nullptr};
    CardModel*  m_box_hole{nullptr};
    CardModel*  m_box_thread{nullptr};
    CardModel*  m_box_shell{nullptr};
    CardModel*  m_box_revolve{nullptr};
    CardModel*  m_box_sweep{nullptr};
    CardModel*  m_box_pattern{nullptr};
    CardModel*  m_box_plane{nullptr};
    CardModel*  m_box_loft{nullptr};
    CardModel*  m_box_draft{nullptr};
    CardModel*  m_box_boolean{nullptr};
    CardModel*  m_box_cut{nullptr};
    CardModel*  m_box_axis{nullptr};
    CardModel*  m_box_coordsys{nullptr};
    CardModel*  m_box_surf_extrude{nullptr};
    CardModel*  m_box_surf_revolve{nullptr};
    CardModel*  m_box_surf_loft{nullptr};
    CardModel*  m_box_surf_fill{nullptr};
    CardModel*  m_box_surf_offset{nullptr};
    CardModel*  m_box_surf_thicken{nullptr};
    CardModel*  m_box_transform{nullptr};
    CardModel*  m_box_mirror{nullptr};
    CardModel*  m_box_thicken{nullptr};
    CardModel*  m_box_rib{nullptr};
    CardModel*  m_box_sheet{nullptr};
    CardModel*  m_box_project{nullptr};
    CardModel*  m_box_delete_face{nullptr};
    CardModel*  m_box_helix{nullptr};
    CardModel*  m_box_mate{nullptr};
    CardModel*  m_box_insert{nullptr};   // Confirm/Cancel card for placing Text/SVG art
    CardModel*  m_box_expr{nullptr};     // expression binding card (visible during edit only)
    int       m_insert_feat{-1};       // provisional imported-art feature awaiting Confirm
    // The open Text dialog, the feature it draws into (-1 until there is text to draw) and,
    // for a new text, where it goes: plane, offset in that plane, and the body of the face it
    // sits on (-1 = not on a face).
    DesignTextDialog* m_text_dlg{nullptr};
    int               m_text_feat{-1};
    bool              m_text_editing{false};
    SketchPlane       m_text_plane;
    Vec2d             m_text_offset{0, 0};
    int               m_text_face_body{-1};
    // Move-body gizmo runs through the unified action bar too: Confirm keeps the placement,
    // Cancel reverts to the pose captured when the move started.
    int         m_move_body{-1};
    Transform3d m_move_prev{Transform3d::Identity()};
    // Set while the move gizmo is serving the Transform CARD rather than the Move button.
    // Both use the same gizmo; only this says which card owns the numbers it reports.
    int         m_xf_gizmo_body{-1};
    Transform3d m_xf_gizmo_base{Transform3d::Identity()};   // pose when Transform armed it
    // Which body the Transform card's typed fields are currently previewing on, and the pose to
    // hand it back to. Separate from the gizmo pair because the card can retarget its Body combo.
    int         m_xf_prev_body{-1};
    Transform3d m_xf_prev_base{Transform3d::Identity()};
    // What the Transform card showed when its Confirm began: every body's display pose, and the gizmo's and the
    // preview's bodies with the poses they hand back to. on_add_transform() clears the gizmo and the preview before it
    // adds the feature; an add that does not take leaves the card open, and xf_show_again() shows them again.
    struct XfShown
    {
        std::vector<Transform3d> poses;
        int                      gizmo_body{-1};
        Transform3d              gizmo_base{Transform3d::Identity()};
        int                      prev_body{-1};
        Transform3d              prev_base{Transform3d::Identity()};
    };
    std::optional<XfShown> m_xf_shown;
    void                   xf_show_again();

    // Onshape-style dialog-card title rows (icon + bold feature name), retitled
    // per tool in open_tool() (edit-mode shows the feature's actual name).
    CardText* m_hdr_move{nullptr};
    CardText* m_hdr_sketch{nullptr};
    // Onshape sketch-entry card (plane/orientation) that opens on "New sketch" and
    // persists until Finish (Phase 3).
    CardModel*      m_box_sketch_session{nullptr};
    CardText* m_hdr_sketch_session{nullptr};
    CardText* m_sketch_hint{nullptr};   // "click a plane" / "drawing on X" — must match the status
    CardText* m_hdr_extrude{nullptr};
    CardText* m_hdr_dressup{nullptr};
    CardText* m_hdr_hole{nullptr};
    CardText* m_hdr_thread{nullptr};
    CardText* m_hdr_shell{nullptr};
    CardText* m_hdr_revolve{nullptr};
    CardText* m_hdr_sweep{nullptr};
    CardText* m_hdr_pattern{nullptr};
    CardText* m_hdr_plane{nullptr};
    CardText* m_hdr_loft{nullptr};
    CardText* m_hdr_draft{nullptr};
    CardText* m_hdr_boolean{nullptr};
    CardText* m_hdr_cut{nullptr};
    CardText* m_hdr_axis{nullptr};
    CardText* m_hdr_coordsys{nullptr};
    CardText* m_hdr_surf_extrude{nullptr};
    CardText* m_hdr_surf_revolve{nullptr};
    CardText* m_hdr_surf_loft{nullptr};
    CardText* m_hdr_surf_fill{nullptr};
    CardText* m_hdr_surf_offset{nullptr};
    CardText* m_hdr_surf_thicken{nullptr};
    CardText* m_hdr_transform{nullptr};
    CardText* m_hdr_mirror{nullptr};
    CardText* m_hdr_thicken{nullptr};
    CardText* m_hdr_rib{nullptr};
    CardText* m_hdr_sheet{nullptr};
    CardText* m_hdr_project{nullptr};
    CardText* m_hdr_delete_face{nullptr};
    CardText* m_hdr_helix{nullptr};
    CardText* m_hdr_mate{nullptr};
    CardText* m_hdr_insert{nullptr};

    wxScrolledWindow* m_form{nullptr};
    DesignCanvas*     m_viewport{nullptr};

    // Below the toolbar, m_form docks beside the viewport column like Prepare's sidebar: it can
    // move to the other side, float, be resized and be collapsed, and the layout is kept between
    // sessions.
    AuiMgr   m_aui;
    wxString m_default_layout;
    bool     m_sidebar_collapsed{false};
    bool     m_laid_out{false};   // the tab has been shown, so the panel has its size
    void load_window_layout();
    void load_default_layout();
    void collapse_sidebar(bool collapse);
    void update_sidebar_pane(bool force_update = false);

    // Top contextual toolbar (parented to the panel, above the form/viewport row).
    UiMode    m_ui_mode{UiMode::Feature};
    // Sketch environment banner: a strip across the top of the viewport saying, in words, that
    // this is a sketch and which one. The toolbar and the left card alone look like the rest of
    // the app, which would leave a sketch session and plate preparation one glance apart.
    // Indicator only: Finish/Cancel stay on the ONE ribbon action bar (the Design UX contract),
    // and the banner never grows a second pair.
    wxPanel*      m_sketch_banner{nullptr};
    wxStaticText* m_sketch_banner_txt{nullptr};
    wxScrolledWindow* m_toolbar{nullptr};   // horizontally scrollable so the action bar stays reachable on narrow windows
    wxSizer*  m_tb_feature{nullptr};
    wxSizer*  m_tb_sketch{nullptr};
    // The 20 constraint icon buttons, shown during BOTH Sketch and Constrain (Fase 4.2 live
    // path: a constraint must be applicable while drawing, not only after committing).
    wxSizer*  m_tb_relations{nullptr};
    // Unified Confirm/Cancel action bar (right end of the ribbon). Shown whenever any
    // tool or mode is active; the single confirm/cancel surface for the whole tab.
    wxSizer*  m_tb_action{nullptr};
    // All tool buttons, for the active-tool teal highlight (Onshape-style).
    std::vector<ScalableButton*> m_tool_btns;
    ScalableButton*              m_active_tool_btn{nullptr};
    void set_active_tool_btn(ScalableButton* b);   // nullptr clears the highlight
    // Owns the themed DropDown flyouts (and the item vectors they hold by ref).
    std::vector<std::shared_ptr<void>> m_flyout_keepalive;
    // Icons that are not a plain ScalableButton face (flyout rows, card headers, theme-twinned
    // buttons): each re-creates its bitmaps for the current scale and theme.
    std::vector<std::function<void()>> m_icon_refresh;
    void refresh_icons();
    wxCheckBox*       m_construction{nullptr};   // sketch-mode construction toggle
    // Project card source combo, row by row: >= 0 a body index, <= -2 a SKETCH feature (= -v - 2).
    // A sketch source is the "Use" flavour: parent-linked, re-projected on every recompute.
    std::vector<int>  m_proj_src_map;
    void              fill_project_sources(int editing_feature, bool want_sketch, int want);
    wxCheckBox*       m_grid_snap{nullptr};      // sketch grid snap on/off (persisted)
    wxSpinCtrlDouble* m_grid_step{nullptr};      // snap step, mm (persisted)
    bool              m_grid_magnet{false};      // points snap to the grid, shown or not (persisted; the I key)
    void              push_grid_snap();          // spin/check -> viewport + config
    // Feature tree on the canvas (ImGui) instead of the side panel's wx list. The wx list stays alive,
    // hidden, as the selection model: the overlay emits events that call the same handlers.
    void              set_imgui_tree(bool on);
    void              apply_tree_events(const std::vector<TreeEvent>& evs);
    TreeView          build_tree_view() const;
    bool              m_imgui_tree{false};
    // The ribbon (tabs -> groups -> tools) drawn on the canvas; the wx toolbar's tool groups hide
    // while it is on (its Confirm/Cancel bar and document buttons stay).
    void              set_imgui_ribbon(bool on);
    // The row above the viewport (document actions, toolbox, Commit, Confirm / Cancel) drawn on the canvas with ImGui; the wx
    // row hides while it is on. Off = the wx row, as before.
    void              set_imgui_topbar(bool on);
    // The left panel drawn with ImGui at the canvas's left edge: a view over this panel's wx form, which stays alive (hidden) as
    // the model, so every handler runs as before (DesignSidebarMirror.cpp). Off = the wx pane, as before.
    void              set_imgui_sidebar(bool on);
    void              draw_sidebar_imgui();
    void              mirror_card(CardModel& card, SidebarCtx& cx);
    bool              m_imgui_sidebar{false};
    DesignRowList*    m_sb_rename_list{nullptr};   // a row being renamed in the ImGui view
    int               m_sb_rename_row{-1};
    std::string       m_sb_rename_text;
    bool              m_sb_rename_focus{false};
    bool              m_imgui_topbar{false};
    bool              action_bar_active() const;   // a tool or mode is open: the Confirm / Cancel pair shows
    // Is this verb usable right now, and if not why: ONE rule for the ribbon, the palette and the offer.
    DesignRibbonOverlay::VerbState verb_state(const struct DesignTool& v) const;
    void              wire_palette();   // the Ctrl+K command box: items, runner, recents
    // The right-click offer as an ImGui popup instead of a wx menu (item 3). False = not handled:
    // the caller falls back to the wx menu (the Mate palette's hover ghosts live there).
    bool              open_imgui_offer(const wxPoint& screen_pos);
    bool              m_imgui_menu{false};
    bool              m_imgui_ribbon{false};
    void              start_sketch3d();          // free 3D curve: click points, Tab cycles the working plane
    NumField* m_move_dx{nullptr};        // Move/Rotate card: world translation
    NumField* m_move_dy{nullptr};
    NumField* m_move_dz{nullptr};
    ChoiceField*         m_move_axis{nullptr};      // rotation axis: X/Y/Z
    NumField* m_move_angle{nullptr};     // rotation angle (deg)
    // Polygon's two parameters are chosen FROM THE TOOL, in the offer's Polygon submenu, not
    // from a card on the left: the side count cannot be edited after drawing (the inline editor
    // offers Side and Angle only), so it has to be settled at the moment the tool is armed —
    // which is exactly where the offer already is. e1p.
    int               m_poly_sides{6};           // 3..64; the submenu names the common ones
    bool              m_poly_circumscribed{false};

    // Which reference plane a sketch falls back to when no face is picked: 0/1/2 = XY/XZ/YZ,
    // >=3 indexes resolve_datum_planes(). Set by CLICKING a ghost plane in the viewport — there is
    // deliberately no dropdown for it. e1p.
    int               m_ref_plane{0};
    // m_ref_plane is always a VALID plane, so it cannot itself distinguish "the user chose XY"
    // from "nobody has chosen anything yet". This does. A selection like a picked face: the sketch
    // opened on it uses it up, and Esc or a click on nothing lets go of it.
    bool              m_plane_picked{false};
    // Sketch was pressed with nothing to sketch on: the reference planes are up and the next
    // reference plane or flat face clicked opens the sketch on it. Still Feature mode — sketch
    // mode is entered only with the session (start_sketch_on_target).
    bool              m_choosing_sketch_plane{false};
    // The Feature tree's Origin row: keeps the reference planes and their axes up
    // (update_reference_planes). A view preference (AppConfig "design_show_origin"), not part of
    // the recipe.
    bool              m_show_origin{false};
    // The Feature tree's Bed row: draws the printer bed and its plate grid. A view preference
    // (AppConfig "design_show_bed"), not part of the recipe.
    bool              m_show_bed{true};
    // The Feature tree's Toolbar row: shows or hides the ribbon (or the wx tool groups). A view
    // preference (AppConfig "design_show_toolbar", absent = shown). Confirm/Cancel are never hidden.
    bool              m_show_toolbar{true};
    ChoiceField*         m_shape{nullptr};
    ChoiceField*         m_mode{nullptr};
    NumField* m_width{nullptr};
    NumField* m_height{nullptr};
    NumField* m_radius{nullptr};
    NumField* m_distance{nullptr};
    ChoiceField*         m_extrude_end{nullptr};   // Blind/Symmetric/TwoSided/ThroughAll/UpTo*
    NumField* m_distance2{nullptr};     // second-side depth (Two-sided)
    NumField* m_taper{nullptr};         // draft angle (deg)
    ToggleField*         m_flip{nullptr};          // reverse extrude direction

    CardText*     m_extrude_sketch_label{nullptr};
    int               m_extrude_sketch_ref{-1};
    int               m_extrude_auto_body{-1};   // body the profile touches: the inferred Join target

    // Revolve controls (sweep a sketch profile about an in-plane axis).
    SlotField*    m_revolve_profile_slot{nullptr};   // the sketch that is revolved
    SlotField*    m_revolve_axis_slot{nullptr};      // the line it turns about
    CardText*     m_revolve_hint{nullptr};           // what to click next
    NumField* m_revolve_angle{nullptr};
    ChoiceField*         m_revolve_axis{nullptr};   // Plane X, Plane Y, then the sketch's lines
    std::vector<int>  m_revolve_axis_ents;       // entity index of each line entry, in order
    // The axis is never taken for the user: a fresh Revolve / Surface Revolve has none until a line is clicked or the list is
    // used (the list's selection is only what it shows meanwhile). An edited feature has the axis it was saved with.
    bool              m_revolve_axis_chosen{false};
    bool              m_surf_revolve_axis_chosen{false};
    ChoiceField*         m_revolve_mode{nullptr};   // New/Add/Cut/Intersect
    ToggleField*         m_revolve_flip{nullptr};
    int               m_revolve_sketch_ref{-1};

    // Sweep controls (sweep a profile sketch along a path sketch).
    SlotField*    m_sweep_profile_slot{nullptr};   // the sketch that is swept; a click on a sketch fills it while armed
    ChoiceField*         m_sweep_path{nullptr};       // path Sketch picker (feature index in client data)
    ChoiceField*         m_sweep_mode{nullptr};       // New/Add/Cut/Intersect
    int               m_sweep_profile_ref{-1};
    void              init_sweep_picks(int selected_sketch);   // a fresh Sweep: what the selected sketch is (profile or path)
    // The profile is the whole sketch (both empty / -1), ONE closed loop of it (the entity ids), or a face of a body (its outer boundary).
    std::vector<int>  m_sweep_profile_loop;
    int               m_sweep_profile_face{-1}, m_sweep_profile_face_body{-1};
    int               m_sweep_path_ref{-1};        // path Sketch feature index (for re-edit pre-select)

    // Loft controls (skin a solid through 2+ ordered profile Sketches).
    CheckListField*   m_loft_list{nullptr};        // every Sketch; check 2+ in list order = profiles
    ToggleField*         m_loft_ruled{nullptr};       // ruled (straight) vs smooth sections
    ChoiceField*         m_loft_start_cond{nullptr};  // first profile: Contact / Normal to profile
    ChoiceField*         m_loft_end_cond{nullptr};    // last profile
    ChoiceField*         m_loft_mode{nullptr};        // New/Add/Cut/Intersect
    std::vector<int>  m_loft_sketch_idx;           // feature index for each row in m_loft_list
    std::vector<int>  m_loft_refs;                 // chosen profile refs (for re-edit pre-check)
    // A profile is a closed LOOP, not a sketch: a sketch holding several closed shapes lists one row per loop. Per row (and, for
    // re-edit, per chosen ref) the entity indices of that loop; empty = the whole sketch.
    std::vector<std::vector<int>> m_loft_row_loop, m_loft_loops;
    std::vector<std::vector<int>> m_surf_loft_row_loop, m_surf_loft_loops;
    // A loft profile can also be a FACE of a body (a loft starts or ends on a body's surface): at most two, the first picked is the
    // start (top of the list), the second the end (bottom). A face row has -1 in m_loft_sketch_idx and its face in m_loft_row_face.
    struct LoftFacePick { int body{-1}; int face{-1}; bool on{true}; };
    LoftFacePick      m_loft_face_pick[2];
    std::vector<int>  m_loft_row_face;             // per row of m_loft_list: the face it stands for, or -1 (a sketch)
    std::vector<int>  m_loft_faces;                // re-edit: the loft's loft_profile_faces
    int               m_loft_face_body{-1};        // re-edit: the body those faces are on
    void fill_loft_rows(CheckListField* list, std::vector<int>& idx, std::vector<std::vector<int>>& row_loop,
                        const std::vector<int>& refs, const std::vector<std::vector<int>>& chosen,
                        std::vector<int>* row_face = nullptr, const LoftFacePick* picks = nullptr);
    void read_loft_rows(CheckListField* list, const std::vector<int>& idx, const std::vector<std::vector<int>>& row_loop,
                        std::vector<int>& refs, std::vector<std::vector<int>>& loops,
                        const std::vector<int>* row_face = nullptr, std::vector<int>* faces = nullptr) const;
    void loft_pick_face(int body, int face);      // a click on a body's face while the Loft card is open
    void loft_rebuild_rows();                     // refill the list from the sketches and the face picks, keeping what is checked
    // The body the picked faces are on, -1 when none is picked; `mixed` is set when the two are on different bodies.
    int  loft_faces_body(bool& mixed) const;

    // Surface Extrude controls (sheet from sketch profile).
    CardText*     m_surf_extrude_sketch_label{nullptr};
    NumField* m_surf_extrude_distance{nullptr};
    int               m_surf_extrude_sketch_ref{-1};

    // Surface Revolve controls (sheet from sketch about axis).
    SlotField*    m_surf_revolve_profile_slot{nullptr};
    SlotField*    m_surf_revolve_axis_slot{nullptr};
    CardText*     m_surf_revolve_hint{nullptr};
    NumField* m_surf_revolve_angle{nullptr};
    ChoiceField*         m_surf_revolve_axis{nullptr};   // as m_revolve_axis
    std::vector<int>  m_surf_revolve_axis_ents;
    // Fill a revolve axis combo for the profile sketch `sketch_ref`: "Plane X", "Plane Y", then
    // one entry per Line of the sketch (entity index in `ents`), and select axis/entity. A fresh
    // revolve passes entity = -2: the sketch's only centerline when it has exactly one, else X.
    template<class C> void fill_revolve_axes(C* combo, std::vector<int>& ents, int sketch_ref, int axis, int entity);
    // The combo's selection as CadFeature::revolve_axis + revolve_axis_entity.
    template<class C> static void read_revolve_axis(C* combo, const std::vector<int>& ents, int& axis, int& entity);
    ToggleField*         m_surf_revolve_flip{nullptr};
    int               m_surf_revolve_sketch_ref{-1};

    // Surface Loft controls (skin a sheet through 2+ ordered profile sketches).
    CheckListField*   m_surf_loft_list{nullptr};        // every Sketch; check 2+ in list order = profiles
    ToggleField*         m_surf_loft_ruled{nullptr};       // ruled (straight) vs smooth sections
    std::vector<int>  m_surf_loft_sketch_idx;           // feature index for each row
    std::vector<int>  m_surf_loft_refs;                 // chosen profile refs (for re-edit pre-check)

    // Surface Fill controls (one-face sheet from a sketch boundary).
    CardText*     m_surf_fill_sketch_label{nullptr};
    int               m_surf_fill_sketch_ref{-1};

    // Surface Offset controls (offset a SHEET body).
    ChoiceField*         m_surf_offset_body{nullptr};       // sheet-body picker
    NumField* m_surf_offset_distance{nullptr};

    // Thicken Surface controls (thicken a SHEET body into a solid).
    ChoiceField*         m_surf_thicken_body{nullptr};      // sheet-body picker
    NumField* m_surf_thicken_thickness{nullptr};
    ToggleField*         m_surf_thicken_flip{nullptr};

    // Transform controls (rigid move/rotate of a body).
    ChoiceField*         m_xf_body{nullptr};            // body to transform
    NumField* m_xf_dx{nullptr};              // translate X
    NumField* m_xf_dy{nullptr};              // translate Y
    NumField* m_xf_dz{nullptr};              // translate Z
    ChoiceField*         m_xf_axis{nullptr};            // rotation axis: X/Y/Z
    NumField* m_xf_angle{nullptr};           // rotation angle (deg)
    NumField* m_xf_pivot_x{nullptr};         // pivot X
    NumField* m_xf_pivot_y{nullptr};         // pivot Y
    NumField* m_xf_pivot_z{nullptr};         // pivot Z
    ToggleField*         m_xf_copy{nullptr};            // keep original (make a copy)

    // Mirror controls (reflect a body about a plane).
    ChoiceField*         m_mirror_body{nullptr};        // body to mirror
    ChoiceField*         m_mirror_plane{nullptr};       // mirror plane (XY/XZ/YZ + datums)
    ToggleField*         m_mirror_keep{nullptr};        // keep original body

    // Thicken controls (offset one solid face into a thin plate).
    ChoiceField*         m_thicken_body{nullptr};       // source body
    CardText*     m_thicken_face_label{nullptr}; // picked face
    NumField* m_thicken_thickness{nullptr};
    ToggleField*         m_thicken_flip{nullptr};       // flip direction

    // Rib controls (thin wall from an open sketch line).
    ChoiceField*         m_rib_body{nullptr};           // target body
    ChoiceField*         m_rib_sketch{nullptr};         // sketch holding the open line (feature index in client data)
    NumField*       m_rib_entity{nullptr};         // entity index within the sketch
    NumField* m_rib_thickness{nullptr};
    NumField* m_rib_depth{nullptr};
    // Sheet metal card.
    ChoiceField*         m_sheet_mode{nullptr};         // 0 rule, 1 base flange, 2 edge flange, 3 contour flange, 4 hem, 5 unfold, 6 refold
    ChoiceField*         m_sheet_sketch{nullptr};       // base / contour sketch (feature index in client data)
    ChoiceField*         m_sheet_unfold{nullptr};       // refold: the Unfold feature (feature index in client data)
    NumField *m_sheet_t{nullptr}, *m_sheet_r{nullptr}, *m_sheet_k{nullptr}, *m_sheet_gap{nullptr};
    NumField *m_sheet_height{nullptr}, *m_sheet_angle{nullptr}, *m_sheet_len{nullptr};
    ToggleField*         m_sheet_flip{nullptr};
    CardText*     m_sheet_edges_label{nullptr};
    CardText*     m_sheet_len_label{nullptr};
    CardText*     m_sheet_hint{nullptr};
    CardGroup *m_sheet_g_rule{nullptr}, *m_sheet_g_sketch{nullptr}, *m_sheet_g_edges{nullptr}, *m_sheet_g_flange{nullptr},
              *m_sheet_g_len{nullptr}, *m_sheet_g_flip{nullptr}, *m_sheet_g_unfold{nullptr};

    // Project controls (project body edges onto a plane as sketch entities).
    ChoiceField*         m_proj_source_body{nullptr};   // source body
    CardText*     m_proj_face_label{nullptr};    // picked face (or "all edges")
    ChoiceField*         m_proj_plane{nullptr};         // target plane

    // Delete Face controls (remove faces, heal the solid).
    ChoiceField*         m_del_face_body{nullptr};      // target body
    ButtonField*         m_del_face_add_btn{nullptr};   // "Add picked face" button
    CardText*     m_del_face_list{nullptr};      // shows the accumulated face ids
    std::vector<int>  m_del_faces;                   // accumulated face list

    // Helix controls (helical curve).
    ChoiceField*         m_helix_plane{nullptr};        // axis plane (XY/XZ/YZ + datums)
    NumField* m_helix_radius{nullptr};
    NumField* m_helix_pitch{nullptr};
    NumField* m_helix_height{nullptr};
    ToggleField*         m_helix_left_handed{nullptr};
    NumField* m_helix_taper{nullptr};

    // Mate (assembly) controls
    ChoiceField*         m_mate_kind{nullptr};
    ChoiceField*         m_mate_cs_a{nullptr};
    ChoiceField*         m_mate_cs_b{nullptr};
    NumField* m_mate_offset{nullptr};
    NumField* m_mate_angle{nullptr};
    ToggleField*         m_mate_flip{nullptr};
    CardText*     m_offset_label{nullptr};
    CardText*     m_angle_label{nullptr};

    // Expression binding (per-feature, visible during edit only)
    ChoiceField*         m_expr_field{nullptr};     // field-name picker (editable)
    TextField*       m_expr_text{nullptr};      // expression string
    ButtonField*         m_expr_set_btn{nullptr};   // Apply / bind
    ButtonField*         m_expr_clear_btn{nullptr}; // Remove binding
    CardText*     m_expr_status{nullptr};    // shows current bindings for the edited feature
    void              populate_expr_fields(Tool t);   // fill m_expr_field from feature-type fields
    void              on_set_expr();                   // checkpoint + write -> recompute -> undo on fail
    void              on_clear_expr();                 // remove selected binding

    // Document variables panel (below the feature tree / parts)
    CardModel*        m_var_box{nullptr};
    TableField*       m_var_list{nullptr};
    void              refresh_variables();            // rebuild m_var_list from m_doc.variables
    void              on_add_variable();
    void              on_edit_variable();
    void              on_remove_variable();

    // Feature-tree button

    // Pattern controls (replicate the target body: linear or circular).
    ChoiceField*         m_pattern_type{nullptr};      // 0 = Linear, 1 = Circular
    NumField* m_pattern_count{nullptr};     // total instances incl. seed
    NumField* m_pattern_spacing{nullptr};   // linear step (mm)
    ChoiceField*         m_pattern_dir{nullptr};        // linear direction: 0 = plane X, 1 = plane Y
    NumField* m_pattern_angle{nullptr};     // circular total angle (deg)
    // Feature pattern: repeat what chosen earlier features did (instead of copying the whole body)
    ChoiceField*         m_pattern_what{nullptr};      // 0 = whole body, 1 = selected features
    CheckListField*   m_pattern_feat_list{nullptr};
    std::vector<int>  m_pattern_feat_idx;           // feature index per row of the list
    ChoiceField*         m_pattern_axis{nullptr};      // world X / Y / Z: line, rotation axis or mirror-plane normal
    ChoiceField*         m_pattern_axis2{nullptr};     // second grid direction
    NumField* m_pattern_count2{nullptr};
    NumField* m_pattern_spacing2{nullptr};
    NumField* m_pattern_mirror_off{nullptr};   // mirror plane offset along its normal from the model origin
    CardGroup*       m_pattern_feat_group{nullptr};
    void sync_pattern_mode();
    std::vector<int> m_pattern_edit_features;   // checked features of a feature pattern being edited
    void fill_feature_pattern(CadFeature& f) const;
    void populate_pattern_features();
    // Thin extrude (wall around the outline)
    NumField* m_thin_in{nullptr};
    NumField* m_thin_out{nullptr};
    // Boolean controls (combine two existing bodies).
    ChoiceField*         m_bool_op{nullptr};            // 0 = Union, 1 = Subtract, 2 = Intersect
    ChoiceField*         m_bool_target{nullptr};        // body that survives (selection == body index)
    ChoiceField*         m_bool_tool{nullptr};          // body consumed (selection == body index)
    // Which operand the NEXT viewport body pick fills: 0 = target, 1 = tool. Reset when the
    // card opens, so the first two clicks in the viewport always mean "keep this, cut with
    // that" in that order. The combos remain the typed half and mirror whatever is picked.
    int               m_bool_next_slot{0};
    ToggleField*         m_bool_keep{nullptr};          // keep the tool body after the op
    NumField* m_bool_tol{nullptr};           // OCCT fuzzy tolerance (mm); robust cut on near-coincident faces

    // Plane Cut (split-by-plane): a reference plane + offset splits the target body into
    // two separate bodies (both pieces kept).
    ChoiceField*         m_cut_plane{nullptr};          // XY/XZ/YZ + datum planes (cut plane)
    ChoiceField*         m_cut_target{nullptr};         // body to cut (selection == body index)
    NumField* m_cut_offset{nullptr};         // offset along the plane normal (mm)
    // Datum plane controls (derive a selectable sketch plane: offset + tilt from a base).
    ChoiceField*         m_plane_base{nullptr};         // 0=XY,1=XZ,2=YZ, 3+N = Nth datum plane
    NumField* m_plane_offset{nullptr};       // offset along base normal (mm)
    NumField* m_plane_tilt{nullptr};         // tilt about a base axis (deg) / Angle / Tangent angle
    ChoiceField*         m_plane_tilt_axis{nullptr};    // 0 = base X, 1 = base Y
    // Plane construction method + contextual face/edge reference picks (Onshape/Fusion parity).
    ChoiceField*         m_plane_type{nullptr};         // PlaneType: Offset/Angle/Midplane/Tangent/TwoEdges/Coincident
    ButtonField*         m_plane_pick_faceA{nullptr};   CardText* m_plane_faceA_lbl{nullptr};
    ButtonField*         m_plane_pick_faceB{nullptr};   CardText* m_plane_faceB_lbl{nullptr};
    ButtonField*         m_plane_pick_edgeA{nullptr};   CardText* m_plane_edgeA_lbl{nullptr};
    ButtonField*         m_plane_pick_edgeB{nullptr};   CardText* m_plane_edgeB_lbl{nullptr};
    NumField* m_plane_usize{nullptr};        // datum rectangle extent u (mm) — also driven by drag handles
    NumField* m_plane_vsize{nullptr};        // datum rectangle extent v (mm)
    // Captured references for the candidate datum (body index + face/edge index, -1 = none).
    int m_pl_faceA_body{-1}, m_pl_faceA{-1};
    int m_pl_faceB_body{-1}, m_pl_faceB{-1};
    int m_pl_edgeA_body{-1}, m_pl_edgeA{-1};
    int m_pl_edgeB_body{-1}, m_pl_edgeB{-1};
    PlanePick m_plane_pick{PlanePick::None};         // which ref the next solid pick fills
    // Click-selected solid topology (whole/face/edge cycle): face id for up-to-face / dress-up.
    int               m_sel_solid_body{-1};   // which body the face/edge selection is on
    // The dimensions on view: those of the selected body, else of every body. Recomputed only when the shapes or the selection change.
    std::vector<Quotes::Quote> m_quote_cache;
    uint64_t m_quote_gen{0};
    int      m_quote_body{-2};
    size_t   m_quote_nbodies{0};
    const std::vector<Quotes::Quote>& quotes_for_view();
    void on_toggle_quotes();
    int               m_sel_solid_face{-1};
    // The face a sketch session was started on (start_sketch_on_target): the committed Sketch records it so it follows the
    // face through upstream edits. Checked against the committed plane before it is trusted.
    int               m_attach_body{-1};
    int               m_attach_face{-1};
    int               m_sel_solid_edge{-1};
    // The picked edge set (Shift/Ctrl+click), m_sel_solid_edge last. Read through dressup_edges(),
    // which drops it once m_sel_solid_edge moves on — the many places that reset the single edge
    // then need not know the set exists.
    std::vector<int>  m_sel_solid_edges;
    bool              m_sel_solid_vertex{false};   // a corner is picked (body+point, no face/edge)
    // The face actually under the last solid click, INDEPENDENT of the whole/face/edge cycle level.
    // The first click on a solid selects the WHOLE body, but the ray has already resolved which face
    // it hit and the callback passes it. "Sketch on the face I clicked" must not require discovering
    // that a second click refines the selection, so keep it instead of throwing it away. 3a2.
    int               m_pick_face_body{-1};
    int               m_pick_face{-1};
    // What the live sketch was actually opened on ("the picked face", "XY", a datum's name), so the
    // hint can say it. Resolved from the selection at begin_sketch, not read back from a combo.
    wxString          m_sketch_on;
    // --- the object-driven offer (charter 4.1) ---------------------------------------------
    // Right-click the geometry -> a vertical list in ratified row order, verbs that do not
    // apply disabled IN PLACE with their reason. The items come from the generated table in
    // DesignOffer.hpp; this map is how an item reaches the code that already implements it, for
    // the verbs that have no keyboard shortcut to route through.
    std::map<std::string, std::function<void()>> m_verb_actions;
    // Append an offer item with its toolbar glyph. The bitmap must be set BEFORE Append —
    // wxGTK builds the GtkMenuItem there and only makes an image item if one is present.
    // Every status write goes through here so long hints wrap instead of clipping. The kind
    // sets the colour AND a leading glyph, so a message's meaning never rests on colour alone
    // (charter 6.2), and every message sets its own kind instead of inheriting the last one's.
    enum class StatusKind { Info, Ok, Warning, Error };
    void        set_status(StatusKind kind, const wxString& text);
    void        set_status(const wxString& text) { set_status(StatusKind::Info, text); }
    static wxString kernel_error_text(const std::string& err);   // a kernel message, in words a modeller reads
    wxString    idle_hint() const;   // what to say when nothing is selected
    // Reason detect_mate_conflicts() recorded for a feature, or nullptr. Marks the tree row and
    // feeds the status line; a conflict is a diagnostic, not a document error.
    const std::string* mate_conflict_reason(int feature) const;

    wxMenuItem* append_offer_item(wxMenu* menu, int id, const wxString& text,
                                  const struct DesignTool& v);
    void show_offer_menu(const wxPoint& screen_pos);
    // Where the offer opens when no mouse press anchors it: the keyboard route, and the automatic
    // open on entering Sketch. The pointer if it is over the viewport, else the viewport's centre.
    // A raw wxGetMousePosition() can be sitting on the toolbar, on the card column or on another
    // monitor, and the menu would map there — detached from the geometry it is about.
    wxPoint offer_anchor() const;
    int  offer_selection_kind() const;          // an OfferSel, as int to keep the header light
    wxString offer_header(int kind) const;      // the offer menu's title line for that selection
    // Does the SKETCH half of the map apply? A mode question, not a session one: begin_sketch
    // does not run until the first tool is armed, so between "press Sketch" and "pick a tool"
    // is_sketching() is still false — precisely when the drawing tools must be on offer. The
    // is_sketching() arm covers re-opening a committed sketch, which enters the session first.
    bool sketch_map_applies() const;
    void run_offer_action(const char* action);
    // Face-as-profile extrude (Onshape): when Extrude is opened on a picked solid face with
    // no sketch source, this carries that global face id so the kernel extrudes the face.
    // -1 = ordinary sketch/loop extrude. Set when opening the Extrude card, consumed on add.
    int               m_extrude_face_src{-1};

    ChoiceField*         m_dressup_type{nullptr};
    ChoiceField*         m_face_group{nullptr};
    NumField* m_dressup_size{nullptr};
    ChoiceField*         m_dressup_law{nullptr};        // fillet size law: 0 constant radius, 1 variable (start -> end), 2 chord length
    NumField* m_dressup_size2{nullptr};      // the end radius of a variable fillet
    void apply_dressup_law(CadFeature& f) const;
    CardText*     m_dressup_edge_label{nullptr}; // shows the picked edge, or the group fallback

    ChoiceField*         m_hole_plane{nullptr};
    NumField* m_hole_diameter{nullptr};
    NumField* m_hole_depth{nullptr};
    ToggleField*         m_hole_through{nullptr};
    NumField* m_hole_x{nullptr};
    NumField* m_hole_y{nullptr};
    // #2: when the Hole tool is opened on a picked solid face, drill on that face centred
    // on it (origin = face centroid, normal = inward). m_hole_x/y then read as the offset
    // from the face centre. Falls back to the m_hole_plane dropdown when no face is picked.
    bool              m_hole_on_face{false};
    SketchPlane       m_hole_face_plane;
    int               m_hole_face_body{-1};
    int               m_hole_face{-1};   // the picked face's id on that body, so the hole can follow it; -1 = none
    // #2 Part B: the picked face's (u,v) bounds in m_hole_face_plane, so the hole's construction
    // dims read as distance from the face sides (umin/vmin edges) rather than from the centre.
    bool              m_hole_has_bounds{false};
    double            m_hole_umin{0}, m_hole_umax{0}, m_hole_vmin{0}, m_hole_vmax{0};
    // Says which face the latch above is holding. Thicken/Shell/Draft show theirs because their
    // face IS the live selection; this one has to be shown precisely BECAUSE it is not, and the
    // status line goes on saying "Nothing selected" while the ghost keeps drilling. 200.
    CardText*     m_hole_target_label{nullptr};

    ChoiceField*         m_thread_plane{nullptr};
    ChoiceField*         m_thread_std{nullptr};   // standard designation (M6, 1/4-20 UNC, ...)
    NumField* m_thread_radius{nullptr};
    NumField* m_thread_pitch{nullptr};
    NumField* m_thread_height{nullptr};
    NumField* m_thread_depth{nullptr};
    ToggleField*         m_thread_internal{nullptr};
    NumField* m_thread_x{nullptr};
    NumField* m_thread_y{nullptr};
    // #3: when the Thread tool is opened on a picked cylindrical face (a hole bore or a
    // cylinder), thread that surface — plane on its axis, radius/internal derived from it.
    bool              m_thread_on_face{false};
    SketchPlane       m_thread_face_plane;
    int               m_thread_face_body{-1};
    int               m_thread_face{-1};   // the cylindrical face the thread is cut on (-1 = an edge, or none)
    CardText*     m_thread_target_label{nullptr};   // the latched face/edge — see m_hole_target_label

    NumField* m_shell_thickness{nullptr};
    CardText*     m_shell_face_label{nullptr};   // shows the picked face to remove
    ButtonField*         m_shell_add_btn{nullptr};      // "Add picked face": more than one face to open
    std::vector<int>  m_shell_extra;                 // faces added so far (the live pick counts too)
    ButtonField*         m_draft_add_btn{nullptr};
    std::vector<int>  m_draft_extra;
    void sync_face_list_labels();

    // Draft controls (taper a single picked solid face about the body bottom).
    NumField* m_draft_angle{nullptr};
    CardText*     m_draft_face_label{nullptr};   // shows the picked face to draft

    // Axis controls (datum axis: line through two points or derived from geometry).
    ChoiceField*         m_axis_type{nullptr};          // AxisType: TwoPoints/FaceNormal/CylinderCenterline/PlaneIntersection/AlongEdge
    ButtonField*         m_axis_pick_face{nullptr};     CardText* m_axis_face_lbl{nullptr};
    ButtonField*         m_axis_pick_edge{nullptr};     CardText* m_axis_edge_lbl{nullptr};
    ChoiceField*         m_axis_plane_a{nullptr};
    ChoiceField*         m_axis_plane_b{nullptr};
    NumField* m_axis_p1x{nullptr};           NumField* m_axis_p1y{nullptr};           NumField* m_axis_p1z{nullptr};
    NumField* m_axis_p2x{nullptr};           NumField* m_axis_p2y{nullptr};           NumField* m_axis_p2z{nullptr};
    int m_ax_face_body{-1}, m_ax_face{-1};
    int m_ax_edge_body{-1}, m_ax_edge{-1};
    AxisPick m_axis_pick{AxisPick::None};

    // CoordSys controls (datum coordinate system: point + orthonormal frame).
    ChoiceField*         m_coordsys_type{nullptr};      // CoordSysType: PointWorld/FaceAndDirection
    ChoiceField*         m_cs_body{nullptr};             // body-focus chooser: restrict picking to one body
    NumField* m_cs_x{nullptr};               NumField* m_cs_y{nullptr};               NumField* m_cs_z{nullptr};
    ButtonField*         m_cs_pick_face{nullptr};       CardText* m_cs_face_lbl{nullptr};
    ButtonField*         m_cs_pick_edge{nullptr};       CardText* m_cs_edge_lbl{nullptr};
    NumField* m_cs_hx{nullptr};              NumField* m_cs_hy{nullptr};              NumField* m_cs_hz{nullptr};
    int m_cs_face_body{-1}, m_cs_face{-1};
    int m_cs_snap{-1};   // which strategic point of that face the connector sits on (-1 = the centroid)
    int m_cs_edge_body{-1}, m_cs_edge{-1};
    CoordSysPick m_coordsys_pick{CoordSysPick::None};

    // Onshape-style docked value-entry card (Angle/Radius/Diameter/Offset/Fillet).
    CardModel*          m_box_value{nullptr};
    CardText*     m_value_label{nullptr};
    TextField*       m_value_input{nullptr};   // plain text field: forces en ('.') decimals
    double            m_value_min{0.0};         // range for confirm-time clamping
    double            m_value_max{0.0};
    std::function<void(double)> m_value_cont;   // deferred apply, run on Confirm
    std::function<void()>       m_value_cancel; // optional action when the card is cancelled

    // Feature tree: the Origin and Bed rows, a fixed block of view switches that never scrolls
    // and selects nothing, then, in a frame of its own below them, one row per feature, in feature
    // order, with a per-type icon and the row's own Zoom to selection / Edit / Show-hide / Delete
    // icons. Callers use row indices via tree_selection()/set_tree_selection(); refresh_tree()
    // rebuilds the rows.
    DesignRowList*            m_pinned{nullptr};
    DesignRowList*            m_tree{nullptr};
    // The faces the selected feature row made (CadDocument::faces_made_by), drawn as selected, and
    // what Zoom to selection frames for a row. Finding them replays the history, so they are kept
    // per row and topology generation (feature_faces).
    // request_feature_highlight() refreshes them after the current event; every change of row,
    // card or topology calls it.
    int      m_hl_feature{-1};      // the row m_hl_faces were found for...
    uint64_t m_hl_generation{0};    // ...on this topology
    std::vector<std::pair<int, int>> m_hl_faces;
    bool     m_hl_pending{false};
    // The feature that made the face picked in the viewport (found off the UI thread after the pick), shown as a tinted row in the
    // feature list. Valid for the (body, face) and topology generation it was found for.
    void     find_pick_owner();
    void     request_feature_highlight();
    void     update_feature_highlight();
    // The faces feature `f` made, found again when the cached ones are another row's or topology's.
    const std::vector<std::pair<int, int>>& feature_faces(int f);
    bool     deselect_rows();       // Esc / a click on nothing: drop the tree and Bodies rows
    bool     drop_plane_pick();     // ...and a picked reference plane; true if one was picked
    // Bodies list under the feature tree: one row per body (parallel to m_doc.bodies). Selecting
    // one highlights that body and makes it the target for the next op.
    DesignRowList*            m_parts{nullptr};
    CardText*             m_parts_label{nullptr};  // its "Bodies" caption (hidden when empty)
    CardText*             m_hdr_tree{nullptr};     // its title label

    // Section view (single, non-destructive): ONE horizontal clip that hides half the model to
    // inspect inside — solid, no ghost of the hidden half. Toggled on/off; Flip shows the other
    // half. Never a body, no tree entry.
    bool      m_section_on{false};
    double    m_section_cut_z{0.0};
    bool      m_section_upper{false};             // false = keep lower half, true = upper
    ScalableButton* m_section_flip_btn{nullptr};  // toolbar action; enabled only while the section is on
    void toggle_section_view();                   // Section View button / X: on <-> off
    void flip_section_view();                     // Flip button / F: opposite half
    void update_section_flip_btn();               // enable the Flip button iff the section is on
    // Per-body visibility (parallel to m_doc.bodies; index stable across recompute since
    // bodies are appended in feature order). Empty/grown to all-visible by sync_body_visible().
    std::vector<bool> m_body_visible;
    void sync_body_visible();             // grow/shrink m_body_visible to bodies.size()
    // Per-body display translation (Move-body, M5). Parallel to m_doc.bodies; default
    // identity. Applied to the display/pick meshes only — the OCCT shape (and face/edge
    // global ids) is never touched, so dress-up targeting stays stable across a move.
    std::vector<Transform3d>  m_body_xform;
    std::vector<TriangleMesh> m_disp_body_meshes;   // display_body_meshes with m_body_xform applied
    TriangleMesh              m_disp_pick_mesh;      // combined pick mesh with m_body_xform applied
    // A body's identity across a renumbering of the bodies: the uid of the feature that made it, and which of that
    // feature's bodies it is (CadDocument::body_id()).
    using BodyKey = std::pair<uint64_t, int>;
    BodyKey body_key(int b) const;
    // Each body's placement by identity, as it stood when the bodies last changed: what sync_body_xform() refills
    // m_body_xform from, and where a body that is gone keeps its placement, for an undo that brings it back to bring it
    // back where it stood. Emptied with the document.
    std::map<BodyKey, Transform3d> m_body_place;
    std::vector<BodyKey>           m_body_xform_keys;   // the identity of each body m_body_xform holds a placement of
    // Fit m_body_xform to the bodies: unchanged while they are the same bodies, else refilled by identity from
    // m_body_place, so a placement follows its body and a new body starts where the model has it (identity).
    void sync_body_xform();
    void rebuild_disp_meshes();           // recompute m_disp_* from m_doc + m_body_xform
    void feed_bodies();                   // push m_disp_* + visibility/xform to the viewport
    void on_move_body();                  // start the move gizmo on the selected body
    bool body_move_pending() const { return m_move_body >= 0; }   // the Move button's session is open
    void end_body_move(bool keep);        // leave it: keep the dragged pose, or put the body back
    void arm_transform_gizmo();           // arm the move gizmo on the Transform card's body (add mode only)
    void on_set_body_color();             // Color tool: pick a per-body display colour override
    // Zoom to selection: frame one thing along the current view, as the canvas's Fit button frames
    // a selection. A body is framed whole, hidden or not; a feature by its sketch or the faces it
    // made; anything else the offer is opened on, by what the Fit button frames for it.
    void zoom_to_body(int b);
    void zoom_to_feature(int f);
    void zoom_to_selection();
    bool can_zoom_to_feature(int f) const;   // a sketch, or a shown feature that makes faces
    void on_boolean_tool();               // Boolean (combine bodies): needs two solids, then opens the tool
    int  tree_selection() const;          // selected feature row, or wxNOT_FOUND
    int  tree_body_selection() const;     // selected Parts-list body index, or -1
    void refresh_parts();                 // rebuild the Bodies list under the feature tree
    void set_tree_selection(int row);
    static const char* tree_icon_for(CadFeatureType t);

    CardText*     m_status{nullptr};
    // m_status's foreground as created, captured before any caller touches it. Callers signal
    // "no opinion" by setting wxNullColour, which restores exactly this — so it is the only
    // reliable way to tell a chosen colour (the error red) from the default. See set_status().
    // The guidance sentence for the step the armed sketch tool is on, kept so a transient
    // readout (the live length/angle while a segment is being dragged) can be appended to it
    // instead of replacing it; replaced, the guidance would vanish on the first mouse move
    // after a click, which is precisely when it is needed.
    wxString          m_sketch_step;
    // mode is a DesignSketchTool::Mode; passed as an int because this header deliberately does
    // not include the tool's, and the .cpp (which does) casts it back.
    void              on_sketch_step(int mode, int step, int picks);
    CardText*     m_dof_status{nullptr};   // DoF / constraint-state readout (P3)
    // Last live-solve result, so entering Constrain can restore the readout without a solve.
    int               m_dof_last{-1};
    bool              m_dof_last_ok{true};
    bool              m_dof_last_has{false};
    int               m_feature_counter{0};

    std::vector<::Button*> m_confirm_btns;
    // refresh_preview's verdict on the open card's candidate (open_tool resets it). Kept here, not
    // read back from the ✓, which every card and mode shares; the ✓ is greyed from confirm_enabled().
    bool                   m_candidate_ok{true};

    // Edit-in-place state: add-mode is m_edit_index == -1. Single-feature edit
    // (Sketch or Extrude independently) uses only m_edit_index as the row to replace.
    int               m_edit_index{-1};
    // What the sketch commit handler did with the last session it was handed, for mcp_finish_sketch().
    SketchFinish      m_sketch_finish;

    // Tree row of the sketch currently being constrained (-1 = not constraining).
    int               m_constrain_feat{-1};

    // Constraint-manager card (C3.4): header + a rebuildable list of constraint rows.
    CardModel*          m_box_constraints{nullptr};
    CardText*     m_hdr_constraints{nullptr};
    // Collapsible side-panel sections (Constraints, Feature tree, Bodies, Variables).
    struct FoldSection {
        std::string                              key;
        bool                                     collapsed{false};
    };
    std::vector<FoldSection> m_folds;
    void add_fold_key(const char* key);
    bool is_folded(const char* key) const;
    void toggle_fold(const std::string& key);
    DesignRowList*    m_constraint_list{nullptr};
};

}} // namespace Slic3r::GUI

#endif // slic3r_DesignPanel_hpp_
