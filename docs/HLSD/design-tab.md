# Design tab — High Level Design

## Purpose and scope

The Design tab is a parametric CAD environment inside the slicer: sketch, constrain, build
solid features, commit the result to the plate. It exists because the alternative is a round
trip through an external CAD application, and that round trip discards design intent at both
ends — a part edited after slicing comes back as a mesh rather than as the feature history
that produced it. Keeping the model in the project means a dimension can be changed after the
part has been sliced, with the nozzle diameter, the build volume and the material already
known.

Its coupling to the rest of the application is deliberately narrow. It adds no stage to the
slicing pipeline and touches neither the preset system nor `Tab`. It reaches the rest of Orca
in two places: **Commit to Plate**, which hands finished solids to Prepare as ordinary model
objects (by default one assembly object with a part per body, which keeps the bodies' relative
placement, or one object per body) in one Prepare undo step, named after the bodies the user
named, and one optional 3MF archive entry that carries the recipe.
Everything else is contained in `src/libslic3r/CAD/` and `src/slic3r/GUI/CAD/`.

The user-facing manual lives in the wiki
([Design Tab](https://www.orcaslicer.com/wiki/design_tab)), not here. This document covers the
parts of the design that the code does not make evident.

## The model is a recipe

`CadDocument` holds an ordered list of `CadFeature` and nothing else that matters. Bodies,
meshes and display geometry are **derived**: `recompute()` replays the feature list from the
start and rebuilds them. Editing a dimension set twenty features ago is therefore an ordinary
edit — everything downstream is rebuilt by the same replay that built it the first time.

Two consequences follow from deriving rather than storing:

- **Undo is a snapshot of `features` alone.** The caller calls `checkpoint()` before the
  mutations that make up one user action; undo restores that snapshot and recomputes. Because
  everything else is derived, one checkpoint is exactly one `Ctrl+Z` step and the restored
  state is exact rather than approximately reconstructed. The tab keeps this stack itself; it
  is not Orca's project snapshot system, which operates on `Model` objects the Design tab does
  not own until Commit.
- **Face and edge ids are session-scoped.** They are indices into `TopExp::MapShapes`, so a
  rebuild invalidates every one of them. `CadDocument::topo_generation` is bumped on every
  rebuild so a holder of an id can discover that it is stale instead of silently addressing a
  different edge. The counter is deliberately not serialized: an id means nothing outside the
  run that produced it.

## Geometry kernel and dependency surface

The kernel is OCCT, which OrcaSlicer **already** links — `Format/STEP.cpp` and `Format/svg.cpp`
use it upstream. The Design tab adds no third-party dependency; it adds three toolkits to the
list `deps/OCCT/OCCT.cmake` builds:

```cmake
if (SLIC3R_CAD)
    list(APPEND _occt_toolkits TKFillet TKOffset TKBool)
endif ()
```

`deps/OCCT/OCCT.cmake` turns every OCCT module off and builds only the toolkits libslic3r links
(`BUILD_ADDITIONAL_TOOLKITS`), plus their dependencies. The tab's toolkits are `TKFillet` (used
through `BRepFilletAPI`), `TKOffset` (`BRepOffsetAPI`) and `TKBool`, which they need. On macOS
and Linux OCCT links statically. On Windows OCCT builds shared and only the linked toolkits
ship, so the tab adds the `TKFillet`, `TKOffset` and `TKBool` DLLs.

On Windows the packaging step asserts that every linked OCCT toolkit has a shipped DLL and
fails the configure with the name of any that is missing, because the alternative failure — a
deps prefix built with a different `SLIC3R_CAD` setting than the app — otherwise surfaces as a
missing DLL at first launch.

## The sketch constraint solver

`deps/SLVS` builds SolveSpace's `libslvs` from the JacobStoren/SolveSpaceLib extraction, pinned
by commit. It is self-contained, has no external dependencies, and is **GPL-3.0**.
`SketchSolver.cpp` is its only consumer and drives every sketch constraint in the tab.

The sources are used as they are, except for our CMakeLists and `arenautil.cpp`. That file
replaces the platform file's temporary heap with a bump allocator. The upstream file mallocs
every expression node of a solve and frees them all at the end, which is slow on the Windows
heap. On Windows the bump allocator solves the same sketches two to four times faster.

OrcaSlicer is AGPL-3.0. GPLv3 §13 permits combining a GPLv3 work with an AGPLv3 work and
AGPLv3 §13 grants the converse, so the combined work is distributable under AGPL-3.0 with the
solver's GPLv3 terms preserved.

Every edit re-solves the whole sketch, one connected component at a time, and each component's
solve is cached by its exact input, so only the components the edit changed reach libslvs.
Splitting also lets a sketch go past libslvs's compile-time limit of 1024 unknowns, as long as
each connected component stays under it.

## The SLIC3R_CAD gate

`SLIC3R_CAD` (default ON) compiles the tab and adds the three OCCT toolkits above. With it OFF
the tab is not built and the deps prefix has none of the tab's toolkits. The gate is cheap because
the hooks the Design tab adds to shared GUI code — chiefly the `m_design_sketch_tool` member
and the render, mouse and key hooks in `GLCanvas3D` — are null-guarded on the path they extend,
so removing the tab removes behaviour rather than requiring the host code to be rewritten.

The flag has to agree between the dependencies and the application; that is what the DLL
assertion above is checking.

## Project persistence

A project stores the recipe as one optional archive entry, `Metadata/orca_cad.bin`, backed by
a single `std::string cad_recipe` on `Model`. The entry is written only when the string is
non-empty, and readers that do not know it ignore it, so projects that contain no CAD model are
byte-identical to what upstream would have written and older readers are unaffected.

The blob is a cereal binary archive whose layout is the field order of `CadFeature`'s
save/load. That makes the format the one irreversible decision in the subsystem, and the rules
that keep it survivable are:

- **Append only, never reorder.** Enums serialize positionally as their underlying integer, so
  inserting a value in the middle of `SketchConstraintType` or `CadFeatureType` reinterprets
  every constraint in every saved project. New fields go at the end.
- **Features are length-framed.** Since v5 each feature is a length-prefixed, self-contained
  cereal stream, so a reader can skip a feature written by a newer build and stop cleanly on an
  older one. This is what makes appending a field a non-breaking change from here on. v4 and
  earlier still open through the pre-framing flat path; v1 is deliberately not loadable and has
  no migration path.
- **A newer stamp is refused, not guessed at.** `deserialize_recipe` rejects a blob whose
  version exceeds `ORCA_CAD_RECIPE_VERSION` with a message naming both versions.
- **The rules are held by fixtures, not by discipline.** `tests/data/cad_recipe_v{3,4,5}.bin`
  are checked-in blobs from the builds that wrote them, and the tests that load them fail if a
  field is reordered — which the in-memory round-trip test cannot detect. A regeneration test
  (`[.regen]`, not run by default) produces a fresh fixture when a new version is stamped.

`Import` features embed the imported solid as an OCCT BRep string inside the recipe rather than
referencing the source file, so a project opens without the STEP or mesh it was built from.
The cost is that saved projects are coupled to an OCCT BRep revision.
`tests/data/cad_brep_occt76.brep` holds a solid written by OCCT 7.6, and its test fails if the
bundled OCCT can no longer read it.
A Text feature follows the same rule: it stores the outlines it was vectorised into alongside
its string, font and height, so the project opens identically on a machine that lacks the font;
the three parameters are only what an edit reopens the dialog with.

The recipe is copied into `Model::cad_recipe` after every document change
(`DesignPanel::sync_recipe_to_model()`), so every save path writes it. A change marks the project
modified the way other project data outside Prepare's undo stack does, with the backup's change
mark and the plater's dirty flag, so the title, autosave and the unsaved-changes prompt of New
Project and Open all see it. A project that holds only a design loads no objects; it still opens
under its file's name, since `Plater::load_project()` counts a loaded recipe as a loaded project.

## The interface

The tab's interface is drawn with ImGui on the 3D canvas (`DesignImGuiUi.*`):

- **Top bar.** The document actions, undo and redo, the grid switches and step, Construction, the view actions (Place on Face,
  Section View, Flip Section), one split button per tool group of `DesignRibbonTable.hpp`, Commit to Plate, and the
  open tool's Confirm / Cancel. The table is derived from the offer, so a new verb reaches the bar without being
  listed again.
- **Left panel.** Full height under the top bar, resizable and collapsible: the tool cards, the Feature tree with its
  Origin and Bed rows, the Bodies list and the Variables table (`DesignSidebarMirror.cpp`).
- **Floating Feature tree.** "Draw the tree on the canvas" in a row's menu moves the tree out of the left panel into its
  own window on the canvas. It has the history (rollback) bar, rows that drag to reorder, and Ctrl / Shift selection of
  several rows. Docking it back returns it to the panel. The choice is kept between sessions.
- **Command palette** (`Ctrl+K`), and the pick list for overlapping candidates.

A card's values are held in its `CardModel` (`DesignCardModel.hpp`): a title and rows of label and field, with the
small part of the wx controls' API the handlers use. The panel draws the card from that model. The wx form behind it
is never shown; it only receives the events a changed field sends, so preview, validation and undo run through the
same handlers, on the next turn of the event loop and not inside the ImGui frame. An ImGui control only emits: the
top bar's actions run the same way. The lists are `DesignRowList`s, which the panel draws itself and which carry
their rows' actions. A wx tool row also exists, hidden: it holds the grid and construction values.

## The interaction contract

Three inputs carry the whole modelling loop — left click, right click and `Esc` — and the
contract between them is stated in code rather than spread across handlers.

`DesignInteraction.hpp` defines a four-level LIFO stack whose enum value *is* the depth, so
"which level does this press belong to" is a comparison:

| Level | Holds | One `Esc` press |
| --- | --- | --- |
| `Transient` | a value field or a popup menu | closes it; the tool stays armed |
| `Gesture` | an uncommitted delta — an entity being drawn, a body being dragged | reverts it; committed work is untouched |
| `Tool` | a feature card, Sketch waiting for its plane, an armed sketch tool, a constrain session | exits it; drawn entities survive |
| `Idle` | nothing transient | clears the selection, a Feature tree or Bodies row included; leaves a sketch session only if it is empty |

`cad_escape_level()` is a `constexpr` free function over a POD of four booleans rather than a
method on the panel, so the ordering that is the entire contract is checkable without a window,
a GL context or an event loop — five `static_assert`s in the header do exactly that at compile
time.

**The strict invariant: no level of `Esc` deletes a feature, discards a sketch that holds
geometry, or rolls history back.** Destroying work needs a gesture that says so — `Del` on an
explicit selection, the top bar's Cancel in a sketch, which asks first, or `Ctrl+Z`. A sketch
*session* is deliberately not a `Tool` level; it is the environment the `Idle` level lives in,
which makes the destructive path unrepresentable rather than merely unlikely.

A body Move is the one `Gesture` that outlives the press: its gizmo stays up between drags until
Confirm keeps the placement or `Esc` or Cancel puts the body back. Until then the selection is
held — a click off the gizmo only steers the camera — and undo is refused, since the placement
is not in the history. Anything that starts another edit (a feature card, a sketch, placing
imported art or text, another body's Move, a rebuild) keeps the placement, as switching gizmos
keeps a move in Prepare. The panel ends the Move in one place (`DesignPanel::end_body_move`), so
the gizmo, the Move / Rotate card and the ✓/✗ cannot outlive one another.

Right-click is read at button-up against one budget, 3 px of drift, applied to the whole press
rather than to its end points: a press that wandered past the budget at any moment is
navigation, even if it comes back to where it started, which is what stops a slow, careful
orbit from ending in a menu. There is no time budget — a gesture that means something different
when it is slow is exactly what the interaction charter rules out. The raycast uses the press
position, not the release, scaled to the canvas's GL pixels as every mouse event the canvas passes
on is (two per logical pixel on a Retina display). The sketch tool sees a right press only once the release has shown it
was a click: the press itself goes to the camera, which may pan or orbit with that button, and the
canvas replays it to the tool on a stationary release. A tool that uses the click (to terminate a
chain, say) keeps the menu closed. Past either budget the event is navigation, and navigation
does not transition the state machine.

Navigation itself is Prepare's: the camera reads the drag actions set in Preferences > Control
for each button, and in the Touchpad camera style a move with Alt held orbits and one with Shift
held pans, whatever tool is armed. The left button is shared with picking and drawing, so a tool
handle or a press that draws takes it first, as a gizmo does in Prepare; a whole body is swept
with a rectangle on plain left-drag only while no camera action is assigned to the left button,
and with Shift+left-drag otherwise — Prepare's own rectangle selection.

Entering a sketch changes two things at once so the mode is legible: a banner above the
canvas (a sibling of the canvas, not a child over it — on GTK a child window over a
`wxGLCanvas` is a native window and does not reliably stack over GL), and `N` to look normal to
the plane. The printer bed stays: there is no sketch grid, so the plate grid is the only ground
reference a sketch has. Code that changes either belongs with a change to this section.

Sketch mode is never entered without a plane under it, so the banner, the sketch keys and the
sketch offer always have a session to act on. Sketch on a picked flat face or reference plane opens
the session on it at once. With nothing picked it stays in Feature mode and waits for one — an
armed `Tool`, left with `Esc` or ✗, and ended by anything that starts another edit — and the
reference plane or flat face clicked next opens the session. A picked plane is a selection like a
face: the sketch on it uses it up, and `Esc` or a click on nothing lets go of it, so a plane that
can no longer be seen never decides where the next sketch goes.

The reference planes — XY, XZ and YZ through the modeling origin, with their half-axes — are
drawn on demand, because three translucent squares over every model are noise once they are not
the thing being picked. Sketch brings them up while it waits for a plane, which is exactly when
they are picked, and the session the pick opens takes them away; a live session draws none. The
Feature tree's Origin row keeps them up outside a sketch. Its state is a view preference in
AppConfig rather than part of the recipe, so it costs the project format nothing. The Plane tool
keeps its own rule: the planes and the datums as Offset bases, and nothing for the other methods,
where a click on a plane would rewrite the datum's references. The `P` and `A` keys are a
separate, unpickable view helper and do not follow the Origin row.

The Bed row, under the Origin row, is the printer bed's switch in the same way: it draws or hides
the bed and its plate grid in every mode. It is a view preference in AppConfig too, and the bed is
shown until it is turned off.

The two rows are view switches, not history, and the tree says so: they sit unframed on the Feature
tree's card, above the features' own framed list, and stay put while the features scroll. A click
never selects either row, since a selected Origin or Bed would have nothing to edit, move or
delete; the eye and the right-click menu are the only targets, and a row's label dims while its
thing is hidden, as a hidden body's does. Because the block never takes the focus, `Ctrl+Shift+O`
and `Ctrl+Shift+B` flip the Origin and the Bed from the keyboard.

## Sheet metal

A sheet-metal body is built by features of their own (`libslic3r/CAD/SheetMetal.hpp`): a base flange from a closed
sketch, edge flanges and hems on its end edges, a contour flange from an open chain of lines, and an unfold that
flattens every bend, with a refold that folds it back and carries the cuts made while flat. A sheet rule feature
sets the thickness, bend radius, K factor and hem gap; a feature takes the rule in force where it stands in the
list, so editing a rule rebuilds what follows it and leaves what is before it. The
`solid_sheet_` and `design_sheet_rule` commands add them through `CadDocument::add_sm_*()`.

## Rendering the bodies

The tab draws its bodies through the same `GLCanvas3D` object path as Prepare, so how they look
is decided in the shared object shader, not in the tab. The slicer's two lights both sit near
the camera, which leaves the sides of a part in nearly one tone; the Design canvas asks for a
studio model instead — a world-space sky/ground hemisphere, a key and a fill light, a
plastic-like highlight and a darker silhouette — through `GLCanvas3D::set_studio_lighting()`
and the phong shader's `lighting_model` uniform. The program is shared by every canvas, so each
use sets the uniform (0 for the slicer's canvases) rather than relying on a default: a canvas
that left it alone would inherit whatever the last canvas chose.

The B-rep edges of every body are drawn over it by the sketch overlay as thin view-facing
ribbons, depth tested and pulled a few pixels toward the eye so they win against the faces that
meet at them and still hide behind faces in front; lines are not used because they do not
rasterise under the software GL context the tab also supports. Seams of closed surfaces and
degenerate edges are left out (`GeometryEngine::display_edges`), and the polylines are sampled
once per shape, keyed by its `TShape`, because a recompute that leaves a body unchanged is the
common case.

While a feature card is open, its preview ghost is the whole model the candidate would produce,
drawn translucent over the bodies, so every face the feature leaves alone is in both at the same
depth. The ghost is drawn with a depth bias that pushes it back (`GLVolume::depth_bias`), so on a shared face
the body always wins instead of the two copies z-fighting, and the ghost shows only where the
result reaches past the bodies. Material a feature removes lies inside the old solid and would not
show at all, so the tools whose result mostly coincides with the body — Fillet/Chamfer, Draft,
Hole and the Mate hover — hide the bodies once the preview is valid and draw the result alone,
opaque.

## Showing what is selected

A selection is drawn on the faces it names, never as a tint over the body: a translucent
selection colour blended into the body's own colour turns a different hue on every body and
vanishes on one close to it. Selected faces are split out of their body into a volume of their
own, which the canvas draws opaque in the selection colour through the same shader and lighting
as the body (`DesignCanvas::rebuild_bodies`); the sketch overlay outlines them with a cased line
— a dark band under a selection-coloured one — so the outline still reads on a body that wears
the selection colour itself. A body picked whole, a face picked in the viewport and the faces of
the Feature tree's selected feature all draw this way. The hover pre-highlight is the outline
alone, uncased: it promises a click, it is not one. The automatic body colours keep clear of the
selection colour's blues and teals, so no body looks selected before anything is picked; a colour
the user sets on a body is theirs, and the cased outline keeps its selection readable.

Selecting a feature row lights the faces that feature made, not the whole body it sits on, so a
fillet row shows its round and the extrude under it keeps the faces the fillet trimmed.
`CadDocument::faces_made_by` answers it without per-feature history: it replays the recipe to
just before the feature and then the feature alone, and a face of the finished model belongs to
the feature when an interior point of it lies on the boundary afterwards and not before, facing
the same way — the facing keeps a block stacked on a base the owner of its bottom face. A feature
that makes no face of its own, such as a Boolean union, answers with the bodies it changed. The
replay costs up to a recompute, so the panel finds the faces once per row and topology
generation, off the UI thread, and only while no feature card is open. One selection is live at
a time: a viewport pick clears the feature row and a feature row clears the viewport pick, as the
Feature tree and Bodies list do between themselves. `Esc`, a click on empty space and an
empty rubber band all let go of it, whichever list or pick made it — except while a body Move is
open, which holds the selection until it ends (see the interaction contract).

In a sketch, a constraint is selected the same way, from its badge on the canvas or its row in
the Constraints card: either selects both, draws the badge in the selection colour and bolder, and
lights the entities the constraint binds. Delete removes the selected constraint, as do its row's
Delete button and menu. A click on a badge only selects it. A badge is small and sits where a
person aims at the geometry and its value labels, so a click that deleted would cost a constraint
for a slip of the pointer, with nothing on screen to say so. For the same reason a value label
drawn over a badge takes the click and opens its field. The selected constraint and the picked
geometry are one selection, so picking either drops the other, and `Esc` lets go of both.
Zoom to selection on a constraint's row frames the entities it binds.

Zoom to selection, on a Feature tree or Bodies row and in its right-click menu, frames one thing
along the current view direction, as the canvas's Fit button frames the selection. On a body it
frames the body whole, hidden or not, from its display mesh: the viewport never selects a hidden
body, so the selection cannot stand in for it. On a sketch it frames the sketch's own geometry,
drawn, consumed or suppressed; on any other feature, the faces the feature made, found as the row
highlight finds them and from the same cache. From the offer it frames whatever the selection is,
a body again included. A feature that is not a sketch and makes no faces, such as a datum plane
or a suppressed Extrude, has no Zoom to selection.

## Following the app

The tab is a page of Orca's main window and answers to the same settings as Prepare.

- **Theme.** Its chrome is coloured from a table of light/dark token pairs. A theme switch
  reaches `DesignPanel::on_sys_color_changed` from `MainFrame`, which moves every colour that is
  one theme's token onto the other theme's and then runs the app's own dark pass; the icons are
  Orca's sidebar grey, which the icon cache maps per theme, so they are re-rasterised rather
  than re-tinted. The ImGui top bar and panel take their colours from the current theme each frame.
- **Scale.** Sizes are in DIP, and a DPI change reaches `DesignPanel::msw_rescale`, which
  re-rasterises the wx icons; the ImGui overlays follow the canvas's ImGui scale.
- **Rows.** The Feature tree, Bodies and Constraints lists carry their own actions on each row — Zoom to
  selection, Edit, Show/hide and Delete on a feature, Zoom to selection, Move, Show/hide and
  Delete on a body, Zoom to selection and Delete on a constraint, whose row starts with its
  type's icon, and only Show/hide on the Origin and Bed rows, a separate non-selectable list
  above the features — and the eye shows whether that row is hidden. A feature with nothing to
  frame keeps a blank cell where Zoom to selection would be, so every icon stays in its column.
- **Plates.** This is the one thing the tab does not follow. The canvas has a bed of its own at
  the printer bed's home position, whichever plate Prepare has current, and a new document's
  modeling origin is that bed's centre. A bed that followed the current plate would slide out
  from under a design: the origin is fixed once per document, baked into every sketch plane and
  saved in the recipe, while the current plate can change between visits. Commit to Plate does
  not need it either, since the committed object is placed on an empty spot of the current
  plate. What the canvas does read from the plate is moved onto its bed: the exclude areas, the
  plate box the camera orbits about when nothing is picked (`GLCanvas3D::_current_plate_box`),
  and the first view, which starts from Prepare's camera turned to the tab's iso view: the CAD
  isometric from the front-right corner that Home returns to, not Prepare's front-left one.
- **Viewport text.** The status line and the active tool's values are drawn by the canvas in
  its ImGui pass, so they go with the canvas: a top-level window over GL does not follow its
  frame and would be left floating over other applications.
- **Undo.** The tab keeps its own history (the recipe is not part of Prepare's snapshots), but
  it has no Undo/Redo of its own: the top bar, `Ctrl+Z` and Edit drive it while the tab is
  shown, greyed to what an undo would actually do. Every change to the recipe is one step, a
  feature rename included, and an edit the kernel refuses leaves none and keeps what was
  redoable. A body's name and colour are saved with the recipe but are not in the history, and
  its visibility is view state. The history is not saved with the project, so a project opens
  with nothing to undo in the tab.
- **Collapsing.** The left panel collapses with its arrow or `Shift+Tab`, and a collapsed one reopens with the
  button at the canvas's left edge. It does not dock on the other side or float, unlike Prepare's sidebar. Its width
  and whether it is collapsed are kept in AppConfig (`design_sidebar_width`, `design_sidebar_collapsed`), and
  View > Reset Window Layout resets them with Prepare's layout.

## The offer is generated, not hand-written

Right-clicking geometry opens the *offer*: eight families in a fixed order, each verb at a
permanent row index, verbs that do not apply shown disabled **in place with their reason**
rather than removed. The invariant is that a verb's row index is identical in every selection
where it appears and that adding a verb never moves an existing one — the hand learns the
position, so the menu is never re-sorted, compacted or adaptively ordered. Above the families
sits one *flat* row, holding Rename, Color and Zoom to selection — what a selection is opened for
most: its verbs are items of their own at the top of the menu rather than a family's submenu. It
is appended after the eight, so it moved no existing index, and it reads the same from the
viewport and from a row of the Bodies list.

An invariant across every verb and every selection kind does not survive by review, so the map
exists once, as data: `scripts/CAD/tool_atlas.json` carries every verb with its row, key, icon,
accepted selections, preconditions and refusal string, and `scripts/CAD/gen_offer_table.py`
emits `src/slic3r/GUI/CAD/DesignOffer.hpp` from it. The header is checked in and never
hand-edited; the `check_cad_offer_table.yml` workflow runs the generator with `--check` on every
push and pull request that touches the atlas, the generator or the header, which is what makes
"GENERATED — DO NOT EDIT" a fact rather than a request. The generator also refuses an atlas with a
duplicate verb id, since a verb is resolved by id (`mcp_run_verb`, a command's key) and the second
one would be unreachable, and a table in which an entry's name is not marked for translation in the
`Design` context (`L_CONTEXT`): every name is a command's title, which a person sees translated, and
the mark compiles to the bare string, so nothing at run time could tell it is missing.

The same table is the Design tab's Speed Dial actions and its automation commands, so the three cannot drift
apart. The header's `kDesignTools` holds the verbs with a menu item and the commands with no
menu item (`row` -1), such as `design_describe`, `sketch_draw` or `design_commit_to_plate`. An entry with a handler
(`action`, the code its menu item runs) or a `tool` block is a command of the catalog, whose key is the entry's
id and whose title is its name, unless it is a folded item. An entry with a handler does what its
menu item does when it is called with no arguments, and has an action of its own in the Speed Dial. An entry
with a `tool` block also runs silently, with arguments: the block is that form's access, params, examples and
whether it reports a rejected rebuild in its reply, which the header carries as JSON text (`doc`) beside the
entry's `access` and `ok_false`. An item
whose tool is a variant of a command is folded into it (`"fold": {"into", "args"}`): it is no command, keeps its
id, its place in the menu, its key and its Speed Dial action, and the command opens its tool when called with
exactly the item's arguments, as Polar array is `sketch_pattern {type: "circular"}` and the Corner rectangle
`sketch_draw {type: "rectangle_2_point"}`. 37 items fold into eight commands, the 24 shape items into
`sketch_draw` among them. An entry with a handler and a block may name the arguments that choose its own item
(`args`), as Boolean's Join item is `solid_boolean {operation: "join"}`, so that each of a command's variants opens
the same way. Two items have neither a handler nor a block, Pattern on Curve and Align to, and are shown greyed:
they are no command. Every command has a `section`, its heading in the names index the MCP server's
`tool_list` gives, and `feature_row` marks the four items whose handler works on the Feature tree's selected
row (Edit, Rename, Delete and Constrain sketch). `operations` names what a command that changes Prepare's model
reaches of `GUI/Operations` (`design_commit_to_plate`'s `delete_objects`). `modal` marks the three entries whose handler opens a dialog
that waits for an answer: a modal one for SVG (a file picker) and Color, which holds the call that opened it
until it is answered, and the Design tab's own modeless dialog for Text, which does not.
`kDesignSelectionIds` names the selection kinds in `OfferSel`'s order, the ids the verbs' `accepts` use.

The atlas and its generator sit in `scripts/CAD/` rather than in `docs/`: they are build inputs
for a checked-in header, not documentation.

## Automation surface

The document is automated through the app's MCP server, on every platform, with the Design tab's commands, one
per command entry of its table: what they are, how they are named and called, what each does and takes and which
menu items call it are in [mcp-tools.md](mcp-tools.md), The Design tab's commands, and how the server holds them,
their gate and their Speed Dial actions in [mcp-server.md](mcp-server.md). The commands
(`Mcp/McpToolsDesign.hpp`, `Mcp/Tools/Design*.cpp`) describe the design, read topology, measure, and run the same
verbs the offer does — they re-implement nothing, so a scripted action and a clicked one cannot diverge. Where a
GUI action is bound to a selection, a card or a dialog, its work is split into a function both callers share, and
the command calls that function with explicit arguments instead of driving the widgets; the functions the tab
shares so are below.

The catalog holds the commands only when the CAD feature is on at startup, because the main window makes the
Design page only then, so turning the feature on takes a restart. What a caller sees of that, and when the tab
refuses a call, are in mcp-tools.md, The Design tab's commands.

Face and edge ids name faces and edges of the current model, and a rebuild renumbers them while a
stale id still names a real face or edge, so the replies carry the model's `generation`: a call that
passes ids with the `generation` they were read at is refused (`stale_ids`) once the model has moved
on, rather than acting on another face or edge.

`feature_rollback` moves the history bar as one undo step (`CadDocument::set_rollback()`), so undo puts the bar
back; dragging the bar in the Feature tree takes no step. `design_describe` reports it as `rollback_index`, and
`construct_curve_3d` takes its points from the modeling origin, as the other commands do.

The commands add features through the kernel calls the cards use, named as the cards name them,
one checkpoint per call. A rebuild that fails is taken back with `CadDocument::rollback()`, which
leaves nothing to redo, and the status line says "Edit rejected" as it does for a refused GUI
edit; the call reports the kernel's reason. A card's own Confirm in add mode does the same: a feature whose
rebuild fails is taken back, and an add the card refuses or that adds nothing leaves no undo step, and either
way the card stays open with the reason on the status line. Commit to Plate and Export STEP confirm an open card
first, so that what is shown goes out, and stop where that Confirm does not take: nothing is sent or written and
the Design tab stays in front. Planes are named as in the cards: a
base plane through the modeling origin, the frame every feature uses, a datum Plane feature, or a
planar face, which a sketch takes with its outward normal (`CadDocument::plane_of_face()`) and where a hole or a
thread drills from the Hole card's inward face plane, its x along the face's longest edge
(`CadDocument::inward_plane_of_face()`, shared with the card). A feature is read and edited as its
card shows it: `feature_describe` and `feature_edit` share one table of each type's card fields and
ranges, and an edit goes through `replace_feature()` as the card's Confirm does in edit mode. Numeric fields are
set through `CadDocument::set_numeric_field()`, the allow-list expressions use, so a literal edit and a binding
reach the same fields. A feature stores its body indices and face and edge ids as of the model just before it,
and the rebuild replays them so; a Plane's, an Axis's and a Coordinate system's are the finished model's, where
the engine reads them (`for_each_body_ref()`). `CadDocument::recompute()` records the bodies that existed just
before each feature (`bodies_before`, not saved), and `CadDocument::history_before()` gives the history cut at a
feature, without the undo and redo stacks and the display meshes, which `body_describe {before}` replays and the
cards replay to list bodies when they edit. While a card that edits a feature is open, the viewport's pick is fed
the model before the feature (but for those three), each of its bodies where the view draws the body it became
(its placement, matched by identity, as its visibility is), and the Hole and Thread cards read the picked face's
geometry from that model too. `CadDocument::for_each_feature_ref()` and, for a datum plane,
`for_each_datum_ref()` are the kernel's own reference visitors, the lists that deleting and moving a feature
remap, from which `feature_describe` reads `used_by`.

Commit to Plate and Export STEP… are split from their button and file dialog
(`commit_to_plate()`, `export_step_to()`), so `design_commit_to_plate` and `design_export_step` run the GUI's own work,
and `design_new` is New Design's `clear_document()` without the confirmation. The Feature tree's
and Bodies list's row actions are split the same way, into cores that take an index
(`delete_feature()`, `move_feature()`, `show_feature()`, `rename_feature()`, `delete_body()`,
`rename_body()`, `set_body_color()`, `show_body()`), which the rows call with the selected one and
the automation calls without selecting anything. A tree edit the kernel refuses has its features put back by the
kernel, and `CadDocument::abandon_checkpoint()` drops the checkpoint and restores the redo branch it cleared, so
no undo step is left. `design_select` selects through `mcp_select()` what a click would select.

Four commands set or act on what a person does with the sketch tool and the viewport, and add no feature:
`sketch_split` is the Split click (`DesignSketchTool::split_scripted()`: the nearest line or arc is cut in two, the first
piece keeps the index, the halves are joined and keep the line's own direction, a length between its ends is dropped);
`sketch_set_grid_snap` turns the grid snap of the sketch's clicks on or off and sets its step, which scripted drawing
never uses; `sketch_show_dimension_names` shows a dimension's name, or the expression bound to it, in place of its value,
on the sketch being edited; `design_show_dimensions` draws the overall dimensions of the selected body over the
viewport (`DesignQuotes`); `design_show_print_check` pins the print check's notes on a body (`DesignPrintCheck`). The
last four are view settings: no undo step, no change to the document.

A body's placement, where Commit to Plate and Export STEP send it, is view state the panel keeps per body
(`m_body_xform`), keyed by the transient `uid` of the feature that made the body (`CadFeature::uid`), so that it
follows the body when the bodies are renumbered. The Move / Rotate card and Place on Face (`place_on_face()`) set
it, and so does `body_place` (mcp-tools.md, A body's placement). The section view and the
view's switches have setters that take a value, which `view_set {tab: "design"}` uses where the toolbar and the
rows only toggle, and `DesignCanvas::view_normal_to_sketch()` is the `N` key.

A sketch session opens through `begin_sketch_session()`, which a plane or face pick also runs, on the same plane
frames, so a sketch on a base plane passes through the modeling origin. A committed sketch is re-opened in the session
by `DesignCanvas::edit_sketch()` and `DesignSketchTool::begin_edit()`; mcp-tools.md (Behaviour a caller relies on)
says what `sketch_edit` and the sketch commands then do. A committed sketch's loops come from
`DesignSketchTool::loop_report(entities)`, which finds and numbers them over the whole sketch, as
`region_entity_indices_with_holes()` numbers them; how a call names one is in mcp-tools.md (The selection). The
viewport shows only the loops no extrude has taken, so its loops are numbered apart, and `DesignPanel::mcp_select()`
selects a numbered loop by finding the shown loop with its entities (`display_region_of()`), refusing one an extrude
took. `DesignPanel::default_revolve_axis_entity()` gives a sketch's only construction line, or none when it has none
or several, which the Revolve card offers first as its axis. Inside a session, `DesignSketchTool`'s scripted entry
points run the tools' own apply steps without a pointer: `fillet_scripted()` is the Fillet and Chamfer tools' Confirm
(`confirm_op()`, which reports a refused value), `trim_scripted()` a Trim or Extend click (`apply_live_trim()`),
`transform_scripted()` the transform gizmo's Confirm, for a move, rotate or scale and for a linear or circular
pattern, `mirror_scripted()` the Mirror tool's, `offset_scripted()` the Offset tool's, `add_shape_scripted()` the last
click of every drawing tool, which `sketch_draw` reaches by its `type` (the nineteen shapes, from a line to a polygon,
built by the tool's own builder and grouping, with the constraints inferred exactly, and those the tool binds inside
the shape at any slant, such as an oblique rectangle's right angles or a slot's tangencies, added where rounding left
them out, batched as the tool's inference batches them; `make_polygon()` puts a polygon's side within 1e-9 rad of
level or upright on an axis, because the rounding of its vertices' sines and cosines differs between platforms' math
libraries and would leave a different set of sides exact on each), and `constrain_scripted()` a CONSTRAIN bar button
or the Dimension tool, whose picks the planner it shares with the panel (`plan_entity_constraint()`,
`write_plan_value()`, in `SketchEngine`) turns into constraints. Each keeps the armed tool and its sticky settings,
and refuses while a gesture or a value field is pending, which the tool's apply step would take over. Text and SVG art
have argument forms beside their dialog and file picker: `sketch_text` takes the Text dialog's outline and push
(`DesignPanel::mcp_outline_text()`), and `sketch_insert_svg` adds an SVG file's outlines as Insert SVG does
(`add_imported_regions`).

Topology reads come from the kernel: `GeometryEngine::surface_info()` gives a face's surface type,
area and analytic numbers, `edge_faces()` the faces along each edge (one for a seam),
`edge_convexity()` whether two faces meet in an outside or inside corner (OCCT's fillet classification,
`ChFi3d::DefineConnectType`), and `min_distance()` the closest points of two shapes (OCCT's
`BRepExtrema_DistShapeShape`). The Plane card's Confirm and the `construct_plane` command
share `CadDocument::datum_plane_refusal()`, which refuses a construction that is missing a
reference, names a face or edge no longer on the model, or puts a tangent plane on a face that is
not a cylinder, so neither reaches the kernel's silent fallback to an offset plane; a refused
Confirm leaves no undo step.

The Thread card's pick and `solid_thread` share `CadDocument::thread_target()` (the picked cylinder's
axis frame) and `nearest_thread_standard()` (the size inferred from it). The Sweep card's path list
holds Helix features as well as sketches, and a sweep along a helix is made with a binormal
(`SketchEngine::make_sweep`). Thread, sweep and loft automation rebuilds through `recompute_guarded()`,
as the cards do: the kernel works on a worker thread while the UI thread waits in `wxYield()` behind a progress
dialog that appears after 300 ms, so the window stays live during a long build.

The tab borrows the app's shared camera when its page shows (`DesignPanel::on_tab_shown()`, which swaps it into
the plater's slot) and gives it back when the page hides, so the Design view's camera is the one the camera tools
act on while the tab is shown.

The viewport is a canvas target like Prepare's for the app's MCP server (`DesignCanvas::gl_canvas()`):
`view_set {tab: "design"}` shows the tab and points its camera, `window_screenshot` captures the view
(sketch overlay and status line included) and composites it into window captures, `mouse_gesture`
clicks and drags it at pixels, so a left click picks and a right click opens the offer, and
`widget_list` lists its in-canvas value fields. Keys sent with `keyboard_press` reach the panel's
`wxEVT_CHAR_HOOK` as a real key press does, travelling up from the focused widget, so Escape,
Enter and the tool shortcuts behave as they do for a person.

[mcp-tools.md](mcp-tools.md) describes the commands as a caller sees them, and [mcp-server.md](mcp-server.md) how
the server holds them: the table they are made from and their gate.

## Where the code lives

| Path | Role |
| --- | --- |
| `src/libslic3r/CAD/CadDocument.*` | the `CadDocument` class (`.hpp`); what is read from a built document, and STEP export |
| `src/libslic3r/CAD/CadDocumentInternal.hpp` | helpers the files below share |
| `src/libslic3r/CAD/CadDocumentRecipe.cpp` | the recipe: saving and loading |
| `src/libslic3r/CAD/CadDocumentUndo.cpp` | undo, redo and the rollback bar |
| `src/libslic3r/CAD/CadDocumentEdit.cpp` | changing the feature list, keeping its body and datum-plane references |
| `src/libslic3r/CAD/CadDocumentRecompute.cpp` | the rebuild loop, the replay cache and the preview |
| `src/libslic3r/CAD/CadDocumentApply.cpp` | which code builds which feature |
| `src/libslic3r/CAD/CadDocumentVariables.cpp` | variables and expressions |
| `src/libslic3r/CAD/CadDocumentSketch.cpp`, `CadDocumentProject.cpp` | sketches, 3D curves, helices; projected edges |
| `src/libslic3r/CAD/CadDocumentSwept.cpp`, `CadDocumentSurface.cpp` | extrude, revolve, sweep, loft; surfaces and thicken |
| `src/libslic3r/CAD/CadDocumentDressUp.cpp`, `CadDocumentHole.cpp` | fillet, chamfer, shell, draft, rib, delete face; holes and threads |
| `src/libslic3r/CAD/CadDocumentPattern.cpp`, `CadDocumentBodyOps.cpp` | patterns; boolean, cut, mirror, transform |
| `src/libslic3r/CAD/CadDocumentDatum.cpp`, `CadDocumentMate.cpp` | planes, axes, coordinate systems; mates |
| `src/libslic3r/CAD/CadDocumentSheetMetal.cpp` | sheet-metal features and their rules |
| `src/libslic3r/CAD/GeometryEngine.*` | OCCT wrapper — faces, edges, booleans, healing |
| `src/libslic3r/CAD/SketchEngine.*` | profile → wire → solid |
| `src/libslic3r/CAD/SketchSolver.*` | constraint solving, over libslvs |
| `deps/SLVS/` | the 2D constraint solver's build (GPLv3) |
| `src/slic3r/GUI/CAD/DesignPanel.*` | the tab: feature cards, tree, key maps, wiring of the canvas overlays |
| `src/slic3r/GUI/CAD/DesignImGuiUi.*` | the ImGui overlays: top bar, left panel window, command palette, pick list |
| `src/slic3r/GUI/CAD/DesignSidebarMirror.cpp` | what the left panel holds: cards, lists, variables |
| `src/slic3r/GUI/CAD/DesignCardModel.hpp` | a tool card as data, holding its values |
| `src/slic3r/GUI/CAD/DesignRibbonTable.hpp` | the top bar's tabs, groups and tools, derived from the offer |
| `src/slic3r/GUI/CAD/FcIconTint.hpp` | tints the tool icons for the theme |
| `src/slic3r/GUI/CAD/CadmpegImport.*` | runs cadmpeg for the CAD import |
| `src/slic3r/GUI/CAD/DesignRowList.*` | the Feature tree and Bodies lists, with per-row actions |
| `src/slic3r/GUI/CAD/DesignCanvas.*` | viewport integration |
| `src/slic3r/GUI/CAD/DesignSketchTool.*` | in-canvas sketching |
| `src/slic3r/GUI/Mcp/McpToolsDesign.hpp`, `src/slic3r/GUI/Mcp/Tools/Design*.cpp` | the automation surface: the Design commands made from the table, their silent forms (`silent_forms()`) and their gate; `DesignTools.cpp` holds the gate, the registration and the Document heading's commands, and each other heading's are in a file of its own (`DesignSketchTools.cpp`, `DesignSolidTools.cpp` and so on) |
| `src/slic3r/GUI/CAD/DesignInteraction.hpp` | the Esc level contract |
| `src/slic3r/GUI/CAD/DesignOffer.hpp` | the generated table: the offer, the Speed Dial actions and the commands |
| `scripts/CAD/tool_atlas.json` | source of truth for the table |

## Verification

The kernel is covered by Catch2 suites in `tests/libslic3r/` (`test_caddocument`,
`test_sketchconstraints`, `test_sketchedit`, `test_sketchimport`, `test_sketchinference`,
`test_sketchprofile`, `test_slvs_constraints`), which need no display. They are part of
`libslic3r_tests` in a CAD build and run under `ctest` and CI like any other suite;
`libslic3r_tests "[CadDocument]"` runs the document's cases.

The automation surface has its own checks. `slic3rutils_tests "[Mcp][CAD]"`
(`tests/slic3rutils/test_mcp_cad.cpp`) runs the commands' argument checks and kernel calls on a
`CadDocument` or a bare `DesignSketchTool`, with no panel, and checks the table and the commands the
catalog holds; `scripts/CAD/test_gen_offer_table.py` checks the generator's refusals. On a live application,
the MCP sweep's Design tests drive the commands through `tool_call` and, through the server's UI tools, the tab
as a person does; `tools/mcp/test-entries/design.md` says what each checks. They need an English UI, and the
MCP sweep runs them on the Linux AppImage; `tools/mcp/README.md` says how to run them by hand.

Three checks in `scripts/CAD/` drive a running app through its MCP server as an agent does and
grade the sketch layer against arithmetic: `check-mcp-sketch.py`, `check-sketch-engine.py` and
`check-sketch-engine-corpus.py`, which grades it against the vector geometry of real drawings.
They need the MCP server and the CAD feature on and run on every platform; no CI job runs them.
`scripts/CAD/README.md` says how to run each.

The offer table is checked in CI: the `check_cad_offer_table.yml` workflow fails when
`DesignOffer.hpp` is not what `gen_offer_table.py` makes of `tool_atlas.json`.
