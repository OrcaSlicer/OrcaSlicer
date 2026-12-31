# Organic tree support

Organic supports combine a routed tree with printable support material. The tree
graph routes branch positions, radii and junctions around model collision masks. Slicing its
common silhouette determines the support walls; interface generation determines
which parts of that silhouette carry model contacts. These are separate geometric
constraints: overlapping influence areas or nominal branch discs do not establish
that an exported extrusion has material underneath it.

## Contact and routing domains

The support goes by what the walls of the model print, which is less than its
slices: classic walls leave out an island narrower than they are, such as the
first slice or two of a sharp edge. Such an island needs no support and keeps no
branch off, so a contact lies right under the first line the edge does print, in
the place of what it does not; held off as by a wall, the branches would ring
the edge and leave it bare. An island that thin walls and Arachne print narrower
than the general line width is an overhang like any other, but an arm as narrow
of a wider island gets no support of its own, nor does the thin end of a sharp
corner. An enforced island over nothing gets its contact under itself, not
around it as a steep overhang does. The first layer gap and the check of what a
body holds up go by the slices all the same: there an island the walls leave out
counts as model. As footing it does not: a body stands only on model that
prints. The support of an object with islands that narrow so depends on its
walls, whatever its other settings, and is generated anew when they change.

The overhang detector supplies the required contact region. A routing roof can be
larger, for example where sharp-tail handling reserves room for support heads.
`TreeSupport3D` retains both regions. The top contact follows the overhang; lower
interface layers may use the routing roof to reach real anchors outside the
contact's projection. Treating the entire routing roof as required top contact
creates unnecessary unsupported turns.

The thin axes that a dense contact must cover come from the overhang itself, not
from the beads grown around it, which would move the boundary of a wide core and
lose part of the place where a narrow arm joins it. A roof recovered from a
branch has no overhang to be checked against and is not checked.

Roof printability uses the selected contact pattern and its world origin. The
eventual interface index is assigned after collecting the support layers, so an
interlaced pattern is checked in both possible phases. Base interfaces on another
filament use their own pattern, with the interface spacing and angle used by the
final generator. They are distinct from ordinary base infill.

A dense contact is checked against the beads its pattern lays, with their width,
in every phase it may print in. The core of each part of the overhang, the part
more than a line inside its outline, must be covered: by Rectilinear and Grid
entirely, by SpiralInset and Concentric, whose fixed-width loops can leave pores
inside, along its whole boundary, holes included. Where two of these loops turn
a corner they leave a speck between them, so a place on the boundary narrower
than half a bead may stay bare; a wider one is a strip along the boundary, and
tips hold more there than the loops. A part too narrow for a core must have its
medial axis covered instead, and so must the narrow arms of a part with a core,
outside the core and within the overhang. For a part with a core the axes are
taken before short branches are pruned, so a wide junction does not hide a
narrow arm attached to it; a part with no core goes through
ExPolygon::medial_axis, which drops endpoint branches shorter than twice the
widest section. The medial axis keeps its facing-edge rule, so the axis of a
curved narrow arm may come out short. The axis of a sharp corner runs on where
the corner is narrower than a bead, so up to two lines of an axis may stay bare;
a longer bare arm refuses the contact and is left to tips.

Where the pattern of a dense top contact or interface leaves a narrow part
without material, a bead along the medial axis of that part fills it, in the
roof preview as in the final extrusion. Its axis lies inside the area inset by
half a bead, and the beads already there, each with its own width, trim it; the
pattern's paths keep their flow. Rafts, bottom interfaces and base interfaces on
another filament are filled by their pattern alone, but for the narrow parts a
hollow body takes (see "Common walls"), and so is a sparse roof.
Only the islands the lines of a sparse roof miss, its base interfaces included,
print their outline, a little less than half a line in, if that is a line long:
the lines stand on one grid for the whole layer, and the disc of a single tip
may lie between them, which would leave the model over the tip to start in the
air. Whether the contact holds is decided on the overhang, not on these added
beads.

A layer may hold the top contact of one overhang and the body under another. The
body is not trimmed by the contact. A base interface leaves out the contact as
well as the interface of its layer, whether or not the layer has a body: they
print there with the interface filament.

Where the contact of the overhang leaves part of it uncovered, or pores in a
loop pattern, the overhang grown by up to half a bead within the roof is tried
too. Of two that hold, the one that leaves no boundary of a core and no axis
bare is used, then the one with the smaller uncovered core area, each in its
worst phase.
The whole contact is filled and checked at once, as joining islands changes the
loops of a loop pattern. A sparse contact keeps its gaps but must lay material on
every part of the overhang in every phase, so a broad part cannot hide a
neighbour the lines miss. Where the whole contact fails, dense or sparse, the
parts it holds keep it, checked again together, and the others, such as a speck
too small for a line beside a broad overhang, rest on the interface layer below,
as the overhangs that a sparse interface misses do. Otherwise one speck that the
routing allowance joins to a broad overhang would take the whole roof, and the
area would get a tip every half tip radius instead.

An overhang gets a roof of its own only where one layer of it holds interface
lines over the minimum roof area of 1 mm². Elsewhere the tips carry the
interface: each tip gets a disc of roof at its top, whatever its size. A gentle
slope overhangs every layer by slivers too thin for a roof of their own, at fine
layer heights thinner than an interface line, and an organic surface or the tip
of a horn splits them into pieces with a single tip each. CuraEngine gives a tip
smaller than the minimum roof area no roof, so such slopes would get an
interface only where the tip diameter exceeds 1.13 mm, and with the default
0.8 mm tips none at all.

At small top Z distances, a fine-layer slope can leave no admissible tip area
after the minimum XY clearance is applied: each layer overhangs the one below it
by a sliver within the clearance of the model below. Placement retries each part
of an overhang left with no admissible area of its own, whether or not other
parts of the same layer find room, on successively lower layers while retaining
the original overhang as the contact target. It stops at the first admissible
area, within as many layers as the configured overhang slope takes to travel
twice the XY distance, two at least and at most 50 layers or 3 mm, so the
recovered tips lie that many layers lower. Collision and build-plate
reachability checks still apply on every attempted layer. A blocked part is not
retried where the ordinary placement put a tip near it, as a retried tip would
merge into that one at once. A tip is near it within twice the XY distance and a
branch radius around it, on a layer down to the lowest a retry puts its tips on,
as many roof layers below the lowest it goes to, or on a layer as near above it,
clear of the model in between, so that its branch comes down past the part; a
tip over the model there comes down elsewhere, if at all. A branch coming down
from farther above holds nothing of a part it passes, which keeps its contacts.
A part goes as a whole: the rest of a long strip with a tip near one end, or
with room for a contact in one place, is not retried. Retrying each blocked
layer beside existing contacts would add tips under slivers a thousandth of a
square millimetre in area, which change how the branches merge, and new trees
under slivers beside a branch starting at them. A horn rising from the model,
whose every layer is blocked, keeps its contacts beside the other overhangs of
the object, whatever another horn far from it carries on the same layers, and a
short steep slope keeps its contacts beside a shallow slope whose every layer
finds room on the same heights.

Under a roof of its own the tips hold the interface, which bridges between
them, so how far its points lie from the nearest tip matters, at an edge and a
corner most, where nothing beyond holds it. CuraEngine samples the roof lines,
one zigzag through the whole area, keeping each tip the connection length (set
by Branch Density) from those before it. That guarantees no more than every
point of the lines within the connection length of a tip: the rows end
irregularly, every other row stops short of an edge, and a corner, such as one
of a notch cut out by the avoidance of a model part, can be left at the full
distance. Newer CuraEngine samples a sparser grid along its lines instead,
which covers the interface no better and puts tips almost on top of each other
where the lines cross. Orca places these tips by the shape of the area, inset
by half a line: one at every corner of 135° or sharper and evenly between, at
most the connection length apart; inside, a hexagonal lattice with that spacing,
fixed in the object's coordinates so that the tips of flat overhangs stacked
above each other line up, at least half the spacing from the outline; and one
wherever a point is still farther than 0.7 of the spacing from them all, which
inside the lattice never happens, as there no point lies farther than
spacing / √3. Only the band along the outline is searched for such points. No
tip stands closer to another than the tip diameter and a line, so their discs and
the beads around them stay apart; otherwise the tips along the outline of a small
area would merge into a ring around a cavity. The spacing is at least that
distance, and the points left farther than 0.7 of the spacing get a tip only where
they are also farther than it. Two points of the outline closer than it, across a
strip too narrow for two rows of tips or at the ends of an edge too short for
two, share one tip in their middle, which reaches both; a tip kept on one of them
would leave the interface hanging over the other edge by nearly the width of the
strip, and the branches gathering under such a lopsided row lean steeply. An
area whose outline, inset by half a line, lies within two lines of the disc of
one tip in its middle gets only that tip; a larger one gets several, between
which the interface bridges, rather than one it would overhang far. CuraEngine replaces up to three tips of an area by points on the
very edge of its outline, moved closer together until three fit; under a roof
of its own Orca keeps its tips and samples the outline only for an area
narrower than a line, which gets none.

Without a roof of its own an overhang gets its tips along the lines of the base
pattern through it, both ends of a line among them, or one in the middle of a
line shorter than twice the connection length. CuraEngine walks each line from
its start by the connection length and keeps a point only that far from those
placed, the far end among them, so the last gap before the far end can reach
nearly twice the length: along an edge of a box standing on its edge every row
of tips misses one at the same end. Orca shortens the step to divide the way to
the far end evenly, so no gap is longer than the connection length. An area
where the lines leave only a few points, three at most, gets its tips along its
outline instead. There the steps cut the corners of the outline, and round the
end of a thin strip the last gap may still reach nearly twice the length: a tip
more in it moves the trees all over the model and leaves more of the support
over nothing than it gains. An arm too narrow for the lines, beside a spot that
is wide enough for them, as where the ledge along a wall widens, gets its own
tips along its middle, from where it lies farther from the lines than they lie
from each other and than half the connection length. The points in the spot
alone are enough for the whole area not to be taken along its outline, so
nothing else would hold the arm.

Within one overhang part the tips stand apart, along its lines nearly the
connection length and under a roof of its own at least their diameter and a
line, but nothing keeps the tips of different parts and layers apart. A curved
surface splits the overhang of every layer into many small parts, and a slope
gives every layer tips a few hundredths of a millimetre from those of the layer
above, so tips crowd together far closer than their diameter and their branches
run side by side until they merge.

Overlapping influence areas are merged on every layer, so branches join on the
first layer they touch rather than running side by side, which under a low flat
overhang would leave more trees and more paths. The check costs little.

A failed roof does not consume a contact depth. Routing snapshots restore the
domain at the depth where tips must be inserted, and pending recovery preserves
the requested contact height and interface count. An overhang a few layers over
the bed may take roofs on every layer below its contact, leaving no room for a
branch; with no body on any layer, those roofs are kept as they are and stand on
the bed, as in BambuStudio. The discs of roof of single tips go down to the bed
as well, and without a raft each of these tips also stands a circle of branch
body of its radius on the bed, a foot the flange widens round, which takes in
the disc of its tip. The circles join the bodies once the interface layers are
made: taken in by the interface layers of a contact over them, they would print
as roof, cut out of the flange of the bodies round them, leaving a ring of the
flange. And they join once the layers above keep off the first layer gap, as
told further on, which keep within reach of the bodies without them: a strip of
a circle between the gap and a roof of the first layer may print nothing, as the
roofs are cut out of the flange grown a little. They keep the first layer gap
from the model, as the flange does. So a disc prints as roof only where no
circle stands under it, as where the model or the gap cuts the circle away.
Without a raft the first layer widens into a flange, and a disc it reaches gives
way to it: cut out of the flange, the disc would leave slivers of the flange
beside it, and the layer above would lie on the sparse roof. The flange is
predicted near the discs as it will widen, but for the feet of branches kept in
the first layer gap: a disc over one prints as roof, cut out of the foot. Of a
disc the flange reaches only what it leaves open prints as roof, but for a rim
narrower than two first-layer lines beside it, which the flange takes in, kept
off the model as the rest of it: as roof the rim would print stubs of a line or
two, and left out it would leave the roof over it on nothing. The interface
layers that reach the first layer lie there as the discs do, and give way to the
flange the same way, where its lines leave no more open between them than half
the width of a line of the roof, which so lies on them by about half wherever it
runs. On a sparser first layer, or one of wider lines as dense, it would hang
between the lines, and they stay roof. Where the interfaces print with another
filament, the interfaces and the base interfaces on the bed overlap as the discs
of tips side by side do: the base interface gives way, as on every other layer,
and what that leaves of it narrower than a line, which would print nothing under
the roof over it, prints as part of the interface beside it. Where the first
layer gap cuts the rim, the roofs above it are cut back to within reach of what
is left of it, as over the rest of the gap, as told further on. On a belt the
discs print as roofs.

Each object makes its support alone, so the flanges of objects or copies close
to each other may reach over each other. As the first layer of all of them is
printed at one height, their lines would be printed twice there. The export
therefore prints flanges that overlap as one area, with one outline and one
fill, where the filament, the line, the flow ratios in effect and the density of
the first layer are the same: cut along each other, each would keep its outline
between them. The filament counts as set, or as flushed into the support. Left
to the layer, which then keeps off the filament of the interface, it counts as
the same where the interfaces have the same one. All of the area prints with the
first of the objects: cancelled during the first layer, that object leaves the
others without what of it is not printed yet. Only the parts of a flange that
overlap another one are filled again. The interfaces and base interfaces keep
their place, and so do the feet reserved in a flange, see "Bodies under
interfaces", that no other flange reaches. The lines of such an area do not run
where each object laid them, so only solid flanges are joined, whose lines lie
no farther apart than what stands on them is wide.

Everything else on the first layer of Organic supports is cut by what the others
print on the bed: the interfaces go first, as they hold a contact each, then the
supports in the order of their instances, whichever filament the layer prints
first. Only the feet go before that order: of two solid flanges of different
filaments, each leaves out what stands on the other, as a foot hardly sticks to
another filament, and where such feet overlap, the first one takes the place.
Only a raft of three layers or more, whose layers keep no islands, reserves
none. What is left of a solid flange is filled again, so that its outline runs
along what it gives way to; of the rest, the lines are cut and end there. A
sparse flange takes the area between its lines as well, as the lines of another
one there would close the gaps the first layer density leaves. So do interfaces,
where the gaps between their lines are too narrow for an outline, and beside a
solid flange filled again base interfaces as well. Pieces shorter than a line is
wide are left out. Printed by object, no flanges are joined, and a support gives
way only to those printed before it. Supports of the other styles are printed
whole, and the Organic ones give way to them. The layers above are printed as
made: the bodies are narrower than their flange and mostly stand apart, but
those of objects placed closer than that overlap. A flange keeps the first layer
gap from its own object only, and may come nearer to the wall of another: a
support is made without the other objects, and not made again when one of them
is moved.

The check for conflicts of the paths of objects runs before the export, on the
supports as each object made them. So on the bed it passes over the lines of two
supports on each other where one of them is Organic, or, printed by object,
where both are, as it does not look at the order. Above the bed it hardly
reports supports that overlap, of any style: there only lines that run along
each other count.

A recovered roof is the
part of the branch slice that the element sweeps since the layer below. The
slices of a path that leaves a junction sideways also hold the round end of the
junction, which for a wide trunk reaches up to the tip; it stays branch body.

Tips are placed in the overhang widened by the tip radius, so a tip can stand
beside the model inside a branch that passes there on its way down from higher
tips. A roof part inside the body of its layer, over which the body of the next
layer up continues as base rather than as roof, lies inside the support and
becomes branch body. Of a dense roof only whole parts go, as cutting a partly
covered roof leaves unprintable shreds, and a dense one carries the branch. A
removable part must be fully covered by the continuing branch, allowing only the
polygon clipping tolerance: even a thin outside tail can carry a long printable
interface line. Between the lines of a sparse roof the branch would hang, and to
one of another filament, however dense, it hardly holds: a thin branch crossed
by a few layers of such a roof breaks there. So the covered area goes from a
partly covered part of these as well. A rest narrower than a line keeps a line
of the roof beside it to be printed with, unless it lies in the body of its
layer: a branch that leans reaches past its body on the layer above by such a
strip, which prints as body and goes too. An overhang over the strip of a
contact then rests on the body there. Where another filament prints the
interface, the strip of a contact stays, as the base would stick to the model. A
covered area narrower than a line stays roof.
A roof in a hole of the body, at the bottom of a cavity between branches, stays,
and so does a roof that carries a wall of the layer above with no outline of its
own layer's body below, such as the wall of a branch that separates inside a
hollow trunk. Of a part cut where it is covered only a line under such a wall
stays, where the wall is longer than a millimetre: more of the roof would
hang itself. Where the roof ends under the wall, that strip may be too narrow to
print anything, and stays so: the base prints its wall along it, which carries
the wall above. The layers are walked from the top down, so a whole stack of
such roofs goes. The bottom interfaces lie inside the body by design and stay,
as their layers record them, those printed as base interfaces included. A roof
stacked on one goes like any other, and so does what a branch covers beside one
in a part of a sparse roof or of one of another filament. A dense part of the
filament of the base stays whole if it holds one.

## Branch routing

Each upper node has one lower neighbour, so the routed graph is a forest.
Influence areas grow by the per-layer movement of a branch, using round offsets
in obstacle-sized steps. At fine layer heights this movement is only a few
microns: at 0.02 mm and 40 degrees it is 17 microns, comparable to a fixed
10 micron arc tolerance and 15 micron simplification, which together could
cancel most of the growth. Both tolerances therefore scale with the offset
distance, to 1/16 and 1/8 of it, capped at 10 and 15 microns, which offsets of
0.16 and 0.12 mm reach. Rounding then removes at most 3/16 of a step, for steps
of 8 microns and more, below which the arc tolerance stays at half a micron, and
the vertex count of a round area stays bounded by its arc tolerance instead of
growing with every layer.

An influence area grows in steps of the XY distance, each clipped by the model,
so that it cannot pass through a thin wall of the model in one layer. Where the
Z distances leave at least a layer above and below the support, the step also
takes the Minimum feature size (`min_feature_size`), a percentage of the nozzle
diameter, as for the walls of the model.

Two branches merge where the influence area of the one with the smaller
collision radius, grown by as much as its body is thinner, meets the area of the
other: placed there, the other body covers it where it stood, though it is off
its own way by more than a branch moves. A branch beside the model keeps a small
collision radius while its body grows on. So of two equal collision radii the
thinner body is the one to move, and a body thicker than the other in spite of
its smaller collision radius gets no such reach: it would hang beside the layer
below.

Near the bed a branch widens towards the First Layer Diameter
(`tree_support_initial_layer_diameter`, CuraEngine's
`support_tree_bp_diameter`), 7.5 mm by default, at about 40° and at most half a
line width per layer. A diameter not larger than the branch diameter leaves the
branches as they are. As in PrusaSlicer, a tree widens only until its base is as
wide as the tree is tall, so the trees under low overhangs do not get wide feet
that would join them at the bed; a branch already wider than that keeps its
width.

Near the bed, where its foot is not to widen, a tree may move faster by the
growth of a foot a layer, as in CuraEngine. The foot of a low tree, whose base
is no wider than the tree is tall, is not to widen through most of the layers
where feet widen, so low trees lean toward each other and merge near the bed.
This lean is no more than the step the bodies grow by a layer, half a line or
the branch angle where it sets more, less the move of the branch angle, so
nothing where the branch angle sets the step: a tree leaning farther would leave
its body behind, its leading side cut off. Only the lean is limited so, not the
whole move of a layer. The slow move gets no more lean either, though the branch
angle bounds it already. At fine layers the whole growth of a foot fits; at
0.2 mm layers and 0.42 mm lines the lean is what half a line leaves of the branch
angle.

The Trunk Diameter (`tree_support_trunk_diameter`, CuraEngine's
`support_tree_max_diameter`) limits the radius of every branch, its foot included,
but not below the branch diameter. CuraEngine defaults it to 25 mm; here the
default 0 sets no limit, so existing projects keep their trees.

The branches are drawn as tubes with cross-sections perpendicular to their axis,
so a branch leaning by an angle θ slices into an oval at least 1 / cos θ as wide as
its disc in the direction it leans, and wider on its trailing side, where the rims
of the larger rings below rise to the slice. Branches whose influence areas have
not merged can therefore touch where they lean towards each other, even where their
discs stay apart, and the body of their layer joins them.

The cross-section at a node lies on the plane bisecting the two segments that
meet there. Where a thick branch bends sharply, two consecutive cross-sections
intersect, and the strip of triangles joining them folds over itself, so its
slices lose area and leave a gap in the branch. The path is split there, as in
BambuStudio: such a segment becomes a closed capsule of its own, overlapping the
parts of the path on either side at the nodes they share, and the slices of the
layer merge them.

A branch is sliced from the layer of its lowest node to the layer of its
highest, and at an end that is a junction on to the last layer its round end
reaches at its pole, but never past the layers of the support, where nothing
prints. The layers a round end reaches only off its pole are not sliced. Slicing
them as well, as BambuStudio does, carries the top of a branch into the layers
of the roof over it, and the roof over a thin part of an overhang gets gaps.

## Body outline and holes

The branch slices of a layer are unioned into one body, smoothed outward and
clipped again against the model collision, the bed and the belt floor. The wall
bead lies inside the body contour with its outer edge on it, and next to an
overhang the XY gap is only half an external perimeter wide, so without the clip
the smoothing would push the wall bead into the model.

A wall cannot go round a part of a body narrower than two lines without running
back over its own bead: a small branch merging into a body joins it through a
neck that narrow for many layers at fine layer heights, and the wall would run
into the neck and out again closer than a line. The walls go round the parts of
a body at least two lines wide, and the rest of it, the neck and the small branch
beyond, prints as one bead along its middle, as wide as it is, as the thin walls
of a model do. So does a strip of a body narrower than a line, as between a hole
and the outline, which leaves no axis half a line inside the outline for a wall
to go along, together with the neck it runs on from: taken apart, it would print
in short beads apart from what holds them up, and the cleanup would drop them as
crumbs. A strip's bead is wider than the strip by a quarter of a line at most: a
line wide, it would stick out of the body by up to a quarter of a line on either
side, into the model where the body lies at its least distance from it. At a
small XY distance it is narrower still: counting what a bead is wider than its
spacing, it sticks out by half the XY distance at most, or by half that excess
where that is more, and on a tapering strip by up to 0.025 mm more, as a path
takes the wider of the widths at its ends, which may differ by 0.05 mm. A part
narrower than half a line prints nothing, nor does one narrower than two lines
too short for a bead along its middle, a dot. The middle of a round part, the
end of a small branch, sends branches towards the corners of its outline.
Printed as beads of their own they would lie over one another, so those shorter
than a bead is wide are left out, as long as all those left out of a part leave
less than 0.15 of a line squared bare together. The trees inside a hollow body
take what the walls and these beads print for walls, and grow under them where
they lie over the inside of the body below, but for the bead of a body narrower
than a line all over, which they take for nothing: no tree stands on it or grows
under it. A body narrower than two lines all over, a speck or the tip of a
branch, keeps its loop. The wide parts are what is left of the body shrunk by a
line and grown back, kept within the body: grown back to sharp corners, the
sides of a bump too narrow to keep would meet past its top, and the wall round
them would print out of the body, into the model where the body lies at its
least distance from it.

A wall starts at its seam without the anchor other tree supports turn in along a
second loop a line inside it, on the infill of the body: inside the walls of an
Organic body there is no infill, so the anchor would be a hook hanging in the air.
The seam is left open by a little, so that the end of the wall does not print over
its start. Where an interface over a part of the wall, or the fill that covers a
part of it, cuts the wall elsewhere as well, the two parts that meet at the seam
are printed as one path across it: the wall no longer closes there, and left open
the seam would be a gap in the middle of it.

Walls-only base patterns print a wall around every hole of the body. Converging
branches can enclose a cavity that closes towards the bed; the wall around the
lowest layers of such a hole rests on the empty interior of the trunk below.
Filling these holes, as CuraEngine's filterFloatingLines does, would instead
remove the material under the walls of branches that separate above the cavity,
which would then bridge, so such holes are kept; only the holes and slits below
are filled.

A hole is filled where the body of the layer above covers it, together with
everything inside, as the hole around a branch that merges into a trunk from
inside. This holds whatever the base pattern: in a hollow trunk the walls of such
a hole and of the branch carry nothing, and in a filled one they break up the
fill. A hole that goes on up keeps the part under the hole above where it is
wider than a line, so its walls stand under the walls above. In a filled body
what of a hole is wider than four lines stays open too: branches round it lean
together over it going up, and filled down to where they stand apart it would
print a disc over nothing, where the walls of a hollow body only close over the
gaps between the branches. A hole that the
model passes through stays, and so does one over or under the model within the
bottom or top Z distance, which cuts the bodies out there as well: filled, it
would put support against the model without the gap. A gap narrower than two
lines, a slit that opens to the outside or between two bodies, is filled only
where the body above covers it, as elsewhere it may be the notch where two
branches meet. Going down, that notch
closes where the branches merge into a hole, which may go on down for a few
layers before it closes over a solid body, and the wall of its lowest layer stands
on nothing in a hollow trunk. A pocket of holes narrower than two lines, whose top
does not go on above as a hole, is therefore filled over its whole height where it
closes over a solid body. That trades the floating loop for the walls of the notch
above, which then rest on the walls below only at the outline, as wherever a notch
closes going down: in a hollow trunk they hang from there over the interior for a
layer. A pocket that opens below into a wider hole or to the outside stays. One
that reaches out below under another hole going on up is filled too: the walls of
that hole would stand on a chain of walls that floats at the bottom of the pocket,
and with the pocket filled they float a layer higher instead. The layers are
walked from the top down, so a hole under a filled one fills too.

## Common walls

When the base and a dense interface of a layer have the same line width,
whatever filament prints either, the walls of the Organic body are generated
once for the whole body, before the interfaces take their areas: offsetting the
two regions separately would leave a notch where their boundary meets the outer
contour, and a wall round an interface inside a hollow body, which would hang,
as the trees inside the body are grown for no such wall. The base prints up to
the interface: an empty strip between them would leave the edges of the next
layer hanging. Organic bodies always have walls, so this holds for every base
pattern, but not on the first layer, on raft layers, on bridging layers, or with
Interface loop pattern (`support_interface_loop_pattern`). There, and beside an
interface of another line width, the base has walls of its own. The walls of a
hollow body are cut at a sparse interface as well, for the same reason, but left
out under it, as it has to keep its gaps. An island of a sparse interface no
wider than a line and a half that a wall covers and runs on past is left to the
wall, which it would break. Where another filament prints the interface, the
islands of a layer of contacts and those over the model are not: the base would
stick to the model. Beside a sparse interface in a body filled by a pattern,
which carries walls anywhere, the base has walls of its own. Inside a dense
interface the wall takes the interface role, and so its filament; a stretch of
the wall shorter than a bead between two parts on the other side of the interface
boundary takes their role, so the wall does not change its role for a dot. A bead
running under no interface, a wall or a bead along the middle of a narrow part,
goes to the base as it is, as on a layer without a dense interface: a bead along
a middle stays one bead, which the checks of what the base stands on judge as a
whole, not path by path, and two walls keep their order, the inner one first. A
bead running in part under an interface is split, each of its paths apart. The
interface pattern fills the whole interface, edge included, and the wall is
printed only where its axis lies outside the fill beads. Inside them the wall
would pass over the fill again; outside them the fill does not reach the axis.
Where the fill runs along the wall, the wall axis enters and leaves the fill
beads every few microns. Stretches inside them shorter than a bead therefore stay
in the wall, but not the whole of a path that short, as a bead of a varying width
has, and pieces outside them shorter than a bead between such stretches are left
to the fill, so the wall is not printed as a dashed line with a travel before
every dash. The fill may then leave a pore narrower than half a bead on the wall
line.

A dense base interface prints with the filament of the base, so a hollow body
takes the parts of one narrower than six lines for its own before the trees grow
inside it: between walls so close the lines of the interface would be dashes
that break the walls. The walls run on through these parts, round the discs of
tips beside the body too, and what the first wall leaves is printed solid where
it is a line wide at least. A thinner strip would print as crumbs: it stays
open, and the trees take it for nothing and hold what lies over it. The wider
parts of a base interface print their lines, and so does a narrow one where it
reaches a line or more past the bodies and the roofs of the layer below, with
three lines round that place: its lines bridge from body to body, where the
walls of the bodies would turn back. The model and the widened first layer are
not looked at there, so a narrow part lying on them prints its lines as well.
All of them do on the layers of a raft, which is laid under its interfaces.

## Dots

Clipping paths along the edges of beads, as for the common walls and the thin
parts of interfaces, leaves pieces of a few microns. Once all extrusions of a
support layer are collected, of the raft only those of its contact layer, a path
shorter than a quarter of its bead width and of a line is removed unless both of
its ends meet other paths. Such a piece adds next to nothing to the layer, and
the G-code does not reliably continue another path with it, so it would be
printed as a dot after a travel, and often a retraction, of its own.

## Ironing

With support ironing on, the iron passes over what the top contact of a layer
prints, not over its whole outline. The region ironed is the outline of the
contact with the gaps narrower than a line between its parts closed, as the
interface lines cross such gaps as if the parts were one, cut to the beads of
the paths of the contact that print. So the iron leaves out the parts of the
contact the fill leaves bare, as a strip narrower than a line along an edge of
a dense contact or the band the fill keeps off the loops of a contact printed
with loops, and all of a contact whose interface flow is set to nothing, where
it would pass over nothing. Where the layer above covers most of a contact, as
on the steps of a slope printed in thin layers, what is left to iron along the
edge of the contact may be too narrow for a line of the iron, and that edge
stays as printed.

## Bodies under interfaces

Under an interface of its own the tips stand apart by Branch Density, and the
lowest interface layer bridges the gaps between them and the bodies they merge
into: at 20 % and 0.22 mm lines the gap between 0.8 mm tips is 0.88 mm, which at
the fine layer heights Organic supports are often printed with does not print. A
line of that layer bridges between what it passes over, not between what lies
within reach of it: a line running along the gap between two bodies passes over
neither. So every line of it is to touch the material below, by half a line, at
least every span of a line across the gap of the base, and its ends are to rest
on it, a stretch ending in the air no longer than half a line: farther out, a
bead would start or end in the air. The gap of the base is the spacing of the
lines of a filled base pattern. A hollow base lays no lines, and the base
pattern spacing sets nothing of its gap: that grows with the line, as everything
of the trees does, and with the layer height, seven layer heights but no less
than one line and no more than three. Above the first layer of the object the
support prints its layers at the layer height of the object whatever its layer
height profile, so the profile changes nothing of the gap. A wider gap grows
fewer and larger trees, a narrower one holds a roof at more points. With layers
about half a line high, a gap of three lines leaves the underside of a roof as
clean as a gap of one, without bodies full of tiny trees; at fine layers a line
bridges next to nothing, and one line, the narrowest gap the trees keep, tears
least. The factor of seven is fitted to these two cases, see
organic_base_span(). Nor does the spacing set where the tips of a hollow base
lie under an overhang no roof covers: along lines of Support Base, or of
Rectilinear with walls around the trees, as far apart as the branch distance and
the spacing of a support line together. The lines of a roof run in the
directions the interface pattern gives them: one with Rectilinear and the
default, two with Rectilinear Interlaced, which turns them from layer to layer,
and with Grid. Their positions are not known before the paths, so the lines are
taken a quarter of a line apart, each touching what lies within half a line less
half that pitch of it. The fill keeps them half the spacing of the lines of the
roof in from its outline, so the trees inside a hollow body hold no stretch
nearer the outline than that less half the pitch, the farthest a line lies from
one taken: a band of a roof reaching a little past the roof below it, as the
roofs under a shallow face of the model widen a little a layer, gets no tree,
whose tube would go down under the outer half of a bead at most. A stretch also
stops short of that span by as much on both sides, so that a point midway still
lies within half of the gap of the base plus half a line of what holds it. A
concentric or spiral interface prints loops along its outline instead, as does
the default one right under the model, with no gap between them. Under any of
them the support may be set to print a base interface, in lines in the direction
of the interface: where it prints the lowest layer of a roof, that part is held
as lines in that direction, and the loops of the rest run along its outline:
those of a contact beside a base interface of its layer run along the edge
between the two, where loops along the outline of both, across that edge, would
leave them hanging over a gap below it. Where the model cuts the stack of a roof
short before its base interface, the lowest layer prints loops and is held as
loops. The outermost loop is taken half a line in from the outline, and the
others a quarter of a line apart inside it; a part narrower than a line gets
none. The fill takes its outermost loop in by half the spacing of the lines of
the roof, a little less than half a line, so a part as wide as that spacing
prints a loop closed on itself along its middle, held as the other loops are,
and a narrower one nothing; every point of a part such a loop passes over is
held within reach as well, as a roof whose lines are not known. A loop the fill
runs on from such a part into the rest of the roof is held whole: across a neck
between two wider parts it runs from one to the other, held by both as a line
across a gap is. A spiral clips the end of its last loop by half the distance
between its loops at least, and a path shorter than a quarter of the narrower of
a support line and a line of the roof is left out, so a loop shorter than both
together prints nothing: through a part narrower than a line it is not held as a
loop. Where the spiral of a sparse roof clips off the whole loop of an island,
though, the fill prints the outline of the island taken in by half the spacing
instead if that is a line long once its seam is clipped, held as a loop. What
the fill prints nothing of, an island none of whose loops prints or a part
narrower than a line that no loop it prints passes over, gets no loops and is
not held, not even point by point; nor, where the bodies widen, does it hold the
roof above it, and the bodies under that widen as under a roof over nothing.
Inside a hollow body the roof gives way to the body there, and so does a part a
roof printed in lines prints neither a line nor an outline of, before the bodies
widen: the trees keep out of the roofs of their layer, so the roof above, often
a little wider there, would stand on nothing. A bottom interface stays, but for
one in a base interface, which prints as the body does, and so does a contact of
another filament than the base, which would stick to the model in its place:
where a roof of the layer above lies within reach of such a contact, the trees
hold every point of it within reach. A loop hangs as a line does: a loop running
along a gap between two bodies passes over neither, though every point of it
lies within reach of them. A loop also bends, and a bend of a bead over nothing
hangs, so a stretch of a loop that bends away from the line between its ends by
more than a line hangs, as one ending in the air does past half a line: such a
stretch is longer than two lines. Where a line or a loop hangs, the top layers
of the bodies near it widen going up by the branch angle, by half a line a layer
at most, the overhang a wall prints over the wall below it, over as many layers
as they need, up to two and a half lines in all, so the bodies end in flares.
Where the branch angle moves a body less than a 128th of the widest a layer,
they widen in no more than 128 steps, a flare going down in stairs of a 128th of
the widest, no narrower than it would be; moving it no farther a layer than a
widening tells apart, 0.1 um, they do not widen at all, as at a branch angle of
nought. A flare so leans no more than the branches do; leaning more, its walls
would curl up at fine layers. The layers lower down take, of the tips and of the
bodies that widen, only what lies near the roof, no farther from it than a body
may grow over the layers of a flare. A body mostly grows going up, so taken down
whole it would widen them far from the roof as well, for nothing: a field of
trunks with a roof at one end of it would print as a maze of walls all over
these layers. A layer lower down also widens no farther from its own
bodies than its steps, as a leaning body moves away from under the flare, and a
piece of the flare that this leaves apart from them is dropped. What a layer
adds lies within half a line, or the branch angle where it sets more, of what
its body stands on below, as a body grows: the bodies of that layer as widened,
the roofs, and, where the support may rest on the model, the areas a tree may
rest on it: its top a Z distance below widened by the XY distance, so that on a
slope a body beside it stands on it, not the collision of the layer, which holds
the gaps around the model, the model within the Z distances and the support
blockers; a body standing on none of them, or with no layer right below it,
widens as it is. A piece of a body narrower than half a line, a sliver as a cut
leaves along another, prints nothing, nor does one narrower than a line in a
filled base, whose fill keeps half a line in from its outline: it is no such
body, nor is a body that stands on such pieces only, the layer widening near
them only as far as what prints below reaches, and such a piece, one the model
leaves of the flare below included, holds up nothing of the layer above. On the
bed the first layer grows by its expansion, its pieces together and kept off the
model and the gap round it, and prints in lines of its own, its sheath half of
one in from the outline, so a piece of it prints where it grows to room for a
first-layer line. The side a body leans to moves by the lean already, so that it
gains that much less a layer. Where the flare unclipped would hold the interface
but it then hangs, the bodies widen by a step more, a layer lower down, or as
many as the step holds moves of the branch angle, up to the widest, keeping, of
the flares whose steps pay for themselves, the one that leaves the least of it
hanging: a step through layers a body leans on by the limit gains nothing, and
one more, down to where it stands straight, may, so the search ends only at a
step that neither leaves less hanging than the one before nor reaches a layer
lower down; nor at one that leaves a piece of the flare apart from its body, cut
off by the model below or by how far a layer may widen, which a step more may
reach round the model or from the layers below widened farther. A roof reaching
past an edge of the model over a body too short to flare far enough is not held
there: the flare would have to hang over nothing below it, and the roof hangs
instead, which, with a hollow base, the warning of parts printed with nothing
under them reports where it hangs far enough, see below, but where the lines of
a sparse roof are cut back a little. On a belt the bodies grow as they are. A
body widens all around rather than toward the hanging part alone, which would
cut its band into slivers no bead prints, and stays under the interface, away
from the model and a line and a half away from the other bodies, so that bodies
do not merge, not even where their beads squish: a hollow body merged over a gap
would leave the gap hanging over its inside. Near where the roof still hangs
they come closer: a roof line running along a gap between two bodies narrower
than a bridge passes over neither, even touching one of them with its edge,
while a line across the gap bridges it, so the bodies close the gap under it
with their bands, printed solid. The flares of tips merge with each other, being
printed solid: kept apart, tips a lattice pitch apart would leave the middle of
each triangle of them hanging. Once some of the interface hangs, only what of a
body is a line wide, which prints walls or a bead as wide as it is, counts as
holding the interface, whether it widens or not: a body far from where the roof
hangs holds what lies over it all along, so that the others widen no step longer
for it. The model under a bottom interface holds it as well, a layer farther
down where the contact between them, which is not printed, takes a layer of its
own, and the raft its contact, though it is laid once the bodies are done: the
bodies widen under them only where they run past what they rest on. A tip, no
wider than its diameter and a line, is printed solid with its flare, as a spiral
instead of a wall; a wider body prints solid the part of the band it widens by
that lies more than two lines inside its outline: the outer two lines hold its
walls, or with one wall, its wall and the inside of the body. A sliver of the
band narrower than a line, which a spiral of loops a line wide does not fill,
the trees inside the body take for no material, and may grow over it. The paths
print a piece of the band whole where some of it is wider than a sliver, and a
piece all sliver only where a tree of its layer reaches it, but nothing of it
over a tree, which prints its loops there: a bead across a tree two lines wide
would leave its loops no room. The trees of the layer below carry what the paths
print of the slivers, as they carry the rest of the band, and grow under what
lies over the slivers left out. This holds whatever the base pattern, as the
gaps lie between the bodies, outside any fill. The touch band is removed from
every gap narrower than the bridge span, so a roof line running between tips is
not held by them, and the hanging check can still fire and widen bodies.

The loops of the spiral are as wide as the part leaves room for, as Arachne lays
them. Loops a line wide leave a slit up to a line wide where they run out, along
the middle of a part mostly, and as the part widens going up, the loop the layer
above starts there would lie over the slit. A line along the slit would fill it
too, but as a path of its own on every layer, whether the layer above needs it
or not, which the layer does not know. Arachne also fits short pieces in the
middle of a part apart from the spiral; one shorter than a quarter of a line is
left out, as a dot after a travel, and the paths of each piece, one for each
width along it, print in a row. Arachne at times lays nothing but such dots in a
part a couple of lines across, which the trees inside the body take for
material. Such a part is filled with loops going inward, as a tree is, or where
it is too narrow for one, with a bead along its middle as wide as it is, a line
at least.

A dense roof shares its wall with the body beside it, while a sparse one prints
an outline of its own. As a flare widens a body all around, it also reaches past
a roof that covers its other side only, and a body between two roofs reaches
from one to the other. The wall of a hollow body printed there would run along
the outline of the roof as an arc, half over nothing. So on a layer with a
sparse roof a hollow body ends at that roof where the layer above needs nothing
of what reaches past it. That is what lies within a line of where the body above
goes on past the roof, or of where the roof above reaches out by more than about
two thirds of a line: up to there the outline of a roof still lies on that of
the roof below with a third of its width, and farther out it needs the body. The
model needs what prints right under it in the place of a part of a contact too
narrow to print, which stays with a line around it as well. Without top
interface layers no roof holds an overhang: the bodies do so themselves, beside
the bottom interfaces too, and end at none of them.

## Interfaces inside hollow trunks

With walls-only base patterns the interior of a body is empty, so the lowest
layer of an interface over it has nothing underneath except the walls. This is
where a tip under the start of a model island merges into a trunk passing by.
Lines bridging the interior break at the fine layer heights Organic supports are
often printed with, and so does anything else the layer above prints over the
interior: a part printed solid, the flare of a tip merged into the trunk, the
walls of branches merging into it going down, or a tree cut short below. So
trees grow inside the body, a tree inside a tree, under the lines of a roof that
hang over the walls, the roofs and the trees below them, as for the bodies under
interfaces, and under the beads of the rest not touching them. The first layer
of the second wall a body wide enough for one gets lies beside the first wall,
fused with it, as the last bead of a tree going into a wall does. The paths
decide on the second wall by the outline they print, whose area may fall on the
other side of the threshold from the body's, so the trees grow up to the first
wall all the same and are cut against the second one where it is printed, as
against every bead of their layer: kept a line farther in, a tree going into the
wall would end short of the only wall printed and hang. With the number of walls
chosen by area, the second walls are chosen going up: by area alone the second
wall comes and goes as the area of a body swings around the threshold from layer
to layer, and over a body of one wall it prints in the air. A body large enough
can start one on the bed, immediately above the first-layer flange or where no
body lies below it, as where it stands on the model, and it goes on wherever it
lies on a second wall below, however small the body gets; it does not start
higher up. A hole in a body is as open as its inside, and trees grow in it too,
but not in the part of it that opens to the outside going down, as where two
branches merge going up around the gap between them: a tree in it would go on in
the body only, and leave what it printed over the hole on nothing. A tree
leaning into the wall of such a hole ends in the wall. Under a roof a tip stands
where a line or a loop hangs: in the middle of a stretch between two bearings,
or a tip radius in from the end of one ending in the air, one for the lines it
crosses, round by round, sixteen at most, until no line hangs. So the tips stand
in rows across the lines, their edges the gap of the base apart, and in a row,
close enough that a line between two of them touches one. Under the beads of a
layer, and under what of a roof still lies farther from what holds it than half
of the gap of the base plus half a line, the tips stand on a hexagonal lattice
fixed in the object's coordinates, so close that every point between them lies
within the tip radius and the distance a load is held from of one, with one more
wherever a point of the part is still farther from them, in four rounds at most.
A bead of a wall is held a line from what is below, as the first layer of a
second wall lies beside the first; a bead of a solid part only half a line, as
its spiral lays it anywhere over the part and a bead touches what is below where
its axis lies within half its width of it: held a line away, a bead between two
tips could run on beside both without touching either. A tip has the tip radius,
a line and the reach at most, so that what lies over the middle of its ring lies
within reach of it too, and a line at least, whatever the tip diameter: a tip
not much wider than a line prints no loop and grows no tree.

Going down, a tree that reaches the wall before the bottom of the body leans
toward the nearest wall by the branch angle, half a line a layer at most, and
goes into it until what is left of it inside is too thin to print: a small
hanging part grows out of the wall, and the last bead of the tree, up to a line
and a half across, lies beside the wall, fused with it. The wall holds what the
tree printed last beside it, as a solid part of the body would, once the tree
prints nothing after its move toward the wall though it would where it stood.
That last part may reach farther from the wall than a line and the move of a
layer: the thinnest part of a tree that prints a loop is a little deeper than a
line, the model inside the body may push the tree away by up to half a line
more, and a tree merged with another on that layer goes on from what both
printed, which may lie out by up to the move of a layer more. Taken for a load
of its own, it would get a tree under it, which would go into the wall in turn
and end short of it the same way, and so on down, a stack of short tubes along
the wall. The inside of a body begins three quarters of a line in from its
outline, so that bead lies on the wall below by a quarter of a line, the rest of
it over the inside of the body. A tree goes on from what it printed on the layer
above only: a part of its disc beyond the model or a roof is no part of it, but
the start of a tube holding nothing up. Where the model inside a body reaches
into the disc of a tree farther than on the layer above, as the tree runs into
it on its way to the wall or as the model widens under it going down, the tree
moves away from it by that much: cut short by the model, it would end beside it,
its last bead over nothing, and get a tree under it, which the model would cut
in turn, and so on down, a stack of short tubes along the model. A tree keeps
out of its disc what the model took where it started, which lies under what it
holds up, and what a step of the model takes, more than half a line farther in
than on the layer above, which no move of a layer gets it out of. Over the top
of the model, a tree keeps out of the room the model leaves farther in than half
a line for each layer above the model, as a bead stands on what lies within half
a line of it: the model cuts the tree below short, and a tree wider over it
would print that part over nothing. Not the move of a layer: a tree going up
along a face of the model steeper than the branch angle would be kept ever
farther from it. Where the support may rest on the model, a tree stands on it
within its least XY distance, though on no support blocker, and keeps out of the
rest of the room only. Where its body lies, a tree keeps the least XY distance
from the model, as the body did, and beside the body, as in a hole of it, the
whole distance: kept off by the whole distance inside a body reaching into it, a
tree going down would be cut there though nothing is in its way, and end over
nothing. Where a roof or the model bars its way to the wall, so that a leaning
tree prints nothing after its move though it would where it stood, short of the
wall, it goes on where it stood, kept off the model there as a tree that does
not lean is, down beside what bars its way: ending beside it, the last thing it
printed would touch nothing below, and a tree growing under that would lean into
it in turn, and so on down, a stack of short tubes. The same goes for what fills
a narrow part of a base interface between the walls of a body: it is as thin as
the interface, often a dot, and no wall to end in. A part of a tree touching
nothing below gets a tree under it, however near the wall it lies, and so does
one whose last loop lies over what is below with its edge only, unless it is
fused with the wall of its own layer: what holds a loop reaches under the middle
of its bead. The loop, often no more than a dot, would be printed over nothing
but a hair otherwise. Each loop is held on its own, also where trees have grown
together by a neck narrower than a line. A wall is none under a roof of its
layer, where the roof prints and the wall does not, nor is a stub two roofs
leave of it. A roof holds nothing up with the tip of a corner too sharp for its
beads, which run half a line inside its outline. So a tree beside a roof does
not end on the roof below, whose outline it touches wherever that goes on as far
down, and whose edge it lies over where that reaches a little farther. A tip
that a roof leaves too little of for a loop, beside it or over the tip of such a
corner, starts off the roof, so far that a loop round its middle prints, and
still reaches up to the roof, under what it is placed for. Trees grown together
over nothing get a tip under each of their loops, unless the tip of one loop
reaches under the middle of the bead of the other. A part of a tree within a
quarter of a line of the wall below touches it, as the wall is printed that far
beyond the material of the body and the tree that far into the wall beside it:
the end of a tree going into a wall that lies a little farther out below does
not get a tree under it. The loops of two trees beside each other do not fuse,
and a tree touches another only where they meet. The others go straight
down to the bed, or onto a roof or a solid part below, and merge by the
preferred angle with the nearest tree they meet before the bottom, so that a
wide part in a large body stands on a tree like the ones outside. A tree ends
once it stands on the material below, each bead of it half on it at least. A
tree that would go straight down onto the model leans to the wall instead. Where
the body splits under a tree going straight down, the part of the tree out of it
becomes a part of the body. On the first layer every tree has a foot, inside the
body or in a hole of it, two lines of the first layer across at least: the first
layer may print lines wider than those of the base, and with no expansion of it
a narrower tree prints neither a loop nor a fill, which leaves the tree above
standing on nothing. Where the lines of a sparse first layer could leave a tree
standing on nothing, its foot is printed with its own perimeter and dense
interior, and its area is taken out of the remaining fill. Elsewhere, and always
at 100% density, the flange is filled as one region without internal foot
perimeters. A sparse flange may leave a gap under a tree, so its outline alone
does not count as material the tree can end on. The tips grown on the first
layer, under what the second prints over the inside of a body, start no tree:
such a lone foot is printed apart only where the first layer would leave some of
that over nothing, where a bead within its cover, the farthest a load is held
from a tip, could lie farther than half its width from a bead printed. The bead
is as narrow as the second layer may print one, as Arachne narrows the spiral of
a solid part. A foot printed apart surely holds by the loop along its outline
and by its lines where the fill area is wide enough for one to pass; elsewhere
its paths decide. Each island of the first layer is checked by what it prints
alone and by what the layer prints beside the flange, its interfaces, which hold
as its lines do: a strip of the flange between the beads of a roof, too narrow
for a line of its own, is held by those beads where they run along it. Only the
feet printed apart on an island, lone feet or the feet of trees, change what it
is checked by. Of its lone feet, the part within their cover of a place over
nothing is printed apart, or a whole foot where that part is too narrow or none
of the foot is left there, and the layer is filled and checked again. After a
few rounds every island with a place still over nothing gets all its lone feet
printed apart, and so does, in turn, every island with a lone foot not yet
printed apart whole whose cover reaches such an island, as the trees took that
foot to hold across the gap between them. The foot of a tree holds the tree
above, which may lean or merge a little beyond it, and what the trees took it to
hold as they take a lone foot to: what lies within its cover. It is printed
apart whole where a place in that cover is left over nothing, and the lone feet
are then checked again from the start beside it; it never makes a lone foot
printed apart. An island refilled after the last round gets the feet of its
trees printed apart as well, and after a few such starts every foot of a tree
is. Lines more than a first-layer line and that bead apart leave the middle of
the gaps between them farther than half the bead from any: there all feet are
printed apart. On a belt, whose first layer is no flange on the bed, a lone foot
is printed as the feet of the trees are. A tree widens by the diameter angle. It
is printed with loops of its own beside the walls of the body, the roofs and the
solid parts, fusing with them by a quarter of a line but not over them, the
walls a body shares with an interface of its layer as well. A loop leaves the
middle of the tree open, and the middle moves from layer to layer as the tree
leans and as trees grow into one, as a lattice of tips under a load grows; so
where the gap inside the beads of the loops is wider than a line, another loop
goes round it half a line inside, until a bead across any gap touches the beads
on both sides of it. A loop of the layer above running along the gap left
touches one side only, and over a gap half a line wide or more hangs by more
than half its width: such a gap prints a bead along its middle, as wide as the
gap, as a strip of a body narrower than a line does, and a narrower one is left
open. The bead runs through a point a quarter of a line on at least, not through
each the Voronoi diagram gives, a few microns apart, which would each print as a
path of its own too short to extrude anything, and one shorter than a line is a
dot and is left out. In a corner the part of a tree narrower than a line, which
prints nothing, leaves the rest of it a few hundredths off the wall. As the
outline the trees grow in may miss what the layer prints, a body cut by the
interfaces of its layer for one, the loop is cut against the beads of its layer
before it is printed: a nozzle passing over a bead of its own layer ploughs it,
at coarse layers into the part. The interfaces themselves cut it less a hair:
rounded where it passes a corner of one, a tree reaches a few microns into it,
and a loop notched there, if not much longer than a line, would come out shorter
and be left out, and what stands on it would hang. The intermediate layers of a
raft print these inner loops too, with the same clipping and splicing as the
body layers above, after accounting for the raft material already printed on
their layer. Bottom interfaces may be sparse. Their contours reserve material
ownership, but the spaces between their lines cannot carry a tree. Once the
paths are known, a base
path with no contact below, or a run of one clear of the lines of the pattern,
longer than a bead, that ends in the air or bends, or bridges straight between
two of them farther than their spacing, receives a local interface path inside
the permitted bottom-interface area. It uses the interface flow and stays clear
of material already printed. Where the projected axis cannot fit, a straight
bead or an axis through the remaining legal space can carry the edge of the
load. With a wider interface flow, parallel beads are planned together and
accepted only if they hold every remaining stem; choosing one stem's footing
first can occupy the only space for its neighbour. Anchoring and floating-island
cleanup use the same bead footprint with round ends. The load is carried down
through consecutive bottom-interface layers by the actual interface paths
touching it. The rest of the sparse pattern stays as selected. This also
supplies a root when the pattern misses a whole small bottom-interface island.
Roofs may be sparse too, and a body over a roof receding going up stands its
wall on what the generator took for solid: the top interfaces and the top
contacts are anchored the same way, with the spacing of their own lines. A roof
prints its pattern whatever lies over it and holds the roof over it, so only the
anchors laid on it carry their loads down. An anchor on a roof stands on the
support below and prints as the support it holds where one extruder prints both;
one on a bottom interface, which stands on the model, prints as the interface.
What of an anchor on a roof would hang itself is left out again, the lowest
first, and with it a rest shorter than two lines: what lies with less than a
third of its width on the beads of the layer below or on a bottom interface of
its layer, for longer than a bead of the support spans, or than the lines of a
roof below are apart. Touching a bead is not enough here, unlike for the loads:
chains of anchors held by their edges only print as loose pieces. The load
hangs as it did: over the hollow inside of a body, a stack of roofs whose lines
lie far apart gives a whole chain of anchors nothing to stand on, and pieces
that start in the air hold nothing. On a belt, whose floor slopes, and on the
bed it stays. So that no more is left out than has to be, an anchor on a roof,
carried down as a load itself, is held no less closely: where a line of the next
roof only touches it, it gets an anchor there too, right beside that line. A
load standing on the paths beneath it at every point of its axis, within reach
of the nearest of them, is only carried down, which spares a layer the unions
most layers do not need. A loop shorter than a line is a dot and is left out, so
a part of a tree that would print one is not grown at all, and what stands on it
gets trees under it instead: left out only when printed, it would leave the
loops above it standing on nothing, a tree that ends in a sliver for one. A loop
lying within a line of a wall, the bottom of a tree going into it, is spliced
into the wall, which leaves itself half a line before the loop, goes round it
the long way and comes back half a line after it, so that the path does not
cross itself or pass over what it has just printed: printed on its own, the loop
would come before the wall and stand on next to nothing, as a short path after a
travel. Where two trees merge their loops come closer than a line for a layer or
two, as a loop cannot go round a neck narrower than two lines without passing
over itself; the trees are not merged any sooner, which would leave the lines
over the inside of the merged loop without the rings that hold them. The filled
base patterns, such as Rectilinear, carry these interfaces on the body fill and
grow no trees. The passes that fill covered holes, limit the growth of the
bodies and widen them under roofs run for the filled base patterns as well.

Trees whose tops merge while their trunks stand apart give a body that splits
again going down. With a walls-only base the gaps between the trunks open below
the body, and the walls of the trunks are left inside it, where the trees inside
it would stand. So such a body is kept whole below: the trunks below it go
inside it, and it narrows going down by the branch angle, half a line a layer at
most, into them, a gap between them opening from its mouth as it narrows. Kept
whole straight down to the bed it would stand the trees up as pillars. It stays
away from the model on its layer and below it, as the body stands beside the
model rather than on it. Where the trunks lean apart going down faster than the
body narrows, it would end in the air between them: a part of it that touches no
trunk of its layer and stands on nothing below is not kept, nor what stands on
that alone, up to where it touches the trunks; one that reaches the bed or meets
the trunks again lower down stays, and so does one ending over the first layer
as it grows on the bed. Narrowing, the body may lag behind the top of a trunk
that recedes faster going down, a corner of it standing out of the trunk
narrower than two lines: the walls do not go round it, and a bead along its
middle hangs over little or nothing below. Where the body stands out of a trunk
it touches, it is added only where the walls go round it, which an opening of
the layer by a line tells, or by half a line for a trunk narrower than two lines
all over. The opening is mitred, as a round one would cut the corners of the
body wide enough: it keeps whole a corner of 39° or more that stands out far
enough, though its point is narrower. Going up, what is added grows by the same
angle out of what the walls of the layer below go round: a corner the walls
turned into at once would hang over nothing, and one growing by half a line a
layer, as far as a bead is held, would lean so far at fine layers that it curls
up. A corner cut off lower down grows back blunt and may come short of its point
where the trunks merge. What of a gap is still open there the body closes above
that by half a line a layer, as bodies widen elsewhere. On a belt, whose floor
slopes, a body is not kept whole.

The bodies keep their distance from the model on each layer alone. Where the
model narrows going up, a body would move into the room it leaves at once, by
any distance, its walls standing on nothing over the model or the gap around
it, and the branch of a tree that the model cut below would start in the air
beside it. So going up, a body that stands on the layer below keeps within half
a line, or the move of the branch angle where that is more, of what it stands
on there: the body below, without its parts narrower than a line, which print
no wall, the roofs, and, where the support may rest on the model, the areas a
tree may rest on it, not the gaps around the model nor the support blockers. It
reaches the room a step a layer. Half a 0.22 mm line a layer is 80° from the
vertical at 0.02 mm layers, where walls so stacked lean out over nothing, so
where the support may not rest on the model, a body widens over the model of
the layers below only as far as the branches lean a layer: by the branch angle,
by what the radius of a branch grows, which a tree may move by even where its
radius does not grow, and near the bed by the growth of a foot. That is 53° at
0.02 mm layers, a branch angle of 40° and tips widening from 0.5 to 1 mm, and
65° near the bed. Held to the branch angle, the body of a branch leaning along a
ramp would lose its leading side layer by layer, down to a crumb under its
contact. Elsewhere a body keeps half a line: the branches of a tree splitting
going up move apart by more than they lean, and cut, would leave their tops in
the air; at fine layers a top so left leaning out is reached from below, as told
further on. A body standing on none of them is left to the checks below, but
where the support may not rest on the model, a part over the model of the layers
below that touches neither
the layer below nor its roofs stands on nothing at all, as the bottom of a
branch that the model cut short does. Up to where it joins a body that stands
on something, the paths would leave it out layer by layer and print the layer
that joins it over nothing. So it is dropped, with all that stands on it alone,
but where that holds a roof of its own, or the model over it with no interface
between: the paths keep that too, and the warning tells of its bottom. The model
a part meets in the gap round the model of its own layer is the wall the gap
goes round, and holds nothing. The branches are drawn the least distance from
the model, so a tip may lie in that gap under a ledge, told from the wall by the
model with the least distance: the ledge comes out over it by more than a step,
which a wall leaning out by less does not, going up as the walls of the bodies
do. A column is kept as well where the end of a top of it that nothing lies over
comes within half a line and a step of a roof beside it, as far as the top of a
body widens to a roof over the layer;
a body over a spur of it, or over its far end, does not join it there. Where it
goes on up past the layers of bodies, what lies over it is not known, and it is
kept too. A column kept is support as any other, so the layers from its lowest
up are limited again, keeping it: a body joining it or standing on it reaches
from it, and from a strip beside it too where that prints a bead, half a line
wide at least, in a hollow body. A body over a part dropped does not reach from
it; over such a part and a strip, it keeps within reach of the strip. On a belt
a body is not limited either.

A branch joining a body at an angle may leave a crack narrower than a line
between them, and where the branch leans out of reach, the cut leaves the inner
end of the crack, a sliver of the branch at most beside it. The walls turn into
the crack and round its end, over the hollow inside the body below, where a
tree grows to hold them. So where the limit cuts a hollow body standing on the
layer below, a crack narrower than a line, most of it within half a line of what
the limit cut off and over what the layer below prints, is closed, off the model
and the roofs of the layer. Going up, the branch stands within reach of the
closed crack and is no longer cut, so a crack overlapping one closed on the
layer below is closed as well, cut or not, up to where it ends, though it may
lie out over the side of the body below, where the branch leans out. A crack the
cut comes near at an end at most is left as it is: a notch between branches
splitting going up, a hair of one cut off at most, closed, would print as a
bridge whose hollow inside the walls of the gap stand over once it opens. Nor is
a gap between two parts that print a bead closed, nor a crack beside no such
part. In a filled body the walls turning into a crack stand on the fill below.

The first layer on the bed keeps the first layer gap from the model, which is
cut out of it once the bodies are drawn, while the layers above come as near the
model as the least XY distance lets them, half a line under a ledge: at fine
layers the beads of the second layer would print over the gap, over nothing. So
the first layer is cut by the gap before the bodies are limited. Going up, the
bodies and the roofs of each layer above keep within reach of the support of the
layer below over the gap, its bodies without their parts narrower than a line:
the lean of a branch away from the bed, as a body widens over the room the model
leaves, or as far as a body reaches from what it stands on where the support may
rest on the model. They come back to the model as that reach crosses the gap.
The roofs of the first layer stand on the bed and are not cut, but a part of one
its fill prints nothing of, as a strip somewhat narrower than a line, holds
nothing over it, unless the flange prints it.

That reach does not get to a branch that stands in the gap all the way, as in a
hole or a passage of the model narrower than twice the gap. Cut, the branch
would start in the air on the layer where the gap ends, or leave a contact lower
down over nothing. So going down from there, an island the gap takes whole
stays, and so does what is still out of reach on the last layer that keeps off
the gap, each with what it stands on, down to its foot on the bed. The foot
prints in the gap, as holding the branch matters more, but the flange does not
widen round it there. The rest of the gap is held as the model of the first
layer for the layers above. A foot the gap leaves nothing of a line wide stays
whole as well: where it is no line wide itself, the first layer, grown step by
step and cut after each, may still take it out of the gap.

A hollow body is walls only, so a wall that goes in by more than half a line
prints over the inside of the body below, and at layers lower than a sixth of a
line, one that goes in by more than a layer height leans out over it by more
than 45°, half a 0.22 mm line by 80° at 0.02 mm layers. Where branches split
going up, the walls between them would start over the inside of the trunk, and
where a body narrows, over the inside of the body below. So going up, a hollow
body that goes on over a body below keeps all of it but a band of a step along
its outline: half a line, or a layer height at such fine layers, or the move of
the branch angle where that is more. A gap between branches opens from its mouth
a step a layer, and a body narrows a step a layer. The model and the roofs of
the layer cut it as they come in, which leaves the wall over the inside, for the
checks below. A body that ends with nothing over its inside, which would show
open from above like a branch cut short, is carried on as a dome of its walls:
it narrows by the step a layer until its walls meet, no part of it wider than
one and a half lines. The dome keeps off the model and the roofs of each layer,
and off the model of a layer it rises to where it is still left by then, where
it would touch the model with no interface. A layer of it is made only where a
layer of bodies lies right over that layer, as over the top of the bodies the
model is not known, and not where another body of the layer comes within a line
of it, unless by no more than half a line less the step, or a tenth of a line
where that is more. A body too narrow for an inside, one and a half lines
across, ends as it is, unless it rings a hole clear of the model, the roofs and
the other bodies, a gap where branches merged round it, which would show from
above as a tube: the dome closes over the hole as over an inside. A hole round
any of them stays, as a dome over it would start its walls over nothing.

At the same fine layers and lines a hollow body still widens going up by half a
line a layer, 80°, where the limit lets it regrow after a cut and where it stands
on a strip narrower than a line, which prints no wall; on the side of a flare its
body leans to, it widens by the branch angle and the step of the flare, 59° at
0.02 mm layers and a branch angle of 40°. So once the flares are made, under
each top of a hollow body that stands farther than the step, a layer height or
the move of the branch angle where that is more, from the walls below it, a
wedge goes down, narrower by the step a layer, until it lies within the step of
the body below; the wedge and the body it lies on make the top of the layer
below, so a top a millimetre out reaches fifty layers down. Nothing is taken
away, so no roof loses what holds it, and where no wedge can go the top stays as
it was: over a hole of what it stands on, which it closes as a dome does, so a
gap between bodies may still close going up faster than the step; standing on
nothing; over the model and the roofs, and where the support may not rest on the
model, over the model of the layers below; and a line and a half off the bodies
below that the top does not stand on, as a wedge merging with one going down
would part from it going up over its inside. Going up, a wedge is kept where it
stands within the step of what lies below it, the model counting only where the
support may rest on it, and as the model under the bodies, not the gap round it
or a support blocker, which hold nothing up: one whose foot was cut off would
stand in the air, and kept as far out as the limit keeps a body, it would climb
over the cut by half a line a layer, as the top did, only lower down. So over
the cut it grows back by the step a layer, and what it does not reach of the top
stays as the limit left it. A wedge narrows from every side, so under a top less
than twice as wide as it reaches out it ends before it reaches the body below,
its foot cut off so: under the flare of a tip a few lines across, the walls keep
the lean of the flare. The corner of a wedge stands a step out from both sides
of the corner below, a diagonal of the step, which no bead tells from the step.

After the paths are generated, an island of the support smaller than a bead a
millimetre long that stands on nothing, on neither the support below nor the
model within the bottom Z distance as the trees round it to whole layers, and
never within less than 0.1 mm, five layers of 0.02 mm, which a bead is taken to
sag across, is dropped: a crumb left where a wall is cut short. So is a larger
one that holds nothing: neither the support of the next layer nor the model
within the top Z distance lies over it by more than a tenth of a line. The
contact of a tip that found no way down beside a wall of the model is one, where
the overhang it was placed for is a sliver narrower than that. A raft, which
holds the model across a gap of its own, keeps its own. For the cleanup and the
warning, ironing holds nothing up and joins nothing: it runs out past the
contact it smooths and touches what lies beside it, and goes with that contact.
With a hollow base a dot of it is dropped as well, a bead in one path or several
no longer than it is wide, none of whose paths is longer than it is wide, and
none of whose axes lies over either: touching what is below only by its edge, it
hangs, though a bead beside it keeps it in a rooted island and the bead-scale
test below leaves runs that short out. The rule is stricter than that test on
purpose: a dot is dropped, which costs next to nothing, while a run is cut or,
where it is long enough, reported. Arachne lays such dots where a solid part
runs out, over the slit between the loops of the layer below.

So is a stub beside the wall of a hollow base, a bead of the base no longer than
three of its widths that touches a bead of its layer longer than three of its
own, or a stub that is itself removed, where less than half of its axis lies
over the support below or the model. Where a corner of a body comes out past the
wall below, it is at first too narrow for the wall to go round it and prints as
such a stub, a loose piece, until a few layers higher the wall goes round it and
does without the stub; and so does a stub that stood on it, which goes with it.
A dot there, a stub no longer than it is wide, goes whatever it lies on.

A stub held at both ends is no loose piece and stays, as one bridging between
two bearings does: each end lies over what is below, or by it with some of the
stub in the air between, or another bead that is no such stub goes on from it; a
dot is held only by beads going on from both. So does one that something needs:
an interface or the model lies over it, or on the layer above a bead would hang
without it, see the bead-scale test below, or would lie over nothing for
longer than one and a half widths of the stub, or a stub that stays would stand
by less than half, or more of the layer above would lie over nothing than of the
stub itself does. Else what hung would only move a layer up. What was removed
for lying beside a stub so kept stays away unless it is needed as well.

With support on the build plate only, nothing of the support is to stand on the
model, which then holds nothing up: a branch cut short by the model in a notch
of it ends in the air over its floor. A larger floating base appendage can be
removed when its entire upward chain joins already bed-rooted support or ends
before carrying an interface or model contact. Reachability is computed from the
printed beads, and a required contact is retained even when it has no dense
interface. Should a larger island still stand on nothing, the object gets a
warning with the heights at which such islands lie, for the user to find them in
the preview: the five lowest, and where there are more, the number of all the
places. With a walls-only base it suggests a filled base pattern, which may
support some of them.

A hollow Organic wall can also leave the material below, curve out and return to
a rooted body on the same layer, and any bead can run on into the air past it.
Sideways contact makes it part of a rooted XY island, but does not put anything
beneath it. So the warning also clips the axes of all support beads, walls,
trees and interfaces, against the actual finite-width material below: the
support beads, not the empty insides of hollow bodies, and the model where the
support may stand on it. A bead stands on that material wherever it touches it,
however little, so the warning reports beads over nothing, not beads resting on
an edge. But an island of a few beads at most, up to four square line widths,
that meets all of the material below, taken 0.01 mm wider as for any touch, over
less than a twentieth of one is told of as standing on nothing: such a touch,
less than a tenth of a line deep, leaves of its beads only runs too short to
tell of. Cleanup does not drop it as an island on nothing, but its rules for
dots and for hanging runs apply to its beads as well. A run farther than half a
bead from it hangs when it is longer than a bead and ends in the air or leaves a
corridor within one bead width of the chord between its bearings, or when it
bridges straight between two bearings farther than the support spans anywhere
else: a line across the gap of the base, see Bodies under interfaces, or between
two lines of a bottom interface. The run is measured outside the half bead that
holds it, so it may be a bead longer than that gap, or than the gap between
those lines, and the gap in the material it crosses two beads wider: a bead
wider than the roofs are laid to bridge, which keeps the warning off the limit
the generator works to. The walls and the trees of a hollow base may bridge as
far as a gap between its bodies that a roof spans: the trees are planned with
that one gap. The lines of a roof may bridge as far as they are set to lie
apart, as the model over them does, but where they lie on the model and may be
those of a bottom interface. A sparse base interface under a roof of another
filament counts as base. Along a bead that Arachne prints in paths of several
widths, each segment of a run counts in its length, its span and its corridor
against the width of its own path, so a short stretch of a wide path lends a
narrow one hanging on from it nothing. This bead-scale test also applies below
the whole-island area cutoff. A bead whose ends lie within reach of each other,
within a width for a bead of one width or with the round caps of its ends
touching for one of several, is closed, and its runs are rejoined across the
seam. Between the ends of a bead of several widths only those caps lie over the
gap, so its seam is held only where their cross-section meets the material
below, and a seam nothing holds joins the free stretches on both sides of it
however short it is. Of a bead of one width or several, the seam prints nothing
between those caps, so what a run across it carries, see below, is looked for
only over the stretches of its paths.

Not every run that hangs spoils the support: the higher a line is against its
width, the farther it prints over nothing. The usual layers leave short runs on
fine details of many models, which hide the places that do fail when they are
listed among them. So the warning goes by the layer height. At layers up to a
fifth of a support line high, as 0.04 mm under lines of 0.2 mm or 0.08 mm under
0.42 mm, it tells of every run that hangs. At layers of 0.27 lines and more, as
0.12 mm under 0.42 mm, it leaves out a run up to five of its widths long that
ends in the air or is bent, and a straight bridge up to ten. In between, both
limits grow evenly with the layer height. These numbers are chosen, not measured
on prints, for lines about as wide as the nozzle or wider: prints were made only
at layers of a tenth of a line and of about half a line, see Bodies under
interfaces. An island on nothing is told of at any layer height, and so is what
hangs of one that only grazes what is below it, none of its contacts reaching a
twentieth of a square line, as nothing holds it on any side. The limits say only
what the user is told: the generator, the repairs below and the cleanup go by
what hangs.

A line of a sparse roof runs along the outline of the roof from one line of its
pattern to the next. Where the roof below ends farther in, or joins its lines on
the other side, that run bends over nothing, and a bent bead bridges nothing: it
sags, and a long one falls. With the lines farther apart than the base bridges,
a hollow support prints it straight between its bearings, where they lie no
farther apart than the lines are set to. Where the straight bead would leave the
support or run beside a line there already, the run is left out: the lines on
both sides of it stay, and the pattern joins only every other pair of them on
either side anyway. The layers over it stand on what is printed so, and their
outlines come back out to the roof's a line a layer. This takes a strip off the
edge of the contact, so a run is changed only where it reaches no farther out
than the middle between two lines lies from them: over one gone straight the
model is about as near to a line as elsewhere, and over one left out somewhat
farther from one. Of a loop, the whole contact of a lone tip, no run is left
out, and one held on one side only stays round. What reaches or bridges farther
or ends in the air stays, and the warning tells of it where it is long enough.

A wall excursion is shortened only when nothing needs it. An excursion is a run
that hangs, see above, along the whole of a bead printed in several paths, and
what a cut leaves of such a bead stays one bead where its paths still meet end
to end: taken apart, a path of it no longer than it is wide over a gap would be
a dot standing on nothing. With support on the build plate only, the upward load
check must find no interface or model contact before a rooted join, and what
stands on nothing but the excursion is no such join, nor is what stands on it
and on excursions of the layer cut before it: of several holding a load
together, the last stays. Where the support may stand on the model, the
excursion must hang over the model too, and carry neither support of the layer
above nor model within the top Z distance. Its retained bearings are connected
by a straight line, or by the shorter legal route along the footing boundary.
Both bearings must touch printed material below; each free span is limited at
first to what a straight bead bridges without hanging, see above, and with
support on the build plate only, which prints no bottom interface, to a line
across the gap of the base. A route round runs along the edge of what holds it,
where a bead the layer leaves untouched may lie, so it keeps off such beads near
it; a straight connection only crosses them. Where no such connection exists,
where it leaves the wall no shorter, or where it leaves more of the layer above
on nothing than a wider connection would, the wall is connected more widely:
bridging as far as a straight bead does without hanging, and over the beads
kept. The whole islands of the layer above left on nothing, which the warning
reports and cleanup may drop, are counted first, then the length of the runs of
beads over nothing longer than the bead is wide, whether they hang from one end
or bridge. An island stands on any bead of the layer, near the wall or not, that
stands on what holds the layer itself once the excursions are cut off. Leaving
as much, the wall is also connected more widely where the connection runs over
what the repair keeps of the walls it repairs for longer than a line, printing
that twice, and the wider one does not; the wider one differs only where it may
bridge farther or run over the beads kept. Kept whole, the wall would hang more.
A connection lying on the edge of what the material below holds touches it, and
the warning and the search for excursions take it as standing there: by
rounding, it would otherwise hang off that edge. The new bead stays inside the
support region and away from interface beads. A closed wall stays closed,
including when the cut crosses its seam, unless what is left of it goes round
nothing half a line wide: connecting the ends of a straight run would go back
over it and print it twice, and it is left open. A cut across the ends of the
paths of a bead printed in several, each shortened on its own, connects the
bearings on both sides of it as those of one path are, the two connections not
weighed against each other. Each path of such a bead is held as far as it is
wide, so the bearing of the wider of two paths lies out of what holds the
narrower one by half the difference of their widths: the connection, as wide as
the narrower path, steps from it straight onto that edge first. Such a bead
whose ends lie no farther apart than the mean width of its end paths is closed
across a cut that crosses its seam, whatever is left of it. If no shorter legal
connection exists, the wall is retained, and the warning tells of its excursion
where that is long enough. Cleanup repeats on that layer to remove small fill
paths disconnected by the repair. Required contacts remain.

Support paths with zero effective role flow do not count as material for either
the islands being checked or their footing. This includes the first-layer flow
factor when enabled. One of these factors reaching or leaving zero invalidates
Organic support even when its roots are restricted to the bed, so cleanup and
warnings are refreshed.

Where only the base or only the interface is left to the filament at hand, that
may be any filament of the plate, so the two count as of different filaments
unless the whole plate prints with one. A second filament coming to the plate,
or the last other one leaving it, therefore generates such a support again.

Model footing is the finite-width material of its generated perimeters and
infill, including round path ends. An empty interior inside a sliced outline
provides no footing. Paths suppressed by a zero role flow ratio provide no
footing either. Positive calibration factors retain the nominal line width.
Top-surface flow follows the fixed physical nozzle and volume variant resolved
by the print's process-column map. While an automatic assignment is not yet
known, a path is retained if any possible variant delivers material; the
assignment matters only where the top-surface flow of some variants is zero and
of others not, and only then is it checked again below. A virtual mixed filament
similarly retains possible material from its physical components, whose final
choice or sublayer ordering is resolved after support generation. Once tool
ordering has selected the physical components and nozzles, the warning is
checked again using the actual top-surface flow and sublayer heights, including
object and volume gradients. An object the prime tower may flush into (Flush
into this object) prints with any filament at hand: the layer plan can leave its
filaments out, a part whose filament the layer does without prints with the last
filament of the layer, and the tower prints the parts of a copy it claims with
the filament it changes to, or with the first or the last filament of the layer.
A top can so print from another nozzle than its own filament's, decided only
with the tool plan: generation counts such a top as footing where any nozzle
delivers material on it, and where the nozzle decides the top-surface flow,
flushing into the object also calls for this check, which takes the filament
each copy prints a top with. Where the tower flushes into the copies, each of
them is checked on its own, and the support they share warns where it stands on
nothing over any of them. Switching flushing either way regenerates the support
where that changes the tops it may stand on, and switching it off also where
flushing alone called for this check, so that the support finds its warning
anew. Sequential copies are checked separately and their unsupported heights are
combined for the object: the copies share the support, so of the copies the one
with the most places at a height counts there. This check also counts small
islands retained conservatively during cleanup. It updates the object's warning
without changing completed geometry or the tool plan; removing paths at this
stage could change the very layer indices that selected the components. Warning
updates preserve unrelated diagnostics and distinguish objects in the interface.
The check reads the paths once they are simplified for the G-code: fitting arcs
to them moves them enough to change what stands on nothing, and a slicing that
makes only the skirt and brim again finds them simplified. A slicing stopped
before the check ran makes the skirt and brim again, and with them the check.
Saved warnings are restored from completed support steps when the interface
clears its notifications, including slices reused from cache. One the user
closed stays closed until the next slicing starts or another plate is shown.
Slice All restores the warnings of all valid plates; a single-plate slice
restores only its own warnings. Loading an already sliced plate's preview
restores its warnings without reslicing. Queued warnings are resolved against
their source object across the plates, and repeated updates replace the Organic
message rather than appending it. The warning names its object. Renaming the
object words it anew from the stored heights, with the support kept and the
print reported unchanged; the plater shows again only the warnings so reworded
that are still open, and rewords one the user closed only in its list of
warnings. This is done at once only for the plate shown, and not while slicing
or exporting the G-code, which read the name without the state mutex: the
warning of another plate, or of an object renamed meanwhile, takes the new name
the next time its print is brought up to date with the model. Rebuilding a
nozzle assignment refreshes this check even when the support paths remain
cached. Layer tool changes in MultiAsSingle mode also defer the physical choice.
Early cleanup retains possible material until that override is known, and
changing the tool-change schedule, its mode or the mixed filaments regenerates
Organic support with model roots where the top-surface flow of some variants is
zero and of others not. Elsewhere another nozzle changes no footing, and the
support is kept: a final check of the warning that these no longer call for
leaves the warning that generating the support again would find, but for the
heights where the arcs fitted to the paths stand on nothing and the raw paths do
not, or the other way round. The exception is switching mixed filaments off
altogether, which regenerates every such support: the final check puts the tops
a mixed filament prints at the heights of its sublayers, so the warning it
leaves may not be the one generation finds. Merged layers use the same first
object layer as the exporter when indexing the published nozzle grouping.
Contoured paths use their actual printed Z, including paths
displaced out of their nominal layer's height band. Sloped segments are clipped
to the root's Z gap before projecting their finite-width material onto XY.
Actual height bounds and planar footprints are cached for each check; model
material is inspected only for islands without footing on support below. The
ramps of Scarf seams count as printed whatever the Scarf flow: which seams run
sloped, and where, is settled only while the G-code is exported. So with a Scarf
flow of zero, where a ramp prints nothing, the warning misses support standing
over one. A layer that changes filament inside it starts each filament where
only the export can tell: a top there counts as printed if any of these
filaments delivers material on it, and the warning misses support standing over
what another one leaves out. Nothing in the export changes the warning, so
--strict on the command line rejects a plate for it before any G-code is
written. Changing model
perimeters, infill, ironing, Z contouring, a role flow ratio to or from zero or,
where they decide the top-surface flow as above, fixed nozzle/volume assignments
invalidates Organic support with model roots so that cleanup and warnings are
refreshed on a repeated slice. Changing perimeters, infill, ironing or Z
contouring keeps the support when its cleanup looked for no model footing where
the model's slices lie within a support line of it: model paths keep within the
slices, so other ones cannot change it. Contoured paths leave their layer's
height, fuzzy walls the slices, by as much as their noise adds up to, and the
sacrificial layer over a counterbore fills a hole the slices leave open: with
any of them on, any look at the model counts.
