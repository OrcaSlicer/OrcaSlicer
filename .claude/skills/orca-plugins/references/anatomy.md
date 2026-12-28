# Plugin anatomy: file, manifest, registration, lifecycle

## The file

A plugin is one `.py` file or one `.whl`. In a `.py` plugin the first thing in the file is a PEP 723
inline metadata block:

```python
# /// script
# requires-python = ">=3.12"
# dependencies = ["numpy>=2", "pillow"]
#
# [tool.orcaslicer.plugin]
# name = "My Plugin"
# description = "One sentence."
# author = "Author or organization"
# version = "1.2.0"
# ///
```

The parser (`parse_pep723_toml` in `src/slic3r/plugin/PluginFsUtils.cpp`) is a TOML subset, not a
full TOML reader:

- It reads `requires-python`, `dependencies` (an array, possibly over several lines), and inside
  `[tool.orcaslicer.plugin]` only `name`, `description`, `author`, `version`.
- Every other key and section is ignored, including `type` and `id` (some sandboxes carry them;
  they do nothing).
- `[tool.orcaslicer.plugin.settings]` is recognized only so its keys are not misread as package
  metadata. It is legacy; capability settings live in the capability config.
- Values should be quoted strings. The block must be at the top of the file: metadata reading
  scans from the start for `# /// script`.

For a `.py` plugin, a missing `name` fails the install with "The plugin has no name". Wheels are
exempt from that check because their identity comes from `METADATA`.

`requires-python` is stored but not validated against the bundled interpreter (3.12).
`dependencies` are installed with uv into a shared package directory; see
[packaging.md](packaging.md).

## The package class

```python
import orca

@orca.plugin
class MyPackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(MyScript)
        orca.register_capability(MyPage)
        orca.request_permissions(fs_read=["/home/me/models"])
        orca.register_operation("count", "Counts things.", {"type": "object", "properties": {}}, count)
```

- `orca.base` is the package base. `@orca.plugin` marks exactly one subclass per plugin; a second
  one raises `ValueError`.
- `register_capabilities()` is called once after the module is imported. It may call:
  - `orca.register_capability(cls)` with a class deriving from a capability base
    (`orca.script.ScriptPluginCapabilityBase`, `orca.pages.PagesPluginCapabilityBase`,
    `orca.slicing.SlicingPipelineCapabilityBase`,
    `orca.resource_texture.ResourceTexturePluginCapabilityBase`,
    `orca.resource_printer_asset.ResourcePrinterAssetPluginCapabilityBase`,
    `orca.printer_agent.PrinterAgentBase`);
  - `orca.request_permissions(...)`;
  - `orca.register_operation(name, description, schema, handler, changes=True)`.
- Raising an exception in `register_capabilities()` fails the plugin load.
- All three calls raise `ValueError` outside the plugin loading context, so they cannot be used
  from a plain script.

After `register_capabilities()` returns, the app shows the combined permission prompt, then
creates one instance of each registered class with no arguments, then calls `on_load()` on each.

## Capability identity

Every capability must override `get_name()`. It must not contain `;` and must be unique among
loaded capabilities of the same type. The name, the capability type and the plugin key form the
identity used by:

- the config file (`orca_plugins/config.json`),
- the install sidecar (`.install_state.json`, per-capability enable flags and permissions),
- preset settings that select a plugin capability (for example `slicing_pipeline_plugin`),
- plugin operations (`plugin.<plugin_key>.<name>`).

Treat the name as permanent once released.

## Lifecycle

```
discover  ->  read header / wheel METADATA
load      ->  install dependencies, add sys.path, import module
          ->  instantiate @orca.plugin class, call register_capabilities()
          ->  permission prompt (denial aborts the load)
          ->  instantiate each capability class (no arguments)
          ->  on_load() on each capability
run       ->  execute() / get_ui() / on_message() / on_lifecycle_event() ...
unload    ->  cancel_and_wait_for_capabilities(): on_cancelled(), cancel async runs and file jobs, drain
          ->  on_unload() on each capability
          ->  drop capabilities, remove module and sys.path entries
```

- `on_load()` runs once after all capabilities of the plugin were created. Raising fails the load.
- `on_unload()` runs on disable, remove, reload and exit. Exceptions are logged and ignored.
- `on_cancelled()` is called before a run is cancelled, so the capability can observe state while
  the run is still intact.
- `on_lifecycle_event(event, ctx)` is called on every loaded and enabled capability for every
  application event (`orca.LifecycleEvent`: project, object, plate, preset, device, slicing, upload,
  print job). It runs on the thread that raised the event. See
  `src/slic3r/plugin/PythonPluginBridge.cpp` for the enum and `LifecycleEventContext` fields.
- A reload imports the module fresh: the module tree is removed from `sys.modules` first, so
  module-level state does not survive a reload. Persistent state belongs in the capability config
  or in `orca.host.plugin.storage()`.
- Logging and tracebacks go to the app log (see [testing.md](testing.md)).

## Install layout

`data_dir()` is the app data directory: `~/.config/OrcaSlicer` on Linux unless `--datadir` or a
`data_dir` folder next to the executable is used, `%APPDATA%\OrcaSlicer` on Windows, and the
Application Support folder on macOS.

```
{data_dir}/orca_plugins/
├── config.json                     per-capability config of every plugin
├── plugin_data/<plugin_key>/       private storage, orca.host.plugin.storage()
├── _subscribed/<user_id>/<uuid>/   cloud-installed plugins
└── <escaped file name>/
    ├── my_plugin.py                the installed package
    ├── .install_state.json         enabled flag, capability flags, permissions
    ├── __whl_extracted__/          wheel entries and dependency wheels
    └── other files copied with the package
```

- The plugin key for a local plugin is the file stem reduced to letters, digits, `_`, `-` and `.`.
  A cloud plugin's key is its UUID.
- The install folder name is derived from the file name, not from the manifest name.
- `.install_state.json` is written by the app. A package dropped into the folder by hand has no
  sidecar, so it is listed but not auto-loaded until it is enabled in the Plugins dialog.
- A sidecar that cannot be parsed is moved aside to `.install_state.json.corrupt` on the next load
  and the plugin starts with no grants.

## Per-capability enable

The sidecar stores `enabled` per plugin and per capability. A disabled capability stays loaded but
is skipped by consumers; a disabled plugin is unloaded. The Plugins dialog and `plugin_enable`
edit these switches.
