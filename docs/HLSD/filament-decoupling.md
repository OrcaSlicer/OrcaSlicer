# Decoupling filaments from tools

A project's filament slots are independent of the printer's tool count
([Filament slots](filament-slots.md)), but G-code can only name tools the printer has. On a
toolchanger each plate prints with whichever of the project's filaments it uses, as long as it
uses no more than the printer has nozzles, and decides which tool, and so which nozzle, each of
them prints from.

## Where it applies

`decouples_filaments_from_tools(config)` is true for two or more nozzles without
`single_extruder_multi_material`, except on Bambu printers (by `printer_model`), which assign
filaments to nozzles through `filament_map`. A plate whose filaments all sit on their own tools,
with no assignment set by hand, slices to the same G-code as before.

Once a plate's filaments are numbered to tools, the filament-to-extruder map is the identity
(`non_bbl_identity_filament_extruder_map`): tool *i* is extruder *i*. `normalize_fdm_1`,
`PresetBundle::full_fff_config` and `Print::update_filament_maps_to_config` must agree, or every
`Print::apply` sees a config change.

## Each plate assigns its filaments to tools

- `Print::apply` collects the plate's filaments once (`collect_model_filaments`) and keeps them
  on the plate's `Print` (`FilamentCompaction::used_slots`).
- The assignment is the plate's `filament_map` when its `filament_map_mode` is manual, and
  derived otherwise. Both are plate config saved in the 3mf; `build_filament_compaction` reads
  them before normalization replaces them with the identity.
- `resolve_filament_tools` takes the filaments surest to print first: part filaments,
  per-feature filaments, the wipe tower, layer tool changes, then support; filaments the last
  slice showed never print come last. A pinned filament takes its tool, one numbered within the
  tools keeps its own while free, and the rest take the lowest free tool. A tool below the
  highest taken one holds an unused filament, or a filler column the printer is never told
  about. Used mixed slots are numbered after the physical tools. The model and config are
  renumbered on a copy, so everything downstream of `apply` sees tool numbers.
- A mixed filament's components trace the same paths at a share of the layer height, so they
  must sit on nozzles of one diameter: `validate` refuses a plate that puts them on different
  diameters, and the mixed slot slices at its components' diameter
  (`nozzle_diameter_for_filament`).
- `validate` refuses two used filaments pinned to one tool, and a plate whose part filaments
  alone outnumber the nozzles; it warns when a filament's `required_nozzle_HRC` exceeds its
  tool's `nozzle_type`. After tool ordering, `process` refuses a plate whose commanded tools
  outnumber the nozzles; when they fit but an unprinted filament took a lower number than a
  printed one, the caller (Plater, the CLI) reslices once with the unprinted ones numbered last.

## Project numbers in the interface

G-code is keyed by tool number, the project by filament number. Data read back from G-code goes
through `FilamentCompaction::project_slot_of_tool` before it indexes anything project-shaped, so
the preview legend, statistics, plate filament lists and exported slice info show project
numbers. The slice info's per-plate `filament_maps` is the resolved assignment
(`FilamentCompaction::project_filament_map`).

Plate Settings shows a **Filament nozzles** group: one row per filament the plate uses, with the
tool it prints from. Choosing a tool switches the plate to a manual map holding the resolved
assignment with the change applied (choosing a tool another filament holds swaps them), and
"Reset to automatic" clears the map.
