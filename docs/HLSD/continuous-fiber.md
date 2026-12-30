# Continuous fiber

Some printers have a second head that lays an endless fiber wrapped in plastic. OrcaSlicer prints it as loops
inside the plastic walls ("fiber perimeters") and as infill ("fiber infill"). The mode is a [slicing extension](slicing-extensions.md) and exists only on
printers whose profile selects it. The FibreSeeker 3 is the one supported printer.

## What the head demands

- The fiber touches down behind the nozzle. The nozzle has to run ahead of the wanted path and swing around the
  touchdown point at corners.
- The blade sits upstream of the nozzle. After a cut the head still holds a piece of fiber that nothing can feed. It has
  to be laid along the rest of the path, so the cut comes long before the end of a strand.
- After a cut the next strand first needs enough fiber to bring its end back to the nozzle.

A strand therefore has a minimum length and a minimum corner radius, and has to be planned as a whole. It cannot be made
from finished extrusion moves.

## Parts

| Part | File | Task |
|---|---|---|
| `ContinuousFiberExtension` | `ContinuousFiber.*` | Hooks and settings common to printers with such a head |
| `FibreSeekExtension` | `ContinuousFiber.*` | Tools, dialect and final check of the FibreSeeker 3 |
| `plan_fiber_perimeters()` | `FiberPerimeters.*` | Loops inside an area, without those that cannot be laid |
| `plan_fiber_infill()` | `FiberInfill.*` | Lines, grids and spirals inside the fiber perimeters or walls |
| `emit_fiber_strand()` | `GCode/FiberStrandEmitter.*` | Moves of one strand |
| `fibreseek_transform_gcode()` | `GCode/FibreSeekGCode.*` | Tool changes, fans and comments the printer expects |
| `check_fiber_gcode()` | `GCode/FiberGCodeCheck.*` | Rules R1 to R13 on the finished file |

Loops that lie side by side are joined into one strand with a single cut. Strands start at another place on each layer.

Loops and spirals are kept in `LayerRegion::fiber_strands`, strands with two loose ends in `LayerRegion::fiber_lines`. Their area is taken out of the infill. Loops that do not fit are left to
the infill, so the part stays closed. The layers of the top and bottom shells contain no fiber.

## Safety

The check reads only the finished G-code. It works out where the fiber ends up and knows nothing about how the strands were
planned, so that an error in the planner or the emitter does not hide itself. An export that breaks a rule writes no file.
`scripts/fibre_check.py` holds the same rules for use on any file. Keep the two in step.

With the option "Smooth fiber curves" the nozzle does not swing at each joint of a curve. The emitter marks such a strand with a
comment, and the check then follows the fiber like a rope behind the nozzle. The rules for all other strands stay the same.

Plastic that is assigned to the fiber tool is refused, and so is continuous fiber on a printer without the extension.

## Filament sync

`FibreSeekPrinterAgent` reads the loaded spools and the list of materials from the printer and writes neither. The first slot is
always the composite head and the second the plastic head, so the sync has no mapping to ask for.

## Preview

The strands have their own line type, `erFiberPerimeter`. `GCodeProcessor` reads the U (fiber) and V (plastic) feeds between
`M1001 L` and `M1002`, which also works for files of the vendor's slicer. The length of the fiber is shown in the legend.

## Another printer

Derive from `ContinuousFiberExtension` with the tool numbers of the printer, write `finish_gcode()` for its dialect, and check the
finished file there.
