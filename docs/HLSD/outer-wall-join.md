# Outer wall join — High Level Design

## Purpose and scope

A hole modelled closer to the outside than two outer walls, such as a magnet pocket one wall behind a face, leaves
a strip too thin for an outer wall on each side. Both perimeter generators then produce the same pieces:

- the outer loop runs round the outside and the hole as one, turning into the hole at both ends of the strip;
- the strip gets an outer wall line of its own, down its middle and as wide as the strip: a thin wall in Classic
  (`detect_thin_wall`), an odd wall in Arachne.

Printed that way, the face over the strip is a separate short line with a start and a stop at each end, which
prints badly. The join reconnects these pieces without moving any of them: the outside of the loop and the strip
line become one closed outer loop, and the hole's side of the old loop becomes an open outer wall path that ends
at the strip. Positions and widths stay the same, so the hole keeps its size.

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

## Classic and Arachne

Classic joins in `traverse_loops()`, on the extrusion entities, after fuzzy skin and overhang detection have
been applied to the loop and the thin walls, so each part keeps the treatment it had. The thin wall stops about
half its width short of the loop and is extended to the two points on it, so the joined loop is continuous. The hole's
side is printed right after the loop it came from, as an open path with inset 0. A joined loop loses its
untextured centerline, which only Precise Seam uses on fuzzy skin.

Arachne joins its odd outer walls into the closed contour loops of inset 0 before the walls are ordered, so the
ordering, fuzzy skin and overhang detection treat the result as any other wall. The hole's side takes the odd
line's place as an even open line, which keeps it from being joined back.

## Limits

The join only reconnects lines that exist. Without `detect_thin_wall`, Classic prints nothing in a strip thinner
than its outer wall loop can follow, and Arachne prints nothing in a strip thinner than `min_feature_size`; the
outside then stays open there. A strip wide enough for two outer walls needs no join.
