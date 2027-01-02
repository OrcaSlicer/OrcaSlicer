# Polygon Clipping — High Level Design

## Purpose and scope

Almost every stage of slicing works on 2D regions: slices, perimeters, infill
areas, bridges, supports and brims are all produced by boolean operations and
offsets on polygons. libslic3r does this through two interfaces, both built on
the Clipper2 library vendored in `deps_src/clipper2`:

- `ClipperUtils` (`src/libslic3r/ClipperUtils.hpp`) takes and returns Slic3r
  geometry: `Polygon(s)`, `ExPolygon(s)`, `Polyline(s)`, `Lines` and
  `Surfaces`. It provides unions, intersections, differences and xor, closed
  and open offsets, morphological opening and closing, variable width offsets
  and polyline clipping.
- `ClipperZUtils` (`src/libslic3r/ClipperZUtils.hpp`) clips paths whose
  vertices carry a Z value, which callers use to tag vertices with a source
  index or an extrusion width.

No other code calls Clipper2.

`ClipperUtils` declares its own `JoinType`, `EndType`, `PolyFillType` and
`ClipType` enums and maps them to Clipper2's. Every call builds its own
Clipper2 objects and shares no state, so slicing threads can clip
concurrently.

Clipping is one of the largest costs of slicing, and nearly all of it goes
through `ClipperUtils`. The layer is therefore designed for throughput as much
as for predictable geometry.

## Vendored Clipper2

`deps_src/clipper2` builds the static target `Clipper2` from version 3.0.0 of
[PolyClipping/Clipper2](https://github.com/PolyClipping/Clipper2). It carries
changes to the upstream sources, marked with `Orca:` comments, that must be
carried over when Clipper2 is updated. The last five are there for speed only: with
and without them, every result is the same point by point.

| Change | File | Why |
| --- | --- | --- |
| Concave joins at the edge crossing | `clipper.offset.cpp` | For closed paths, a concave corner is joined at the crossing of the two offset edges when that point lies within half of both adjacent edges. The upstream 3-point loop makes inward offsets of dense curves very slow to union. Upstream's `NonNegativeInput` only covers growing with round joins. |
| Rounded arc steps | `clipper.offset.cpp` | Round joins use the rounded number of steps, not the ceiling, which keeps the vertex count of round offsets that the rest of the code is tuned for. |
| Stray hole query | `clipper.offset.h` | `ClipperOffset::HasStrayPaths()` tells whether the last `Execute()` dropped a hole that had no vertex inside an outer contour, so that `ClipperUtils` can offset such paths one by one. |
| Scan line list | `clipper.engine.*` | While the sweep walks its active edges, it keeps the scan lines as a sorted list, which is cheaper than a heap at the usual length, with the height of the next local minimum beside it. `CheckJoinRight()` makes the cheaper of its tests first. |
| Tracked meetings | `clipper.engine.*` | Upstream walks all active edges at every scan line. From 32 active edges on, the sweep keeps for each pair of neighbours the next scan line at which their order may break, and looks only at the edges that start, end or may cross there. Where that is more than about one edge in eight, tracking costs more than it saves, and the sweep walks the edges for a while. While it tracks, `curr_x` is current only for horizontals and near a crossing: read positions through `CurrX()`, and call `MarkChanged()` on every change of the active edge list. |
| Edge runs | `clipper.engine.*` | Whether a loop that rounding twisted off a ring is a region is told by the edges near it and those to its right at its height, found through the bounds of runs of up to 32 edges, not by going over all edges of the input and the output. |
| Holes of an offset | `clipper.offset.cpp` | A hole is first tested against the outer contour added just before it. A contour of 64 or more vertices gets an index of its edges only after 64 look-ups. |
| Scalable allocator | `clipper.core.h`, `clipper.engine.*` | Paths and the lists and objects of the sweep come from TBB's scalable allocator, like the points of libslic3r. Slicing clips on all threads at once, mostly small operands, and with the standard allocator the threads wait for each other. It costs some peak memory. |

`clipper2_z.cpp` and `clipper2_z.hpp` are Orca's own. They compile the library
a second time with `USINGZ`, its namespace renamed to `Clipper2Lib_Z` by a
macro, so the 2D and the Z variants link into one binary.

## ClipperUtils semantics

The callers of `ClipperUtils` rely on a fixed set of behaviours. Where
Clipper2 behaves differently by default, the wrapper adjusts it.

### Booleans

- The fill rule is non-zero unless the function takes a `PolyFillType`. One
  rule applies to both subject and clip; Clipper2 has no per-operand rule.
- Collinear vertices are removed from the result. Clipper2 keeps them by
  default, so every boolean sets `PreserveCollinear(false)`.
- Outer contours are CCW and holes are CW. No output contour touches
  itself: where one would pass twice through a vertex, it is split there into
  two contours.
- `ExPolygons` results are built from one `PolyTree64` pass. An island inside
  a hole becomes an `ExPolygon` of its own.
- `ApplySafetyOffset::Yes` grows the clip polygons by `ClipperSafetyOffset`
  before an intersection or a difference, so that edges shared by subject and
  clip do not leave slivers.
- Open polylines are clipped with the non-zero rule and keep their direction.

### Tiled booleans

The sweep slows down with the number of edges crossing a scan line, so a layer
cut into thousands of pieces makes every whole-layer boolean expensive.
`diff_ex_by_piece()` and `intersection_ex_by_piece()` take a subject of
non-overlapping `ExPolygons`, group them into tiles with
`ClipperUtils::tile_expolygons()`, and run each tile in parallel against only
the clip polygons near it, cut to the tile's box. Below 128 pieces there is a
single tile, and they are the plain `diff_ex()` / `intersection_ex()`.

The result covers the same area as the plain call. Without the safety offset
the rings are the same. With it, each tile unites only the clip polygons near
it, so a clip edge that the whole-layer union splits where it crosses a distant
clip polygon stays whole, and a crossing with the subject can round 1 unit
differently. The tiles' results are concatenated in tile order, so the order of
the output `ExPolygons` differs from the plain call.

### Offsets

- Before offsetting, input vertices closer than
  `ClipperOffsetShortestEdgeFactor` × |delta| to the previously kept vertex
  are dropped. This bounds the work on dense contours, and the error it
  introduces is far below the offset distance.
- The miter limit is at least 2. For `jtRound`, a positive `miterLimit`
  argument is the arc tolerance, capped at |delta| / 4, and 0.25 is used
  otherwise. Other joins use the smaller of 0.25 and |delta| / 4 for round end
  caps.
- A single `Polygon` keeps its orientation: a CCW polygon grows with a
  positive delta, a CW polygon is a hole and shrinks. Clipper2 takes the
  largest path of a group for an outer contour, however it is wound, so a lone
  CW polygon is offset with the opposite delta and its result reversed.
- `Polygons` follow the same rule per path. When every CW path lies strictly
  inside the bounding box of a CCW path and the largest path is CCW, which is
  the usual case of contours with their holes, all paths are offset in one
  Clipper2 group. Otherwise each path is offset on its own and the results are
  united, with the non-zero rule when growing and the positive rule when
  shrinking. Clipper2 drops a hole of a group when none of its vertices is
  inside an outer contour, which happens to contours and holes that cross after
  `clip_clipper_polygons_with_subject_bbox()`. `ClipperOffset::HasStrayPaths()`
  reports it, and the paths are then offset on their own as well.
- `ExPolygons` and `Surfaces` are offset as one group after the contours are
  oriented CCW and the holes CW, whatever their input orientation.
- Zero-area paths vanish under a negative offset instead of growing.
- Polyline offsets use the requested end type. Clipper2 already unites the
  result, so no further union is done.

### Coordinate range

Clipper2 computes intersections and slopes in doubles, which hold integers
exactly only up to 2^53 (about 9e15 units, 9,000 km). Geometry passed to
`ClipperUtils` must stay well inside that range; near the int64 limit the
results shift by hundreds of units. This is why the arrange `InfiniteBed` is a
box of ±2^50 units around its centre rather than libnest2d's infinite box,
which reaches ±2.3e18.

## ClipperZUtils

`ZPoint` is a `Vec3crd`, and a `ZPath` is a vector of them.
`clip_zpaths()` runs one boolean with the non-zero rule on the Clipper2 Z
build. The subject may be open, the clip is closed, and the result lists the
closed paths before the open ones.

The Z of each output vertex follows these rules:

- An input vertex keeps its Z.
- An intersection that lies on an end point of one of the two crossing edges
  takes that end point's Z, preferring the subject edge.
- Any other intersection gets its Z from the callback, which receives both
  crossing edges, the subject edge first.

Clipper2 calls the callback only when it creates an output vertex at an
intersection, or adds one while splitting or joining paths there, not for every
crossing it processes. A callback that records
intersections, like `ClipperZIntersectionVisitor`, therefore sees only those.

The users are:

| User | Z carries |
| --- | --- |
| `Algorithm::wave_seeds()` (region expansion) | source and boundary index; intersections get a negative index into the visitor's list of crossing pairs |
| `Algorithm::split_line()` | index of the source vertex; an intersection gets the negated index of its source edge, so the pieces can be put back in path order |
| `PerimeterGenerator` overhang and top-surface clipping of Arachne walls | extrusion width, interpolated along the edge at intersections |
| Tree support anchors in `SupportCommon` | index of the source contour, -1 at intersections |
| `extrusion_paths_append()` | extrusion width, turned into extrusion paths |

## Testing

`tests/libslic3r/test_clipper_utils.cpp` and `test_clipper_offset.cpp` cover
the wrapper's booleans, orientation and offset rules. The perimeter, support
and region expansion users are exercised by the slicing tests in
`tests/fff_print`.
