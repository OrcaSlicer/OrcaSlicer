# Support matched to the model filament

## Purpose and scope

On a multi-color model, support that touches a surface in another color leaves
marks of that color on it. The support filaments cannot avoid this: one support
or support interface filament serves the whole object, and left on Default the
support prints with whichever filament is active, or takes the purge of a
filament change when *Flush into objects' support* is on.

*Match model filament at contact* (`support_match_model_filament`, a
`PrintObjectConfig` key in the *Filament for Supports* group) prints the support
that touches the model with the filament of the surface it touches. It is off by
default, and a print that leaves it off is not changed by it.

What is matched:

- The support interface and the raft interface, as a whole: every interface
  layer, above the model and below it, and the support ironing on it.
- The support base where it meets the model without an interface. Organic tree
  supports carry most of a curved model on bare tips, and any support does so
  with the interface layers set to zero. The base is matched over as many layers
  as the interface setting of that side asks for, and at least over the one
  layer next to the model.

The rest of the support keeps the support filaments.

## Where it runs

`match_support_to_model()` (`Support/SupportModelMatch.cpp`) runs at the end of
`PrintObject::generate_support_material()`, on the finished toolpaths of
whichever generator made them. Normal, tree and organic supports therefore
behave alike and need no knowledge of it.

The matched extrusions stay inside `SupportLayer::support_fills`, in one
`MatchedSupport` collection per filament: an `ExtrusionEntityCollection` that
also names its filament. Everything that reads the support as geometry (skirt
and brim hulls, print extents, the conflict checker, path simplification, the
slice cache) sees an ordinary child collection and needs no change. Only the
code that decides which filament prints what tells it apart:

- `ToolOrdering::collect_extruders()` adds the filament of each `MatchedSupport`
  to the layer and keeps it out of the roles that the support filaments are
  planned for (`SupportLayer::support_fills_role()`).
- `GCode::process_layer()` hands each `MatchedSupport` to the pass of its
  filament (`ObjectByExtruder::matched_support`), and `extrude_support()` skips
  them when it prints the rest.
- `WipingExtrusions::mark_wiping_extrusions()` does not count them as purge
  volume, and they print after the wiping extrusions of their pass. Purged
  material never touches the model this way.
- The farthest-point timelapse attributes their points to their filament.

The slice cache stores the filament with the collection (`matched_filament`),
so that loading a cached slice restores it.

## Which filament a piece gets

For each support layer, the object layers that face it are collected: those
that start at or above its top, and those that end at or below its bottom,
within a reach. They are stacked nearest first, and each layer takes the area
that no nearer layer covers, so every point is assigned to the surface the
support actually meets there.

An object layer contributes its region slices, by filament. A region that
prints all its features with one filament, which includes every painted region,
contributes its whole slice. Otherwise its fill surfaces are split by type the
way `region_filament()` assigns the infill (top, bottom, internal solid, sparse)
and what remains of the slice counts as the outer wall. A mixed-color slot
counts as its largest component, since tool ordering picks the component of a
layer later.

The reach differs for the two kinds of support:

- Interface paths look as far as an interface stack can be from its model: the
  interface layer count plus one, times the largest support layer height, plus
  the contact Z distance. A layer of interface with any model in reach is
  matched completely; a stretch outside every area, such as the margin around
  an overhang, goes to the nearest area.
- Base paths look only as far as a layer can be from the model and still be
  among the layers next to it: the contact Z distance plus the height of the
  support layers that would fit in between. Only the stretches under or over
  the model area are matched, with half an extrusion width of tolerance. A
  generator that leaves a smaller gap than the contact Z distance, as organic
  supports do where they stand on the model, is matched a layer or two deeper.

Paths are split where they cross the border between two areas. A piece shorter
than the extrusion is wide joins its longer neighbor, so a sliver never causes a
tool change of its own. An entity the model does not touch is left exactly as
generated; of one it touches in part, the rest stays in place as plain paths.

## Cost and limits

- Matching can add tool changes: a support layer next to the model needs the
  filament of that surface even if the layer prints nothing else with it.
- Only the object's own layers are considered. Support of one object below
  another object is not matched to that other object.
- The filaments used are filaments of the model, so the lists of used filaments
  that are predicted from the configuration stay valid.
- An inner wall with a filament of its own is not told apart from the outer
  wall.

## Invalidation

The option itself, and everything that already regenerates the supports,
invalidates `posSupportMaterial`. Because the matching reads the region
filaments and the fill surfaces, `PrintObject::invalidate_step()` also
invalidates the supports with `posPerimeters` and `posPrepareInfill` while the
option is on.
