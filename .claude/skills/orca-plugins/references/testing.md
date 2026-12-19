# Running, testing and debugging

## Install and run in the GUI

1. Build and start the app. File › Plugins opens the Plugins dialog.
2. Install a `.py`/`.whl` from the dialog, or drop the file into `{data_dir}/orca_plugins/` and
   press Refresh.
3. Enable the plugin (and its capabilities), then run a Script capability from the dialog or the
   Speed Dial, open a Pages tab, or select a slicing capability in the print setting
   **Slicing Pipeline Plugin** before slicing.
4. After editing the source, reinstall it (overwrite) or use Reload, which re-imports the module
   fresh. Module-level state is not preserved.

Use `--datadir <dir>` to run against a throwaway profile, so a broken plugin does not touch your
real one.

## Plugin commands through the MCP server

When the app runs with the MCP endpoint (see `tools/mcp/README.md` and
`docs/HLSD/mcp-server.md`), an agent can drive the same operations as the dialog:

| Command | Arguments |
| --- | --- |
| `plugin_list` | - |
| `plugin_install_local` | `path`, `overwrite` |
| `plugin_enable` | `plugin`, `enabled`, `capability` (optional) |
| `plugin_reload` | `plugin`, `clear_cache` |
| `plugin_uninstall` | `plugin` |
| `plugin_refresh` | - |

`plugin.<plugin_key>.<operation>` calls an operation registered with `orca.register_operation`,
and `tool_list` lists them.

## Slicing from the command line

The command-line slicer loads no plugins unless `--enable-plugins` is given, with `--datadir`. Then
the enabled plugins in `{data_dir}/orca_plugins` load as in the GUI, and `--slice` runs the capabilities that
`slicing_pipeline_plugin` names, `Step.psGCodePostProcess` included:

```bash
orca-slicer --datadir <dir> --enable-plugins --slice 0 --outputdir out part.3mf
```

No prompt can show, so a plugin has only the permissions saved in its sidecar. Grant them in the
GUI first; a CI job can copy the plugin's folder, with its `.install_state.json`, from that data
directory. A plugin whose request needs a prompt does not load, and it stays enabled for the GUI.
The run ends non-zero when a named capability is not loaded, when a plugin returns `FatalError` or
raises, and when `Step.psGCodePostProcess` returns `RecoverableError`.
Without the flag, the run warns on stderr and in `result.json` for each named capability.
`tests/cli/test_cli_enable_plugins.sh` is a working example.

## Iterating on host API code with `--run`

`--run file.py` runs a *script* in the GUI session: `orca.host` and `orca.host.ui` work, but
`@orca.plugin`, `register_capability`, `register_operation` and `request_permissions` raise
`ValueError` because there is no plugin discovery context. Use it to prototype geometry, preset
reads and window code, then move the code into a capability.

A script has no permission grants. Either stay inside `data_dir()`, or enable **Run Python scripts
unrestricted** (Preferences, AI features) or pass `--unrestricted-scripts`.

The same session is available in the Run Script panel (File › Run Script), which supports
`# %%` cells.

## Debugging a plugin that does not work

1. **Not listed?** The file must be a `.py`/`.whl` in `orca_plugins/` (or installed through the
   dialog), the header must parse, and a `.py` must have a `name` in
   `[tool.orcaslicer.plugin]`. Press Refresh.
2. **Listed but not loaded?** Check the row's error in the Plugins dialog. Common causes: no
   `@orca.plugin` class, a second one, a capability class that does not derive from a capability
   base, a capability constructor that takes arguments, an exception in
   `register_capabilities()`, a denied permission prompt, a failed dependency install.
3. **Loaded but the capability never runs?** Slicing capabilities run only when selected in
   `slicing_pipeline_plugin`; Script capabilities run only when launched; Pages tabs appear when
   the page is enabled; a capability switch may be off.
4. **Read the log.** `{data_dir}/log/` holds the app log. Python exceptions from plugin code are
   logged with the full traceback. Raise the log level if needed.
5. **PermissionError?** See [permissions.md](permissions.md#debugging-a-permissionerror).

`print()` output is not a reliable debugging channel; write to a file in
`orca.host.plugin.storage()` or use the log.

## C++ tests for the plugin system

When changing the plugin runtime, add or update a Catch2 test in `tests/slic3rutils/` (suite
`slic3rutils`, see `tests/AGENTS.md`). Existing files: `test_plugin_lifecycle.cpp`,
`test_plugin_install.cpp`, `test_plugin_audit.cpp`, `test_plugin_permission_validation.cpp`,
`test_plugin_host_api.cpp`, `test_plugin_operations.cpp`, `test_plugin_wheel_install.cpp`,
`test_plugin_printer_agent.cpp`, `test_plugin_resource_texture.cpp`,
`test_plugin_printer_asset.cpp`, `test_plugin_cloud_metadata.cpp`, `test_plugin_update.cpp`,
`test_plugin_status.cpp`, `test_plugin_sort.cpp`, `test_plugin_config.cpp`,
`test_plugin_capability_config.cpp`, `test_plugin_json_depth.cpp`, `test_plugin_capabilities_in_use.cpp`,
`test_slicing_pipeline_config.cpp`, `test_precise_seam_plugin.cpp`.

- Use `tests/slic3rutils/plugin_test_utils.hpp`: `ScopedDataDir` points `data_dir()` at a temp
  folder (the manager scans `{data_dir}/orca_plugins`), `ScopedResourcesDir` does the same for
  resources.
- A test declares a `ScopedPluginManager` first so it is destroyed last, then writes a plugin
  source string to disk and loads it through `PluginManager`.
- Each Catch2 case runs in its own process through `catch_discover_tests`; the interpreter is
  finalized once after the last case.
- Build and run:

```bash
./build_linux.sh -t
ctest --test-dir build/tests -C Release -R slic3rutils --output-on-failure
```

or one suite directly:

```bash
ctest --test-dir build/tests/slic3rutils -C Release
```

Rebuild a single suite with `cmake --build build --config Release --target slic3rutils_tests`.
When you add a file, list it in that suite's `CMakeLists.txt`.

## End-to-end plugin tests over MCP

`tools/mcp/test_plugin_commands.py` and `tools/mcp/test_plugin_tools.py` launch the built binary
on a fresh data folder and drive the plugin commands against the fixtures in
`tools/mcp/tests/plugins/` (`mcp_tools_fixture`, `mcp_web_fixture`, `mcp_tools_declaring`,
`mcp_tools_ungranted`, `mcp_tools_broken`). Run them after changing plugin installation, enabling,
refresh or tool permissions:

```bash
python tools/mcp/test_plugin_commands.py --bin build/src/orca-slicer
```

Their design and checks live in `tools/mcp/test-entries/`.

## Sandboxes

`sandboxes/*.py` are example plugins built only with `-DSLIC3R_BUILD_SANDBOXES=ON`. They are
installed by hand like any plugin and cover slicing edits, dock panels, windows with worker
queues, preset editing, config UIs and geometry inspection. Read them before writing a new plugin
of the same shape.
