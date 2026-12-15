---
name: orca-plugins
description: Use when writing, reviewing, packaging, testing or debugging an OrcaSlicer Python plugin (a .py or .whl loaded from orca_plugins), including capability types (Script, Pages, SlicingPipeline, ResourceTexture, ResourcePrinterAsset, PrinterAgent), the orca module and orca.host APIs, the PEP 723 manifest, dependencies and wheels, request_permissions and audit denials, async/threading and UI marshalling, plugin operations offered to agents, and failures such as a plugin that does not load, a capability that never runs, a PermissionError, or a plugin missing from the Plugins dialog. Also use for the C++ side of the plugin system under src/slic3r/plugin and its Catch2 tests in tests/slic3rutils.
---

# OrcaSlicer Python plugins

A plugin is one Python file (or a wheel) that OrcaSlicer loads into its embedded Python 3.12
interpreter. It declares itself in a PEP 723 `# /// script` block, imports `orca`, and registers
**capabilities**. A capability is the unit the app dispatches to: a script action, an HTML page, a
slicing hook, a texture or printer-asset pack, a printer agent. One plugin can register several.

Plugins run in the OrcaSlicer process under a CPython audit hook that checks each plugin's declared
permissions. That policy is not an OS sandbox: see [permissions.md](references/permissions.md).

## Minimal plugin

```python
# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "Layer Counter"
# description = "Reports how many layers the sliced object has."
# author = "Me"
# version = "0.1.0"
# ///
import json

import orca

_DEFAULTS = {"verbose": False}


class LayerCounter(orca.slicing.SlicingPipelineCapabilityBase):
    def get_name(self):
        return "Layer counter"

    def get_default_config(self):
        return _DEFAULTS

    def _config(self):
        try:
            stored = json.loads(self.get_config())
        except (TypeError, ValueError):
            stored = {}
        return {**_DEFAULTS, **stored}

    def execute(self, ctx):
        if ctx.step != orca.slicing.Step.posSlice or ctx.object is None:
            return orca.ExecutionResult.success()
        layers = len(ctx.object.layers())
        if self._config()["verbose"]:
            return orca.ExecutionResult.success(f"object {ctx.object.id}: {layers} layers")
        return orca.ExecutionResult.success()


@orca.plugin
class LayerCounterPackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(LayerCounter)
```

Save it as `layer_counter.py`, install it from the Plugins dialog (or `plugin_install_local`
through the MCP server), enable it, and select "Layer counter" in the print setting
**Slicing Pipeline Plugin** before slicing.

## References

Read the reference for the task; load others only when the task crosses into them. Paths are
relative to this skill. Commands run from the repository root.

| Task | Read |
| --- | --- |
| Write the file header, package class, registration; understand load/reload and install layout | [anatomy.md](references/anatomy.md) |
| Choose or implement a capability type; required methods and their contracts | [capability-types.md](references/capability-types.md) |
| Call `orca.host.*` (ui, preset, model, slicing graph, geometry, mesh, tools) or build an HTML page, window or config UI | [host-api.md](references/host-api.md) |
| Declare permissions; debug `PermissionError`; use `orca.host.tools` | [permissions.md](references/permissions.md) |
| Threads, `async def execute`, the Script worker, UI marshalling, cancellation and unload | [concurrency.md](references/concurrency.md) |
| Dependencies, wheels, storage, versions, what lands on disk | [packaging.md](references/packaging.md) |
| Install, run, reload, test and read the logs | [testing.md](references/testing.md) |
| Copy a working idiom: config handling, window plus worker queue, lifecycle, operation | [patterns.md](references/patterns.md) |

## Rules

1. **The header is the manifest.** A `.py` plugin needs `[tool.orcaslicer.plugin]` with a `name`,
   or install fails. Only `name`, `description`, `author` and `version` are read from that table,
   plus top-level `requires-python` and `dependencies`. A `type` or `id` key is ignored:
   capability types come from the classes you register.
2. **Exactly one `@orca.plugin` class per file**, subclassing `orca.base`, overriding
   `register_capabilities()`. Register capability **classes**, not instances:
   `orca.register_capability(MyCapability)`. The app creates one instance per class with no
   arguments, so keep the constructor default-constructible.
3. **`get_name()` is required and is an identity.** Return a stable string with no `;`, unique
   among the plugin's capabilities of the same type. Presets, the config file and the install
   sidecar refer to the capability by this name; renaming it loses the stored config and grants.
4. **Import only the standard library, `orca`, and the dependencies you declared.** The module's
   top-level code runs at load. Module import and `register_capabilities()` run without an audit
   scope, so do file or network work in a capability call, not at import time.
5. **Declare what you need in `register_capabilities()` with `orca.request_permissions(...)`.**
   Anything not granted (and not implicitly allowed) raises `PermissionError` when used. The app
   shows one combined prompt after registration; denying it aborts the load.
6. **Keep settings in the capability config**: `self.get_config()` returns a JSON string,
   `self.save_config(json_string)` persists it, `get_default_config()` returns a dict for
   "Restore defaults". Apply defaults on read, so a never-saved config (`"{}"`) works.
7. **A Script `execute()` runs on a background worker, not the UI thread**, and may be
   `async def`. Do not touch wx widgets directly; `orca.host.ui.*` marshals to the UI thread and
   blocks the worker until it returns. Handle `on_cancelled()` so an unload can stop you.
8. **A SlicingPipeline `execute(ctx)` is synchronous on the slicing thread.** Use a plain `def`,
   never call `orca.host.ui`, return early for steps you do not handle, check `ctx.cancelled()` in
   long loops, and never keep `ctx.print` or `ctx.object` after you return.
9. **Host objects are live references, not snapshots.** A `Preset`, a `ModelObject`, a window
   handle or a slicing pointer can become invalid after a reload, a preset switch or the end of the
   call. Re-resolve them; do not cache them across calls.
10. **Write only where you are allowed to.** Use `orca.host.plugin.storage()` for your own files.
    Files next to the installed plugin are inside the app data directory, which every plugin can
    reach. Everything else needs a grant.
11. **Return `orca.ExecutionResult`.** A raised exception is logged with its full traceback and
    reported as an error; `FatalError` from a slicing hook stops the slice.
12. **HTML surfaces talk JSON through `window.orca` only.** Pages, windows, dock panels and config
    UIs are sandboxed into an opaque origin: no network, no same-origin access, no shared
    stylesheet. Use the `--orca-*` theme variables for colors.
13. **Test inside the app.** `--run file.py` runs a plain *script* (the `orca.host` APIs work) but
    it is not a plugin: `@orca.plugin` and `register_capability` raise outside plugin discovery.
    To run a slicing pipeline plugin without the GUI, use `--slice` with `--enable-plugins`
    (see [testing.md](references/testing.md)).

## Where the truth lives

Docstrings are the API reference: in the app, `help(orca.script.ScriptPluginCapabilityBase)` and
`help(orca.host.ui.create_window)` describe the contract of each method.

| Question | Source |
| --- | --- |
| Top-level `orca` API, `orca.plugin`, `register_capability`, `register_operation`, `request_permissions` | `src/slic3r/plugin/PythonPluginBridge.cpp` (`bind_python_api`) |
| Capability bases and their `execute`/`get_ui`/... contracts | `src/slic3r/plugin/pluginTypes/*/` |
| `orca.host.*` modules | `src/slic3r/plugin/host/PluginHost*.cpp` |
| Header parsing, install paths, sidecar | `src/slic3r/plugin/PluginFsUtils.cpp` |
| Loading, dependencies, wheel install | `src/slic3r/plugin/PluginLoader.cpp`, `PluginManager.cpp` |
| Permission policy | `docs/HLSD/plugin-permissions.md`, `src/slic3r/plugin/PluginAuditManager.cpp` |
| Script worker and async bridge | `docs/HLSD/python-plugin-async-bridge.md` |
| Preset editing | `docs/HLSD/preset-plugin-api.md` |
| Wheel packaging | `docs/HLSD/python-plugin-wheel-installation.md` |
| Working examples | `sandboxes/*.py` (installed by hand), `tools/mcp/tests/plugins/*` (fixtures) |
| Plugin commands for an agent | `docs/HLSD/mcp-tools.md` (`plugin_list`, `plugin_install_local`, `plugin_enable`, `plugin_reload`, `plugin_uninstall`, `plugin_refresh`) |
| C++ tests | `tests/slic3rutils/test_plugin_*.cpp`, helper `tests/slic3rutils/plugin_test_utils.hpp` |
