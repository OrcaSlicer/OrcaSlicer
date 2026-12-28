# Sharp inner corners in Arachne walls

Arachne places its lines by the distance to the outline. Near a sharp inner corner that is the distance to the corner's point, so lines go round it in arcs, and the place where plates meet measures thicker than the plates: 41 % for a crossing of two equal ones. That extra thickness gets lines of its own, which close into tiny loops or leave a dot of infill.

With `wall_sharp_inner_corners` on, `SkeletalTrapezoidation::sharpenInnerCorners()` measures the distance to the two sides of such a corner, extended past it, instead of to its point. Lines then turn at a point, and the crossing is as thick as its plates. Line widths, transitions and joins are computed from the skeleton as for any other shape. The option is off by default, and Arachne then takes the same path as without it.

## How

The skeleton still comes from the Voronoi diagram, so its topology is unchanged. The nodes next to a sharp inner corner are moved to where they are equally far from their sources under the new distance, together with the feet of their ribs. No nodes or ribs are added, so where plates of different thickness meet, the turn of a line can be cut a little.

Moved nodes get distances some nanometers apart, because walking up the graph never ends on a ring of nodes that are all as far from the outline.

## Which corners

A corner stays round when any of these holds:

- It turns by less than 40 degrees, which is a curve, or by more than 125 degrees, where a pointed turn makes a needle.
- One of its sides is no longer than two lines are wide, as in a shallow notch, where the lines would break up. A side goes on along a curve, up to the next corner.
- The part is so thick that there is infill between the walls. Next to infill, pointed lines can break up where round ones are whole. When the outer wall is generated on its own, as for "Only one wall on top surfaces", the walls that come later inside it count too.
- Moving the nodes would put the ribs of a cell out of order.
- Another sharp corner of the same junction stays round. Lines pointed on one side and round on the other leave gaps and overlaps between them.

`make_paths_params()` passes the option on to walls. Fills that use Arachne build their own parameters and keep round corners.
