# Design tab

The design of this area's sweep tests. The rules every entry follows and the grades are in
[TESTS.md](../TESTS.md).

## The Design tab on a shared data folder

Every test here runs on an app launched with `--cad`, which turns the Design tab on for that run and writes nothing
to the data folder. What the Design tab reads from the folder:

- the selected printer's bed, which it draws, which sizes the plane squares a click picks to open a sketch, and
  whose centre is `modeling_origin`, the point the base planes pass through: (125, 125, 0) on the Generic Klipper
  Printer;
- the Origin and Bed switches of its view (`design_show_origin`, `design_show_bed`), which `view_set` writes, and
  which `cad_gui.reset_switches()` sets as a new folder has them, Origin off and Bed on, for every test here;
- the Commit to Plate mode (`design_commit_mode`), which only a pick from the button's list writes, and no test
  makes one;
- the Text dialog's last font and height (`cad_text_font`, `cad_text_height`), which the dialog's OK writes and a
  text given no face or height takes;
- the weld rule of a new sketch (`auto_close_sketch_loops`), which no test writes, and the sidebar's layout, which
  the app saves only when it closes.

What the app keeps until it closes, beside the baseline `start()` puts back: the design itself, which each test and
part clears with `design_new`; the view's helper planes and axes (keys P and A) and its section view, which
`reset_switches()` turns off with the switches above; and the Design camera, which `CadGui.start()` sets
(`reset_view()`) and the replays point themselves.

A Design command that succeeds replies without `ok`; only a rejected rebuild replies `ok` false, with its `error`.
So a check that a call succeeded reads that its reply has no `ok`, and a replay step's `expect` gives
`"/ok": {"exists": false}`. `undo` and `redo`, which are not Design commands, keep their reply's own `result`, the
Design history's depths, which a replay step reads under `/result/`. The server rounds a reply's numbers for an agent (4 decimals), so the Python tests,
whose checks compute with the design's numbers (corners square to 1e-9, a replay's results equal to the live
run's to 1e-6), read them whole: `CadGui` and `test_cad_replays` set `exact_numbers` on their client.

So every Python test here starts with `start(client)` on the Generic Klipper Printer, and a replay whose checks
follow the bed selects that printer in its first steps. The only check that writes out a value the bed fixes is
`cad_sketch_to_solid`'s 125, the Klipper bed's centre, and that replay selects the Klipper printer itself; no other
check changes with the printer. The main window is the baseline's 1600 x 900 at every start. A project a test leaves
unsaved stays in the app's auto-backup, in that test's own temporary folder, and the data folder's settings point to
it (`last_backup_path`): while that folder exists, as it does after the test failed, the next launch on the data
folder opens on a prompt to restore it, which `orca_mcp.py launch` answers No, so the test after it starts on an
empty project.

## `test_cad_replays`
`test_cad_replays.py` · Python

**Tests:** The Design tab driven through its commands alone, in one app, one part after another:
- the six replays in `tests/`, `cad_sketch_to_solid`, `cad_sketch_edit`, `cad_topology_targets`, `cad_features`,
  `cad_doc` and `cad_canvas`, each run with `replay_run`, as `test_runtime_calls` runs `smoke_test.json`;
- round_trip: that a Design session made through `tool_call` and exported with `replay_export` replays to the same
  part;
- slow_build: that the app stays inspectable while a long Design rebuild runs off the UI thread behind the progress
  dialog;
- examples: that every example `tool_describe {tool}` documents for the Design commands, which
  `tool_list {group: "Design"}` lists, and for `undo` and `redo`, still runs as written.

Each replay but `cad_canvas` checks what it builds by volume and by what the reading commands give back, under each
reply's `result`; `cad_canvas` checks the canvas's behaviour and the design-only project's round trip. Its steps marked `optional` are the calls meant to be refused, which a replay cannot assert (TESTS.md, "What
the sweep does not catch"). What each builds:
- `cad_sketch_to_solid` takes sketches to solids: an L-bracket profile on XZ through the modeling origin with its
  inside corner filleted in the sketch (after an empty commit that must fail and leave the sketch open), a
  shelf-pin jig plate whose five holes are in its sketch, a lip sketched on the plate's top face and joined to it,
  one loop of the plate's sketch extruded alone, and a ring revolved about its sketch's centerline.
- `cad_sketch_edit` drives the sketch tools: the bench's hex standoff from a polygon 8 mm across the flats, a trim
  and an extend on crossing lines, and a plate with a chamfered and a rounded corner, two slots (one an array copy
  turned upright), an elliptic hole and four holes arrayed about a point, constrained from picks and from named
  points, with a refused constraint rolled back and one deleted.
- `cad_topology_targets` builds the bench's J wall hook from what the reading commands give back: its inside
  corners found by convexity, M4 countersinks seated on the front face on the axes of pilot holes, the cones' kind,
  apex side and radii from `body_describe`, the hole heights and the plate's thickness from `design_measure`, a datum
  plane midway through the plate and one 70 mm up with a sketch on it, a refused tangent plane, and the back face
  pushed out 2 mm.
- `cad_features` threads, sweeps, lofts and splits: the bench's M5 hex standoff tapped on its bore (M5 inferred from
  the bore) and again on the XY plane, each within the bench's volume bounds; a spring swept along a helix in round
  and square wire; a square-to-circle loft between XY and a datum plane 40 mm up; the loft split by that datum and
  its lower half cut again by XY turned over.
- `cad_doc` reads and edits features as their cards do: a variable bound to an extrude, then removed, and literal
  edits with `feature_edit`. Then it commits the design to the plate, recommits over the first object and undoes
  that in one step, exports STEP and reads it back into a new design, and commits two bodies both ways. Last it
  walks the Design history (`undo` / `redo` of an edit and of a rename), suppresses, moves and deletes features,
  names, hides and colours bodies, commits only the shown one, and saves and reopens the project to check that a
  body's name and colour were kept.
- `cad_canvas` drives the Design view as a canvas: `view_set` shows the Design tab and points its camera (and
  refuses Prepare's and Preview's fields there), canvas and widget screenshots capture the view, a click at its
  centre picks the block and a right click lists the verbs for the pick, and `keyboard_press` reaches the Design
  panel's key hook (Shift+E opens the Extrude card, Escape with no target closes it). Last, a change made only in
  the Design tab marks the project modified, and reopening the saved design-only project with `discard_changes`
  asks nothing and names the project after its file.

The replay files are the test's input; the sweep runs none of them on its own. `test_cad_failed_job` stays a test of
its own, since it runs with a reply budget of 4 s.

**Starts from:** Each part starts from the same state, whatever the part before it left: `start(client)`, the
baseline on the Generic Klipper Printer with `0.20mm Standard @MyKlipper` and `Generic PLA @System`, which closes
the open dialogs and what `design_cancel_tool` closes in the Design tab (a card, a sketch, the Text dialog, a plane pick);
then `reset_switches()` on the Design tab, and Prepare shown again. So a part that fails with a dialog or a sketch
open does not fail the next one. Each part then sets its own start, given with it below.

**Leaves:** What examples, the last part, leaves: the project unsaved, holding the objects its two `design_commit_to_plate`
examples sent to the plate. The recent projects name `design.3mf` (cad_doc) and `design_only.3mf` (cad_canvas), in
the folder the run makes in its own temporary folder and prints, which also takes the replays' `result.json` and
files, round_trip's exported session and its run, and slow_build's two screenshots. In the folder's settings only the
Origin and Bed switches, as a new folder has them: `sketch_text` reads the Text dialog's last font and height and
writes neither, and the `dialog_auto_answer` rule cad_doc registers ends with the replay. A rerun on the same data
folder starts each part over from `start()` and `reset_switches()`.

**Decides by:** Exits 1 when any check prints FAIL or a part breaks off: `Checks.scenario` records a raise, in the
part or in the reset before it, as "<part>: runs to its end", and the next part still runs. A replay is one check,
"<replay>: the replay passes", which holds when `replay_run`'s reply has `passed` true; on a failure its detail names
the failed step, its arguments, and its error or the expect that missed. A replay stops at its first failed step: a
call that errors, unless the step is `optional`, or an expect that misses. Each part's checks follow, in the order
the parts run; the checks of round_trip, slow_build and examples print after the part's name, as "round_trip: the
exported session replays".

**Part `cad_sketch_to_solid`** · `tests/cad_sketch_to_solid.json`, 38 steps, 59 expects, 1 optional

Sketch to solid through the Design commands. A sketch on a base plane passes through `modeling_origin`. An empty
`sketch_finish` is refused and leaves the sketch open. A fillet is made inside the sketch. Then come extrudes (whole
sketch as a new body, one loop alone, and a sketch on a body face joined onto that body) and a revolve about the
sketch's only construction line.

Its start: the Generic Klipper Printer, which its first step after `app_wait` selects (`preset_select {type:
"printer", name: "MyKlipper 0.4 nozzle", preset_changes: "discard"}`), since its checks of where the XZ sketch and
the bracket lie follow the bed; then its own `project_new`, `window_set` 1600 x 900 and `design_new`. On that bed the
XZ sketch's frame origin and the bracket's lowest corner are both at (125, 125, 0).
- Sketch frames: the XZ sketch reports `plane` XZ with normal +Y and frame origin x 125 (exact), the Klipper bed's
  centre. The sketch on face 10 has frame origin z 8 ± 1e-3, x axis world −Y and y axis world +X (exact).
- Sketch contents: 6 entities after drawing and 7 after `sketch_fillet`. The fillet is entity 6 with
  `released_constraints` 1 and `solve_ok`. Committed, it is an `arc` of radius 3 ± 1e-4. Loop areas: 265.93–265.94
  and 9600 ± 0.01. The plate is loop 5. Each commit's `sketch_index`/`features` is checked.
- Empty commit: the next `sketch_describe` (no `sketch` argument, so it errors when no sketch is open) must list no
  entities. The next commit must be `sketch_index` 0.
- Solids: the `solid_extrude` and `solid_revolve` replies (`extrude_index`, `operation` new_body/join, `body`, `bodies`, `loop`,
  `end` blind, `axis_entity` 4). `body_mass_properties` volumes are within 0.03 mm³ for the jig, lip and single loop,
  0.16 for the ring and ±2 for the bracket. `body_describe` gives 11 faces with known kinds, and the bboxes run z
  0–30, then 18 after the lip. The bracket's lowest x is 125 ± 1e-3.

**Part `cad_sketch_edit`** · `tests/cad_sketch_edit.json`, 39 steps, 54 expects, 3 optional

The sketch's own tools through the Design commands: polygon, slot, ellipse, spline, trim, extend, chamfer, fillet,
linear and circular patterns, rotate and move. It also adds constraints and dimensions from entity picks and from
named points (`origin`): a radius that over-constrains is rolled back and a constraint is deleted. Each result is
read back from `sketch_describe` and `sketch_list_constraints` and from the extruded solid's volume.

Its start: its own `project_new`, `window_set` 1600 x 900 and `design_new`. Every value it reads is in a sketch's own
coordinates or a volume, so no check depends on the printer.
- Hex standoff: `sketch_draw`'s shape bookkeeping (`count` 6, `first` 6, 7 entities). The first edge lies at x 4 ±
  1e-4. The hexagon loop has area 55.4256–55.4257 and holds the bore as hole 0. Volume 630.0–630.1.
- Trim/extend: `sketch_trim` cuts line 0 to end at x 0 ± 1e-4, with p0 still −10. `sketch_extend` takes line 2 to x
  30 ± 1e-4. The sketch is then cancelled, and the next commit being `sketch_index` 0 shows that nothing was
  committed.
- Plate edits: the rectangle has `dof` 4. The chamfer and fillet create entities 4 and 5, then there are 6 in all.
  Shape indices for the slot, ellipse, circle and spline, and 13 entities. Linear pattern: `first_index` 13, `added`
  4. Rotate pivot (−10, 10) ± 1e-4. Move reports entity 11. Circular pattern: `first_index` 17, `added` 3, `bound` 3.
  Copy 18 is centred at (22, 0) and the rotated slot's p0 x is −12, both ± 1e-4. Buildable.
- Constraints: 25 before. The distance dimension is added at index 25 with an `origin` ref and `solve_ok`. `equal` is
  stored as `equal_radius`. After the optional radius there are 27, with item 26 `equal_radius`. Deleting 25 removes
  a `distance` and leaves 26 in both the live (`scope` live) and the committed (`scope` committed) sketch.
- Final solid: 11106.1–11106.25 mm³.

**Part `cad_topology_targets`** · `tests/cad_topology_targets.json`, 33 steps, 69 expects, 1 optional

Reading a body's topology and building on what it finds. It covers `body_describe` filters (convexity, face kinds,
direction, extreme, adjacency, paging), a fillet on an inside edge found that way, and M4 countersinks seated on a
face on a pilot hole's axis (`at` a cylindrical face). It also covers `design_measure` between faces and axes, datum planes
(midplane, offset) with a sketch on one, and a face push/pull that joins its own body.

Its start: its own `project_new`, `window_set` 1600 x 900 and `design_new`. It reads positions in a plane's frame,
heights and distances, none of which follows the bed's size.
- Topology reads, all ± 1e-4 or tighter:
  - Two concave edges: the first is id 7, a line next to face 2, with 3 faces in total.
  - After the fillet: one internal cylindrical face of radius 5.
  - Facing −X: 2 faces, with face 0 of area 985.86–985.87.
  - Two internal conical faces: half-angle 45°, radii 4.5 and 2.25, axes −X, 6 adjacent edges, the first convex and
    on face 0.
  - The −z extreme is face 10.
  - Paging: `faces/4` present, `faces/5` absent, `next_offset` 5.
- Countersinks: `off_plane` 5 ± 1e-4 for both. The first has `y` 0 and frame normal +X.
- Measures, all ± 1e-4: axis to bottom face 25, at 90°; axis to axis 25; cone to front face 0 (≤ 1e-4); cone to back
  face 2.75; plate gap and min distance 5.
- Datums: `plane_index` 7 (normal −X) and 8 (origin z 70). The sketch on datum 8 is at z 70, is `sketch_index` 9, and
  makes body 1 spanning z 70–74.
- Push/pull: `operation` join on body 0, `sketch_index` −1, face 8, normal +X. Volumes 10352.82–.84 and 12689.20–.22.

**Part `cad_features`** · `tests/cad_features.json`, 45 steps, 59 expects, 6 optional

Threads, sweeps, lofts and plane splits through the Design commands:
- an internal thread on a bore, with its size inferred from the bore, and the same thread placed on the XY plane;
- a helix with round and square wire swept along it, both wires sketched before the first sweep, since a commit
  after a sweep rebuilds the sweep again (measured: the square wire's commit took 4.9 s after the round wire's sweep,
  under 0.3 s before it);
- a square-to-circle loft up to a datum plane;
- a split by that datum, then a split by XY flipped that keeps one side.

Its start: its own `project_new`, `window_set` 1600 x 900 and `design_new`. It reads positions in a plane's frame,
heights and volumes, none of which follows the bed's size. The thread on the bore is the M5 hex standoff at the
design's origin, which the Design tab puts at the bed's centre, (125, 125) on the Klipper bed.
- Thread on the bore: `thread_index` 3, `designation` M5, `internal`, `pitch` 0.8 ± 1e-4, `length` 15 ± 1e-4, one
  body. The body is solid at 600–614 mm³. Feature 3 is a Thread, with `undo_depth` 3.
- Thread on XY: after `undo` there are 3 features. The thread is at x = y = 0 on body 0, as M5, and the volume is
  again 600–614.
- Helix and sweeps: `helix_index` 0, with start tangent y 0.9968–0.9969 and z 0.0793–0.0794. The wires' sketches are
  `sketch_index` 1 and 2. The round wire is `sweep_index` 3, a new body, solid, 2638–2691 mm³. The square wire is
  `sweep_index` 4, body 1 of 2, 1492–1524 mm³.
- Loft: datum `plane_index` 0, sketches 1 and 2. `loft_index` 3 is body 0, solid, 11850–11861 mm³.
- Splits: `split_index` 4, upper body 0 and lower body 1, normal +Z, the bboxes meeting at z 20 ± 1e-3. The flipped
  split keeps body 1 at z 0–10 with 2 bodies, normal −Z, and `undo_depth` 6.

**Part `cad_doc`** · `tests/cad_doc.json`, 83 steps, 139 expects, 0 optional

Reading and editing a Design feature as its card does: a variable bound to an extrude's `distance` and then removed,
and `feature_edit` under its own argument names and the aliases agents use (`index`, `params`, `values`). Handing the
design to the plate: Commit to Plate; a recommit that replaces the first object and is undone in one Prepare step;
and the bodies and assembly modes. A STEP export read back into a new design. The Design history and tree: undo/redo,
suppress, move and delete, body name, visibility and colour, and a save and reopen.

Its start: the Generic Klipper Printer, which its first step after `app_wait` selects (`preset_select {type:
"printer", name: "MyKlipper 0.4 nozzle", preset_changes: "discard"}`), since it sends bodies to that printer's plate
and its project carries the printer; then its own `project_new`, `window_set` 1600 x 900 and `design_new`. The
objects `object_list` reads land on plate 0 of the 250 x 250 bed. The rule for the "Load project: unsaved changes"
prompt it sets before the reopen holds only for the replay.
- Discovery: `tool_describe` gives `feature_describe` in group Design with `access.read_only` true and `feature_edit`
  with false.
- Variables and edits: variable `h` = 12 shows as bound to `distance` in `design_describe` and in `feature_describe`
  (`params`, `expr`, `refs`, `used_by`, `editable`). After unbinding and removing it, `variables` is empty and
  `bound` is absent. `feature_edit` reports `changed` old/new pairs, and the `index`, `params` and `values` aliases
  each apply. Volumes 6000 and 9000 ± 0.01.
- Plate hand-off: the commit reply names object 0 "Design Body", 1 part, body 0 sent, on the `prepare` tab.
  `object_list` then shows 1 object of height 15 ± 0.01, then 20 after the recommit (which reports `replaced` 0), and
  15 again after one Prepare undo `action_run`. The bodies and assembly commits create objects 1, 2 ("Design Body 2")
  and 3 ("Design Assembly", 2 parts), for a total of 4.
- STEP round trip: the export has `bytes` > 0 and one body. `design_new` clears 3 features and 1 body. The
  `design_import_step` body's volume is 12000 ± 1.2.
- History and tree:
  - Undo/redo depths, with `distance` going 15 → 10 → 15.
  - The rename trims to "Base", is its own undo step (`undo_depth` 4 → 3), and is undone and redone.
  - Suppress reports `changed` true, then false, with body counts.
  - `feature_move`'s reply and the new feature order, then its undo.
  - `body_set` name and visibility show in `design_describe`. A hidden body is left out of `bodies_sent` and listed
    in `bodies_hidden`.
  - `body_delete` and `feature_delete` report their counts, and their undos restore them.
  - A colour given as `#3080ff` reads back as `#3080FF`.
- Reopen: after a save, a new project and an open, there are 4 features and body 1 is "Lid" with colour `#3080FF`.

**Part `cad_canvas`** · `tests/cad_canvas.json`, 32 steps, 33 expects, 5 optional

The Design view as a canvas target: `view_set` on the Design tab, and its refusals of Prepare's and Preview's fields;
screenshots of the canvas and of its widget; a click that picks the block, and a right click that lists the pick's
verbs; keys reaching the Design panel's key hook (Shift+E opens the Extrude card, and Escape with no target closes
it); the project's modified flag after a change made only in the Design tab, and reopening a design-only project with
`discard_changes`.

Its start: its own `project_new`, `design_new` and `window_set` 1600 x 900, the size its clicks at (30, 30) and at
the canvas's centre are aimed in. The Design view's `default` camera is its iso view fitted to the block, whatever
the bed, and the project it saves carries the printer it reopens with.
- View: `view_set` echoes tab `design` with camera `iso`, then `default`, then `fit_selection`. After an extrude,
  `app_state` reports tab `design`, `gizmo` null and the project dirty.
- Screenshots: the canvas and `wxGLCanvas` targets give source `canvas`, no `approximate` key and width > 0. The main
  window's width is > 0. `widget_list` finds one `OrcaSceneCanvas`.
- Pick: `widget_click` reports `clicked` canvas. The right-click menu's first item matches "of Extrude".
  `fit_selection`, refused earlier with nothing picked, now succeeds.
- Keys: `widget_list` "Extrude dist" finds 1 node after Shift+E and 0 after Escape. The next `solid_extrude` succeeds, its reply without `ok`.
- Project: after the save, not dirty, named `design_only`; after `design_set_variable`, dirty. Opening with
  `discard_changes` reports a project with 0 objects. `app_state` then shows not dirty, the name and path match, and
  no dialogs are open. The variable is gone and a second body exists.

**Part `round_trip`**

That a Design-tab session made through `tool_call` and exported with `replay_export` replays to the same part. The
session includes failed calls (an empty commit, a missed hole, a fillet the kernel refuses), which the export must
leave out; a shell that replies `ok` false, which stays in; and face and edge ids passed with a `generation`, which
the export must drop. The replay runs in a new project in the same instance.

Its start: `replay_export {clear: true}`, so that the export holds this part's calls alone, then its own
`project_new` and `design_new`. No check depends on the printer: the checks compare with `modeling_origin` as
`design_describe` reads it, and the missed hole's x 500 is in the sketch plane's frame, off the plate on any bed. The
part breaks off when a recording call other than the three expected refusals errors, or when the thread's job fails.
- Live session:
  - "a sketch on XY and the plate are centred on modeling_origin": the frame origin equals `modeling_origin` exactly,
    and the centre of mass x/y is within 1e-6 relative.
  - "an empty sketch_finish fails" and "a hole that misses fails as an error": any error.
  - "a fillet the kernel refuses fails as an error with the kernel's reason": any error text without "Invalid
    arguments".
  - "a shell thicker than the plate reports the rejected rebuild in its reply (ok false)": `ok is False`.
  - "the thread is M5, inferred from the bore".
- Export: "the export leaves out the failed calls" (one `sketch_finish`, no `solid_hole`), "... leaves out the refused
  fillet and keeps the one that ran" (one `solid_fillet`), "... keeps the shell" (one `solid_shell`), and "the export records no
  generation".
- Replay: "the exported session replays" (`passed` true); "the same features" (type list) and "the same bodies and
  undo depth"; "the same volume and surface area" and "the same centre of mass", within 1e-6 relative of the live
  session.

**Part `slow_build`**

That the app stays inspectable while a long Design rebuild runs off the UI thread behind the progress dialog. The
rebuild is an M8 thread tapped 250 mm deep, 200 turns, which takes several seconds (measured: 7.7 s with other tests
running on the machine). While it runs, `app_state` and a main-window screenshot answer, the progress dialog is
listed and can be captured, and another Design command is refused as busy. The thread then lands as one feature.

Its start: its own `project_new` and `design_new`, and a 30 x 30 x 250 block. No check depends on the printer.
"Captures it" needs the main window wider than the progress dialog, as the baseline's 1600 x 900 is. The part breaks
off when an `app_state` or screenshot probe raises, or when the build is seen neither running nor ended within 300 s.
- Result: "the thread call succeeds" (the awaited result has its `thread_index` and no `ok`) and "one thread feature and one body".
- During the build, one probe runs. It fires once the build is seen running: when `widget_list` shows a "Design"
  dialog whose class contains "Progress", or on Windows, where no window `widget_list` lists is the dialog, when
  `design_describe` is refused as busy. A build seen ending first fires none, which fails the three checks below.
  - "app_state answers during the build".
  - "a window screenshot succeeds during the build": width non-zero.
  - "another Design command is refused during the build": the `design_describe` error, asked after the two calls
    above, contains "Busy".
- Not on Windows:
  - "the progress dialog is listed while it builds".
  - "a screenshot of the progress dialog captures it": width non-zero and narrower than the main window.

**Part `examples`** · one check per documented example, 156 today, 6 of them skipped, and two on its inputs

That every example `tool_describe {tool}` documents for the Design commands, which `tool_list {group: "Design"}` lists,
and for `undo` and `redo`, still runs as written. Two checks hold the part to its inputs: `tool_list {group: "Design"}`
lists 104 commands, and at least one example of `solid_extrude` ran. Each example runs on a fresh empty design, with `from_call` arguments filled from earlier results.

Its start: before each example, what `start()` closes is closed as between parts (`checks.close_open()`), and
`design_new` discards the rest. Two examples send bodies to the plate with `design_commit_to_plate`, which places them on
the Klipper printer's 250 x 250 bed; no check reads where. The `sketch_text` examples give no face, so they take the
Text dialog's last one, and are checked only for running.

An example fails ("examples: <command>: <title>") when:
- a call raises: a tool error, a failed job (`call_command` awaits running jobs), or a first reply blocked by a
  dialog;
- a `from_call` reference cannot be resolved;
- a result dict has `ok` false, a non-empty `error`, or `interactive` set.

An example with `needs` prints `skip` and the part's closing line counts the examples and the skipped ones.

**Not checked:**
- cad_sketch_to_solid:
  - The optional empty `sketch_finish`: its refusal text. The refusal and "stays open" are covered only because the
    next step errors without an open sketch and the next commit must be index 0.
  - "Passes through `modeling_origin`": only the x of the XZ frame's origin and of the bracket's lowest corner is
    read, as 125, not their y (125 on this bed) or the frame origin's z, nor `design_describe`'s `modeling_origin`
    itself.
  - The holes on 32 mm centres and where the lip sits in its plane: only total volume and z extent.
  - `closed_loops/0/entities/6 exists` and `holes/4 exists` only say the arrays are long enough, not what they hold,
    though the exact values are known.
  - The bracket's volume band (±2 mm³) is about 20 times looser than its loop-area check implies.
- cad_sketch_edit:
  - The optional `sketch_trim` at [100, 100]: nothing reads lines 1 and 3 after it, and the sketch is cancelled two
    steps later. Neither the refusal nor "refused calls change nothing" is verified for it.
  - The optional fillet of radius 100 and the radius dimension are covered only indirectly. The next fillet must
    still be entity 5, and the constraint count must still be 27. Neither refusal text is checked.
  - What the distance and equal constraints do to the geometry. Both match the geometry already there, so they could
    not move it anyway.
  - The spline's `construction` flag, and where most edited entities end up (the ellipse, the other two pattern
    copies, the chamfer and fillet), beyond what the total volume implies.
- cad_topology_targets:
  - The optional tangent plane: its refusal text. "Changes nothing" is verified: the `design_describe` after it must
    have feature 8 a Plane, no feature 9, `undo_depth` 8 and `redo_depth` 0.
  - The two pilot `solid_hole` steps have no expect. Their positions show up only in the later measures; the upper hole's
    50 mm height is checked only through the 25 mm spacing.
  - The second countersink's `y` and frame, and `edges/0/faces contains 2`, where the exact face pair is known.
  - Face and edge ids are hard-coded ("this build's"). A renumbering fails the part with no change in behaviour (a
    false fail, not a false pass).
- cad_features:
  - The six optional refusals: a planar face, the unknown `M5x1`, a sweep given as the path, a one-profile loft, the
    datum plane given as a loft profile, and a split plane above the body. Their texts are not checked, including the
    comment's "names the close ones". A wrongful success is caught only because the next real call checks its index
    (`thread_index` 3, `sweep_index` 4, `loft_index` 3, `split_index` 4) and `undo_depth`. A refusal that changed a
    body without adding a feature would pass: body 0 is not measured again after the refused sweep, for one.
  - The thread and sweep solids are checked only within volume bands of about 2 % (600–614, 2638–2691, 1492–1524). A
    wrong thread profile or wire orientation that stays inside a band passes.
  - The XY thread's `length` and `internal` are not read back, nor the side the flipped split discards: only `bodies`
    2 and body 1's bbox are checked.
- cad_doc:
  - `sketch_repair` only runs.
  - What lands on the plate after the hidden-body commit and the second bodies-mode commit: only the commit replies
    are read, with no `object_list`.
  - Most of the reopened design: body 0, the feature names ("Base"), visibility and volumes. `project_save` and
    `project_open` have no expect.
  - The new body's default colour only has to match `^#[0-9A-F]{6}$`.
- cad_canvas:
  - None of the five optional steps is verified. Nothing reads the tab, camera or selection after the refused
    `fit_bed`, the refused `fit_selection` with nothing picked, the refused `layer` 2, or the refused `mouse_gesture`
    at a model point, so "refuses what belongs to Prepare and Preview" is not tested. The refused `project_open`
    without `discard_changes` is not verified either: a silent open would pass; only a dialog left open would be
    caught, by the final `/dialogs` empty.
  - The three PNGs are saved but never compared. Nothing shows that they picture the Design view rather than
    Prepare's canvas.
  - The right-click verbs: only the header item is matched (by regex), not the verbs listed. The camera is read only
    from `view_set`'s own reply.
  - The reopened design's geometry: the part checks only that `bodies/1` exists, not that there is no third body.
- round_trip:
  - The replayed part is compared with the live session, not with known values; the volume is only printed. A
    modelling regression that changes both alike passes.
  - `modeling_origin` itself: the frame and the centre of mass are compared with it as read, not with (125, 125, 0),
    where the Klipper printer's bed puts it.
  - The missed hole's and the refused fillet's error texts. The fillet's edge id comes from the `body_describe` read
    before the first fillet changed the body, and is passed without a `generation`, so the refusal may concern a
    different edge than the comment means.
  - The exported replay carries no `expect`, so nothing checks that the replayed shell again replies `ok` false; only
    the end state is compared. Feature names and parameters are not compared either: only feature types are.
  - "Keeps the sketch open" after the empty commit has no check of its own. It is covered only because the next
    `sketch_draw` would raise.
- slow_build:
  - How long `app_state` or the screenshot takes. "Answers" only means the probe ran and returned. The time
    `app_state` took is printed only on failure. The Busy check that follows bounds it loosely, since the build must
    still be running after both calls.
  - On Windows the two dialog checks are dropped without a skip line, and the probe fires on a busy refusal of
    `design_describe`, so the Busy check repeats a refusal the probe waited for; asked after the probes, it still
    says that the build ran while they were answered.
  - The two screenshots are saved but never compared; "captures it" only compares widths. The thread's geometry
    (designation, volume) is not read.
- examples:
  - No result is compared with anything. The Design table's examples carry only `title`, `calls` and `needs`, so an
    example that builds the wrong geometry passes.
  - Examples with `needs` are skipped and count as passes on every platform. There are 6 today: two of
    `sketch_insert_svg`, `body_compare`, `design_import_step`, `design_import_mesh` and `design_export_step`.
  - A result that is not a dict, or has neither `ok` nor `error`, passes without being examined.

**Strength:** Partial — the replays and round_trip check their results by exact index, count, coordinate or a tight
volume band, but cad_features holds the thread and sweep solids to 2 % bands, cad_canvas leaves its refusals and
screenshots unchecked, slow_build has no time bound, and the examples only run.

## `test_cad_failed_job`
`test_cad_failed_job.py` · Python

**Tests:** That a Design call whose job fails after its reply is left out of `replay_export`. A hole that misses a slow-rebuilding coil replies with a running job. An export made while it runs names it in `left_out_running`. The hole then fails, and the export after it keeps a later rename and leaves the hole out. That export replays to the same features and coil. The sweep runs it with a 4 s reply budget (`ORCA_MCP_REPLY_BUDGET_MS=4000`).

**Starts from:** `start(client)`, then a `design_new` it waits for before it records anything: an app's first Design command builds the Design tab, which outlasts the 4 s budget on a loaded machine, and a build journaled as a job would leave the export waiting at replay for a job the built tab never starts. Each session it records starts with its own `project_new` and `design_new`, and it waits for each set-up call's job before the next. No check depends on the printer: the hole's x 500 is in the plane's frame.

**Leaves:** its project unsaved, and nothing in the folder's settings; the export and the replay's run go to its own temporary folder.

**Decides by:** Exits 1 when any check prints FAIL. It also exits non-zero when a set-up call errors, or when the hole fails inside the budget with an error other than "removed no material" (or does so at 40 turns).
- Running job:
  - "the missed hole replies with its running job": `status` running.
  - "an export while it runs leaves it out and names it": `left_out_running` equals exactly `[{"tool": "solid_hole", "job": <its id>}]`.
  - "the hole then fails as an error": the awaited error contains "removed no material".
- Export after: "the export leaves the failed hole out", "and keeps the rename made after it", "and leaves nothing out" (no `left_out_running` key).
- Replay (each step given a 600 s timeout):
  - "the exported session replays": `passed` true.
  - "the same features, the coil renamed": the type lists are equal and feature 2 is named "Coil".
  - "the same coil": volume within 1e-6 relative of the live one.

**Not checked:**
- The coil's volume is compared only with the live session's, not with a known value.
- The rest of the export (helix, sketch and sweep steps) is not inspected. Leaving out the `app_wait` made during the hole has no check of its own; a wrongly exported one would show only as a replay failure.
- Timing drives the set-up: the coil is sized from a timed 12-turn build and grown up to 40 turns. A machine too fast or too loaded fails the "running" checks rather than passing them. The race is the app's, the hole's job outlasting its reply and the export after it, and the test holds no fixed wait for it: every set-up call's job is followed to its end, and the hole's is read once, at the export (`app_wait {for: "job"}` with `timeout_s` 0).

**Strength:** Strong — the running-job bookkeeping, the failure text and the replayed result are each checked exactly.

## `test_cad_sheet_metal`
`test_cad_sheet_metal.py` · Python

**Tests:** The seven sheet-metal commands, `design_sheet_rule` and `solid_sheet_{base,flange,contour,hem,unfold,refold}`: the body each builds against closed forms, that the rule drives the features after it, that a flat pattern's cut is carried back into the folded part, and each refusal with the design left as it was.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`, `exact_numbers`. Each part makes its own `project_new` and `design_new`. O is `modeling_origin`; every position is written from O. B(a, b) is a sketch on XY with a rectangle from (0, 0) to (a, b), then `solid_sheet_base`. E(y, z) is the edge `body_describe` lists as a line from (0, y, z) to (a, y, z); it is picked by its ends, never by a written id.

**Leaves:** the last part's design unsaved; `sheet.3mf` in the recent projects, in the test's temporary folder.

**Decides by:** Exits 1 when any check fails. "State" is `design_describe` (feature types, body count, `undo_depth`) with `body_mass_properties` (volume, area, centre of mass) and the body's bbox. Volumes and areas within 1e-3, positions within 1e-4. Each command that succeeds raises `undo_depth` by exactly 1.

- Default rule: t 2.5, R = t, K 0.44, hem gap 0.01. The setback of a bend is (R + t)·tan(angle/2), 5 at 90°.
- base: B(100, 60). Volume 15000, area 12800, centre (50, 30, 1.25), bbox (0, 0, 0) to (100, 60, 2.5). With `flip` in a new design: the same volume, bbox z -2.5 to 0.
- flange: B(100, 60), then `solid_sheet_flange {edges: E(0, 2.5), height: 20, angle: 90}`. Volume 18972.6216, area 16057.5497, centre (50, 23.9967, 3.5725), bbox (0, 0, 0) to (100, 60, 20), one body. `undo` gives the base again (15000); `redo` gives 18972.6216.
  - 45°, height 15, new design: volume 18450.7769, area 15629.6370.
  - `flip`, new design, edge E(0, 2.5): volume 18972.6216, bbox z -17.5 to 2.5.
  - Four top edges of a 100 x 60 base in one call, height 25: volume 29666.2336, area 24980.0859, bbox (0, 0, 0) to (100, 60, 25), one body.
  - Refused: `height: 4` on a fresh B(100, 60), `rebuild_failed`, "the flange height must be more than the bend setback"; `angle: 171`, `invalid_argument`. After each: volume 15000, the features and `undo_depth` as before.
- contour: a sketch on XZ, lines (0, 0), (40, 0), (40, 30), (70, 30) (sketch +y is world +Z). `solid_sheet_contour {sketch, width: 50}`: volume 12097.6216, area 10412.0021, bbox (0, 0, 0) to (70, 50, 32.5).
  - Refused: the lines (0, 0), (2, 0), (2, -30): "a contour line is too short for its bends"; the design has the sketch and no body.
- hem: the flange part at height 20, then `solid_sheet_hem {edges: E(0, 20), length: 8}`. Volume 21334.7233, area 17994.4731, bbox top z 22.5 (to 1e-3), centre (50, 21.6988, 5.2641).
  - Refused: `length: 2` on the same flange part, "the hem is too short for its fold"; volume stays 18972.6216.
- rule: new design, `design_sheet_rule {thickness: 1.5, bend_radius: 3, k_factor: 0.33}`: one feature, no body. Then B(80, 50) and two flanges of 20 on E(0, 1.5) and E(50, 1.5) in one call: volume 10053.7167, area 13896.2985, bbox (0, 0, 0) to (80, 50, 20).
  - A rule drives only the features after it: B(100, 60), then a rule of thickness 1 leaves the volume 15000; a second base from a sketch of 100 x 60 after it has volume 6000.
  - `feature_edit` of the rule's `sm_thickness` rebuilds what follows it: new design, rule t 2.5, B(100, 60) = 15000, edit to 3 gives 18000.
  - Refused: `thickness: 0` and `k_factor: 1.5`, each `invalid_argument`; feature list unchanged.
- unfold: the flange part, `solid_sheet_unfold`. A bend becomes a strip of angle·(R + K·t) = 5.654867. Volume 18913.7167, bbox (0, -15.654867, 0) to (100, 60, 2.5), area 16009.2477, one body.
  - Refused: on a fresh B(100, 60), "the body has no bends"; volume 15000.
- refold, nothing cut: after that unfold, `solid_sheet_refold {unfold: <its index>}`: volume 18972.6216, area 16057.5497, bbox (0, 0, 0) to (100, 60, 20).
  - With a cut: B(80, 50), flanges of 20 on E(0, 2.5) and E(50, 2.5), unfold, then a sketch on XY with the rectangle x 35 to 45, y -12 to 10 and `solid_extrude {operation: "cut", end: "through_all"}`, then refold. Volume 15800.3040, area 13610.3262, bbox (0, 0, 0) to (80, 50, 20), centre (40, 25.7743, 5.5311).
  - Refused: `unfold: 0` (a Sketch feature), `invalid_argument`, "needs 'unfold': the index of an Unfold feature"; volume unchanged.
- file: the rule part (10053.7167) is saved as `sheet.3mf`, then `project_new`, `project_open`: the same feature types, volume 10053.7167.

**Not checked:**
- The flat pattern's outline: only its volume, area and bbox.
- Contour `flip`, hem on a flipped flange, corners of flanges at other than 90°.
- Cuts made while flat that do not run along or across a bend.

**Strength:** Strong: every body is held to a closed form, and every command has a refusal with its state read back.

## `test_cad_print_check`
`test_cad_print_check.py` · Python

**Tests:** `body_print_check`: height, footprint, bed contact, overhang area and levels of a body, with an angle and a trial rotation, changing nothing.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`, `exact_numbers`, its own `project_new` and `design_new` per part; O is `modeling_origin`, (125, 125, 0). Part tee: a sketch on XY, a 10 x 10 square centred at sketch (0, 0), extruded 10; a sketch on that body's top face, a 30 x 30 square centred on the stem, extruded 5 joined. Part slant: a sketch on XZ (sketch +y is world +Z) with (-5, 0), (5, 0), (16.917536, 10), (-16.917536, 10), closed, extruded 20; its two side faces lean 50 degrees from vertical.

**Leaves:** the last design unsaved.

**Decides by:** Exits 1 when any check fails. Lengths ± 1e-3, areas ± 0.01 (measured on the display mesh, in floats).
- tee, `overhang_angle: 45` (without one the angle is the preset's, 60 here): `height_mm` 15, `footprint_mm` [30, 30], `bed_contact_mm2` 100, `overhang_mm2` 800, `overhang_pct` 28.5714, `overhang_angle` 45, `solids` 1, one level: z 10, area_mm2 800, min O - 15 and max O + 15 in x and y.
- tee, `overhang_angle: 45`, `rotate: [180, 0, 0]`: height 15, bed contact 900, overhang 0, levels [].
- After both: `design_describe` has the same features, `undo_depth` and `redo_depth` as before them, and `body_mass_properties` volume 5500: the trial rotation moved nothing.
- slant, 45 degrees: bed contact 200, overhang 622.29, pct 32.12. slant, `overhang_angle: 60`: overhang 0, bed contact 200.
- slant, `overhang_angle: 90`: overhang 0.\n- placed, checked at `overhang_angle: 45`: a new design, `solid_extrude {width: 40, height: 20, distance: 5}`, `body_place {body: 0, rotate: {axis: "x", angle: 90}}`: height 20, footprint [40, 5], bed contact 200, overhang 0.\n- Refused, error code `invalid_argument`: `overhang_angle: 91`; `body: 7` ("no body 7"). After them `undo_depth` is unchanged.

**Not checked:** `solids` above 1 and its `disconnected_solids` note (a unit test has them); curved overhangs, whose area depends on the tessellation; levels beyond the sixth.

**Strength:** Strong: planar fixtures, so every figure is a closed form.

## `test_cad_print_notes`
`test_cad_print_notes.py` · Python

**Tests:** the `notes` of `body_print_check`, and `design_show_print_check`: the teardrop note of a bore that lies, none for one that stands; the view command pins and closes, changing nothing.

**Starts from:** `start(client)`, `reset_switches()`, its own `project_new` and `design_new`. A 20 mm cube with a bore of radius 4 along Z, then laid on its side with `body_place {body: 0, rotate: {axis: "x", angle: 90}}`.

**Leaves:** the last design unsaved.

**Decides by:** Exits 1 when any check fails.
- Standing: no note of kind `horizontal_hole`. Lying: exactly one, severity `warning`.
- `design_show_print_check {body: 0}`: `shown` true. `{show: false}`: `shown` false. `{show: "yes"}`: error code `invalid_argument`. `{body: 7}`: error code `precondition`.
- After them `design_describe` has the same features and `undo_depth` as before.

**Not checked:** what the pins and the list look like, and their menus; the other note kinds, which `slic3rutils_tests` holds.

## `test_cad_curve_sweep`
`test_cad_curve_sweep.py` · Python

**Tests:** `construct_curve_3d`, a free 3D polyline used as a sweep path.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`, `exact_numbers`, its own `project_new` and `design_new` per part; O is `modeling_origin`, (125, 125, 0). The curve's points are written from O.

**Leaves:** `curve.3mf` in a temporary folder.

**Decides by:** Exits 1 when any check fails. Volumes ± 1e-2.
- straight: `construct_curve_3d {points: [(0, 0, 0), (0, 0, 30)]}`: one feature of the curve's type, no body, `undo_depth` 1. A sketch on XY with a circle of radius 2 at its (0, 0), `solid_sweep` along the curve: one body, volume 376.9911 (pi 4 30), bbox z 0 to 30, x and y O ± 2 within 0.01 (the display mesh).
- bent: `construct_curve_3d {points: [(0, 0, 0), (0, 0, 30), (20, 0, 50)]}` and the same sweep: one body, volume 732.4 within 5%, bbox reaching x O + 20 and z 50 from z 0.
- undo: one `undo` (history design) takes the sweep away, a second the sketch, a third the curve; `redo` three times brings volume 376.9911 back.
- file: save, `project_new`, open: the same feature types and volume 376.9911.
- Refused on a new design, error code `invalid_argument`: one point; two equal points ("at least two distinct points"); points of two numbers ("[x, y, z]"). Each leaves no feature and `undo_depth` 0.

**Not checked:** `smooth` and `closed` (no closed-form volume).

**Strength:** Partial: the bent path is held to its reach and its volume only roughly.

## `test_cad_named_dimensions`
`test_cad_named_dimensions.py` · Python

**Tests:** `sketch_name_dimension`; the name and bound expression read back by `sketch_list_constraints`; `feature_set_expression` with `field: "dim:<name>"` and `dim:<index>`.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`, `exact_numbers`, `project_new`, `design_new`; a committed XY sketch with a 20 x 10 rectangle at its (0, 0) and a distance `sketch_dimension` of 20 on its first line; extruded 5. I is the index of the distance item in `sketch_list_constraints {sketch: 0}`, picked by its type.

**Leaves:** `dims.3mf` in a temporary folder.

**Decides by:** Exits 1 when any check fails. Volume ± 1e-3.
- `sketch_name_dimension {sketch: 0, index: I, name: "width"}`: reply sketch 0, index I, name "width"; the listed item has `name` "width" and no `expr`; volume 1000; `undo_depth` up 1.
- `design_set_variable {name: "w", expr: "30"}`, `feature_set_expression {feature: 0, field: "dim:width", expr: "w"}`: the item's value 30 and `expr` "w"; volume 1500. `w` to "40": volume 2000. Binding `dim:<I>` to "25": volume 1250.
- `name: ""` removes the name: the item has no `name`, volume stays 1250.
- file: name it "width" again, save, `project_new`, open: name "width", volume 1250.
- Refused with error code `invalid_argument`, each leaving the name "width", volume 1250 and `undo_depth` as before: `name: "12"` ("cannot be only digits"), `name: "a b"` ("letters, digits and _"), `index: 99` ("no dimension 99"), an index of a constraint of the rectangle that is not a dimension, if it lists one ("is not a dimension"), a second dimension of 10 on its second line named "width" ("already on dimension"). `feature_set_expression` with `field: "dim:nope"` is refused ("no dimension named 'nope'").
- edit: the part with both distances, the second named `height` and bound to `h` = 12 (volume 1200); `sketch_edit`, `sketch_split` 0.35 of the way along the top line `sketch_describe` reports, `sketch_finish`: volume 1200, and the one named dimension is `height`, bound to `h`, value 12.
- warnings: a new design with a 20 x 20 x 10 extrude: `design_describe` has no `feature_warnings`; a 10 x 10 sketch away from it extruded with `operation: "join"` is then listed, with a reason.

**Not checked:** angle, radius and diameter dimensions; naming a dimension of the open sketch (committed sketches only).

**Strength:** Strong: the binding is shown to drive geometry, by volume.

## `test_cad_design_ui`
`test_cad_design_ui.py` · Python

**Tests:** the Design tab's Feature tree and cards as a person drives them: a row dragged onto another, a rename left with Esc, rows deleted together, the history bar dragged, and a card verb while another card edits a feature.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`; each scenario `project_new`, `design_new` and its own 10 x 10 sketches 30 apart. Drag, multi-selection and the history bar are the canvas tree's: the scenario switches it on from a row's menu ("Draw the tree on the canvas") and docks it back with "Dock".

**Leaves:** nothing.

**Decides by:** Exits 1 when any check fails.
- drag: the second of two rows dragged onto the first: the names are swapped, `undo_depth` up 1.
- rename: F2, a key, Esc: the field is closed, the name and `undo_depth` as before.
- delete: two of three rows selected (Ctrl) and deleted from the right-click menu of one of them: the third remains, `undo_depth` up 1; one `undo` brings all three back.
- history bar: dragged above the second row: `rollback_index` 0, `undo_depth` up 1; `undo`: -1.
- verb: a sketch extruded 10, the Extrude row's Edit, Shift+K, Confirm: the features are Sketch, Extrude, Shell and the volume is smaller.

**Not checked:** drag refused by a dependency; Esc in the command box.

**Strength:** Strong: history and volume are read back from the design.

## `test_cad_rollback`
`test_cad_rollback.py` · Python

**Tests:** `feature_rollback`, the history bar: features after it are not built, all stay listed, it is one undo step and it survives a save.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`, `exact_numbers`, `project_new`, `design_new`; features 0 sketch (a 20 x 20 rectangle centred at sketch (0, 0) on XY), 1 extrude 10, 2 `solid_hole` of diameter 5, through, at the middle of the plate.

**Leaves:** `rollback.3mf` in a temporary folder.

**Decides by:** Exits 1 when any check fails. Volume ± 1e-3. `design_describe` reports the bar as `rollback_index`.
- Fixture: volume 3803.6505 (4000 - pi 6.25 10), `rollback_index` -1.
- `feature: 1`: reply rollback_index 1, changed true; volume 4000, `design_describe` lists 3 features, `undo_depth` up 1. Again `feature: 1`: changed false, `undo_depth` unchanged. `feature: 0`: no body, 3 features.
- `undo` (history design) puts the bar back at 1 (volume 4000), another at -1 (3803.6505); `redo` twice goes to 1 and to 0. `feature: -1`: 3803.6505. `feature: 2`, the last feature: `rollback_index` -1.
- file: `feature: 1`, save, `project_new`, open: volume 4000, 3 features, `rollback_index` 1; `feature: -1`: 3803.6505.
- Refused with error code `invalid_argument`: `feature: 3` ("feature out of range"), `feature: -2` (refused by the schema's minimum, any words); volume, features and `undo_depth` as before.

- rebuild fails: bar at 1, a 16 x 16 sketch cut 10 through the plate (the features are added at the bar), bar at 1 and `undo`: `feature: -1` is refused (`invalid_argument`, "hole removed no material"); bar, volume, `undo_depth` and `redo_depth` as before.

**Not checked:** a rebuild that fails part way for another reason than a feature with nothing left to work on.

**Strength:** Strong.

## `test_cad_edit_in_place`
`test_cad_edit_in_place.py` · Python

**Tests:** `feature_edit` on a dimension of a sketch drawn from entities (`dim:<index>`, `dim:<name>`), the `recomputed`, `restored`, `body_changes` and `warnings` of the replies of `feature_edit`, `feature_set_expression` and `design_set_variable`, the `recreate` warning of the create commands, the `discard_changes` of `feature_delete` and `design_new` for a delete that wipes the design, and the `undo_row` warning of `undo` for the third undo of the Design history in a row, which still runs. `warnings` are objects, `{code, ...}`, as a create's are: `recreate`, `undo_row`, `feature_warning`.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`, `exact_numbers`, `project_new`, `design_new`; features 0 sketch (a 40 x 20 rectangle at (0, 0) on XY), 1 extrude 10, 2 sketch (a circle at (20, 10) with a diameter dimension of 6), 3 `solid_extrude` as a cut of 10, 4 `solid_fillet` of radius 2 on the four upright corner edges. Volume V(D) = 8000 - 10 pi D^2 / 4 - 40 * 2^2 * (1 - pi / 4), the closed form.

**Leaves:** the last design unsaved.

**Decides by:** Exits 1 when any check fails. Volumes to 1e-6 of their value.
- `design_describe` lists `editable: ["dim:I"]` on feature 2 and none on feature 0.
- `feature_describe {feature: 2}`: `editable` is `["dim:I"]`, I the diameter's index in `sketch_list_constraints`; its param is 6. `feature_edit {feature: 2, fields: {"dim:I": 8}}`: `changed` `{"dim:I": [6, 8]}`, `recomputed` and `restored` at least 1, one `body_changes` item for body 0 with volume [V(6), V(8)]; still five features, `undo_depth` up 1, volume V(8); one `undo` gives V(6). After `sketch_name_dimension` "hole_d", `fields {"dim:hole_d": 10}` gives V(10).
- Refused with error code `invalid_argument`, features, `undo_depth` and volume as before: a diameter of 0 ("must be between"), `dim:9` ("is not an editable field"), `dim:0` on the plate's sketch ("no field feature_edit can change"), the diameter bound to the variable `hole_d` ("driven by the expression 'hole_d'"). Then `design_set_variable {name: "hole_d", expr: "8"}` replies `body_changes` with volume [V(6), V(8)] and `recomputed` at least 1; volume V(8).
- `solid_hole` at (10, 10) of diameter 5 and again of 8 on XY: the second reply has one warning, code `recreate`, `of_feature` the first hole, `use` naming `feature_edit`; the first has none. A hole at (30, 10): no warning. All three holes exist (a warning refuses nothing). A circle sketch about (20, 10) finished: one warning naming feature 2; one about (5, 5): none.
- On a new design with a sketch and two extrudes of it: `feature_delete {feature: 0}` is refused ("to change a value use feature_edit", and says discard_changes), as is `design_new` without `discard_changes` ("use feature_edit"), each leaving the features, `undo_depth` and volume as they were. `feature_delete` of the last extrude: `removed` 1. With `discard_changes: true` the sketch goes with its extrude: `removed` 2.
- On the five-feature part, two `undo` (history design) go through with no `warnings` in their `result`; the third and the fourth each have one warning, code `undo_row`, `steps` 3 and 4, `use` naming `feature_edit` and "redo 3 times" ("redo 4 times"), and both take their step (`undo_depth` falls by one each). Four `redo` give the part back. After the redos, and after a new `solid_hole`, two `undo` go through with no warning again; so does one after the user's own Ctrl+Z in the canvas. On a new design three `undo` each say "Nothing to undo" (`precondition`).
- On a new design, `solid_extrude` of width 30, height 20, distance 10 twice: the second reply has one warning, code `recreate`, `of_feature` the first extrude (its sketch is another, the box joins the first).

**Not checked:** a warning that a face or edge reference may point elsewhere (the kernel raises it only when a reference cannot be followed; the C++ test gives `cad_edit_effect` one); an angle or radius dimension edited in place; a delete of a sketch and its extrude, two of two features, which is no wipe and passes (upstream's own example); the row of undos over the open sketch's own history, which has no guard; Ctrl+Z, Edit > Undo and the Undo buttons driven by `keyboard_press` or `widget_click`, which count as the user's.

**Strength:** Strong for the edit (closed form); the recreate warning is a hint and its false positives are only probed with a hole and a circle sketch elsewhere.

## `test_cad_sketch_split`
`test_cad_sketch_split.py` · Python

**Tests:** `sketch_split`, a Split click in the open sketch: a line and an arc cut in two, the halves joined, a refused pick leaving the sketch as it was.

**Starts from:** `start(client)` on the Generic Klipper Printer, `reset_switches()`, `exact_numbers`, `project_new`, `design_new`, `sketch_create` on XY; a line from (-10, 0) to (10, 0) held horizontal with `sketch_constrain`, and an arc about (0, 30), radius 5, from 0 to 180 degrees.

**Leaves:** nothing.

**Decides by:** Exits 1 when any check fails. Points to 1e-6.
- `at: [4, 0]`: reply `entity` 0, `second` 2, two geometries; `sketch_describe` lists 3 entities, entity 0 from (-10, 0) to (4, 0) and entity 2 from (4, 0) to (10, 0); `sketch_list_constraints` holds one coincident between them and a horizontal on each.
- `at: [0, 35]` on the arc: `entity` 1, the first half ends at (0, 35) and the second starts there.
- Refused, error code `invalid_argument` unless noted, entities and constraints as before: a point away from every entity ("no sketch entity within"), `at` on an end of the line ("at an end of"), `tolerance: 0`, `at` that is not [x, y]; with no sketch open (asked first), `precondition`.

**Not checked:** a split of a spline or an ellipse (refused as "split works on lines and arcs", only by the C++ test); constraints other than coincident and horizontal following a piece (C++ test).

**Strength:** Strong for the geometry.

## `test_cad_grid_snap`
`test_cad_grid_snap.py` · Python

**Tests:** `sketch_set_grid_snap`: with the snap on, a click that lands off the grid is placed on it; with it off, as clicked.

**Starts from:** `cad_gui`'s `start()`, then a sketch on XY opened through the UI with the Point tool armed (`enter_sketch("p")`).

**Leaves:** nothing.

**Decides by:** Exits 1 when any check fails. Points to 1e-6.
- `enabled: true, step: 5`: reply `grid_snap` true, `step` 5, `changed` true; again the same call: `changed` false. `enabled: false` without `step`: `step` still 5, `grid_snap` false.
- Snap on at step 5: points clicked at (12.2, 7.9) and (31.1, 18.6) (`click_mm`) read back from `sketch_describe` at (10, 10) and (30, 20). Snap off: a third point clicked at (-17.3, -12.4) reads back within 0.6 of the click and not on the grid.
- Refused with `invalid_argument`: no `enabled`, `enabled: "yes"`, `step: 0`, `step: -1`; the snap and step as before.

**Not checked:** Shift bypassing the snap (the held key is not sent by the UI tools); a snap to an endpoint beating the grid.

**Strength:** Strong for the placement; the clicks go through the real canvas.

## `test_cad_dimension_views`
`test_cad_dimension_views.py` · Python

**Tests:** `design_show_dimensions`, the body's dimensions drawn over the viewport, and `sketch_show_dimension_names`, a sketch's dimensions labelled by name.

**Starts from:** `cad_gui`'s `start()`. The body dimensions use a new design with `solid_extrude {width: 20, height: 20, distance: 10}`; the names use another new design with a sketch on XY of one line from (0, 0) to (20, 0), `sketch_dimension` distance 20 on it, finished.

**Leaves:** nothing.

**Decides by:** Exits 1 when any check fails.
- `design_show_dimensions {show: true}` with the plate: `shown` true, `changed` true, `quotes` at least 3 (the overall X, Y and Z sizes); the Design view's screenshot differs from the one taken before, and `{show: false}` brings the view back to the first screenshot's pixels. A repeat of `{show: true}`: `changed` false. `undo_depth` of `design_describe` unchanged by all of it.
- With no body (`design_new`): `{show: true}` is refused, code `precondition`; `{show: false}` succeeds with `quotes` 0. `{show: 1}` is refused, `invalid_argument`.
- `sketch_name_dimension` names the committed sketch's dimension "width"; `sketch_edit` opens it; `sketch_show_dimension_names {show: true}`: `shown` true, `labelled` 1, and the sketch view's screenshot differs from the one with `{show: false}` (`labelled` 1 still, `changed` true).

**Not checked:** which text the label shows (read from pixels only as "differs"); an expression-bound dimension (the C++ test sets labels directly); the click on a quote to edit its feature (not part of this command).

**Strength:** Weak for the drawing (a screenshot differs, nothing reads the text); strong for the replies and the undo depth.

## `test_cad_commands`
`test_cad_commands.py` · Python

**Tests:** What the Design commands' arguments do when the Design panel handles them in the running app:
operation words, suppress and align conflicts; the open sketch's commands; re-editing a committed sketch with
`sketch_edit` (replace, cancel, refusals, a failed replace and its replay); projection, text and SVG art;
`feature_edit` refs and picks made again in an edit card; `view_set`'s Design options; `design_select` and the
menu items that act on a selection; `design_confirm_tool` and `design_cancel_tool` over cards, sketches, the Text dialog and a
plane pick; `body_place`; `design_commit_to_plate`'s `replace`, which deletes as Prepare's Delete does; the
Boolean card; Speed Dial picks and their replay. One rung also checks that six
drawing tools chosen from the right-click menu agree with `sketch_draw`.

**Starts from:** `CadGui.start()`: an English UI, then `start(client)`, the Design view's switches as a new data
folder has them (`reset_switches()`), the window widened when the sketch ribbon overflows it, and an empty design in
`reset_view()`'s camera. What follows the bed is read, not written out: `modeling_origin`, for the XY frame and the
cameras that look at it, and where Commit to Plate places an object, which place compares only between two parts of
one object. The rungs that read the Origin switch set it first: off for the plane refusals, on for the plane pick.
replace starts a new project of its own (`project_new {discard_changes: true}`), so the objects it counts are its own,
and sketch_edit_failed_replace and action_pick_replay each replay their exported session into one. A new project shows
Prepare, so each then shows the Design tab again in `reset_view()`'s camera (`CadGui.show_design()`): replace to press
New Design on the tab's ribbon, and the two replays to start where their live session ran: a Design tab action, such
as the pick action_pick_replay replays, runs only on that tab. confirm_refused_add presses Commit to Plate by its
label in assembly mode, the mode the folder keeps while no one picks another from the button's list. A Speed Dial pick names its action with its source, OrcaSlicer, so an action
of the same title that a plugin left in the folder adds is not taken. The dial closes when another window takes the
focus, as it does for a person, and on a desktop the sweep's apps share, another test's app opening a dialog or
starting takes it: `checks.dial_pick()` then opens the dial again and picks again, until the pick is taken or 90 s
pass.

**Leaves:**
- its last project unsaved: the objects place commits to the plate go with the new project action_pick_replay
  replays into;
- the Speed Dial's run counts of Polar array and Trim, which put them in its Recent list;
- the Text dialog's last font and height, as text_dialog's OK stores the ones the dialog opened with;
- the Design view's switches as `CadGui.start()` set them: design_view, select and cancel_plane_pick put back each
  one they change at the rung's end, and after a rung that raised midway `recover()` sets them again.

The SVG, the exported replays and the screenshots go to its own temporary folder. A rerun on the same data folder
meets only these: the run counts order the Speed Dial's list, and a pick finds its action by label in any order.

**Decides by:** Exits 1 when any check prints FAIL or a rung raises. `cad_gui.run()` records a raise as a FAIL
named after the rung, runs `recover()` and goes on to the next rung.
- Harness (`cad_gui.py`), part of the verdict: helpers raise, failing the rung, when `reset_switches` reads a switch
  back otherwise, `design_new` leaves features, `reset_view` leaves the camera more than 1e-3 off the zoom and
  target it asked for, no click along the XY plane's diagonal opens a sketch, `calibrate` probes land more than 0.5
  px off their clicks or add constraints, `cancel`/`confirm` leave a sketch open, `value` finds no field taking the
  keyboard, or a menu choice's `ran` is not the path asked for. The test's own `settled` (60 s) and `rename_selected` (no
  row editor) raise the same way, and so does `CadGui.keep_as_drawn()` (8 Esc presses). Each wait polls its state every 0.05 s for
  up to 30 s. The Speed Dial picks go through `checks.dial_pick()`, which waits up to 30 s for the dial to show
  before it searches and clicks. Whether a click opened a sketch or a value field is read once, after `app_wait
  {for: "idle"}` answers (`CadGui.settle()`, `opened_field()`), since the app answers it after the work the click
  queued: `CadGui.keep_as_drawn()` presses Esc only on a field that is open then.
- words: `operation` in the reply and in `feature_describe` equals the word given (`cut`, `join`); volumes from
  `body_mass_properties` are 3500, 5000 and 1000 mm³ to 1e-3; `feature_suppress` and `feature_describe` say
  suppressed and the bodies drop to 0; `align_conflicts` holds exactly the second align; `sketch_extend`,
  `sketch_pattern`, `sketch_transform` and `sketch_dimension` results are read by coordinate to 1e-6; two refusals
  by their text.
- shapes_match_tools, six shapes, each standing for one way a tool builds its shape: the polyline (lines that are no
  shape of their own, one undo step per line), the corner rectangle (a grouped shape on the axes, one undo step), the
  oblique rectangle (right angles at a slant), the tangent arc (tangency to a line already drawn), the slot (equal
  ends and tangencies at a slant) and the square (a polygon's equal sides). For each, the tool adds exactly `adds`
  entities and one Ctrl+Z leaves `left`; a second sketch drawn with `sketch_draw` from the first one's geometry
  equals it in entities (1e-6, angles modulo a turn), `closed_loops`, constraint count, sorted
  `sketch_list_constraints` types and `dof`, before and after one undo. The corner rectangle's and the slot's menu
  items are checked to arm their tools (`ARMS`). The other four's are not: test_cad_context_menu's `arm()` checks
  what each of them arms, chosen from the same offer on empty space, where the menu runs the verb's action from the
  Design table (`DesignPanel::show_offer_menu`) as it does here.
- sketch_edit rungs: the reply (`replaced`, `sketch_index`, 4 entities, plane XY); volume 1000 → 4000 → 1000
  through the edit and one undo; undo depth +1; `state()` (feature types and names, undo depth, volume) unchanged
  after a cancel, a failed replace and an emptied sketch; refusal texts (`out of range`, `is not a sketch`,
  `not drawn from entities`, `Project`, `a sketch is already open`); the failed `sketch_finish` reply (`ok` and
  `replaced` false, the index, a reason); the next sketch is appended. The failed replace's export holds one
  `sketch_edit` and three `sketch_finish` steps, `replay_run` passes and ends with the live run's feature types.
  failed_leave, for `sketch_text {}` and K: status line text, no modeless dialog, no sketch, no card, `state()`
  unchanged, the sketch still 20 x 10.
- project_model, text, svg_art, text_edit, scale_artwork: Project feature index, type, `scope` and an XY `frame`;
  in a sketch, 4 construction lines, `first_index` 5, then 9 entities of which 8 construction; Text
  `text_string`, `text_height` and `regions` (4, then 2 after `feature_edit`); SVG art `regions` 1 of area 100
  (1e-3), `import_offset` [5, 5], and 4 lines of 20 at scale 2; refusals by text with no feature, undo step or
  `design_describe` error added; Scale artwork and Edit: undo depth +1 on Confirm, +0 on Cancel; `nothing_open`
  (no modal or modeless dialog, no sketch).
- Edit cards: `feature_edit refs` sets the Fillet's `refs.edges` to the id `body_describe {before}` gave, in one
  undo step, refuses stale ids with `stale_ids`, and undo restores it. The repick rungs click on the canvas through
  the calibrated map, an edge 1 mm in on the top face it bounds, since seen from above the edge is the block's
  outline and a click on the line, rounded to a whole pixel, can land just outside the block. They require the
  exact edge or face id (`plane_face`, `plane_face_body`), the Hole's plane normal and origin to 1e-6 and
  `hole_x`/`hole_y` 0; clicks on a hidden body leave `selection` `none`.
  surface_revolve_flip: the Flip toggle reads `checked` and the one SurfaceRevolve has `flip` true and the sketch's
  only centerline as its `revolve_axis_entity`.
- design_view: the `design` block of `view_set`'s reply (section `on`/`z`/`keep` exactly, `z` at the body's
  middle to 1e-6, each of four switches true then false); refusal texts; the section stays off after refused
  calls; `sketch_normal` looks along the XZ normal (cosine ≥ 0.999).
- select, select_loops: `selection.id` for each kind (`body_solid`, `face_planar`, `edge_str`, `vertex`, `sk_loop`,
  `none`); vertex point to 1e-6; renames through the row editor show in `design_describe`; `feature_delete` and
  its undo; `busy` texts for `feature_edit {}` and `sketch_constrain_selected`; refusals carrying `design_busy` or
  `stale_ids` with the selection kept; `applies` true for `solid_fillet`, `solid_delete_face` and `design_zoom_to_selection`; after
  `design_zoom_to_selection` the camera's `look_at` is loop 1's centre (1e-3); three canvas screenshots (face, edge,
  vertex selected) differ from the nothing-selected one and from each other.
- confirm and cancel: `was` (`card`, `sketch`, `plane_pick`, `text`, `insert`), no `ok` where it took, `feature`
  index, `open`;
  refusal texts; feature and body counts; undo and redo depth unchanged after a refused or failed add; the card
  still open with its pick and the status line's reason; `object_list` count and `app_state.tab` unchanged by
  Commit to Plate.
- place: placement translation to 1e-6 and `moved` flags; Commit to Plate's part offset grows by 10 (1e-3);
  rotate keeps the centre and swaps 20 and 30; laying a face on the bed gives lowest z 0 and height 20 (1e-4);
  reset gives null; refused in a sketch; a vertex's `placed_point` is the placement applied to its point; a
  placement follows its body through renumbering and undo.
- replace, on its new project and a design of two bodies, the box and block place has. "Selected" is read twice,
  neither read changing the view: on the canvas shown, `app_state.selection.objects`, and in the Objects list,
  the rows `widget_list` notes as selected (the list is shown by turning the sidebar's Process switch to Objects):
  - a plain `bodies` commit replies objects at indices 0 and 1, named "Design Body 1" and "Design Body 2", and
    `replaced` empty; `object_list` reads exactly those two; the canvas selects `[1]`, the last body's object, and
    the list's selected row is `object 1`;
  - the Cut gizmo cuts object 0 at z 5 with one connector on its top, as test_menu_items_refusals' cut does (a cut
    with no connector keeps no cut information, so its pieces are no parts of a cut), and leaves 3 objects, "Design
    Body 2" at 0 and the two pieces; a `bodies` commit whose `replace` names "Design Body 2" and the upper piece,
    `[0, 1]`, is refused with code `cut_object`, its text naming object 1 by index and name ("Object 1 (<name>)")
    and not object 0; `object_list` still reads the same 3 objects by id, and one `undo {history: "project"}` takes
    back the cut, so `object_list` reads "Design Body 1" and "Design Body 2" at 0 and 1 by the ids they had before
    it: the refused call added no undo step;
  - a `bodies` commit whose `replace_ids` names both replies `replaced` with both, at 0 and 1, and objects at 0 and
    1; `object_list` reads exactly those two, by the reply's `object_id`s, none of them an old one; the canvas
    selects `[1]` and the list's row is `object 1`; one `undo {history: "project"}` gives back the two old objects
    by id, and no new one;
  - an `assembly` commit with `replace: [0]` replies one object, "Design Assembly", 2 parts, at index 1, and
    `replaced` `[{index: 0, name: "Design Body 1"}]`; `object_list` reads "Design Body 2" at 0 and "Design
    Assembly" at 1; the canvas selects `[1]` and the list's row is `object 1`, the row a one-object delete moves to
    the plate and Prepare's reload sets back; one `undo {history: "project"}` takes it back;
  - on the assemble view (`view_set {canvas: "assemble"}`, the calls made there, not from the Design tab): an
    `assembly` commit with `replace: [0]` replies "Design Assembly" at index 1 and leaves the assemble view shown
    (`widget_list` lists its "Assembly Return" window); a plain `assembly` commit after it (the assemble view
    refuses an undo) leaves the view shown, nothing selected on the canvas, `[]`, and the list's row `plate 0`, as
    the view's scene is not reloaded with new objects; the replacing commit's three readings equal the plain one's.
- boolean_opens, action_pick: `interactive` and `tool` `solid_boolean`, the card open, its confirm adds a join or a cut and
  leaves one body, the direct cut leaves 3640 mm³ (1e-3); Speed Dial picks arm `array_polar` and `trim`; the
  exported `action_run` step carries `orca_command:sk_array_polar:orca` and `{"type": "circular"}`, and its replay
  passes and arms the tool again.

**Not checked:**
- shapes_match_tools: the geometry comparison is self-referential. The `sketch_draw` arguments are computed from
  the entities the tool drew, so equal geometry only shows that `sketch_draw` reproduces them. Whether the tool
  put its shape where it was clicked (a wrong radius, a corner off its click) is never compared. Only the armed
  tool, entity counts, undo grouping, inferred constraint kinds and DoF are independent of the tool's output.
- shapes_match_tools draws six of the drawing tools. What the other six draw is graded elsewhere: the centre and
  rounded rectangles, the 2-point and 3-point circles and the arc slot by test_cad_context_menu (no_shortcut,
  curves), the 3-point arc by test_cad_sketching (arc). That `sketch_draw` gives those six shapes the constraints and
  degrees of freedom their tools give them is not compared.
- select, "the canvas draws the {face, edge, vertex} selected" and "each drawn apart": the screenshots are
  compared only with each other, as "the upper three quarters differ". No baseline, so any repaint difference
  passes, and what the highlight looks like is not checked.
- design_view: the switches and the section are read back from the panel's own flags in `view_set`'s reply;
  nothing checks that the canvas draws the planes, axes, origin, bed or the cut.
- scale_artwork, and the Insert placement in confirm_refused_add: Scale artwork and Edit are confirmed or
  cancelled with no change made, and only the undo depth is read, so scaling the art is never exercised.
- Loose matchers where the value is known: "select: {what} is refused" and "select: a plane is refused while the
  planes are hidden …" accept any error; "place: design_describe reads the Commit button's mode" accepts either
  `assembly` or `bodies`; "place_select: fit_selection centres inside the placed body" accepts any point in its
  box; "text: the text extrudes into a body" needs only one body or more.
- The two replays (sketch_edit_failed_replace, action_pick_replay) are compared by feature types, or the armed
  tool, not by names, sketch content or geometry.
- project_model with no sketch open: the projected edges are not read, only the feature, `scope` and `frame`.
- action_pick: the Speed Dial click's own reply, and that the dial closes after the pick, are not checked.
- replace: `nothing_deleted`, the failure after the commit, since no input reaches it once the cut refusal has
  passed: the object list neither refuses nor asks about a whole object that is no part of a cut. Nor that a
  running UI job is cancelled before the deletion, nor `replace`'s refusal while a gizmo is open. Nor a commit made
  after the Design tab was shown, which comes back on Prepare's 3D view whichever view Prepare showed (selecting
  the Prepare tab shows it), a plain commit as a replacing one.

**Strength:** Partial — most rungs check exact ids, volumes, indices and undo depths, but the shapes rung's geometry
oracle is the tools' own output, the selection drawing is checked only as "differs", the Design view switches
only as panel flags, and Scale artwork never scales.

## `test_cad_sketching`
`test_cad_sketching.py` · Python

**Tests:** Drawing in an open sketch the way a person does, with clicks on the canvas and exact values typed into
the canvas's value field with no click into it: each keyed tool's primitive, a profile with two voids, the edit
operations (fillet, chamfer, offset, mirror, mirror of arcs, trim, extend) driven by picks and on-canvas value
labels, a dimension, every constraint button pressed on shapes drawn for it in one sketch, which is committed and
opened again once and each relation read back from, selecting and deleting a constraint by its badge, undo inside a
sketch and across its commit, save and open through the File menu, and drawing over a sketch of 1204 entities
loaded while a tool is armed.

**Starts from:** a newly started app (`"launch": "fresh"`), then `CadGui.start(first_showing=True)`: an English UI;
the check of the Design tab's first showing, made before anything builds the tab, since the `design_cancel_tool` of
`start(client)` would build it unshown and the check is of the tab a person's first click on it builds; then
`start(client)`, the Design view's switches as a new data folder has them (`reset_switches()`), the window widened
when the sketch ribbon overflows it, and an empty design in `reset_view()`'s camera. Clicks go through a map
measured on the open sketch, so neither the window's size nor the bed fixes a pixel; the bed sizes only the XY
plane's square that opening a sketch walks out to. relations draws in a grid of 350 x 225 mm about the sketch's
origin, which must lie in the middle 60% of the canvas each way, clear of its panels, and raises when it does not:
at `reset_view()`'s zoom a canvas of about 940 x 600 click pixels, which the canvas of the baseline's 1600 x 900
window holds (1142 x 742 when measured). roundtrip saves and opens `roundtrip.3mf` in a folder it makes in its own
temporary folder, with a rule answering each file picker, so no folder the data folder remembers is used.

**Leaves:** its last project unsaved; roundtrip's `roundtrip.3mf` in the recent projects and
its folder as the last export folder (`last_export_path`), both pointing at a folder the rung deletes at its end. A
rerun on the same data folder saves under a new folder and reads neither.

**Decides by:** Exits 1 when any check prints FAIL or a rung raises (`cad_gui.run()` records the raise as a FAIL
named after the rung).
- Harness (`cad_gui.py`), part of the verdict: the `start()` check "the Design tab's first showing lays out its
  canvas as a later one does"; `reset_switches` raises when it reads a switch back otherwise; opening a sketch
  raises when no click along the XY plane's diagonal opens one, each click's outcome read once after `app_wait
  {for: "idle"}` answers; `calibrate` raises when probes land more than 0.5 px off; `value()` raises when no field
  opens or none takes the keyboard; `cancel`, `confirm` and `reopen` raise when the sketch does not close or open.
  The test's own `escape_field`, `escape_to_select` and `accept_shown_value` raise when a field does not open or close
  or a tool stays armed, and `pick()` adds one check per set of picks ("<rung>: both picks landed on an entity"),
  read from the Constrain status line's "N picked", which must count 1, 2 (3) after a click on empty space has
  dropped the picks the last button left. Each wait polls its state every 0.05 s for up to 30 s.
- Tools: each shape is drawn away from every value typed into it, so a field the digits never reach commits the
  size as drawn and fails the read-back. Its fields open on 104.5 and 64.7 for the rectangle, 56.8 and 15.3° for
  the line, radius 49.8 and 106° for the arc, 50.4, 23.9 and 9.2° for the slot, side 34.9 for the polygon, 39.8 and
  14.9 for the ellipse and radius 29.9 for the circle, set by the clicks to within a pixel. Read back: rect sides
  [80, 80, 120, 120] with 120 its extent along x and 80 along y (1e-9), area 9600 (1e-6), sides axis-aligned; circle
  radius 25 and area 625π; line 50 long at 30° (1e-9 deg); arc radius 40, sweep 90° (1e-7 deg), chord 40√2; slot
  flanks at the typed angle 0 (1e-9), end radii 10, flanks 60, area; polygon sides 30 (1e-9) and a regular
  polygon's area; ellipse semi-axes 50 and 20 (1e-6) and area 1000π (2e-2 mm²); point and circle centre within
  0.6 mm of the click; one spline.
- voids: the eight sides, three closed loops, buildable with no open ends, the outer loop owns exactly the other
  two and they own none, areas and net material to 1e-6.
- Edit operations: fillet one arc of r 8, area, its centre r from both legs (1e-9); chamfer five sides, a side of
  10√2, legs 70 and 110 (1e-9), area; offset radii 25 and 20 with the inner a hole; mirror six lines, area, every
  vertex reflected about the drawn axis (1e-9); mirror_arcs one copy per entity, sources unchanged, copies
  reflected (1e-6), no reflex cap; trim and extend lengths and the new end on the crossing (1e-9); dimension a side
  of 90, DoF down, solved.
- relations: each button's shapes are drawn in a cell of their own, in a grid of 70 x 45 mm cells with the middle
  one empty, all before any button is pressed. Parallel is pressed in the open sketch on two lines picked with a
  click and a Ctrl+click (the selection is exactly those two); the others in Constrain mode on the committed sketch.
  Each relation checks first that its shapes start away from it, then that it holds once pressed, to 1e-6 unless
  given: equal length (1e-9), 90° (1e-6 deg), parallel twice, plumb, concentric with the radii untouched,
  tangent, midpoint, symmetric about a drawn line and level, about x = 0 and y = 0 (1e-9) with the other coordinate
  untouched, radius 10 with the centre unmoved, diameter 24 giving r 12, fix with the anchor unmoved (1e-9) and a
  gap of 35 after it, vertical gap 30, horizontal gap accepted with no move under 5e-3 then typed 20, equal radius
  by the Equal length and the Equal radius buttons (1e-9), collinear, coincident, with guards that nothing
  collapsed. Horizontal on a lone point moves nothing (1e-9). Angle on two circles says on the status line "Angle
  applies between two lines", and once it has, no value field is open. After Confirm and opening the sketch again
  from its row (its entities those Constrain mode left, by type and order): every relation holds again as it did
  (perpendicular exactly 90° to 1e-9, the rectangle a square to 1e-9); `sketch_list_constraints` holds exactly one
  constraint of the button's type on the relation's entities, with the typed value for radius 10, diameter 24 and
  the gaps 35, 30 and 20; the point under Horizontal carries only its Coincident and the circles under Angle only
  their Equal radius; and the sketch solves with 73 degrees of freedom, the sum of the cells' (`DOF`: what each
  cell's shapes have, less what the constraints inferred while drawing and the buttons' take).
  Angles are read as atan2 of the two directions' cross and dot products, which is exact at 0, 90 and 180°; acos of
  the cosine reads nothing finer than about 1e-6° near 0 and 180°. The tolerances on the solved relations are what
  the solver promises: libslvs stops when every equation is within its `CONVERGE_TOLERANCE`, `LENGTH_EPS / 1e2` =
  1e-8 (libslvs `system.cpp:20`, `LENGTH_EPS` in `solvespace.h:127`, the SolveSpaceLib commit `deps/SLVS/SLVS.cmake`
  fetches), and the Design tab keeps a solve's geometry only when it converged (`SketchSolver.cpp:449`, `:486`). A
  Parallel's equation in the sketch's plane is the cross product of the two lines' directions in mm²
  (`constrainteq.cpp`, `Type::PARALLEL`), so both parallel relations are held to |a × b| ≤ 1e-8 mm², which for their
  lines of about 35 and 22 mm is an angle of about 7.5e-10°. A Perpendicular's is the direction cosine, so its bound
  is an angle of 1e-8 rad, 5.7e-7°, whatever the lengths: the 90° Constrain mode leaves is held to 1e-6°, and the
  reopened sketch's to 1e-9°, tighter than the bound, which it meets because it is solved again from geometry
  already that close and Newton's step from there lands far inside the tolerance.
- badge: a click selects the side's Horizontal (`selected_constraint`) and deletes nothing; a double-click keeps
  only it selected; Delete removes exactly that one.
- undo, feature_undo: 3 → 2 → 1 entities with survivors moved under 1e-8; a feature deleted from its row comes back
  with Ctrl+Z as the same 120 x 80 rectangle and goes again with Ctrl+Y.
- roundtrip: the file is written, one feature, every entity identical to 12 decimals, three loops, the holes, outer
  area 9600 (1e-9).
- scale: all 1204 entities, 301 loops, the plate's area and 300 holes of side² (1e-9); the drawn line takes its
  typed length and angle 0 (1e-9) as the only entity added, and no existing entity moved (exact).

**Not checked:**
- voids and feature_undo compare sorted side lengths, so typing their Width and Height the other way round passes;
  rect reads its sides along their axes. ellipse: its rotation is not read.
- polygon: the side count is not pinned ("at least 3"), and its typed angle 0, 2° from the angle drawn, is not read
  back; spline: only that one spline exists, not its four control points or its shape.
- The tools' prefills are not read: that each differs from the value typed rests on where the clicks draw the
  shape.
- relations: a constraint is matched by its type and the entities it names, not by which of their points it binds,
  and the horizontal gap the shown value set is not matched by its value. A button that moves another cell's shapes
  is caught only where that cell's own checks see it. The degrees of freedom are summed over the sketch, so a
  constraint lost in one cell and one too many in another cancel there; the lost one's own read-back still fails.
- scale: the bulk add and the gesture are timed but the times are only printed; no limit is checked.
- In an app that has built the Design tab before, as when the test runs after another in one app outside the sweep,
  the `start()` check compares two later showings.
- The perpendicular after the round trip is held tighter than the solver promises; a solve that stops just inside
  its tolerance there would fail it.

**Strength:** Strong — typed values and constraint results are graded exactly against numbers the test chose, and
every relation is read back from the reopened sketch as geometry and as its stored constraint; a few tools are
loosely pinned.

## `test_cad_context_menu`
`test_cad_context_menu.py` · Python

**Tests:** The sketch's right-click offer: its header names what was clicked and it lists exactly the label paths
the Design table gives for five selections, greying exactly the rows with nothing to offer; a right-click with a
line's first point down abandons the point and opens nothing. Every sketch verb with no key is run from the menu
and its result graded: the rectangles, polyline, circles, arcs, arc slot, elliptical arc, polygons, inscribed and
circumscribed, move, rotate, scale, array and polar array through their gizmo labels, Text through the Text
dialog, and an SVG import through the file picker. Also that the value fields a drawing opens take digits typed
with no click into them: the rounded rectangle's width, height and corner radius, and a rectangle's width field
opened again in Select by a click on its label, which lies over a constraint badge.

**Starts from:** `CadGui.start()`, as for `test_cad_commands`. The rounded rectangle's and the
label rung's clicks lie in the region the map is measured on at the baseline's 1600 x 900 window, and raise when one
does not. art types its text and no height or face, so its letters take the Text dialog's last font and height: in a
new folder 10 mm and the face the dialog lists for the system's UI font. "two regions over 1 mm²" holds at those. No
test in the sweep stores others: the dialog's OK stores the font and height it opened with unless they are changed
in it, and none changes them. The SVG comes from the repository's fixture, `tests/fixtures/rect_40x20.svg`, through a rule answering the
picker.

**Leaves:** its design unsaved, and the Text dialog's last font and height as it found them, which art's OK stores
again. The SVG picker remembers no folder.

**Decides by:** Exits 1 when any check prints FAIL or a rung raises (`cad_gui.run()` records the raise as a FAIL
named after the rung).
- Harness, part of the verdict: the `cad_gui.py` raises listed for `test_cad_commands`, plus the test's own:
  `choose()` raises when the verb's path is not an enabled item of the menu or the reply's `ran` differs, `arm()`
  raises when no offer opens and adds a check for each verb in `ARMS` ("<rung>: <verb> armed the <tool> tool"),
  `clear_sketch()` raises when entities remain, `ok_text()` when the Text dialog stays open, `inside()` when a
  click falls outside the calibrated region and `close_fields()` when Esc leaves a value field open. Each wait
  polls its state every 0.05 s for up to 30 s. `CadGui.keep_as_drawn()` and the test's own `close_fields()` read whether a field is open
  once, after `app_wait {for: "idle"}` answers (`CadGui.opened_field()`), and press Esc only on one that is.
- Each typed field, five checks and a read-back: "<rung>: a value field opened by itself to take <v>" (or, for
  label, from the click on the label), "<title> took the keyboard with no click into it" (the field is marked
  focused), "<title> took the typed <v>" (its text is the digits), "the typed <v> is not <title>'s prefill", "Return
  committed <title>'s <v>" (the field closed or the next one opened), and "<what> is the typed <v>", the
  `sketch_describe` quantity the field sets, to 1e-6.
- vocabulary: for nothing selected, a line, a circle, a point and two entities, the header equals `HEADER`, the
  item set equals the paths computed from `scripts/CAD/tool_atlas.json` (by a re-implementation of
  `show_offer_menu`'s layout, for the selection `design_describe` names) with no duplicates, and the greyed set is
  exact; the five offered sets all differ and a line adds verbs; two picks give a selection of 2; with an anchor
  down the right-click returns no header and no items, and the next one offers again.
- author, no_shortcut: sides [80, 80, 120, 120], one loop of 9600 (1e-9); at least ten keyless verbs, the centre
  rectangle among them; the centre rectangle centred on its click within 1.5 px.
- curves: construction properties to 1e-9 (oblique rectangle's opposite sides equal, right corners, not
  axis-aligned; centre arc's ends on its radius; tangent arc square to the line; elliptical arc's ends on the
  ellipse and a > b > 0; polygons of 3, 4, 5, 8 and 12 equal sides); click-relative ones within 1.5 px (2-point
  circle's centre and radius, 3-point circle through its clicks, polygon vertices on one circle); a typed radius of
  30 exactly with DoF 2; circumscribed over inscribed circumradius 1/cos(π/5) to 1e-6. The rounded rectangle, drawn
  90 x 48 with corners of 15, takes the typed Width 63 (its extent along x), Height 41 (along y) and Radius 7 (every
  arc), then shows four equal radii (1e-9) and one loop of area 63·41 − 7²(4 − π) (1e-6).
- label: a rectangle as wide as puts its width label's centre on the top edge's third badge, kept as drawn and
  picked in Select; the click at the label's centre adds exactly one constraint (the width made a driving
  dimension, where the badge would have selected its Horizontal), and the field it opens takes 71, read back as the
  top edge's length.
- transforms: move +25 in X and 0 in Y (1e-9); rotate 30° keeping the length; scale ×3 keeping the direction;
  each array waits for its count; array of 4 at a pitch of exactly 20 with equal lengths; polar array of 6 about
  one centre, 60° apart.
- art: OK in the Text dialog adds a feature and the ribbon's Cancel takes it away; the kept text is one feature
  with `text_string` "LT", `region_loops` summing to 2 and two regions over 1 mm²; the SVG is offered and imports as
  4 lines in 1 loop with proportions 2:1 to 1e-6.
- coverage: the table's keyless sketch verbs minus the test's `DRIVEN` list is empty, `DRIVEN` holds nothing
  outside the table, and no sketch verb lacks an action.

**Not checked:**
- coverage reads only `tool_atlas.json` and the test's own `DRIVEN` list; it cannot fail on a change in the app,
  only on a table edit that adds a keyless verb with no rung.
- curves: the polyline is graded only as 4 lines and 1 loop, not where its points are; the arc slot only as "at
  least 2 arcs" with two sharing a centre, not its 4 arcs, caps or width; the elliptical arc's checks run only `if
  "radius" in` the entity, so a renamed field drops them silently; the inscribed and circumscribed verbs are not in
  `ARMS`, so what they arm is not checked (the radius ratio still fails a no-op).
- The value fields' titles are read and named in the checks, but not compared with the words they should show.
  "the typed <v> is not <title>'s prefill" guards the test's own drawing, not the app: it fails only when a shape is
  drawn at the typed size.
- label: if the badge or label layout moves so that the label no longer covers a badge, the rung raises on its
  precondition, a failure of its set-up rather than of the field.
- art: the letters' shapes are graded only as two loops of over 1 mm²; the SVG's absolute size is not checked,
  only its proportions.
- "no_shortcut: at least ten verbs offered on an empty sketch have no shortcut" is a floor where the table gives
  the exact number; vocabulary's exact menu comparison covers it.

**Strength:** Strong — the menu is compared item for item with the Design table for five selections, each keyless
verb's result is graded by exact construction properties, and every typed value is read back from the sketch to
1e-6 with its field's focus, text and commit checked apart; only coverage (static) and a few curves are loose.
