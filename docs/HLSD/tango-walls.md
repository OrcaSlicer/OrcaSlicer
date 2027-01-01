# Tango walls — High Level Design

## Purpose and scope

`wall_generator = tango` places walls like the classic generator, each one an offset of the area the previous wall
left, and changes their width where a whole number of nominal walls does not fit. The walls then fill thin parts
without overlapping, and without the gaps that the classic generator leaves to gap infill as many short
extrusions. Its settings:

| Setting | Meaning |
|---|---|
| `tango_min_line_width` | The narrowest line, as a percentage of the nozzle diameter |
| `initial_layer_min_bead_width` | The narrowest line on the first layer, shared with Arachne. A line that holds on to the bed has to be wider |
| `tango_max_line_width` | The widest line, as a percentage of the nozzle diameter |
| `tango_min_feature_size` | The thinnest part that is printed, as a percentage of the nozzle diameter |
| `tango_corner_type` | Whether walls turn around inner corners at a point, along an arc or along a chamfer, or along an arc only where infill is behind them |
| `tango_corner_walls` | Whether that applies to the inner walls only, or also to the outer wall |
| `tango_corner_infill_depth` | How deep the infill behind a corner has to be for `automatic` to round it, as a percentage of the nozzle diameter |
| `tango_fill_narrow_spaces` | Whether wider walls and gap infill close the narrow space inside the walls, or infill gets it |
| `tango_max_gap_fill_width` | The widest strip inside the walls that gets gap infill, as a percentage of the nozzle diameter |
| `tango_max_surface_gap_fill_width` | The same limit where the strip is on a top or bottom surface |
| `tango_small_areas` | Whether solid infill or more inner walls fill an area too small for sparse infill |
| `tango_wall_count_preference` | Whether the fewest inner walls fill a thin part, the most, or as many as keep them closest to their line width |
| `tango_min_inner_wall_length` | The shortest inner wall, in mm or as a percentage of the nozzle diameter of the inner walls, that prints on its own beside a longer one |
| `tango_short_inner_walls` | Whether the shorter ones are combined with a longer one or removed |
| `tango_outer_wall_width` | Whether the outer wall changes its width wherever that closes a gap, keeps it where the thickness of a part changes for a short way, or always keeps its line width |

`TangoWalls.cpp` holds the geometry: `generate_tango_walls()` takes an outline and returns the walls, the area
inside them and the gaps that are left. `shape_inner_corners()` can round their corners, `join_short_walls()` makes
one path of the short inner walls and the longer ones beside them, and `join_pinched_walls()` joins those that would
print over each other. `PerimeterGenerator::process_arachne()` does the rest for both variable width generators: wall
order, overhangs, fuzzy skin, one wall on top and bottom surfaces, precise outer wall and infill overlap. The walls
therefore come out as `Arachne::ExtrusionLine`s, with contours clockwise and
holes counterclockwise. An open wall of this generator starts at its nearer end, to save travel, unless that end
overhangs. Spiral vase uses the classic generator, whatever the setting.

## How the space is shared

All widths are spacings: the share of the area that a line fills, which is narrower than the line itself.

Walls come in closed loops, so a thin part always holds the same number of walls on both sides. With a nominal spacing
*s*, and *m* at the maximum width, a part of thickness *T* that has no room for all the walls at *s* gets *n* = ceil(*T*
/ 2*m*) walls on each side, and each is *T* / 2*n* wide. That is the fewest walls that fill it: a wider wall is better
than one more loop. `tango_wall_count_preference` can change that. With `balanced`, one more wall is added as soon as
that brings the width closer to *s*, and with `most` as soon as it fits. The walls stay 15% clear of the minimum in both
cases, as smoothing would otherwise leave some too narrow to print. This concerns inner walls only, so it takes three
walls to make a difference. The outer walls of a part with no room for others fill it in all cases.

- **Inner walls give way first.** The outer wall stays nominal wherever two inner walls of the minimum width still fit
  between its two sides and two outer walls of the maximum width cannot fill the part. In slightly thinner parts it
  leaves the room the inner walls lack, and below that it takes the whole thickness.
- **Ten walls share at most.** With more walls than that, as in a part made of walls only, the ten innermost take up
  what does not fit, and those around them stay nominal.
- **The outer wall widens to avoid gap infill.** Where all the inner walls at their maximum would still leave a strip
  that gets gap infill, the outer wall takes the rest, up to its own maximum. It stays nominal where the strip goes
  to infill instead, as its width can show on the surface. It also stays nominal in a taper sharper than 18 degrees,
  where the strip is so short that the wall would widen and narrow again at once.
- **The outer wall keeps its width past ribs.** Where a thin part is filled by outer walls wider than nominal and has ribs
  or knobs with room for inner walls, the outer wall would go back to nominal at each of them, which shows as bands on the
  surface. For up to 20 spacings from one thin stretch to the next it keeps its width instead (`hold_widths()`), and the
  inner walls take what is left. They may miss their minimum by up to 30%, and by more in a place no larger than a square
  line width, as at the mouth of a rib, where the loop then ends a little earlier. The outer wall changes as usual where
  the inner walls would not fit otherwise, or where the space for infill would shrink to a gap. An outer wall that is
  narrower than nominal to leave room for the inner walls keeps its width past wider places in the same way.
- **Inner walls start once.** In a part about as thick as inner walls need, small differences would start and end them
  again and again, with the outer wall wide in between. If both the thinner and the thicker side make up a good share of
  what is within 5% of that thickness, they start at 7% less, but not below the minimum width of all walls
  (`start_inner_walls()`).
- **Closing every gap instead.** With `tango_outer_wall_width` at `adaptive` neither of these two rules applies, and the outer
  wall also widens in a joint of thin parts where that closes a gap smaller than a fifth of a square line width.
- **An outer wall of one width.** An extruder takes a while to follow a change of the flow, which can show on the surface.
  With `fixed` the outer wall is nominal wherever two of them fit side by side, and what they leave goes to the inner
  walls, or to gap infill where those do not fit. That may be thinner than the minimum width here, as with Classic, or
  the slits between the outer walls would stay open. Inner walls run straight past the mouth of a strip too thin for
  them, as they would bend into it otherwise (`without_strips()`). None of the rules above for the outer wall applies.
  Parts too thin for two nominal outer walls get narrower ones or a single line as usual, as they would lose their
  shape otherwise.
- **A loop runs on through a short narrow strip.** Where the strip left for two inner walls is up to 20% narrower than
  their minimum for a short way, as at the base of a rib, they overlap a little there. Otherwise the loop would end before
  it, and the strip would get a small loop of its own.
- **A separate outer wall.** The options for one wall on top or bottom surfaces generate the outer wall on its own and
  the inner ones inside it afterwards. The outer wall is then told how many follow (`later_walls`), so it leaves them
  the same room, or widens as much, as when all are generated together.
- **Precise outer wall.** The distance that `precise_outer_wall` adds between the outer and the first inner wall
  counts as thickness taken. Two outer walls that meet get no such distance, as it would be a gap.
- **Room for infill.** Once all the walls fit and the space between them is wide enough for infill, the walls are
  nominal. Below two lines of solid infill, the walls widen into that space as far as the maximum allows.
- **Pockets.** Room for infill that is cut off from the rest and smaller than `minimum_sparse_infill_area` would get a
  small patch of solid infill, or stay empty. Teeth on a thin rim are an example: the walls close the rim, but the tooth
  is a little too thick. The walls, with the outer one, widen up to the maximum there, if that closes the pocket
  everywhere it is wide enough for infill and the sides that face each other hold at least half of its area. A pocket in
  a corner has sides that wider walls do not close, so it is a small area instead (below). Changing that
  setting therefore generates the walls again.
- **Space left for infill.** Closing the space cuts a part up: where the rim of a spoked wheel closes, each spoke becomes
  an area of its own that is too small for sparse infill. With `tango_fill_narrow_spaces = with_infill` the walls are
  nominal as soon as there is room for one more line between them, which is where Arachne stops widening its walls too.
  Below that no infill line fits, and they widen as usual. Pockets and the strips below `tango_max_gap_fill_width`
  are left to infill as well. The parts that are too thin for all the walls do not change.
- **A slit instead of a gap infill line.** Walls of the maximum width that miss up to 5% of what they should fill keep
  that width and leave the slit, 0.03 mm on each side at most for a 0.4 mm nozzle. A line of gap infill there would need
  much narrower walls beside it.
- **One line.** A part that one line of the maximum width can fill gets a single line along its medial axis. The forks
  of the axis into the corners are left out, so the line stops half its width before the end of the part, where its
  round end reaches it. Where such strokes meet, as in small letters, they are a little wider, and the lines go straight
  through instead of making room for a small loop. `MedialAxis` keeps the axis connected for this, as it otherwise
  breaks where the sides turn from each other. A short thin stretch of a part with walls keeps its walls, if two of the
  minimum width fit. Where the part goes on with a wall on each side, the axis forks around the end of their loop. The
  line is cut back to the fork and led to the middle of that end. The setting for thin walls does not apply.
- **The thinnest part.** A part thinner than `tango_min_feature_size` is not printed. Its default is a third of the
  nozzle, the limit of the classic generator. It can't be less than 20%, where slivers beside the walls would get dabs, nor
  more than the lowest minimum line width, as wider parts would get gap infill instead of a wall. Whether a part is only
  the end of a sharp tip is decided before a high limit cuts its point off. Overhang detection ignores thinner parts of the layer below (`printable_slices()`). A part
  just above the limit gets a line of the minimum width. That line is wider than the part, so its axis is cut back at each
  end until the round end touches the outline. An end that is not at the end of the part, but where a stroke gets too
  thin to print, stays where it is. Neither end moves by more than a quarter of the line, as a very short line would
  otherwise lose the plastic that the part needs. The outline that the walls start from is smaller by the rounded sides
  of a line, and so is `min_feature`. A step beside a wall keeps its depth in that outline, so it has a limit of its
  own, `min_step`. Inside an outer wall that is generated on its own, a strip needs the minimum width to get a line, as
  it does for gap infill.
- **Pins.** A line up to both ends of a part hardly longer than wide would reach past it. Such a part gets a loop of
  narrow walls if two of the minimum width fit, which keeps its shape. If not, a line runs there and back in its middle,
  just long enough for the volume of the part. The less room there is at the ends, the further apart it runs, so on a
  square pin it is a small square and sticks out equally little on all sides. More passes over the same line would not
  work, as the simplification of the exported paths drops them. A short gap between the ends of two loops gets such a
  line too.
- **Sharp tips.** The loop ends up to one and a half spacings after the point where a tip has no room for two walls of
  the minimum width. What is left of the tip gets a line only if it is longer than three spacings, about 1.2 mm with a
  0.4 mm nozzle. A shorter line would be a travel move for a dab of plastic, so the print ends slightly before the
  point. An end wider at its base than two walls of the minimum width is no tip but a stub, which gets its line however
  short it is. The line starts one width from the corner of the centerline, as the round outer wall does not reach
  further. The gaps that inner walls leave in their corners are too thin for a line.
- **Short lines beside a small loop.** Where a neck too thin for two walls joins a small body to the rest of the part, its
  line is short and lies between two loops. It prints together with the loop beside it, which opens there. With a line on
  both sides the loop becomes two walls: one runs out through both necks, the other closes the body. So the necks stay
  filled without a travel move for each line. Close together, as the serifs at the foot of a letter, both lines and
  the short way between them become one line, and the rest of the loop the other. This goes for lines of up to three
  spacings that reach the loop without leaving the part, and up to two for each loop. A loop longer than fifty spacings,
  about 19 mm with a 0.4 mm nozzle, stays closed, as its seam would move to the neck.
- **Two nozzle sizes.** When the inner walls have a larger nozzle, there are thicknesses that the widest outer walls
  cannot fill and that have no room for inner walls yet. There the outer walls leave a strip as wide as one line of the
  inner nozzle, which prints it as gap infill. A narrower strip would stay open. Where that line would be short, as at a
  bend or at the end of a tooth, or where the widest walls leave only a slit, the walls widen instead. Parts a little
  thicker can have either: that line beside nominal outer walls, or inner walls beside narrower ones. Which one depends
  on the rest of the area, so that the line or the walls go on without a break: if more of it is too thin for inner
  walls than has room for them, it is the line. The joint of arms that get such a line would have room for a small loop.
  If one line can fill the joint too, it goes straight through instead.
- **Limits.** They depend on the nozzle, since it decides how narrow or wide a line can print well. A line width set
  outside them stays the nominal width, and those walls then change in one direction only. The minimum also never
  goes below the layer height, as such a line does not hold its shape. What the limits do not let the walls close
  goes to gap infill, under the usual gap infill settings. The defaults are 75% and 160%. A 0.4 mm nozzle
  extrudes unevenly below 0.3 mm, and a higher minimum prints sharp tips wider than the part. A higher maximum risks
  rough overhangs, and a lower one leaves clearly more gap infill. The minimum has to stay a little below half the
  maximum: otherwise there are thicknesses that one count of walls cannot fill and the next one does not fit in.
- **Strips inside the walls.** Once all the walls fit, a strip that they cannot close and that is narrower than
  `tango_max_gap_fill_width` goes to gap infill too, as sparse infill may leave it empty or fill it with a short
  zigzag. At 0 only what is too narrow for any infill line does. The setting is separate from the line width limits, as
  it trades infill density for solid walls. The nozzle that counts is the one that prints gap infill: that of the inner
  walls, or that of the outer wall if it is the only one. Such strips are closed in a hollow part too. One whose line is
  shorter than `filter_out_gap_fill` stays empty.
- **Strips on top and bottom surfaces.** They follow `tango_max_surface_gap_fill_width` instead. Its default of 0
  gives them the pattern of the surface, which is solid anyway and looks the same as the rest of it. The walls are made
  before the surfaces are classified, so an exposed strip is found by comparing it with the slices of the layers above
  and below. A strip that is only partly exposed is split: each part follows its own limit. Exposure without shell
  layers does not count, as such a surface has no pattern. The walls themselves are the same for any value.
- **Lines of gap infill.** They follow the middle of a gap as the lines of thin walls do: straight through the joints,
  without the short forks into the corners, and up to the ends of the gap. `ExPolygon::medial_axis()` does not suit
  them. It drops every line shorter than twice the widest point of the whole gap, so a wide joint would take the arms
  around it along. Only a gap that is itself hardly longer than wide gets no line. Where a gap borders a loop, the line
  goes on up to the round end of that loop.
  Between fixed outer walls the lines may get very thin, and would follow every bulge of the strip in tiny steps.
  Stretches there that are almost straight and shorter than a line width become one piece of their average width
  (`even_out()`). Lines elsewhere keep their steps, as those of a large nozzle would leave more of a neck open.
- **Ends of inner walls.** Where an area gets too narrow for a wall on each side, their loop ends round, in the middle.
  With a sharp end like at a corner it would run on along one of the sides, and leave a wedge beside it that no line can
  fill.
- **Holes.** Where thick bars cross, the walls turn around the corners at their maximum width and may leave a hole in
  the middle. A line of gap infill does not suit it: the hole has no long axis, and `filter_out_gap_fill` drops such
  short lines. The hole gets one loop that follows its shape, as wide as its area needs, which prints as an inner wall.
  The areas of the walls have sharp corners and the printed lines round ones, so the holes are measured with those
  corners open. A hole narrower than a line stays open, as it is not worth the travel move, and a longer one is a strip
  for gap infill. Without gap infill the holes stay open too. So do those between outer walls generated on their own,
  where the inner walls are not known yet.
- **Small areas.** What the walls do not close, and is smaller than `minimum_sparse_infill_area`, prints as solid infill,
  as with every generator. With `tango_small_areas = inner_walls` it gets inner walls up to its middle instead,
  generated like the others, and the short ones are joined (below). That saves short lines, and adds loops. An area too
  narrow for infill counts as small too. A single line shorter than three spacings is left out there, as at a tip. Some
  areas are left to infill: at the top or bottom of the part, where the surface pattern belongs or a bridge has to span
  what is below, on top of sparse infill, which walls would sag into, in a hollow part, and in one with a single wall.
  The walls of the layer below are generated at the same time, so its infill is taken to start where nominal walls end.
- **Regions.** Regions that share their walls, such as a part and a modifier with another infill density, use the
  `minimum_sparse_infill_area` of the one with the densest infill. Walls that end at the border of a modifier would be
  worse than that.

Areas are handled one wall at a time, from the outside in, so each wall is measured against the space that is really
left.

## Shape of inner corners

The walls are offsets with sharp corners, which is what the widths are measured for. `shape_inner_corners()` changes the
finished walls where they turn around an inner corner of the outline, so the shape of the corners has no effect on the
widths or on the count of the walls. With `tango_corner_type` at `sharp` it does nothing. The default is `automatic`.

- **The curve.** All the walls around a corner turn around the same center, so they stay as far apart as on the straight
  stretches. It is the corner of the outline, or the corner of the outer wall's centerline if that wall stays sharp
  (`tango_corner_walls`). An arc is a polygon around the curve and a chamfer the same polygon with two corners. The arc
  has no more corners than the G-code keeps at the `resolution` of the print, since the ones dropped later would be
  dropped unevenly. Neither gets closer to the outline than the wall was, so the part keeps its shape. Outer corners are
  never changed: a curve there would leave gaps between the walls.
- **Finding the corner.** It is at the point of the outline nearest to that of the wall. In a thin part another side may
  be as near, so the corner is then looked for on the side of the outline that the wall belongs to.
- **Corners with infill behind them.** Every wall turns there, side by side with the next, without a change of width and
  with edges long enough for the curve. There is room for one more line behind the innermost wall, at both ends of the
  curve and in its middle. What the innermost wall no longer fills is added to the infill.
- **Corners between thin parts.** The walls there may have other neighbors on each side, so each gets a curve by its own
  distance to the corner. A curve that does not fit the edges beside it becomes smaller. What the wall filled before and
  no wall fills now is a hole. It goes to the infill if it is wide or beside other infill. Otherwise a compact one gets a
  small loop, by the rule for holes above. Where only a line of gap infill could close it, the curves around it become
  smaller in steps of a quarter, up to four times, as such a line would cost more than the curve saves. What is left then
  gets gap infill if it is wide enough for a line.
- **Pieces of an arc.** An arc has as many as the resolution of the G-code asks for, but none shorter than 0.15 mm. The
  outer wall turns so tightly that it gets only two points, which are less than 0.02 mm away from the arc.
- **Gaps under a curve.** A gap at the tip of a sharp corner is cut where a curve takes its place, and becomes infill if
  the curve leaves it there.

`automatic` rounds the corners with infill behind them that is at least `tango_corner_infill_depth` deep, about six
lines by default, and leaves the others sharp:

- With a wide area of infill behind the walls an arc costs nothing. It is faster than a sharp corner at usual speeds and leaves no gaps
  between the walls. At high speed and acceleration with a low jerk another shape can win, but by too little to be worth
  an estimate, which would also make the walls depend on the speed.
- Between thin parts a curve leaves a hole that needs a small loop or gap infill, which takes longer than what the curve
  saves. The same goes for a narrow strip of infill between the walls: where such strips meet, a curve makes the space in
  the middle wide enough for a tiny loop.

It works on the walls of an island once they are complete, so walls that were generated apart, as with one wall on top
surfaces, share their centers too.

## Straightening small steps

Where a wall changes its width at a corner of the area inside, its centerline steps to the side, by a fraction of a line
width with two sharp turns. The printer slows down for both. `straighten_steps()` puts a slant there on the closed inner
walls, from half a line width before the step to half a width behind it. It does the same with a spike, where a wall
leaves its way and comes back within about one line width.

- **Steps of the part stay.** The walls around them have the same step, so a slant would open a hole beside it. Each wall
  further in is moved by the change in width of one more wall. A step longer than those changes add up to is one of the part.
- **The outer wall** takes no part, as it has the shape of the part.
- It runs before walls are joined, as the links between joined walls turn aside on purpose.

## Joining short inner walls

Widening comes first, as it closes a space without any new line. Where it does not reach, loops are left that take
longer to get to than to print. An inner wall shorter than `tango_min_inner_wall_length` that runs along a longer one
becomes part of it: the longer wall turns aside, runs around the short one and goes on where it left. The default is
1000% of the nozzle diameter, 4 mm with a 0.4 mm nozzle, as a wider line fills more in the same length. At 0 every wall
prints on its own.

- **The joint.** Both walls leave out a stretch as long as the two links between them are wide, which is the mean width
  of both walls. So the links take the place of what is left out, and the space filled and the plastic used do not
  change.
- **The place.** The joint is in the middle of the longest straight stretch where both walls touch, away from the
  corners. The longer wall has to be straight over the whole joint, as another one may touch it from its other side. The
  longer wall keeps its starting point. The order of the walls goes by these points, and the seam of an inner wall
  by the outer wall closest to its own, so another point means more travel moves.
- **Which walls.** The shortest wall goes first and joins a longer one only, so the joints never form a circle. A wall
  counts with all that has joined it: once the total is long enough, it stays on its own. Several short loops become one
  path that way.
- **The outer wall** takes no part. A joined wall counts as deep as its outermost piece, which decides when it prints.
- **What stays short.** A loop in a pin or a spike has only the outer wall beside it.

With `tango_short_inner_walls = remove_walls` the short walls are taken out instead, open lines as well as loops, also where no
longer wall is beside them. `PerimeterGenerator` does this before the joining, as it depends on the other layers.

- **The space.** Where infill is behind the removed walls it takes their place, so it still reaches the walls that are
  left. Elsewhere the space stays empty. Filling it would bring back the short lines that the setting is there to avoid.
- **Around holes** the walls stay. The one next to the hole is the shortest there, and without it the outer wall of the
  hole would have nothing beside it.
- **On top and bottom surfaces** they stay too, as the empty space would show.
- The walls that stay are joined as usual.

## Joining walls at a pinch

In a neck that is a little too thin for the inner walls of both sides, or where two bars meet at a corner, two loops or
both sides of one come so close that they would print over each other. `join_pinched_walls()` opens them there and joins
two of the four ends, so that one line runs through the neck. It is the last step, on the finished walls.

- **Which places.** Those where two inner walls are closer than half of their width. The sides of a sharp corner come
  as close, but only towards its point, so it is not such a place.
- **Which ends.** The two that go straight on are joined by a slant through the middle of the neck, if that does not close a part of the
  wall into a loop of its own. The other two stop beside the joined line, where their round ends reach it.
- **The result.** Two loops become one line, which saves a travel move. A single loop opens. A wall that is open already
  is cut in two at the next pinch.
- **What stays.** A pinch stays as it is if a piece shorter than about 7 line widths would be left. So does a stretch
  where both walls run close to each other for more than three widths. The outer wall takes no part.

## Measuring the thickness

`WidthField` cuts the contours of an area into steps of half a spacing and measures the thickness at each sample: the
diameter of the circle that touches the contour there and another side facing it. Sides face each other up to an angle
of 30 degrees, which includes the sharp tips that would otherwise get a short gap infill line. In a wider wedge the
walls turn around the corner and leave no such gap. An area without facing sides takes a plain offset, with the same
result as the classic generator.

A few samples may face only the blunt end of a sharp corner across a small part, as in a part with one curved side.
Their circle does not fit between the sides of that corner, so the thickness they measure is not one that walls can
share. Those samples are treated like the ones beside them, or the pocket would widen on one side only.

A thickness measured at each point alone gives walls that jump at every corner and junction. These rules keep them
calm:

- A sample next to a corner has no thickness of its own. It gets a width between those of its neighbours.
- A stretch shorter than eight spacings takes the wall count of the longer stretch beside it, if its walls stay
  within the limits. This avoids short extra loops.
- A short stretch that seems to have room for infill is the view along another part of the outline, at a bend or a
  T junction, and counts as a corner. Real room for infill does not, however short the stretch is (below).
- A knob at the end of a thin part keeps the walls of that part if there is no real room in it, even where the widest
  walls leave a small hole. A loop of its own would be tiny, and whether the sides of a small knob see each other
  depends on rounding, so equal knobs would get different walls. It is a knob if the outline turns around it within 3.5
  times the thickness that the walls can close. A longer end gets the loop, as wide walls would leave a gap in it.
- Facing sides have the same wall count. Where the rules above make them differ, both take the count of the thickness
  between them, and the lower one up to 2% above the limit, so that noise does not decide. If the walls of only one side
  leave room for a line of gap infill, it depends on the length of that stretch: beside a long one, as at the neck
  between a hole and the corner of two bars, the other side leaves the room too. Otherwise the walls of both widen.
  Short stretches that this leaves are merged as above.
- Widths are averaged over one spacing, so a wall bends to its new position.
- Opposite a junction, or outside a bend, a wall sees along the other part, which looks like room for infill. Between
  two thin parts such a side keeps their width, unless something faces it a little further on. Otherwise the wall would
  bend back to nominal there and open a strip for gap infill.
- Neither rule applies beside real room, where a wider wall closes nothing: it would only take space from the infill,
  and leave corners that need small loops of narrow walls. The room is real where a circle fits that is a quarter wider
  than what the walls can close. That is the largest circle in a T junction of parts that the walls just close. The
  space above a hole in a block is an example: the walls widen in the neck between the hole and the edge, and are
  nominal in the corners on both sides of it. Where outer walls alone fill the neck, room for inner walls is enough to
  make them nominal. Next to a corner no thickness is known, so such a circle also tells where the walls of the neck
  give way to those of the room.
- Where the wall count changes at a corner, the width does too, for the same reason as below. Tapered around the corner,
  the wall would leave the next one too little room to go on.
- So does the width of walls with the same count where a thin part meets a thicker one at a corner. Tapered, the wall of
  the thicker part would get narrow before the joint and leave a wedge beside it.
- Where a thin part joins one with room for infill, its walls keep their width up to the corner, as a smaller one would
  open a gap between them, and are nominal right after it. The corner of the centerline is where the lines of both
  widths cross, and the wall has two junctions there, one for each width. At a corner flatter than 40 degrees that
  crossing is too far away, so the width returns to nominal over one spacing after the thin part, as it does on a
  rounded or straight side.
- At an outer corner that crossing is only half the narrow width away from one of the sides, so the round end of the
  wider line would stick out of the part. The outer wall changes to the narrow width a little before the corner instead,
  where the round end touches both sides. Inner walls keep the change at the corner: their ends only reach into the wall
  around them, which helps to fill the corner.
- Where a thin part leans, one of its sides ends before the other. The walls of that side still run on beyond the corner
  before they turn, by the depth of all the walls, so those facing them stay wide until there or up to their own corner.
- In the joint of thin parts, as where two bars cross, the sides are further apart than in the parts. Straight sides
  there widen to the radius of the largest circle that fits, if that closes the pocket between them and it is not just a
  small bump in the thickness. Corners keep their width, as a wider wall there would close the mouth of the part beside
  it. If the wider walls would split a loop in the narrowest part of a joint, the area keeps the walls it has without
  this rule. The largest circle anywhere in the joint decides whether the pocket is small enough, by up to 0.4 of a
  widest wall, as its sides must all widen or none: one side alone would leave a hole with a small loop in it.
  An outer wall also keeps its width if the walls would leave less than a fifth of a square line width open there, as
  where a rib joins a thin ring: the bulge shows on the surface and the gap does not.
- Around a sharp corner between thin parts, the centerline runs out to a point that the round line does not reach, which
  leaves a small gap before the next wall. Such a corner is cut flat, by two corners 4 um apart in its place. The walls
  on the other side then have more to fill, so only corners with inner walls that have width to spare are tried, and
  those with space left beside them afterwards stay pointed. The outline is generated a second time without those.

The centerline is then an offset of the contour by half the width at each vertex (`variable_offset_inner_ex()`), which
takes a second width for the edge that leaves a corner. The offset has a corner where both edges cross, or a step if the
contour hardly turns there. In turn the widths of a wall are read along each of its edges, from the side of the area
that the edge runs along. Points of an area or a centerline that nearly coincide and spikes without a width are dropped
first, since neither has a side to read: with a wrong width there, the next wall would lean along the whole edge. Where
the two sides of a loop come closer than the minimum width, an opening removes them. What it removes comes back if it is
no longer than one and a half spacings, as in a shallow step, a short neck or the end of a tip. The walls overlap a
little there, but the wall goes around the step like the outline does, where a separate line would be a travel move for
a dab of plastic. Corners keep a high miter limit through the opening, since a rounded tip is material lost. A corner
sharper than that limit is cut short, and only what lies within the area before the opening is kept, as the walls would
grow past the cut otherwise.

Every wall whose width changes, and every single line, then loses the points that move it by less than 0.01 mm. The
simplification of the exported paths cannot do that, as it works on one path at a time and each width is a path of its
own. A curve would otherwise print as many very short moves, and so would the joints of single lines, where the axis
swells and shrinks again within a line's width.
