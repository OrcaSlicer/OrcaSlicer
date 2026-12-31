# Hidden toolpaths in the G-code preview

A sliced print is mostly inside: a 100 mm cube with 50% gyroid holds seven million segments, of which a
view shows a few hundred thousand. Drawn whole, every frame sends all of them through the vertex shader,
twice in the realistic view, whose shadow map is drawn from the same segments. That makes the layer slider
lag, since each step is a new picture and a new shadow map.

The preview therefore draws only what may show. The picture is the same as with everything drawn: a segment is
left out only when the depth buffer proves that it is hidden. Where two extrusions have the very same depth in a
pixel, the one drawn first shows, so which of them it is may differ in a few pixels.

This is for the desktop OpenGL path of libvgcode. OpenGL ES draws everything.

## A slider step uploads nothing

`ViewerImpl::update_enabled_entities()` lists the segments and options of the whole print that the legend shows, in
print order with the translucent segments last, and uploads the list once. It is made again only when what the
legend shows, the opacity of the colors or the thickness of the travels changes. The sliders pick a part of it:
`update_enabled_range()` finds the first and last entry within the visible range by binary search, and the shaders
get where to start as `first_instance`.

Listing the whole print makes a change in the legend slower than listing only the visible range would, most so
with a few layers shown. That is the price of the sliders, which move far more often.

The reduced set drawn while dragging, see [gcode-preview-dragging.md](gcode-preview-dragging.md), depends on the
layers at the ends of the range, so it is still made for each step when that preference is on.

## Chunks

`make_segment_chunks()` splits the list into runs of consecutive segments, each with the box around all that the
shaders draw for it: the extrusions with their caps and the ribbons they cast shadows with. The box must never be too
small, or visible toolpaths would go missing, so a change to the geometry in the shaders has to be followed in
`segment_box()`.

A chunk is as good as its box is tight. Consecutive segments are close together, but the walls go around the whole
layer: with an infill in the same chunk, that infill would always count as visible. Chunks therefore end where the
layer or the role changes, except for runs too short to be worth one. A test costs the GPU about as much as drawing
a few thousand segments, so shorter runs than 2048 are joined until they reach that, except where a long run follows.
Above four million segments that number grows with the print, which keeps the chunks to a few thousand at most.

The chunks are made the first time that enough segments are visible to test them, and kept until the list changes.

## Drawing

`SegmentCulling::render()` draws the opaque segments and the shadow casters. For each frame:

1. Chunks outside the view, or on the side a section cuts away, are skipped.
2. The chunks that were visible last time are drawn. They fill most of the picture, and hide most of the rest.
3. The boxes of the others are tested against the depth buffer with occlusion queries. They are drawn with conditional
   rendering, so the GPU skips those whose box is hidden, without the CPU waiting for the result.
4. The results are read back in a later frame, when the GPU has them, for step 2.

What was visible last time is only a guess at what to draw first. A wrong one costs time, never a hole in the
picture, so a jump of the slider, a turn of the camera or a result that comes late needs no special care.

Two things keep the cost of the tests down:

- The hidden chunks are tested in groups of up to 32. When any box of a group shows, the group is drawn, and its
  chunks are told apart in the next frames. Visible chunks are tested every fourth frame, only to find out when they
  get hidden.
- After a jump of the slider, the layers it uncovers are not among those drawn first, and everything below them would
  pass the test. The tests therefore go from the nearest chunks to the farthest, in steps of twice the size, drawing
  after each step: the first few layers hide the ones below them.

The camera, the light, and the light for the translucent casters each keep what they saw. A box that reaches the near
plane is open there and cannot be tested, so its chunk is drawn.

## Where everything is drawn

- Translucent segments, which do not hide each other, in their own passes.
- The reduced set.
- Fewer than a million visible segments. Whether testing them pays off depends on the print: it does for one dense
  object, but not for several sparse ones, whose layers have few segments each. Either way it is a matter of a few
  milliseconds.
- macOS, whose OpenGL runs on top of Metal and brings the result of a query back to the CPU before it can draw what
  depends on it.
