# Filament values by nozzle diameter — High Level Design

## Purpose

Pressure advance and the volumetric speed limits depend on the nozzle diameter as much as on the filament. A filament
setting holds one value per extruder variant (Direct Drive Standard, Direct Drive High Flow, ...), so a filament
compatible with printers of several nozzle sizes needed a preset per nozzle, or a chain of
`{if nozzle_diameter[...] == ...}` in its start G-code. These settings can hold a value per extruder variant and nozzle
diameter instead, so one preset serves every nozzle of a printer, a printer with nozzles of different sizes included:

| Setting | Between listed diameters |
| --- | --- |
| `pressure_advance` | interpolated |
| `adaptive_pressure_advance` | nearest |
| `adaptive_pressure_advance_model` | nearest |
| `adaptive_pressure_advance_overhangs` | nearest |
| `adaptive_pressure_advance_bridges` | interpolated, 0 is off |
| `filament_max_volumetric_speed` | interpolated, 0 is off |
| `filament_max_external_volumetric_speed` | interpolated, 0 is off |

`filament_nozzle_value_keys()` lists them; "the settings" below are these. `enable_pressure_advance` is not one of them:
it stays a value per variant, as whether a filament uses pressure advance does not change with the nozzle.

## The value

`filament_nozzle_variant` lists a filament's nozzle diameters, the way `filament_extruder_variant` lists its extruder
variants, and is shared by them. The settings then hold one value per variant and diameter, variant first:

```json
"filament_extruder_variant": ["Direct Drive Standard", "Direct Drive High Flow"],
"filament_nozzle_variant": ["0.25", "0.4", "0.6", "0.8"],
"pressure_advance": [
    "0.09", "0.02", "0.015", "0.01",
    "0.1", "0.025", "0.02", "0.012"
],
"filament_max_volumetric_speed": [
    "4", "12", "18", "22",
    "6", "20", "28", "35"
]
```

The default list is a single 0: no diameters, one value per variant for every nozzle, as before the list existed. A
list holding a 0 has no diameters. A setting that does not change with the nozzle may keep one value per variant while
another has one per diameter, as a pressure advance table beside one max volumetric speed. The settings keep their
types, so their text forms and every other program that reads them are unchanged while a filament lists no diameters.

A nozzle gets the value of its diameter. Between listed diameters a number is a PCHIP interpolation, as adaptive
pressure advance interpolates its model, and outside them the value of the nearest. An on/off setting and the adaptive
pressure advance model have no value in between, so they always come from the nearest diameter, the smaller of two as
near, and a model is used with the switch set beside it.

A 0 turns the speed limits and the bridge pressure advance off, so it is not a point of the curve: a nozzle nearest to a
diameter with a 0 has the setting off, and the others are interpolated without it. Interpolated with it, a nozzle
halfway between no limit and 12 mm³/s would get a limit of about 6 mm³/s.

The keys and the helpers that read and edit them are in `src/libslic3r/FilamentNozzleValues.*`.

## Presets

The width of the settings in a preset is the variant count times the diameter count. Loading a preset writes a
setting with one value per variant at every diameter (`expand_nozzle_values()`), then pads or cuts it to that width
(`extend_default_config_length()`), like the other variant settings to the variant count, so a loaded config always
holds the full width.

A child preset that writes the settings without a list of its own writes them for its parent's diameters, so it takes
the parent's list first (`inherit_nozzle_variant()`). A preset is merged over its parent, and a project's filament over
its preset, at one list of diameters: the child's, and the project's if the user changed it, or else the
preset's. Both sides' values are read at that list first (`relayout_nozzle_values()`), and then merged variant by
variant, each with its values at every diameter.

A user preset or project saved before its filament listed diameters holds one value per variant. A value the user
changed applies at every diameter the filament lists now, and one they did not change follows the preset. A user
preset that changes one of the settings is saved with its diameters, so its values stay at them when its parent
lists others later.

Comparing a filament with its parent or its saved version reads the other one's values at the filament's own diameters
first (`fit_nozzle_values()`), so a setting counts as changed only where a value differs, not because the two list
different diameters. The preset file, its cloud copy, a project's `different_settings_to_system`, the marks in the
filament tab and the unsaved changes and compare dialogs all use it. A setting the user left alone is therefore not
saved and keeps following the parent.

## Projects

A project joins its filaments' values one filament after the other. `filament_nozzle_variant` is one of
`filament_dev_options`, the filament options whose value count differs per filament: the project records each
filament's count in `filament_dev_value_count`, and `FilamentDevValueSplitter` splits the list back. The settings are
split by each filament's variants times its diameters. A project saved before the list existed has none, and one
value per variant.

## Slicing

Before the variant code picks each filament's variant, `collapse_nozzle_values()` replaces each variant's values with
its value at the diameter of the nozzle it prints with, and the lists with 0. This happens wherever the variants are
resolved: `Print::apply()`, the filament map write-back after pre-slicing (`Print::update_filament_maps_to_config()`),
the dynamic nozzle map (`Print::update_to_config_by_nozzle_group_result()`), and `PresetBundle::full_config()` with
its extruders applied. The nozzle is the one chosen for the filament in the multi nozzle diameter mode
(`filament_diameter_map`, as for its line widths), else the extruder of the filament's use of that variant, or else of
the filament in `filament_map`. It comes before `enforce_cardinality()` sizes every setting to its count, which would
cut the longer lists (see [config cardinality](config-cardinality.md)).

The CLI fills a project's filament slots before any plate is sliced, one value per variant. It sets each filament's
values per diameter aside first (`split_nozzle_values()`) and joins them again after that (`join_nozzle_values()`), so
`Print::apply()` resolves them at the nozzles the filaments are assigned to, as it does for the app, and an exported
project keeps them.

From there on the config holds one value per variant, so everything downstream reads the settings as before: the speed
limits, cooling, the wipe tower, the pressure advance commands, adaptive pressure advance and placeholders such as
`{pressure_advance[0]}` in custom G-code. A printer whose extruders have different diameters gives each filament the
value of its own nozzle, and a filament the filament grouping moves to another nozzle is resolved again. The G-code's
config block leaves the list out, so the G-code is unchanged.

A setting whose values do not add up to the lists, as a calibration print writes one value for every variant and
nozzle, is left as it is and read the same at every index.

## Calibration

A calibration print that forces one of the settings writes its value to every variant and diameter
(`set_nozzle_values()`), and the calibration wizard saves a max volumetric speed result that way. Readers of a
filament preset that need its value for a printer (the calibration speed limits) read it at the printer's nozzle
diameter with `nozzle_value()`.

## Editing

The filament tab shows a nozzle diameter row under the variant switch, on the Filament page: the filament's diameters,
or "All nozzles" without any, and buttons to add and remove one. The fields of the settings show and edit the value at
the selected diameter, and the adaptive pressure advance lines show while it is on at that diameter.
`TabFilament::variant_values()` gives the tab's variant code the values per variant and the one shown, so
`switch_excluder()` points the fields at index `variant × diameters + selected`, and the modified and system marks,
Revert and the copy to other variants work on those indices as on any variant value. A saved or system preset can list
other diameters than the edited one, so Revert reads its values at the edited diameters (`relayout_nozzle_values()` in
the two option groups' `m_get_initial_config` and `m_get_sys_config`). Transferring changes to another preset sets
each value at its own diameter there (`transfer_nozzle_values()`), which that preset lists too from then on.

The add button offers the diameters of the selected printer's profiles, its own and those of the other presets of its
`printer_model`, and a custom one typed into a dialog. Adding the first diameter also adds the edited printer's, and
both take each variant's value; a later diameter takes the value the variant gives it. Removing a diameter keeps the
values at the others, and removing the last leaves its values for every nozzle.

The row and the fields carry the nozzle diameter icon (`nozzle_diameter.svg`, set by `Line::per_nozzle_diameter`).
It takes the place of the per-extruder icon, which marks the other variant settings: the left margin holds one icon,
and the settings are per variant too.

## Profiles

`scripts/orca_profile_tool.py` sizes the settings (`FILAMENT_NOZZLE_VALUE_KEYS`) by the composed preset's diameters
(`_variant_stride()`) in `check` and `fix-variant`, and accepts one value per variant as well.

## Tests

- `tests/libslic3r/test_filament_nozzle_values.cpp`: interpolation, reading and editing a filament's values,
  inheritance and the collapse of a project's filaments.
- `tests/libslic3r/test_preset_bundle_loading.cpp`: the values through preset inheritance and a project split.
- `tests/fff_print/test_multifilament.cpp`: the pressure advance commands, static and adaptive, and the placeholders of
  a filament at several nozzle diameters, and of filaments on a two-extruder printer with a 0.4 mm Standard and a
  0.6 mm High Flow nozzle.
- `tests/cli/test_cli_nozzle_diameter_values.sh`: a filament loaded by the CLI on two nozzle diameters.
