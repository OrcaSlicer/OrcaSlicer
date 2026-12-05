# Shadow projection lamp

The Shadow lamp gizmo (`GLGizmosManager::ShadowBox`, "Shadow Box" over MCP) turns a picture into a lamp: panels around a small light, cut so that the light
throws the picture onto a wall as shadow. The geometry is in `libslic3r/ShadowBox.{hpp,cpp}`, with no
GUI in it; the gizmo (`slic3r/GUI/Gizmos/GLGizmoShadowBox.{hpp,cpp}`) reads the picture, shows the
panel and keeps the object on the plate in step.

## Why it works

Everything is worked out in an optical frame: the light is a point on the +Z axis, and the room wall
is a plane square to that axis. Every panel of the lamp is flat. Central projection from a point
between two planes is a projective map: straight edges stay straight, so a polygon of the picture maps
to a panel exactly by mapping its vertices. A panel's material is the part of it whose rays land on
dark parts of the picture, joined to the panel's rim.

## The three lamps

| Lamp | Light | Where the picture lands |
|---|---|---|
| Frame on the wall (`Shape::Box`, `Target::Around`) | In front of the walls, in a holder that stands in a hole of the back plate | On the wall the lamp hangs on, around the lamp. The middle of the picture, which the lamp covers, is raised on the back plate. |
| Box facing a wall (`Shape::Box`, `Target::Front`) | Inside, near the back plate | On a wall in front of the open side. A front plate carries the middle of the picture; without one the opening lights a plain window. |
| Plate before a light (`Shape::Plate`) | Behind the plate | On a wall in front of the plate. |

For a frame on the wall the light stands higher than the walls, so a point of a wall at height `z`
shades the room wall `(L + g) / (L - z)` times as far from the axis as the wall stands (`L` is the
light's height above the bottom of the back plate, `g` how far that is from the room wall). The tops of
the walls set how far the picture reaches (`shadow_reach()`), and they end ragged as the picture does:
there is no rim along them.

A wall facing the lamp is seen from behind the light and the wall the lamp hangs on is seen facing
the light, so the first case mirrors the picture left to right and the second does not.
`Result::preview` is always in the coordinates of someone looking at the wall.

## What makes it printable

- **Smallest detail.** On a panel the picture is several times smaller than on the wall. Lines
  thinner than `min_feature` are fattened towards it and narrower gaps are closed, with offsets alone:
  the medial axis would draw cleaner lines, but its Voronoi diagram crashes on some outlines.
- **Ties.** A piece of shadow that touches nothing else in its panel is joined to the rest by a bar
  from its nearest point (`tie_width`). `Result::loose_pieces` counts what is still loose, which is
  nothing unless ties are off.
- **Cuts along the rays.** A cut made square through a wall narrows the light that crosses it
  slantwise, by the wall thickness times the tangent of the slant. With `follow_rays` the far side of
  a panel is the near side scaled about the foot of the light on it, so every cut is a cone of rays.
  Walls then meet in a mitre through the light. The foot of a wall stays straight, as it has to fit
  the back plate, and the rim is kept on both sides of the panel.
- **Layouts.** `Layout::Flat` lays every panel on the bed, the side that faces the light down, and
  prints without supports; two tabs at the foot of each wall go through slots in the back plate, which
  runs a lip past the walls so the slots are closed. `Layout::Assembled` is the lamp in one piece,
  walls upright, which needs supports where shapes hang.
- **Feet and a keyhole.** The tabs of a flat frame lamp come out behind the back plate by `wall_gap`
  and are its feet: the plate stands that far off the wall, which leaves room for the wires of the
  light and the head of a nail. With 2 mm or more of it the plate gets a keyhole near its top edge
  (`hanger`), unless the plate is too short to keep it clear of the hole in the middle.

For a frame on the wall the back plate is a part of its own (`Result::base`), so it can print in a
light filament under dark walls.

## The light's holder

A frame on the wall needs its LED at the height the walls were cut for, turned towards the wall, which
is away from the room. `Result::holder` is the part that does it, printed beside the lamp: a tube that
plugs into the hole of the back plate and takes the wires, and a cap with a hole for a round LED
(`led_diameter`), carried by two arms from the tube's tip. What it shades is kept small and is drawn
in the preview:

- The tube ends at least 12 mm short of the light and tapers, so its shadow stays in the middle of
  the back plate.
- The arms are blades edge on to the light and pass it about 7 mm away, which makes each shade a
  wedge of a few degrees. They point at two corners, where the walls' joints draw a line anyway.
- The cap is in front of the light and shades nothing on the wall. It hides the LED from the room.

There is no holder when the hole is too narrow for the tube, or the light too close to the walls.

## Pictures

An SVG's dark fills and strokes cast shadow, and light ones drawn over them take it away, in document
order. Paths are flattened and strokes widened in `ShadowBox.cpp` itself: `NSVGUtils` heals fills with
a rule that drops outlines wound clockwise, circles and rectangles among them, loses the strokes of
curved paths, and returns shapes moved off the page to their common middle. Dashes are drawn as whole
lines. A raster picture is traced with marching squares at a threshold.

## The gizmo

Loading a picture puts the lamp on the plate at once and the gizmo goes on editing it. A value that
moves rebuilds the lamp in memory and redraws the wall preview (`rasterize()` of `Preview::bright`
into a texture); the object's meshes follow when the edit ends, one undo step each.

The preview is softened to what a real light gives: each edge is blurred over the LED's size times
how many times farther from the axis the wall point is than the lamp's edge, less one, and the wall
dims with its distance from the light. A point light would draw the outer part of the picture far
sharper than a print can.

What a lamp was made from stays with the lamp. The parts the gizmo generates carry
`ModelVolume::shadow_lamp`: the walls hold the design (the picture's outlines and every setting) as
one line of text from `design_to_text()`, the back plate and the holder a word that names them. The
text goes through the undo stack and into copies with the volume, and into the project file as an
`orca:shadow_lamp` element of the part, which versions that do not know it pass by. The panel reads it
again whenever it differs from what it shows, which is how an undo or another selected lamp reaches
it. Text from a file is not trusted: sizes are brought within bounds, and outlines that lie nowhere a
picture can make it no design. An edit replaces the generated parts only, so parts the user added to
the object stay, and splitting a part ends its being a lamp. Only the pixels of a raster picture are
kept for the session alone: its threshold can be moved in the session that loaded the file.

With nothing selected the canvas closes an open gizmo on the first move of the pointer. This gizmo
starts with nothing selected, so it takes those moves for itself.

Over MCP the gizmo opens with `widget_click {target: {gizmo: "Shadow Box"}}`, takes its picture with
`gizmo_pick_file {action: "shadow_box_picture", path}`, and its panel's fields are ImGui items.

The panel is laid out as the texture displacement panel is: a fixed width pinned to the right edge of
the canvas, a header with the Standard / Pro switch, a body that scrolls as one and a footer with the
buttons that end the edit or start another lamp, above which a warning of loose pieces stays in sight.
The body is sized so that the footer stays above the bottom of the canvas and above a notification
open in that corner. Standard shows the picture, the kind of lamp and how it prints as picture cards,
and its size; Pro adds the picture's shift and the fine tuning.

A frame lamp printed assembled stands on the plate as it will hang on its wall, so the plate plays the
wall: the gizmo draws the preview texture on the plate's plane around the lamp, with the light at its
height above the back plate and rays to the corners of what it shades. The drawing follows the object's
instance transform. Other lamp types and the flat layout have no wall in the scene to draw on.
