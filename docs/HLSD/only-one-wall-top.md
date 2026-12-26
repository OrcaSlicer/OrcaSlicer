# Only one wall on top surfaces — High Level Design

## Purpose and scope

`only_one_wall_top` leaves a single wall, the outer one, where a layer has a top surface, so the top fill runs up
to the outer wall instead of stopping at a band of inner walls. The topmost layer of an object, which is all top
surface, is printed with one wall. Below it, the perimeter generators find the top surface of each island and deal
with the inner walls that run over it.

The option needs a top shell to act on. With `top_shell_layers` at 0 the top surfaces are retyped as internal (see
`LayerRegion::prepare_fill_surfaces()`), so `has_top_shell_layers()` switches the option off and the GUI hides it.
Two options are its bottom counterparts and need bottom shell layers in the same way: `only_one_wall_first_layer`
thins the first layer to one wall, and `only_one_wall_bottom` does for the bottom surfaces above it what this option
does for the top ones (see [Bottom surfaces](#bottom-surfaces)).

A top surface is the part of an island that the next layer leaves uncovered. Bridges keep their walls, and a top
surface narrower than `min_width_top_surface` next to the geometry above is not treated as top, so the steps of a
slope keep their walls.

## Two strategies

What happens to the inner walls depends on whether the top fill can take their place
(`top_fill_replaces_inner_walls()`).

- **Rerouting.** With `top_surface_expansion` at 0 or `top_surface_density` at 0%, the inner walls are generated
  on the part of the island that is not top surface only. They stop at the top surface and run along its edge, so
  every feature rising from a top surface is ringed by inner walls. Projects that do not use the expansion get
  this result. The classic generator leaves out the islands of the next layer too narrow for two walls on each
  side, such as thin lettering: the threshold merges their strokes and the gaps between them into blocks, so their
  walls would run across the top surface instead of under the letters. It does so only on an island with a top
  surface wider than the threshold: one without keeps the walls it has with the option off, as the steps of a ridge
  do.
- **Removal.** With both set, the walls are generated on the real geometry, as with the option off, and the inner
  walls that run over the top surface are then removed. `detect_surfaces_type()` grows the top surface by
  `top_surface_expansion` under the features rising from it, inside the island less one wall, so the top fill runs
  on under those features instead of being cut up by the walls that rerouting would put around them.

Crossing zero with either setting switches between the strategies, so it regenerates the walls; other changes to
them only redo the fill steps.

## Which walls run over the top

The walls are generated before the surfaces are typed, so the perimeter generator works from the real top surface,
never from the expanded one.

A wall runs over the top by the length of its centerline that lies inside the top region (`over_top_length()`).
Testing its vertices is not enough: a straight wall along a ledge crosses the top between two vertices that both
sit under the geometry rising at either end of the ledge. A wall whose bounding box misses the region is skipped
without any clipping.

The classic generator's region is the area the top fill takes (`top_fill_area()`): the top fills grown by half the
outer wall spacing, to meet the outer wall, which is exactly what becomes the top fill later. The not-top
complement that `split_top_surfaces()` returns does not do: when gap fill is on it counts as not top the band
within one outer wall spacing of the outer wall, which the rerouting strategy leaves to gap fill. With the precise
outer wall off, or a wall order other than inner/outer, and equal wall spacings, the first inner wall lies exactly
on the inner edge of that band. Measured against the complement it never runs over the top, while the top fill
covers it along a whole exposed edge.

## Classic walls

A classic wall is a closed loop, printed as an `ExtrusionLoop` with its seam, place in the wall order, overhang
detection and fuzzy skin, so it is kept or dropped whole:

- a wall with nothing over the top is kept;
- a wall that only grazes the top, by less than two wall widths, is kept whole, and the band it covers is withheld
  from the top fill so the fill is routed around it;
- any other wall is dropped.

The band a dropped wall covered outside the top region goes to the fill surfaces, so nothing is left void, and the
gaps inside the region are removed from the gap fill. Those fill surfaces are typed later like any other: top fill
where the expansion reaches, internal solid infill with Ensure vertical shell thickness at All, sparse infill with
the other settings.

A dropped loop loses its parts outside the top surface as well. When a loop runs both over a ledge and under the
geometry rising from it, the walls under that geometry go for that layer, and a small top patch crossed by long
loops drops them all.

## Arachne walls

Arachne walls can be open lines, so `clip_inner_walls_over_top()` cuts them instead of dropping them, and the walls
under geometry that keeps rising stay. Each line is measured the same way against Arachne's top region. A line with
nothing over the top is kept and one wholly over it is dropped. Any other line is clipped against the region grown
by half a wall width, because the rounded end of a bead reaches half a width past its endpoint. Clipper treats the
line as open, so it also cuts a closed loop at its start vertex and may reverse pieces; pieces sharing an endpoint
are stitched back together, and pieces shorter than a wall width are dropped. A clip that would remove less than
two wall widths, about the pull-back of one crossing, keeps the line whole and withholds its footprint from the top
fill instead. Argentum walls go through the same steps.

The inner walls are numbered after the single outer wall. Arachne's single-wall pass may widen two beads to fill a
wall narrower than three outer walls, which leaves no room for the inner walls outside the top surface. When its
outer walls run more than a tenth of an outer wall width away from the full pass's, for more than a wall width
outside the top surface, the full pass's outer walls and the area inside them are used instead.

## Bottom surfaces

A bottom surface is the part of an island that the layer below leaves open: the underside of a part or a ledge
printed on supports, such as parts stacked with support interfaces between them. The walls are generated before
the supports, so a bottom surface over nothing, a bridge or an overhang, looks the same and loses its inner walls
too. Bridges are not left out, as they are from the top surfaces, because a bottom surface above the first layer is
a bridge wherever nothing supports it. The one wall threshold applies as for the top: each layer of an overhanging
slope has a bottom surface as wide as the slope steps out, narrower than the threshold except on a nearly
horizontal slope, so slopes keep their walls.

The bottom surfaces go through the same code as the top ones, merged with them into one region per island: the
classic generator drops the loops over it whole (`split_bottom_surfaces()` mirrors `split_top_surfaces()`), and
Arachne cuts its walls out of it. Bridges are common, so the classic limit described under
[Classic walls](#classic-walls) shows more often than for the top: the bridge over a window drops, for that layer,
the inner loops of the whole wall around it. The walls over a bottom surface are always removed, never rerouted. Its fill
always takes their place: the bottom surface density cannot reach 0%, and the freed space is typed as bottom
surface or bridge like the rest of the surface. Arachne takes the single wall route only on an island that has a
bottom surface, so the others are not generated twice.

A bridge has to end on support, and where the support under its edge is no wider than the walls, a thin wall carrying
a bridge, the wall straddling the edge keeps the fill off it. Arachne grows the bottom surface by half a wall before
the cut, which then takes that wall, and not the one behind it on the support. The cut also takes a wall whose bead
only overlaps the grown surface, so the fill takes the whole footprint of every wall it removes there; the bridge
expansion into the sparse infill carries the bridge over that footprint, onto the support. A classic loop dropped for a
bottom surface leaves its band to the fill as for the top: internal solid infill with Ensure vertical shell thickness
at All, sparse infill with the other options, which leaves a strip next to the outer wall unfilled where the support is
narrow. Bottom surface expansion fills it.

`only_one_wall_bottom` leaves the first layer, all bottom surface, to `only_one_wall_first_layer`. Extra
perimeters on overhangs still fill the overhangs they act on.

## Constraints

- A kept inner wall is never under the top fill; a wall that grazes the top has the fill routed around it, and
  `expand_merge_surfaces()` keeps the fills on both sides of a rerouted wall apart when it closes the gaps in them.
- With the option off nothing changes, and without a top fill to take their place the inner walls are rerouted.
- Classic walls are dropped whole, Arachne walls are cut. Cutting classic walls would need open inner walls through
  the loop pipeline, with a start and an end at every cut.
- The cost is one clip per inner wall whose bounding box meets the top region, on islands with a top surface below
  the topmost layer. `only_one_wall_bottom` adds one difference with the layer below per island, and Arachne's
  second wall pass on the islands that have a bottom surface.
