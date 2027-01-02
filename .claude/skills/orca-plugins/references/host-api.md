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
| `plater()` | The live `Plater`: `model()`, `is_project_dirty()`, `is_presets_dirty()`, `inside_snapshot_capture()`, `project_path()`, `export_3mf_copy(path)`. Raises before the main window exists. |
| `model()` | The live project `Model` (same object as `plater().model()`). |
| `preset_bundle()` | The live `PresetBundle`. Raises while presets are still loading. |
| `app_info()` | dict: version, build, mode, language, app_config_version, stealth_mode, is_signed_in, is_bambu_signed_in, network_plugin_version, network_plugin_error. UI thread only. |
| `gl_info()` | OpenGL vendor/renderer/version/glsl_version/core_profile, or None before the 3D view exists. |
| `selected_printer()` | dict: agent, model_id, connection, online, connected, firmware; None when none is selected. UI thread only. |

Several accessors are UI-thread only and raise `RuntimeError` elsewhere. The Script worker is not
the UI thread.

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
- `show_page(id)` - brings a main window tab to the front, as clicking it does. Built-in ids:
  `home`, `prepare`, `preview`, `monitor` (Device), `monitor_web` (the printer's web page in printer
  agents mode), `multi_device`, `project`, `calibration`, `design`. A plugin page is
  `plugin.<plugin_key>.<page name>`, as its `page_id` gives it. An id with no open tab does
  nothing. It returns at once and may be called from any thread, a slicing hook included.

Except `show_page`, calls are marshalled to the UI thread and block the calling worker until they
return. Never call them from a slicing hook. Once the app is closing, a call from a background thread raises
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
