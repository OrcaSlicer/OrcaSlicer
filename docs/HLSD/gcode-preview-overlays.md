# G-code preview overlays

The sliced preview is moved through either with the classic sliders, a layer slider on the right and a move slider at
the bottom, or with a timeline docked along the bottom of the canvas; Preferences → "Preview navigation" chooses
(`preview_navigation`, `classic` by default, or `timeline`). The other controls are ImGui overlays on top of the 3D scene: the card describing the current move, the legend,
the print summary, the G-code window, the 3D navigator and the section view button in the bottom-left
corner, and the notifications. They are drawn by different classes (`PreviewTimeline`, `GCodeViewer`,
`GCodePanel`, `Navigator3D`, `GLCanvas3D`, `NotificationManager`) but must not overlap, so where each
one goes is decided in one place.

## Two views

In the classic view `IMSlider` places its two sliders itself and the position window of the current move
(`Marker::render_position_window`) stands over the move slider, with the notifications at their places for it. The timeline view is `PreviewTimeline` with the position card. The layers and the marks are given
to both on every load (`Preview::update_layers_slider`); the moves of the timeline, one pass over every vertex, are
built only while the timeline is chosen, so the default view pays nothing for it. Only the chosen view takes input and
applies its range to the viewer. Switching (`GCodeViewer::apply_slider_style`) builds or drops the timeline's moves,
hands the shown layers and the current move over without loading again, and drops a change of the marks that either
view had not reported, as the Preview does for the view not shown after it gives them the marks, so that switching
does not mark the project modified. A mark changed in either goes through
`EVT_CUSTOMEVT_TICKSCHANGED`, after which the Preview gives the marks to both.

## One layout per frame

`compute_preview_overlay_layout()` (`src/slic3r/GUI/PreviewOverlayLayout.cpp`) turns a
`PreviewOverlayInput` — the canvas size, the UI scale, the right edge and the height of the
bottom-left corner, the height of the timeline, the right edge of the plate list and the room the
sidebar collapse button takes at the top left — into a `PreviewOverlayLayout`: every rectangle and
edge the overlays are placed by. `GLCanvas3D::_update_preview_layout()` computes it right after the
ImGui frame starts, before anything is drawn, and the canvas keeps it for the rest of the
frame, so a reader never depends on where it is drawn in the frame. It is passed down to `GCodeViewer::render_overlay()` and from there to the timeline, and
read back by the corner, the plate list and the notifications. When the preview shows no toolpaths
there is no layout, and everything falls back to where it is in the Prepare view.

```
 +-------------------------------------------------------------------------+
 |                                             +--------------------+      |  <- column_top
 |                                             | legend             |      |
 |                                             +--------------------+      |
 |                                             | G-code window      |      |
 |  +----+                                     +--------------------+      |  <- overlays_bottom
 |  |cube| +-------[ position card ]-------+                               |
 +==+====+=+================================+==============================+  <- scene / timeline
 | |< < (>) > >| 1x v   Time      Layer     Z        Move     + Add mark v   Layers  ... |  transport row
 |                    57m4s ... 96 / 150  19.20 mm 11 / 1039              21-96 v      |
 |  [ ||| |||||  ||||  |||| ||  |||||| ||| |||  |||  |||||  |||  ||| || ]           |  overview
 |  [ 94      ][ 95     ][ 96  |    ][ 97      ][ 98      ][ 99        ]   |  ribbon
 +-------------------------------------------------------------------------+
```

- The timeline is not an overlay: it is a `DockedBar` across the whole width of the canvas, against its
  bottom and both sides, and the scene stands over it. `GLCanvas3D::render()` sets the camera's viewport
  to the rectangle above the timeline, `GLCanvas3D::preview_timeline_height()` giving its height before the
  ImGui frame starts, so the scene is never drawn under it and the bed fits into what is left. The camera's
  projection takes its size from the viewport divided by the zoom, so a change of that height, as when the
  timeline is collapsed or the Prepare view is shown, keeps the model's size on screen and only moves the
  centre of the view to the centre of the scene.
- Whatever maps between the window and the scene takes the viewport's origin as well as its size: projecting
  and unprojecting (`CameraUtils`, `GLCanvas3D::_mouse_to_3d`), the centre that zooming to the cursor starts
  from, the translucent pass of libvgcode and the ambient occlusion pass, which copy the scene's rectangle. The
  scene cache and the antialiasing pass copy and draw back the whole canvas instead, under a viewport set to it
  for the time: a blit that resolves a multisampled window cannot start at an offset. The rest read only the
  viewport's size (labels, plate icons, line widths, the benchmark), or run only in the Prepare view, where the
  timeline has no height (rectangle selection, gizmos, the sketch tool).
- `scene` and `timeline` are the two rectangles; everything else lays out inside `scene`. With the classic sliders
  the timeline has no height and the scene is the whole canvas; `right_reserved` and `bottom_reserved` keep the
  columns and the corner clear of the layer slider's window and of the move slider. The corner stands
  on the top of the timeline (`band_bottom`), and so does the position card, right of the corner.
- `overlay_right` is where the right column and the notifications end: a gap from the right edge of the canvas.
- The legend, the print summary and the G-code window are the panels of the layout. Each stands in one of two columns,
  chosen in View → Preview Layout, and is kept in the app config as a `PreviewPanelSlot`: a column
  and an order inside it, under `legend_slot`, `print_summary_slot` and `gcode_panel_slot`; panels of
  equal order stand as `preview_panel_rank()` ranks them, the legend, the summary, then the G-code window,
  so a settings file without `print_summary_slot` stacks the three without a migration. The submenu
  (`append_preview_layout_menu()` in `PreviewLayoutMenu.cpp`) only calls the slot operations of
  `PreviewPanelSlots.hpp`: `move_panel_across()`, `gcode_panel_first()` and `put_gcode_panel_first()`.
  `load_preview_panel_slots()` and `save_preview_panel_slots()` read and write a slot for every panel up to
  `PreviewPanel::Count`. Beside its slot, whether each panel is collapsed is kept under `legend_collapsed`,
  `print_summary_collapsed` and `gcode_panel_collapsed`, as `1` or `0`; a value missing or not understood
  reads as expanded. The right
  column ends at `overlay_right` and a gap above the timeline. The left column starts past the plate
  list and ends above the bottom-left corner. The right column starts at `column_top`, a gap under the
  top of the canvas; the left one at the same height, or under the sidebar collapse button when the
  sidebar is docked on the left and the button stands in that corner.
- `PreviewOverlayLayout::place_panels()` stacks the panels of each column in their order, each one a
  gap under the one before, by the heights the panels had when last drawn; a hidden panel takes no
  room. `GCodeViewerPanels.cpp` holds the viewer's side of the panels — their slots, where each was
  drawn last, the G-code window's line colours and jump to a line — and `PreviewPanels` the legend, the
  print summary, the statistics of all plates and what they point at, so `GCodeViewer.cpp` only calls them.
  `PreviewPanels` reads the viewer's result and timeline as its friend rather than through accessors that
  would widen the upstream class. `GCodeViewer::render_overlay()` places and draws the legend, then the print summary, and places
  the panels again with their fresh heights before it draws the G-code window, so the default layout
  (the G-code window under both) follows panels that resize within the same frame. Any other
  order follows one frame later, and a change of height asks for that frame.
- The G-code window is as tall as the number of lines its settings ask for, whole lines only; with
  Auto it fills its column down to the bottom and cuts its last line there, so its bottom does not
  move when the settings above the code change height. When another shown panel stands under it, the window gets half of the
  room left, so the panel under it stays visible. Whether a panel stands under it goes by the panel being
  shown, not by its last height, which a panel just shown does not have yet.
- A panel ends above the position card as soon as the card comes within the column gap of it
  (`PreviewOverlayLayout::bottom_clear_of`): a card that only grazes the column would otherwise
  shorten the G-code window by whole lines as its width changes. The card's rectangle and the panel's own from the previous frame decide that. Notifications always stand above the
  timeline and are drawn over every other overlay, the G-code window included.

The corner (the navigator and the section view button, see [3d-navigator.md](3d-navigator.md)) is raised by `GLCanvas3D::preview_corner_offset()`, the height
of the timeline. The offset does not depend on whether the position card is expanded, so the navigator never jumps.

## The position card

The card stands a gap above the timeline, right of the corner. It is a toolkit card, `PreviewPositionCard`;
`GCodeViewer::SequentialView::Marker::render_position_card()` gives it the values of the current move as text with the
widest text each takes in the print (`PositionCardModel`), so the card measures and draws without the viewer.
Collapsed, it shows the position, speed and the value of the color scheme; expanded, it opens the
property groups above that row, so the row always stays at the bottom. The move number and the time
up to the move are on the timeline, not here. The expanded card is only as wide as its content.

Every number sits in a slot as wide as the largest value of the current print and is right-aligned in it: the print's extent on each axis relative to the plate and
its top speed. Nothing shifts or flickers while the playhead moves, and a small print keeps short labels.

When the room right of the corner is too narrow, `fit_move_panel()` (`MovePanelLayout.cpp`) decides what is shown. The speed profile goes
first, together with its button. After that the header row and the body shrink independently: the
body moves the groups that do not fit behind a `[N more]` button, the header row drops the X/Y/Z
position. The speed, the filament of the move (only when the print uses more than one) and the value
of the current color scheme are always shown.

## The legend

The legend (`LegendPanel`) is the key to the colours of the toolpaths in the current view, and the
place to hide and show what they stand for. It is a card 300 logical pixels wide, as the G-code
window and the print summary, in every mode and language; its height is bounded by the room in its
column, its body scrolls, and its header stays in place. Collapsed, it is its header alone.
`PreviewPanels::render_legend_panel()` draws it with a fresh `LegendModel`, which
`PreviewPanels::legend_model()` builds each frame from the viewer, the print statistics and the plater —
in millimetres, grams and seconds, so the panel alone formats them, once, in metric or imperial units
and in the interface language (`LegendText`). `PreviewPanels` only reads the viewer and feeds plain samples
to the functions of `LegendModel.cpp`, which gather a scale's values and histogram, the share at a limit, the
range filter's share and the focus range, so they are tested without the viewer. The scale is drawn by
`LegendScaleView`: the bar, the histogram, the marks, the brush, the filter row, the limits and their note,
and the exact-range popover. The legend's settings are fields of the toolkit's settings form.

- Twelve modes in five groups stand for libvgcode's view types. Speed, flow and layer
  time each stand for two `libvgcode::EViewType`s, picked by a toggle group inside the mode; the
  preference keys keep the view type names, so older versions read them. The summary view is not
  offered: a saved `summary` reads as the filament view wherever a view is read from the preferences, and
  stays as it is in the config, so going back to an older version keeps the user's choice. The tool view
  has no entry but is still drawn. Speed, acceleration and jerk have an Include travel switch, at the right of
  the variants' row, or on a row of its own under the variants when the two do not fit or the values are not
  a scale.
- A row is the switch for what it stands for: a click hides or shows it, Alt+click shows it alone, and
  a hidden row is muted with a hollow swatch. The moves are toggles in a flow under the line types, as a
  chart's legend lists its series, their numbers in the tooltip. Hiding does not depend on the mode,
  and choosing a mode does not reset it. The count in the header counts the line types hidden and the
  moves hidden that are shown by default (only seams); a click brings back exactly that default. Being
  in the header, it moves nothing when something is hidden. Rows have no fill for their share: the
  share column tells it, and a row's background is for hover and selection.
- Each colour keeps what it adds up to: a line type its time, share of the print and filament mass,
  a move its time and count, a filament its mass. Everything else the print takes is in the print
  summary.
- A scale mode lays out its values one of three ways. One value in the whole result is a line; up to
  four are categories with the layers they occur on, their time and share; more are a histogram over a
  horizontal bar in libvgcode's palette. Values are told apart as the preview colours them, at two decimals
  more than the mode shows (`legend_value_key()`); categories are labelled with the fewest decimals, from the
  mode's up to those two more, that keep their labels apart, and values whose labels cannot be told apart
  are shown as a scale. The unit stands with the values: after the one value, in the heading
  of the categories' values, among the labels of the scale. Telling them apart and counting the histogram need a pass over
  every vertex, with the same selection libvgcode's colour ranges use (`LegendValueScan`); `update_legend_values()` keeps its
  result until the result, the view, the time mode, the range of the scale, the layers it spans or what
  the ranges count changes.
- The histogram counts print time, or layers on a scale of layer times, in fine bins on round edges
  (`legend_bin_edges`); the panel merges them into the narrowest round bins that fit its width
  (`legend_merge_bins`). Prints sit at a few values (a speed per line type), so the axis is piecewise:
  bins with print time share the width, bins under 2 % take a quarter, and a run of empty or nearly empty
  bins shrinks to a sliver; a bar is at most 24 logical pixels wide, and grows with the square root of
  its share so that small ones stay visible. Labels are the round ticks the stretched axis leaves room
  for, the scale's ends and its unit; the amounts above the bars from 5 % that fit, and every bar's in
  its tooltip. No mean is shown: on a print at a few levels it falls between them.
- While the timeline shows less than the whole print, a mark on the scale gives the value of the
  move of the playhead. On a scale of flow the filament's maximum volumetric speed, and on one of layer times its
  slow-down time, are dashed lines, one per distinct value among the filaments used, read from the
  settings the plate was sliced with, or a G-code file's own. Their labels stand at the top of the
  histogram beside the line, or above the bar when no histogram is drawn. A note under the scale tells the
  share of print time at the flow limit as a warning, or says in a neutral note that no part of the print
  reaches it; on a scale of layer times it tells the layers slowed down.
- A brush on the histogram filters the scale: hovering a bar shows its values in the preview, a click keeps
  them, Shift+click adds them, a drag keeps the bars it spans; the edges of the range then drag on their own,
  and a double click on one opens fields for exact values. The paths outside the range are hidden (see Path
  focus below), the bars outside it go grey, and a row tells the share of print time inside, or of the
  layers on a scale of layer times, with a reset. The range drops with another view, however it comes, and
  with a new result, whose scale is another, and whenever the legend does not show it — hidden, collapsed, or
  its values laid out as a line or categories (`legend_range_filter_shown()`) — which would leave it unseen. A
  first click of a double click on an edge keeps the range, and only what the pointer is seen over counts: a
  click on an open menu over the histogram picks nothing on it. The axis and each step of the brush, worked
  out from plain input (`legend_brush_step()`), are `LegendAxis`, apart from the drawing.
- With more than one filament, hovering a filament's row shows its paths and a click keeps it alone in
  colour; the summary's row is the same row (`filament_row()` in `PreviewPanelParts`, with the translated
  units and the isolate hint) and both show the same state, the viewer's. The filament isolated drops with a
  new result and when both the legend and the summary are hidden.
- The settings open under the header as the G-code window's do: the line types' columns (time, share,
  weight, length, at least one), the histogram, highlighting on hover, whether a scale spans the whole print or the layers the timeline shows — recoloured once the
  range rests for 150 ms and playback has stopped, since every change recolours all vertices —, and the palette, Classic or
  a perceptual one (viridis) for every scale. They are kept under `legend_*` keys; a value not understood reads
  as the default. A new result takes its own layers at once, and a scale over layers without values shows none.

## Path focus

Hovering a row of the legend or the summary or a bar of the histogram, brushing a range on the histogram and isolating a
filament keep some paths in colour and hide the others while the focus lasts. Focus is a line type or move, an extruder and
an interval of the scale, combined (`libvgcode::Focus`); `PreviewPanels::apply_path_focus()` builds it each frame from what
the panels report and sets it only when it changes. A range that misses the scale keeps nothing in colour.

libvgcode keeps, next to each vertex's colour, a 32-bit key: its kind (line type or move), its extruder and the position of
its value on the current scale, written in the same pass as the colours (`Focus.hpp`) from the first focus set on, or
from when highlighting on hover is turned on (`Viewer::prepare_focus()`), so that hovering a row does not recolour every
vertex on the first hover; until then no key is kept or uploaded, and the shaders, whose focus uniforms then hold no focus, read none. The vertex shaders compare the key
with uniforms in one focus test shared by the GLSL and GLSL ES shaders, which take the layout of the key from `Focus.hpp`
as defines. A segment out of focus is hidden: its fragments are discarded and write no depth, so a line type inside the model
shows, and the model's translucent shell keeps it in place. One rule decides whether the value of a vertex counts on a scale:
it gives the vertex its colour and the position in its key, enters the colour range, and is what `Viewer::get_range_value()`
returns, which the legend's histogram reads too. Once the keys are kept, a change of focus uploads nothing. Shadows ignore the focus: the shadow map is
cached without it, and redrawing it on every hover would cost too much. The solid model takes a body's colour from one of
its paths, so a body goes grey when that path is out of focus; under a filter by value that is an approximation of the body
as a whole.

## The print summary

The print summary (`PrintSummaryPanel`) tells what the plate shown takes and what happens in it: the
totals (time, preparing, the normal or stealth estimate, weight, length, cost, the filament on the
model alone), each filament's mass on the legend's filament row, its length and its use split into model, support, flushing and the
prime tower in the tooltip, with the parts of all of them under the total, filament and tool
changes, the events (pauses, colour changes, tool changes, templates and custom G-code, each with its
layer and the time up to it, a click putting the playhead on the last move of that layer), on a two-nozzle Bambu printer the
nozzles' groups and the grouping block with its actions, and a G-code file's profiles. Collapsed, its
header holds the line of totals. `PreviewPanels::print_summary_model()` builds its `PrintSummaryModel`
each frame; the filaments are built once for both panels by `PreviewPanels::legend_filaments()`. The totals,
the events and colour changes, a filament's parts and the nozzle grouping comparison are worked out from
plain inputs by the functions of `PrintSummaryModel.cpp`, which also gather a filament's part volumes for the
statistics of all plates. When a G-code file is opened on its own, the plater has no statistics, and the
totals come from the filaments.

Statistics of All Plates (`AllPlatesStatsPanel`) is drawn from the same parts, summed over the
plates, in a card at the middle of the canvas.

The legend, the print summary, their text, models, scale view and shared parts, and the statistics of all
plates are panels of the toolkit and go through the panel check. The View menu shows and hides the legend, the print
summary and the G-code window, each with a shortcut of its own in the registry (`toggle_legend`,
`toggle_print_summary`, `toggle_gcode_window`); no panel switches another. The legend, the summary and the G-code
window stand on the toolkit's `PanelCard` and collapse through its `PanelCollapse`; the G-code window takes the card and the header from it and draws its rows
itself, since they scroll by line rather than in a scroll area.

## The G-code window

The G-code window (`GCodePanel`) shows the lines of the G-code file around the current move.
`GCodeViewer::SequentialView::render_overlay()` decides whether it is shown: when the preview has a
render path and View → Show G-code Window is on it draws the panel, otherwise it calls
`GCodePanel::hide()`, so the panel takes no room in its column. It is 300 logical
pixels wide whatever the lines hold, so its edge never moves while the playhead runs through
lines of different lengths; long lines are clipped with a fade at the edge, or wrapped by words onto
rows without a number or a stripe.

- The code is drawn in JetBrains Mono, bundled in `resources/fonts` and loaded by `ImGuiWrapper`
  into the ImGui atlas in regular, bold and italic at the sizes of `CanvasUi::MONO_FONT_SIZES` (11, 12
  and 14 px against an interface font of 15, scaled with it), with Latin and Cyrillic only. That
  table is the one list of monospaced sizes: the Font size setting offers it and the toolkit
  context hands out its faces. A span with a glyph
  the monospaced font lacks, such as a Japanese object name in a comment, is drawn with the default
  font, which holds the scripts of the interface language.
- `GCodePanelText` turns a line into spans placed in characters: the command, the letter words of a
  move in fixed columns when "Align parameters in columns" is on (command 4, X 9, Y 9, Z 8, E 8, F 7 characters; X and Y always keep theirs, Z, E
  and F take room only on a line that has them, so a line lays out the same whatever lines are around it; a move with other letters, such as an arc, keeps its words in file order), the keys and values of a macro, and the comment. Tag comments, the ones Orca
  writes to mark the print, are told apart by their fixed prefixes (`TYPE:`, `WIPE_START`,
  `LAYER_CHANGE`, block bounds and the like) and drawn as badges; the Comments setting shows all
  comments, only the tags (`GCodeCommentMode::Tags`) or none. Because
  the font is monospaced, the window places a span by multiplying its column by the width of a
  character.
- The stripe left of the code is the line type color of the move the line makes, found by the
  line's `gcode_id` among the viewer's vertices; a line without a move has none. A stripe too close
  to the panel color gets a ring.
- The rows are rebuilt only when the current line, the row count or a setting changes. The current
  line sits in the middle, or in the upper third, and moves toward an end of the file near it. Its
  tint takes contrast from the syntax colours, so on it every colour of the code moves 30 % toward
  the foreground: axis letters keep 3:1 and secondary text 4.5:1.
- The header holds the collapse button, the title, the current line out of all lines, which turns
  into a field to go to a line, and the settings button. Collapsed,
  the window shows no lines under its header, which shows the current line of code in place of the
  count. The settings open inside the window, under the header, so the lines below show each change at
  once; they are fields of the toolkit's settings form, loaded from the app config the viewer passes and
  saved through a callback it sets, under `gcode_panel_*` keys, not in the project. Going to a line puts the playhead on its move, or on the first move
  after a line that is not one, and moves the start of the shown layers down to it when it is below.
- The settings open over the code: a divider and a shadow on the lines under them, which keep
  their place and colors. The window grows by the settings' height, but when expanded always keeps
  three lines of code under them; settings taller than the room left scroll. Their first row holds the View and
  Highlighting tabs, the count of settings changed from their defaults while some are, and a Reset button,
  which stays in place, disabled, when nothing is changed. Only the settings of the tab shown are drawn;
  View is shown each time the settings open, and the tab is not kept.
- A position indicator at the right edge of the lines tells where they stand in the file. Its thumb
  stays inside the track and reaches its bottom on the last lines; it is not drawn when the whole file is
  shown.

The window, in `src/slic3r/GUI/GCodePanel.cpp`, with the parsing and laying out of lines in
`GCodePanelText.cpp`, is built from the toolkit only
([canvas-ui.md](canvas-ui.md)): a panel card with its collapse and settings buttons, its settings a settings form of folder
tabs and fields, a small ghost button with an icon and a label to reset them, a toolkit menu to copy lines
and the position field to go to one. Its rows are painted with the card's painter in the monospaced faces the toolkit context hands
out, and it reads the mouse and Esc through the toolkit, calling no ImGui itself.
Its code colors are its own, in a light and a dark set; everything around them takes the theme
tokens.

## The timeline

`PreviewTimeline` is how the preview is moved through: one bar with a row of transport controls, an
overview of the whole print, and a ribbon around the playhead. Its axis is the print time:
`TimelineModel` holds every move of the print — a vertex, or the run of vertices an arc of one G-code line
is split into, hidden line types and travels included — with its
duration in the current time mode, summed in vertex order as `libvgcode::Viewer::get_estimated_time_at()`
does, and the first move of each layer. The total on the axis can therefore differ from the summary's by
the preparation time. The model, the ribbon's scale, the position (`TimelinePosition`) and the playback hold no GL or toolkit
state and are tested on their own (`test_timeline_model.cpp`). The drawing is split by part: the row
(`PreviewTimelineRow.cpp`), the overview with the tracks (`PreviewTimelineOverview.cpp`), the ribbon
(`PreviewTimelineRibbon.cpp`) and the menus and popovers (`PreviewTimelinePopups.cpp`), with the sizes of all of them
in one place (`TimelineSizes`).

- The playhead is a move; its layer is the top of the range shown, and the range starts at a separate
  layer, the In point, which follows the playhead when the playhead goes below it. Single layer mode keeps
  the In point on the playhead's layer and gives the start it had back when it ends. A change of either
  is kept by the timeline and applied by `GLCanvas3D::_apply_preview_view()` at the start of a frame,
  before the scene: the viewer gets the layers from the In point to the playhead's layer and the visible
  vertices up to the playhead's last vertex. A key is thus drawn by the frame it asks for; a change made while
  the timeline draws — the wheel, a drag or a frame of playback — asks for the next frame, which draws it. Either
  way a step draws the scene once. The classic sliders apply a key the same way, and what they change while they
  draw in the frame they draw it.
- The row reads in three zones apart by space alone: on the left what acts (the steps, playback, its speed), in the
  middle what the playhead reads (time with the share printed, layer, Z, move, and the filament when the print
  uses more than one) with the button that adds a mark, on the right what changes the view (the range shown,
  snapping, the zoom of the ribbon, collapsing). Each value has a caption over it and a slot as wide as its widest
  value in the print, so nothing in the row moves as the playhead does. The numbers of the layer and of the move
  open the popover that goes to one, over the number; the range opens one that takes the first and the last layer
  as numbers or heights (`parse_layer_entry()`, with a point or a comma whatever the system's decimal mark) or the
  last layer alone, applied together, or the whole print. Every menu and popover of the row opens over the bar,
  from its top edge; while one is open, what opened it shows it open.
- The overview spreads the print over its width by time: a bar per column as high as the longest layer under it
  (`TimelineModel::overview_columns()`), so long layers show however many share a column, with the height of the layer as a
  line over the bars; the range shown as a band across it, its bars in the primary tint up to the playhead; the marks
  over the bars, beside the playhead's line when they would stand on it,
  grouped by `group_marks_by_position()` into a badge with a list when they come too close, each with a line down
  to the axis; the bracket of the In point, the playhead, and a ruler of round times inside it, its last label left out
  where it would pass the edge. A click puts the playhead at that time, with snapping at the end of the layer there,
  the bracket and the playhead drag, and a sweep from anywhere else picks the range of layers it covers, the bracket
  and the playhead following its ends as it goes; a drag the mouse is taken from is dropped. The playhead's handle
  is taken first, and the bracket's reaches halfway to it, so that the playhead can be dragged however close the
  bracket or a mark stands. Hovering only tells the layer, its height, its start and its length.
- When the print uses more than one filament, a track per filament under the bars shows where it prints, by its
  colour, grouped by nozzle on a printer of two; the row reads the filament of the playhead's move, and every clip
  of the ribbon has a strip of the filaments of its layer over its line types. The filament of a move is the
  first vertex's, and the colours, types and nozzles are those the legend and the summary show.
- The ribbon shows layers as clips around a playhead fixed at its centre. A clip is as wide as its time at
  the zoom, but never narrower than a minimum, and where a layer's moves are wide enough to show apart the
  same holds for each move (`RibbonScale`): time stays the axis, while any layer and any move shown can
  be hit with the mouse whatever the length of the print. Positions on it are doubles, as at the zoom of
  moves a long print runs to millions of pixels, and its hatch is drawn only where it shows. Dragging the ribbon
  scrolls it under the playhead, and dragging the bracket of the In point moves it to the edge of a clip. A clip
  shows its layer's number and time, and zoomed to its moves, the names of its line types over their parts; its
  layer is hatched before the In point, the text kept clear of the hatch; hovering one tells its time and the line
  types that take most of it, and a double click shows that layer alone. A tool change is a nozzle among the marks.
- Marks stand on layers, as `TickCodeInfo` keeps them, and every change goes through its operations and
  `EVT_CUSTOMEVT_TICKSCHANGED`, which store them in the plate's custom G-code for the project, the 3MF and the
  export. They are added from the button next to the readings, whose menu takes the additions of the layer's
  context menu, and opened from the mark's glyph by the layer number or over the overview, and from the context menu
  of a clip; a G-code file without a project and a print by object show them
  without letting them change.
- Playback moves the playhead by the real time of each frame times the speed, 1× to 1000×, and asks for the
  next frame while it runs; any other move of the playhead stops it, as every move the user makes goes through
  one path that stops it first. While it runs the viewer counts as
  interacting, so the reduced detail preference applies as when the camera is dragged.
- Collapsed, the timeline keeps the row and the overview; whether it is collapsed and whether the playhead
  snaps to layers are kept under `preview_timeline_collapsed` and `preview_timeline_snap`. Where the row
  is too narrow, the slider of the zoom goes first, then the zoom and snapping into a menu, the filament reads its
  number alone, the time shortens to its share, and the move steps and the playback speed go last; one layout of
  the row (`row_layout()`) gives the widths both to the drawing and to the menu.
- The step keys keep their older configuration names (`layer_slider_up` and so on), so keys bound in earlier
  versions carry over; P plays, Shift+I and Alt+Shift+I set and reset the In point (`timeline_set_in`,
  `timeline_reset_in`). The wheel, taken through the toolkit, steps layers over the row and the overview and moves
  over the ribbon, five at a time with Shift, and zooms the ribbon with Ctrl; over a menu or a popover it goes to
  that.
