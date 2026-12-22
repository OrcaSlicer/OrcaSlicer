# Argentum walls

Argentum is the Arachne wall generator with lines that turn square round sharp inner corners. Everything else, settings included, is shared: code that asks for Arachne's behavior asks `is_arachne_based()`. Arachne itself is left as it is, so its prints do not change.

Arachne places its lines by the distance to the outline. Near a sharp inner corner that is the distance to the corner's point, so lines go round it in arcs, and the place where plates meet measures thicker than the plates: 41 % for a crossing of two equal ones. That extra thickness gets lines of its own, which close into tiny loops or leave a dot of infill.

For Argentum, `SkeletalTrapezoidation::squareCorners()` measures the distance to the two sides of such a corner, extended past it, instead of to its point. Lines then turn square, and the crossing is as thick as its plates. Line widths, transitions and joins are computed from the skeleton as for any other shape.

## How

The skeleton still comes from the Voronoi diagram, so its topology is unchanged. The nodes next to a sharp inner corner are moved to where they are equally far from their sources under the new distance, together with the feet of their ribs. A rib is then added along the bisector of each corner, where the lines turn.

Voronoi vertices that were apart can meet at one place, for example in the middle of a crossing. A node found nearer to a source of its neighbor than to its own is placed again with that source included.

## Which corners

A corner stays round when any of these holds:

- It turns by less than 40 degrees, which is a curve, or by more than 125 degrees, where a square turn makes a needle.
- One of its sides is no longer than two lines are wide, as in a shallow notch, where the lines would break up. A side goes on along a curve, up to the next corner.
- The part is so thick that there is infill between the walls. Next to infill, square lines can break up where round ones are whole.
- Moving the nodes would put the ribs of a cell out of order.
- Another sharp corner of the same junction stays round. Lines square on one side and round on the other leave gaps and overlaps between them.

Moved nodes get distances some nanometers apart, because walking up the graph never ends on a ring of nodes that are all as far from the outline.

`WallToolPathsParams::square_corners` turns this on. `make_paths_params()` sets it for Argentum; fills that use Arachne build their own parameters and keep round corners.
