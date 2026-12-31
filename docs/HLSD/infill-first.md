# Print infill first — High Level Design

## Purpose and scope

Two process settings decide whether an island prints its walls or its infill first on a layer:
`is_infill_first` (Print infill first, Advanced) and `first_layer_infill_first` (Print infill first on
first layer, Expert). Both are off by default.

Walls first works best in most cases. Infill first lets walls over a steep overhang lean on the
infill beside them, at the cost of the infill pushing the external wall outwards where it touches
it and showing through thin external surfaces.

Both settings decide the order of the extrusions in the G-code, not their paths. "Infill" means
everything in a region's fills: sparse and solid infill, top and bottom surfaces, bridges and gap
fill, which `Layer::make_fills` adds to the fills. Ironing always comes last. Supports build their
walls and infill in an order of their own and read neither setting.

## Order within an island

`GCode::process_layer` groups a layer's extrusions by filament, then by island (`lslices`). For each
island it runs these passes, each over all the island's regions:

1. Wave bridges (collections marked `print_before_walls`), whatever the setting: the walls around
   them hold on to them, see [wave-bridges.md](wave-bridges.md).
2. The walls of the regions that print walls first.
3. The infill of all the regions.
4. The walls of walls-first regions that `unsupported_wall_last` held back because they lie
   entirely in the air (`print_after_infill`), now that the infill can anchor them.
5. The walls of the regions that print infill first.
6. Ironing.

On an I3 printer without a prime tower, the traditional timelapse snapshot goes between the
walls-first pass and the infill of the first island that has infill.

The setting belongs to a region, so modifiers can give one island regions with different values.
All of the island's infill then prints between the two groups of walls. `Layer.cpp` merges regions
into one perimeter pass only when they agree on both settings, so each region's walls keep their
place.

## The first layer

`GCode::extrude_perimeters` decides which wall pass a region's walls belong to. On the first layer
they go in the walls-first pass unless both `is_infill_first` and `first_layer_infill_first` are on;
on every other layer `is_infill_first` alone decides.

Walls first is the default there for bed adhesion: the outline goes down on a clean bed, before the
bottom surface presses against it. `first_layer_infill_first` gives the first layer the same order
as the others. Global fill is one reason to want it: its travels cross the holes of the bottom
surface, and walls already printed around them can get dragged over or oozed on. It does nothing on
its own, so the settings tab shows it only while Print infill first is on.

The first layer is the one printed on the bed: layer 0 with its bottom at z 0. An object on a raft
has no such layer, so `is_infill_first` applies to all of its layers.

## Filaments

A layer prints one filament at a time, and each filament's turn runs the passes above with only that
filament's extrusions. When a region's walls and infill use different filaments, Print infill first
does not decide which goes down first: the layer's filament order does, and that order, set by
`toolchange_ordering`, reads neither setting. The Default ordering starts each layer with the last
filament used, so the order can change from one layer to the next. Cyclic keeps one order on every
layer, and on the first layer only with `toolchange_cyclic_first_layer`. See
[toolchange-ordering.md](toolchange-ordering.md).

## Tool changes

Flushing into objects (`flush_into_objects`, `flush_into_infill`), which is planned with the prime
tower, or at export without one (`prime_into_infill_volume`), moves extrusions to another filament's turn on the layer.
`WipingExtrusions::mark_wiping_extrusions` marks first the feature that each region prints first,
then the other. `ensure_perimeters_infills_order` then moves those that could
have taken a flush but did not to the layer's first or last non-soluble filament, as the region's
order needs, so the order holds across tool changes.

Priming without a prime tower is the exception: when the infill whose walls are printed holds less than
`prime_into_infill_volume`, `Print::plan_prime_into_infill` also takes infill ahead of its walls, because
the new filament would otherwise start on a visible part. It never does so on the first layer.

Both read `is_infill_first` on every layer and do not know the first-layer rule. On a multi-material
first layer that flushes into an object, an infill-first region's flushed infill can therefore go
down in an earlier filament's turn than its walls while `first_layer_infill_first` is off. Within
each turn, walls still come first.

## Settings and compatibility

Both are region settings, so objects, parts and modifiers can override them. Changing either one
reslices the object: region settings with no invalidation of their own invalidate every step, which
also covers the region merging in `Layer.cpp`.

Older Bambu Studio profiles kept both orders in one key, `wall_infill_order`. The JSON loader sets
`is_infill_first` for its `infill/...` values, and `handle_legacy` turns the wall part into
`wall_sequence`.

`first_layer_infill_first` is off by default, so a profile or project saved without it prints walls
first on the first layer.
