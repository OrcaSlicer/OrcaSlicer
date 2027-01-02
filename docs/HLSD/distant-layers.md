# Distant layers in the G-code preview

Zoomed out, a layer of the sliced preview is a pixel or two high, or less. Each extrusion is drawn with
a lit upper side and a shaded lower one, and the pixels pick between the two almost at random, so a
plain wall shows ripples (moiré) that look like defects of the print. A mixed filament makes it worse:
its layers alternate between two or three colors, and the ripples come in those colors.

The preview therefore fades out what is too small to see. An extrusion takes the light and the color
its surroundings have on average, which is what the eye would make of it, and gets its own back as the
camera comes closer. Every segment is still drawn: this is about the picture, not the frame rate.
Drawing less while dragging is a separate feature, see [gcode-preview-dragging.md](gcode-preview-dragging.md).

The "Reduce toolpath moire" preference (`preview_reduce_toolpath_moire`, on by default) turns it off,
which draws the preview exactly as without this feature.

## Light

`VGCODE_DISTANT_LAYERS_GLSL` in `src/libvgcode/src/ShaderDistantLayers.hpp` is part of the vertex
shader of the segments, on desktop OpenGL and OpenGL ES alike. It works out how far apart the
extrusions of a stack are on screen. From 4 pixels down it blends their light into the average, and
from 2 pixels down, where a pixel grid cannot show them at all, only the average is left.

The average has a closed form. An extrusion is a diamond in section, stacked on the next one, with the
light interpolated between its corners. Seen level, both faces show, each as large as it is turned to
the camera. Seen from higher up, the lower face is hidden, and the upper one shows only as far as the
extrusion above lets it. The average is that of the visible part, so a wall keeps its brightness
while zooming, and it is the same at each vertex of the visible face, which leaves nothing to alias.

Translucent extrusions do not hide each other, so there both faces count in full from any height. Without
that, the lines of the infill seen end on would have only the light of their sides, and stand out inside
the part as dark planes.

Where the walls slope, as on a sphere, the top of each layer shows as well, by a strip that starts at
one of its edges: the near one in front, the far one at the back. How wide it is depends on the slope,
which the shader does not know, so the top has no mean to take. It keeps its light across, from the
near edge over the middle to the far edge, with half of the contrast. The strip that shows then picks the
light that suits it, and the front of a sphere passes into its back without a seam. All of the contrast
would alias, and none would light every slope alike.

What lies in a top or bottom surface is stacked sideways instead: the next extrusion is beside it, not
above it. These roles carry a flag in the `w` of their position, next to the layer and the joint flag.
Walls seen from steeply above are treated the same way. The layers at the ends of the visible range show
both an open face and the side of a wall. They take each by how much of it is turned to the camera, so
that from the side they get their detail back along with the layers next to them. Where the moves slider
stops halfway through a layer, the one below it is open as well, and counts as an end too.

## Highlight

The highlight of the realistic view is what aliases first. On a rounded extrusion it is a thin line, a
twentieth or so of its height, and pixels miss it or hit it long after the layers themselves can be
told apart. It is still a good part of how a wall looks, since every layer has one, so it is spread
rather than removed:

- Near, the fragment shader widens the highlight by the angle the normal turns within a pixel, and dims
  it to match, so that it reflects as much light in all.
- From 6 pixels per layer down it gives way to the mean over the visible part of the extrusion, which is
  all there is from 2 pixels down. The highlight is close to a Gaussian around the normal halfway
  between the light and the camera, whose integral the vertex shader has in closed form.

The mean differs from the highlight of a smooth wall, which would show only where the wall itself mirrors
the light: the layers turn their sides through a quarter turn, so a wall shines over most of its height.

The highlight also needs each segment cut at its joints. The cut leaves an overlap of at least two
pixels, since a pixel wider than that finds itself past the joint in both segments and shows what is
behind them.

## Shape

Shadows and SSAO read the depth buffer, and the relief of layers thinner than a pixel comes back through
them as moire. As the layers fade, each extrusion therefore grows from the diamond it is drawn as into
the box around it, whose sides line up with those of its neighbors, and meets the next segment of the
path at the turn. Whatever the view, the three corners drawn of a section cover the side and the top of
the box: a side left tilted shows as ragged edges where the last layers of the walls are open, a box
without a top shows the inner walls, and a gap as deep as the extrusion is wide shows as a dark speck. The
ridges stay where they were, so walls keep their outline. Translucent extrusions keep their shape, since
their two passes have to agree on it and they write no depth.

Shortly before the box is complete, a thin sloping strip is left between the side of an extrusion and the
next one. It is much thinner than a pixel, so a pixel falls on it only every few layers, and any
difference in its light shows as a stray line across the wall. Two things keep it like the side:

- The top takes its own light only from the point on where the extrusion above no longer hides it in an
  upright wall, which follows from the shape and the direction to the camera.
- With multisampling, a pixel is shaded at its center even if the strip covers only a corner of it, and
  what is interpolated across the strip is then far outside of its range. What the light depends on is
  therefore interpolated with `centroid`, inside of the strip. So is the position, which would otherwise
  seem to lie past the joint with the next segment, where the segment is cut, and leave a hole. These are
  separate inputs that come in as the layers fade, so nothing changes with the option off.

The box does not take away all relief: where the walls slope, the layers are still steps, and the strip is
a groove. SSAO compares each pixel with neighbors a few pixels away, so it takes both for creases and
darkens some rows and not others. `ssao.fs` therefore finds the surface the layers form together from the
neighbors it samples anyway, and with the height of the layers there, how far apart the extrusions are: a
layer on a wall, the width of a line on a top surface. Where that is less than 4 to 6 pixels, it leaves out
what rises from the surface by less than about the width of an extrusion. What stays dark is
where one part of the model is behind another. Fine creases of the model lose their shade as well, since at
that size they cannot be told from the layers.

A pass over the finished picture only knows where a pixel is, not what extrusion it shows, and one height
does not do for a whole print: objects and supports may each have their own, and variable layer height
changes it along an object. `LayerHeights` therefore keeps the lowest height in each cell of a coarse grid
over the print, 4 x 4 x 1 mm or larger, which `ssao.fs` reads from a 3D texture. It is made the first time
SSAO needs it.

Section view fills the cut of an extrusion from its formula, not from what is drawn, so the fragment shader
takes the same shape for it, from the diamond to the box. A cut narrower than the drawn extrusion would
leave holes to see through along the edge of a single wall.

## Color

Only the views that color by filament need it, and only when the print uses a mixed filament
(`GCodeProcessorResult::used_mixed_filaments`). No other print does any work or uses any memory for it,
and neither does OpenGL ES, which shades distant layers but keeps their colors. A project reopened with its
G-code remembers the mixed filaments it used; a G-code file opened on its own counts as using all the mixed
slots of the settings it carries.

The G-code does not say which paths belong to a mixed filament, so `DistantColors` finds them. It sorts
the extrusions into columns 2 mm wide, apart by role, and reads each column from the bottom up, along the
tilt of the layers in the upright view of a belt print. Where the filament changes at least three times
within eight layers above and below, a path takes the average of those layers, weighted by their height. A
change counts only next to a run of one or two layers, as a mixed filament alternates as finely as its
ratio allows. Consequences of that rule:

- A color change, or a band of another color, is one or two changes, and stays sharp.
- Stripes of three layers or more are meant to be seen, and stay. Finer ones, painted or modeled, cannot be
  told from a mix, and blend in a print that has one.
- Where a filament of the mix gets another color, the average stops: a mix in the old color below, one in
  the new color above.
- Eight layers in a row in one filament are not part of a mix. The average stops short of them, so a mix
  ends in a sharp line where the print goes on in one filament.
- A filament that only ends the stack, above or below the mix, does not take turns with it and is left out.
- A gradient needs no case of its own: the average follows it.
- A mix prints each layer in one filament. Filaments that share a layer of a column are therefore parts of the
  print that lie side by side, as at the edge of a painted area, and are not averaged with each other. There
  a path takes the mix, or the lack of one, of the rest of its path, so that the edge stays sharp even where
  the area is painted in a filament of the mix.
- On the prime tower, the filaments of a layer lie side by side and trade places, so there each of them
  counts as a layer of its own, and the tower blends as a whole.
- For the same reason a mix with a filament in fewer than one layer in eight is left alone. Its layers are
  far enough apart to be seen.

The long lines of the walls and of the prime tower count in every column they cross, not only where they
have a vertex. A vertex that is still alone in its column takes the mix of the rest of its path, which ends
where the nozzle travels.

The averages are computed the first time a view needs them, never with the preference off, and kept as
shares of each filament, so that a change of filament color or of view only looks the colors up again.
They are averaged as light rather than as color values, as neighboring pixels add up in the eye, and
stored in a second color buffer which the shader blends with the first. Where filaments are drawn
translucent, each counts by its opacity, and the layers keep their own: a nearly clear filament tints the
mix as little as it does up close. The end layers of the visible range keep their real colors, so that a
cut always shows the filament printed there.
