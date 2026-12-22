# Codes inside a layer

## Purpose

The Preview's layers slider places pauses, custom G-code, the custom template and filament changes before a layer. The moves
slider offers the same menu for a place inside a layer: after the move it stands on, for instance to pause once the walls are
printed and the infill is not.

## A place in a layer

A code is a `CustomGCode::Item` of the plate, as the layers slider's codes are. One that runs inside the layer has a
`LayerPosition` too: the length the layer has extruded in XY, and the point where the next extrusion starts, from the plate's
origin. The number of a move or of a G-code line would not do: a slice made with the code has other lines than the one the user
looked at, and a changed setting renumbers them all.

The point tells the place exactly and the length tells which visit of that point is meant. The preview measures the length on
G-code with rounded coordinates, so the two are compared with a tolerance of 0.5 mm and 0.1%. When the point is gone, because
the object or a setting changed, the code runs at its length. When no layer prints at its height, it does not run and is kept.

The prime tower and custom G-code are not part of the length. They change with the codes themselves, and only the paths that
`GCode::_extrude()` prints are known on both sides.

The project stores the place in the attributes `length`, `x` and `y` of `custom_gcode_per_layer.xml`. A version without this
feature ignores them and runs the code before the layer.

## Pauses and custom G-code

`GCode::_extrude()` counts the length and cuts a path where a code falls on it. A scarf joint and a contoured path are not cut,
because their slope belongs to the whole path: the code runs before them. The nozzle retracts, the object's exclusion label
closes so that a printer skipping the object still runs the code, and the next extrusion starts with a travel, since the code may
have moved the nozzle. A spiral vase layer with a code prints flat, as one with a filament change does.

## Filament changes

The prime tower is planned before the G-code, so `ToolOrdering` has to know the order of the filaments. A layer that prints with
one filament and changes it inside has `in_layer_extruders`, where a filament can appear twice (A, B, A). The layer prints in one
pass, with what belongs to its first filament, and each code does the next tool change, on the tower when there is one. No infill
or object takes the purge on such a layer, since these need a pass per filament.

A layer that prints with several filaments is already split into a pass for each, and a change in the middle of one pass has no
defined meaning for the others. There the change counts from the next layer, and the menu does not offer it. That is also so for a
prime tower with a filament of its own and for mixed filaments. A plate printed by object takes no codes at all.

## In the Preview

The layers slider holds all the codes of the plate, because the plater reads them there. It keeps those inside layers aside and
marks their layers. `GCodeViewer` finds the places of a layer (`libvgcode::code_places()`), shows its codes on the moves slider and
hands the edited ones back before the plater is told.
