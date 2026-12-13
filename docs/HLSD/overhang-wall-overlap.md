# Overhang wall overlap — High Level Design

## Purpose and scope

Arachne improves bonding on overhangs by widening regular inner walls toward
their outer neighbors. Keeping each inner edge fixed prevents gaps in narrow
ribs and preserves the infill boundary. The outermost wall stays in place.

An odd center line is shared by both sides of a narrow feature. Its nearest
neighbor can be on the supported side even when the opposite side overhangs.
Widening the center line would therefore require evaluating both sides
independently. The overlap adjustment leaves its position and width unchanged,
even when adjacent inner walls widen.

Where Arachne generates only an outer loop, with or without an odd center
line, there is no regular inner wall to widen. No extra overlap is applied
there, even if the configured wall count is higher.

## Configuration and integration

The feature requires Arachne and **Detect overhang walls**, and is disabled in
regions with active fuzzy skin. The slicer converts the percentages in
[PrintConfig.cpp](../../src/libslic3r/PrintConfig.cpp) to fractions.

| Setting | Range | Default |
| --- | --- | --- |
| `overhang_wall_overlap` | 0–20% | 0% (off) |
| `overhang_wall_overlap_start` | 0–100% | 25% |
| `overhang_wall_overlap_full` | 0–100% | 75% |

[Layer.cpp](../../src/libslic3r/Layer.cpp) assigns each nonempty region to one
wall group. Single-wall regions may share walls across different overlap
settings. If any region in a group has multiple walls, the effective overlap
settings must match throughout the group. [PrintObject.cpp](../../src/libslic3r/PrintObject.cpp)
invalidates walls and supports when overlap or overhang detection changes because
support generation uses wall paths to identify bridges.

[PerimeterGenerator.cpp](../../src/libslic3r/PerimeterGenerator.cpp) shares the
lower layer's support index across islands. Each island uses a snapshot of its
walls after infill contour extraction. Each eligible wall is adjusted using
its original outer neighbor, independently of printing order.

## Support and transition profile

[OverhangWallOverlap](../../src/libslic3r/Arachne/OverhangWallOverlap.cpp) samples
each eligible inner wall at intervals of up to 0.2 mm. At the nearest point on the
original outer neighbor, it estimates the unsupported fraction as
`min(1, 0.5 + distance / local_spacing)`. The signed distance to the lower
layer's boundary is positive outside. An empty lower layer contributes `1`
wherever a neighbor is within reach. Local spacing is interpolated between
Arachne junctions. A missing neighbor or one beyond the mean nominal spacing
plus 0.5 mm contributes zero.

A region activates when the unsupported fraction exceeds `start`. For
`full > start`, the overlap factor between the entry and exit ramps is
`clamp((unsupported - start) / (full - start), 0, 1)`. The entry ramp meets
the first sample reaching `min(full, peak)` and the exit ramp leaves the last
such sample, so an earlier smaller sub-peak in a non-monotonic region follows
the linear ramp rather than forming a separate peak. For `full <= start`, the
ramps lead directly to maximum overlap.

Ramps can extend up to five nozzle diameters beyond each crossing of `start`
but stop at full support. Overlapping ramps meet at the lowest unsupported
fraction in their shared interval, where their factors are averaged. Transitions
continue across loop seams. Open endpoints retain their local overlap.

## One-sided widening

The overlap limit is a fraction of the smaller nominal spacing of the two walls.
The profile scales this limit to a local increment `d`. On straight sections
the inner wall gains `d` in width and moves `d / 2` toward its outer neighbor.
Corners use both edge normals with a limit on sharp miters.

## Bridge handling

Ordinary vs. bridge spans are always classified on the original unadjusted
centerline first, so widening never changes which segments receive
`erOverhangPerimeter`.

Ordinary walls and thin bridges derive extrusion width from local spacing and
layer height. In thin bridge mode, both ordinary and bridge spans are widened
using the whole wall's profile without tapering at bridge cuts. When clipping
splits a span at the start of a closed loop, the two pieces of the same type
are rejoined before widening so a corner keeps the offset of both edges.

Thick bridges keep their original paths and flow. Adjacent ordinary segments use
the whole wall's profile, and their added width and displacement taper to zero
at each bridge junction. The taper spans up to five nozzle diameters, less where
two ramps meet. Flow is assigned per move, so the adjacent ordinary move can
carry extra material. Identifying those shared junctions relies on
`clip_extrusion()` running both `ctIntersection` and `ctDifference` against the
same `extrusion_path` and `lower_slices_paths` so that Clipper2 produces
identical cut endpoints.
