# Outer wall join — High Level Design

## Purpose and scope

A hole modelled closer to the outside than two outer walls, such as a magnet pocket one wall behind a face, leaves
a strip too thin for an outer wall on each side. Both perimeter generators then produce the same pieces:

- the outer loop runs round the outside and the hole as one, turning into the hole at both ends of the strip;
- the strip gets an outer wall line of its own, down its middle and as wide as the strip: a thin wall in Classic
  (`detect_thin_wall`), an odd wall in Arachne;
- the inner wall loop runs inside the outer loop, round the hole as well.

Printed that way, the face over the strip is a separate short line with a start and a stop at each end, which
prints badly. The join reconnects these pieces without moving any of them, so that no outer wall starts or stops
anywhere but at a loop's seam:

1. The outside of the outer loop and the strip line become one closed outer loop.
2. The hole's side of the old outer loop goes into the inner wall loop beside it: that loop runs along the outside
   as before, crosses over to the hole's side, follows it and crosses back. The crossings do not extrude.
3. The inner wall's own run along the hole is left as an open inner wall line. Its ends lie between the walls,
   where its start and stop are not seen.

Positions and widths stay the same, so the hole keeps its size, and the hole's side keeps the outer wall's speed
and flow.

## When a line is joined

`find_outer_wall_join()` decides for one closed contour loop and one open line:

- both ends of the line lie within an outer wall width of the loop;
- each way round the loop between those two points is longer than that width;
- of the two ways round, each closed back along the line, the smaller encloses a hole of the island.

The last condition tells a strip in front of a hole from a line that merely runs beside the loop, such as the thin
wall of a ledge on the outside: there the loop and the line enclose island, not a hole. The larger way round is
the outside and joins the line.

Lines with a free end (a fin), lines between two different loops (a thin neck between two islands) and lines
between holes (a rib between two pockets) are not joined.

`merge_hole_sides_into_inner_walls()` then looks for the inner wall loop (inset 1) that comes within an outer plus
an inner wall width of both ends of the hole's side, and splits it there. The way round that keeps within a band
along the hole's side is the inner wall's run along the hole. Without such a loop, with one wall say, the hole's
side stays an open outer wall path.

## Classic and Arachne

Classic joins the thin wall in `traverse_loops()`, on the extrusion entities, after fuzzy skin and overhang
detection have been applied to the loop and the thin walls, so each part keeps the treatment it had. The thin wall
stops about half its width short of the loop and is extended to the two points on it, so the joined loop is
continuous. A joined loop loses its untextured centerline, which only Precise Seam uses on fuzzy skin.

Arachne joins its odd outer walls into the closed contour loops of inset 0 before the walls are ordered, so the
ordering, fuzzy skin and overhang detection treat the result as any other wall. The hole's side takes the odd
line's place as an even open line, which keeps it from being joined back.

Both merge the hole's side into the inner wall afterwards, on the island's ordered walls. The inner wall's run along
the hole and the merged loop take the inner wall loop's place: the run first when the inner walls go first, the
merged loop first when the outer walls do, so the hole's side keeps its place relative to the wall behind it in
every wall sequence. Classic merges before its outer walls first orders reverse the walls.

## Seams

The merged loop is an inner wall (inset 1) holding outer wall paths. The seam placer computes seams only for outer
walls and places every other loop's seam next to the nearest outer wall's, so it skips loops with an inset above 0
whatever paths they hold. The merged loop's seam then lies in its inner wall part, next to the outer loop's seam.

## Minimum feature size

Arachne generates the walls inside an outline that lies inside the model by half the difference between the outer
wall's width and spacing on each side, or by the whole difference with Precise wall. `min_feature_size` is a
thickness of the model, so the walls are generated with it reduced by twice that inset; otherwise a strip a little
thicker than the setting, such as the one in front of a hole, would get no wall at all. `printable_slices()` makes
the same assumption about what Arachne prints.

## Limits

The join only reconnects lines that exist. Without `detect_thin_wall`, Classic prints nothing in a strip thinner
than its outer wall loop can follow, and Arachne prints nothing in a strip thinner than `min_feature_size`; the
outside then stays open there. A strip wide enough for two outer walls needs no join.
