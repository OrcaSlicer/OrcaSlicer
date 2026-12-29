# Overhang speed model — High Level Design

## Purpose

Walls that overhang the layer below print slower, so that they sag and curl less. The five overhang
speeds (`overhang_0_4_speed` to `overhang_4_4_speed`) set targets at fixed overhangs, 10%, 25%, 50%,
75% and 87% of the wall line width, and the speed blends linearly between them. A speed cannot be
placed anywhere else, so a range such as 0–10%, where most walls of a curved surface lie, cannot be
tuned in finer steps. A sixth speed, `overhang_totally_speed`, is for walls over nothing.

The overhang speed model is an alternative to these separate speeds: a curve of wall speed against
overhang, from 0% (a fully supported wall) to 100% (a wall over nothing), with points anywhere
along it. Both stay: a flag picks the model, and with the flag off or the model empty, the separate
speeds apply and the G-code is theirs.

## Settings

| Key | Type | Role |
| --- | --- | --- |
| `enable_overhang_speed_model` | nullable `coBools` per nozzle variant | Uses the model instead of the separate speeds. Off by default. |
| `overhang_speed_model` | `coStrings`, one string per nozzle variant | The points of each variant's curve. Empty by default. |

Both are `PrintRegionConfig` options of the Speed category in Expert mode, listed in
`print_options_with_variant` like the other overhang speeds, so each nozzle variant has its own
curve and an object can override the process's. The model applies only where
`enable_overhang_speed` (Slow down for overhang) and its flag are on and the variant's string has
points.

A variant's string holds its whole curve, as the pressure advance model does: `x,y` pairs separated
by `;`. `x` is the overhang in %, above 0 and at most 100, strictly increasing, and the last one is
100. `y` is the speed there: in % of the wall speed when it ends in `%`, otherwise in mm/s, one unit
for all points, above 0 and at most 1000% or 2000 mm/s. The point at 0% is not saved: it is the wall
speed itself, so a string holds at most 49 points, 50 with it; one that holds it does not read. A
blank string has no points. The editor rounds the coordinates it moves, and the points it adds,
converts or generates, to two decimals; typed, imported and pasted values are kept as they are.

Strings are not nullable, so a user preset or an object keeps the whole vector of variants. The
three functions that remap variant values to another printer's layout
(`DynamicPrintConfig::update_values_from_single_to_multi`, `update_values_from_multi_to_multi`,
`update_values_from_multi_to_multi_2`) therefore carry each variant's curve to the matching new
variant, as they do with a variant's switch.

## The curve

The curve is the PCHIP interpolation (`PchipInterpolatorHelper`) through the point at 0% and the
saved points. PCHIP is monotone between two points and does not overshoot them, so a curve between
two speeds stays between them, and two points at the same speed give a flat segment.

The point at 0% is the anchor: 100 in %, the wall speed in mm/s. A speed in % is a percentage of the
reference speed of each wall, the outer wall speed for outer and overhang walls and the inner wall
speed for inner walls, after the filament's volumetric limits and the scarf joint speed. A speed in
mm/s is the same for both, but the anchor follows the wall: a curve in mm/s starts at the inner wall
speed for inner walls, so up to its second point, whose slope the anchor also sets, it bends
differently from the outer wall's curve, which the editor draws.

## Use in slicing

`GCode::_extrude_piece` hands the overhang speeds to `ExtrusionQualityEstimator` as control points, pairs
of overlap and speed, between which it interpolates linearly. The model reuses that estimator:
`sample_overhang_speed_curve()` samples the curve into control points close enough together that
the polyline through them stays within 0.05 percentage points (in %) or 0.25 mm/s (in mm/s) of the
curve, below the 1 mm/s difference under which a path is not split. It bisects each interval until
the chord is within that tolerance, stops at 1/1024 of an interval or at points a few ULPs apart,
and keeps every point of the curve.

`OverhangSpeedCurves`, a member of `GCode`, reads each string once and samples each curve once per
anchor: a curve in % once, a curve in mm/s again for each wall speed it meets. It keeps up to 256
sampled curves and starts over when that is full. A curve in mm/s has no samples for a wall speed
that is not finite, as of a path without flow, and such a path takes the five speeds.

The control points then are:

- At 0%, the speed of the path, as with the 0–10% speed. A path that prints at another speed than
  the wall speed, because of small perimeters or resonance avoidance for example, starts from its
  own speed.
- The samples of the curve, through its last point at 100%. A sample below 1 mm/s becomes 1 mm/s: the
  estimator rounds speeds to whole mm/s, and a speed of 0 would be written as a feed rate of 0, which
  firmware such as Klipper rejects.

**The contour error.** A wall and the layer below it are simplified separately, so a fully supported
wall can read as overhanging by up to `overhang_contour_error()`: the resolution plus 0.0025 mm, or
with Arachne the maximum wall deviation plus 0.0025 mm if that is larger. The five speeds start the
0–10% blend beyond that error. The model applies as drawn from 0% instead, for a path at the wall
speed: dense points near 0% are what the model is for, and dropping the ones within the error would
change the curve the user drew. The editor hatches the range instead, as a part of the outer wall
line width (`overhang_speed_supported_limit()`), and says that a speed set there slows supported
walls too. A path at another speed than the wall speed is not on the drawn curve at 0%, so it keeps
the ramp of the five speeds: the samples within the error are dropped, and the speed blends from the
path's own speed to the first sample beyond it. Where the curve is nearly straight it has few samples,
and that one can lie as far out as the next point, as the five speeds blend to their next target.

**The point at 100%.** With the five speeds, the last control point is the external bridge speed, or
with the slowdown for curled perimeters the 87% target, and is never a speed-up. The model's last
point is a speed the user set, so the estimator's `last_speedup` lets it speed walls up like the
others.

**Bridges.** Only walls are overhangs: `GCode::_extrude_piece()` does not measure the lines of
external and internal bridges, so they print at their own speed along their whole length, with the
model as with the five speeds.

**Overhang walls.** With `detect_overhang_wall` on, the default, a wall whose centerline lies more
than half the nozzle diameter beyond the layer below is an overhang wall (`erOverhangPerimeter`)
already when the perimeters are generated, so nearly all walls at 100% are such walls. The separate
speeds print one that is not a straight line at `overhang_totally_speed`, because nothing holds it up,
and a straight one at the bridge speed, because it is the edge of a bridge
(`mark_fully_overhanging_curves()`). The model keeps that distinction:

- A curved one prints at the model's point at 100% along its whole length, in place of
  `overhang_totally_speed`. That speed can be above the bridge speed, but not above the outer wall
  speed, also with speed-ups allowed. It applies as drawn with the slowdown for curled perimeters too,
  which limits `overhang_totally_speed` to the 87% target: the limit keeps separate settings in order,
  while a curve shows its order.
- A straight one keeps the bridge speed at 100%. Its speed blends to that linearly from the curve's
  point before 100% (`Samples::last_span_start`), as from the 87% target without a model, and not from
  the last sample, whose place depends on how much the curve bends. Where that point lies within the
  contour error, the blend starts from the path's own speed at 0%. With the slowdown for curled
  perimeters on, which treats the walls of a bridge like other overhangs, it follows the curve to its
  point at 100%. The estimator never raises it above the bridge speed.

Both follow the outer wall's curve: the editor draws that curve and converts units with the outer wall
speed, so the point at 100% prints as the editor shows it in either unit. The separate speeds measure
overhang walls against the inner wall speed instead, because slicing counts only `erExternalPerimeter`
as an outer wall.

Speeds above the wall speed still print faster only under the conditions of the five speeds: Allow
overhang speeds above wall speed on, a path at the wall speed and not on a scarf joint, and the
filament's volumetric speed as the limit. The slowdown for curled perimeters applies along the
model's curve as it does along the five speeds.

A string that does not read, such as one written by hand, stops slicing while the model is in use.
`Print::validate()` reports it before slicing starts, with the row of the editor's table. It names
the object when the region's value or switches differ from the process's, set for the object, a part
or a height range, and the extruder and its nozzle variant when each nozzle has a value of its own.
Which nozzle prints an object is decided only during slicing, so the value of every nozzle of the
printer with the model on counts. G-code export throws a `SlicingError` with the row should such a
value reach it.

**Walls of several regions.** `Layer::make_perimeters()` generates the walls of regions that print
alike together. `Layer::is_perimeter_compatible()` therefore compares, at each nozzle, the curve each
region uses (its string while the flag is on, otherwise none), and with a curve in use the outer wall
speed there, which the overhang walls among the inner walls refer to as well. A change of either option
invalidates the perimeters (`PrintObject::invalidate_state_by_config_options`).

## The curve of the separate speeds

`overhang_speed_curve_from_ranges()` writes the curve that the separate speeds of a variant describe:

- their targets at 10%, 25%, 50%, 75% and 87%, where a target below 0.5 mm/s, such as 0, is the
  wall speed, as slicing reads it, and a target in % counts as set when no wall speed resolves it;
- at 100%, the speed of a curved overhang wall: the 100% speed if it is set, in % of the inner wall
  speed and at most that speed, otherwise the external bridge speed. Either is at most the outer wall
  speed and, with the slowdown for curled perimeters, the 87% target, in % of the lower of the two wall
  speeds. The separate speeds measure overhang walls against the inner wall and outer walls against
  the outer wall, so a curved overhang wall never prints faster on the filled curve than with them. An
  ordinary outer wall above 87% heads for the same point, which can be above the bridge speed that it
  heads for without a model. With `detect_overhang_wall` off, there are only ordinary walls: the bridge
  speed, or with the slowdown for curled perimeters the 87% target, never above the wall speed;
- if the 0–10% speed is set and the contour error is below 10%, a point at the wall speed at the
  edge of the error, so that PCHIP keeps supported walls at their speed.

The curve takes the unit of most set targets, percent on a tie, and converts the others through the
wall speed; it is empty when a conversion needs a wall speed that is not known. It passes through the
same speeds as the five speeds but blends between them along PCHIP instead of linearly.

The curve is made with the outer wall speed, while the five speeds resolve a target of 0 and every
percentage against each wall's reference speed. One curve with one unit cannot hold both: in mm/s, its
points at the wall speed are the outer wall speed in numbers, and in % its targets set in mm/s are
converted with the outer wall speed. An inner wall whose speed differs from the outer wall's
therefore can print at other speeds under the filled curve than under the five speeds. With the
slowdown for curled perimeters on, a 100% speed below the 87% target also slows the straight walls of
bridges, which the separate speeds print at that target.

With volumetric speeds on, the outer wall speed read here, as in the editor's unit conversion, and
the bridge speed at 100% are the `outer_wall_speed` and `bridge_speed` settings in mm/s, not the
speeds `GCode::feature_speed()` gets from the volumetric flows, so outer walls can differ too.

`overhang_speed_curve_from_config()` gives that curve for a column of the print settings, with its
outer wall speed. `overhang_speed_default_curve()` applies the parent preset's separate speeds over the
edited settings first, so that the curve follows the variant's own wall speeds, bridge speed and line
width; on an object's tab, those of the object.

## GUI

The Overhang speed group of the Speed page shows the flag as a check box and the curve as a
`CurveField`, a **Set ...** button. The field holds the string of the variant the tab shows, and its
button calls `OptionsGroup::edit_curve`, which opens the editor for all variants.

The two are the last lines of the group, below the bridge speeds, so that the separate speeds, the
usual way, come first. `ConfigManipulation::toggle_overhang_speed_options()` shows the separate
speeds and the flag while Slow down for overhang is on, and the button while the flag is on too. The
model replaces the separate speeds, so their fields are disabled while the flag is on. They are not
hidden, so the rows stay in place when the flag changes, and the values the model stands in for can
still be read. That includes a flag that is on with an empty model, where the separate speeds still
apply: turning the flag off makes them editable. The tooltip of a disabled speed names the model as
the reason, because below Expert mode the model itself is not shown.

**Filling an empty model.** Turning the flag on fills an empty variant with the curve of its separate
speeds, so the user starts from what slices now. The tab remembers that curve (`TabPrint` and
`TabPrintModel`, keyed by the object's `ModelConfig`), and turning the flag off while the model is
still that curve empties it again. So does turning it off when the saved preset's model is empty
and the model is the curve the separate speeds give now, which covers an undo. Trying the check box
therefore leaves the settings as they were, and a curve saved in the preset stays. An object whose
own flag is reset follows the process again, so its model is not filled. When the flag of an object
turns off or is reset, a curve the tab remembers it filled gives way to the process's model.

**The editor.** `OverhangSpeedModelDialog` derives from `CurveEditorDialog` (see
[curve-editor.md](curve-editor.md)) with an `OverhangSpeedModel` for each variant:

- The first row is the anchor, locked, and is not saved.
- The variant buttons, a `MultiSwitchButton` like the tab's variant switch, swap the variant's model
  into the editor (`swap_model()`). A publish tab passes on the edit of its own variant only, so there
  the editor shows that variant alone. OK saves the strings of all variants at once. With one variant
  there are no buttons, and the unit switch stands beside the note.
- The unit switch converts the rows through the variant's outer wall speed (`rewrite_rows()`). A
  variant without a wall speed cannot convert, and the switch is disabled. A unit switch counts as a
  modification even when the rows read the same (`CurveModel::is_modified()` is virtual for this).
  Converted speeds are rounded, so the model keeps the ones it converted: switching back restores
  them for the points that did not change since, and the curve reads unmodified again. The unit is
  the model's `rows_mode()`, so that undo and redo restore it with the points.
- Reset to defaults loads `overhang_speed_default_curve()`. An empty table means that the separate speeds
  apply, and Add point inserts a flat curve at the wall speed from 0% to 100%. An empty model opens in
  the unit of the defaults, so that a reset saves them as they are.
- Import and paste take the string of a variant as it is saved, besides the table's CSV
  (`complete_points()`): the point at 0% is added when it is missing, and speeds that end with `%` are
  converted when the editor shows mm/s. Speeds without it are in the unit shown. A mix of both is
  refused, as slicing refuses such a string.
- The contour error is hatched on the graph and named in a note above it.

## Constraints

- With the flag off, or the model empty, the G-code is the one the separate speeds give: the model's
  code path is not entered.
- The model changes only the speeds of walls, overhang walls included, as the five speeds do. It does
  not change which paths count as overhangs, bridges or overhang walls, nor the overhang fan.
- Speeds are at most 1000% or 2000 mm/s, in the editor and in slicing, which bounds the editor's
  view. A curve has at most 50 points, counting the one at 0%, so that a value written by hand
  cannot make each path slow to slice: the editor adds and imports no more, and a saved value with
  more breaks a rule in the editor and in slicing.

## Tests

- `tests/libslic3r/test_overhang_speed_model.cpp`: reading and validating strings, sampling within the
  tolerance and between the points, the cache, the editor's model (anchor, units, conversion, drag
  bounds, defaults, seeds, pasted strings, undo and redo), the curve of the separate speeds, the contour
  error, the flag's fill, the models of an object, and the options.
- `tests/libslic3r/test_config_variant_expansion.cpp`: the curves of each variant through the variant
  remaps of presets and objects.
- `tests/fff_print/test_extrusion_processor.cpp`: wall speeds under the model, the drawn curve from 0%,
  paths at another speed, speed-ups, bridges and the walls along them, the flag, and the errors of
  validation and slicing.
- `tests/fff_print/test_gcode.cpp`: curved overhang walls at the model's point at 100%, or at
  `overhang_totally_speed` without a model in use.
- `tests/fff_print/test_perimeters.cpp`: regions with different models, and with models they do not use.
- `tests/fff_print/test_print.cpp`: the options invalidate the perimeters.
- `tests/slic3rutils/curve_editor_gui/test_curve_editor.cpp`: the graph lays out again for a new
  appearance.
- `tests/slic3rutils/test_overhang_speed_model_gui.cpp`: the button's value and the editor's strings
  of each variant.
- `tests/slic3rutils/test_option_state_registry.cpp`: which of the group's settings are hidden or
  disabled, for each variant.
