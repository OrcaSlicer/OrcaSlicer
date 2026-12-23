# Overhang metadata and the Overhang preview — High Level Design

## Problem

The preview can colour lines by speed, width or fan, but not by how much of a line hangs over nothing. The slicer
knows this while it generates the G-code: the overhang speed estimator measures every wall against the layer below.
The preview only has the G-code text, so the measurement has to travel inside the file, without changing anything the
printer executes.

## Option and invariants

`gcode_overhangs` (Print settings, off by default, invalidates only the G-code export) turns the metadata on.

- Off: the G-code is the same as without this feature.
- On: only comment lines and inline comment markers are added. Speeds, fan, pressure advance, move order and move
  splitting stay the same, so the printer commands match the option off. The metadata uses its own estimators
  (`GCode::m_wall_overhang_estimator`, `GCode::m_infill_overhang_estimator`) and never prepares the speed and fan
  estimator. It only takes the outlines computed ahead for a layer from that estimator's precomputed data.

## What is measured

All values are percentages of the bead width, measured in XY against the layer below.

- Inner, outer and overhang walls: how far the bead's outer edge reaches past the lower layer's slice outline
  (`lslices`), less the part of the bead past its own layer's outline; before these corrections it is 100 minus the
  overlap the speed estimator uses. A wall may read past 100 %, up to `MAX_OVERHANG_PERCENTAGE` (1000 %, ten widths).
  At corners, projection favors contour segments aligned with the extrusion. Using the current contour as a baseline
  compensates for variable-width wall placement and the difference between fitted arcs and polygonal slice outlines.
  - Outer walls use the contour displacement directly when their inset is within half a width plus the configured
    resolution and 0.0025 mm of slice simplification. This preserves small shifts even on inward chord deviations.
  - A wall within about half a width of its own layer's outline reads at most how far that outline moved from the
    layer below, so a wall over an identical outline reads 0 %. If it still reads a full width or more, it reads the
    cap unless the layer below has an edge of its own under the wall: one the wall's inward normal meets within ten
    widths, before it leaves the layer's material. So the side of a shelf, or an island across a gap from the body,
    reads horizontal. Deeper walls read how far they reach past the nearest lower edge.
  - When the nearest lower edge faces away from the nearest edge of the wall's own layer (their directions differ by
    more than 90°), as the far side of a hole or of a thin wall does, or the other side of a sharp tip, neither rule
    above applies: the wall reads how far it reaches past that edge, and the cap from a full width on.
- Top and bottom surfaces and external bridges measure the share of the bead's cross-section (the segment one width long across
  the path) that has no material printed on the layer below under it, up to 100 %. The material is the footprint of the
  lower layer's walls and fills, with round caps at path ends. The footprint is built
  only for layers that contain one of these three roles, from the parts of the lower beads that their paths can reach:
  uniting every bead of a layer of sparse infill would cost more than the measurement.
  When a mixed slot repeats the same surface or external bridge at multiple heights, only its first component is measured against
  the layer below. Later components rest on the preceding pass and read zero. Walls retain the model slope.
  For fitted paths the footprint follows the fitted arcs when the printer supports arc moves, subdividing
  them to a chord deviation of 0.025 % of the bead width. A machine that requires linear moves uses the
  original polyline. The footprint is built before path-specific speed and fan changes, so it can still
  approximate a fitted path that those changes later split into linear moves.
  The cross-section is partitioned at intersections with the material footprint. The midpoint of the longest
  interval determines its support state, and support alternates across crossings in both directions.
  Contour corners use a consistent half-open crossing rule: a corner crossed by the section counts once,
  while a tangent corner counts twice or not at all. If an edge coincides with the section beyond the
  rounding tolerance at its ends, or a contour endpoint lies on the section and the chosen midpoint is on the
  outline, the whole section is sampled a small distance behind along the path. Its crossings and the
  containment test are recomputed together to avoid mixing two sides of the boundary. The shift is off
  the outline's nanometre grid, and the end tolerance also accounts for rounding of the floating-point bead width.
- All other roles read N/A, including internal bridges, sparse and internal solid infill,
  gap fill, supports, skirt, brim, wipe tower, ironing and custom extrusions
  (`GCodeProcessor::NO_OVERHANG_PERCENTAGE`, -1). `GCodeProcessor::measures_overhang()` is the one predicate for the
  measured roles.
- The first layer and the first object layer over a raft read 0 %.

A long move carries a local profile: equal cells along a line or samples along a fitted arc, so a line that bridges
only in its middle is coloured only there. A cell is at most a quarter bead or 0.05 mm long, whichever is more, for
top and bottom surfaces and external bridges, and at most a bead or 0.1 mm, whichever is more, for walls. The same spacing applies
to fitted arcs, subject to the profile sample limit.

## G-code tags

Both tag dialects are supported: `; OVERHANG: ` for Bambu-style G-code, `;OVERHANG:` for the others
(`GCodeProcessor::Reserved_Tags` and `Reserved_Tags_compatible`). Each side uses the dialect of its own printer: the
generator writes the one of its G-code writer, the pressure equalizer is given the same one, and a processor reads the
one of its machine. The inline markers below are spelled alike in both but for spacing, so a marker is found in either.

- `OVERHANG: <percentage>`: the scalar value of the following moves, rounded to one decimal and written without
  trailing zeros (`50`, `12.5`), when it changes and again on entering each measured role. A move with a profile
  carries its largest cell or sample.
- `OVERHANG_Z_DISTANCE: <mm>`: the distance between the slice planes of the layer and its reference layer, the
  denominator of the angle. Zero, or a file without it, falls back to the extrusion height.
- `OVERHANG_LINE: <total>,<offset>,<values>` and `OVERHANG_ARC: ...`: a profile in chunks, each a comment line with
  about 96 characters of values. `<total>` is the number of cells of a line or of samples along an arc (2 to 65536),
  `<offset>` the first one in the chunk, and each value is `<percentage>` or `<percentage>*<count>` for a run of equal
  ones. Chunks arrive in order and must cover the whole profile.
- `OVERHANG_LINE_APPLY` / `OVERHANG_ARC_APPLY`: an inline marker, after a space, on the motion the profile belongs
  to. A profile applies only to the next move, and only when that move carries the marker of its kind; any other move
  drops it. The moves are G0 to G3 and the commands the processor runs as G1 (firmware retraction G10 and G11, and
  G28); a line profile binds only to a G1, so a marked G0 drops it, even one that extrudes. Feedrate-only lines are
  skipped, and other commands, such as G29, leave the profile pending. A scalar
  `OVERHANG:` tag drops it too. So a removed or inserted move cannot carry a profile to an unmarked one. The marker
  does not name its move, though: a marked move moved after another move's profile reads that profile.

Adaptive pressure advance reads the speed on the line right after its `PA_CHANGE` tag and takes an XY move with an `E`
anywhere on its line, comment included, for an extrusion. So no metadata stands between that tag and the speed, and a
move that extrudes nothing, such as the inward move before an outer wall or a wall with a flow ratio of zero, gets
neither a value nor a marker.

Uniform data writes only the scalar tag. The pressure equalizer and the fan mover keep the marker on every piece of a
move they split, and the processor extends the profile over the collinear pieces. In a spiral height range the connector
inserted before a profiled extrusion carries no marker. The profile follows the connector and stays with its move.

## Processor and preview

`GCodeProcessor` validates every number, run and chunk. An invalid profile falls back to the scalar value, and an
invalid scalar tag reads 0 %. It stores profiles as runs (`GCodeProcessorResult::OverhangRuns`), so a crafted
`value*count` cannot allocate per cell. `has_overhang_metadata` is set by a valid scalar tag, or by a profile bound
to a stored extrusion. Each `MoveVertex` carries `overhang_percentage`, `overhang_width_ratio` (the line's width over
the distance between the slice planes) and `overhang_profile_id`.

The preview (`libvgcode::EViewType::Overhang`) is offered only for G-code with metadata. It shows either the share in
percent (0 to 100 %) or an angle, `atan(0.01 * percentage * overhang_width_ratio)`, on a linear or logarithmic scale.
The angle uses the commanded width even at intermediate speed vertices, whose display width may be
interpolated from the preceding move. N/A lines are grey. The position marker and the properties table read a line's largest value.
**Hide supports** defaults to off. It filters support material, transitions and interfaces only in the Overhang view.
Switching views preserves the option and the individual feature visibility settings.

## Limitations

- Walls are compared with the model's slice outline, not with deposited material, and support does not count.
- Only the external wall's angle is the face angle. An inner wall reads the angle of its own outer edge, which is
  smaller. Top and bottom surfaces and external bridges read an equivalent angle derived from the unsupported width.
- The angle saturates in a step: a top surface, bottom surface or external bridge reads 90° once fully
  unsupported, a wall at the cap. Walls past 100 % all read 100 % in percent.
- The logarithmic scale spreads small values over most colours, so steep angles share the last ones.
- A wall over a gap in the lower outline ramps to 100 % within a width of each edge of the gap, while an external bridge over the
  same gap reads the share of its cross-section with no material below: 100 % only where the whole section misses the
  material, 50 % for a bead running along the middle of a gap half its width. The two definitions differ there.
- A fitted arc shows the largest value of each planner chord it is drawn with.
- Every move of every G-code in the preview is 12 bytes larger in the processor result and 8 bytes larger in
  `libvgcode::PathVertex`, with or without metadata. The metadata makes the G-code larger and slicing slower.
