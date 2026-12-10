# Solid concentric fill — High Level Design

A solid surface filled with the concentric or the spiral inset pattern gets loops
stepped in from all its edges with mitered Clipper offsets, in `concentric_loops()`.
Every loop of a surface has the same width, and corners stay sharp. A surface with one
hole gets loops of varying width instead, see Rings below.

**Square corners.** Arachne's walls, and any wall round a hole, leave the corners of
the hole rounded by about their own width, and offsets of a rounded corner are ever
wider arcs, which meet the square loops of the outer edge in small triangles. The
surface is grown and shrunk back by three line spacings first, which squares them, and
intersected with itself, which keeps what growing closes, such as a thin slot.
Larger fillets stay round.

**Filled notches.** A mitered offset keeps a notch as deep as it is, so one in the
edge, as where a wall ends beside a top surface, would jog every loop. Notches up to
half a line deep and a few lines long are filled first, leaving a slant that the first
two loops use up. Slivers of the surface too thin for a loop are left out of this.

**Fitted spacing.** The loops of opposite edges meet with nothing between them where
the surface is an odd number of spacings across. The thickness is found by bisecting
the inset at which the surface vanishes, and the spacing is stretched or shrunk to fit
it when that takes less than 20 %. Sparse rings get the same outline and spacing, where
the loops of both edges would otherwise crowd together in the middle.

**Leftovers.** A loop goes only where both its sides fit. Elsewhere, as between the
last loops of sides of different thickness, strips up to about two spacings wide stay
open, and lines of varying width along their medial axis fill them. These do not wait
for the gap fill setting, since a strip can run the length of the surface, but pieces
under four spacings long do: each costs a retraction. Concentric prints the lines
after the loops, spiral inset at the centre end of the nearest spiral.

**Rings.** Round a hole of another shape than the outer edge, loops of one width from
both edges meet in pockets. A surface with exactly one hole is filled by `ring_loops()`
instead: loops all the way round it, changing evenly from the shape of the outer edge
to that of the hole. Spokes join the corners of the two edges, walking round both at
once and always taking the shorter of the next two, and the loops cross every spoke at
even steps. A loop is as wide as the spokes step across it, so the loops neither
overlap nor leave gaps, on a frame with an off-centre hole or on a round hole in an
octagon alike. The ring takes the most loops, up to its average thickness over the line
spacing, that are all wide enough for the limits below; when that makes any of them too
wide, as round a hole far off centre, it gets Clipper's loops. The fitted spacing and
the leftover lines do not apply to a ring.

**Width limits.** The loops of a ring and the leftover lines keep to Arachne's limits. The
slimmest is 85 % of the nozzle, or of the line spacing where that is finer, and the
widest twice that, from where two lines fit. Strips slimmer than a quarter of the
nozzle are left open, and those between that and the slimmest line get the slimmest.

Spiral inset chains the loops of each island into a spiral, as its sparse infill does,
so a frame is a single spiral from its outer edge to its hole, or back.
