# Codes on the Preview's sliders

## Purpose

A plate can hold codes that run while it prints: pauses, custom G-code, the printer's custom template and filament changes. They
are placed in the Preview, where the user sees what is printed at that place:

- The **layers slider** places a code before a layer, for instance to pause for an insert or to change the filament at a height.
- The **moves slider** offers the same menu for a place inside a layer: after the move it stands on, for instance to pause once
  the walls are printed and the infill is not.

Both make the same kind of code. They share the menus, the project file and the export, and differ in how a code's place is held
and in what a filament change needs.

## A code and its place

The codes of a plate are the `CustomGCode::Item`s of `Model::plates_custom_gcodes`. An item has a type, the text of a custom
G-code, the filament of a filament change, and the height of its layer's top.

### Before a layer

The height is the whole place. It is not a layer number, so a code stays at its height when the layer height changes. A pause or a
G-code runs before the layer nearest to it, and a filament change counts from the first layer whose top is at or above it.

The menus add one code to a layer, but a layer can hold more: a project can store several at one height, and a new layer height can
bring those of neighboring layers together. The slider keeps them all, in their order. The export runs one pause or G-code and one
filament change before a layer, the last of each.

### Inside a layer

A code that runs inside the layer has a `LayerPosition` too: the length the layer has extruded in XY, and the point where the next
extrusion starts, from the plate's origin. The number of a move or of a G-code line would not do: a slice made with the code has
other lines than the one the user looked at, and a changed setting renumbers them all.

The point tells the place exactly and the length tells which visit of that point is meant. The preview measures the length on
G-code with rounded coordinates, so the two are compared with a tolerance of 0.5 mm and 0.1%. When the point is gone, because
the object or a setting changed, the code runs at its length. When no layer has its height any more, it runs inside the first
layer above it. A code above the top layer does not run and is kept.

The prime tower and custom G-code are not part of the length. They change with the codes themselves, and only the paths that
`GCode::_extrude()` prints are known on both sides.

Both are in the slicer's coordinates. On a belt printer the G-code has other axes, and the preview may show the print upright, so
`GCodeViewer` turns the positions back before it measures (`m_view_to_plate`).

### In the project

The project stores the codes of each plate in `custom_gcode_per_layer.xml`, with the place inside a layer in the attributes
`length`, `x` and `y`. A version that does not know these ignores them and runs the code before the layer.

Old projects can also hold colour changes. They are kept, but the menus do not offer them and the export writes no colour change.

## Pauses and custom G-code

A pause writes the printer's `machine_pause_gcode`, the template its `template_custom_gcode`, and a custom G-code its own text.
Each follows a tag, by which `GCodeProcessor` finds it for the preview and the time estimate. The slices of the objects do not
depend on these codes, so adding one only repeats the G-code export.

**Before a layer,** `ToolOrdering::assign_custom_gcodes()` gives the code to its layer. It runs after the layer change and before
the layer's first tool change, so the filament of the layer below is still loaded.

**Inside a layer,** `GCode::_extrude()` counts the length and cuts a path where a code falls on it. A scarf joint and a contoured
path are not cut, because their slope belongs to the whole path: the code runs before them. The nozzle retracts, the object's
exclusion label closes so that a printer skipping the object still runs the code, and the next extrusion starts with a travel,
since the code may have moved the nozzle. A spiral vase layer with a code inside it prints flat, as one with a filament change does.

## Filament changes

A filament change is not G-code to insert: it replaces the filament the objects print with, up to the next change. The prime tower
is planned before the G-code, so `ToolOrdering` reads the changes when it collects the filaments of each layer, and a new change
repeats the plan of the tower and the export.

This has a meaning only when all the objects of the plate print with one filament. With more, the menus do not offer a change.

**Before a layer,** the change sets the filament of the layer and of those above it, and the tool change that follows is an
ordinary one.

**Inside a layer,** the order of the filaments counts too. A layer that prints with one filament and changes it inside has
`in_layer_extruders`, where a filament can appear twice (A, B, A). The layer prints in one pass, with what belongs to its first
filament, and each code does the next tool change, on the tower when there is one. No infill or object takes the purge on such a
layer, since these need a pass per filament.

A layer that prints with several filaments, support included, is already split into a pass for each, and a change in the middle of
one pass has no defined meaning for the others. There the change counts from the next layer, and the moves slider does not offer it.
That is also so for a prime tower with a filament of its own and for mixed filaments.

When a filament is deleted, its changes are deleted or go to the filament that replaces it, and the others are renumbered.

## Printing by object

A plate printed by object takes no codes at all. Each object has its own layers from the bed up, so a height names a layer in every
object rather than one moment of the print. The sliders drop the codes of such a plate when they load it.

## In the Preview

Both sliders are `IMSlider`s, which hold codes as ticks and draw them with their menus. A tick is a layer on one and a move on the
other.

The plater reads the codes of the plate from the layers slider (`GetTicksValues()`) when a tick changes, puts them in the model and
marks the slice as out of date. The slider therefore holds all the codes. It keeps those inside layers aside and marks
their layers with an outlined label, where a code before a layer has a filled one; a click on it goes to the layer. `GCodeViewer` finds the places of a layer (`libvgcode::code_places()`), shows its codes on the moves slider and hands the
edited ones back before the plater is told.

The sliders know a layer by its print Z, which the G-code tells in a comment (`GCodeProcessorResult::layer_print_zs()`). The height
of an extrusion would not do: with Z contouring or on a belt it differs within a layer.

After a slice the codes are loaded into the sliders again. Codes above the top layer are not loaded, and the next edit removes them
from the plate. So are filament changes when the objects no longer print with one filament.

A G-code file opened on its own has no plate: its ticks come from the tags in the file.

The MCP server places codes before a layer with `plate_set_custom_gcode`, under the same rules ([mcp-tools.md](mcp-tools.md)).
