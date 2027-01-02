# The `orca` and `orca.host` API

`orca` is the plugin module. It holds the plugin API (`orca.base`, `orca.plugin`,
`orca.register_capability`, `orca.register_operation`, `orca.request_permissions`,
`orca.PluginType`, `orca.PluginResult`, `orca.ExecutionResult`, `orca.LifecycleEvent`,
`orca.LifecycleEventContext`, `orca.PluginContext`) and the submodules `script`, `pages`,
`slicing`, `resource_texture`, `resource_printer_asset`, `printer_agent`, and `host`.

`orca.host` is the host application API. Classes and functions are registered directly on it,
with three submodules: `orca.host.preset`, `orca.host.plugin` and `orca.host.tools`, plus
`orca.host.ui`.

Docstrings are the reference. In the app, `help(orca.host.ui.create_window)` prints the full
contract, and the source is `src/slic3r/plugin/host/PluginHost*.cpp`.

## orca.host - application and project

| Name | Notes |
| --- | --- |
| `plater()` | The live `Plater`: `model()`, `is_project_dirty()`, `is_presets_dirty()`, `inside_snapshot_capture()`, `project_path()`, `export_3mf_copy(path)`, `project_revision()`, `plates()`, `begin_layout_edit()` (see below). Raises before the main window exists. |
| `model()` | The live project `Model` (same object as `plater().model()`). |
| `preset_bundle()` | The live `PresetBundle`. Raises while presets are still loading. |
| `app_info()` | dict: version, build, mode, language, app_config_version, stealth_mode, is_signed_in, is_bambu_signed_in, network_plugin_version, network_plugin_error. UI thread only. |
| `gl_info()` | OpenGL vendor/renderer/version/glsl_version/core_profile, or None before the 3D view exists. |
| `selected_printer()` | dict: agent, model_id, connection, online, connected, firmware; None when none is selected. UI thread only. |

Several accessors are UI-thread only and raise `RuntimeError` elsewhere. The Script worker is not
the UI thread.

## Editing the plate layout in place

`Plater.plates()`, `project_revision()` and `begin_layout_edit()` work from any thread; they run
their part on the UI thread.

```python
plater = orca.host.plater()
plates = plater.plates()
tx = plater.begin_layout_edit("Arrange by colour")
for item in plates[0]["instances"]:
    tx.set_instance_transform(item["object_id"], item["instance_id"], offset=(20, 40, 0), drop_to_bed=True)
tx.add_instance(plates[0]["instances"][0]["object_id"], offset=(60, 40, 0))
result = tx.commit()          # LayoutEditResult; one undo step, one refresh
```

- `project_revision()` is a counter that advances with every change to the project. Equal values
  mean an unchanged project. A selection change advances it too, since the selection is part of
  the undo history, so begin a transaction after any selection a plugin makes.
- `plates()` returns plain dicts: `index`, `name`, `current`, `locked`, `origin` (x, y, z),
  `size` (width, depth), `bounding_box`, `shape` (bed outline), `print_sequence` (`"by layer"` or
  `"by object"`), `wipe_tower` ((x, y) or None) and `instances`, each with `object_index`,
  `instance_index`, `object_id` and `instance_id`. Positions are world mm, and the plates sit
  side by side in one world space. In the G-code viewer the list is empty.
- `begin_layout_edit(label="Plugin Layout Edit", expected_revision=None)` returns a
  `LayoutTransaction`. It names the undo step `label` and expects `expected_revision`, which
  defaults to the current `project_revision()`.
- `LayoutTransaction` only stages. Instances are named by `ModelObject.id()` and
  `ModelInstance.id()`, which stay valid when indices shift.
  - `set_instance_transform(object_id, instance_id, *, matrix=None, offset=None, rotation=None,
    scaling_factor=None, mirror=None, drop_to_bed=False)` takes either a 4x4 affine `matrix` (a
    list of rows, tuple or numpy array, kept as given, skew included) or components, which replace
    only themselves.
  - `set_instance_printable(object_id, instance_id, printable)`.
  - `add_instance(object_id, *, source_instance_id=0, matrix=None, offset=None, rotation=None,
    scaling_factor=None, mirror=None, printable=None, drop_to_bed=False)` copies
    `source_instance_id`, or the object's first instance when it is 0. The copy is taken from the
    source as it was before the batch.
  - Staging raises `ValueError` for a bad value, a second transform or printable flag for one
    instance, or an id that is not positive.
- `commit()` checks everything before it changes anything. It raises `RuntimeError` when the
  project changed since `expected_revision`, or while it is busy: a project loading, a slice in
  progress, an arrangement or another job, an open gizmo, or the G-code viewer. It also raises
  `RuntimeError` when an edit would move an instance on a locked plate or place one into a locked
  plate, and on a second commit. It raises `ValueError` for an object or instance that no longer
  exists.
- Only a running slice refuses a commit, so a commit can follow another edit or commit at once.
  Neither the update that every edit schedules nor a scheduled automatic reslice refuses one: with
  "Auto slice after changes" on and the Preview shown, a settings change or a plate rename
  schedules a reslice, which refuses commits only once it starts.
- A refusal while a slice runs leaves the project unchanged and the transaction open. Call
  `commit()` again once the slice ends, or begin a new transaction if the project changed
  meanwhile. `LifecycleEvent.SlicingJobComplete` arrives as each plate's slice ends, and Slice all
  starts the next plate right after it, so a retry then can be refused again. Retry from a worker
  thread, not from that event's handler, which still runs inside the slice.
- When every check passes, `commit()` applies the whole batch as one undo step with one refresh of
  the plates, object list and 3D view. It fires `LifecycleEvent.ObjectTransformed` with msg
  `"layout"`. It never adds plates.
- `LayoutEditResult` has `moved_instances` and `updated_printable` (lists of
  `(object_id, instance_id)`), `added_instances` (dicts of `object_id`, `instance_id`,
  `object_index`, `instance_index`) and `project_revision`, the revision after the commit.

## orca.host.ui - native dialogs and HTML windows

- `message(text, title="OrcaSlicer", buttons="ok", icon="info")` - modal message box; returns the
  clicked button id. `buttons`: `ok`, `ok_cancel`, `yes_no`, `yes_no_cancel`. `icon`: `info`,
  `warning`, `error`, `question`.
- `create_window(html, title, width, height, on_message=None, on_close=None, style=WINDOW_MODELESS,
  on_submit=None)` - persistent HTML window or modal dialog; returns a `UiWindow` with `id`,
  `post(data)`, `close()`, `is_open()`.
- `create_dock_panel(html, title, width, height, on_message=None, on_close=None, dock="right")` -
  HTML panel docked beside the 3D view (`left`, `right`, `bottom`, `float`); returns a
  `UiDockPanel` with `post`, `show`, `hide`, `close`, `is_open`.
- `create_progress_dialog(title, message, maximum=100, style=...)` - native progress dialog, or
  `ProgressDialog(...)` directly; `pulse`, `update`, `start_pulse`, `stop_pulse`, `close`,
  `is_open`, usable as a context manager. Style flags: `PD_APP_MODAL`, `PD_AUTO_HIDE`,
  `PD_CAN_ABORT`, `PD_ELAPSED_TIME`, `PD_ESTIMATED_TIME`, `PD_REMAINING_TIME`.
- `push_notification(notification_level, text, hyper_text="", on_click=None)` - plater
  notification; levels are `NotificationLevel.*`.

Calls are marshalled to the UI thread and block the calling worker until they return. Never call
them from a slicing hook. Once the app is closing, a call from a background thread raises
`RuntimeError`.

### The `window.orca` bridge in HTML

Injected into the top-level page by the host (`src/slic3r/GUI/Widgets/WebHosting.cpp`,
`PluginPages.cpp`):

- `orca.postMessage(data)` - delivered to the Python `on_message(data)`.
- `orca.onMessage(cb)` - receives what Python sends with `post_message(data)` / `post(data)`.
- `orca.submit(data)` - delivered to `on_submit` (windows).
- `orca.close()` - close the window or panel; fires `on_close`.

Pages get only `postMessage` and `onMessage`. Config UIs get their own bridge, see
[capability-types.md](capability-types.md#config-ui-all-types).

The page runs in an opaque origin: no same-origin access, no external resources unless you inline
them. Style with the injected `--orca-*` CSS variables so it follows the light/dark theme.

## orca.host.preset - editing presets

`orca.host.preset.process`, `.printer` and `.filament` are `PresetEditor` objects. Each accepts
only settings of its own category.

```python
tx = orca.host.preset.process.begin_update(preset_name="0.20mm Standard")
tx.set("layer_height", "0.2")
result = tx.commit()          # PresetUpdateResult; nothing is saved to disk
```

- `begin_update(preset_name="")` binds a target through the normal selection flow and returns a
  `PresetTransaction`. Filament uses `begin_update(slot_number, preset_name="")`.
- `update(key, value)` is the one-setting shorthand. Filament also has
  `update(slot_number, key, value)`.
- `set(key, value)` stages a serialized value; staging the same key twice raises `ValueError`.
- `commit()` validates and applies the batch through the same path as the GUI, then returns
  `PresetUpdateResult` (`type`, `target_name`, `selection_changed`, `slot_number`,
  `slot_assignment_changed`, `shared_slots`, `keys`, `dirty`, `category`).
- `begin_update()` and `update()` block the Script worker while any selection or unsaved-edit
  dialog is answered. They are valid only on that worker, never on the UI thread or in a slicing
  hook. A cancelled selection raises `RuntimeError`.
- Nothing is persisted: the edited preset stays dirty until the user saves it.
- `orca.host.preset.bundles.list_ids()` and `.reload_local(bundle_id)` reload local preset bundles.
- `orca.host.PresetType` names the categories.

To read presets, use `orca.host.preset_bundle()`: `prints`, `printers`, `filaments` are
`PresetCollection`s with `size()`, `preset(index)`, `find_preset(name)`, `preset_names()`,
`selected_preset_name()` and `edited_preset()`; `current_process_preset()`,
`current_printer_preset()`, `current_filament_presets()`, `current_filament_preset_names()`,
`full_config_keys()` and `full_config_value(key)` read the merged configuration. A `Preset` has
`type`, `name`, `alias`, `file`, `is_default`, `is_system`, `is_visible`, `is_dirty`,
`is_compatible`, `is_project_embedded`, `label()` and `config_value(key)`.

Presets are live references: saving a preset, loading a project or reloading a bundle invalidates
them.

## orca.host.model - the project model

`Model` (`objects()`, `object_count`, `bounding_box`, `current_plate_index`, `designer`,
`design_id`), `ModelObject` (`id`, `name`, `instances`, `volumes`, `parts_count`,
`materials_count`, `mesh_errors_count`, `config_keys`, `config_value(key)`, ...), `ModelInstance`
(`offset`, `rotation`, `scaling_factor`, `mirror`, `matrix`), `ModelVolume` (`id`, `name`,
`type`, `mesh`, `bounding_box`, `config_value(key)`, ...) and the `ModelVolumeType` enum.

Objects and volumes are references into the live model: fetch them again after the project
changes.

## orca.host.slicing - the slicing graph

Read inside a SlicingPipeline hook: `Print` (`objects`, `model`, `config_value(key)`,
`canceled`), `PrintObject` (`id`, `layers()`, `support_layers()`, `model_object`, `bounding_box`,
`trafo`, `config_value(key)`), `Layer` (`id`, `regions()`, `lslices`, `make_slices()`),
`LayerRegion` (`slices`, `fill_surfaces`, `perimeters`, `fills`, `config_value(key)`),
`PrintRegion`, `Surface` (`surface_type`, `thickness`, `bridge_angle`, `extra_perimeters`,
`expolygon`), `SurfaceCollection` (`surfaces`, `set`, `append`, `filter_by_type`), `SurfaceType`,
and the extrusion tree: `ExtrusionEntity`, `ExtrusionPath`, `ExtrusionLoop`, `ExtrusionMultiPath`,
`ExtrusionEntityCollection` (`points`, `width`, `height`, `mm3_per_mm`, `paths`, `entities`,
`flatten_paths()`).

Everything here is valid only during the hook call, and edits are visible only if the pipeline
step you run at has not consumed the data yet (`posPrepareInfill` before fills are generated,
`posInfill` after).

## orca.host geometry and mesh

- `Point`, `Polygon`, `ExPolygon`, `BoundingBox` with `area`, `centroid`, `contains`, `translate`,
  `rotate`, `scale`, `offset`, `simplify`, `douglas_peucker`, `union_ex`, `diff_ex`,
  `intersection_ex`, and operator overloads on points.
- Coordinates are scaled integers. Convert with `orca.slicing.unscale(coord)` for millimeters; it
  reads the live scale factor, so never hardcode 1e6.
- `TriangleMesh`: `vertices`, `triangles`, `facets_count`, `face_normals`, `volume`,
  `bounding_box`, `is_manifold`, ...

## orca.host.plugin - plugin storage

`orca.host.plugin.storage()` returns the plugin's private data folder
(`orca_plugins/plugin_data/<plugin_key>`, created on demand). For a plain script it returns the
folder of the script file. Keep files here, not next to the installed plugin.

## orca.host.tools - calling the app's commands

```python
orca.host.tools.list()                       # every command, with title, group, description
orca.host.tools.describe("app_state")        # schema, examples, access labels
orca.host.tools.call("app_state", {})        # same tools, arguments and results as an agent
```

- `list()` and `describe()` only read the catalog and need no permission.
- `call(name, args=None)` runs a command with each tool's guards, admission and undo. Without the
  `tools` permission (or full access) it raises `ToolError` with
  `details["code"] == "tools_not_allowed"` and asks the user; a Yes lets the next call through.
- A call that outlives its reply budget returns `{"status": "running" | "blocked_by_dialog",
  "job": ...}`; follow it with `call("app_wait", {"for": "job", "job": ...})`.
- `run_replay(replay, vars=None)` runs a replay document.
- `ToolError` carries `details`.
- Call from a Script worker, never the UI thread. `docs/HLSD/mcp-tools.md` lists the commands.
