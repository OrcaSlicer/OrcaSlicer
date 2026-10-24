# Toolchanger filament mapping

How OrcaSlicer works with a printer that assigns filaments to tools itself: a Snapmaker U1, a
WonderMaker ZR Ultra S, or any Klipper printer with a filament changer (AFC, Happy Hare,
openACE). The project may hold more filaments than the printer has nozzles; a plate is sliced
in logical tool space; a sync says which toolhead holds each filament, and the slot each one
prints from is delivered with the job; the printer's loaded filaments are read, shown and (where the firmware allows)
written back.

## What the printer reports, and where it is kept

Everything the printer can report is read at sync time and cached, never configured by hand:

| Fact | Read from | Cached in |
|---|---|---|
| its physical slots (extruders, lanes, gates), each with a name, its unit, its position in the unit, the extruder it feeds and the virtual tool it currently maps to | the vendor agent (`SnapmakerPrinterAgent`, `WonderMakerPrinterAgent`, `MoonrakerPrinterAgent`) | the filament inventory (`FilamentInventory::slots`), one record per printer preset in the app config |
| which Klipper changer it runs (`afc`, `happy_hare`) | Moonraker's `lane_data` namespace, or Happy Hare's MMU status | the printer preset, hidden option `device_changer` |
| how many `T<n>` commands it registers | `/printer/gcode/help` | the printer preset, hidden option `device_tool_count` |

AFC owns the filament configuration, the `T<n>` commands and the print start of any Klipper
printer it is installed on, so every Moonraker-based agent reads `lane_data` before its vendor's
own slots. While AFC is active, slot writes, the map and the start go through AFC; a printer
without it keeps its vendor's behaviour.

The two hidden options are develop-mode entries written by `seed_printer_from_report` as a
modification of the edited preset, which the user saves or discards like any other change.
A sync that reports no changer clears `device_changer`: the printer answered, and its answer
is that the changer is gone, so the next slice and send use the vendor's own protocol again.
A tool count of 0 means the probe failed, and the cached count stays. Caching them in the
profile is what lets slicing run offline against the last known printer; the send path
re-reads the printer and re-validates before starting. The inventory record is keyed by the
preset's name and is deleted with the preset, so a preset created later under the same name
starts from what the printer reports.

A Moonraker lane's topology is read from the `lane_data` record, whose fields were defined
together with the AFC developers: `lane` (the index, which is the lane's virtual tool), `unit`,
an optional `unit_name` read as the unit's label only, `slot`, and `extruder` or
`extruder_index`. When every lane names its unit and slot the record is used as is; older AFC
`lane_data` carries just the extruder index, so its `AFC_stepper <lane>` status objects are
queried once, joined by lane name, and only fill what the record left out. Whole numbers may be
written as strings. Two lanes that claim the same unit and slot are both kept, since the printer
addresses each by name, and the pair is logged. Units are grouped
by id and titled by name, so renaming a unit neither splits nor merges its lanes. Happy Hare's
gates, the U1's extruders and the stock ZR's boxes are the identity. The topology rides the
same hops as the filament data (agent tray → device tray → inventory slot) and is published for
empty slots too, since an empty slot still has a place.

## The protocol is the delivery format

`filament_mapping_protocol` is the vendor's declaration of how the map reaches the printer:
`none`, `snapmaker` (`extruder_map_table` in the start script) or `wondermaker` (`box_modify`
variables). A reported changer overrides it for delivery (`effective_map_delivery`): AFC takes
`RESET_AFC_MAPPING` and `SET_MAP LANE=… MAP=T<n>`, Happy Hare `MMU_TTG_MAP`. openACE reports
AFC's `lane_data`, so the sync records it as AFC; the send checks the printer's Klipper objects
for `openace` (`print_time_map_delivery`) and then passes one `OPENACE_MAP="[[sliced,virtual],…]"`
parameter on the SD start instead. The vendor's value is never rewritten, so a ZR Ultra S
running openACE keeps its own prelude (the timelapse and leveling lines its screen offers) and
hands only the map to openACE. Print-start options belong to the
vendor adapter (`device_print_spec`), not to the protocol, and are offered only when the vendor's
own start sends them: a U1 whose map goes through AFC offers none.

Through a printer agent, the print dialog picks each filament's slot from the same grouped grid
as the sync dialog. The agent receives the map, keyed by the g-code's tool numbers, through
`send_filament_mapping` and sends it ahead of its own print start.

## Which toolhead a filament is sliced for

The printer owns the wiring from slots to toolheads, so Orca learns a filament's toolhead from a
sync and has no setting to choose one. `filament_synced_toolhead` is a project setting with the
1-based toolhead of the slot each filament was matched to, 0 for none. Every sync mode writes it
(`PresetBundle::sync_ams_list`): an overwrite takes the toolhead of the slot each filament came
from, which is not its number when an empty slot was skipped. Of several slots holding the same
filament the sync prefers the toolhead the filament already has. The setting follows filaments that
are added, deleted or merged, and is cleared when another printer preset is selected.

It is separate from `filament_map`, which on a toolchanger without a mapping only picks each
filament's extruder variant.

## How the plate is sliced

The settings say whether the printer takes a mapping (`takes_filament_mapping`): several
toolheads, no `single_extruder_multi_material`, no `lane_feeds`, and either the `snapmaker`
protocol or a reported changer. The answer feeds the rule in
[Machine topology](machine-topology.md) that decides whether `filament_map` assigns the tools, so
the engine has one path for these printers and for a report from a connected one.

A T number is then the project's filament number, as the U1's metadata view and
`extruder_map_table` expect, and `filament_map` names the toolhead whose settings it prints with:

- Without a changer each toolhead holds one filament. A filament prints from its synced toolhead;
  one without keeps the toolhead of its own number, or takes a free one
  (`FilamentCompaction::extruder_of_tool`). The result is written as a manual `filament_map`. No
  filament is purged for sharing a toolhead, and two used filaments on one toolhead are refused.
- With a changer the synced toolheads are the plan once every used filament has one. Until then the
  automatic grouping decides. Filaments sharing a toolhead are purged there.

A plate set to the manual map mode keeps its own map in both cases.

Two sizes are kept apart. The T namespace (`filament_namespace_size`) is the T numbers the printer
accepts: the probed count when a sync measured it, else 32 for the U1's table, else
`MAXIMUM_EXTRUDER_NUMBER`. The capacity (`filament_capacity`) is how many filaments one plate may
print: the namespace where a changer feeds the toolheads, else one per toolhead. A plate is
renumbered only when it uses a filament past the namespace. A five-filament plate is refused on a
U1 without a changer although its table has 32 entries.

Two cases stay outside this rule:

- **`lane_feeds` lists the lanes.** Filament n prints from lane n and its toolhead, as described in
  Machine topology. Where Orca sends the printer a map, a synced filament prints from its synced
  toolhead instead, and may be numbered past the last lane (`planned_lane_toolheads`).
- **The `wondermaker` protocol.** The stock firmware only permutes T0 to T(n-1), so its T numbers are
  the toolheads. The plate is renumbered onto them, as described in
  [Decoupling filaments from tools](filament-decoupling.md), and the map is applied at the start.

Once the plate is sliced, the send dialog and the delivered map narrow the plate's filaments
to the ones the G-code prints, and the map is expressed in the renumbered tool numbers. A stock
ZR (namespace 4) prints any plate of up to four filaments whatever their numbers, and a
35-filament project prints on a U1 plate by plate.

## The dialogs

One panel, `SlotGridPanel`, draws the printer's slots where the printer has them: a titled box
per changer unit with its slots in slot order, a "Direct" row for slots without a unit, and on
a multi-extruder printer with a changer (MEMM) a row of extruder tiles that fades the slots on
other extruders. A tile shows the slot's current virtual tool, its material and, on MEMM, its
extruder; an empty slot is grey with a diagonal line. Everything shown to the user is
1-indexed.

- **Printer Material Settings** is the grid with a pencil per editable slot. The edit dialog
  writes back through the agent where the firmware takes writes (AFC's
  `SET_COLOR`/`SET_MATERIAL`, Happy Hare's `MMU_GATE_MAP`, the U1's own API).
- **Synchronize Filament Information** picks project filaments from the grid. The sync that
  opens it stores what the printer just reported, so a changer's first sync already offers its
  lanes and caches the changer into the preset.
- **Print mapping** picks each plate filament's slot from the grid: a popup on a
  single-extruder changer or the U1, a modal with the extruder row on MEMM, where two filaments
  landing on the same extruder are marked because the printer will swap and purge between them.

The three modes are derived, not configured: SEMM is one nozzle with a changer, ME several
nozzles without one, MEMM several nozzles with one.

## Flushing volumes

`flush_volumes_matrix` keeps one block per toolhead. The sidebar shows the flushing button where
filament is swapped through a nozzle: a reported changer counts, as `lane_feeds` and
single-extruder multi-material do. With a changer and no `lane_feeds` the dialog has one table per
toolhead listing every filament; with `lane_feeds` it lists the filaments that share a toolhead.

## Send-time checks

A send never moves a filament to another toolhead: the slice used that toolhead's nozzle and
flushing. The automatic match and the slot pickers offer only slots of the toolhead the plate is
sliced for (`Print::planned_toolheads`, `slot_feeds_planned_toolhead`), so without a changer there
is one. When none of them holds the filament, the dialog asks for a sync and a new slice.

The device dialog re-reads the printer when it opens, and the print dialog when it sends, refusing
a slot whose filament or toolhead has changed since it was picked. Before a print starts, the plate is
re-validated against the fresh namespace, and the send is refused when the changer the printer
reports now differs from the one the plate was sliced with, or when the start script could not
be rendered (an AFC lane without a name). A printer that takes a map never auto-starts a print
whose map did not reach it.
