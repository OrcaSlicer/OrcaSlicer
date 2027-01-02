# Decoupling filaments from tools

A project's filament slots are independent of the printer's tool count
([Filament slots](filament-slots.md)), but G-code can only name tools the printer has. On a
toolchanger each plate prints with whichever of the project's filaments it uses, as long as it
uses no more than the printer has nozzles.

## Where it applies

`decouples_filaments_from_tools` is true for two or more nozzles without
`single_extruder_multi_material`, where `filament_map` does not assign the tools
(`filament_map_assigns_tools`, [Machine topology](machine-topology.md)). It does assign them on a
Bambu printer, which groups the filaments onto its nozzles, on a printer whose lanes pick its tools
(`lane_feeds`), and on one that takes a filament mapping when a print starts; there a filament
number is not a tool number, and nothing is renumbered. `Print::apply` decides with the printer's
report; code that reads only a printer config decides without one.

A plate that fits the tools and has no filament synced to another tool is not renumbered and slices as it would without decoupling: filament
*n* is tool *n*, and `filament_map` only picks each filament's extruder variant. A renumbered plate
prints filament *k* on tool *k*, so its `filament_map` becomes the identity
(`apply_identity_filament_maps`), with any filament past the nozzle count on the master extruder.

## Renumbering

- `Print::apply` collects the plate's filaments once (`collect_model_filaments`) and keeps them
  on the plate's `Print` (`FilamentCompaction::used_slots`).
- A plate whose highest filament is past the nozzle count, or that uses a filament the last sync found
  on a tool (`filament_synced_toolhead`), is numbered onto a copy of the model and config, so
  everything downstream of `apply` sees tool numbers. A synced filament takes its tool, and two used
  ones on the same tool are refused. Of the others, one within the nozzle
  count keeps the tool of its own number if it is free, and the rest take the lowest free tools: on four tools,
  filaments 2 and 5 print from tools 2 and 1. A tool left free below the highest one in use holds
  the settings of an unused filament and is never commanded.
- When more filaments might print than there are tools, the surest come first: part filaments,
  per-feature filaments, the wipe tower, layer tool changes, then support.
- `validate` refuses a plate whose part filaments alone outnumber the nozzles. After tool
  ordering, `process` refuses one whose commanded tools do; when they fit but an unprinted
  filament took a lower number than a printed one, the caller (Plater, the CLI) reslices once
  with the unprinted ones numbered last.
- A mixed filament's components trace the same paths at a share of the layer height, so they must
  print through nozzles of one diameter: `validate` refuses a plate that puts them on different
  diameters, and the mixed slot slices at its components' diameter
  (`nozzle_diameter_for_filament`).

## Project numbers in the interface

G-code is keyed by tool number, the project by filament number. Data read back from G-code goes
through `FilamentCompaction::project_slot_of_tool` before it indexes anything project-shaped, so
the preview legend, statistics, plate filament lists and exported slice info show project
numbers. The other way, `PartPlate::tool_of_filament` names the tool whose limits apply to a project
filament, such as the layer heights the variable layer height editor allows.
