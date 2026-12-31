# Capability types

`orca.PluginType` lists every capability group the host knows. Only the bases below are bound in
this build, so a Python plugin can create only these:

| Base | `get_type()` | Purpose |
| --- | --- | --- |
| `orca.script.ScriptPluginCapabilityBase` | `Script` | An action run from the Plugins dialog or the Speed Dial. |
| `orca.pages.PagesPluginCapabilityBase` | `Pages` | A tab in the main window showing your HTML. |
| `orca.slicing.SlicingPipelineCapabilityBase` | `SlicingPipeline` | Python at each step of slicing and on the exported G-code. |
| `orca.resource_texture.ResourceTexturePluginCapabilityBase` | `ResourceTexture` | A pack of height-map images for the texture displacement tool. |
| `orca.resource_printer_asset.ResourcePrinterAssetPluginCapabilityBase` | `ResourcePrinterAsset` | A pack of bed models and bed textures for the Bed Shape dialog. |
| `orca.printer_agent.PrinterAgentBase` | `PrinterConnection` | The protocol used to find, connect and print to a printer. |

`Analysis`, `Importer`, `Exporter` and `Visualization` have enum values but no Python base in this
build. Do not invent a class for them.

Every capability inherits from `orca.PythonPluginBase`, which provides:

- `get_name()` - required, see [anatomy.md](anatomy.md#capability-identity).
- `on_load()`, `on_unload()`, `on_cancelled()`, `on_lifecycle_event(event, ctx)`.
- Config: `get_config()` (JSON string), `save_config(json_string)` (returns bool),
  `get_config_version()`, `get_default_config()` (dict), `has_config_ui()` /
  `get_config_ui()` (HTML string).

## Script

```python
class MyScript(orca.script.ScriptPluginCapabilityBase):
    def get_name(self):
        return "My script"

    def execute(self):                 # may be async def
        ...
        return orca.ExecutionResult.success("done")
```

- `execute()` is required. It takes no arguments and runs on a per-invocation background worker
  with its own asyncio loop when it is `async def`.
- `Success` and `Skipped` show the message (or a default) to the user; `RecoverableError` and
  `FatalError` are reported as errors with the message.
- A raised exception is reported as an error with its traceback in the log.
- `orca.host.ui.*` is allowed here: it marshals to the UI thread and blocks the worker.
- Implement `on_cancelled()` to stop long work: it runs before the run is cancelled, so set a
  flag there and unblock anything the worker waits on.
- Users run it from the Plugins dialog or from a Speed Dial action.

## Pages

```python
class MyPage(orca.pages.PagesPluginCapabilityBase):
    def get_name(self):
        return "My page"

    def get_ui(self):
        return "<html><body><button onclick=\"orca.postMessage({n: 1})\">One</button></body></html>"

    def on_message(self, data):
        self.post_message({"echo": data})
```

- `get_ui()` is required. It returns an HTML document, called when the tab is first shown and on
  every reload.
- `get_icon()` is optional: an absolute path to an `.svg`/`.png` or the name of a bundled image.
- `on_message(data)` runs on the UI thread when the page calls `window.orca.postMessage(data)`.
  `data` is decoded from JSON.
- `post_message(data)` sends a JSON-compatible value to the page's `orca.onMessage` handlers.
- The page bridge is `window.orca.postMessage` / `window.orca.onMessage` only
  (`src/slic3r/plugin/host/PluginPages.cpp`). It is injected only into the top-level page.

## SlicingPipeline

```python
class MyPipeline(orca.slicing.SlicingPipelineCapabilityBase):
    def get_name(self):
        return "My pipeline"

    def execute(self, ctx):
        if ctx.step != orca.slicing.Step.posSlice:
            return orca.ExecutionResult.success()
        for layer in ctx.object.layers():
            if ctx.cancelled():
                break
            ...
        return orca.ExecutionResult.success()
```

- `execute(ctx)` is required, must be a plain `def` (not `async def`), and runs on the slicing
  thread. It runs only for slices whose print settings list this capability in
  **Slicing Pipeline Plugin** (`slicing_pipeline_plugin`, a multi-value print setting).
- `ctx.step` is one of `orca.slicing.Step`: `posSlice`, `posPerimeters`,
  `posEstimateCurledExtrusions`, `posPrepareInfill`, `posInfill`, `posIroning`, `posContouring`,
  `posSupportMaterial`, `posDetectOverhangsForLift`, `posSimplifyPath`, `psWipeTower`, `psSkirtBrim`,
  `psGCodePostProcess`. It runs at every step, so return early for the ones you do not handle.
- `pos*` steps run per `PrintObject` with `ctx.object` set; `ps*` steps run once with
  `ctx.object` None.
- `ctx.print`, `ctx.object` and everything reachable from them are valid only during the call.
- At `psGCodePostProcess`, `ctx.gcode_path`, `ctx.host` and `ctx.output_name` are set and
  `ctx.print` is None; edit the file at `ctx.gcode_path` in place. The step can run more than once
  per slice, on separate working copies, and its output is not shown in the G-code preview.
- `ctx.config_value(key)` reads the resolved print config, `ctx.cancelled()` is True after a
  cancel.
- `orca.host.ui` must never be called from a slicing hook: the UI thread can be blocked waiting
  for the slicing thread, so a marshalled UI call can deadlock.
- `FatalError`, or a raised exception, stops the slice at a `pos*` step and fails the export at
  `psGCodePostProcess`.

## ResourceTexture

```python
class MyTextures(orca.resource_texture.ResourceTexturePluginCapabilityBase):
    def get_name(self):
        return "My textures"

    def get_texture_dir(self):
        return os.path.join(os.path.dirname(__file__), "textures")
```

- `get_texture_dir()` is required and called once at load.
- The folder must be inside the plugin's own folder. Its `.png`, `.jpg`, `.jpeg` and `.bmp` files
  are used, without subfolders, at most 64.
- An invalid folder or a raised exception leaves the pack empty.

## ResourcePrinterAsset

```python
class MyBeds(orca.resource_printer_asset.ResourcePrinterAssetPluginCapabilityBase):
    def get_name(self):
        return "My beds"

    def get_asset_dir(self):
        return os.path.join(os.path.dirname(__file__), "assets")
```

- `get_asset_dir()` is required and called once at load.
- The folder must be inside the plugin's own folder. Its `.stl`, `.png` and `.svg` files are used,
  without subfolders, at most 16.
- A printer preset refers to a file as `orcacloud-asset/<plugin id>/<file>`.

## PrinterAgent

`orca.printer_agent.PrinterAgentBase` is the largest base: it is the protocol the app uses to
discover printers, connect, exchange commands and start print jobs. A printer preset picks its
agent by `get_agent_info().id`.

```python
class MyAgent(orca.printer_agent.PrinterAgentBase):
    def get_name(self):
        return "My printer agent"

    def get_agent_info(self):
        info = orca.printer_agent.AgentInfo()
        info.id = "my-agent"
        info.name = "My Printer"
        info.version = "1.0.0"
        info.description = "Talks to My Printer over HTTP."
        return info
```

- `get_agent_info().id` must be non-empty and must not change: presets select the agent by it, and
  a capability whose id another agent already uses is disabled.
- Methods marked "Required" in the docstrings must be overridden; without one the host logs an
  error and gets the failure value.
- Methods returning an int return 0 on success and a negative error code on failure. -7010 means
  the agent cannot translate a command, -7020 that the printer lacks it; the host shows a dialog
  for both. The codes the host has words for are in `src/slic3r/Utils/AgentResult.cpp` and
  `src/slic3r/Utils/BBLResultCodes.cpp`; when a print or send returns any other negative number, the user sees that the job failed and the error
  panel shows the number, or the one the agent reported through `update_fn`.
- The agent reports back through callables the host hands over with `set_on_*_fn(fn)` methods
  (connection status, printer messages, discovered devices, UI-thread queueing). Store the
  callable and return 0; `None` clears it.
- `AgentInfo`, `DetectResult`, `PrintParams`, `PrinterConnectionParams`, `FilamentSyncMode` and
  `CameraStreamMode` are in `orca.printer_agent`.
- Read the docstrings in `src/slic3r/plugin/pluginTypes/printerAgent/PrinterAgentPluginCapability.cpp`
  before implementing; they define each method's contract and every field of the parameter types.

### Printer storage hooks

Override `supports_feature(dev_id, feature)` to return `True` for `"printer_files"` on the devices
whose storage this agent serves. The host may call it from the UI refresh path, so answer from memory:
no network I/O, blocking, locks or slow work. The default is `False`.

The optional synchronous hooks are called on the dedicated native file worker (not with asyncio; see
[concurrency.md](concurrency.md)). The default for each hook is unsupported (`-7010`):

| Hook | Return |
| --- | --- |
| `files_list(dev_id, root, path, offset)` | `(result, entries, truncated)`; `entries` is a list of `PrinterFileEntry` under `path` |
| `files_thumbnail(dev_id, root, path)` | `(result, bytes)`; empty bytes mean no picture |
| `files_read(dev_id, root, path, offset, length)` | `(result, bytes)` for one range of at most 2 MiB |
| `files_delete(dev_id, root, path)` | int result (`0` or negative) |
| `files_metadata(dev_id, path)` | `(result, PrinterFileMetadata \| None)`; `None` is invalid on success |
| `files_read_project(dev_id, rel_path)` | `(result, bytes)` from the running job's project |
| `files_move(dev_id, path, to)` | `PrinterFileChange` |
| `files_mkdir(dev_id, path)` | `PrinterFileChange` |
| `files_rmdir(dev_id, path)` | `PrinterFileChange` |

`root` is `orca.printer_agent.PrinterFileRoot.GCodes` or `Timelapse`. The DTOs are
`PrinterFileEntry(path, size, modified=0, is_dir=False)` (with read-only `name`),
`PrinterFileMetadata(estimated_time=0, filament_total=0.0, filament_weight=0.0, plates=[])`, and
`PrinterFileChange(answered, result, reason="")`. Constructors and mutable properties use strict types:
no bool-as-int, paths/reasons must be str (not bytes), bool fields require bool, and
`PrinterFileChange(answered=False, result=0)` raises `ValueError`.

```python
class MyAgent(orca.printer_agent.PrinterAgentBase):
    def get_name(self):
        return "My printer agent"

    def get_agent_info(self):
        return orca.printer_agent.AgentInfo("my-agent", "My Printer", "1.0.0", "HTTP storage")

    def supports_feature(self, dev_id, feature):
        return feature == "printer_files"

    def files_list(self, dev_id, root, path, offset):
        E = orca.printer_agent.PrinterFileEntry
        return (0, [E(f"{path}/cube.gcode".lstrip("/"), 1024, 1700000000)], False)

    def files_read(self, dev_id, root, path, offset, length):
        data = b"G28\n" * 256
        return (0, data[offset:offset + length])

    def files_move(self, dev_id, path, to):
        return orca.printer_agent.PrinterFileChange(True, 0)
```

Hooks are validated by the host: listing entries must be safe paths belonging to the requested
directory with int32 timestamps and sizes at most `INT64_MAX`; metadata needs finite nonnegative
filament and ascending positive plates. Paths passed to `files_move`, `files_mkdir` and `files_rmdir`
must also be safe nonempty relative paths before the hook is called. Return a nonempty range only
before the listed end; for a listed size of 0 the host requests 1 byte and expects success with empty
bytes, otherwise it reports a stale listing. Map failures with negative codes; Python exceptions map
`FileNotFoundError` to `-14`, `TimeoutError` to `-17`, `ConnectionError` to `-6020`,
`NotImplementedError` to `-7010`,
`InterruptedError`/`CancelledError` to `-18`, other exceptions to `-1`, and malformed returns to `-19`.
Do not return a coroutine: hooks are synchronous methods, not `async def`.

## Config UI (all types)

Every capability is configurable. By default the Plugins dialog shows a JSON editor over the
stored config. Override `has_config_ui()` to return True and `get_config_ui()` to return an HTML
string to replace it. The page gets `window.orca` with `getConfig()`, `saveConfig(cfg)`,
`restoreDefaults()`, `getContext()`, `onConfig(cb)` and `onTheme(cb)`; the host theme is injected
as `--orca-*` CSS variables (`resources/web/dialog/js/plugin-config-ui.js`).

`get_default_config()` returns the dict that "Restore defaults" writes. Keep the stored config
sparse and apply defaults on read unless you want the restore action to write every field.
