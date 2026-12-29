# Fine layers — High Level Design

## Purpose and scope

Fine layers print the outer surface of a part in several thin passes per
layer, the fine layers, while the walls and the infill behind it keep the layer
height. A layer of 0.2 mm with a fine layer height of 0.05 mm gets four passes,
each following the outline of the
model at its own height, so the surface shows the steps of a 0.05 mm print for
little more than the print time of a 0.2 mm one.

It is switched on by `fine_layer_height`, the target height of one pass.
This is a region setting, so it can be set for a whole print, an object, a part,
a modifier volume or a painted modifier (see
[painted-modifiers.md](painted-modifiers.md)). The default of 0 disables it, and
no code path of the feature runs.

A whole object or a whole height range that should be printed fine, infill
included, is the job of the object layer height, the height range modifiers and
the variable layer height. Fine layers only ever produce a solid fine skin.

## Passes

A layer of height `H` in a region with a pass height `h` is printed in
`N = round(H / h)` passes of height `H / N` (`fine_layer_pass_count()`).
A pass is never thinner than 0.02 mm, and `N = 1` leaves the layer as it is.
With a variable layer height, `N` is chosen per layer.

The settings page and the object settings round the fine layer height the user
enters to the height the passes really get, `H / N` to three decimals
(`fine_layer_rounded_height()`), and say so in a message, as for a value out of
range. A height too large for two passes is lowered to `H / 2`. The rounding uses
the layer height of the print or the object; slicing rounds again for every layer,
so the stored value stays valid when the layer height changes.

`fine_layer_flow_ratio` scales the flow of the passes, on top of the filament,
object and wall flow ratios, for printers that under- or over-extrude thin
lines. Over a scarf joint it fades out with the height of the wall, from full at
the height of a pass to none at the layer height, so the flow does not jump
where the ramp ends.

The first layer, the layers shrunk by the elephant foot compensation, spiral
vase prints, the layers of a spiral vase height range and belt printers are not
refined. A region with fuzzy skin or
without walls keeps its layer height.

## Geometry

The layers of the object are sliced, classified and filled as always.
The fine layers are made at the end of the perimeter step
(`PrintObject::apply_fine_layers()`), on finished walls:

1. The printable volumes are sliced once more at the middle of each pass
   (`PrintObject::slice_printable_at()`), with the XY size compensation of the
   object. These are the pass outlines.
2. `Layer::apply_fine_layers()` works out the *fine zone* of the layer: what any
   pass outline covers, less the *core*.
3. The walls, gap fill and fill area of the layer are removed from the fine
   zone, and each pass fills its part of the zone with concentric lines from its
   own outline inwards.

The core is where the layer keeps its own extrusions. It starts behind the outer
wall of the layer, so the inner walls keep the layer height. Only where the outer
wall of a pass would run over an inner wall, by more than a quarter of a wall
width, is that stretch cut out of the core. The decision is local: a slope on one
side of a layer leaves the inner walls of its other sides alone. This one rule
covers the cases:

| Geometry | Fine zone |
| --- | --- |
| Upright wall | The outlines coincide: the passes replace the outer wall only. |
| Outline moving outwards (the passes lie further out the lower they are) | The zone widens outwards and the passes fill the steps in front of the inner wall. |
| Outline moving inwards (an overhang, a flaring bow) | The stretch of the inner walls the lower passes run over is cut out and printed by the passes; the rest of the inner walls keep the layer height. |
| Feature too thin for a core | The passes print all of it, solid. |

Because the core lies inside every pass outline, no thick line of the layer can
stick out of the fine surface.

On a partially refined slope, the fine zone extends outside the nominal slice
to reach the lower passes. Only actual neighbouring regions limit this growth.
The safety margin added when joining the layer slices belongs to no region.
Near a dome's crown the outward reach can grow to 2 mm.

With `fine_layer_min_step` above 0, a layer is refined only where it
leaves a visible step: where the outlines of its passes lie at least that far
apart, as on slopes and domes, through the depth of the walls there. Gaps of
less than a millimetre between such stretches are refined too, so that joints
do not pile up on a curved outline. Upright walls keep the layer height, which
saves the time of printing their outer wall several times for no visible gain.
The ends of a refined stretch are ordinary joints.

A line of a pass takes the place of a wall of the layer: it is as wide as that
wall's spacing plus the mean overlap of a thin and a thick line, which keeps the
outer face on the outline and the inner face against the first wall of the core.

Where a feature is too thin for a loop of these lines, the passes follow the
walls of the layer instead, at a pass's share of their height and flow. The same
goes for features the Arachne wall generator or the detection of thin walls fill
with lines of varying width, and for small narrow areas such as the strokes of
small text, which the classic wall generator prints with a slimmer outer wall. A
loop of constant width would leave out the first and overfill the others.

Regions refined into the same number of passes with the same outer wall filament
are refined as one, with the flows of the first of them. The pass count of a
layer is decided per region, but the depth of the core is decided per layer for
all of these regions together.

Regions of different filaments are refined separately, each with passes of its
own, so that every colour of a multi-material part prints its own fine layers.
Where two of them meet on a slope, they share the steps in front of the outline
halfway. A region whose outer wall filament is a mixed one printed in sub-layers
keeps its layer height, as a layer cannot be split both ways.

### Joints

Where a refined region ends on a wall that carries on at the layer height, the
fine lines and the thick wall meet in a joint. The fine lines can run
`fine_layer_joint_overlap` (0 by default) into the thick wall, to fill the
gap its rounded end leaves next to the thin passes. The overlap and scarf
extensions are confined to the stretches of the coarse contour that meet the
fine zone.

Only walls of the same outer wall filament are joined. At the border to another
filament, the fine lines and the walls both end square, as at any colour border.

With `fine_layer_scarf_length` above 0 (2 mm by default), the joint is a
scarf:

- The top of the layer is one line. The open stretches of the top pass are
  spliced with the walls of the layer they meet into one loop or line
  (`splice_top_passes()`), so there is no start or end at the joint.
- Over the ramp, the wall of the layer rises from the height of a pass to its
  own, linearly where it runs into the fine zone and as u^0.8 with a bump of
  up to 10 % where it leaves it, to pre-pressurise the nozzle. Which of the two
  a stretch of the wall takes is decided piece by piece, in the direction it is
  printed, as a wall between two joints both leaves and enters a fine zone. The
  walls are ramped after splicing, which may turn them round, and a ramped open
  wall is never reversed.
- Under it, the lower passes run on as a wedge: pass k of N ends
  `L · ((N − k) − h_min / h) / (N − 1)` past the fine zone, and its top follows
  `min(k·h, max((k − 1)·h + h_min, (N − 1)·h·(1 − u / L)))`, printed as a Z
  contoured path whose flow follows its height. The wedge and the ramp add up
  to the height of the layer everywhere.
- A pass that ends in the tip of the wedge always retracts there, and wipes
  0.35 mm inwards, square to its end and at the height of the tip, as the wedge
  rises behind it. Only then does the nozzle rise to travel.
- `fine_layer_joint_speed` sets the speed of the wall of the layer over
  the ramp, where its section, and with it its flow at a given speed, grows
  from that of a pass to its own. *Flow limited*, the default, prints the whole
  ramp at one speed: no faster than the fine layers on one side or the wall of
  the layer on the other (within the maximum volumetric speed of the
  filament), and no faster than lets the flow rise at the extrusion rate
  smoothing slope, or 300 mm³/s² where that is 0. Over a ramp of length `L`
  gaining `ΔA` of section, that is `v ≤ sqrt(slope · L / ΔA)`. The flow then
  changes with the section only, and the printer accelerates to the speed of
  either side on a line of one section, which pressure advance follows. This
  matches the flow of printing the fine layers, the ramp and the wall at one
  speed, while each side keeps its own speed. *Separate* prints the
  ramp at the fine layer speed, and the wall past it at its own.

### Helices

With `fine_layer_helical`, the passes of an island whose fine layer is a
single closed outer loop in every pass are printed as one helix instead of
separate loops: a flat turn on the layer below, a turn that ramps the flow up as
it rises off it, one turn for each further pass, and a flat turn at `print_z`
that ramps the flow down. The bottom and the top of the layer stay flat and the
volume is that of the passes, but the passes have no seams. Each turn follows
the outline of its pass, opened at the point closest to the back of the top one.
The helix is one more loop of travel than the passes, so it is about quality,
not time. Islands with wider fine zones or joints keep flat passes.

Where the top pass lies further in than the layer, the passes leave the top of
the layer under `print_z`. `Layer::fine_layer_lowered` records these areas, and
the ironing leaves them out, as there is no top surface there to iron.

### Z contouring

Z contouring bends the walls and top surfaces printed at the layer height. The
passes stay flat, and so do the walls of the layer thinned over a joint.

## Data

`LayerRegion::fine_layer_passes` holds the passes, lowest first, each with its
offset under `print_z`, the top one at 0. None of them is part of
`LayerRegion::perimeters`: the seams of their loops are looked up by position on
the walls of the layer.

All lines of a pass carry wall index 0, so all of them are printed with the
outer wall filament. Each line records the island of the layer it belongs to.
A helix is stored as a pass whose extrusions are its turns, each with its own
offset under `print_z`; its top turn replaces the top pass of that island.

## G-code

The passes are not layers. `GCode::process_layer()` prints the passes of an
object at the start of that object's extrusions on the layer, lowest first over
all regions and the top one last, by lowering the nominal Z the way the
mixed-colour sub-layers do, and then prints the layer as usual. Nothing of the
layer stands next to a pass when it is printed, and the fine layers already stand
at `print_z` when the thick ones are printed beside them. Within a pass the lines
go nearest first, and an open line starts from its end nearer to the nozzle, so
that the passes of a stretch go back and forth.

With `fine_layer_chain_passes`, the passes of the regions with the option
are printed after the others, island by island, all passes of one island lowest
first before the next island.
Only the first pass of an island starts with a lift; the next pass starts at the
seam where the last one ended. This saves the travels between the islands for
every pass. The nozzle goes down once per island, onto an island where nothing of
the layer is printed yet.

With `fine_layer_z_from_above` (on by default), a pass printed above the
one before is reached from 0.1 mm above it, as a layer is, so that play in the Z
axis does not change the heights of the passes against each other. The passes
are compared by their heights, not by where the nozzle is, and the nozzle rises
during the travel, after the retraction and the wipe at the end of the pass
before.
`fine_layer_fan_speed`, a filament setting next to the other fan speeds, gives
the passes a fan speed of their own (-1, the default, keeps the fan speed of the
layer): the G-code marks them with `;_FINE_LAYER_FAN_START S<speed>` and
`;_FINE_LAYER_FAN_END`, and the cooling buffer applies it where no overhang or
internal bridge fan speed is asked for, as these take precedence.

`fine_layer_wall_overlap` scales how far the passes reach into the inner wall,
which is printed after them and presses against them.

A travel from a fine layer shorter than `fine_layer_travel_without_retraction`
(5 mm by default) goes without a retraction, a wipe and a Z hop: on thin passes,
the restart after each retraction shows as a seam. A pass ending in the tip of a
scarf wedge retracts all the same.

A wall thinner than a refined layer, which is a pass or the wall of the layer
thinned over a scarf, is printed as a fine layer whatever region it belongs to: the
top pass is spliced into the wall of the region it meets, which is not refined
itself. It is printed with `fine_layer_speed` and
`fine_layer_acceleration` of the refined region of the layer, whatever
region it belongs to, unless they overhang. A fine layer gets the
overhang speed and fan of the wall of the layer it replaces: each of its points is
measured from the nearest point of the outline of its layer against the layer below
(`FineLayerBoundaries`), and judged with the width of the outer wall of the layer
rather than its own. The passes of a layer and the turns of a helix lie at
slightly different places, and the outer and inner lines of a pass differ in
width, which would each tip the speed and fan their own way; judged as the wall
of the layer, all of them print alike over the same stretch of the outline. Only
where a higher pass reaches past the corner of a lower one does it print that
corner on its own.
At 0 the speed and acceleration follow the outer and inner wall values. With
volumetric speeds, that is the speed the wall has at the full layer height: worked
out from the small section of a pass, the same flow would print it several times
faster than the wall it replaces.

Consequences:

- no layer change, layer-change G-code, timelapse or layer number for a pass;
- the cooling logic sees a layer and its passes as one layer;
- the prime tower is not affected, as no layer and no tool is added.

Tool ordering registers the outer wall filament for a layer region that holds
passes even when it has no other walls, and the object is then visited with that
filament although none of its islands has extrusions for it.

A painted modifier that sets a fine layer height refines walls only: unlike
other painted modifiers, its paint on faces looking up or down is not carried
through the top and bottom shells.

## Known limitations

- The feature is experimental until the strength of the joints is measured.
- Supports are generated from the layers, not from the passes.
- With several filaments on one object, a filament printed before the outer
  wall filament may lay thick walls next to where the lower passes follow. This
  goes for every colour border: the passes of the second colour are printed when
  the first colour already stands at `print_z`.
- A fine zone that is not a whole number of lines deep leaves up to half a line
  of gap or overlap at the core.
- A flat top or bottom inside a layer, where the outline of one pass lies more
  than 2 mm past that of the next, is left to the top or bottom infill of the
  layer: only the outer wall along it is refined, so that surface keeps the
  layer height.
- The outlines of the passes are not changed by "make overhangs printable".
