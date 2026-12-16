# Machine model

Printers differ in what they can do and in how their firmware spells commands. OrcaSlicer describes both
through a `Machine` (what the printer is and does) and a `FirmwareDialect` (how its firmware writes each
command). Shared slicing and export code asks these two instead of asking which vendor made the printer,
so a change for one family of printers cannot reach code the others run.

## The machine

`Machine` (`src/libslic3r/Machine.hpp`) holds the printer's family, `MachineFamily::Generic` or
`MachineFamily::Bambu`.

In libslic3r, model sniffing remains in three predicates (`is_XL_printer`, `is_mk4_mmu3_printer` and
`is_elegoo_printer_model`), the Elegoo model table in `ElegooGCodeProcessorHelper.cpp`, and the "Bambu Lab"
prefix in `Machine::resolve`'s fallback.

### Which family a printer is

`Machine::resolve(config)` is the only rule:

1. The printer option `machine_family` (`auto`, `generic`, `bambu`) decides when a profile sets it. The
   Bambu Lab profiles set `bambu` on the root every Bambu Lab machine preset inherits.
2. `auto`, the default, is what every config from before the option holds (a config is laid over the
   defaults, so a missing key cannot be seen). It falls back to the printer model: a `printer_model`
   starting with "Bambu Lab" is a Bambu printer; anything else, an empty or missing model included, is
   generic.

Every place that needs the family resolves it from the printer config it already has:

| Where | Config |
|---|---|
| Slicing in the GUI | the config the print was applied with |
| Slicing from the CLI | the plate's print config |
| The GUI's own questions (plate icons, bed types, settings pages) | the edited printer preset (`PresetBundle::machine()`) |
| Calibration | the calibration print's config |
| 3MF export | the edited printer preset |
| Opening a G-code file | the file's own config; a file without one is read as generic |

A `Print` and each `GCodeProcessor` hold their own `Machine`, so slicing one printer never changes how
another print in the same process is written or read.

`machine_family` is not shown in the settings tabs. Create Printer resets it to `auto` on a printer made
from a template, so a copy of a Bambu Lab template is not a Bambu printer. When a loaded config is compared
with its preset, a difference in `machine_family` is ignored only when the loaded value is `auto`.

### What a machine does

Shared code asks a trait, never the family. Each family's traits are one row of `machine_traits()`, so a
new family is one row; a trait becomes a printer option of its own only once a second family needs it.

| Trait | Means |
|---|---|
| `groups_filaments_onto_nozzles` | Which nozzle prints a filament comes from `filament_map` and the slicer's nozzle grouping |
| `selects_hotend_by_nozzle_group` | The hotend placeholders hold a nozzle id under a dynamic nozzle map |
| `always_runs_timelapse_gcode` | The timelapse path runs even when `time_lapse_gcode` is empty |
| `has_first_layer_scanner` | A first-layer scanner that `scan_first_layer` switches on |
| `has_spaghetti_detector` | A spaghetti detector, switched on at the start and off at the end |
| `always_has_multiple_bed_types` | Several bed plate types without `support_multi_bed_types`; `has_multiple_bed_types(config)` adds the option |
| `has_left_and_right_nozzles` | Two nozzles named left and right rather than numbered tools |
| `always_uses_type1_wipe_tower` | Material changes use the Type 1 wipe tower whatever `wipe_tower_type` says |
| `always_labels_objects` | Objects are labelled for skipping whatever `exclude_object` says |
| `starts_first_filament_after_machine_start` | After the machine start G-code the slicer runs the first filament's start G-code, marks it, sets its pressure advance and waits for its first-layer nozzle temperature |

`Machine::is_bambu()` remains for the few questions that are policy rather than capability, and for the
network and device code, which choose their stack by vendor.

### Filament assignment

`Machine::filament_assignment()` returns a `FilamentAssignment`, which answers which extruder, and so which
nozzle diameter, prints a filament: the `filament_map` entry on a machine that groups filaments onto nozzles,
extruder n for filament n elsewhere. It covers the per-filament nozzle lookup only; the extruder index of
`get_extruder_index`, the bed exclusion lookup and `GCode::get_extruder_id` keep their own inputs.

## The firmware dialect

`FirmwareDialect` (`src/libslic3r/GCode/FirmwareDialect.hpp`) spells the commands the G-code writer and the
export emit: pressure advance, power-loss recovery, acceleration, jerk, junction deviation, input shaping,
machine limits, nozzle temperature, the part cooling fan, firmware retraction, the E reset, tool changes,
the start and end of the file, progress, and object labels. It spells the wipe tower writers' commands too:
the planner flush and the dwell, the speed override, pressure advance off, the extruder motor current and the
Type 1 tower's acceleration. It also answers questions the writer needs
before it writes, such as whether a firmware resets E or takes travel acceleration apart.

- The base class spells the generic form. A firmware whose commands differ has its own class (Marlin
  legacy and Marlin 2 under a shared Marlin base, Klipper, RepRapFirmware, Repetier, Teacup, Mach3 and
  Machinekit under a shared base, RepRapSprinter, Sailfish, MakerWare, no extrusion). Flavors with nothing of their own use
  the base.
- `firmware_dialect(flavor)` returns one shared instance per flavor. Dialects hold no state, so the cooling
  buffer, the fan mover and the G-code processor use them from their own threads with only a flavor.
- `firmware_dialect(flavor, machine)` adds the machine family: for a Bambu printer it returns a dialect
  (`src/libslic3r/GCode/BambuDialect.cpp`) that overrides only Bambu's own commands (`M900 … L1000 M10`
  pressure advance, `M1003`, the Z and E jerk, `M1020` tool changes, `M624`/`M625` object labels) and
  passes every other command to the dialect of whichever flavor the printer sets. Shared code never names
  it. Callers that hold only a flavor never see these overrides.
- The writer keeps everything that is not spelling: the values it last wrote, machine limit clamps, the
  decision whether a line is written at all, the optional comments and the newline. A dialect command
  returns the command only, so the Bambu dialect can extend a flavor's line.

Both wipe tower writers take the flavor-only dialect: no tower command has a Bambu form, and the Bambu dialect
forwards none of them. Where the two towers differ, each keeps its own form because aligning them changes the
G-code: the Type 1 tower's acceleration (`set_tower_acceleration`) writes `M204 S` on Klipper without
accel_to_decel and sets Repetier's travel acceleration with the printing one. The G-code processor and fan
mover read commands by flavor.

## Tool changes

Both tool-change paths, the wipe tower (`WipeTowerIntegration::append_tcr`) and `GCode::set_extruder`, give
`change_filament_gcode` the same placeholders. `GCode::set_tool_change_placeholders` sets them from a
`ToolChangePlaceholderValues`, which holds only the values whose source differs between the paths (positions,
temperatures, the flush volume, the layer and the tool-change count); the placeholders only one path offers
(`wipe_tower_*`, `nozzle_temperature*`) stay in that path. `tests/fff_print/test_tool_change_placeholders.cpp`
pins the values of the keys the paths share, the tower path's `wipe_tower_*` and the `nozzle_temperature*` keys
under a tower interface temperature override, on selected tool changes of each tower type and of a print without
a tower, for a generic and a Bambu machine.

### Purge towers

A `PurgeTower` (`src/libslic3r/GCode/PurgeTower.hpp`) stands for one of the two tower designs, Type 1 and
Type 2, and `purge_tower(WipeTowerType)` returns it. `Print::purge_tower()` picks the one the print is built
with (a Bambu machine always prints Type 1), and `GCode::purge_tower()` reads it from the print being
exported, or answers Type 2 when there is none. A tower does two things for its callers.

- It builds itself: `build(print, data, fake)` plans the tool changes of the print's tool ordering and
  generates the tower into the print's `WipeTowerData` and `FakeWipeTower`. `Print::_make_wipe_tower` keeps
  the steps both designs share, the tool ordering and the virtual support layers the tower layers need, and
  the check that the finished footprint is printable.
- It answers what its design means for the surrounding code: whether the tool ordering primes every
  filament (`primes_every_extruder`), whether the priming towers are printed before the first layer
  (`primes_at_print_start`), whether the print ends with a final purge (`has_final_purge`), whether the rib
  offset is applied before the tower is rotated (`offsets_ribs_before_rotating`) and whether a cone wall
  prints a stabilization cone (`supports_cone_wall`). The tool ordering, the G-code export, the clearance
  check and the tower outline ask these instead of comparing the type. Whether the tower purges the flush
  volume of the filament pair rather than the prime volume is decided by the Type 2 build alone; a Type 1
  tower always purges the prime volume and hands the flush volume to the tool change.

The type is still named where the design itself differs: the tool-change bodies of
`WipeTowerIntegration`, which emit each tower's own G-code, the footprint estimate in
`WipeTowerEstimate.cpp` and its callers (`Print.cpp`, `PartPlate.cpp`, `3DScene.cpp` and the profile
validator), which size a tower before it exists, and the prime tower settings in the GUI, which show the
options of the chosen type. The tool ordering in `ToolOrdering.cpp` also names it when it picks the
flush volumes to order by: a Type 1 tool change flushes them, and a single extruder multi-material
printer flushes them at each change whether or not its tower purges them, so this is not the tower's
question. `tests/fff_print/test_wipe_tower.cpp` pins what the answers change for both designs: the
filament the print starts on, the final purge, the purge volume, the tool order that follows the flush
volumes, the cone outline and the rib offset clearance.

## Export stages

`GCode::_do_export` writes a file in six stages, called in this order:

1. `export_prepare` sets up the writer, the tool ordering and the start-up placeholders, and expands the
   IDEX/IQEX mode script. It writes nothing.
2. `export_header` writes `file_start_gcode`, the header block, the config block at the top of the file or
   the thumbnails, the belt printer header and the extrusion widths.
3. `export_start_sequence` writes from `EXECUTABLE_BLOCK_START` through the start G-code, the first
   filament's start G-code and pressure advance when the machine's `starts_first_filament_after_machine_start`
   trait is set, to the first tool and its priming.
4. `export_layers` opens the spaghetti detector and prints the layers, object by object or all objects
   together, or prints the pressure-advance line calibration in their place.
5. `export_end_sequence` writes the end G-code, closes the spaghetti detector and ends with
   `EXECUTABLE_BLOCK_END`.
6. `export_footer` writes the config block at the bottom of the file and the print statistics.

`GCode::ExportState` holds what more than one stage reads: the tool ordering, the first filament, whether
the print has a wipe tower, the instance order with its two iterators, the machine answers taken at the
start and the values computed for the later blocks. Its iterators point into its own instance order, so it
can be neither copied nor moved. A value only one stage reads stays local to that stage.

Where each block lands depends on the machine and on a few settings. A Bambu machine reads the config block
from the top of the file, where it takes the place of the thumbnails, and gets its print time in the header;
other machines read the config block and the statistics from the bottom. `gcode_skip_config_block` leaves the
config block out, and a `BTT_TFT` thumbnail leaves out the header block. `tests/fff_print/test_export_layout.cpp`
pins these positions for every combination, and the start sequence and spaghetti detector commands a Bambu
machine gets.

### Output envelope

`output_envelope(machine)` answers where each block of the file goes, so the stages ask it instead of
testing for a Bambu machine. `writes_estimated_time_in_header` puts the print time placeholder in the
header, `writes_config_block_before_gcode` puts the config block after the header rather than after
`EXECUTABLE_BLOCK_END`, and `writes_summary_after_config_block` writes the filament and cost summary after
the config block. The thumbnails are written when the config block is not written before the G-code.
`layer_z_comment_format` gives the comment that carries a layer's Z. The defaults are the standard layout;
the Bambu envelope overrides all four. Like the purge tower, an envelope has no state, so
`output_envelope` returns one shared instance per layout.

### Print-flow hooks

Equipment a machine has asks for G-code at fixed points of the print flow, through a `PrintFlowHook`:
`before_layers` after the start sequence, `before_second_layer` once the first layer is done, and
`after_layers` after the fan-off lines. Each returns nothing by default. `PrintFlowHooks(machine)` registers
the first-layer scanner hook when the machine has a first-layer scanner and the spaghetti detector hook when
it has a spaghetti detector, and each point concatenates the registered hooks' output in that order. A
default-constructed `PrintFlowHooks` has no hooks. `GCode` builds its hooks from the print's machine when
the export is prepared, and writes a point only when its result is not empty, so a machine without the
equipment gets no extra writes.

The second-layer point runs between a retract and an unretract, which `GCode` adds around a non-empty
result, so a hook returns only its commands. The scanner hook returns the scan commands when
`scan_first_layer` is on; the detector hook opens and closes the detector, unconditionally, because the
close line also tells the printer the last layer is done. Timelapse snapshots stay in `process_layer`: they
depend on the layer being printed and on the nozzle position, which a hook does not see.

## Checking a change

A change to either part must leave every other printer's output alone. `OrcaSlicer_profile_validator -s`
slices every shipped printer preset, and `scripts/gcode_fingerprint.py` compares the G-code of two such runs
and lists the presets whose G-code changed. `tests/fff_print/test_firmware_dialect.cpp` pins each
dialect command for every flavor and for a Bambu machine, including flavors and commands no shipped preset
reaches.
