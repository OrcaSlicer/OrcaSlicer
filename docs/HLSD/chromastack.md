# ChromaStack - High Level Design

## Purpose and scope

ChromaStack prints a colour picture on a single face of a model: a few filaments are printed one on
top of another, the printer swaps filament at fixed layer boundaries, and the *height* of every
pixel decides how many of those layers reach it. Filament is translucent, so a pixel that stops
part-way through a run shows a blend of that run's filament and whatever is under it, which is
where the colours come from - far more of them than there are filaments loaded.

This is that model inside OrcaSlicer, as a mode of a texture displacement layer. The picture and
the filament stack are the input; the output is a grayscale height map and a set of filament swaps.
Nothing about it is a new pipeline: the height map is handed to the layer the user painted, so the
existing projection, preview and bake turn it into real geometry, and the swaps are handed to the
object's height ranges, which is the slicer's own way of printing a Z band in another filament.

It does not import other filament-painting tools' project files, and it does not choose the filaments or
their order - that is the user's artistic decision, and the panel exists to make its result
visible before the print.

## The colour model

`libslic3r/ChromaStack.hpp` holds the whole of it, free of any GUI dependency, which is what lets the
solve run against plain image bytes and be unit tested.

A **stack** (`ChromaStack`) is a list of **bands** (`ChromaBand`), bottom-up: a filament and
how many layers it gets. Alongside them it carries the print's layer height, which the colours
depend on directly, and the **base**: how many layers of solid backing the picture sits on.

The base is not a band. It is a measurement of the model - everything below the painted face, often
a hundred layers or more on a tall part - while a band is a handful of layers the user chooses. It
prints in the bottom band's filament, because that is what is loaded when the print starts, so it
extends that band's height range down to the first layer instead of being a swap of its own. Only
the bands are quantized into the height map, which is why the 255-layer limit
(`CHROMA_MAX_RELIEF_LAYERS`) bounds the picture and not the stack.

Each filament carries its **transmission distance** (TD), the usual measure for how deep
light gets into it: about 1 for an opaque filament, 4 to 7 for a usefully translucent one, 8 and
above for a nearly clear one. TD lives in the filament preset, as
`filament_transmission_distance` - it is a property of the material, so it belongs with the
material and ships with a profile rather than being retyped per project. It has no effect on
slicing.

`chroma_palette()` turns a stack into the colour it shows at every possible column height, which
is all the solver ever needs. The model is Beer-Lambert absorption, layer by layer: a layer of
thickness `h` in a filament of transmission distance `TD` passes

    T = exp(-h / (CHROMA_TD_OPAQUE_FRACTION * TD / 3))

of the light from under it and shows its own colour with the rest, so walking up from an opaque
base,

    C_k = (1 - T_k) * c_k + T_k * C_(k-1),  C_0 = c_1

The constants say what TD means in physical terms: a filament stops showing what is behind it at
about a tenth of its TD number (`CHROMA_TD_OPAQUE_FRACTION`), and three e-folding lengths of
absorption pass 5% of the light, which is where the eye stops seeing through. Those are calibrated
against how the community's TD step prints behave, not derived from first principles - TD is an
empirical scale.

HueForge's wiki words TD as the thickness of a block that stops 95% of the light, which read literally
is ten times this scale. HueForge's own prints, a few millimetres thick, could not blend at that scale,
and AutoForge, the open HueForge-compatible solver, reaches full coverage at `0.1 * TD`. The scale here
is that one; only the curve differs, AutoForge's coverage rising as the square root of thickness where
this is an exponential, and the two agree within a few percent at both ends of a run.

How fast that happens is the single most useful fact about a stack, and `chroma_layers_to_opaque()`
is it: a filament hides what is under it at about a tenth of its TD, so how many *layers* that takes
depends entirely on how thick they are. TD 4 covers in two layers at 0.2 mm and in five at 0.08 mm.
Below about two layers a band has no intermediate colours at all - the picture can only use the
filament or not use it - which is why an otherwise sound stack prints as flat steps at a coarse
layer height. The panel reports the number under the palette ramp, and warns when it falls below
two, because nothing else makes it visible: the filaments look fine, the bands look long enough, and
the result looks like the colour model is wrong when it is the layer height.

How many of a picture's layers actually earn their place is a second question, and
`chroma_distinct_levels()` answers it: a band eventually hides what is under it, and another layer of
it then shows the colour the one below already showed. It is measured against the palette rather than
against TD, because how long a band keeps paying depends on what is under it as much as on the
filament - a light band over a dark one is finished in four or five layers, while a dark one over a
light one goes on moving the colour perceptibly well past the depth at which it is nominally opaque,
since the last few percent of light coming through still shifts a near-black colour. `Trim` shortens
each band to its last layer that still changes anything.

Beer-Lambert is also the only model that stays self-consistent applied per layer: transmittance
multiplies, so a run of n layers of one filament passes `exp(-n h / d)` whether it is composited in
one step or n, and the palette therefore does not depend on how the stack happens to be cut into
bands. A unit test asserts exactly that. Compositing is done on linear light, because the quantity
being attenuated is light rather than an sRGB code.

The base is assumed opaque. That is what makes a column's colour depend only on the layers above it,
and it is why the panel warns when the base is thin.

### Lit from behind

All of the above is a print with the light in front of it. A lithophane is the same stack with the
light behind it, and it is a different colour model rather than a different view of the same one: what
the eye sees is the light that got through the whole column, so the transmittances multiply, each band
tints what passes through it, and thicker means darker rather than more opaque. `chroma_palette()`
returns the same shape in either mode, which is what lets the solve, the swaps and the preview shader
stay exactly as they are.

The two modes do not share a density. Front lit, a layer hides the colour behind it at about a tenth of
its TD (see above): light reflected off a deeper layer crosses the layers over it twice and is
scattered off its way on both. Light from a lamp crosses once, and scattered light still counts, so
`chroma_backlit_layer_density()` is the front-lit density times `CHROMA_TD_OPAQUE_FRACTION`: TD
millimetres of a filament stop 95% of the lamp, HueForge's definition read literally. That is what a
real lithophane does - two or three millimetres of white PLA pass a few percent - and the front-lit
scale took a back-lit plate to black in three layers. The palette's back-lit walk, the lithophane band
order and the shaders' transmitted light all use it, the shaders through a `backlit_scale` uniform on
the density they already have.

Three things invert with it, and they are the user's problem rather than the model's, so the panel says
so instead of silently compensating. The filament that passes the most light belongs at the bottom,
because every column holds it and a dark band there starves the whole picture. The base is part of the column rather than an opaque backing, so it wants
to be a layer or two, and a picture on a hundred-layer base is black. And a stack solved for one lamp
is not solved for another: the lamp's colour and brightness are part of the palette, which is why they
live on the stack and are hashed into the key that decides when a re-solve is due.

A third mode sits between the two, because most back-lit prints hang in a lit room rather than in the
dark: with the light behind *and* in front, some of what reaches the eye came through the column and
the rest bounced off its face, and the two add. `chroma_palette()` runs both walks and mixes them in
linear light, which is the only space where adding two lights means anything, by a balance the user
sets. It is a mode rather than a view because the sum is a different set of colours from either walk,
and a stack chosen against the lamp alone washes out the moment room light lands on it. The balance is
part of the palette and so is part of the solve key.

Because those three are what make a lithophane rather than the light alone, the panel has one action
that does all of them, `chroma_make_lithophane()`: it lights the stack from behind, sorts the bands
by the light one layer passes, its transmission distance and its tint together, most first, while
keeping each band's layer count (every column holds the bottom band, so one that blocks light there
would darken the whole picture), cuts a generated plate's base to two
layers and takes it off automatic, and gives a lamp still at the plain default a neutral 4000 K. A
picture painted onto a model keeps its base, which there is the model under the face and says where
the swaps go. It does not invert the
picture: the solve matches colours against the back-lit palette, where a tall column is a dark one, so
it already puts the thick columns where the picture is dark.

The lamp is chosen the way lamps are sold: three whites by colour temperature, the five coloured LEDs,
a white of any temperature, or any colour. A temperature becomes a colour through
`chroma_kelvin_to_rgb()`, a fit to the blackbody locus normalised so its brightest channel is 1, since
brightness is the lamp's intensity and not its colour. The palette reads only `led_color`;
`led_kelvin` is kept so the panel can show the temperature a white was given.

## The solve

`chroma_solve()` maps each pixel of the picture to the column height whose palette colour is
closest to it, perceptually: both sides go to CIELAB and the match is a CIE76 distance. It runs in
stages - palette, match, dither, retouch, quantize - because everything that corrects a solve has to
hook in at a defined point rather than be folded into one pass, and `ChromaSolveOptions` is what the
caller sets per run rather than per project.

The metric is one of those options. CIE76 is the interactive default: a 1-D palette of a few dozen
entries makes the extra accuracy of CIEDE2000 hard to see and the cost of it easy to feel, several
hundred million comparisons for a large picture. The pass whose height map is actually printed asks
for CIEDE2000 instead, which is affordable only because the solve runs on a worker rather than on
the UI thread.

Resolution is bounded by what can be printed, not by what the picture happens to carry. The live
path works at 1024 texels on the longer side; the bake works at two texels per nozzle width, which
for a photograph on a postcard-sized plate is roughly a twentieth of its pixels. A region narrower
than an extrusion cannot be printed in a colour of its own, so the texels past that point buy
nothing and are paid for twice, once in the match and once in the map the bake samples.

Optional Floyd-Steinberg error diffusion, serpentine, trades the bands a photograph shows across a
sky or a cheek for fine stipple. Off by default, since stipple is the artifact rather than the cure
for flat-coloured artwork - and forced off for artwork whatever the setting says, since the decode
can tell a palette-exact picture from a photograph (`DecodedHeightTexture::palette_exact`) and such a
picture is also resampled nearest-neighbour so its edges stay hard. Artwork saved with lossy
compression counts too: a JPEG scatters each fill into thousands of colours a few units apart and
rings along every edge, so the decode takes it for a photograph, and solved as it is the noise lands
on neighbouring heights and pits fills that should print flat. `chroma_find_fills()` recognises such a
picture - nearly every texel close to one of a few colours that lie far apart, where a photograph or
a material texture that clusters as tightly does so into colours that run into one another - and the
solve puts every texel near a fill back on it before matching. A picture the user blurred is left
alone, since soft edges are then what was asked for. The diffusion works at a cell
sized from the extrusion width rather than per texel: a one-texel column is dropped by the slicer, so
a per-texel dither promises a colour the print cannot make.

Four things come back: the per-pixel layer count, the same thing as an 8-bit grayscale height map
(0 at the base, 255 at the top of the stack), the palette colours chosen as an RGB image, and the
colour difference at every pixel as a second grey image. The quantization belongs to the solve rather
than to the displacement because the relief's steps have to land on layer boundaries, and a grey
level is the only channel the displacement reads.

The solve also reports the mean and worst colour difference it had to accept. That is the only
honest answer to "will this stack reproduce my picture": under about 5 is a good match, over about
15 means the filaments cannot reach the picture's colours and no number of layers will help. The
per-pixel image is the same answer without the averaging, which is what makes it actionable: a mean
of 5 says nothing about the one red roof the filaments cannot reach, and the overlay that draws it
(see "Seeing the colours") is where a correction is decided.

### Correcting one part of a picture

A solve is one rule applied everywhere, and there is always somewhere it decides wrong. Everything
else on the card changes the whole picture to fix one part of it; `ChromaRetouch` is the part that
does not. An edit is a region of the picture plus what to do with it - move it by a number of layers,
or take it to the top of a named band - and the edits apply in order after the match and the dither.

The region is a run-length encoded 1-bit mask over the picture's own grid, sampled nearest-neighbour,
so one stroke painted once holds for the coarse interactive solve and for the full-resolution bake
alike. Runs rather than rectangles because a brush stroke does not decompose into rectangles cheaply,
and a mask rather than a vector shape because what is painted is a region of a raster picture.

Each edit carries an enabled flag, because the useful question while judging a correction is what the
picture looks like without it.

## How it attaches to a texture displacement layer

A ChromaStack layer is an ordinary `TextureDisplacementLayer` whose height map is computed rather than
imported:

- `chroma_source` keeps the picture the user chose, so the solve can be redone whenever the stack,
  the layer height or the picture changes;
- `chroma` is the stack;
- `image_data` - the same field every other layer uses - holds whatever the last solve produced.

So everything downstream needs no changes at all and knows nothing about colour stacks. It also
means the solve writes `depth_mm` (the relief is exactly as tall as the layers above the base) and
pins `invert`, `midlevel` and `smoothing`: blurring a solved height map moves its steps off the
layer boundaries they were solved for.

Two things downstream do know. The displacement rounds a ChromaStack layer's height sample to a
whole number of print layers (`sample_layer_height()`). The height map holds whole layers only, but a
bilinear tap between two terraces reads a height part way between them, and the colour of a printed
point is decided by which layer top its surface clears. On a slope those part-way heights are where
the colour changes, and the bake's simplification flattens such a slope into a few large planes,
whose straight intersections with the layer tops then cut the picture into shards of the wrong
colour. Rounded, the edge between two levels still follows the bilinear outline, and each side of it
is a flat terrace the simplification removes without moving any colour; it is also what the slicer
does with a slope, printing a layer where the surface is above the middle of it.

And the bake's resolution and budget, when left on automatic, are the print's rather than the
model's: 0.2 mm triangles and 2000 k of them (`recommend_v2_resolution()`). A picture is judged by
its colours, and those triangles carry an outline as finely as a 0.4 mm nozzle draws one, so the
panel does not show the Quality controls in this mode.

Colour by filament swap and the layer's own `color_enabled` (one filament per triangle, via
`mmu_segmentation_facets`) are mutually exclusive, and the panel enforces it. They are two
different ways of colouring the same surface, and painting the relief per triangle would hide the
very stack the heights were solved against.

## The filament swaps

`chroma_ranges()` turns the bands into Z bands in the object's own coordinates, merging any two
adjacent bands that share a filament, since nothing is swapped between them. The panel writes them
onto the object as `layer_config_ranges`, each range carrying `extruder` - which
`apply_to_print_region_config()` spreads over every feature filament the range does not otherwise
override, i.e. the whole band prints in that filament - and `layer_height`, both because the solve
is only valid at the height it was run at and because `layer_height_profile_from_ranges()` reads
that option without checking it is there.

Height ranges rather than colour-change custom G-code: they are object-relative, so they survive
the object being moved, they are saved in the project file, and they appear in the object list where
the user can see and edit them. The cost is that an object can only have one set of them, so
applying a stack replaces whatever ranges the object had, with a confirmation when it had any.

`ObjectList::rebuild_layer_ranges()` mirrors them in the object tree without touching the
selection - changing the selection while a gizmo is open tears the gizmo down under the user.

## Geometry the model assumes

A filament swap happens at one Z across the whole plate, and the relief grows along the painted
surface's normal. The two agree only where that surface is horizontal, so:

- the painted patch's height above the bottom of the object is what the base layer count has to
  match, and the panel measures it from the patch and offers the number rather than leaving the user
  to work it out;
- a patch that is not flat in Z gets a warning, because its colours will only be right where it is
  level. The relief itself is still computed, since a gently domed plaque is a legitimate thing to
  print and only the user can judge how much error is acceptable.

The model itself is the user's: the stack needs a slab of the base thickness with a face to paint,
and nothing here creates or thickens geometry.

## Seeing the colours

The colours are blends of translucent filaments. No single filament makes them, so they cannot be
expressed as the per-triangle filament assignment the 3D scene paints with, and there is nothing for
the ordinary view to draw. They exist in two places: the sliced preview, which shows the filament
bands as they print, and an overlay the gizmo draws over whatever surface is on screen.

That overlay is a shader, `resources/shaders/*/chromastack.*`, and it composites the stack itself,
per fragment, with the same Beer-Lambert absorption the solve used. `chroma_layer_density()` is the
one place the relation between a transmission distance, a layer height and an absorption lives, so
the two cannot drift apart: the palette and the shader both ask it.

It walks bands rather than layers, which is exact rather than a shortcut - a run of n layers of one
filament passes `exp(-n d)` whether it is composited in one step or n - so a stack of sixteen bands
costs sixteen iterations however many hundreds of layers it has. The base goes into the bottom band,
being the filament it prints in.

Compositing there rather than reading a table is not the same picture computed a harder way. A table
indexed by height holds the answer for one geometry, a column seen straight down, and the two places
that is not true are exactly where a print is looked at:

- **At a grazing angle** the light leaving the surface crosses each layer along the view ray rather
  than straight up. It passes through more filament, and the colour deepens. The shader measures that
  path against the stacking axis in eye space and lengthens the absorption by it, clamped, since a ray
  running along the layers passes through no stack at all.
- **A wall is not a column seen through.** It is the cut side of the layers at that height, backed by
  more of the same filament, so it shows that band's own colour rather than the composite - which is
  why the side of a ChromaStack print is a set of stripes while its top is a picture. The shader
  blends between the two by how far the surface faces the stacking axis.

A band edge still lands exactly on the layer boundary however coarse the triangles are, and it all
still works after a bake, when the relief is real geometry and the height map is attached to nothing
on screen: the colour comes from the fragment's own height, and the mesh carries none of it.

On top of the colour the shader tries to look like printed plastic, because a flat shaded colour
reads as a rendering and the whole point of the overlay is judging a print:

- the terminator is **wrapped** and the grazing angles **glow**, both scaled by the transmission
  distance of the filament on top - filament translucent enough to be worth stacking scatters light
  rather than reflecting it, and an opaque stack correctly gets neither;
- the walls carry **layer lines**, a groove at every layer boundary that also modulates the
  specular, so a wall glints in stripes as a printed one does. Terraces get none: a terrace is one
  layer's top surface and has no lines to show.

Both effects are driven by the fragment's height, so they are free of any texture or UV, and both
fade out through `fwidth` once a pixel covers more than about half a layer - lines finer than a
pixel are noise, and a colour read from one layer out of the dozen under a pixel flickers as the
camera moves. The palette lookup slides off the texel centres over the same range so the linear
filter averages the bands a pixel covers instead of picking one of them.

The overlay is drawn pulled forward and without depth writes, the same pass the painted-colour
overlay uses, since it is the same surface as whatever is underneath it.

### Lateral scattering

The walk above is the light that goes straight through, and it is exact. It is not all of the light.
Filament is a dense scattering medium, nearer to wax than to glass, so some of what enters at one
point leaves at another: a print is softer than the stack it was solved from, and detail finer than
the depth at which the filament stops hiding what is under it does not survive the plastic at all.
Without this the preview drew hard terrace edges that no print has ever produced, and told the user
the match was good at a level of detail the material cannot hold.

It is computed in the picture's own space rather than on screen. The picture is flat and the shader
already reconstructs its uv in closed form for the error overlay, so the radius can be stated in
millimetres on the print and stay the same however far the view is zoomed. A screen-space blur would
have to re-derive that radius per fragment, would smear across silhouettes, and would need a resolve
pass this gizmo does not have - and the 110 profile cannot blit a depth buffer to get one.

The source is the solve's own prediction, uploaded at the solve's resolution rather than the card's:
a thumbnail texel is most of a millimetre on a plate, and the effect is a fraction of one. Thirteen
taps on two rings approximate the diffusion, and what is added back is the *difference* the
neighbourhood makes rather than the neighbourhood itself, so everything the walk knows about grazing
angles and walls survives untouched. Walls are excluded by the same factor that already decides
whether a fragment shows its band or the column through it: a wall is the cut side of the layers and
has no picture on it to diffuse.

The radius comes from the filament on top, because that is the one the light has to get into and back
out of, and it is the same depth `CHROMA_TD_OPAQUE_FRACTION` encodes - a medium that absorbs over a
distance scatters sideways over about the same one. Back lit the light crosses the whole column
instead, so the radius becomes the stack's own depth, which is why a lithophane loses fine detail.
The strength follows the same translucency that drives the rim and the wrapped terminator: an opaque
filament sends almost nothing sideways.

It is a view, not a print setting, so it switches off for anyone who wants to see the solve's own
terraces, and it is on by default because the softened picture is the one the printer makes.

The same shader draws the other things there are to see. Back lit it composites the transmitted light
instead of the reflected light, by the same per-band walk and the same grazing-angle path, with the
lamp's colour and brightness as uniforms; lit from both sides it weighs that against the reflected
light by the same balance the palette used, so the preview and the colours the solve was chosen
against stay the same picture. Face down it measures each fragment's depth from the top of the stack
instead of the bottom, since the painted face is then the plate's underside and what a fragment is
seen through is the filament above it rather than below it: one uniform, and the walls and the layer
lines follow from it. And it can draw the solve's error image in place of the
colours: a ramp from the unlit surface grey through amber at a difference of about 5 to a saturated
red at 25 and above, keeping the shading and the layer lines so the shape is still legible. The ramp
falls monotonically in luminance, so it survives a greyscale screenshot and a colour-blind reader
rather than relying on hue alone. The error has no height to be indexed by - two pixels at the same
height can be wrong by different amounts - so this is the one thing the shader reconstructs the
picture's own coordinate for, in closed form from the fragment's world position, through the same
projection the bake samples by.

### Why these colours

The error image answers *where* a solve failed, per pixel, on the model. It cannot answer why, and the
three usual answers look identical from a red wash over one flower: two filaments competing for the
same depths so the swap between them buys nothing, a band whose top layers repeat the colour the layer
below already showed, or a picture whose colours are not in the drawer at all. The three have
different fixes, and a user who cannot tell them apart will try all three.

`ChromaDiagnostics` puts the stack and the picture side by side in the one space where the question is
legible: hue against lightness, in CIELAB's own cylindrical coordinates. Lightness is the axis the
relief works along, because a column's height reaches the eye mostly as tone, which is why two
filaments of the same L\* give a tonal ramp that does not ramp however different their hues are.
Plotting a\* against b\* instead would mix the two things a stack is chosen for onto axes that
answer neither.

What the stack can reach is `chroma_palette()` and what the picture wants is `chroma_histogram()` -
both already exist and neither is reimplemented. The reach is drawn as a curve through the palette's
own consecutive levels, so where it doubles back on itself a swap is being paid for twice; the wants
are a cloud weighted by how much of the picture each colour is, so distance from cloud to curve is
what cannot be printed. A level that prints none of the picture is drawn hollow, which makes a dead
stretch of the curve visible as a run of them, and a near-grey is drawn faint because its hue angle is
arithmetically well defined and means nothing.

The analysis carries no GUI at all, deliberately: the same measurement has to be printable as ranked
sentences and drawable as a chart, and a panel that wants either should not have to measure again. It
is computed in the solve job, where the picture exists at the resolution the solve saw, and carried
back rather than asked a second time.

Two metrics on purpose. Everything measured against the picture is CIE76, so it is the same number
`chroma_stack_error()` minimised when the filaments were picked and the findings cannot contradict the
picker. The stack's judgements about itself are CIEDE2000, because those are threshold tests at a
just-noticeable difference, which is exactly where CIE76 is unreliable.

The card shows the worst finding on one line and puts the chart behind a button. A user who is not
looking for the diagnosis still has to be told there is one; the chart is where the claim can be
checked.

### The layer slider

Which swap bought what is not a question the finished picture can answer. Every band sits under every
band above it, and a band that contributed nothing looks exactly like the band that carried the
picture. So the preview can be stopped at a layer: everything already finished below that line keeps
its colour and does not move, and everything still to come shows the colour the stack had reached by
then, which is what the print on the bed actually looked like at that moment.

It costs one clamp in the shader, because the walk is already layer by layer from the bottom, and one
uniform. The limit is held as a layer index rather than a fraction of the stack, so it survives a
re-solve that changes the depth, and the top of its range is the finished print, so the slider rests
there instead of being a mode that has to be switched off. The millimetre height rides along in the
slider's own text, since a layer number means nothing on a stack whose layer height was set somewhere
else.

The use it is for: stop just below a band and then just above it, and see whether the picture moved.
If it did not, that band is paying for a filament swap and buying nothing, and `Trim layers`
should have caught it.

It is not on the card, and neither are the preview's softening, seeing through the thin places, or
the debug views below. Each is for taking a solve apart rather than for making a picture, and each
rests at the value the preview is judged by: the whole stack, softened, opaque, with no debug view.

### Where a fragment sits on the stack

The overlay reads a fragment's colour from its own height, so the one number everything else rests on
is how far up the stack it is. Both orientations measure that from the plate's picture plane: the
bottom of the object's mesh as it stands *before* the preview displaces it. The undisplaced box is
the only frame the two share - face up the relief grows the box, and a box that followed the preview
would move the origin the shader measures from every time the solve changed.

Face up, the relief rises out of that face and a fragment's height above it is its depth into the
stack directly.

Face down the plate still rests on z = 0 and the relief is cut *up into* it. The picture's face is
the plate's bottom, so a column that prints short is one whose face has been raised off the bed, and
the plate's thickness is the whole stack rather than a base plus a relief standing on it. Three
things follow from that, and each is somewhere in the code rather than derivable where it is used:

- the height map is complemented (`chroma_invert_relief()`), so a grey level still means the same
  number of layers it meant face up;
- the displacement runs *against* the surface's own outward normal, which is the only sign flip in
  `TextureDisplacement.cpp` (`displacement_sign()`). The picture's face looks down at the bed, so
  displacing it outwards would put the whole picture under the build plate;
- the shader measures a fragment against the relief rather than the whole stack, because the base is
  on the far side of the picture here: a column raised the full depth has the base directly against
  its face and is seen through nothing at all.

The last two fail silently, and both fail as something else. Displacing outwards leaves a plate whose
picture was flattened into its own bottom plane by the clamp on the resting plane before anything
could read it, so the preview is one flat colour. Measuring against the whole stack adds the base's
thickness to every column, which saturates the deepest fifth of the picture into one field and leaves
the rest a band too dark. Neither reads as a sign error; both read as a bad solve. The `Height` debug
view is what separates them from one: a flat field there is a height that never varied.

### Seeing through the plate

A print is a translucent object standing in a scene, and the overlay above draws it as an opaque one.
The missing part is the light that goes all the way through the filament and out the far side, which
is a different quantity from the light that comes back out of it (`Lateral scattering`, above) and is
the only one of the two the walk already has: the product of the bands' transmittances along the view
ray *is* what the plate lets past. Handed to the blender as the fragment's alpha, it buys what a ray
cast through the scene would have gone and fetched, for one blend per fragment, because whatever
stands behind the plate is already in the colour buffer by the time this pass runs.

One walk answers both readings. Carrying the light the filament sends back (`stacked`) separately
from what the column passes (`clear`), the opaque answer is `stacked + clear * band_color[0]` - the
stack backed by the filament the base prints in, which expands term for term to the recursion the
walk used when it composited over a backing colour - and the translucent one is `stacked / (1 -
clear)`, the colour of the filament with nothing assumed behind it, with `1 - clear` for its alpha.
So the opaque view is the same expression rather than an approximation of it, and the translucent one
costs a divide.

Three things are deliberately left opaque. A wall, because the shader knows the depth of filament
along the stacking axis and nothing at all about how far the print reaches sideways, and the side of
a plate has the body of the print behind it. A back-lit plate, because it stands in front of its own
lamp and what the shader has just drawn is the light that came through it - letting the scene show
through as well would be that light counted twice, with the thinnest and so brightest part of a
lithophane fading into the background. And the error overlay and the debug views, which are readings
rather than pictures of the print and have to stay legible over whatever the plate is standing in
front of. A surface highlight is the one place the single alpha is stretched: a clear sheet still
shows the light on its own face, so the opacity never falls below what the specular and the lit edge
reflect, or a thin spot would read as a hole.

This is the only view option that changes how the plate is drawn rather than what it is drawn as. A
translucent surface blended over an opaque copy of itself blends with the copy, so the opaque pass
has to be left out of the frame rather than covered - and with it goes the paint highlight, which is
an opaque plane over the whole volume and would block the view just as thoroughly. A stroke over a
see-through plate therefore shows its feedback as the translucent tint, the same trade the shaded
preview already makes. Leaving geometry out on the strength of a draw that has not happened yet is
the hazard, so the test that decides it repeats every guard the draw itself applies, the mesh upload
included.

Within the pass the plate is drawn twice, back faces then front faces, because blending does not
commute and the blender cannot tell which of two fragments is in front. A plate is a height field on
a slab, so along any view ray its back faces really are behind its front faces: this is the right
order rather than a cheap stand-in for one, which is what makes sorting affordable every frame. Only
the front half writes depth - the back half would otherwise occlude it, and the overlays drawn after
need a surface to sort against now that the opaque one is gone.

What it shows is worth stating plainly, because it is less than the words "see through" promise. A
finished plate is nearly opaque, by the model and by design: `CHROMA_TD_OPAQUE_FRACTION` has a
filament hiding what is behind it after about a tenth of its TD, so at a 0.08 mm layer height a
filament of TD 2 passes 9% of the light after two layers and 0.2% after five, and a plate with any
base at all passes nothing. The thin places are where this shows, and they are the places a real
print is see-through: the first layers of a clear filament, a plate that is almost all relief, or the
stack part way up as the layer slider walks it. Grazing angles go the other way - the view ray's path
through the layers lengthens, so a silhouette is more opaque than the face, which is also what a slab
of plastic does.

### The stack as its own sheets

The pass above, and everything before it, draws the stack onto a surface. A fragment of that surface
knows its own height, walks the bands from it and arrives at a colour, and the answer is exact for
the point it was asked at. What it cannot be is a stack: there is no geometry per layer, so the
layers cannot be seen apart from one another, cannot slide against each other as the view turns, and
a swap bought one layer too early reads as a colour rather than as a layer.

The layered view is the same print drawn as what it is made of. One quad per printed layer, over the
picture's own rectangle, at that layer's own height in world space - which is where a printed layer
really is, since the printer stacks them along world Z whatever the plate's frame does. Each quad is
cut back to the texels whose column reaches that height, tinted with its band's filament, given
`1 - exp(-density)` for its alpha along the view ray, and handed to the blender back to front.

So this is not an approximation of the walk. "Over" applied back to front with one sheet per layer is
the recursion `chromastack.fs` runs per band, carried out by the blender over real geometry rather
than in one fragment. What the sheets add is the parallax between layers at an angle, the relief's own
silhouette, and terraces that stand apart instead of meeting in a shaded edge. What they give up is
the shading, because a sheet has no shape to light.

The two differ in one way that is not geometric, and it is the blender's. `chroma_palette()` and the
surface pass both composite in linear light, because that is the quantity being attenuated; the sheets
are accumulated by fixed-function blending in the frame buffer, which is not a linear space and cannot
be made one per draw. So the sheet view's midtones sit a little off the colours the solve was chosen
against, by the amount an "over" in sRGB differs from an "over" in light. Correcting it means giving
the chroma passes an sRGB render target of their own rather than changing a shader, which is a change
to how the canvas is composited and has not been made.

Three things keep the two views in register. The quad is built from the *inverse* of the same closed
form `picture_uv()` evaluates, so a sheet's texel is the surface pass's texel including the offset
and the rotation. The sheets are cut by the solve's own height map, the one the displacement is
driven by, so a sheet's edge lands where the mesh's terrace does. And the fractional part of that
map is kept rather than rounded: between two texels printing different numbers of layers, a bilinear
sample reads a height genuinely part way between them, and a sheet half covered is the honest drawing
of a terrace edge that falls inside a texel.

The opaque backing is one sheet rather than its own hundreds, since the model has it stopping all the
light and nothing behind it can show. Face down, the bands are laid in reverse and the backing goes
on top of them, which is the whole of what the orientation changes here (see `chroma_ranges()`). It
is drawn only when the viewer asks for it, because at any real thickness it is simply opaque, and an
opaque sheet behind the stack hides the one thing this view exists to show: a base measured off the
model is often a hundred layers, and the picture then sits against a wall. With it off, the thin
parts of the picture let the scene behind the plate through, and that needs no flag of its own - few
sheets stop little light.

Nothing in this pass is lit, and that is the subject rather than a simplification. A sheet is its
filament's own colour at the alpha that one printed layer of it stops, and what makes the picture is
that there are two dozen of them and their transmittances have multiplied: a translucent filament
stops around five per cent in a 0.08 mm layer, so one sheet on its own is very nearly invisible and
the colour arrives only once the stack has accumulated.

An earlier version of the pass shaded every sheet, taking a normal from the height map's own
gradient and adding a diffuse term, a glint and a rim light to it. That was wrong rather than merely
expensive. Shading decides a surface's colour from where the light is; a stack decides it from how
much plastic the light crossed. Put the two in one fragment and the shading wins, because it varies
over the whole sheet while the accumulation varies only with the picture, and what comes out reads as
one lit slab with a pattern on it. The only geometric term left is the path length, which is not
light but distance: a ray entering at a grazing angle crosses more of a layer, so it stops more of
it, which is why a print deepens as it is tilted.

Lit from behind, the sheets do not composite at all - they multiply. A lithophane is not the stack
laid over a background, it is the lamp seen through the stack, so a lamp quad is drawn at the far end
and each sheet multiplies the frame buffer by its own per-channel transmittance. That is the one
place fixed-function blending can tint what is behind the plate: "over" carries a single alpha and
cannot, which is exactly the limit the surface pass runs into. Lit from both sides, the transmitted
pass is laid down first and the reflected one composited over it at the weight `chroma_palette()`
blends the two palettes with.

The backing is one sheet and not its own hundreds, but it is not a special case: it carries its whole
thickness as its density, so the shader works out what it stops the same way it does for any other
sheet. A base of any real thickness comes out of that at 0.999 and over, and a stack with no base at
all correctly lets the scene through instead of being handed an opacity it has not got.

It is offered only for a generated plate. A printed layer is a horizontal slice of world space, and
that is a sheet over the picture only while the picture is a flat rectangle lying on the bed; a
picture painted onto somebody's model has the surface pass and nothing else.

### Slicer view and finish

Slicer view draws every surface in the plain colour of the filament its own layer prints in, with no
blending and no lamp: which filament is where, the way the sliced preview will show it, as opposed to
what the print will look like. It is a uniform on the same shader rather than a pass of its own, and a
view rather than a setting, so it is not saved.

A filament's finish shapes the preview's highlight and nothing else: a silk and a matte PLA of the same
colour and TD blend identically, so the finish can never change what the solve picks. No preset carries
a finish, and every maker puts one in the product's name, so `chroma_finish_from_name()` reads it from
the words there - silk, metallic, pearl, starlight and the like are glossy, matte and terra are matte -
and the shader scales the band's highlight by it, brighter and tighter for gloss, dimmer and wider for
matte.

### In the sliced preview

The sliced preview has a ChromaStack view, offered only for a print holding a picture and the one the
automatic default opens on for it. The G-code viewer cannot composite light through a column of
toolpaths, and has no need to: the swaps sit at fixed heights, so the colour a point of the picture
shows depends only on how tall the print is there, which is what `chroma_palette()` already tabulates.
`GCodeViewer::load_chroma_regions()` hands libvgcode one `ChromaRegion` per instance of an object with a
picture: the instance's convex hull in the toolpaths' world coordinates, the object's bottom (lifted
by a raft), the stack's layer height, the colour of every printed layer, picked as the shader picks
it, counted from the top for a plate printed picture down, and a grid of square cells over the hull.
Supports, the skirt, the brim and the tower keep their filament's colour even inside a hull, since
they are not the picture, and everything outside a hull is drawn as the Filament view draws it. A belt
print gets no regions, as its toolpaths are drawn through a transform the hulls are not.

Colouring each extrusion by its own layer is right for the side of the print, which is the cut edge of
the layers, and wrong for the picture. Seen from above, a column of the picture is the topmost
extrusion over it, and that one extrusion has to carry the colour of the whole column under it, as
the Texture tool's shader does by walking the stack. So the view separates the two:

- libvgcode matches every vertex to its region and layer once, after a load, and stamps each
  extrusion of the picture at its own width into its region's grid, keeping the highest layer per cell
  (the lowest for a plate printed picture down, which is seen from below). That is the surface the
  picture is seen on, measured from the toolpaths themselves rather than from the height map, so it is
  what the G-code prints.
- `GCodeViewer::update_chroma_fields()` stops that surface at the top layer the slider shows, which is
  the print as it stood on the bed at that moment: a column taller than that is cut there, and its
  colour is the palette's for the layers printed so far. It then softens the field by
  `chroma_scatter_field()`, the same lateral scattering the Texture tool's view applies, with the radius
  and strength of `chroma_scatter_radius_mm()` and `chroma_scatter_strength()` - functions both views
  share, taken for the filament on top of the print as far as it has got. The blur is a gaussian of
  the Texture tool's kernel's second moment, separable on the grid, and counts only cells with print in
  them, so the edge of a plate does not fade into the bed.
- libvgcode gives an extrusion at the surface the field's colour of its cell and any extrusion under
  it its own layer's, so a terrace shows its column and a wall shows its stripes.

The field is worked out again only when the slider's top layer moves and the view is the ChromaStack
one, and the grid is sized to stay under about 400 000 cells, which keeps a slider step to a blur and
one upload of the colours. The radius and strength for every height the print can be stopped at are
worked out at load.

The toolpaths are drawn as ridges, whose facets light a top surface in stripes a line wide and darken
it overall. In this view the upper half of every extrusion is lit as if it were level, so the top of
the print reads as the surface it is on a real print and the picture's colours are seen as they are,
while the underside keeps its shape and the walls still show their layers. Only this view does that,
and only for a print with a picture.

### Glow and colour shift

A filament can have one secondary effect, as in HueForge: glow in the dark, or a colour that shifts
with the viewing angle. Like the finish, it is read from the filament's name to begin with
(`chroma_effect_from_name()`), with a starting colour from `chroma_default_effect_color()`, and both
can be changed per filament in the light section. Neither changes what the solve picks: the solve
matches the picture lit and seen face on, which is exactly what both effects leave alone. The effect is
saved on the band, and a band saved without one takes it from its name.

Glow is a view, lights off, offered only when something glows. `chroma_glow_palette()` is its model:
every layer of a glowing filament gives off its effect colour, `(1 - T)` of it escaping the layer, and
every layer on the way out absorbs and tints what passes the way the back-lit walk does. So a glowing
base shows through a translucent stack and is hidden by an opaque top. The shader walks the same
recursion per band in closed form, a geometric series in the per-layer transmittance, and the panel's
ramp shows the glow palette while the view is on.

Colour shift is in the ordinary view: each band's colour in the walk is mixed toward its shift colour
by how far from face on the surface is seen, measured against the surface normal because the pigment
flakes lie along the surface. It applies to reflected light only; back lit, the transmitted tint is the
filament's own.

### Debug views

A preview that looks wrong cannot say why. A stack whose relief never reached the mesh, a picture
that landed somewhere else on the model, and a walk that genuinely came out dark all end as the same
flat wash of the top filament, and no amount of looking at that wash separates them. So the shader
can draw what it works from instead of what it predicts, one quantity at a time. The C++ enum and
the shader's `CHROMA_DBG_*` are the same numbers under the same names and have to be changed together.

Each one rules out a different cause, and they are listed in the order worth trying:

- **Height in the stack** is the fragment's own depth as the walk measures it, zero at the base and
  one at the top, through a ramp whose luminance rises the whole way. This is the first thing to
  look at, because it is the one that separates a geometry problem from a colour problem: if the
  relief is there, the picture is visible here whatever the filaments do.
- **Which band** is the band that fragment's layer falls in, one colour per index, placed around the
  hue wheel by the golden ratio so that neighbouring bands are not neighbouring hues. The terraces
  should read as flat fields with hard edges; a gradient here means the depth is continuous where it
  should have been quantised.
- **Terrace or wall** is the `up` term the walk mixes with: green where it looks down through the
  column, red where it reads the cut side of the layers instead. A plate that is all red is being
  shaded as if it were edge on.
- **Where the picture lands** is the picture's own uv, black beyond its edge, which answers the
  placement question on the model rather than in the panel.
- **What the solve predicted** is the solve's own prediction image laid on the surface. Where it and
  the normal preview disagree, the solver and the shader disagree, and the geometry between them is
  what to look at.
- **Colour with no light on it** is the walk's answer with the shading removed, for when the question
  is whether a colour is wrong or merely badly lit.

A debug view suppresses the lateral scattering, since diffusing a diagnostic would blur the thing
being read, and it draws whether or not the colours themselves are switched on. The solve view falls
back to the unlit colour when there is no solve to show, because a black model with no explanation is
exactly the failure these exist to prevent.

The first thing the height view catches is the overlay's one real dependency on the rest of the
gizmo. The colours come from each fragment's height on the surface the overlay is drawn on, so the
relief has to be in that surface. The Fast view never runs the displacement - that is what makes it
fast - and leaves the overlay on the flat base mesh, where every point of the picture is at the same
height and so gets the same answer: the top of the stack, everywhere. A plate in one flat colour is
indistinguishable from a correct solve of a very dark picture, so the card says which it is, in the
problem bar, rather than leaving it to be guessed.

### Printing it in pieces

A picture larger than the bed is tiled. The planner is `ChromaTiles`, and almost all of its design is
in service of one constraint: **a filament swap is a print-Z event across a whole plate**, so every
tile has to be solved against the same stack and the same layer assignment or the colours step at
every seam.

That is made structurally impossible rather than merely careful. `ChromaTile` has no stack field, so
there is nowhere to put a second one. Every solve entry point takes a plan and a tile index and none
takes a stack, so a caller cannot route a different stack to one tile. The cuts come from a single
expression in which tile *k*'s far edge and tile *k+1*'s near edge are literally the same call, so
contiguity is exact rather than close. Tile millimetres are the pixel rectangle times the scale, never
the plate divided by the tile count, so the widths sum to the plate instead of to the plate plus a
rounding error per tile. A fingerprint of the stack is stored with the plan and checked before
printing, which catches the one remaining way to break it: the stack being edited after the plan was
made.

A dithered stack cannot be tiled seam-exactly, because error diffusion's support is the whole row, and
a retouch mask is in the picture's coordinates rather than the tile's. So the per-tile solve refuses
in that case and the caller is pushed to cutting tiles out of the whole picture's solve. Refusing is
the point: a tiling with a seam in it is worse than no tiling.

Borders go on the outside of the assembled piece only. An interior tile is handed a plate with no
frame width at all, so a builder given one cannot grow a moulding through the middle of the picture.
Spacing counts toward the assembled size without rescaling the picture, which is where the user finds
out that their gap made the finished thing bigger. Each tile carries a halo of the neighbouring
picture beyond its own edge, because a filter that looks at neighbours would otherwise behave
differently at a seam than in the middle.

A shaped plate outline is dropped when a plate is tiled, and said so rather than silently honoured: an
ellipse grown symmetrically about each tile's own centre gives nine small ellipses, not one. Clipping
a silhouette across a tiling is a real feature and a different one.

### Splitting it into parts

A stack is normally printed by swapping filament at a print-Z boundary. The other way to print it is
to hand a multi-material printer one part per band and let it change filament inside a layer, which
is what `chroma_split_bands()` builds: one closed solid per band, each the region of the plate
between the Z where its band starts and the Z where the next one does, clipped to the part of the
picture that reaches that high. The pieces share their vertices exactly rather than nearly, which is
what lets them be handed to a boolean as well as to a slicer.

The interesting decision is the fill. A stack carries its picture in the height of its columns, so
the plate it makes tapers, and a flat tile has to put something where a short column is not. There
are two places to put it, and they are different prints rather than variants of one:

- **in front of the picture**: the stack stays where a swapped print puts it, measured from the
  backing, and the fill occupies the space between the terraces and the plate's near face. That space
  is on the eye's side, so whatever fills it is in the light's way before the light reaches any
  colour. It has to be a filament that passes light, and its own haze is in the picture, thickest
  where the picture is thinnest. This is what HueForge's FlatFill plugin prints;
- **behind the picture**: the stack hangs from the plate's own face instead, so the face is flat and
  the terraces point inward, and the fill occupies the space behind them. It is then continuous with
  the backing, prints in the backing's own filament, and is never seen. No clear filament is involved
  at all.

What changes optically between them is the order in which the light crosses the bands, and only that.
A column of *k* layers holds the same *k* bands either way - the same set, in the reverse sequence -
and absorption multiplies, so the hue a column shows is very nearly the same. What does differ is the
part that depends on order: each layer's own scattered contribution, and which filament's surface the
eye is actually looking at.

The third, FlatStack, moves each column's own sequence of bands up against the flat face, so the light
crosses the same filaments in the same order as on the terraced plate, and the fill takes the rest
behind. It is the one that keeps the solve's colours exactly, and the one whose layers hold the most
filaments at once.

The parts carry their filament on themselves, and a height range's filament overrides a part's, so
making a flat tile takes the filament out of every range on the object, not only the ranges the
stack recognises as its own: one swap left behind would print every part in the filament of its
height and turn the tile back into stripes. The note shown afterwards says when it removed ranges the
picture had not made.

Face up and face down are the same split with the plate turned over, which is what `PieceSpec::mirror`
is for: the turn is taken on the levels rather than on the finished vertices, so a height is rounded
to a float once instead of twice and two pieces still meet exactly. A frame is left out, because a
swept moulding is not a height map and splitting a sweep by Z planes is different geometry;
`ChromaSplitPieces::frame_omitted` says so rather than leaving the caller to notice.

## What the panel shows

The panel belongs to the Texture tool. A volume with no layers opens on a picker with two cards,
ChromaStack and Displacement, each beside a picture of what it makes, and the one clicked adds the
first layer of that kind. The picker is
not a mode the panel stays in: once a layer exists the panel is the same whichever card was chosen,
and it comes back only when the last layer is removed. While it is up the brush does nothing, since
there is no layer for a stroke to land in.

The kind of a layer is the layer's own, chosen when it is added. The chip in the card's header is
also the control that changes it: there are two kinds and one of them is the current one, so the chip
is the switch rather than something that opens a switch, and clicking it converts. Converting keeps
everything -
a picture's stack survives a trip through being a relief layer, and a relief layer's texture becomes
the picture it is solved from, a height map being a picture with no colour in it. Converting away
from a picture clears the swaps it wrote, and only those.
There is no panel-wide mode, so one object can hold a picture on its face and a knurl on its rim, and
a card never shows a control that cannot do anything on it. A picture cannot be reordered (anything
printed over it buries the colours) and an object may hold only one, refused when the layer is added
rather than when its swaps would overwrite the first one's.

The card carries the four things a user decides and nothing else: which picture, which filaments in
what order and how deep, whether the result is good enough, and - as a single row of `2 3 4 6` -
how many colours to spend. Everything else is either derived or rare, and either shows as a state
chip or sits on a later step of the card.

### The solve and the swaps are not buttons

A height map that has to be asked for can be out of date, and a set of swaps that has to be applied
can be missing - and both of those states then need a warning to explain themselves. `chroma_settle()`
removes the states rather than the warnings: every edit marks the stack, and once it has held still
for a moment the layer re-solves and writes its swaps, the way the preview already rebuilds itself.

The swaps are the object's height ranges, not the layer's, so writing them automatically needs a
rule about whose they are. The stack remembers a fingerprint of what it last wrote
(`ChromaStack::applied_ranges`); the automatic path writes only when the ranges are empty or still
match that fingerprint, and otherwise leaves them exactly as they are and says so with a chip, with
a button that asks before replacing them. The panel never takes over something it was not given.

Nor does it write swaps for a picture with nowhere to go. The swaps sit at the height of the painted
face, which is what the base counts up to, so until a face is painted there is no height to put them
at, and the default base would land the colours a few layers above the bed. The 3D view leaves such a
picture out for the same reason; the card still shows it, solved, so the choice of picture and
filaments can be made before the face is. For a picture painted onto
a model the base follows that face (`chroma_follow_face()`), every frame and whichever step is open,
since the paint can change on any of them.

The filaments follow the project the same way. A stack starts with every filament the project has,
and remembers how many that was (`ChromaStack::filaments_seen`). A filament loaded afterwards is put
on top of the stack as a band of the average depth and the picture is solved again
(`chroma_follow_filaments()`). Only filaments numbered from the remembered count up are new, so a
band the user took out of the stack stays out; a filament removed from the project only lowers the
count, and its band stays on the card for the user to replace. A stack saved before the count
existed reads it as 0 and takes the current number without adding anything.

### Looking at it closely

The card's comparison is the width of the panel, which is too small to tell whether a face is still
the face. Double-clicking it, or its corner button, opens the same split view in a window of its own
(`ChromaCompareFrame`): an ordinary top-level window that can be maximised or moved to a second
screen and left there. It draws the picture and the prediction at the solve's resolution, the
picture downscaled to match, so both halves of the split are the same grid. The gizmo pushes new
images into it when a solve lands or the picture or its filter changes, hides it when the layer it
shows goes away, and destroys it with the tool. It is painted in 2D rather than drawn with GL, so it
needs no second GL context.

The right side of that split has three views, chosen by tabs along the window's top: the colours the
solve predicts, the same print lit as it will be seen, and where the picture is out of reach. The lit
view (`chroma_render_lit()`) is the prediction shaded by the relief the solve wrote: a raking light
from up and to the left picks out the steps a swap leaves, a band's finish decides how much of a
highlight its edges throw, and a face-up print shows the extrusion lines of its top layer where the
grid is fine enough to draw them. None of it changes which colour a column is, so it is drawn over the
prediction rather than solved into it, and a flat print renders as exactly its prediction. Lit from
behind, the relief is mostly lost in the light coming through it, and so is most of the shading; face
down, the picture's face is the build plate's and there is nothing to light but the colours.

The Color analysis window draws the same two sets of colours a second way, on the classic gamut
diagram: the CIE xy horseshoe of every colour there is. It is the picture people already know as
"colour gamut", which is why it won over the polar wheel and the a*b* map tried before it. It answers
one question at a glance, so it holds two regions and one number and nothing else. It shows the part
of the horseshoe around those regions rather than all of it (`chroma_gamut_view()`): a filament stack
reaches a small patch around the white point, and drawn whole the diagram spent its area on colours no
stack comes near. A ring marks white, so the patch can still be placed. The horseshoe is
dimmed and half greyed so it reads as the map rather than as content, the region the filaments can
print is a light fill with a white edge, the region the picture needs is amber hatching with an amber
edge, the part of the picture's region the filaments do not reach is red, and the share of the
picture out of reach is the number under it. Beside it, the window lists the colours that make up
that share, grouped by the colour each prints as instead, which is the one thing the diagram cannot
say; listed one by one, a photograph's hundreds of small bins were a column of near-identical colours
at a percent or two each.
Hue against lightness stays as the second view, because the xy diagram leaves lightness out and that
view says whether the stack has the tones. When the panel is in its own window the analysis window
opens over the 3D view, where it has room.

The regions are fields on an 80 by 90 grid over the xy plane (`ChromaGamutMap`), computed by
`chroma_gamut_map()` at the end of `chroma_diagnose()`, so once per solve on the worker; the gizmo
turns a map into one texture the first time it draws it, keyed by the map's serial number.

- The reach is the palette's path, consecutive column heights joined by the colours mixed in linear
  light between them, widened by `CHROMA_DIAG_GOOD_DE`. At one filament order every column height is
  one colour, so a stack alone prints a path, but a printed picture never shows one height alone: the
  dither puts neighbouring heights side by side and light scattered sideways in the plastic averages
  them. The widening is the colour difference the card already calls a good match, so a chromaticity
  inside the region is one the solve would call matched.
- The picture's region is its histogram bins spread with a Gaussian two cells wide and weighted by
  their share, cut at the density that holds nine tenths of the weight, so a photograph's stray
  highlights do not stretch it. A cell is red where most of the weight on it comes from colours whose
  nearest printable colour is further than `CHROMA_DIAG_UNREACHABLE_DE`.
- The number is the share of the picture's weight further than `CHROMA_DIAG_UNREACHABLE_DE` from
  anything the stack prints, measured on full CIELAB. Not the good-match threshold: a colour printed 5
  to 15 off is a close match, which the card calls ready to bake, and counting it here put half a
  photograph out of reach beside a verdict of close enough. The Color analysis window's "out of reach"
  figure is this number too.
- Lightness is out of the diagram, and that shapes two things. Every colour is placed by its
  chromaticity at a reference lightness of L* 50 (`chroma_gamut_xy()`): its a*b* scaled by
  66 / (L* + 16), which keeps the chromaticity of any colour bright enough to have one and moves a
  near-black towards the white point, where the eye sees it; placed by its plain chromaticity, a hair
  of red over black would spread a black filament's reach across the diagram. And a colour with a
  printable hue but the wrong lightness sits inside the reach on the diagram while the number counts
  it as out of reach, so it is drawn red inside the light area; the window's text says so.

The Plate step also cuts the 3D preview off at a layer, to walk the print up the stack and see what
each swap adds, and says which filament that layer is printed in.

### After the tool closes

Outside the Texture tool the Prepare tab draws every part that carries a stack in the colours the
stack prints, with the same shader and the same stack uniforms as the tool (`ChromaStackView`), over
the part's own surface. Only once the swaps are on the object: without them the part prints in one
filament and the colours would be a promise the slicer does not keep. Baked or not makes no
difference to the rule, because the view is what the print will be: an unbaked face prints flat, and
shows flat.

### Saving one

The .3mf stores a texture displacement layer as JSON with its image beside it, and a ChromaStack
layer has two images rather than one: the picture it was solved from and the height map that came
out. Both go in, and the stack itself - the bands, their filaments and transmission distances, the
base, the dither, and the fingerprint of the swaps it wrote - goes in the JSON.

The height map alone would not do. A project that kept only that reopens as a relief layer whose
texture happens to be a staircase: it still prints, but it can never be solved again, and nothing on
screen says why. A stack that comes back with no bands in it is treated as a relief layer on purpose,
since that is what it is.

### Measuring a filament

Transmission distance cannot be read off a spool and no filament preset ships one, so without a
measurement every stack starts from a default of 4.0 and every colour the panel predicts rests on a
guess. `chroma_wedge_mesh()` is the measurement: a staircase of the filament under test, one layer
taller at each step, printed over a base of a filament it has to hide. The step at which the base
stops showing through is the depth at which it covers, and `chroma_td_from_step()` turns that depth
into a TD - the same relationship `chroma_layers_to_opaque()` runs the other way.

`Plater::calib_transmission_distance()` builds the plate: the wedge, the print forced to the layer
height its steps are counted in, and two height ranges putting the base in one filament and the staircase
in the other. It is the only calibration that generates its model rather than loading a shipped one,
because the steps are layers and the layer height is the user's. Both the layer height and the first
layer's are set when the wedge is made (`ChromaWedge::first_layer_mm`): the first layer only goes into
the base, so it can be as thick as the bed needs while every step stays one layer, and the reading is
turned into a TD with the layer height the wedge was printed at rather than the stack's.

Every test plate (the wedge and the two palette charts below) is printed solid, with aligned
rectilinear fill on every surface at one angle. The tiles are read by colour, and a fill that turns
each layer makes neighbouring tiles, whose tops are on different layers, catch the light differently
and look like different colours.

It is reached from the Calibration menu, which picks the darkest other loaded filament as the base
and confirms before replacing the plate, and from a ruler beside each band's TD in the card, which
measures that band's filament and offers to put the result straight into the stack.

A photograph of the printed wedge measures it more closely than an eye can (`ChromaCalibration`,
reached from "Measure from a photo" beside the ruler). The user marks the wedge's four corners on the
photo; the steps are sampled through the homography those corners give, and the filament's TD and
colour are fitted to them through `chroma_palette()` itself, so the measurement and the solve share
one model. TD needs no reference at all: a camera's gain scales the whole curve of step colours and
TD is its shape. The colour does need one, and the wedge offers the base where it still shows through
the thinnest steps, or a white disc the user marks on paper beside the print, which is the strongest
and the only one that works over a black base. Where neither settles a channel, the preset's colour
does, and the result says so, so a colour that was not measured is never written back as if it were.

The same dialog reads the wedge by eye (`chroma_calibration_by_eye()`). Two neighbouring steps of the
photo are shown as two large blocks that touch, since a difference between two colours is seen at
their shared edge; the user walks the pair from the thick end, where every pair looks alike, towards
the thin one and stops at the first pair that differs. The thicker of that pair is the step the
filament covers from, which `chroma_td_from_step()` turns into a TD. It needs no model and no
reference, which is what makes it the check on a fit that looks wrong; it measures no colour.

The other way to get the number is that somebody else measured it. A shipped table
(`resources/filament_td`) is matched on vendor **and** colour, because a transmission distance is a
property of a colour rather than of a product line - one maker's matte PLA runs from 0.1 to 4.1 across
its colours - and a match on the name alone would hand a white filament the number measured for a
black one, which is worse than the default because it looks measured. `filament_td_import()` reads a
library a user points at, in JSON or CSV, normalizes it into the same shape and writes it under
`data_dir()`, where it is read beside what we ship. Imported entries carry where they came from, the
card says so, and anything the user set on a preset themselves still outranks both. We import such a
file rather than shipping one: the data is somebody else's.

### A filament's colour from a photo

Every colour on the card is computed from the filament's colour, and that colour is the project's for
the slot: whatever somebody picked from a swatch, rarely what the plastic looks like printed. The
wedge's fit measures a colour as a side effect, but needs the wedge. `ChromaColorPickDialog` reads it
off any photo of something printed in the filament: one mark on the plastic and, by default, one on a
sheet of white paper in the same light. `chroma_color_from_photo()` scales each channel in linear light
so the paper comes out white, which takes out the lamp's tint and the camera's white balance in one
step. The result is written to the project's colour for the slot, where the card reads every colour
from, and to the bands printed in it, so the band and the project agree and no drift is reported.

### Test prints of the palette

The palette strip shows the prediction; two test prints show what the filaments actually do, as tiles
to hold against it. The Check step lists them with the wedge as one list of test prints, since the
three are three questions put to the printer. Each opens as a new project and forces the layer height
its tiles are counted in.

- **Every colour of one stack** (`chroma_palette_chart_mesh()`, `Plater::calib_chroma_palette()`).
  A stack's colour depends only on a column's height, so its whole palette is one tile per height,
  from the bare base to the top: relief + 1 tiles in a grid, on a slab of the base that holds them
  together. The plate is printed with the stack's own swaps (`chroma_ranges()`), so a tile is exactly
  the column the picture would have at that height. Face down the tiles hang from the slab, as the
  plate's relief does. Front lit, `chroma_palette_chart_stack()` thins the base to what hides the bed,
  since more of it changes nothing a viewer sees; back lit the base is part of the colour and stays.
- **Every pair of the loaded filaments** (`chroma_combo_chart_mesh()`,
  `Plater::calib_chroma_combinations()`). One block per filament as the base, and on it a row for
  each other filament, one to N layers thick. This is the question a single stack cannot answer:
  which order of the filaments gives which colours. Every tile has a different filament on the same
  layer, so the parts are separate volumes, one per filament, and the print needs a printer that
  changes filament within a layer (an AMS or MMU). `chroma_combo_tile_color()` gives each tile's
  predicted colour from the same model.

### Choosing the filaments

`chroma_auto_stack()` answers the question the panel could previously only report on: which of the
loaded filaments reach this picture, and in what order. The order matters as much as the choice,
since a stack is filaments seen through each other, so it grows the stack one filament at a time and
tries every remaining filament at every position, keeping whichever placement loses least to the
picture. That is a few dozen candidates rather than the tens of thousands an exhaustive search over
subsets and orderings would be.

`chroma_suggest_colors()` answers the other half of that question: not which of the loaded filaments
to use, but which colours the picture would most like to be printed in, owned or not. Picking from a
drawer has a ceiling - a picture whose colours are not in it cannot be printed well out of it however
it is arranged - so this lets the colours themselves move: a weighted k-means over the picture for a
starting set, then a hill climb that walks each band's colour wherever the stack's own error falls
fastest. Each suggestion carries the transmission distance its band wants and the nearest thing the
user already has, since a colour is only half of what to go looking for.

Candidates are scored against `chroma_histogram()` - the picture's colours bucketed four bits per
channel - rather than against the picture, which is what makes trying dozens of stacks affordable. A
photograph is millions of pixels and a few hundred distinguishable colours.

How those buckets are weighted is the whole of what HueForge solves with seven luminance modes. By
coverage alone, the background of a photograph is most of its area, so the one saturated thing the
picture is *of* gets outvoted by the wall behind it, and the filaments chosen serve the wall. Two
things fix that here instead of seven modes. A bucket's weight rises with how far its colour sits from
the picture's own average, so a vivid sliver can earn a band its size would not. And the user can say
which part of the picture matters by painting it, which weights those pixels and nothing else. One
mapping with a say in what it is for beats seven mappings to choose between: the mode names never told
anyone which one their picture wanted.

The search is parallel and deterministic, which for a search is not automatic. Candidates are built in
a fixed order, scored in parallel, and the winner picked by walking the scores in that order and
keeping the first that is strictly better - so the same picture and the same drawer give the same
stack every time, which a parallel reduction that accepted whichever thread finished first would not.

A suggestion is only half useful as a list, so the card can act on it: one colour puts the nearest
filament the user owns into that band, and the whole list builds the stack from those nearest
filaments, in the suggested order and with the suggested layer counts, merging two that land on the
same filament because that is not a swap. It is the suggested colours that move the picture, but it
is the owned filament's own colour and TD that go into the band - a prediction computed from a colour
nobody owns would be a prediction of a print that cannot happen.

A band also remembers the name, colour and TD it was solved against, which is what lets a preset be
swapped under a saved project without the stack silently claiming to be something it is not. When the
project's filament in that slot no longer matches, the band's swatch carries a mark, and the mark is
the control: clicking it adopts what the project has and re-solves. Reported rather than corrected,
because adopting it changes every colour in the picture and that is the user's call.

### How close a match has to be

The match takes the nearest colour the stack can print, however far away that is. For a picture whose
colours are in the drawer that is right; for one whose are not, it smears the least-wrong filament
over a region and the result reads muddy rather than wrong, which is the harder failure to diagnose.

`match_strictness` caps the difference the match may accept. Above the cap it falls back to lightness
alone, which prints that region as a tonal relief of itself: honest about what the drawer cannot do,
and legible as shading rather than as the wrong colour. It defaults to 0, which is no cap and
therefore the match as it has always been, and old projects carry no value and read as 0.

One consequence worth stating plainly, because it looks like a regression: **the reported error goes
up as strictness goes up.** The solve records the real distance to what it actually printed, so
refusing a stand-in it cannot justify makes the mean worse while making the print better. Anything
reading that mean as a quality score will now read it backwards.

A lone texel standing several layers above everything around it is a retraction, a string and a blob,
and nothing on the plate is one texel wide anyway. Those columns come from the dither rather than from
the picture, so the solve can pull them down - after the dither, which is where they come from, and
before the retouch, because an edit is the user overruling every rule above it and a painted
single-texel column must survive the next solve. A step several texels wide is a feature and is left
alone. It is off by default and is a per-run option rather than part of the saved stack: how many
layers make a spike is a fact about the printer, not about the picture.

### The picture, and what can be done to it before solving

A picture is chosen from a gallery rather than a file dialog: built-in pictures and the user's own,
in hideable categories, so a ChromaStack card never offers height-map textures and a relief layer
never offers photographs. The window is shared with the frame gallery, since choosing a frame is the
same act - look at pictures of the options, pick one.

The adjustment panel every relief layer has applies here too, on the picture rather than on the solved
height map: brightness, contrast, sharpness, blur, hue and saturation. Saturation matters more here
than it would in a photo editor, because a stack reaches a limited set of colours and pulling a
picture towards what it can reach is often the difference between a print that resembles it and one
that does not.

Two more reduce the number of colours, last, after the others. Colors is a k-means to at most that
many colours (`quantize_palette()`), run over a histogram of the picture so it follows the slider on
any size of picture and is seeded the same way every time, so one picture always gives one palette.
Clean up is a few passes of a 3x3 majority filter, for the stray texels left along an edge where
compression ringing fell nearer a third colour; its passes are counted at the picture's own size, so
the panel's reduced preview is not cleaned harder than the picture it stands for. They exist for flat
artwork saved as JPEG, which the automatic fill search above handles when it is clear enough to judge.
These are for when it is not, or when the user wants fewer colours than the drawing has. A reduced
picture holds at most `PALETTE_EXACT_MAX_COLORS`, so it is palette-exact and is solved as artwork.

Above the sliders sit filters, which are the same adjustments as one named thing. A phone camera
offers them for a reason: the decision is made by looking rather than by understanding what contrast
does to a palette of thirty colours, so each filter is shown as a thumbnail of *this* picture under
it. They are chosen for what a filament print needs - more bite, fewer colours, opened shadows,
removed speckle, no colour at all - rather than for a look.

The filters are on the card itself, on its Picture step, as a grid of those thumbnails, because most
pictures want one and nobody has to understand a slider to pick it. Picking one tries it: the solve
reads the picture through the filter (`chroma_live_adjust()`), so the prediction beside the picture
answers at once. The filter goes to the solve rather than to the layer's own preview adjustment,
which is applied to whatever a layer's image is, and a ChromaStack layer's image is the height map
the solve wrote - adjusting that would sharpen the answer rather than the question. Keep commits it,
Undo drops it, and the sliders under the filters take it from there, on the card as well. Until it is
kept or dropped, a filter lives in this panel and nowhere else, so the readiness line says so and Bake
waits for it: a bake would print it, and the project would reopen on the picture without it.

Colour remaps change one colour of the picture into another: a pale sky into a deeper blue, or a
colour the filaments cannot reach into one they can. Each is a source colour, a target and a reach
(`TextureColorRemap`), measured as a CIE76 colour difference so that it reaches as far in a dark
part of the picture as in a light one. Within half the reach a texel moves fully, and beyond that the
move fades out smoothly, so an edge or a gradient that leaves the matched region bends rather than
breaks. The move is the shift from source to target in Lab, added to each texel rather than the texel
replaced by the target, so a sky that lightens towards the horizon still does after it is deepened.
Remaps run after the tonal and spatial adjustments and before the colour reduction: they act on the
colours the user sees and picks from, and the reduction then counts the remapped colours rather than
the ones they replaced. Where two remaps reach one texel their shifts are averaged by weight, so the
order of the list does not matter; a texel no remap reaches is left exactly as it was, and a remap
gives a grey picture colour.

They are rows on the Picture step under the sliders, added either with an eyedropper on the
before-and-after picture or from the picture's main colours, which the last solve's diagnostics
already hold. A new remap's target starts at the nearest colour the stack prints, since the most
common reason for one is a colour the stack misses; the target's picker also offers every colour of
the stack's reach. While the pointer is over a row, or over the picture with the eyedropper armed,
the picture shows what the remap reaches and dims the rest. Remaps are part of the adjustment being
tried, like the sliders and the filters: a filter picked afterwards keeps them, Keep writes them into
the new picture, and nothing of them is saved with the layer.

Committing an adjustment writes a new picture into the user's gallery and points the layer at it,
which is the same shape as the relief path: the edit becomes an asset of its own, so the picture it
came from is still there and the edited one can be used again on another plate.

### The plate a picture makes for itself

Most of what this is good at - a photograph, a poster, a piece of line art - has no model behind it
and does not want one, so the plate is generated: the picture's own proportions, a solid backing, and
a frame.

The frame is a swept cross-section, and that is how it is built rather than how it is chosen. A frame
is something looked at, so it comes from a gallery of frame definitions - a few shipped, any the user
adds - each one an outline, a cross-section polyline, and the proportions that make that moulding look
like itself. What the plate stores is which frame it is and the cross-section resolved from it at this
frame's size, so a project reopens on the frame it used and a frame whose file has gone missing still
prints, having kept its resolved section. The width and the rise stay as fields, because a dimension
is not a design: the same ogee at 6 mm and at 20 mm is the same ogee. Those two fields live in the
gallery rather than on the card, beside a drawing of the cross-section they change, since six
millimetres means nothing on a row of its own and everything next to the profile it shapes. Taking
the frame off is the gallery's first cell for the same reason - it is a choice made while looking at
frames - and so is cutting the plate to an SVG silhouette, which is a separate choice from the
moulding swept around it and can be used with any frame in the gallery.

A cross-section runs from the plate's outer edge (x 0) to the picture (x 1) and ends with a drop to
the picture's surface, written into each definition as a last sample at `[1, 0]`; the builder
forces the last sample onto the picture's surface anyway, and without that sample a climb toward the
picture would be pulled down into a slope over the last step. Most mouldings rise toward the picture,
so it sits in a raised surround; a flipped one is highest at the outer edge and falls toward the
picture. A project keeps the section it was built with (`profile_points`), so editing a definition
never reshapes a plate that has already been saved.

The picture's face is triangulated over a grid at the plate's cell size, with points along its edge
at the same spacing, and every ring of the frame is split segment for segment the same way, so the
bands between the rings still meet vertex to vertex. Without the edge points a straight side was one
edge from corner to corner, fanned out to the first row of the grid: needles as long as the picture
and one cell wide. The bake refined those into slivers microns across, a tall relief folded them over
each other, and the simplification could not undo the folds, so a framed picture came out with most
of its triangles in a one-millimetre strip along the frame.

The gallery's frames are grouped by what they are: plain bands, classic mouldings, gallery styles,
and shapes, where the plate itself is a circle, an arch, an octagon, a hexagon or a heart rather than
the picture's rectangle. An outline that keeps its own proportions is fitted inside the picture, so
the picture is cut to it; the rectangle, the rounded rectangle and the oval follow the picture.

A frame of the user's own is made in the frame designer, opened from the gallery with New frame, or
with Edit a copy on the selected frame (Edit, for one of the user's own, which is saved over in place
so the projects wearing it follow). It is the same choice the gallery offers, made one level down:
the shape and the moulding are picked from drawn examples, never from a list of names, and every
setting redraws the frame on a plate seen at an angle, which can be dragged round, and its
cross-section beside it. The shapes are the outlines above; the corner rounding applies only to
corners between straight edges, since an arch's point and a heart's notch are the shape. The
mouldings are flat, bevel, cove, quarter round, ogee, steps, beads and scoop, each with the one or
two settings that move it (a cove's depth, how many steps), plus a flip, a flat lip at the outer edge
and a small ledge beside the picture. A frame drawn before the designer existed opens with its own
outline and section as one more example, so a copy can change one and keep the other exactly.

The designer's settings are a recipe (`ChromaFrameDesign` in libslic3r), resolved into the same
outline and cross-section any definition has. A saved frame is a definition file in the user's frame
folder carrying both: the resolved geometry, which is what is built and so stays fixed if a later
version resolves the recipe differently, and the recipe as a `design` object, which is what the
designer reopens. A shipped frame may carry the recipe alone. Every outline the recipe produces is
star-shaped about its centre, because the sweep's rings are that loop scaled about the centre and a
ring that is not star-shaped would cross the next one in.

Choosing another picture for such a plate reshapes the plate to it: the plate is the picture, so a
portrait laid on a plate built for a landscape would be the picture in the wrong frame. The longer
side keeps the size it had, since that is the size the plate was given, and the rebuild lays the new
picture over the new face and solves it again.

A fresh pick takes the moulding's own width and rise, because proportions are part of what makes a
frame look like itself; a width the user has set survives browsing the gallery, because that is a
dimension they chose for this plate.

A plate can print either way up. Face up is the ordinary one and the picture carries the layer lines
of its own terraces. Face down prints the picture's face against the build plate, which comes out as
smooth as that plate is, and inverts everything about the geometry: the relief grows into the plate
rather than out of it, so the height map is complemented; the swaps come out top down, the base
printing last on top; and the backing has to be at least as thick as the whole stack, because
everything the picture is made of prints above it. The base cannot be measured from a painted face in
that mode, so it stops following one.

Face down also leaves the 3D view showing the wrong side of the print. The slicer looks down at the
bed, the picture is on the underside, and what faces up is the opaque backing, so the honest view of
what sits on the bed is a blank slab. The panel does not pretend otherwise: it offers a way round to
the other side instead, and the preview shader reads the stack from the top so that side shows the
picture when the user gets there.

### Fixing an area

The brush that paints a retouch edit works on the model, not on a flat copy of the picture. That is
where the user can see what is wrong - it is where the error overlay is drawn, and the two are meant
to be used together - and it is the only view in which the correction and the print are the same
object. A stroke is raycast onto the mesh and projected into the picture's grid through the mapping
the bake samples by, so what was painted on the print lands on the texels it covered.

The brush is measured in millimetres on the print rather than in pixels on screen, so it covers the
same part of the picture however far the camera has zoomed. A stroke is one edit: that is the unit a
user would undo, switch off to compare, or delete, and it is why the mask is accumulated until the
button is released rather than committed per motion event.

Correcting by a number of layers and correcting to a band are both offered because they fail
differently. Moving by layers keeps the shading of whatever was painted and is the gentler fix for a
face that went a band too dark; taking an area to the top of a band flattens it, which is what a
region that should be one flat colour actually wants.

The same brush paints the importance region, which is not a correction at all: it changes which of the
picture's colours the filament search and the suggestions are trying to serve, and nothing about the
height map. It is the same brush because it is the same gesture - point at the part of the picture
that matters - and keeping it one tool is what stops the panel growing a second one.

### Surfaces that are not level

A filament swap is a print-Z event: the whole plate changes colour at one height. What a point of the
picture shows is therefore decided by how high that point is, not by how far the relief stands off the
surface under it. Two consequences, and they are different problems:

- **The relief has to be made shallower.** A displacement of d mm along a tilted surface's normal moves
  the face along that normal, and the moved face stands d/cos(tilt) higher at any point of the bed -
  which is where the slicer reads a column. Every step of the picture would land above the height its
  colour was solved for. `chroma_tilt_relief()` scales the relief by cos(tilt): the most level painted
  texel's factor goes on the depth the layer carries, and only texels tilted further than that one are
  scaled in the height map, so a picture on one sloped plane keeps its map on the layer grid the bake
  rounds to. The surface is measured on the picture's own grid by `chroma_surface()`, which rasterises
  the painted patch through the same projection the bake samples it with. Past `CHROMA_MAX_TILT_DEG`
  the factor is clamped, so a nearly vertical sliver keeps some relief rather than none.
- **The surface's own rise cannot be fixed at all.** Where the patch is higher at one end than the
  other, that end is further into the stack and shows a later colour. Nothing about the relief changes
  this - only filling the patch up to a level reference would, and that would throw away the shape the
  model has. So it is reported rather than corrected: `chroma_problems()` says how many layers the
  patch rises across itself, which is how many bands the picture drifts by.

A ChromaStack picture is also pinned to the XY plane when it is sampled, instead of being blended
across the three planes the way an ordinary texture layer is. Its colours are heights, so it has to
keep its place on the plate as the surface tilts away from level; on a level face that is the plane
the blend settles on anyway, so nothing about a flat picture changes.

### Where the panel is

The Texture tool's panel is pinned to the right of the 3D view, as every gizmo's is, and a button in
its header pops it out into a window of its own (`ImGuiPanelFrame`): an ordinary top-level window that
can go anywhere, a second screen included, for when the tall panel covers the model being painted. A pane docked into the main window was tried and dropped: it
took width from the 3D view and behaved worse than a window the user places. The panel code is the same
in both places. The window has its own GL canvas (`ImGuiPanelHost`), sharing the application's one GL
context the way the 3D view and the preview already do, and its own ImGui context on the main one's
font atlas, so the fonts and the icons drawn from them are the same objects in both; the style is copied
from the main context each frame. Its framebuffer is scaled the way the 3D view's is (macOS and HiDPI
GTK), or ImGui lays out a viewport half its size. Input on the window goes into that context only and
is drawn at once, since ImGui only sees a click if it draws a frame with the button held. The window
also draws whenever the 3D view redraws, held to about thirty frames a second, and keeps drawing while a
frame still changes, so a change made from either side shows in both. A button in the panel's header
moves it back over the 3D view and another sends it out again; closing the window does the former.
Where it was left is remembered (`texture_tool_panel_place`). The Color analysis window opens over the
3D view when the panel is in its own window, where it has room.

The Check step shows the same gamut diagram at the card's width, with its two-entry legend and the
share of the picture out of reach under it; a click opens the Color analysis window on the same view.

### Starting one

A ChromaStack picture has its own toolbar button, the Image tool, and the 3D view's menu has "Add
ChromaStack picture". Both open the Texture tool in its ChromaStack mode (`open_chroma_mode()`), which
is shown as the Image tool: the same gizmo and the same panel code, so a picture and a relief share one
mesh pipeline, but under its own name and with only the picture's card. With an object selected the
tool opens on it: on its picture's card if it has one, otherwise on a single "Choose a picture", after
which the user paints the face the picture goes on. With nothing selected the button makes a blank plate,
square, at the default size and with the simple frame, the built-in Bevel (`chroma_start_frame()`), and opens the tool on it like on any other
object, so the card is complete from the first moment: every step is there, and where the picture will
be is an empty slot, clicked to choose a file, with the gallery under it. The plate takes the picture's
proportions once one is chosen (`chroma_set_picture()`). There is no separate start screen: the tool
needs an object to open on, and a blank plate is a better one than a panel of its own.

In this mode the panel carries the picture's card and nothing a relief layer needs: the header says
Image tool, there is no Standard / Pro and no mesh preparation, other layers on the object are left to
the plain Texture tool, and on a plate made for its picture, whose face is painted already, the brush,
its tools and the mesh views are left out too. The mode ends when the tool closes; the Texture tool's
own button opens it plain, every layer on show, as it always has.

### The shape of the card

The card opens with where the picture goes, because every preview under it depends on that. On a
plate made for the picture it is the frame, drawn as its cross-section with its name and a button to
the frame gallery, and a slider for the picture's longer side, the other side following the picture's
proportions; on a model it is the picture's size on the surface and its rotation. Below them the before
and after sit as one image at the picture's own shape: the picture on one side of a divider and the
print on the other, with the divider dragged across to compare them. A picture squeezed into a square
is not the picture, and two half-width thumbnails side by side were too small for the one judgement the
card is for. The line saying whether this is ready to print is under it, because every step changes
the image and every step is judged by it. Then the card is four steps, in the order of the work, and
only one of them is on the card at a time:

1. **Colors** - the filaments first, because they are what is loaded in the printer, the one thing not
   decided here, and every later step is judged against what they reach. The ramp first, because it
   reads the whole stack at once, with a handle wherever one filament gives way to the next: dragged,
   it moves layers between the two bands and keeps the stack's height, which places a swap by eye
   rather than by counting layers in two steppers at once. Then one row per filament, top of the
   stack first; then the ways of choosing the whole stack again.
2. **Picture** - which picture, and the filters and fine adjustments it is solved through.
3. **Plate** - every dimension of the physical thing, which is why the base and which way up it
   prints are among them; the light it is seen in; and how it is previewed: what is drawn over the
   model and a slider that cuts the preview off at a layer, to see what each swap adds.
4. **Check** - whether it is ready to bake, the colour analysis that says why the print looks the way
   it does, and the brush that corrects what the previews show, its settings and the corrections made
   with it always on the step.

The card is in three parts, each under a header that folds it away: where the picture goes, the
before and after, and the steps. Folding is for the session and the same for every picture, so a
user who knows the plate can keep the card to the steps alone, or to the comparison alone while
judging it. The step tabs are a segmented bar with the open step filled in, so they read as a control
of their own rather than as one more row of the settings above them.

Steps rather than sections that fold, because the card's problem was its height: four sections open
at once were taller than the panel, and the previews the whole card is judged by scrolled away while
the rows under them were changed. A step keeps the card as tall as one step, and its tab row says
where the rest is. Leaving a step puts down what it was holding: the brush belongs to Check and the
placement handle to Plate, and neither stays live with its controls gone.

A generated plate has no rotation row: the plate was built around the picture, so turning one is
turning the object.

A filament's row is two lines. The first holds the three things that get changed: which filament, how
many layers, and the chevron that opens the rest. The second is derived and never interactive: how
deep light gets into that filament and how many layers of it hide what is under it, which is the fact
that decides whether the stack works at this layer height and used to live only in a tooltip. The
chevron opens the five controls that are a filament's own rather than the stack's - its transmission
distance, measuring it, where it comes in the print order, and taking it out - one row at a time.

### The states

Two things are said in colour rather than in words, and one line is said in words because it is the
question the whole card is there to answer.

- **How good the match is** is the colour of the prediction's own frame, plus the figure on a chip
  over the image: amber when the filaments cannot reach the picture, green when they do, the
  separator grey when it is merely close, and the accent colour while the stack is settling. It is a
  property of that picture, so it is drawn on it.
- **What is wrong** is one bar under the image, and only when there is something to say: the reason
  it cannot be baked yet, the warning that the filaments cannot reach the picture, or the worst thing
  `chroma_problems()` found, in a sentence, with a count of the rest whose tooltip is all of them, and
  the one action that answers it when there is one. A card with nothing wrong shows no bar, and the
  solve running is said by the chip on the image rather than by a bar that comes and goes with every
  edit. Bake's reason for being disabled is the same sentence from the same function, because two
  readings of one state are two things that can come to disagree.
- **Whether this is ready** is a line at the top of the Check step - "Ready to bake." or why not -
  since that step is where the question is asked.
- **Whether the base follows the model** is a padlock beside the field, with the state in words
  beside it: closed-means-automatic is not a thing a reader can guess.

A tooltip that is about what a stack reaches carries a picture of it. These cannot be renders of a
model the way the relief layer's are: what they show is a property of the colour model, so they are
computed from it by `scripts/make_chromastack_tips.py`, which mirrors the constants in
`ChromaStack.hpp` and is run again when they change. Most of them are animations, because what each
one has to show is a change - another filament added, the same filaments reordered, a band growing
deeper - and a pair of stills leaves the reader to find the difference.

The reasoning is that a warning printed on a panel is read once and then occupies that space for
ever, and a panel that explains itself in paragraphs cannot be scanned at all. A mark that appears
only when it has something to say costs one glyph when there is nothing wrong, and carries as much
prose as the problem needs when there is.

The base is a measurement rather than a setting: it follows the painted face unless the padlock is
opened, which is why it sits among the plate's dimensions instead of among the stack's. The lighting
and the dither come after the plate's dimensions on the same step because neither is touched on a
normal pass: back lit is a different print of the same picture, chosen once, and the lamp's colour and
brightness only exist when it is on.

The printed-colour overlay is on while a picture's card is open, and its switches - with the error
overlay beside it - are not on the card, which keeps to the view a picture is judged by. Both draw the same
surface through the same shader: one shows what the stack will print, the other how far that is from
the picture. Which is why the error view opens the overlay on its own - it is the one case where the
overlay is wanted with the colours off.
