# Concentric fill of rings — High Level Design

## Purpose and scope

A solid surface filled with the concentric or the spiral inset pattern is built
from Arachne's variable width walls (the `ThickPolylines` overloads of
`FillConcentric::_fill_surface_single` and `FillSpiralInset::_fill_surface_single`).
Arachne places every wall at a fixed distance from the nearest edge, so a surface of varying thickness gets more walls where it is
thicker. On a ring such as a frame or a box rim, the corners are thicker than the
sides: their walls round off around the corners of the hole while the outer ones
stay sharp, and the walls Arachne adds there close into short loops around each
corner. They print as small triangles, each with its own travel and retraction,
and spiral inset cannot chain them into its spiral, so each is a spiral of its own.

A surface with exactly one hole is filled instead with loops that each run all the
way round, blending from the outer contour into the hole and widening where the
ring is wider. When the ring is too uneven for one loop count, the surface keeps
Arachne's walls. Surfaces without a hole or with several holes are unchanged.

Sparse concentric and spiral inset infill have the same trouble in another form:
their fixed width loops are offsets of the surface stepped in from both edges,
and where the two meet in the middle of a ring the leftover crowds one pair of
loops together, a fraction of the set spacing apart. A sparse ring is filled
with evenly spaced loops instead, see Sparse rings below.

`blended_ring_loops()` returns the loops, closed and outermost first. Concentric
prints them as they are, giving each the depth `min(k, n - 1 - k)` from the
nearer edge for a forced fill order, as Arachne's inset index does. Spiral inset
chains them into a single spiral, see below.

## The field

The loops are level lines of

    phi(p) = d_contour(p) / (d_contour(p) + d_hole(p))

where the distances are to the contour and to the hole of the surface grown by
half a line, the outline Arachne fills too. `phi` is 0 on the contour and 1 on the
hole, and every level between is a single closed curve round the hole. With `n`
loops, loop `k` lies at `phi = (k + 0.5) / n`, so the outermost loops are centred
on the surface's edges as Arachne's are.

The local spacing of the loops is `tau / n`, with `tau = 1 / |grad phi|` the
distance across the ring along the gradient. On a straight stretch of even width
it is that width. The distances, the nearest edge points and so `grad phi` are
exact, from an AABB tree over each edge, so each loop's width is set from `tau`
at its own points, and the widths match the spacing: the loops neither overlap
nor leave gaps, and lay down the outline's area.

## Loop count and fallback

`n` is the median of `tau` over the ring divided by the line spacing, so most of
the ring prints at the set line width, then moved as little as needed to keep every
width between 0.85 and 1.5 times the spacing. When no count fits, the ring is
left to Arachne, whose added walls keep the lines nearer the set width. A square
frame, a box rim with rounded hole corners and a washer blend; a round hole in a
square or a hole well off centre do not.

The ring's corners are where the loops widen, up to about 1.4 times the spacing
on a square frame. The widening spreads over every loop of the corner rather than
over a few added walls, so the loops near a sharp outer corner fan out slightly
from the edge.

## Extraction

`phi` is sampled on a grid of a fifth of the line spacing, only at the nodes
inside the ring: each grid row is crossed with the outline once, and the nodes
outside get -1 beyond the contour or 2 inside the hole, values no level reaches.
One marching squares pass over the cells next to the ring extracts every level
at once; `MarchingSquares.hpp` handles one level per pass over the whole bounding
box, which for a frame is mostly its hole. Segments keep the hole on their left,
so each level chains into one counterclockwise loop. A level that does not close
into exactly one loop, or a crossing next to a node outside the ring, sends the
ring back to Arachne.

Each loop is simplified to the print resolution. Where `phi` has a crease, as
down the bisector of an outer corner, the loops have a sharp corner that the grid
cuts with a short segment; a cut shorter than two grid steps between two sides
turning by more than 30 degrees is replaced by the point where the sides meet.
Rounded corners, made of many short segments over a longer arc, are left alone.
Then segments are split where the width midway departs from the straight blend
between their ends, such as where a side meets a widening corner.

A 300 mm square frame with 20 mm sides takes under 0.2 s.

## Spiral inset

`generate_spiral_insets()` starts each loop at the point nearest the end of the
spiral so far. On loops that are rounded where the spiral hands over, that point
falls behind the loop's own start by the length clipped off its end, so the
handovers creep round the ring a little more on every loop. The blended loops
are level lines of one field, so a ring has its own short chaining instead,
`spiral_ring_loops()`: the outermost loop starts at the corner the classic path
would pick, and every next loop at the foot of the perpendicular from the start
of the loop before, which follows the field's gradient down to the hole.

Each loop's end is clipped where the line of the next loop's first segment
crosses its last segment, so at a corner the run across carries straight on
along the next loop's side, as on the classic path's square loops. Where that
crossing is not on the last segment, or not between half and two line spacings
back, as on the rounded loops by the hole, the clip falls back to
`loop_clip_length()`.

The chaining is a template over the path type, so it also runs the plain loops
of a sparse ring.

## Sparse rings

Below full density, `blended_ring_offsets()` fills a surface with one hole. Its
contour and its hole stay loops, next to the walls as the classic offsets have
them, and the `n - 1` levels `phi = k / n` of the same field over the surface
itself lie evenly between them, with `n` chosen from `tau` as for a solid ring
but against the sparse spacing. The loops keep the set line width; only their
spacing varies, which on sparse infill changes the local density rather than the
coverage, so the bounds are wider than a solid ring's: 0.7 to 1.6 times the
spacing, a local density between about 0.6 and 1.4 times the set one. A ring too
uneven even for those keeps the classic offsets.

The grid step is a tenth of the sparse spacing, since the loops are far apart
and sparse infill runs on every layer; the restored corners keep the loops sharp
where the coarser grid cuts them. Concentric then smooths and orders the loops
as it does the classic ones, and spiral inset chains them with
`spiral_ring_loops()`, every loop turned counterclockwise.
