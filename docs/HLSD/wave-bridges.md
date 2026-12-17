# Wave bridges — High Level Design

The wave patterns of external bridges (`bridge_pattern`) fill the underside of a bridge or
an overhang with lines that spread from where it rests on the layer below. Every line runs
beside the one before it and melts into it, so the lines can reach out into the air from
one side, where a line between two supports is not possible.

The method is the wave overhang of Janis A. Andersons, which builds on the arc overhangs of
Steven McCulloch. The code is adapted from
[OrcaSlicer-WaveOverhangs](https://github.com/dennisklappe/OrcaSlicer-WaveOverhangs) by
Dennis Klappe, where waves are a mode of the walls with settings of its own. Here they are a
fill like any other, so the surface, its anchors over the layer below, its speed, flow ratio,
density and cooling are those of every external bridge.

## The lines

`FillWave` takes the edges of the surface that lie over the slices of the layer below as the
first front, and steps out from it with round offsets inside the surface until it is full.
The outline of each step inside the surface is the next front, so a front never lies farther
than one spacing from those before it, on any shape and around holes. All the pieces of a
front print before the next one, even where that takes travels between them: a front that
closes behind a hole needs both of its sides. Where no edge is supported, all of them are
the first front.

Two waves can meet, or the last one end short of a wall, with less than a spacing between
them. Where that leaves more than 0.65 of a spacing open, lines along the middle of the gap
fill it, printed last.

Wave prints each line on its own, all in the same direction. Wave Zig Zag joins the end of a
line to the start of the next one where they are near.

## Flow and spacing

A line in the air is round, whatever the layer height, so its flow comes from the bridge line
width and not from the layer, as with thick bridges. Lines only hold on to each other when
they lie closer than they are wide. At 100 % bridge density and flow a 0.4 mm line gets
0.15 mm³ per mm every 0.35 mm, the values of the wave overhang research, and other widths
scale from there.

## Print order

`GCode::extrude_infill` prints the waves of an island before its walls. The walls of an
overhang hang in the air as well, and the waves are what they can hold on to. Everything else
keeps its order.
