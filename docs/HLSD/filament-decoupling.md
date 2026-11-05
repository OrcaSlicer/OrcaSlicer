# Decoupling filaments from tools

A project's filament slots are independent of the printer's tool count
([Filament slots](filament-slots.md)), but G-code can only name tools the printer has. On a
toolchanger each plate prints with whichever of the project's filaments it uses, as long as it
uses no more than the printer has nozzles.

## Where it applies

`decouples_filaments_from_tools(config)` is true for two or more nozzles without
`single_extruder_multi_material`, except on Bambu printers (by `printer_model`), which assign
filaments to nozzles through `filament_map`. A plate that fits the tools slices to the same
G-code as before; a hand-set `filament_map` is ignored.

The filament-to-extruder map is the identity (`non_bbl_identity_filament_extruder_map`):
filament *i* prints on extruder *i*, and a filament past the nozzle count on the master extruder
until the plate is renumbered. `normalize_fdm_1`, `PresetBundle::full_fff_config` and
`Print::update_filament_maps_to_config` must agree, or every `Print::apply` sees a config change.

## Renumbering

- `Print::apply` collects the plate's filaments once (`collect_model_filaments`) and keeps them
  on the plate's `Print` (`FilamentCompaction::used_slots`).
- A plate whose highest filament is past the nozzle count is renumbered densely onto a copy of
  the model and config, so everything downstream of `apply` is dense. Filaments are numbered by
  how sure it is that they print: part filaments, per-feature filaments, the wipe tower, layer
  tool changes, then support.
- `validate` refuses a plate whose part filaments alone outnumber the nozzles. After tool
  ordering, `process` refuses one whose commanded tools do; when they fit but an unprinted
  filament took a lower number than a printed one, the caller (Plater, the CLI) reslices once
  with the unprinted ones numbered last.

## Project numbers in the interface

G-code is keyed by tool number, the project by filament number. Data read back from G-code goes
through `FilamentCompaction::project_slot_of_tool` before it indexes anything project-shaped, so
the preview legend, statistics, plate filament lists and exported slice info show project
numbers.
