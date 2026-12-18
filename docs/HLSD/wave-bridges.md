# Wave bridges — High Level Design

The wave patterns of external bridges (`bridge_pattern`) fill the underside of a bridge or
an overhang with lines that spread from where it rests on the layer below. Every line runs
beside the one before it and melts into it, so the lines can reach out into the air from
one side, where a line between two supports is not possible.

The method is the wave overhang of Janis A. Andersons, which builds on the arc overhangs of
Steven McCulloch. The code is adapted from
[OrcaSlicer-WaveOverhangs](https://github.com/dennisklappe/OrcaSlicer-WaveOverhangs) by
Dennis Klappe, where waves are a mode of the walls with settings of its own. Here they are a
fill like any other, so the surface, its anchors over the layer below, its flow ratio,
density and cooling are those of every external bridge. Only the speed has its own setting.

## The lines

The shape of the waves is that of the line where the support ends, not of the outline of the
surface, so a straight ledge gets straight lines. `FillWave` splits the surface into the part
over the slices of the layer below and the part in the air. The first front lies over the
support, as far from the air as the surface goes, and the next ones step towards the air at
even distances from it. Past the edge of the support each front is a round offset of the one
before it inside the surface, so it never lies farther than one spacing from it, on any shape
and around holes. All the pieces of a
front print before the next one, even where that takes travels between them: a front that
closes behind a hole needs both of its sides.

The surface begins inside the walls of its layer. Where the wall below is thinner than those,
the surface does not reach it, so `FillWave` looks for the nearest support up to about 3 mm
away and starts beside it. Where there is none, the waves come in from all the edges.

Two waves can meet, or the last one end short of a wall, with less than a spacing between
them. Where that leaves more than 0.65 of a spacing open, lines along the middle of the gap
fill it, printed last.

Wave prints each line on its own, all in the same direction. Wave Zig Zag joins the end of a
line to the start of the next one where they are near.

## Where waves go

Lines from support to support print faster and hang better than waves, so Auto keeps them
where a bridge is held from both sides. `bridge_hold()` decides for each bridge surface. Its
edges are held where they touch the layer below, or where the walls beside them rest on it. It
is held from one side only when nothing holds a hole in it, when at least a fifth of
its hanging area lies more than 0.5 mm outside the convex hull of the supports around it, or
when at least a fifth of its outline would be ends of lines in the air, even in the best
direction. The two shares are the ones the extra perimeters on overhangs use to leave an area
to the bridges. The 0.5 mm are for small bridges, such as the strips beside a counterbored
hole, whose supports end just short of their open side.

With a pattern other than Auto, the bridges held from one side can have a pattern of their
own (`one_sided_bridge_pattern`), which can be Auto too. By default it is the same one, so
choosing waves also prints the ledges as waves. With supports enabled Auto prints no waves,
as the supports hold the bridge. A surface that lies on the layer below almost everywhere is
the second layer of a bridge (`enable_extra_bridge_layer`), and it never prints as waves,
which are too thick for it.

## Flow and spacing

A line in the air is round, whatever the layer height, so its flow comes from the bridge line
width and not from the layer, as with thick bridges. Lines only hold on to each other when
they lie closer than they are wide. At 100 % bridge density and flow a 0.4 mm line gets
0.15 mm³ per mm every 0.35 mm, the values of the wave overhang research, and other widths
scale from there. With `thick_wave_bridges` off, waves use the flow and spacing of the other
external bridges instead.

Waves need far less speed than straight bridges, and Auto can print both on one layer, so
they have a speed of their own (`wave_bridge_speed`), by default 7 mm/s (the wave overhang
research used 2 mm/s). Set as a percentage, it is a share of the external bridge speed, and with
volumetric speeds the same share of the speed those give.

## Print order

`FillWave` marks its fills (`print_before_walls`), and `GCode::extrude_infill` prints them
before the walls of the island. The walls of an overhang hang in the air as well, and the
waves are what they can hold on to. Everything else keeps its order, also the straight
bridges of the same layer.

One-way Rectilinear, the straight pattern whose lines print on their own, starts all of them
at the end where more of them are held.

A retraction after a wave line never wipes. The wipe would go back along the line, which is
still soft and has nothing below it. The same goes for the lines of every other bridge printed
in a fixed order, such as those of One-way Rectilinear.
