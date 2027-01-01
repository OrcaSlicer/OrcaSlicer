# Config cardinality

## Purpose and scope

Many vector settings hold one value per extruder, per filament, or per variant
column (see [per-nozzle settings](per-nozzle-settings.md) for the columns). A
config whose arrays disagree with its own counts is easy to produce. A project
saved for another printer, a filament added on the command line, an older 3MF
or a hand-edited preset can all leave one array shorter than the count it
should follow. Slicing code reads these arrays by index, often without a bounds
check, so a short array is a crash or a value read from the wrong slot.

Cardinality gives every vector option one declared answer to "how long should
this be", and sizes every per-N option to that length before the slice reads
it. The code is in `PrintConfigCardinality.{hpp,cpp}`. The config-mutating
entry points are `DynamicPrintConfig` methods declared in `PrintConfig.hpp`.

## Cardinalities

| Cardinality              | Length                                   | Count source                       |
|--------------------------|------------------------------------------|------------------------------------|
| `PerExtruder`            | extruder count                           | `nozzle_diameter`                  |
| `PerFilament`            | filament count                           | `filament_diameter`                |
| `PerExtruderVariant`     | printer variant columns                  | `printer_extruder_variant`         |
| `PerExtruderVariantDual` | printer variant columns x 2              | `printer_extruder_variant`         |
| `PerFilamentVariant`     | filament variant columns                 | `filament_extruder_variant`        |
| `PerProcessVariant`      | process variant columns                  | `print_extruder_variant`           |
| `Custom`                 | not sized by `enforce_cardinality()`     |                                    |
| `Scalar`                 | not sized (scalar options)               |                                    |

A few `PerFilamentVariant` options (pressure advance and the volumetric speed limits) can also hold a value per
nozzle diameter, so a loaded filament's array can be longer than its variant columns. They are brought to one value
per column before `enforce_cardinality()` runs, which would otherwise cut them to their first values (see
[filament values by nozzle diameter](filament-values-by-nozzle.md)).

`PerExtruderVariantDual` is the `machine_max_*` limits, which store a normal and
a silent-mode value per column.

`Custom` is a vector option that is not one value per N, or whose length must
not follow a count: matrices such as `flush_volumes_matrix`, geometry such as
`printable_area`, plugin and preset bookkeeping lists, and the IDEX mode lists,
which hold one entry per mode. `enforce_cardinality()` never touches a `Custom`
option. A few have their own sizers, described below.

`axis_counts()` reads the counts from the config. An absent or empty count
source counts as 1. Each variant count is floored at its base count (extruders
for the printer and process columns, filaments for the filament columns). On a
single-extruder printer the variant expansion does not run, so the variant lists
keep their loaded length, and the floor keeps a stale one-entry list from
shrinking per-variant options below one value per extruder or filament.

The count sources are vector options with a cardinality of their own
(`printer_extruder_variant` is in `printer_options_with_variant_1`, for
example), so `enforce_cardinality()` can extend a variant list to its floored
count.

## Classification

`build_cardinality_map()` in `PrintConfigCardinality.cpp` builds the map
`cardinality_of()` reads. Most keys come from sets other subsystems already
keep, referenced so they cannot drift: the per-extruder printer options, the
four variant sets, and the vector options of `Preset::filament_options()`. A
filament option counts as `PerFilament` only when it is not a variant option,
not in `filament_dev_options` and not in `custom_keys`. That last exclusion is
how `compatible_prints` and `compatible_printers` end up `Custom`.

Three lists in the same file cover the options those sets miss:
`per_extruder_extra_keys`, `per_filament_extra_keys` (for example
`filament_colour`, `filament_map` and the mixed-filament slot arrays) and
`custom_keys`. A key in no set is `Scalar`.

A key in two sets should resolve to the same cardinality. A debug-build assert
checks this. Release builds compile it out, so there the first set
`build_cardinality_map()` adds wins.

The group at the end of `custom_keys` lists options that are really per-N but
are left `Custom` so that their current behavior holds. Most are per extruder
or per filament (`filament_self_index`, `filament_nozzle_map`,
`nozzle_volume_type`, `physical_extruder_map`, ...). `machine_min_extruding_rate`
and `machine_min_travel_rate` are siblings of the per-variant `machine_max_*`
limits.

## The resize rule

`resize_to_cardinality()` brings one option to its expected length:

- A longer array loses its tail.
- A shorter array is extended with its own first value. `get_at()` already
  returns the first value for an index past the end, so code that read the
  short array through `get_at()` sees the same values after the resize. A
  `PerExtruderVariantDual` option is padded the same way, so a new column's
  silent-mode value is column 0's normal-mode value.
- An empty array is filled with the first value of its default in
  `FullPrintConfig`. An empty array whose default is also empty stays empty,
  because for options such as `extruder_printable_area` an empty array means
  "not set".
- `Custom` and `Scalar` options are left alone.

`enforce_cardinality()` applies the rule to every option in the config.

## Where sizing runs

### Loading a preset or project

Loading pads every variant option to its column count, and `set_num_extruders()`
rebuilds the printer's columns from its extruder count (both in
[per-nozzle settings](per-nozzle-settings.md)). `set_num_extruders()` resizes
the keys in `extruder_option_keys()` and the `machine_max_*` limits, each to its
cardinality's length through `get_parameter_size()`. `PerExtruder` options
outside `extruder_option_keys()`, such as `extruder_printable_area`, are not
resized there.

`Preset::normalize()` runs on loaded presets and on the config of a 3MF or
G-code file loaded in the app. The command-line slicer does not call it. When
`single_extruder_multi_material` is present and off, it calls
`set_num_extruders()` with the `nozzle_diameter` count. When the config holds
`filament_diameter`, `enforce_per_filament_cardinality()` sizes the plain
`PerFilament` options to the filament count. `filament_settings_id`, which is
not in `FullPrintConfig`, is sized to the same count with empty strings. The
extra `PerFilament` keys and the filament variant options are not sized at
load.

The filament slot count itself belongs to `PresetBundle` (see
[filament slots](filament-slots.md)). Cardinality follows `filament_diameter`
and does not add or remove slots.

### Print::apply

`Print::apply()` runs these steps in order. Before the first, it also sets any
`filament_map` entry outside 1 to the extruder count to 1 and logs an error.
That repairs a value, not a length.

1. `size_empty_expansion_inputs()` gives a length to the empty options the
   variant expansion reads through `get_at()`. The variant id and name columns
   (`printer_extruder_*`, `print_extruder_*`, `filament_extruder_variant`) get
   one entry. `extruder_type`, `nozzle_volume_type` and `extruder_variant_list`
   get one per extruder. The printer and process variant options get their
   expected length. Only empty options that exist are touched, and one whose
   default is empty stays empty. The filament variant options are left to the
   filament expansion, which fills an empty one itself. `filament_self_index` is
   not sized either. When it is empty the variant lookups use the variant
   list's own order, which a default fill would replace with every column
   belonging to the first filament.
2. `size_flush_volumes_matrix()` gives the flush volumes the shape their readers
   assume (see below). When it changes anything it logs "The flush volumes did
   not match the printer's nozzles and the project's filaments; resized:" and
   the keys.
3. On a printer with more than one extruder, or extruders of different types,
   the printer and process variant expansion runs. `m_ori_full_print_config` is
   then snapshotted.
4. The filament variant expansion runs when it is needed (more than one
   extruder, different extruder types, a filament with several variants, or a
   saved dynamic nozzle grouping). On IMEX printers (`is_imex`)
   `physical_extruder_map` is derived here as well, one entry per extruder.
5. `enforce_cardinality()` sizes every per-N option. All counts are final at
   this point.

`Print::update_filament_maps_to_config()` and
`Print::update_to_config_by_nozzle_group_result()` rebuild `m_full_print_config`
from the snapshot, so each calls `enforce_cardinality()` again after its own
filament expansion. The snapshot itself is not enforced. Code that reads
`m_ori_full_print_config` directly, and code that reads any `Custom` option,
must bound its own reads. `Print::get_filament_unprintable_flow()` does this
for `filament_self_index`.

### Other places that change lengths

When an out-of-range read turns up, the length may come from one of these
instead:

- `extend_default_config_length()` and `pad_printer_variant_vectors()` in
  `Preset.cpp` (load-time variant padding)
- `set_num_extruders()` and `extend_extruder_variant()` in `PrintConfig.cpp`
- `PresetBundle::set_num_filaments()` and
  `PresetBundle::update_multi_material_filament_presets()`
- `resize_mixed_filament_metadata()` and `set_filament_dev_options()` in
  `PrintConfig.cpp`
- the flush volume block in `CLI::run()`

## Flush volumes

The flush volumes have a shape no single cardinality describes, so they are
`Custom` and have their own functions. `flush_volumes_matrix` holds one
filaments x filaments block per extruder, `flush_multiplier` one value per
extruder, and `flush_volumes_vector` two values per filament (its purge when it
is unloaded and when it is loaded). "Nozzle" in these functions means an
extruder, the `nozzle_diameter` count, not the sub-nozzles of
`extruder_nozzle_count`.

`resize_flush_volumes_matrix()` brings all three to a filament and extruder
count. It keeps the pairs the old matrix had, and fills a new pair from
`flush_volumes_vector` (out of filament i plus into filament j, 0 on the
diagonal). New `flush_multiplier` entries are 1. It has three callers:

- `PresetBundle::update_multi_material_filament_presets()`, which runs whenever
  the app updates the filament presets. When a filament is deleted it passes
  that filament's index, so the pairs after it move up.
- `CLI::run()`, when more than one filament is loaded.
- `size_flush_volumes_matrix()` in `Print::apply()`. It repairs a
  multi-filament config whose matrix or multiplier has the wrong size, and a
  single-filament config only when its matrix has fewer values than there are
  extruders. A single-filament command-line slice therefore keeps the 16-value
  schema default.

`flush_multiplier_fast` is not sized.

## Adding a vector option

A new vector option must be classified, or the completeness test in
`tests/libslic3r/test_printconfigcardinality.cpp` fails and names the key.

Make it per-N only when it holds one value per extruder, filament or variant
column, and repeating the first value is a sensible value for a new one.
Otherwise make it `Custom`.

- If it belongs in one of the borrowed sets, add it there. Each of those sets
  has other effects: the variant sets put it through the variant expansion and
  the load-time padding, `Preset::filament_options()` makes it a filament preset
  setting, and `extruder_option_keys()` decides what is resized when the
  extruder count changes in the app.
- Otherwise add it to `per_extruder_extra_keys`, `per_filament_extra_keys` or
  `custom_keys`. The completeness test keeps its own copy of the two extra
  lists (`landmines_ext`, `landmines_fil`) and of the filament options that are
  not per filament (`not_per_filament`), so update those too.

## Promoting a Custom option

Moving one of the per-N options at the end of `custom_keys` to its real
cardinality changes behavior for every config that sets it.

- Move the key to its extra list and to the test's copy of that list.
- Check that repeating the first value is right for it. It is not for
  `filament_self_index` (see step 1 above) or for `physical_extruder_map`, which
  `Print::apply()` derives.
- Find the code that sizes it today and make the two agree: for example
  `size_empty_expansion_inputs()` for `nozzle_volume_type` and
  `extruder_variant_list`, or `Print::update_filament_maps_to_config()`, which
  pads `filament_volume_map` with Standard.
- An extra key is not sized at load, only at `Print::apply()`.
- `[ProfileCardinalityGate]` starts checking the key's length in the BBL,
  Snapmaker, Prusa, Creality and Voron profiles. Run it with
  `ORCA_CORPUS_VENDORS` set to the other vendors that use the key.
- Diff `[ProfileCorpus]` output from before and after the change with
  `ORCA_CORPUS_VENDORS` set to the vendors that use the key.

## Verification

- `tests/libslic3r/test_printconfigcardinality.cpp` (`[Cardinality]`) covers the
  classification, the completeness check, the resize rule, the load-time sizing
  and the flush volume sizing.
- `tests/fff_print/test_cardinality.cpp` (`[Cardinality]`) slices configs with
  short and empty arrays through `Print::apply()`.
- `[ProfileCardinalityGate]` fails when a shipped profile sets a per-N option to
  a length that contradicts its counts (`cardinality_contradictions()`). An
  option still at its schema default does not count. It installs every printer
  of BBL, Snapmaker, Prusa, Creality and Voron and resolves each one's full
  config with the built-in default process and the filament the bundle selects
  for it, the filament copied into as many slots as the printer has extruders
  and into one more. Other filament and process profiles, and other vendors,
  are not checked: some vendors write per-extruder lists whose length does not
  match their nozzle count. It runs with the libslic3r unit tests, which a pull
  request that changes only profiles does not run, so a bad length in such a
  change first fails the build of the main branch after the merge, or the
  nightly build. On a profile pull request, `scripts/orca_profile_tool.py check` judges the length of
  each per-variant list a printer, process or filament writes, for every vendor.
- Two hidden tests support larger changes. `[ProfileCorpus]` writes every
  resolved config to a file (`ORCA_CORPUS_OUT`, a temporary file when unset)
  for diffing two builds, and `[ProfileCardinalityInvariant]` checks every
  resolved config after `enforce_cardinality()`. Both resolve BBL, Snapmaker,
  Prusa, Creality and Voron unless `ORCA_CORPUS_VENDORS` lists others.
  `ORCA_CORPUS_VENDORS` also chooses the gate's vendors.
