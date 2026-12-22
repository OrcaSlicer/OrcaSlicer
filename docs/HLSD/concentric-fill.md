# Solid concentric fill — High Level Design

A solid surface filled with the concentric or the spiral inset pattern is made of
loops, which both patterns get from `concentric_walls()` and order or chain as their
fill order asks. Arachne makes the loops of most surfaces. It keeps them at a distance
from the nearest edge, so round an inner corner, such as that of a hole, they turn into
ever wider arcs, while the loops of the outer edge stay square. Where the two meet,
short loops close into triangles with gaps between them.

Two other ways take over where they cover the surface better. Both hand their loops
over as Arachne's walls, so nothing after that depends on where they come from.

## Square loops

A surface whose inner corners all have sides of at least five line spacings gets loops
stepped in from all its edges with mitered Clipper offsets: the corners stay square, and
every loop has the same width. An inner corner is one that turns by more than 40
degrees, so curves are none. Offset with a miter a small feature never fades, and its
corners spread over the surface as spikes and zigzags, so one corner with shorter sides
leaves the whole surface to Arachne, which rounds it off.

The outline is prepared first. Walls leave the corners of a hole rounded by about their
own width, so it is grown and shrunk back by three line spacings, which squares them,
and intersected with itself, which keeps what growing closes, such as a thin slot. And
a notch in the edge, as where a wall ends beside a top surface, would jog every loop, so
notches up to half a line deep and a few lines long are filled.

The loops of opposite edges meet with nothing between them where the surface is an odd
number of spacings across, so the spacing is fitted to its thickness when that takes
less than 20 %. A loop goes only where both its sides fit, and keeps its tips down to
about 29 degrees. Cut off flat, a tip would leave a dot of fill for Arachne; sharper
ones, as between a round hole and a straight edge, would be needles that cover nothing.
Where one spacing does not fit the whole surface, Arachne fills the strips the loops
leave.

## Rings

A surface with exactly one hole, and no small corners, gets loops all the way round it,
unless the square loops cover it alone. They change evenly from the shape of the outer
edge to that of the hole, and each is as wide as they are apart, so they neither overlap
nor leave gaps, on a round hole in an octagon as on an off-centre one in a square.

Spokes join the two edges and every loop crosses them at even steps. There is a spoke
from each sharp corner to the nearest point of the other edge, and between two of those
one from every other point, as far along the one edge as along the other. How far the
spokes step across a loop is its width there.

Widths keep to Arachne's limits: the slimmest is 85 % of the nozzle, or of the line
spacing where that is finer, and the widest twice that, from where two lines fit. The
ring takes the most loops, up to its average thickness over the line spacing, that are
all wide enough. If that makes any too wide, as round a hole far off centre, or the
spokes cross, the surface is not filled as a ring.

## Bridges

External bridges can be filled with loops as well, those of contour concentric or spiral
inset (`bridge_pattern`). A loop in the air needs the one beside it to hold on to, so they
always print in order: inwards from the anchors next to the walls, or outwards for a
bridge held in the middle (`bridge_fill_order`), never by the shortest path. They are
fitted to the surface at any density: as if each filled its share of it, and then printed
as wide as at 100 %, so the space between them is even and the density asked for. A line
that is wider or narrower to fit keeps the height of the bridge flow, which for thick
bridges is that of a round thread, and takes material in proportion to its width.

## Sparse rings

Below full density the loops are plain offsets. On a surface with holes those of the two
edges crowd together where they meet, so it gets the same prepared outline and fitted
spacing as square loops.

Each loop starts at the point closest to the layer below (`BridgeLoopStart`). Nearest to the end of
the loop before it could be on an open side of the bridge, such as that of the strips beside a
counterbored hole, where the line would start in the air.
