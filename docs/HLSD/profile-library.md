# Profile library

The profile library is a small JSON file, compiled from OrcaSlicer's system profiles, that tells
other software which filament products exist and which of them fit each printer model. A printer
or a cloud service that only knows a spool's `filament_id` and a printer's `model_id` can use it
to show the spool's brand and product name, to offer the filaments that fit the printer, and to
fill in a filament's nozzle temperature range when it records the filament in a printer's slot,
without shipping OrcaSlicer's profiles. Its first readers are OrcaSonar, the printer-side agent,
and OrcaCloud.

The "fits this printer" lists come from the rule OrcaSlicer's AMS tray dialog uses
(`PresetBundle::get_filament_presets_for_printer`), so the library and the app never disagree on
which filaments a printer takes.

## Channels and where they are published

There are two files, one per channel, each built from one profiles tree:

| Channel | Built from | File |
|---|---|---|
| `nightly` | `main` | `profile-library_nightly.json.gz` |
| `release` | the latest stable OrcaSlicer release tag (GitHub's latest release, which skips drafts and pre-releases) | `profile-library_release.json.gz` |

Both live as assets of one GitHub release, `profile-library`, in `OrcaSlicer/orcaslicer-profiles`,
beside the schema (`profile-library.schema.json`, from `scripts/profile_library.schema.json`) and
the shared test fixture (`profile-library-fixture.json`, from
`scripts/tests/profile_library_fixture.json`). Each upload replaces the asset of the same name, so
the release always holds exactly these four files. The OTA scanner that reads the same repository
ignores this release: its tag is not a version and its files are not OTA packages.

Readers commit both files and build them in, so they work offline and every build knows its exact
data. A bot in each reader opens a pull request when a published file changes. OrcaSonar can also
install a newer file from Orca's signed download mirror.

## Format

`orca.profile_library.v1`. The data file puts `filaments` right after `channel` at the top level,
so the product catalogue comes first, and sorts every other key. It is written one entry per line,
so a diff between two versions reads as a list of changes, and gzipped with a fixed header, so the
same data gives the same bytes. Readers must not depend on key order.

```json
{
  "schema": "orca.profile_library.v1",
  "version": "2.6.0_202612041506",
  "channel": "nightly",
  "source": { "orca_version": "2.6.0-dev", "commit": "<40 hex digits>", "data_hash": "sha256:<64 hex digits>",
              "bundles": { "BBL": "02.08.00.16", "OrcaFilamentLibrary": "02.04.00.26" } },
  "filaments": {
    "OF5CgdDq": { "vendor": "Polymaker", "name": "PolyLite PLA", "type": "PLA",
                  "nozzle_temp_min": 190, "nozzle_temp_max": 240 }
  },
  "universal_filaments": [ "OFDSrzZ8" ],
  "printer_models": {
    "Bambu Lab A1 mini": { "vendor": "Bambulab", "model_id": "N1", "nozzles": ["0.2", "0.4", "0.6", "0.8"],
                           "filaments": [ "OF5CgdDq" ], "hidden": [],
                           "nozzle_limits": { "OFmN2lvw": ["0.4", "0.6", "0.8"] } }
  }
}
```

| Field | Meaning |
|---|---|
| `schema` | The format version, `orca.profile_library.v1`. It changes only for a change old readers would misread. |
| `version` | The OrcaSlicer version without its suffix, then the UTC minute the file was published: `<major>.<minor>.<patch>_<yyyymmddHHMM>`. Within a channel it only ever increases, so a reader compares the 12-digit stamp to tell whether a file is newer. |
| `channel` | `nightly` or `release`. |
| `source.orca_version` | The full OrcaSlicer version of the profiles, such as `2.6.0-dev`. |
| `source.commit` | The OrcaSlicer commit the profiles were read from. For `release`, the tag's commit. |
| `source.data_hash` | `sha256:` and the SHA-256 of the file without `version` and `source`, serialized as compact JSON with sorted keys in UTF-8. Two files with equal hashes carry the same data. |
| `source.bundles` | Each profile bundle's id and version. |
| `source.tag` | `release` only: the stable release tag the profiles were read at. Two stable releases on one commit therefore still differ. |
| `filaments` | Every filament product the library knows, keyed by `filament_id` (`docs/HLSD/filament_id.md`), each with `vendor`, `name` and `type`, and a nozzle temperature range. Only the products in the current profiles of the file's own source are listed. |
| `filaments.*.nozzle_temp_min`, `filaments.*.nozzle_temp_max` | The product's nozzle temperature range, in whole °C: the first values of `nozzle_temperature_range_low` and `nozzle_temperature_range_high` in the product's Orca Filament Library preset that names no printer, so a vendor's tuned copy of a library product does not set it. A product without such a preset takes them from the preset its name comes from, the first system preset with its `filament_id` in the order OrcaSlicer lists filament presets (names starting `Generic ` first, then by name). Where the profile states no range, these are OrcaSlicer's defaults, 190 and 240, as OrcaSlicer's own slot dialog sends them. Both are present or both are absent: they are left out when either value is zero, or the minimum is above the maximum. They carry the names OPCP gives a slot's range, so a reader copies them into a slot write as they are. A printer's own preset for the product may give another range; the library keeps one per product. |
| `universal_filaments` | Products that fit every printer model: the Orca Filament Library products, generic and branded, that name no printer. They are listed once instead of in every model. |
| `printer_models` | Printer models, keyed by model name. |
| `printer_models.*.vendor` | The display name of the model's profile bundle, such as `Bambulab`. |
| `printer_models.*.model_id` | The model's id in the profiles: the vendor's code for Bambu Lab (`N1`), and a slug of vendor and model name for the others (`prusa-prusa-mk4s`). Profile CI keeps it unique on `main`. It is empty when the profiles give the model none, as some older stable releases do. |
| `printer_models.*.nozzles` | The model's nozzles, named as its printer presets name them (`printer_variant`), such as `0.4`, `0.4HF` or `0.4+0.6`. |
| `printer_models.*.filaments` | The model's own products, on top of `universal_filaments`. |
| `printer_models.*.hidden` | Products in `universal_filaments` that this model does not offer. |
| `printer_models.*.nozzle_limits` | Products that fit only some of the model's nozzles, each with those nozzles. |

The library carries no `setting_id` and no per-printer presets: a product has at most one
compatible preset on any printer, so its `filament_id` alone identifies it there. Filaments users
create, and models no printer preset uses, are not in the library.

## Reading rules

- **Refuse** a file whose `schema` is not `orca.profile_library.v1`, whose `version` is not
  `<major>.<minor>.<patch>_<yyyymmddHHMM>`, or whose `channel` is neither `nightly` nor `release`,
  and fall back to what the reader shows without a library.
- **Ignore** fields you don't know. Future v1 files may add some.
- **A product's nozzle range** is its `nozzle_temp_min` and `nozzle_temp_max` in the file that
  answers the product. Use them only when both are integers above 0 and the minimum is not above
  the maximum; otherwise the product has no range. Never take a range from the other file.
- **Products that fit a model** are `universal_filaments` − `hidden` + `filaments`.
- **For one nozzle,** drop the products whose `nozzle_limits` exclude it. A nozzle is matched by its
  exact name: on a model with `0.4` and `0.4HF` nozzles, `0.4` means the plain nozzle only. A
  nozzle the model doesn't list gives no list, with the reason `unknown_nozzle` and the model's
  nozzles.
- **Index models by `model_id`,** and never index an empty one.
- **An id shared by several models in a file** answers with the reason `shared` and those models'
  names, and no list. Profile CI keeps ids unique on `main`, but older stable releases share some.
- **Both files:** a reader may look in both, in an order of its own. OrcaSonar looks in its own
  update channel's file first, then the other; OrcaCloud looks in nightly first, then release.
  The first file that knows the id answers. Model ids changed on `main` before any stable release
  carried them, so the two files can name one model differently, and a lookup in both finds it
  either way. An id in neither file gives `unknown_model`.
- **The model list** a picker offers is nightly's models, plus release's models whose exact name
  nightly lacks. A model nightly has keeps nightly's id. Models with an empty id are left out. The
  list is a set; each reader sorts it for its own display.

## How the files are built and published

`OrcaSlicer_profile_validator --export-library <file>` loads a profiles tree the way the app does
and writes, for every system printer preset, the filaments the dialog's rule gives it. A bundle that
fails to load stops the export, where the app would skip it, so no file is published without a whole
bundle's printers or filaments.
`scripts/profile_library.py` folds that export into the format: a filament fits a model and nozzle
when any of the model's printer presets on that nozzle accepts it. It then checks that the folded
file decodes back to exactly the per-model, per-nozzle answers it came from, and checks a stamped
copy against the schema. The fold judges nothing about the profiles themselves; profile CI does.

`.github/workflows/profile_library.yml` runs after every successful Build all on `main`, and by
hand. It builds both channels with the Build all run's validator. Its upload step runs one run at
a time and decides from the release's current state, which the release's description records:
the last build that published (`build <commit>`) and, for each file, its version, `data_hash`,
the SHA-256 of its gzip and, for release, its tag. The step publishes nothing from a build older
than the last one, no release file whose tag is no longer the latest, and no data already
published. It stamps each file it uploads with a version above the recorded one, and writes the
description before uploading, so a run that stops part-way leaves a state the next run repairs.
Only the step writes the description, one line of each kind. A line it cannot read, a second line
of a kind, a missing `build` line once anything is published, a `build` commit GitHub cannot
compare, or a file on the release whose line is gone comes only from a hand edit. Each stops the
step before it writes anything, with a message naming what to correct, because publishing without
the record could move the channel backwards. A new stable release therefore reaches the release file
with the next successful Build all, or at once by a manual run.

## The shared test fixture

`scripts/tests/profile_library_fixture.json` holds two small libraries, `libraries.nightly` and
`libraries.release`, and the cases every reader must pass, under `cases`:

| Case list | Input | Expected |
|---|---|---|
| `filament` | `order` (the files to search, in order) and `id` | the answering `file` with `vendor`, `name` and `type`, plus `nozzle_temp_min` and `nozzle_temp_max` when that file gives the product a range, or `null` |
| `model` | `order` and `model_id` | the answering `file` with `name`, `vendor` and `nozzles`; or a `reason` (`shared` with `models`, or `unknown_model`) |
| `fits` | `order`, `model_id` and `nozzle` | the answering `file` with `filaments`; or a `reason` (`shared` with `models`, `unknown_nozzle` with `nozzles`, or `unknown_model`) |
| `models` | the two libraries | `expect`: the model list as `[vendor, name, model_id]` rows |
| `refuse` | a `library` | the reader refuses it |

Lists in expectations are compared as sets. The libraries cover a hidden generic, nozzle limits,
a product with a nozzle range in one file and none in the other, two nozzles of one size, a model
whose id differs between the files, an id two models share, a model with an empty id, products and
models found in one file only, and fields readers don't know. Each reader runs the cases in its own
tests, so a reader that forgets `universal_filaments`, `hidden` or a nozzle limit fails at once.
