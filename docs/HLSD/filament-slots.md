# Filament slots and per-N array sizing

## Why it exists

A print carries settings that come one per *something*: one value per extruder
(`nozzle_diameter`, `retraction_length`), one per filament (`filament_diameter`,
`filament_colour`), one per extruder-variant slot (`machine_max_*`), one per
filament slot of the project (`filament_map`, `filament_is_mixed`). Every consumer
indexes those arrays by an extruder or filament id, and a value read past the end of
an array is a crash somewhere far from the code that left it short: multi-material
segmentation sized its state from `filament_colour` while the painting carried ids up
to `filament_diameter.size()`, the wipe tower and the brim read `filament_colour` by
the id the grouping handed them, the CLI's flush-volume rebuild read the project's
colours at the project's length after it had loaded more filaments.

The counts used to be derived in four places from four arrays, and the arrays were
sized in as many places by hand. This design gives each count one owner and each
array one sizing path, so a short array cannot reach a consumer, and a new per-N
option is sized everywhere once it is classified.

## The two layers

The slicer sees a flat `DynamicPrintConfig`; the GUI and the CLI assemble it from a
printer, a process and one filament preset per slot plus the project's own per-slot
arrays. The two layers size arrays at different times and from different counts, so
each has its own rule.

| Layer | Count owner | Sizing path | When it runs |
|---|---|---|---|
| Config (libslic3r) | `axis_counts()` reads extruders from `nozzle_diameter`, filaments from `filament_diameter`, variants from the variant lists | `DynamicPrintConfig::enforce_cardinality()` | `Preset::normalize` at load (plain per-filament options), `Print::apply` for the slice, the CLI after its filament merge |
| Bundle (`PresetBundle`) | `num_filament_slots()` is the length of `filament_presets` | `set_num_filaments`, `insert_filament_slot`, `update_num_filaments` | Whenever a slot is added, inserted or removed |

The bundle produces `filament_diameter` with one entry per slot when it assembles the
full config, so the config layer's filament count is the bundle's slot count by
construction. The config layer still enforces at `Print::apply`, because projects and
presets written by other tools, and the CLI's own merge, reach it without the bundle.

## Config layer: one declared cardinality per option

`PrintConfigCardinality` classifies every vector option into one `ConfigCardinality`:
`PerExtruder`, `PerFilament`, the three variant classes and their dual form, `Scalar`
(owner-sized or fixed-shape vectors the sizer leaves alone) and `Custom` (vectors that
are not per-N: matrices, geometry, bookkeeping lists). The classification is built from
the option sets the other subsystems already own (`printer_extruder_options`,
`Preset::filament_options()`, the variant sets), plus two lists of the bundle's own:
the per-filament project keys that are not filament-preset fields and the explicit
`Custom` list.

`enforce_cardinality()` resizes every per-N option to `expected_size(cardinality,
counts)`: a short array is extended by repeating its first value (the option's default
when it is empty), a long one is cut to the count. `Scalar` and `Custom` options are
never touched.

Classification is complete by construction: the `[Cardinality]` test walks every
vector option in `print_config_def` and fails on one that is neither per-N nor listed
as `Custom`. Porting a feature that adds a per-filament or per-extruder vector option
therefore means adding it to the right set once; it is then sized at load, at apply
and in the CLI without any further code.

## Bundle layer: the slot list and its arrays

A project has `num_filament_slots()` filament slots. `filament_presets` names the
preset of each slot, and every array named in `PresetBundle::filament_slot_keys()`
holds exactly one value per slot:

- `filament_colour`, `filament_colour_type`, `filament_multi_colour`
- `filament_map`, `filament_nozzle_map`, `filament_volume_map`
- `filament_is_mixed`, `filament_mixed_components`, `filament_mixed_sublayer_ratios`,
  `filament_mixed_gradient`, `filament_mixed_gradient_range`,
  `filament_mixed_gradient_curve`, `filament_mixed_gradient_per_part`

plus the AMS colour list `ams_multi_color_filment`, which is not a config option.
Every config key in the list is `PerFilament` in the cardinality classification, and a
test holds the two lists to that.
Physical filaments come first; mixed-colour slots, which are virtual and have no
nozzle of their own, sit at the tail. `num_physical_filaments()` is the slot count
minus the mixed flags, and `filament_slots_consistent()` states the invariant for
tests and debugging.

Three operations change the slot count. Growth goes through one private resize,
`resize_filament_slot_arrays`, that walks `filament_slot_keys()` and seeds every new
entry; removal walks the same list and erases one entry from each array. The project
loader pads the seven mixed-colour arrays of an older project (`filament_is_mixed` and
the six `filament_mixed_*`) with
`resize_mixed_filament_metadata` before the selections size the rest.

- `set_num_filaments(n, colour)` grows or shrinks at the raw tail. It is the right
  call for a mixed slot (which belongs at the tail) and for plain growth without a
  mixed tail.
- `insert_filament_slot(pos, colour)` adds one physical slot at `pos`, copying the
  preset of the slot before it, and returns the old-to-new index of every slot it
  pushed up. The sidebar inserts ahead of the mixed tail with it and re-points the
  model from the answer with `remap_model_filament_slots`.
- `update_num_filaments(idx)` removes one slot and remaps the mixed components that
  referenced the slots behind it.

A slot added without a colour takes the next colour of the fixed palette, which lives
in the bundle (`next_filament_colour()`) so the GUI, the project load and the tests
draw from one sequence. Which slots are new is decided by the colour array's length,
not by the preset list: a bundle that has not been given its selections yet runs the
preset list ahead of the arrays, and its default colours must survive.

### Slot count and nozzle count

A project filament slot represents a material selection. The number of slots is
independent of the printer's nozzle count: a printer may run fewer materials
than it has nozzles when a tool is unused, or more materials than it has nozzles
when several materials feed the same path.

The sidebar lets the user add and remove slots. An FFF project retains at least
one slot. Changing the printer's extruder count does not add or remove slots,
and saved filament selections are restored at their saved length.
Mixed-filament slots are virtual slots in the same list.

The filament list and its per-slot settings, such as colours and filament maps,
must remain aligned as slots are added or removed. Purge volumes have a
filament-by-filament matrix for each nozzle, so their layout depends on both
the slot count and the nozzle count.

## The flush matrix

`flush_volumes_matrix` is `Custom`: one block of `filaments²` cells per nozzle, so no
single count sizes it. `resize_flush_volumes_matrix` (PrintConfig.cpp) brings it to a
filament and nozzle count while keeping the cells of the pairs and nozzles the old
layout shares with the new one; a new cell is the sum of the pair's per-filament flush
volumes. `update_multi_material_filament_presets()` and the CLI both use it, so a project's authored pairs
survive whichever way it is opened, except where the CLI rebuilds the matrix from the colours (below).

## CLI

The CLI builds its config from the project and the loaded presets itself, without a
bundle. After its filament merge it calls `enforce_cardinality()`, so the flush-volume
code, the filament grouping and every other consumer that runs before `Print::apply`
see arrays of the loaded filament count, and it resizes a project's flush matrix with
the shared helper. The filament count comes from `filament_diameter`, which a loaded
filament preset may leave out, so a short or missing diameter list first grows to the
filament count, the missing values following the first filament (the default when none
has one). The mixed-slot arrays are padded with their defaults first, so a mix in the
first slot is not replicated, and their loaded length still feeds the "mixed slot
without a filament" check. A second `enforce_cardinality()` runs after the defaults
merge, because an option no preset or project defined arrives there as a single value
and the exported project must hold every array at its full length whichever way it was
assembled. Before the first pass a palette shorter than the filaments is padded with
white, a short `filament_multi_colour` from each slot's own colour and a short
`filament_colour_type` with a single colour, as the bundle seeds a new slot, so the
cardinality does not copy the first filament's values onto the others. A palette that
was short also has the flush matrix rebuilt from the padded colours, as do
`--filament-colour`, the colours of a coloured OBJ, a missing matrix and a changed
extruder count or nozzle volume type; otherwise the project's matrix is resized,
keeping its pairs.

## Tool addressing

On a non-Bambu printer without `single_extruder_multi_material`, a filament
slot is addressed as the physical tool of the same number:
`GCodeWriter::toolchange()` writes `T<slot>`, and `ToolOrdering` maps filament
`i` to extruder `i`. A used slot past the configured tool count can therefore
name a tool the machine does not have.

On a multi-tool printer of this kind, deleting or merging a physical slot before
another physical slot asks for confirmation: later slot numbers, and therefore
their tool numbers, will shift. Cancel leaves the slots unchanged.

`Print::validate()` adds a non-blocking warning for that case. It uses
`Print::extruders()`, so the wipe-tower filament is included, and adds plate
tool changes that match `ToolOrdering`'s mode, sequence and index conditions.
A change stored above the final printed layer is not filtered at validation
time and can still warn.
Mixed slots are expanded to their physical components first, so a virtual slot
does not warn on its own. The GUI shows the warning through the existing
validation notification, and the command-line slicer logs it; both continue
slicing.

Single-extruder multi-material (MMU) printers and Bambu Lab printers are exempt.

On a Bambu Lab printer, G-code addresses a filament and a nozzle with
`M1020 S<filament> H<nozzle>`. Filament grouping assigns filaments to available
nozzles and falls back to the master tool when no better nozzle match exists. A
single-extruder multi-material printer feeds every filament through its shared
nozzle.

Published 3MF material import has its own capacity and placeholder rules; slot
count independence does not change those rules.

## Tests

- `[Cardinality]` (`tests/libslic3r/test_printconfigcardinality.cpp`): the
  classification is complete, `enforce_cardinality` extends and cuts to the declared
  length, `Preset::normalize` sizes the plain per-filament options, the shipped profile
  corpus satisfies the invariant.
- `[FilamentSlots]` (`tests/libslic3r/test_filament_slots.cpp`): every slot array
  follows the preset list through growth, shrink, insert and delete; an insert ahead of
  the mixed tail reports the move; new slots draw from the
  palette; a bundle without selections keeps its default colour; the flush matrix
  resize keeps the pairs and nozzles the old layout had.
- `[FilamentMixer]` and `[Published]` (`tests/libslic3r/test_preset_bundle_loading.cpp`):
  the mixed-slot and published-3MF flows on top of the same operations.
- `cli_short_palette` (`tests/cli/test_cli_short_palette.sh`): a two-filament project
  carrying one colour and a three-filament matrix slices on the CLI and exports one
  colour per filament with the matrix rebuilt from them; a one-filament project given two
  filaments slices with two and a matrix rebuilt from both colours; a short colour pack
  and colour type list take the slot's own colour and a single colour.
