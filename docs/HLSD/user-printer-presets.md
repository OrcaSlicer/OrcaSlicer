# User printer presets

A printer a user makes is one machine with one or more nozzle sizes. Settings that belong to the machine
(start G-code, bed size, motion limits) are kept once for the printer; settings that depend on the nozzle
are kept per nozzle size. This mirrors the system profiles, where a `machine_model` names the printer and
one `machine` preset per nozzle size holds its settings.

## The two parts

```
system model   "Voron Trident 300"
   └─ user printer model "My Trident"          user/<id>/machine/model/My Trident.json
                                               inherits = "Voron Trident 300"
                                               + the printer-wide settings the user changed

system variant "Voron Trident 300 0.6 nozzle"
   └─ user variant "My Trident 0.6 nozzle"     user/<id>/machine/My Trident 0.6 nozzle.json
                                               inherits = "Voron Trident 300 0.6 nozzle"
                                               user_printer_model = "My Trident"
                                               + the settings the user changed for this nozzle size
```

- **User printer model.** Named after the printer. Its file holds only the settings the user changed for
  the whole printer, and `inherits` names the system printer model it was made from (empty for a printer
  made from scratch). It has no nozzle size and is never selected, listed or matched for compatibility:
  `PrinterPresetCollection` keeps the models apart from the presets, in `m_user_models`.
- **User variant.** An ordinary user printer preset for one nozzle size. `inherits` names its system
  variant, exactly as for a user preset without a model, so filament and process compatibility, project
  files and per-nozzle system updates behave the same. The hidden setting `user_printer_model` names the
  model it belongs to.

`printer_model` keeps naming the system printer model. Cover images, bed models and device matching read
it, so a user printer must not replace it.

A printer made from scratch has no system variant: its variants are root presets in `machine/base/`, and
the model is applied over the default configuration instead.

## Resolution order

A variant's settings are resolved as

1. its system variant (or the default configuration),
2. the user printer model's settings,
3. the variant's own settings.

So a setting changed for the printer applies to every nozzle size, and a setting changed for one nozzle
size wins there. `PresetCollection::effective_parent_config()` returns the result of the first two steps.
Everything that resolves a user printer preset, or works out which of its values to write, uses it: loading
from disk and from the cloud, saving, and the changed-setting marks of the Printer settings tab. A variant's
file therefore holds only what differs from the system variant *with the model applied*.

The model's settings are applied with the same functions a preset's own are
(`update_diff_values_to_child_config`), so per-extruder and per-variant vectors follow the same rules.

`machine/model/` is read before the presets. A variant whose model is missing loads without it, keeps its
`user_printer_model` value, and is logged.

## Editing

The Printer settings tab always shows the selected variant; an edit scope decides what an edit means.

| | Printer scope | Nozzle scope |
|---|---|---|
| Opened by | the edit button of the printer dropdown | the edit button of the variant box |
| Save writes | the user printer model | the variant |
| Changed-setting marks compare with | the system variant | the system variant with the model applied |
| Reverting a setting returns it to | the system value | the printer-wide value |

In printer scope a setting the selected variant sets itself shows and takes the printer-wide value, which the
variant keeps overriding. Those values are held beside the edited preset
(`PresetCollection::edit_printer_wide_values()`), so the edited preset stays what is sliced. Locked are the
nozzle diameter and, where the variant sets them, the bed shape with its texture and model, which are edited in
the preset itself. Saving to the model re-resolves every variant of the printer
in memory; their files are not rewritten, because they hold no printer-wide values. A setting set back to
the system variant's value is removed from the model.

Unsaved edits belong to the scope they were made in, so changing scope asks what to do with them first.

A preset without a user printer model (a system preset, or a user preset from before models existed) is
edited the same way in both scopes. Saving a printer under a new name makes a user printer: a model of that
name and the variant `"<name> <variant> nozzle"`. The scope decides whether the unsaved changes go to the
model or to the variant.

The MCP server's `settings_set`, `preset_save` and `preset_delete` take the scope as `scope` (`nozzle`, the
default, or `printer`), which sets the tab's. A name given to `preset_save` names what the scope saves: in
nozzle scope the variant, and in printer scope the printer. So a call without `scope` saves a preset of
exactly the name it gives.

A new name makes a new printer in printer scope. In nozzle scope it makes another variant of the same
nozzle size in the same printer (a hardened 0.4 nozzle next to a brass one), and the Save dialog shows the
printer next to the name, not editable, so the name cannot be taken for a printer's. It replaces an existing
preset only when that is a variant of the same printer and size. For a printer that is not a user printer
yet, a new name in nozzle scope names the variant, and the printer it makes is named by that name without a
trailing `"<variant> nozzle"`.

## Nozzle sizes

The variant selector of a user printer lists that printer's own variants, and changing nozzle size never
leaves the printer for a system preset. A size with one variant is listed by the size, as a system printer's
are. Several variants of one size are listed by their names without the printer's (`"0.4 nozzle"`,
`"0.4 hardened"`); `PresetBundle::user_printer_nozzles()` gives the entries, and
`get_printer_preset_of_variant()` takes an entry or a size, which picks the selected variant of that size,
else the one named after the size. A nozzle size is added with `add_user_printer_variant()`: the new
variant inherits the system variant of that size and sets nothing itself, so it starts with the printer-wide
settings and the vendor's values for that nozzle. A size the vendor has no profile for is based on the
nearest size (the larger of two equally near) and sets `nozzle_diameter` and `printer_variant` itself.

Deleting a variant keeps the printer. Deleting the last variant, or deleting in printer scope, removes the
model and all of its variants.

## Renaming

A user printer is renamed from the printer dropdown. The model takes the new name, every variant's link
follows, and a variant named after the printer (`"<name> 0.4 nozzle"`) is renamed with it; a variant with a
name of its own keeps it. The `.info` files are moved rather than rewritten, so synced presets keep their
identity. `PresetBundle::rename_user_printer_model()` then repoints what names a renamed preset: the
per-printer settings and the last selected printer in the app config, `compatible_printers` of user filament
and process presets, user presets named `"... @<printer preset>"`, and the filament slots.

## Printers from the Create Printer dialog

The dialog writes a root preset whose `printer_model` is the name the user gave the printer. That preset
becomes a variant of the user printer of that name, which the first nozzle size makes. A nozzle size
created for a built-in printer stays a preset of its own: a user printer is never named after a system one.

## Presets from before

User printer presets saved without a model keep working as they are. `flat_user_printers()` proposes the
printers they convert to, and the conversion is offered once at startup (after the cloud pull) and from the
Help menu, with a zip backup of the user folder first:

- Presets made from the same system printer whose names differ only by the nozzle size are one printer.
  A preset named `"<system preset> - Copy"` is a copy of that system printer. Presets of a printer made
  from scratch are grouped by their `printer_model`.
- A setting moves to the model when every nozzle size sets it to the same value. A printer with a single
  nozzle size gives the model every setting except those the system presets of that printer set differently
  per nozzle, which are the ones the vendor treats as nozzle-specific.
- The resolved settings, the name, `inherits` and the sync identity of every preset are unchanged, so
  compatibility lists, project files and the last selected printer keep resolving.

## Export

An exported preset must load where the model does not exist. `standalone_file()` therefore writes a
variant of a user printer out against its system variant alone, with the printer-wide settings included
and without the link. The receiver gets a plain preset, which also loads in older versions.

## Constraints

- **Sync and project files.** The model is a local file, so what leaves the machine does not depend on it:
  the values synced for a variant, and those stored for it in a project, are the difference from its system
  variant alone and include the printer-wide settings. Saving to the model therefore marks the printer's
  synced variants for upload. On another machine a variant arrives complete but without its model, and is
  a plain preset there until it is converted.

- **Older versions** do not read `machine/model/` or `user_printer_model`. They load every variant as a
  plain user preset of its system variant, without the printer-wide settings, and drop the link when they
  save it.
- A system printer model carries no settings, so the link from the user printer model to it gives identity
  (which nozzle sizes exist, which system variant a new size pairs with), not values.
