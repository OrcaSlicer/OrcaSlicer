# Toolchange ordering — High Level Design

## Purpose and scope

A layer of a multi-filament print prints its filaments one after another, and every change of
filament costs a flush and time. `ToolOrdering` decides, for each layer, in which order its
filaments print (`LayerTools::extruders`). `GCode::process_layer` prints the layer one filament at
a time in that order, and the prime tower plans its tool changes from it.

The order serves a different goal depending on the layer and the settings: the least flushing by
default, the same sequence on every layer with Cyclic ordering, bed adhesion on the first layer,
and the user's own sequence where a plate asks for one. This document covers that order. Which
filaments a layer needs, how filaments are grouped onto the nozzles of a multi-nozzle printer, and
flushing into objects are touched only where they shape it.

## Which order a layer gets

`ToolOrdering::reorder_extruders_for_minimum_flush_volume` asks `get_custom_seq` for a fixed
sequence for each layer. The first of these that applies wins:

1. The first layer keeps the order set for it before the reorder, see [The first layer](#the-first-layer).
   This holds when the ordering starts with no filament loaded, as it does for a print by layer.
2. A range of the plate's "Other layers filament sequence" that holds the layer. Where ranges
   overlap, the later one wins.
3. Cyclic ordering, on every layer but the first unless `toolchange_cyclic_first_layer` is on.
   `toolchange_cyclic_reduce_purge` changes the order inside a layer where several lanes feed one
   toolhead, see [Cyclic](#cyclic).
4. Otherwise, the order with the least flushing.

A fixed sequence is used as it is, across the extruder groups described below.

Changing `toolchange_ordering`, `toolchange_cyclic_order`, `toolchange_cyclic_first_layer`,
`toolchange_cyclic_reduce_purge` or a plate's sequences plans the prime tower and the skirt and
brim again, without slicing again.

## Default: least flushing

Each change costs the volume of `flush_volumes_matrix` for the pair of filaments, times
`flush_multiplier` (`flush_multiplier_fast` in fast purge mode), when the printer flushes at every
change: a single extruder multi-material printer, a Type 1 prime tower, or a toolhead that flushes
between its own filaments. Otherwise every change costs `prime_volume`, so the order only saves
changes.

A layer starts from the filament the layer below ended with. `get_extruders_order` finds the
cheapest order exactly for up to 20 filaments, and greedily above that. When the layer and the next
one use at most 5 filaments of an extruder each, it also weighs the next layer's filaments, so the
layer ends with a filament the next one can start with. A layer therefore usually starts with the
filament already loaded, and with two filaments on every layer the order alternates from one layer
to the next.

A printer with several extruders orders the filaments of each extruder (`filament_map`) on their
own. A layer prints first the group of the extruder the layer below ended on, then the others, so
it changes extruder as few times as possible. A toolhead that flushes between its own filaments is
ordered nozzle by nozzle, without looking at the next layer
(`reorder_filaments_for_multi_nozzle_extruder`). A printer with a per-layer filament selector plans
the grouping and the order together for each range of layers.

## Cyclic

Cyclic ordering prints each layer's filaments in one fixed sequence: ascending filament numbers,
or `toolchange_cyclic_order`, 1-based filament numbers separated by commas. Entries that are out of
range, repeated or not numbers are dropped, and filaments the sequence leaves out follow it in
ascending order. Most layers then start with a tool change, which flushes more but gives each
layer more time to cool.

`toolchange_cyclic_reduce_purge` is for printers where several lanes feed one toolhead, see
[machine-topology.md](machine-topology.md). The toolheads still print in the same order on every
layer. A toolhead that prints several of its filaments on a layer starts with the one it already
holds.

Example: filaments 1 and 2 share a toolhead. Without the setting every layer prints 1 then 2, so
the toolhead changes lane twice a layer. With it the layers print 1 then 2, 2 then 1, and so on, so
it changes lane once a layer. Filaments 1 and 2 then do not print at the same point of every layer,
which can show as banding on them. On other printers the setting does nothing.

The settings tab shows the cyclic options only while Cyclic is selected. It shows
`toolchange_cyclic_reduce_purge` only when `lane_feeds` also puts several lanes on one toolhead.

## The first layer

When the ordering starts with no filament loaded, `generate_first_layer_tool_order` orders the
first layer for adhesion before the reorder. For each filament that prints walls there
(`outer_wall_filament_id`), it takes the smallest island that filament prints on each object's
first layer, leaving out islands too thin to survive an inward offset of 0.2 line widths, and
orders the filaments from the largest such island to the smallest. The filament with the smallest
features prints last, so the travels and tool changes that follow it cannot knock those weakly
anchored parts loose. Filaments that print no walls there follow.

The plate's "First layer filament sequence" (`first_layer_print_sequence`) replaces that order
when it names at least as many filaments as the layer uses. `toolchange_cyclic_first_layer`
replaces either with the cyclic sequence, for prints that need the same sequence on every layer.
This first layer is not reordered for flushing, not even with `toolchange_cyclic_reduce_purge`. It
is printed slowly and hot, so the cooling time Cyclic gains does not help it either.

## Plate sequences

The Plate Settings dialog sets "First layer filament sequence" and "Other layers filament
sequence", each Auto or Customize. A customized first layer is `first_layer_print_sequence`, a
list of filament numbers. The other layers are `other_layers_print_sequence`, groups of a first
layer, a last layer and the filament numbers, with `other_layers_print_sequence_nums` giving the
number of groups. A count that does not divide the values counts as no custom sequence.

## Other adjustments

- A dedicated prime tower filament (`wipe_tower_filament`) joins every layer with a prime tower
  partition, and the layers are ordered again.
- After each reorder, `enforce_mixed_component_order` keeps the component filaments of a mixed
  colour in their order within the layer. The orders that the lane layout advice compares keep it
  too.
- Printing by object builds one ordering for each object.

## Walls, infill and flushing

`process_layer` runs the walls and infill passes of each filament's turn on their own. When a
region's walls and infill use different filaments, the layer's filament order decides which goes
down first, not Print infill first, which the ordering never reads; see
[infill-first.md](infill-first.md).

Flushing into objects, which is planned with the prime tower, moves extrusions into another
filament's turn, and `ensure_perimeters_infills_order` uses the layer's first and last non-soluble
filaments to keep each region's walls and infill in their order across those turns.
