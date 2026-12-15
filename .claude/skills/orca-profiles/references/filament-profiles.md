# Filament profiles and OrcaFilamentLibrary

`OrcaFilamentLibrary` is the filament-only bundle the loader reads **first**, so any vendor's filament may
inherit a library preset by name. It is the only cross-bundle parent: vendor-to-vendor inheritance
always fails.

## Where a filament goes

| Contribution | Location |
| --- | --- |
| Generic material for all printers | `OrcaFilamentLibrary/filament/Generic <mat> @System.json` |
| A brand's product, all printers | `OrcaFilamentLibrary/filament/<Brand>/` |
| A brand's tune for one printer vendor | `OrcaFilamentLibrary/filament/<Brand>/<PrinterVendor>/` (recommended); `<PrinterVendor>/filament/<Brand>/` also works |
| A printer vendor's tune of a generic, or its own product | `<PrinterVendor>/filament/` |

Both locations in the third row are supported: `OrcaFilamentLibrary/filament/<Brand>/<PrinterVendor>/<Name>.json`
(the shape the wiki shows) and `<PrinterVendor>/filament/<Brand>/`. The library path is the one a
filament brand should contribute to: `OrcaFilamentLibrary/filament/<Brand>/` is the brand's own folder,
while a printer vendor's folder belongs to that printer vendor.

Library layout: `filament/base/fdm_filament_*.json` material roots, root-level
`Generic <mat> @System.json` generics, and one subfolder per brand, which may nest printer-specific
tunes one level deeper. Adding a brand means adding a folder here; the folder name is a directory label
only, and `filament_vendor` inside the JSON is the real vendor string.

## The three-part shape

```jsonc
// OrcaFilamentLibrary/filament/Polymaker/Fiberon PA6-CF @base.json — the product root: identity + material values
{ "type": "filament", "name": "Fiberon PA6-CF @base", "from": "system",
  "instantiation": "false", "inherits": "fdm_filament_pa",
  "filament_id": "OFkOviHk",                 // minted here by generate-id; every child inherits it
  "filament_vendor": ["Polymaker"], "filament_type": ["PA6-CF"], /* … */ }

// OrcaFilamentLibrary/filament/Polymaker/Fiberon PA6-CF @System.json — the selectable all-printer shim, 7 keys
{ "type": "filament", "name": "Fiberon PA6-CF @System", "from": "system",
  "instantiation": "true", "inherits": "Fiberon PA6-CF @base",
  "setting_id": "…", "compatible_printers": [] }

// BBL/filament/Polymaker/Fiberon PA6-CF @BBL X1C.json — a printer tune (BBL keeps its own copy of the @base)
{ …, "inherits": "Fiberon PA6-CF @base", "filament_max_volumetric_speed": ["14"],
  "compatible_printers": ["Bambu Lab X1 Carbon 0.4 nozzle", …] }
```

- `@base` is the convention for a root; a root is really `instantiation: "false"`. A base carries
  **no** `setting_id`, no `compatible_printers` and no `filament_settings_id`. Only the `setting_id`
  half is enforced; the other two are unchecked, so a neighbouring base that carries them is no model.
- Every `@System` shim must be `"instantiation": "true"`; one set to `"false"` would ship but could
  never be selected, and no check catches it. The shim exists only for products in the library.
- `filament_cost`, `filament_density`, `filament_type` and `filament_vendor` belong on the root and
  should not appear in a printer tune.
- A brand `@base` duplicated across bundles is legal (a vendor bundle may keep its own copy of a
  library product root, with the same id): bases never become selectable presets and the
  duplicate-name error covers only those, so there is none.
- You may inherit from an instantiated preset as well as from a base.

## Colour is a runtime property

`filament_id` identifies a product, not a colour; filament sync and AMS read the colour from the spool
at runtime. A product ships one all-printer preset and the colour is chosen at runtime, never a sibling
preset that differs only by colour. A material family (PLA vs PLA Matte vs PLA Silk) is a new product;
a colour is not. A printer tune keeps the product alias and does not multiply per colour either.

CI does not catch this (per-colour presets pass `check`), so it is a review call.

## The two most common contributions

**A printer vendor tuning a generic.** Keep the `Generic X` alias so it shadows the library preset on
your printers, inherit `Generic X @System`, declare **no** `filament_id` (inheriting the library's is
correct: the product really is the library's generic), and give it a non-empty `compatible_printers` in
its own file:

```jsonc
// <Vendor>/filament/Generic PETG @Acme One 0.4 nozzle.json
{ "type": "filament", "name": "Generic PETG @Acme One 0.4 nozzle", "from": "system",
  "instantiation": "true", "inherits": "Generic PETG @System",
  "filament_flow_ratio": ["0.95"], "filament_max_volumetric_speed": ["10"],
  "compatible_printers": ["Acme One 0.4 nozzle"] }
```

**A printer vendor's own branded product.** Give it a `@base` root on a material base so `generate-id`
can mint the id, then one instantiated leaf per printer in the same bundle. Inheriting
`Generic X @System` directly gives the product the generic's id, which the tool cannot fix
([ids.md](ids.md#what-generate-id-does-and-does-not-fix)). No `@System` shim: that is only for a product
entering OrcaFilamentLibrary.

```jsonc
// <Vendor>/filament/Acme Aura PETG @base.json — instantiation false, no setting_id
{ "type": "filament", "name": "Acme Aura PETG @base", "from": "system",
  "instantiation": "false", "inherits": "fdm_filament_pet",
  "filament_vendor": ["Acme"], "filament_type": ["PETG"] }   // filament_id minted here

// <Vendor>/filament/Acme Aura PETG @Acme One 0.4 nozzle.json
{ "type": "filament", "name": "Acme Aura PETG @Acme One 0.4 nozzle", "from": "system",
  "instantiation": "true", "inherits": "Acme Aura PETG @base",
  "filament_max_volumetric_speed": ["11"],
  "compatible_printers": ["Acme One 0.4 nozzle"] }
```

Omit `filament_settings_id` from new presets: it is runtime bookkeeping the app rewrites to the preset
name.

To offer either kind by default, add its name to each model's `default_materials`; put it first in the
machine's `default_filament_profile` only if it should be the preselected filament
([machine keys](machine-profiles.md#other-keys)).

## A filament brand's product

A filament maker writes its product's values once, on `<Product> @base` in
`OrcaFilamentLibrary/filament/<Brand>/`, and inherits everything else from the library's
`fdm_filament_<material>`. Its printer tunes restate only what a printer, nozzle or hotend changes.

**The `@base` holds the values the brand states**, each written even when it equals the material
base's: they are the product's values and must not move when the shared material base is retuned
(`fe77439a8d`). `filament_type` is always written, since it is part of the `filament_id`. A value the
brand does not state stays inherited; only a printer tune copies values, from its printer's Generic
([below](#deriving-a-tune-from-a-printer-vendors-generic)).

| Group | Keys | Write |
| --- | --- | --- |
| Identity | `filament_vendor`, `filament_type`, `filament_density`, `filament_cost` | always |
| Nozzle temperature | `nozzle_temperature_range_low`, `nozzle_temperature_range_high`, `nozzle_temperature_initial_layer`, `nozzle_temperature` | always; the range is the datasheet's, and both print temperatures lie inside it |
| Bed temperature | the [twelve plate keys](#bed-temperature-is-twelve-keys-not-one) | each plate the brand recommends; `0` for a plate it rules out |
| Flow | `filament_flow_ratio`, `filament_max_volumetric_speed` | always, measured; the speed moves to the printer tunes where it differs by printer or hotend |
| | `filament_max_external_volumetric_speed` | when outer walls and top surfaces need a lower limit than the rest; `0` is no extra limit |
| Hardware | `required_nozzle_HRC` | abrasive materials (carbon or glass fibre, metal or glow fillers): the nozzle hardness they need |
| Chamber | `chamber_temperature`, `activate_chamber_temp_control`, `chamber_minimal_temperature` | materials that want a warm chamber: the target, whether a printer with a chamber heater heats to it, and the temperature printing may start at |
| Softening | `temperature_vitrification` | the datasheet's softening temperature |
| Cooling | `fan_min_speed`, `fan_max_speed`, `fan_cooling_layer_time`, `slow_down_layer_time`, `slow_down_min_speed`, `close_fan_the_first_x_layers`, `full_fan_speed_layer`, `overhang_fan_speed`, `overhang_fan_threshold`, `additional_cooling_fan_speed` | the ones the brand's recommendation changes |
| Ironing | `filament_ironing_flow`, `filament_ironing_spacing`, `filament_ironing_inset`, `filament_ironing_speed` | only when the product irons differently: unset, each takes the process's value |
| AMS drying | `filament_dev_*` | the brand's drying recommendation, which Bambu Lab's AMS drying dialog shows (0 without it) |
| Notes | `filament_notes` | one short line: product and diameter, plus advice that belongs to other presets, such as a brim or an adhesive |

**Pressure advance is hardware, not material.** `enable_pressure_advance` with `pressure_advance`, and
`adaptive_pressure_advance` with `adaptive_pressure_advance_model` (and `_overhangs`, `_bridges`),
go only on the tune for the hotend they were measured on, at its variant's index. Enabling it
overrides the printer's own calibration. A value measured on one printer belongs on every printer
with the same hotend and extruder, or on none.

**Everything else is advanced**: the retraction overrides (`filament_retraction_length` and the other
`filament_*` overrides, where unset or `nil` keeps the printer's value), shrinkage,
`filament_soluble`, `filament_is_support`, `idle_temperature`, purge, ramming and prime tower values,
and filament start and end G-code. Write one only for a reason the brand states, or because the
printer's Generic needs it ([below](#deriving-a-tune-from-a-printer-vendors-generic)).

**Printer tunes** write `compatible_printers` and what that printer, nozzle or hotend changes: most
often `filament_max_volumetric_speed`, then flow ratio, pressure advance, retraction and slowdown
([per nozzle and per variant](#tuning-per-nozzle-and-per-variant)). A value every tune shares goes on
the `@base` ([levels](shared-bases.md#levels)). `Printalot/PrintaLot PETG @base.json` and its
`Printalot/BBL/` tunes are a model.

## Deriving a tune from a printer vendor's Generic

A library tune for printers whose vendor keeps its own Generic (`Generic PLA @BBL X1C` in BBL) cannot
inherit it: a library preset resolves `inherits` only inside the library ([Rule 8](../SKILL.md#rules)).
It inherits the product's `@base` instead, and so lacks whatever that printer's Generic sets beyond
the library's material base: the tool-change values its custom G-code reads (nozzle change, long
retraction on extruder change, prime volumes, flush and tower interface temperatures), cooling, plate
temperatures, filament start and end G-code, the variant list. A missing one breaks tool changes
while CI stays green: `de4f7d3400` fixed a tune whose unset `filament_retract_length_nc` printed
`M620.11 O1 Tnan`, whose long retraction on extruder change was off where the Generic turns it on, and
whose tower and flush temperatures fell back to 240 °C.

For each printer the tune lists, compare it with the Generic that covers that printer:

```bash
python3 .claude/skills/orca-profiles/scripts/shared_settings.py diff \
  "OrcaFilamentLibrary/filament/<Product> @BBL X1C" "BBL/filament/Generic <mat> @BBL X1C"
```

Every difference left must be a value the brand states (on the `@base` or the tune), identity
(`filament_vendor`, notes), or a library material-base value the printer never reads. Any other is a
missing copy: write the Generic's value in the tune, or on the `@base` when every tune needs it. A
value the Generic ties to its own print temperature, such as a `filament_tower_interface_print_temp`
equal to its nozzle temperature, follows the product's temperature instead. `diff` reads a key one side lacks as
its built-in default and skips keys OrcaSlicer does not define. When the vendor retunes its Generic,
the copies need the same change.

## Values that change nothing

A key whose value the preset would load anyway is noise: it makes the preset look tuned where it is
not, and a later change to its base or to the printer's G-code passes it by. Four kinds:

- **Restated:** the parent chain already resolves to it. The exception is a product's own values on its
  `@base` ([above](#a-filament-brands-product)).
- **The built-in default**, written where no file above writes another value: `filament_prime_volume`
  45, `filament_change_length` 10, `filament_flush_temp_fast` 0, `long_retractions_when_ec` 0. The
  default is the option's `set_default_value` in `src/libslic3r/PrintConfig.cpp`.
- **A key OrcaSlicer does not define**, dropped at load ([Rule 6](../SKILL.md#rules)): other slicers'
  keys such as `impact_strength_z`, `pre_start_fan_time`, `filament_scarf_seam_type`,
  `filament_spool_weight`, `counter_coef_*`, `hole_coef_*` and `filament_overhang_*_speed`. A value
  copied from another slicer's profile is no evidence that its key exists.
- **A value nothing reads on that printer:** one gated by an option that is off
  (`volumetric_speed_coefficients` is read only with `filament_adaptive_volumetric_speed` on), and
  one only custom G-code reads, on a printer whose G-code never uses its placeholder or uses it on a
  branch that is off. `filament_retract_length_nc` and the other `_nc` values matter only where the
  printer's `change_filament_gcode` (or the `include` template that supplies it) names them, and
  `retraction_distances_when_ec` only where that G-code reads it, behind `long_retractions_when_ec` on.

`shared_settings.py candidates --vendor "<Vendor>" --type filament --match "<Product>"` lists the
first three for each file; the fourth needs a reader.

## `compatible_printers`

- **Library fallbacks** (`@System`): empty `[]` or absent, so they are offered on all printers except
  where [alias shadowing](#alias-shadowing) supplies a printer-specific tune.
- **Library printer-specific tunes**: non-empty, listing exact printer **variant** names. These
  supersede a same-alias fallback just like a tune in a printer vendor's bundle.
- **Instantiated filaments in every other vendor**: non-empty, listing exact printer **variant** names.
  Enforced twice, but not identically: `validate_system` reads the resolved config, so an inherited list
  satisfies it, while `check` reads the file's **own** key. Write the list in the file itself. This is
  the most common filament CI failure.
- Emptying it to "make it apply everywhere" fails that check *and* collides with the library generic's
  `filament_id` on every printer.
- Copying a base's full printer list onto a nozzle-specific tune produces duplicate combobox entries: a
  real shipped bug twice over.

## Overlapping coverage: one variant, one profile per product

`filament_id` is the **product** key, not the preset key: every preset of one product shares it
(`<filament_vendor>/<filament_type>/<alias>`). So if one printer variant appears in the
`compatible_printers` of two presets of that product, the slicer cannot tell them apart at AMS match
time. `validate_system` reports `Ambiguous AMS filament match: N filament presets share filament_id "X"
and are all compatible with printer "Y"`; `orca_profile_tool.py check` does **not** see it and passes.
Resolve the overlap by **specificity**: keep the variant on the most specific profile and remove it from
every more general one. Deleting a profile is the least preferred fix: moving coverage keeps the tune
that users rely on.

Judge specificity from the profile's `compatible_printers` (how many variants it actually covers) and
use the name only as a secondary, often vague hint; decide by the lists, with a judgement call on the
name. Naming conventions differ by vendor: BBL's is the reference (`@<Vendor> <Model>` for a whole
model, `@<Vendor> <Model> <nozzle> nozzle` for one variant, `@<Vendor>` for a vendor-wide generic), but
others vary (`@<printer model>`, a printer serial, or Creality's `@<Model>-all`). A name never overrides
the list; see [preset naming](naming.md#filament) for the shapes.

Specificity, most to least:

1. **Variant-specialized**: lists a single printer variant (BBL-style
   `… @<Vendor> <Model> <nozzle> nozzle`).
2. **Model-specialized**: lists the variants of one printer model (BBL-style `… @<Vendor> <Model>`). It
   should cover every variant of its model, not only the nozzle it was authored for.
3. **Family / series**: lists variants spanning a printer family or series.
4. **Generic / catch-all**: vendor-wide, covering many unrelated models (often the bare
   `Generic <mat> @<Vendor>`).

Rules:

- A model-specialized profile is extended to **all** variants of its model, and each variant it thereby
  starts covering is removed from the family and generic profiles that also listed it, including
  variants that had no overlap before. Apply it per nozzle, not just 0.4.
- Apply it **per product**: trim only the material that has a specialized profile from the generic; a
  material whose product has no specialized profile keeps the variant in the generic.
- Never strip coverage a variant has nowhere else to get. If a variant has no variant-level specialized
  profile, the next level down keeps it; when the model has specialized profiles, the model-level one
  wins over the family and generic ones.
- Moving coverage is preferred over deleting. If a profile must be deleted, remove the more general one,
  not the specialized profile that carries the tune.
- After moving coverage, repoint the affected machine's `default_filament_profile` and clean the model's
  `default_materials`: they should name the most specific profile that covers the variant, and should
  not keep generic entries that no longer cover the model. This rule applies equally when adding or
  fixing defaults.

Several profiles of one product with **disjoint** `compatible_printers` is the intended end state.
Adding coverage to the specialized profile and removing it from the generic is the preferred direction.

**Detection caveat:** `orca_profile_tool.py check` is blind to this; only the validator behind the full
`./scripts/check_profile.sh` reports it (`validate_system`). Always confirm with that, not the
vendor-scoped loop.

## Alias shadowing

A printer-specific filament in either the library or a vendor bundle supersedes the library fallback on
the printers it lists. The matching key is the **alias**: the preset name up to the **first** `@`,
right-trimmed (no `@` → the whole name). So `QIDI ABS-GF@Q2-Series` aliases to `QIDI ABS-GF`.

A library preset with an empty `compatible_printers` is hidden on every printer that a same-alias preset
lists in a non-empty `compatible_printers`, whether that preset is in the library or in a vendor bundle
(a printer matches by its own name or its parent's).

Two consequences:

- **Only an unrestricted library fallback can be shadowed.** Two printer-specific presets sharing an
  alias do not hide each other; overlapping lists for the same product trip the ambiguous-match error
  above instead.
- This is why adding `Generic PLA @<printer>` to a vendor silently removes the library
  `Generic PLA @System` from that printer. That is intended, and the reason a vendor tuning a generic
  must **keep the `Generic X` alias**.

The literal spelling `Generic <mat> @System` is load-bearing beyond shadowing: when a user preset, an
imported preset or a 3MF project names a parent that no longer resolves and contains `Generic`, the
loader rewrites the name into `Generic <mat> @System` and retries. Only the library ships those names,
so keep them.

## `filament_id`, `filament_vendor`, `filament_type`

`filament_id` is minted from the triple `(filament_vendor, filament_type, alias)`. `filament_vendor` and
`filament_type` are therefore **identity, not decoration**: editing either, or the alias, re-mints the
id. Read `docs/HLSD/filament_id.md` before changing any of them, and see [ids.md](ids.md) for the
tooling.

A filament with no resolvable `filament_id` anywhere in its `inherits` chain is a **hard load error**
that discards the vendor bundle. The id inherits across bundles, so a vendor's `Generic ABS @X`
inheriting `Generic ABS @System` gets the library's id for free; a vendor's own product must resolve its
own.

- `filament_type` **must be a JSON array**: the one vector key `check` rejects as a scalar outright. A
  scalar `"PP"` once hung the filament and printer selection UI.
- It is an **open** enum: an unlisted value is accepted silently and falls back to 190–300 °C defaults
  and adhesion 1.0. Prefer a value from `MaterialType::all()` in
  `src/libslic3r/MaterialType.cpp`, or add a row there.
- Generics use `filament_vendor: ["Generic"]`, which `fdm_filament_common` already defaults to.

## `"nil"`

`"nil"` is legal only in an option defined as nullable (`add_nullable`, or `nullable = true`, in
`src/libslic3r/PrintConfig.cpp`). Anywhere else it fails the file, and with it the **whole bundle**
(`Failed loading configuration file`, after `Deserializing nil into a non-nullable object` or
`Invalid value provided for parameter <key>: nil`). To leave a non-nullable key unset, omit it; do not
write `nil`.

In filament presets a minority of the `filament_*` keys are nullable, plus `long_retractions_when_ec`
and `retraction_distances_when_ec`. About half of them are the extruder overrides (`filament_retraction_length`,
`filament_z_hop`, `filament_wipe`, `filament_retract_*`, `filament_retraction_speed`,
`filament_deretraction_speed`, `filament_retraction_minimum_travel`, `filament_wipe_distance`,
`filament_long_retractions_when_cut`, `filament_retraction_distances_when_cut`, …), where `nil` means
*keep the printer's or extruder's own value*. The rest are ordinary nullable options
(`filament_flow_ratio`, `filament_flush_temp`, `filament_adaptive_volumetric_speed`, …), where it means
*unset*. Check the option's definition before writing `nil` anywhere else.

## Tuning per nozzle and per variant

Between a product's `@X` and `@X 0.N nozzle` tunes the keys that usually differ, most often first, are
`filament_max_volumetric_speed`, `filament_retraction_length`, `slow_down_min_speed`,
`filament_flow_ratio`, `slow_down_layer_time`, `nozzle_temperature` and `pressure_advance` (switched on
by `enable_pressure_advance`).

The pressure advance values, static and adaptive, and the two volumetric speed limits can hold a value per
nozzle diameter in one preset ([Filament rule 8](extruder-variants.md#filament)). Tunes of one product for
the nozzles of one printer model that differ only in those keys are one preset listing every nozzle's
printer, its retired names in `renamed_from`; per-nozzle presets remain where cooling, temperature or
retraction also differ. Pressure advance goes in these settings, not in `filament_start_gcode` as an `M572`/`M900` table
keyed on `nozzle_diameter`: OrcaSlicer writes the command itself at every filament change, while a
table in the G-code is hidden from the settings and from calibration.

Use measured values for the material, hotend, extruder and nozzle combination. Neither maximum
volumetric speed nor pressure advance has a universal nozzle-only lookup table. When cloning a 0.4
preset for a 0.2 nozzle, explicitly revisit flow limits; do not infer a pressure-advance value, or a
required direction of change, from diameter alone.

On a printer with extruder variants, a filament tunes these per variant too:
`filament_max_volumetric_speed`, `filament_flow_ratio`, `nozzle_temperature`, pressure advance and the
retraction overrides carry one value per variant of `filament_extruder_variant` (Standard, High Flow, …). The
exact key set is [`filament_options_with_variant`](extruder-variants.md#the-four-key-sets);
`slow_down_min_speed` and `fan_max_speed` are not in it. Keep every such array at exactly that width, even where the
setting does not differ per variant, and measure the High Flow variant rather than copying Standard
([extruder-variants.md](extruder-variants.md#filament)).

## Bed temperature is twelve keys, not one

There is no single "bed temperature". The plate type selected for the printer (`Cool Plate`,
`Engineering Plate`, `High Temp Plate`, `Textured PEI Plate`, `Textured Cool Plate`, `Supertack Plate`)
picks one of six keys, each with an `_initial_layer` twin: `cool_plate_temp`, `eng_plate_temp`,
`hot_plate_temp`, `textured_plate_temp`, `textured_cool_plate_temp` and `supertack_plate_temp`.

`textured_cool_plate_temp` is the one most often forgotten. A non-BBL printer with
`support_multi_bed_types` off hides the plate selector and uses the `default_bed_type` of the printer preset
or its model (High Temp Plate, `hot_plate_temp`, when unset or invalid), but a loaded project or a CLI config can
still carry another plate. So set every plate the printer plausibly has, as the sibling presets in the
bundle do.

## Style

- Overrides, not full copies: an instantiated filament preset carries around a dozen non-meta keys,
  and a library `@System` shim two or three. A preset that restates fifty-plus keys from its parent is
  the pattern to move away from, not to copy. Commit `6943b6ddc3` is the stated model for converting such presets: flip true
  bases to `instantiation: "false"`, strip their `compatible_printers`, `setting_id` and
  `filament_settings_id`, and add `renamed_from` on the surviving selectable preset. A value every
  printer tune of a product shares goes on the product's `@base`
  ([shared bases](shared-bases.md#levels)), and a value that changes nothing goes nowhere
  ([values that change nothing](#values-that-change-nothing)).
- Prefer the library's `fdm_filament_*` bases over a vendor-local copy; for a new preset, even in a
  bundle whose older presets use one: a local copy drifts from the library's.
- Canonical key order, written by `orca_profile_tool.py normalize` when it rewrites a file: `type`,
  `name`, `renamed_from`, `inherits`, `from`, `setting_id`, `filament_id`, `instantiation`, then
  everything else in the order you wrote it. Not enforced on its own: a file that leads with
  `compatible_printers` passes `check`.
- **Every vector-typed (`co…s`) key must be a JSON array.** Only a scalar `filament_type` is an outright
  error; `normalize` silently arrayifies five more (`filament_cost`, `filament_density`,
  `temperature_vitrification`, `filament_max_volumetric_speed`, `filament_vendor`), and `check` fails
  when it would. Every other vector key is on you, including `filament_start_gcode`,
  `filament_end_gcode`, `filament_extruder_variant`, `compatible_printers` and the plate temperatures.
